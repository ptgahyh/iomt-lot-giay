/*
  GATEWAY IoMT trên 1 con ESP32 (thay cho chương trình Python trên laptop / Raspberry Pi).

  Phần cứng: ESP32 DevKit + Ra-02 SX1278 433 MHz + module TTL-RS485 3,3 V. Cấp điện qua USB.
  !!! LUÔN GẮN ANTEN TRƯỚC KHI CẤP ĐIỆN, phát không anten sẽ hỏng Ra-02 !!!

  3 loại kết nối với node:
    LoRa 433 MHz   lót giày (6 node: 1 thật + 5 giả)       lora_gw.h
    Wi-Fi / MQTT   kẹp tay  (3 node: 1 thật + 2 giả)        kep_tay_mqtt.h
    RS-485 Modbus  giường   (1 node, giả lập trên laptop)   giuong_modbus.h
  Edge computing: chấm điểm nguy cơ, kiểm tra chéo ngã với giường, theo dõi node mất kết nối (gw_logic.h).
  Cloud: ThingsBoard qua Gateway MQTT API, nhận lệnh từ web (RPC), giữ tạm dữ liệu khi mất mạng.

  Thư viện (Tools > Manage Libraries): RadioLib 7.8.1, PicoMQTT 1.3.0, ModbusMaster 2.0.1, ArduinoJson 7.4.3.
  Core: esp32 3.3.12. Cấu hình: cau_hinh.h. Hướng dẫn: README.md cùng thư mục.
*/
#include <WiFi.h>
#include <time.h>
#include "chung.h"
#include "lora_gw.h"
#include "giuong_modbus.h"
#include "kep_tay_mqtt.h"

QueueHandle_t itemQ;

// ================================================================= hàng đợi gửi ThingsBoard
// Giữ tạm khi mất mạng; đầy thì bỏ bản ghi cũ nhất. Mất điện thì mất phần chưa gửi.
#define CLOUD_Q_LEN 150
enum CloudKind : uint8_t { CK_TELE, CK_ATTR, CK_SELF };
struct CloudMsg {
  CloudKind kind;
  uint8_t node_id;
  uint32_t t_ms;      // millis() lúc có dữ liệu; đổi ra giờ thật lúc gửi
  String json;        // TELE/SELF: object values; ATTR: object thuộc tính
};
static CloudMsg cloudQ[CLOUD_Q_LEN];
static int cqHead = 0, cqCount = 0;
static uint32_t cloudDropped = 0, cloudSent = 0;

static void cloudPush(CloudKind k, uint8_t node_id, const String& json) {
  if (cqCount == CLOUD_Q_LEN) {          // đầy: bỏ cái cũ nhất
    cqHead = (cqHead + 1) % CLOUD_Q_LEN;
    cqCount--;
    cloudDropped++;
  }
  CloudMsg& m = cloudQ[(cqHead + cqCount) % CLOUD_Q_LEN];
  m.kind = k;
  m.node_id = node_id;
  m.t_ms = millis();
  m.json = json;
  cqCount++;
}

static PicoMQTT::Client tb(TB_HOST, TB_PORT, "iomt-gw-esp32", TB_TOKEN, "");
static bool tbUp = false;

static bool timeKnown() { return time(nullptr) > 1700000000; }

static int localHour() {
  if (!timeKnown()) return -1;
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  return t.tm_hour;
}

// Gửi tối đa vài bản ghi mỗi lượt loop để không chặn broker kẹp tay lâu
static void cloudFlush() {
  if (!tbUp || !timeKnown()) return;
  for (int k = 0; k < 5 && cqCount > 0; k++) {
    CloudMsg& m = cloudQ[cqHead];
    const NodeCfg* n = nodeById(m.node_id);
    uint64_t ts = (uint64_t)time(nullptr) * 1000ULL - (millis() - m.t_ms);
    String topic, body;
    if (m.kind == CK_TELE && n) {
      topic = "v1/gateway/telemetry";
      body = String("{\"") + n->name + "\":[{\"ts\":" + String(ts) + ",\"values\":" + m.json + "}]}";
    } else if (m.kind == CK_ATTR && n) {
      topic = "v1/gateway/attributes";
      body = String("{\"") + n->name + "\":" + m.json + "}";
    } else {
      topic = "v1/devices/me/telemetry";
      body = String("[{\"ts\":") + String(ts) + ",\"values\":" + m.json + "}]";
    }
    if (!tb.publish(topic, body)) return;   // lỗi: giữ lại, lượt sau gửi tiếp
    cloudSent++;
    { String bo = std::move(m.json); }   // trả RAM; "m.json = String()" giữ lại vùng nhớ cũ trong ô
    cqHead = (cqHead + 1) % CLOUD_Q_LEN;
    cqCount--;
  }
}

static void rpcReply(const char* device, int32_t rpc_id, bool ok, const char* detail) {
  if (!tbUp) return;
  JsonDocument d;
  d["device"] = device;
  d["id"] = rpc_id;
  d["data"]["ok"] = ok;
  d["data"]["detail"] = detail;
  String s;
  serializeJson(d, s);
  tb.publish("v1/gateway/rpc", s);
}

void cmdResultToCloud(uint8_t node_id, int32_t rpc_id, bool ok, const char* detail) {
  const NodeCfg* n = nodeById(node_id);
  if (n && rpc_id >= 0) rpcReply(n->name, rpc_id, ok, detail);
}

// ================================================================= lệnh từ web (RPC)
// method: buzzer_on, buzzer_off, set_period, blink, tare. params: 5 hoặc {"arg": 5}
static void onRpc(char* topic, char* payload) {
  JsonDocument d;
  if (deserializeJson(d, payload)) return;
  const char* device = d["device"];
  JsonObject data = d["data"];
  if (!device || data.isNull() || data["method"].isNull()) return;   // là câu trả lời của chính gateway
  int32_t rpc_id = data["id"] | -1;
  const char* method = data["method"];
  JsonVariant p = data["params"];
  int arg = p.is<int>() ? p.as<int>() : (p["arg"] | (p["seconds"] | 0));

  const NodeCfg* n = nullptr;
  for (int i = 0; i < N_NODES; i++)
    if (strcmp(NODES[i].name, device) == 0) n = &NODES[i];
  if (!n) { rpcReply(device, rpc_id, false, "khong biet thiet bi nay"); return; }
  Serial.printf("# RPC %s %s arg %d\n", device, method, arg);

  if (n->kind == K_INSOLE) {
    uint8_t cmd = !strcmp(method, "buzzer_on") ? IOMT_CMD_BUZZER_ON : !strcmp(method, "buzzer_off") ? IOMT_CMD_BUZZER_OFF
                : !strcmp(method, "set_period") ? IOMT_CMD_SET_PERIOD : !strcmp(method, "blink") ? IOMT_CMD_LED_BLINK : 0;
    if (!cmd) { rpcReply(device, rpc_id, false, "lot giay khong ho tro lenh nay"); return; }
    loraQueueCommand(n->id, cmd, (uint8_t)arg);
    // LoRa: lệnh đi kèm ACK kế tiếp, có thể mất tới 1 chu kỳ. Kết quả cuối ở sự kiện CMD_DONE / CMD_FAILED.
    rpcReply(device, rpc_id, true, "da xep hang, gui o lan node lien lac ke tiep");
  } else if (n->kind == K_WRIST) {
    bool known = !strcmp(method, "buzzer_on") || !strcmp(method, "buzzer_off") || !strcmp(method, "set_period") ||
                 !strcmp(method, "blink");
    if (!known) { rpcReply(device, rpc_id, false, "kep tay khong ho tro lenh nay"); return; }
    if (!wristSendCommand(n->id, method, arg, rpc_id)) rpcReply(device, rpc_id, false, "khong gui duoc");
  } else {
    uint16_t v = !strcmp(method, "buzzer_off") ? 1 : !strcmp(method, "buzzer_on") ? 2 : !strcmp(method, "tare") ? 3 : 0;
    if (!v) { rpcReply(device, rpc_id, false, "giuong khong ho tro lenh nay"); return; }
    if (!bedQueueCommand(n->id, v, rpc_id)) rpcReply(device, rpc_id, false, "hang doi lenh day");
  }
}

static void onTbConnected() {
  tbUp = true;
  Serial.println("# da noi ThingsBoard");
  for (int i = 0; i < N_NODES; i++) {
    static const char* kindName[] = {"insole", "wrist", "bed"};
    String s = String("{\"device\":\"") + NODES[i].name + "\",\"type\":\"" + kindName[NODES[i].kind] + "\"}";
    tb.publish("v1/gateway/connect", s);
  }
}

// ================================================================= xử lý dữ liệu (edge computing)
static uint32_t lastSeen[N_NODES];
static NodeStatus status[N_NODES];
static uint16_t lastBedState[N_NODES];
static bool hasBedState[N_NODES];

static void setStatus(int i, NodeStatus st) {
  if (status[i] == st) return;
  NodeStatus old = status[i];
  status[i] = st;
  postEvent(st == ST_ONLINE ? "INFO" : "WARN", "STATUS", NODES[i].id, "%s -> %s", STATUS_NAME[old], STATUS_NAME[st]);
  cloudPush(CK_ATTR, NODES[i].id, String("{\"status\":\"") + STATUS_NAME[st] + "\"}");
}

static void seen(uint8_t id) {
  int i = nodeIndex(id);
  if (i < 0) return;
  lastSeen[i] = millis();
  setStatus(i, ST_ONLINE);
}

static void monitorTick() {
  for (int i = 0; i < N_NODES; i++) {
    if (status[i] == ST_NEVER) continue;
    setStatus(i, status_by_age(millis() - lastSeen[i], NODES[i].period_s, WARN_AFTER, LOST_AFTER));
  }
}

// Ngã nhưng giường của cùng bệnh nhân vẫn báo đang nằm -> có thể báo nhầm
static void crossCheckFall(const NodeCfg& n, Risk& rk) {
  for (int i = 0; i < N_NODES; i++) {
    if (NODES[i].kind != K_BED || strcmp(NODES[i].patient, n.patient) != 0 || !hasBedState[i]) continue;
    if (lastBedState[i] == 1 && status[i] != ST_DISCONNECTED)
      rk.add(rk.score, "giuong van bao dang nam: kiem tra lai, co the bao nham");
    else if (lastBedState[i] == 0 || lastBedState[i] == 2)
      rk.add(rk.score, "giuong bao khong co nguoi nam: kha nang nga cao");
  }
}

// Gắn điểm nguy cơ, in ra Serial, xếp hàng gửi ThingsBoard, báo động nếu cần
static void finishReading(uint8_t id, JsonDocument& v, const Risk& rk, bool urgent) {
  v["risk_score"] = rk.score;
  v["risk_level"] = rk.level();
  v["risk_reasons"] = rk.reasons;
  String s;
  serializeJson(v, s);
  const NodeCfg* n = nodeById(id);
  Serial.printf("R %s %s\n", n ? n->name : "?", s.c_str());   // dòng "R ..." để chép làm số liệu báo cáo
  cloudPush(CK_TELE, id, s);
  if (rk.score >= 70 || urgent)
    postEvent("ALARM", "RISK", id, "%s", rk.reasons[0] ? rk.reasons : "goi bao dong");
}

static void processInsole(const Item& it) {
  const iomt_summary_t& s = it.ins.s;
  seen(it.node_id);
  static const char* actName[] = {"UNKNOWN", "NO_LOAD", "STANDING", "WALKING"};
  JsonDocument v;
  v["flags"] = s.flags;
  v["activity"] = s.activity;
  v["activity_name"] = s.activity < 4 ? actName[s.activity] : "INVALID";
  v["steps"] = s.steps;
  v["load_left"] = s.load_left;
  v["load_right"] = s.load_right;
  v["left_share"] = s.left_share;
  v["heel_share"] = s.heel_share;
  v["sway"] = s.sway;
  v["peak_acc_g"] = s.peak_acc / 10.0;
  v["battery"] = s.battery;
  v["fall"] = (bool)(s.flags & IOMT_FLAG_FALL);
  v["low_batt"] = (bool)(s.flags & IOMT_FLAG_LOW_BATT);
  v["sensor_fault"] = (bool)(s.flags & IOMT_FLAG_SENSOR_FAULT);
  v["no_motion"] = (bool)(s.flags & IOMT_FLAG_NO_MOTION);
  v["cmd_done"] = (bool)(s.flags & IOMT_FLAG_CMD_DONE);
  v["fcnt"] = it.ins.fcnt;
  v["rssi"] = it.ins.rssi;
  v["snr"] = it.ins.snr;
  Risk rk = {};
  risk_insole(s.flags, s.activity, s.left_share, rk);
  const NodeCfg* n = nodeById(it.node_id);
  if (n && (s.flags & IOMT_FLAG_FALL)) crossCheckFall(*n, rk);
  finishReading(it.node_id, v, rk, it.ins.alarm);
}

static void processBed(const Item& it) {
  const uint16_t* r = it.bed.reg;
  int i = nodeIndex(it.node_id);
  seen(it.node_id);
  lastBedState[i] = r[2];
  hasBedState[i] = true;
  JsonDocument v;
  v["weight_left_kg"] = r[0] / 10.0;
  v["weight_right_kg"] = r[1] / 10.0;
  v["weight_total_kg"] = (r[0] + r[1]) / 10.0;
  v["bed_state"] = bed_state_name(r[2]);
  v["hx711_left_err"] = (bool)(r[3] & 1);
  v["hx711_right_err"] = (bool)(r[3] & 2);
  v["not_tared"] = (bool)(r[3] & 4);
  v["heartbeat"] = r[4];
  Risk rk = {};
  risk_bed(r[2], r[3], localHour(), rk);
  finishReading(it.node_id, v, rk, false);
}

void processWrist(uint8_t id, JsonDocument& d) {
  seen(id);
  JsonDocument v;
  for (const char* k : {"fcnt", "hr", "spo2", "batt", "temp", "finger", "fall"})
    if (!d[k].isNull()) v[k] = d[k];
  Risk rk = {};
  bool fingerOff = d["finger"].is<bool>() && !d["finger"].as<bool>();
  risk_wrist(fingerOff, d["hr"] | -1, d["spo2"] | -1, rk);
  finishReading(id, v, rk, false);
}

static void processEvent(const Item& it) {
  const NodeCfg* n = it.node_id ? nodeById(it.node_id) : nullptr;
  Serial.printf("E [%s] %s %s: %s\n", it.ev.level, it.ev.code, n ? n->name : "gateway", it.ev.msg);
  JsonDocument v;
  v["event_level"] = it.ev.level;
  v["event_code"] = it.ev.code;
  v["event_msg"] = it.ev.msg;
  String s;
  serializeJson(v, s);
  cloudPush(n ? CK_TELE : CK_SELF, it.node_id, s);
}

// ================================================================= báo cáo mỗi phút
static void report() {
  int online = 0;
  for (int i = 0; i < N_NODES; i++) online += status[i] == ST_ONLINE;
  Serial.printf("# node ONLINE %d/%d | cho gui cloud %d (bo %lu, da gui %lu) | kep tay noi %d, tu choi %lu | "
                "giuong ok %lu loi %lu\n",
                online, N_NODES, cqCount, (unsigned long)cloudDropped, (unsigned long)cloudSent,
                broker.connectedCount(), (unsigned long)broker.rejected, (unsigned long)bedOk, (unsigned long)bedErr);
  Serial.print("# LoRa");
  for (int v = 0; v < V_COUNT; v++) Serial.printf(" %s=%lu", VERDICT_NAME[v], (unsigned long)loraVerdicts[v]);
  if (ackCount)
    Serial.printf(" | ACK tb %lu ms, lon nhat %lu ms", (unsigned long)(ackSumMs / ackCount), (unsigned long)ackMaxMs);
  Serial.printf(" | RAM trong %lu B\n", (unsigned long)ESP.getFreeHeap());
}

// ================================================================= setup / loop
static void printLine(const char* s) { Serial.printf("# selftest SAI: %s\n", s); }

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n# GATEWAY IoMT ESP32 khoi dong");
  int f = gw_selftest(printLine);
  Serial.printf("# gw_logic selftest: %s\n", f ? "SAI (xem dong tren)" : "OK");
  Serial.println(iomt_selftest() ? "# iomt_packet selftest OK" : "# iomt_packet selftest SAI");

  itemQ = xQueueCreate(32, sizeof(Item));

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  Serial.printf("# Wi-Fi kep tay: %s, gateway o %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
  if (strlen(STA_SSID) && strcmp(STA_SSID, "ten-wifi") != 0) {
    WiFi.setAutoReconnect(true);
    WiFi.begin(STA_SSID, STA_PASS);   // giờ NTP bật trong loop, khi Wi-Fi đã có IP
  } else {
    Serial.println("# chua dien STA_SSID: chay khong Internet, khong len ThingsBoard");
  }

  if (strlen(TB_TOKEN)) {
    tb.connected_callback = onTbConnected;
    tb.disconnected_callback = [] { tbUp = false; Serial.println("# mat ket noi ThingsBoard, du lieu giu tam"); };
    tb.subscribe("v1/gateway/rpc", onRpc);
  } else {
    Serial.println("# TB_TOKEN trong: khong len ThingsBoard");
  }

  wristBegin();
  bedBegin();
  loraBegin();
  Serial.printf("# san sang: %d node\n", N_NODES);
}

void loop() {
  static uint32_t lastTick = 0, lastReport = 0;
  static bool staWasUp = false;

  broker.loop();

  bool staUp = WiFi.status() == WL_CONNECTED;
  if (staUp != staWasUp) {
    staWasUp = staUp;
    Serial.printf("# Wi-Fi Internet: %s\n", staUp ? WiFi.localIP().toString().c_str() : "mat");
    // Bật lấy giờ khi đã có IP. Bật lúc chưa có IP thì lần tra DNS đầu của NTP bị treo, không bao giờ có giờ.
    if (staUp) configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");   // giờ Việt Nam
  }
  // Router nhà có lúc từ chối lần nối đầu (lỗi 202) và core thôi tự nối lại: cứ 15 s chưa có mạng thì nối lại.
  static uint32_t lastStaTry = 0;
  if (!staUp && strlen(STA_SSID) && strcmp(STA_SSID, "ten-wifi") != 0 && millis() - lastStaTry >= 15000) {
    lastStaTry = millis();
    WiFi.disconnect();
    WiFi.begin(STA_SSID, STA_PASS);
  }
  static bool timeWasKnown = false;
  if (!timeWasKnown && timeKnown()) {
    timeWasKnown = true;
    Serial.println("# da co gio NTP");
  }
  // Chỉ nối ThingsBoard sau khi đã có giờ NTP. Lần tra DNS đầu tiên của core 3.3.12 xoá bộ nhớ DNS mà
  // không khoá lwIP; nếu lúc đó NTP đang tra tên miền dở thì ESP32 reset (assert udp_new_ip_type).
  if (staUp && strlen(TB_TOKEN) && timeKnown()) {
    tb.loop();
    cloudFlush();
  }

  Item it;
  while (xQueueReceive(itemQ, &it, 0) == pdTRUE) {
    switch (it.type) {
      case IT_INSOLE: processInsole(it); break;
      case IT_BED: processBed(it); break;
      case IT_EVENT: processEvent(it); break;
      case IT_CMD_RESULT: cmdResultToCloud(it.node_id, it.res.rpc_id, it.res.ok, it.res.detail); break;
    }
  }

  if (millis() - lastTick >= 1000) {
    lastTick = millis();
    monitorTick();
  }
  if (millis() - lastReport >= 60000) {
    lastReport = millis();
    report();
  }
  delay(1);
}
