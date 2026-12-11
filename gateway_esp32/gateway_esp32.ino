/*
  GATEWAY IoMT trên 1 con ESP32 (thay cho chương trình Python trên laptop / Raspberry Pi).

  Phần cứng: ESP32 DevKit + Ra-02 SX1278 433 MHz + module TTL-RS485 3,3 V. Cấp điện qua USB.
  !!! LUÔN GẮN ANTEN TRƯỚC KHI CẤP ĐIỆN, phát không anten sẽ hỏng Ra-02 !!!

  3 loại kết nối với node:
    LoRa 433 MHz   lót giày (6 node: 1 thật + 5 giả)       lora_gw.h
    Wi-Fi / MQTT   kẹp tay  (3 node: 1 thật + 2 giả)        kep_tay_mqtt.h
    RS-485 Modbus  bàn cân  (1 node thật)                   ban_can_modbus.h
  Edge computing (gw_logic.h): chấm điểm nguy cơ, theo dõi node mất kết nối, và ghép nhiều node của cùng người bệnh:
    - lượt đo bàn cân 30 s -> 1 kết quả (% trái, độ lắc, kg), so với lượt đầu buổi cùng ngày;
    - hiệu chỉnh % trái của lót giày theo bàn cân lúc đứng;
    - chỉ chấm SpO2/nhịp tim khi lót giày báo người bệnh đang nghỉ; lệnh "đo lúc nghỉ 60 s" cho kẹp tay.
  Cloud: ThingsBoard, cả 10 node gửi chung vào 1 thiết bị (gateway), nhận lệnh từ web (RPC), giữ tạm dữ liệu khi mất mạng.

  Thư viện (Tools > Manage Libraries): RadioLib 7.8.1, PicoMQTT 1.3.0, ModbusMaster 2.0.1, ArduinoJson 7.4.3.
  Core: esp32 3.3.12. Cấu hình: cau_hinh.h. Hướng dẫn: README.md cùng thư mục.
*/
#include <WiFi.h>
#include <time.h>
#include "chung.h"
#include "lora_gw.h"
#include "ban_can_modbus.h"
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

// Gói miễn phí của ThingsBoard chỉ cho 5 thiết bị, nên cả 10 node gửi chung vào 1 thiết bị là gateway.
// Tên số đo kèm tên node viết liền, chữ thường: "Ban can 01" + weight_total_kg -> bancan01_weight_total_kg.
static String nodeKey(const char* name) {
  String k;
  for (const char* p = name; *p; p++)
    if (isalnum((unsigned char)*p)) k += (char)tolower((unsigned char)*p);
  return k;
}

static String withPrefix(const char* name, const String& json) {
  JsonDocument in, out;
  deserializeJson(in, json);
  String pre = nodeKey(name) + "_";
  for (JsonPair kv : in.as<JsonObject>()) out[pre + kv.key().c_str()] = kv.value();
  String s;
  serializeJson(out, s);
  return s;
}

// Gửi tối đa vài bản ghi mỗi lượt loop để không chặn broker kẹp tay lâu
static void cloudFlush() {
  if (!tbUp || !timeKnown()) return;
  for (int k = 0; k < 5 && cqCount > 0; k++) {
    CloudMsg& m = cloudQ[cqHead];
    const NodeCfg* n = nodeById(m.node_id);
    uint64_t ts = (uint64_t)time(nullptr) * 1000ULL - (millis() - m.t_ms);
    String values = n ? withPrefix(n->name, m.json) : m.json;
    String topic, body;
    if (m.kind == CK_ATTR) {
      topic = "v1/devices/me/attributes";
      body = values;
    } else {
      topic = "v1/devices/me/telemetry";
      body = String("[{\"ts\":") + String(ts) + ",\"values\":" + values + "}]";
    }
    if (!tb.publish(topic, body)) return;   // lỗi: giữ lại, lượt sau gửi tiếp
    cloudSent++;
    { String bo = std::move(m.json); }   // trả RAM; "m.json = String()" giữ lại vùng nhớ cũ trong ô
    cqHead = (cqHead + 1) % CLOUD_Q_LEN;
    cqCount--;
  }
}

static void rpcReply(const char* device, int32_t rpc_id, bool ok, const char* detail) {
  if (!tbUp || rpc_id < 0) return;
  JsonDocument d;
  d["node"] = device;
  d["ok"] = ok;
  d["detail"] = detail;
  String s;
  serializeJson(d, s);
  tb.publish(String("v1/devices/me/rpc/response/") + rpc_id, s);
}

void cmdResultToCloud(uint8_t node_id, int32_t rpc_id, bool ok, const char* detail) {
  const NodeCfg* n = nodeById(node_id);
  if (n && rpc_id >= 0) rpcReply(n->name, rpc_id, ok, detail);
}

// ================================================================= lệnh từ web (RPC)
// Lệnh gửi tới thiết bị gateway, chỉ rõ node trong params:
//   method: buzzer_on, buzzer_off, set_period, blink (lót giày, kẹp tay); rest_check (kẹp tay: đo lúc nghỉ, arg giây);
//           tare, assign (bàn cân: KTV chọn người bệnh cho lượt đo kế tiếp)
//   params: {"node": "bancan01", "arg": 5}   (node ghi "bancan01" hoặc "Ban can 01" đều được)
//           {"node": "bancan01", "patient": "BN03"}
static void assignPatient(const NodeCfg* n, const char* patient, int32_t rpc_id);

static void onRpc(char* topic, char* payload) {
  const char* slash = strrchr(topic, '/');
  int32_t rpc_id = slash ? atol(slash + 1) : -1;
  JsonDocument d;
  if (deserializeJson(d, payload)) return;
  const char* method = d["method"] | "";
  JsonVariant p = d["params"];
  const char* device = p["node"] | "";
  int arg = p["arg"] | (p["seconds"] | 0);
  const char* patient = p["patient"] | "";

  const NodeCfg* n = nullptr;
  for (int i = 0; i < N_NODES; i++)
    if (!strcmp(NODES[i].name, device) || nodeKey(NODES[i].name) == device) n = &NODES[i];
  if (!n) { rpcReply(device, rpc_id, false, "params.node khong dung ten node"); return; }
  device = n->name;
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
                 !strcmp(method, "blink") || !strcmp(method, "rest_check");
    if (!known) { rpcReply(device, rpc_id, false, "kep tay khong ho tro lenh nay"); return; }
    if (!strcmp(method, "rest_check") && arg <= 0) arg = 60;   // mặc định đo 60 s
    if (!wristSendCommand(n->id, method, arg, rpc_id)) rpcReply(device, rpc_id, false, "khong gui duoc");
  } else {
    if (!strcmp(method, "assign")) { assignPatient(n, patient, rpc_id); return; }
    if (strcmp(method, "tare")) { rpcReply(device, rpc_id, false, "ban can chi nhan lenh tare, assign"); return; }
    if (!scaleQueueCommand(n->id, 3, rpc_id)) rpcReply(device, rpc_id, false, "hang doi lenh day");
  }
}

static void onTbConnected() {
  tbUp = true;
  Serial.println("# da noi ThingsBoard");
}

// ================================================================= xử lý dữ liệu (edge computing)
static uint32_t lastSeen[N_NODES];
static NodeStatus status[N_NODES];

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

// ================================================================= edge ghép nhiều node (gw_logic.h mục 5)
static Preferences edgeNvs;                // lượt đầu buổi của từng người bệnh, hệ số hiệu chỉnh lót giày
static char scalePatient[N_NODES][8];      // người bệnh KTV vừa chọn cho bàn cân, dùng cho 1 lượt
static char sessPatient[N_NODES][8];       // người bệnh của lượt đang đo
static ScaleSession scaleSess[N_NODES];
static uint16_t scaleLast[N_NODES][4];     // thanh ghi 0..3 lần đọc gần nhất, để biết bàn cân có trống không
static bool scaleRead[N_NODES];
static uint8_t insAct[N_NODES];            // activity gói lót giày gần nhất
static uint32_t insActMs[N_NODES];
static bool insSeen[N_NODES];
static uint32_t calSum[N_NODES];           // cộng left_share các gói "đứng" của lót giày trong lượt đo bàn cân
static uint8_t calCnt[N_NODES];
static float calK[N_NODES];                // hệ số hiệu chỉnh lót giày, 0 = chưa có

static bool patientKnown(const char* p) {
  for (int i = 0; i < N_NODES; i++)
    if (p[0] && !strcmp(NODES[i].patient, p)) return true;
  return false;
}

static int insoleOf(const char* patient) {
  for (int i = 0; i < N_NODES; i++)
    if (NODES[i].kind == K_INSOLE && patient[0] && !strcmp(NODES[i].patient, patient)) return i;
  return -1;
}

static uint32_t today() {          // yyyymmdd giờ Việt Nam, 0 = chưa có giờ NTP
  if (!timeKnown()) return 0;
  time_t t = time(nullptr);
  struct tm tm;
  localtime_r(&t, &tm);
  return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}

static float r1(float x) { return roundf(x * 10) / 10; }

static void edgeBegin() {
  edgeNvs.begin("edge", false);
  char k[8];
  for (int i = 0; i < N_NODES; i++) {
    if (NODES[i].kind != K_INSOLE) continue;
    snprintf(k, sizeof(k), "k%u", NODES[i].id);
    calK[i] = edgeNvs.getFloat(k, 0);
  }
}

// RPC assign: KTV chọn người bệnh. Bàn cân phải trống: gateway trừ bì rồi mới mời bước lên.
static void assignPatient(const NodeCfg* n, const char* patient, int32_t rpc_id) {
  int i = n - NODES;
  if (!patientKnown(patient)) { rpcReply(n->name, rpc_id, false, "params.patient khong co trong so dang ky"); return; }
  if (!scaleRead[i]) { rpcReply(n->name, rpc_id, false, "chua doc duoc ban can"); return; }
  const uint16_t* r = scaleLast[i];
  if (r[0] + r[1] >= 50 || (r[3] & 3) || scaleSess[i].phase != SP_IDLE) {
    rpcReply(n->name, rpc_id, false, "ban can dang co nguoi/vat hoac loi: buoc xuong roi chon lai");
    return;
  }
  strncpy(scalePatient[i], patient, sizeof(scalePatient[i]) - 1);
  char ok[48];
  snprintf(ok, sizeof(ok), "da tru bi, moi %s buoc len", patient);
  if (!scaleQueueCommand(n->id, 3, rpc_id, ok)) rpcReply(n->name, rpc_id, false, "hang doi lenh day");
}

// Hiệu chỉnh lót giày của người bệnh bằng % trái của bàn cân trong cùng lượt đứng
static void calibrateInsole(const char* patient, float scaleLeft) {
  int j = insoleOf(patient);
  if (j < 0) return;
  uint8_t id = NODES[j].id;
  if (!calCnt[j]) {
    postEvent("WARN", "CALIB_SKIP", id, "khong co goi lot giay luc dung tren ban can (chu ky %u s)", NODES[j].period_s);
    return;
  }
  float ins = (float)calSum[j] / calCnt[j];
  float k;
  if (!calib_gain(scaleLeft, ins, k)) {
    postEvent("WARN", "CALIB_BAD", id, "ban can %.1f%% trai, lot giay %.1f%%: khong hieu chinh", scaleLeft, ins);
    return;
  }
  calK[j] = k;
  char key[8];
  snprintf(key, sizeof(key), "k%u", id);
  edgeNvs.putFloat(key, k);
  postEvent("INFO", "CALIB", id, "k=%.2f (ban can %.1f%%, lot giay %.1f%%, %u goi)", k, scaleLeft, ins, calCnt[j]);
  cloudPush(CK_ATTR, id, String("{\"calib_k\":") + String(k, 3) + "}");
}

// Hết 30 s: 1 bản ghi kết quả, tên số đo theo người bệnh (bn03_bal_left_pct...) để dashboard nhóm theo người bệnh
static void finishBalance(int i, const uint16_t* r) {
  uint8_t id = NODES[i].id;
  const char* pt = sessPatient[i];
  scalePatient[i][0] = 0;                  // lần chọn người bệnh chỉ dùng cho 1 lượt
  Balance b = balance_from_regs(r + 19);
  if (!b.n) { postEvent("WARN", "SESSION_EMPTY", id, "ban can khong co mau nao trong luot do"); return; }
  String pre = (pt[0] ? nodeKey(pt) : nodeKey(NODES[i].name)) + "_bal_";
  JsonDocument v;
  v[pre + "patient"] = pt;
  v[pre + "n"] = b.n;
  v[pre + "kg"] = r1(b.kg);
  v[pre + "left_pct"] = r1(b.left_pct);
  v[pre + "sway_ml"] = r1(b.sway_ml);
  v[pre + "sway_ap"] = r1(b.sway_ap);
  v[pre + "sway"] = r1(b.sway);
  if (pt[0]) {
    char key[12];
    snprintf(key, sizeof(key), "b%s", pt);
    BalanceBase base = {};
    edgeNvs.getBytes(key, &base, sizeof(base));
    float dl = 0, ds = 0, dk = 0;
    bool first = balance_compare(base, today(), b, dl, ds, dk);
    v[pre + "first_of_day"] = first;
    if (first) {
      edgeNvs.putBytes(key, &base, sizeof(base));
    } else {
      v[pre + "d_left_pct"] = r1(dl);
      v[pre + "d_sway"] = r1(ds);
      v[pre + "d_kg"] = r1(dk);
    }
    calibrateInsole(pt, b.left_pct);
  } else {
    postEvent("WARN", "NO_PATIENT", id, "luot do chua gan nguoi benh: chon BN tren dashboard truoc");
  }
  String s;
  serializeJson(v, s);
  Serial.printf("R %s %s\n", NODES[i].name, s.c_str());
  cloudPush(CK_SELF, 0, s);
}

static void scaleSessionStep(int i, const uint16_t* r) {
  uint8_t id = NODES[i].id;
  memcpy(scaleLast[i], r, sizeof(scaleLast[i]));
  scaleRead[i] = true;
  switch (scale_session_step(scaleSess[i], r[2] == 1, millis())) {
    case SA_START:
      strcpy(sessPatient[i], scalePatient[i]);
      memset(calSum, 0, sizeof(calSum));
      memset(calCnt, 0, sizeof(calCnt));
      scaleQueueCommand(id, 4, -1);
      postEvent("INFO", "SESSION_START", id, "bat dau do 30 s: %s", sessPatient[i][0] ? sessPatient[i] : "chua chon BN");
      break;
    case SA_SHORT:
      postEvent("WARN", "SESSION_SHORT", id, "buoc xuong truoc 30 s: do lai");
      break;
    case SA_DONE:
      finishBalance(i, r);
      break;
    default:
      break;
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
  int j = nodeIndex(it.node_id);
  insAct[j] = s.activity;
  insActMs[j] = millis();
  insSeen[j] = true;
  // gói "đứng" đến trong lúc bàn cân đang đo cùng người bệnh: giữ lại để hiệu chỉnh
  for (int k = 0; k < N_NODES; k++)
    if (s.activity == 2 && scaleSess[k].phase == SP_MEASURE && NODES[j].patient[0] &&
        !strcmp(sessPatient[k], NODES[j].patient)) {
      calSum[j] += s.left_share;
      calCnt[j]++;
    }
  uint8_t left = s.left_share;
  if (calK[j] > 0) {
    left = calib_apply(s.left_share, calK[j]);
    v["left_share_cal"] = left;
  }
  Risk rk = {};
  risk_insole(s.flags, s.activity, left, rk);
  finishReading(it.node_id, v, rk, it.ins.alarm);
}

static void processScale(const Item& it) {
  const uint16_t* r = it.scale.reg;
  seen(it.node_id);
  JsonDocument v;
  v["weight_left_kg"] = r[0] / 10.0;
  v["weight_right_kg"] = r[1] / 10.0;
  v["weight_total_kg"] = (r[0] + r[1]) / 10.0;
  v["scale_state"] = scale_state_name(r[2]);
  v["hx711_left_err"] = (bool)(r[3] & 1);
  v["hx711_right_err"] = (bool)(r[3] & 2);
  v["not_tared"] = (bool)(r[3] & 4);
  v["heartbeat"] = r[4];
  v["left_pct"] = r[5] / 10.0;                 // % trọng lượng trên chân trái
  v["cop_ap"] = (int16_t)r[6];                 // CoP trước-sau, phần nghìn: -1000 gót, +1000 mũi
  v["cop_ml"] = (int16_t)r[7];                 // CoP trái-phải, phần nghìn: -1000 trái, +1000 phải
  v["heel_kg"] = r[8] / 10.0;
  v["toe_kg"] = r[9] / 10.0;
  Risk rk = {};
  risk_scale(r[3], rk);
  finishReading(it.node_id, v, rk, false);
  scaleSessionStep(nodeIndex(it.node_id), r);
}

// rest = kết quả lệnh "đo lúc nghỉ" (tên số đo rest_hr, rest_spo2...)
void processWrist(uint8_t id, JsonDocument& d, bool rest) {
  seen(id);
  JsonDocument v;
  if (rest) {
    for (const char* k : {"hr", "spo2", "finger", "n", "n_ok"})
      if (!d[k].isNull()) v[String("rest_") + k] = d[k];
  } else {
    for (const char* k : {"fcnt", "hr", "spo2", "batt", "temp", "finger", "fall"})
      if (!d[k].isNull()) v[k] = d[k];
  }
  // đang đi hay nghỉ: theo lót giày cùng người bệnh
  int j = insoleOf(nodeById(id)->patient);
  RestState rs = j < 0 ? RS_UNKNOWN
                       : rest_state(insSeen[j], insAct[j], millis() - insActMs[j], NODES[j].period_s, WARN_AFTER);
  Risk rk = {};
  bool fingerOff = d["finger"].is<bool>() && !d["finger"].as<bool>();
  risk_wrist_rest(rs, fingerOff, d["hr"] | -1, d["spo2"] | -1, rk);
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
                "ban can ok %lu loi %lu\n",
                online, N_NODES, cqCount, (unsigned long)cloudDropped, (unsigned long)cloudSent,
                broker.connectedCount(), (unsigned long)broker.rejected, (unsigned long)scaleOk, (unsigned long)scaleErr);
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
    tb.subscribe("v1/devices/me/rpc/request/+", onRpc);
  } else {
    Serial.println("# TB_TOKEN trong: khong len ThingsBoard");
  }

  edgeBegin();
  wristBegin();
  scaleBegin();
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
      case IT_SCALE: processScale(it); break;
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
