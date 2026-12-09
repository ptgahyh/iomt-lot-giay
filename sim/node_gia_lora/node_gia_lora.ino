/*
  NODE GIẢ LoRa: 1 bộ ESP32 + Ra-02 đóng vai 5 lót giày (id 2..6), phát sóng LoRa thật tới gateway.
  Dùng để demo đủ 10 node khi chỉ có 1 lót giày thật. Gói tin giống hệt lót giày thật (docs/protocol.md):
  mỗi node giả có khóa riêng, fcnt riêng, gửi HELLO khi khởi động, chờ ACK, làm lệnh, báo CMD_DONE.
  Số liệu (bước, tải, tỉ lệ chân trái...) là số ngẫu nhiên hợp lý, KHÔNG phải đo thật.

  Bấm nút BOOT: node 2 gửi ALARM có cờ FALL (để demo báo động ngã).

  Thư viện: RadioLib 7.8.1. Chép ../../node_a/iomt_packet.h vào thư mục này nếu thiếu.
  Nối Ra-02 giống gateway và lót giày: NSS 5, SCK 18, MISO 19, MOSI 23, RST 14, DIO0 26, 3V3, GND.
  !!! LUÔN GẮN ANTEN TRƯỚC KHI CẤP ĐIỆN !!!
*/
#include <RadioLib.h>
#include "iomt_packet.h"

// ----------------------------------------------------------------- cấu hình
#define MODE_FREE 0
#define MODE_TDMA 1
#ifndef CHANNEL_MODE
#define CHANNEL_MODE MODE_FREE        // PHẢI GIỐNG LORA_MODE trong gateway_esp32/cau_hinh.h
#endif
#define FIRST_ID 2                    // 5 node giả: id 2, 3, 4, 5, 6 (khe tdma = id)
#define N_VIRT 5
#define PERIOD_S 60                   // free: mỗi node gửi 1 gói / 60 s, các node lệch nhau 12 s

#define PIN_NSS 5
#define PIN_DIO0 26
#define PIN_RST 14
#define PIN_LED 2
#define PIN_BUTTON 0

#define LORA_FREQ_MHZ 433.5
#define LORA_BW_KHZ 125.0
#define LORA_SF 7
#define LORA_CR 5
#define LORA_SYNC_WORD 0x12
#define LORA_POWER_DBM 14
#define LORA_PREAMBLE 8
#define ACK_WAIT_MS 800

static const uint8_t NET_KEY[16] = {0x2B, 0x7E, 0x15, 0x16, 0x28, 0xAE, 0xD2, 0xA6,
                                    0xAB, 0xF7, 0x15, 0x88, 0x09, 0xCF, 0x4F, 0x3C};

struct VNode {
  uint8_t id;
  uint8_t key[16];                    // KHÓA THỬ: 16 byte đều bằng id (khớp sổ đăng ký của gateway)
  uint16_t fcnt;
  bool joined;                        // đã có ACK cho HELLO
  bool cmdDone;                       // vừa làm lệnh, gói sau bật cờ CMD_DONE
  uint16_t periodS;
  uint32_t nextAt;
  uint16_t steps;
};

SX1278 radio = new Module(PIN_NSS, PIN_DIO0, PIN_RST, RADIOLIB_NC);
VNode vn[N_VIRT];
volatile bool rxFlag = false;
bool alarmPending = false;

void onDio0(void);                    // khai báo trước, để Arduino không tự sinh prototype sai
void IRAM_ATTR onDio0(void) { rxFlag = true; }

// ----------------------------------------------------------------- radio
// Nghe tới hạn chót; trả độ dài gói, 0 nếu hết giờ. *tRx = lúc nhận xong.
size_t receiveUntil(uint32_t deadline, uint8_t* buf, uint32_t* tRx) {
  rxFlag = false;
  radio.startReceive();
  while ((int32_t)(millis() - deadline) < 0) {
    if (rxFlag) {
      rxFlag = false;
      if (tRx) *tRx = millis();
      size_t n = radio.getPacketLength();
      if (n > 255) n = 255;
      int16_t st = radio.readData(buf, n);
      radio.startReceive();
      if (st == RADIOLIB_ERR_NONE) return n;
    }
    delay(1);
  }
  radio.standby();
  return 0;
}

void handleAck(VNode& v, const iomt_ack_t& a) {
  if (a.cmd == IOMT_CMD_NONE) return;
  Serial.printf("# node %u nhan lenh %u arg %u\n", v.id, a.cmd, a.arg);
  if (a.cmd == IOMT_CMD_SET_PERIOD && a.arg > 0) v.periodS = a.arg;
  if (a.cmd == IOMT_CMD_LED_BLINK || a.cmd == IOMT_CMD_BUZZER_ON) {
    for (int i = 0; i < (a.arg ? a.arg : 3) && i < 10; i++) {
      digitalWrite(PIN_LED, HIGH); delay(100); digitalWrite(PIN_LED, LOW); delay(100);
    }
  }
  v.cmdDone = true;
}

// Phát rồi chờ ACK. Gửi lại y nguyên tối đa 3 lần. deadline = 0: không hạn chót (chế độ free).
bool sendReliable(VNode& v, const uint8_t* fr, size_t len, uint16_t fcnt, uint32_t deadline) {
  static uint8_t buf[256];
  for (int attempt = 1; attempt <= 3; attempt++) {
    if (deadline && (int32_t)(deadline - millis()) < 250) return false;   // không kịp phát + nhận ACK trong khe
    radio.transmit(fr, len);
    uint32_t until = millis() + ACK_WAIT_MS;
    if (deadline && (int32_t)(deadline - until) < 0) until = deadline;
    for (;;) {
      size_t n = receiveUntil(until, buf, nullptr);
      if (n == 0) break;
      iomt_ack_t a;
      if (iomt_parse_ack(buf, n, v.key, v.id, fcnt, &a)) {
        Serial.printf("# node %u ACK fcnt %u, rssi %.0f dBm\n", v.id, fcnt, radio.getRSSI());
        handleAck(v, a);
        return true;
      }
    }
    Serial.printf("# node %u khong co ACK fcnt %u (lan %d)\n", v.id, fcnt, attempt);
    if (!deadline) delay(random(500, 2000) * attempt);                    // free: lùi ngẫu nhiên rồi gửi lại
  }
  return false;
}

// ----------------------------------------------------------------- gói tin
bool sendHello(VNode& v, uint32_t deadline) {
  uint8_t fr[IOMT_HELLO_LEN];
  iomt_build_hello(fr, v.key, v.id, esp_random(), 1);
  v.joined = sendReliable(v, fr, sizeof(fr), 0, deadline);
  if (v.joined) v.fcnt = 0;
  return v.joined;
}

bool sendData(VNode& v, bool alarm, uint32_t deadline) {
  iomt_summary_t s;
  bool walking = random(100) < 70;
  if (walking) v.steps += random(40, 80);
  s.flags = (alarm ? IOMT_FLAG_FALL : 0) | (v.cmdDone ? IOMT_FLAG_CMD_DONE : 0);
  s.activity = walking ? IOMT_ACT_WALKING : IOMT_ACT_STANDING;
  s.steps = v.steps;
  s.load_left = random(100, 140);
  s.load_right = random(100, 140);
  s.left_share = random(45, 56);
  s.heel_share = random(40, 56);
  s.sway = random(10, 21);
  s.peak_acc = alarm ? random(25, 40) : random(10, 15);
  s.battery = 90;
  v.fcnt++;
  if (v.fcnt == 0) v.fcnt = 1;                    // 0 dành cho HELLO
  uint8_t fr[IOMT_DATA_LEN];
  iomt_build_data(fr, v.key, v.id, v.fcnt, &s, alarm);
  bool ok = sendReliable(v, fr, sizeof(fr), v.fcnt, deadline);
  if (ok && (s.flags & IOMT_FLAG_CMD_DONE)) v.cmdDone = false;
  return ok;
}

bool buttonPressed() {
  static uint32_t last = 0;
  if (digitalRead(PIN_BUTTON) == LOW && millis() - last > 1000) {
    last = millis();
    return true;
  }
  return false;
}

// ----------------------------------------------------------------- chế độ free
void runFree() {
  if (buttonPressed()) {
    Serial.println("# nut BOOT: node 2 gui ALARM nga");
    sendData(vn[0], true, 0);
  }
  for (auto& v : vn) {
    if ((int32_t)(millis() - v.nextAt) < 0) continue;
    v.nextAt += v.periodS * 1000UL;
    if (v.joined) sendData(v, false, 0);
    else if (!sendHello(v, 0)) v.nextAt = millis() + random(5000, 10000);   // chưa vào mạng: thử lại sớm
  }
}

// ----------------------------------------------------------------- chế độ tdma
// Mốc t = 0 là lúc nhận xong beacon. Khe k: từ k*slot_ms tới (k+1)*slot_ms. Chờ thêm 30 ms đầu khe.
void runTdma() {
  static uint8_t buf[256];
  if (buttonPressed()) alarmPending = true;
  uint32_t tRx;
  size_t n = receiveUntil(millis() + 1000, buf, &tRx);
  iomt_beacon_t b;
  if (n == 0 || !iomt_parse_beacon(buf, n, NET_KEY, &b)) return;
  Serial.printf("# beacon %u: %u khe node, %u khe tu do, %u ms/khe\n", b.seq, b.n_slots, b.free_slots, b.slot_ms);
  for (auto& v : vn) {
    uint8_t slot = v.id;
    if (slot > b.n_slots) continue;
    uint32_t start = tRx + slot * b.slot_ms + 30, end = tRx + (slot + 1) * b.slot_ms;
    while ((int32_t)(millis() - start) < 0) delay(1);
    if (!v.joined) sendHello(v, end);
    else sendData(v, false, end);
  }
  if (alarmPending && b.free_slots) {             // ALARM ở một khe tự do chọn ngẫu nhiên
    uint8_t slot = b.n_slots + 1 + random(b.free_slots);
    uint32_t start = tRx + slot * b.slot_ms + 30, end = tRx + (slot + 1) * b.slot_ms;
    while ((int32_t)(millis() - start) < 0) delay(1);
    Serial.println("# node 2 gui ALARM nga o khe tu do");
    if (sendData(vn[0], true, end)) alarmPending = false;
  }
}

// ----------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  Serial.printf("# NODE GIA LoRa: %d lot giay, id %d..%d, che do %s\n", N_VIRT, FIRST_ID, FIRST_ID + N_VIRT - 1,
                CHANNEL_MODE == MODE_TDMA ? "tdma" : "free");
  Serial.println(iomt_selftest() ? "# iomt_packet selftest OK" : "# iomt_packet selftest SAI");

  int16_t st = radio.begin(LORA_FREQ_MHZ, LORA_BW_KHZ, LORA_SF, LORA_CR, LORA_SYNC_WORD, LORA_POWER_DBM,
                           LORA_PREAMBLE);
  if (st != RADIOLIB_ERR_NONE) {
    for (;;) { Serial.printf("# LOI Ra-02 ma %d\n", st); delay(2000); }
  }
  radio.setCRC(true);
  radio.setPacketReceivedAction(onDio0);

  randomSeed(esp_random());
  for (int i = 0; i < N_VIRT; i++) {
    VNode& v = vn[i];
    v = {};
    v.id = FIRST_ID + i;
    memset(v.key, v.id, 16);
    v.periodS = PERIOD_S;
    v.nextAt = millis() + 1000 + i * (PERIOD_S * 1000UL / N_VIRT);   // HELLO lệch nhau, không phát cùng lúc
  }
}

void loop() {
#if CHANNEL_MODE == MODE_TDMA
  runTdma();
#else
  runFree();
  delay(5);
#endif
}
