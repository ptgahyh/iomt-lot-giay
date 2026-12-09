/*
  lora_gw.h - đường LoRa của gateway (thay cho ESP32 cầu nối + lora_service.py + security.py cũ).

  Luồng "lora" làm 3 việc:
    1. Nghe gói từ lót giày. Kiểm tra: node có trong sổ đăng ký, MIC đúng, fcnt mới (chống phát lại).
    2. Trả ACK ngay (node chỉ chờ 800 ms), kèm lệnh nếu web đang có lệnh chờ cho node đó.
    3. Chế độ tdma: phát BEACON mỗi BEACON_PERIOD_S giây để các node chia khe.
  fcnt và nonce được lưu vào NVS (bộ nhớ flash), tắt điện gateway không làm mở lỗ hổng phát lại.
*/
#pragma once
#include <RadioLib.h>
#include <Preferences.h>
#include "chung.h"

SX1278 radio = new Module(PIN_NSS, PIN_DIO0, PIN_RST, RADIOLIB_NC);
static volatile bool loraRxFlag = false;
static void IRAM_ATTR onLoraDio0() { loraRxFlag = true; }

// Trạng thái riêng mỗi lót giày (chỉ luồng lora đọc/ghi, trừ pending có khóa)
struct InsoleState {
  SecState sec;
  uint8_t lastFrame[IOMT_DATA_LEN];   // gói được nhận lần trước, để nhận ra gói gửi lại
  uint8_t lastFrameLen;
  uint8_t lastAck[IOMT_ACK_LEN];      // ACK lần trước, để gửi lại y nguyên khi node gửi lại
  uint16_t lastAckFcnt;
  bool hasLastAck;
  PendingCmd pending;                 // lệnh từ web chờ gắn vào ACK
};
static InsoleState insole[N_NODES];   // đánh số theo vị trí trong NODES
static portMUX_TYPE cmdMux = portMUX_INITIALIZER_UNLOCKED;
static Preferences nvs;

// Số liệu để báo cáo (in mỗi phút)
uint32_t loraVerdicts[V_COUNT];
uint32_t ackCount = 0, ackSumMs = 0, ackMaxMs = 0;

// ---------------------------------------------------------------- lưu / đọc fcnt, nonce
static void secLoad(int i) {
  char k[8];
  snprintf(k, sizeof(k), "s%u", NODES[i].id);
  if (nvs.getBytes(k, &insole[i].sec, sizeof(SecState)) != sizeof(SecState))
    memset(&insole[i].sec, 0, sizeof(SecState));
}

static void secSave(int i) {
  char k[8];
  snprintf(k, sizeof(k), "s%u", NODES[i].id);
  nvs.putBytes(k, &insole[i].sec, sizeof(SecState));
}

// ---------------------------------------------------------------- lệnh từ web (gọi từ loop)
// Lệnh mới thay lệnh cũ chưa xong. Lệnh đi kèm ACK của gói kế tiếp từ node đó.
void loraQueueCommand(uint8_t node_id, uint8_t cmd, uint8_t arg) {
  int i = nodeIndex(node_id);
  if (i < 0) return;
  portENTER_CRITICAL(&cmdMux);
  insole[i].pending = {true, cmd, arg, false, 0};
  portEXIT_CRITICAL(&cmdMux);
}

// ---------------------------------------------------------------- phát
static void startRx() {
  int16_t st = radio.startReceive();
  if (st != RADIOLIB_ERR_NONE) Serial.printf("# LoRa startReceive loi %d\n", st);
}

static void loraSend(const uint8_t* fr, size_t n) {
  int16_t st = radio.transmit(fr, n);            // chặn tới khi phát xong (~41 ms cho ACK ở SF7)
  if (st != RADIOLIB_ERR_NONE) Serial.printf("# LoRa phat loi %d\n", st);
  loraRxFlag = false;                            // ngắt DIO0 vừa rồi là TX_DONE, không phải gói đến
  startRx();
}

static void buildAck(uint8_t* out, const uint8_t key[16], uint8_t node_id, uint16_t fcnt,
                     uint8_t cmd, uint8_t arg) {
  iomt_header(out, IOMT_ACK, node_id, fcnt);
  out[4] = cmd;
  out[5] = arg;
  iomt_mic(key, out, 6, out + 6);
}

#if LORA_MODE == LORA_MODE_TDMA
static uint8_t maxSlot() {
  uint8_t m = 0;
  for (int i = 0; i < N_NODES; i++)
    if (NODES[i].kind == K_INSOLE && NODES[i].slot > m) m = NODES[i].slot;
  return m;
}

static void sendBeacon(uint16_t seq) {
  uint8_t fr[IOMT_BEACON_LEN];
  iomt_header(fr, IOMT_BEACON, 0xFF, seq);
  iomt_put16(fr + 4, SLOT_MS);
  fr[6] = maxSlot();
  fr[7] = FREE_SLOTS;
  iomt_mic(NET_KEY, fr, 8, fr + 8);
  loraSend(fr, sizeof(fr));
}
#endif

// ---------------------------------------------------------------- trả ACK
static void sendAck(int i, uint16_t fcnt, bool isHello, uint8_t flags, uint32_t tRx) {
  InsoleState& ns = insole[i];
  const NodeCfg& n = NODES[i];
  uint8_t cmd, arg;
  CmdOutcome out;
  PendingCmd before;
  portENTER_CRITICAL(&cmdMux);
  if (isHello && ns.pending.active) {            // node vừa khởi động lại: gửi lại lệnh từ đầu
    ns.pending.sent = false;
    ns.pending.tries = 0;
  }
  before = ns.pending;
  out = take_cmd_for_ack(ns.pending, !isHello, flags, cmd, arg);
  portEXIT_CRITICAL(&cmdMux);

  buildAck(ns.lastAck, n.key, n.id, fcnt, cmd, arg);
  ns.lastAckFcnt = fcnt;
  ns.hasLastAck = true;
  loraSend(ns.lastAck, IOMT_ACK_LEN);

  uint32_t dt = millis() - tRx;
  ackCount++;
  ackSumMs += dt;
  if (dt > ackMaxMs) ackMaxMs = dt;

  if (out == CO_DONE) postEvent("INFO", "CMD_DONE", n.id, "lenh %u da thuc hien", before.cmd);
  if (out == CO_FAILED)
    postEvent("WARN", "CMD_FAILED", n.id, "lenh %u khong duoc xac nhan sau %d lan", before.cmd, MAX_CMD_TRIES);
}

// ---------------------------------------------------------------- xử lý 1 gói đến
static void handleFrame(const uint8_t* fr, size_t len, float rssi, float snr, uint32_t tRx) {
  if (len < 8) { loraVerdicts[V_BAD_FRAME]++; return; }
  uint8_t type = fr[0], id = fr[1];
  uint16_t fcnt = iomt_get16(fr + 2);
  if (type != IOMT_DATA && type != IOMT_ALARM && type != IOMT_HELLO) {
    loraVerdicts[V_BAD_FRAME]++;                 // gói đi xuống của nơi khác: bỏ qua
    return;
  }
  int i = nodeIndex(id);
  if (i < 0 || NODES[i].kind != K_INSOLE) {
    loraVerdicts[V_UNKNOWN_NODE]++;
    postEvent("SECURITY", "UNKNOWN_NODE", 0, "node LoRa %u chua dang ky (rssi %.0f)", id, rssi);
    return;
  }
  size_t want = type == IOMT_HELLO ? IOMT_HELLO_LEN : IOMT_DATA_LEN;
  if (len != want) {
    loraVerdicts[V_BAD_FRAME]++;
    postEvent("WARN", "BAD_FRAME", id, "do dai %u, can %u", (unsigned)len, (unsigned)want);
    return;
  }
  const NodeCfg& n = NODES[i];
  InsoleState& ns = insole[i];
  if (!iomt_mic_ok(n.key, fr, len)) {
    loraVerdicts[V_BAD_MIC]++;
    postEvent("SECURITY", "BAD_MIC", id, "MIC sai, fcnt %u (rssi %.0f)", fcnt, rssi);
    return;
  }

  bool changed;
  Verdict v;
  if (type == IOMT_HELLO) {
    uint32_t nonce = fr[4] | (fr[5] << 8) | (fr[6] << 16) | ((uint32_t)fr[7] << 24);
    v = check_hello(ns.sec, fcnt, nonce, changed);
  } else {
    bool same = ns.lastFrameLen == len && memcmp(ns.lastFrame, fr, len) == 0;
    v = check_data(ns.sec, fcnt, same, changed);
  }
  loraVerdicts[v]++;
  if (changed) secSave(i);

  if (v == V_DUPLICATE) {                        // node gửi lại vì mất ACK: ACK lại, không lưu lần hai
    if (ns.hasLastAck && ns.lastAckFcnt == fcnt) loraSend(ns.lastAck, IOMT_ACK_LEN);
    else sendAck(i, fcnt, type == IOMT_HELLO, type == IOMT_HELLO ? 0 : fr[4], tRx);
    Serial.printf("# node %u gui lai fcnt %u -> ACK lai\n", id, fcnt);
    return;
  }
  if (v != V_ACCEPT) {
    postEvent(v == V_BAD_FRAME ? "WARN" : "SECURITY", VERDICT_NAME[v], id, "chan goi fcnt %u (lan cuoi %u)",
              fcnt, ns.sec.last_fcnt);
    return;
  }

  memcpy(ns.lastFrame, fr, len);
  ns.lastFrameLen = len;
  sendAck(i, fcnt, type == IOMT_HELLO, type == IOMT_HELLO ? 0 : fr[4], tRx);

  if (type == IOMT_HELLO) {
    postEvent("INFO", "HELLO", id, "node khoi dong lai, fw %u", fr[8]);
    return;
  }
  Item it = {};
  it.type = IT_INSOLE;
  it.node_id = id;
  iomt_summary_t& s = it.ins.s;
  s.flags = fr[4];
  s.activity = fr[5];
  s.steps = iomt_get16(fr + 6);
  s.load_left = fr[8];
  s.load_right = fr[9];
  s.left_share = fr[10];
  s.heel_share = fr[11];
  s.sway = fr[12];
  s.peak_acc = fr[13];
  s.battery = fr[14];
  it.ins.fcnt = fcnt;
  it.ins.rssi = (int16_t)rssi;
  it.ins.snr = snr;
  it.ins.alarm = type == IOMT_ALARM;
  xQueueSend(itemQ, &it, 0);
}

// ---------------------------------------------------------------- luồng lora
static void loraTask(void*) {
  static uint8_t buf[256];
#if LORA_MODE == LORA_MODE_TDMA
  uint16_t beaconSeq = 0;
  uint32_t nextBeacon = millis() + 2000;
#endif
  for (;;) {
    if (loraRxFlag) {
      uint32_t tRx = millis();
      loraRxFlag = false;
      size_t len = radio.getPacketLength();
      if (len > sizeof(buf)) len = sizeof(buf);
      float rssi = radio.getRSSI(), snr = radio.getSNR();
      int16_t st = radio.readData(buf, len);
      if (st == RADIOLIB_ERR_NONE) {
        handleFrame(buf, len, rssi, snr, tRx);
      } else {
        loraVerdicts[V_BAD_FRAME]++;             // CRC sai: bỏ, node sẽ tự gửi lại
      }
      startRx();                                 // readData đưa module về standby
    }
#if LORA_MODE == LORA_MODE_TDMA
    if ((int32_t)(millis() - nextBeacon) >= 0) {
      sendBeacon(beaconSeq++);
      nextBeacon += BEACON_PERIOD_S * 1000UL;
    }
#endif
    vTaskDelay(1);
  }
}

// ---------------------------------------------------------------- khởi động (gọi trong setup)
bool loraBegin() {
  nvs.begin("iomt", false);
  for (int i = 0; i < N_NODES; i++)
    if (NODES[i].kind == K_INSOLE) secLoad(i);

  int16_t st = radio.begin(LORA_FREQ_MHZ, LORA_BW_KHZ, LORA_SF, LORA_CR, LORA_SYNC_WORD,
                           LORA_POWER_DBM, LORA_PREAMBLE);
  if (st != RADIOLIB_ERR_NONE) {
    Serial.printf("# LOI: khong khoi dong duoc Ra-02 (ma %d). Kiem tra day noi va anten.\n", st);
    return false;
  }
  radio.setCRC(true);
  radio.setPacketReceivedAction(onLoraDio0);
  startRx();

#if LORA_MODE == LORA_MODE_TDMA
  uint32_t cycle = (1 + maxSlot() + FREE_SLOTS) * (uint32_t)SLOT_MS;
  if (cycle > BEACON_PERIOD_S * 1000UL)
    Serial.printf("# LOI cau hinh tdma: cac khe can %lu ms nhung chu ky beacon chi %d s\n",
                  (unsigned long)cycle, BEACON_PERIOD_S);
  Serial.printf("# LoRa tdma: %u khe node + %d khe tu do, moi khe %d ms\n", maxSlot(), FREE_SLOTS, SLOT_MS);
#else
  Serial.println("# LoRa che do free");
#endif
  xTaskCreatePinnedToCore(loraTask, "lora", 6144, nullptr, 3, nullptr, 1);
  return true;
}
