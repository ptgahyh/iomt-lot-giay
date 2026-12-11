/*
  ban_can_modbus.ino - Node C: bàn cân thăng bằng nói Modbus RTU qua RS-485 với gateway.

  Đọc 8 HX711 cùng lúc (chung SCK), đổi ra kg, tính kg trái/phải, gót/mũi, tâm áp lực (CoP),
  rồi để sẵn vào thanh ghi. Gateway hỏi mỗi 2 s (FC03), gửi lệnh vào thanh ghi 10 (FC06).
  Lượt đo thăng bằng: gateway ghi lệnh 4 lúc bắt đầu, bàn cân cộng dồn từng mẫu (~10 mẫu/s, chưa lọc)
  khi có người đứng; thanh ghi 19..23 luôn là kết quả tính từ lúc lệnh 4 tới giờ.
  Bảng thanh ghi: docs/protocol.md mục 9.

  Lệnh gõ trong Serial Monitor (115200, chỉ khi MODBUS_QUA_USB = 0):
    in            in kg từng load cell, hệ số và các thanh ghi
    tare          trừ bì (bàn cân phải trống)
    dat T 1 5.0   hiệu chuẩn: ghi lần đặt thứ 1 của tấm Trái (T) / Phải (P), vật nặng 5,0 kg
    tinh T        tính hệ số 4 load cell tấm T từ 4 lần đặt, lưu vào flash
    heso 3 -12500 ghi thẳng hệ số của load cell 3 vào flash (dùng khi hiệu chuẩn bằng người, xem README)
  Cách hiệu chuẩn một tấm: tare, rồi đặt cùng một vật đã biết khối lượng lần lượt ở 4 chỗ khác nhau
  (gần 4 góc), mỗi chỗ gõ "dat"; xong gõ "tinh". Vì sao 4 chỗ: xem README.
*/
#include <Preferences.h>
#include "cau_hinh.h"
#include "modbus_slave.h"

// Thanh ghi
enum {
  R_KG_TRAI, R_KG_PHAI, R_TRANG_THAI, R_LOI, R_NHIP,
  R_PT_TRAI, R_COP_TS, R_COP_TP, R_KG_GOT, R_KG_MUI
};
// Kết quả lượt đo (từ lệnh 4 tới giờ), tính trên mẫu chưa lọc để thấy được độ lắc
enum { R_LUOT_N = 19, R_LUOT_PT_TRAI, R_LUOT_LAC_TP, R_LUOT_LAC_TS, R_LUOT_KG };

struct CongDon { double n, s, ss; };   // số mẫu, tổng, tổng bình phương
static CongDon luotTrai, luotTP, luotTS, luotKg;


static long raw[8];        // số đếm thô vừa đọc
static long offset_[8];    // số đếm lúc trống (trừ bì)
static float heSo[8];      // số đếm / kg
static float kg[8];        // kg sau lọc
static bool hong[8];       // HX711 không sẵn sàng quá HX_HONG_MS
static uint32_t lanSanSang[8];
static bool daTruBi = false;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static Preferences pref;

// Đọc cả 8 HX711 một lần. Trả về false nếu chưa có mẫu mới.
// HX711 nào hỏng thì bỏ qua để các HX711 còn lại vẫn đo được.
static bool docHx711() {
  uint32_t now = millis();
  bool sanSang[8];
  bool coChoDoc = false;
  for (int i = 0; i < 8; i++) {
    sanSang[i] = digitalRead(PIN_HX_DOUT[i]) == LOW;
    if (sanSang[i]) lanSanSang[i] = now;
    hong[i] = !sanSang[i] && now - lanSanSang[i] > HX_HONG_MS;
    if (!sanSang[i] && !hong[i]) return false;   // còn HX711 đang đo dở, chờ
    coChoDoc |= sanSang[i];
  }
  if (!coChoDoc) return false;

  long v[8] = {0};
  portENTER_CRITICAL(&mux);
  for (int b = 0; b < 24; b++) {
    digitalWrite(PIN_HX_SCK, HIGH);
    delayMicroseconds(1);
    for (int i = 0; i < 8; i++) v[i] = (v[i] << 1) | digitalRead(PIN_HX_DOUT[i]);
    digitalWrite(PIN_HX_SCK, LOW);
    delayMicroseconds(1);
  }
  digitalWrite(PIN_HX_SCK, HIGH);   // xung thứ 25: kênh A, gain 128
  delayMicroseconds(1);
  digitalWrite(PIN_HX_SCK, LOW);
  portEXIT_CRITICAL(&mux);

  for (int i = 0; i < 8; i++) {
    if (!sanSang[i]) continue;
    if (v[i] & 0x800000) v[i] |= 0xFF000000;   // số 24 bit có dấu
    raw[i] = v[i];
  }
  return true;
}

// Trung bình n mẫu (raw - offset) của 8 load cell. Trả về false nếu quá 2 s chưa đủ mẫu.
static bool trungBinh(int n, double out[8], bool truOffset) {
  double s[8] = {0};
  int dem = 0;
  uint32_t t0 = millis();
  while (dem < n) {
    if (millis() - t0 > 2000) return false;
    if (!docHx711()) { delay(1); continue; }
    for (int i = 0; i < 8; i++) s[i] += raw[i] - (truOffset ? offset_[i] : 0);
    dem++;
  }
  for (int i = 0; i < 8; i++) out[i] = s[i] / n;
  return true;
}

static void truBi() {
  double tb[8];
  daTruBi = trungBinh(10, tb, false);
  if (daTruBi) {
    for (int i = 0; i < 8; i++) {
      offset_[i] = lround(tb[i]);
      kg[i] = 0;
    }
  }
#if !MODBUS_QUA_USB   // chế độ USB: cổng Serial đang là đường Modbus, không in chữ
  Serial.println(daTruBi ? "Tru bi xong" : "Tru bi LOI: HX711 khong tra so");
#endif
}

static uint16_t kgReg(float x) {   // kg -> đơn vị 0,1 kg, không âm
  if (x <= 0) return 0;
  return x > 6553 ? 65535 : (uint16_t)lroundf(x * 10);
}

static float tong(const int o[4]) {
  return kg[o[0]] + kg[o[1]] + kg[o[2]] + kg[o[3]];
}

static void capNhatThanhGhi() {
  float trai = tong(O_TRAI), phai = tong(O_PHAI), got = tong(O_GOT), mui = tong(O_MUI);
  float tc = trai + phai;
  bool coNguoi = tc >= NGUONG_CO_NGUOI_KG;
  uint16_t loi = 0;
  for (int k = 0; k < 4; k++) {
    if (hong[O_TRAI[k]]) loi |= 1;
    if (hong[O_PHAI[k]]) loi |= 2;
  }
  if (!daTruBi) loi |= 4;

  reg[R_KG_TRAI] = kgReg(trai);
  reg[R_KG_PHAI] = kgReg(phai);
  reg[R_TRANG_THAI] = loi ? 3 : (coNguoi ? 1 : 0);
  reg[R_LOI] = loi;
  reg[R_PT_TRAI] = coNguoi ? (uint16_t)lroundf(constrain(trai / tc, 0.f, 1.f) * 1000) : 0;
  // CoP tính theo phần nghìn, số có dấu gửi dạng bù 2:
  //   trước-sau: -1000 toàn bộ lực ở gót, +1000 toàn bộ ở mũi
  //   trái-phải: -1000 toàn bộ ở tấm trái, +1000 toàn bộ ở tấm phải
  reg[R_COP_TS] = coNguoi ? (uint16_t)(int16_t)lroundf(constrain((mui - got) / tc, -1.f, 1.f) * 1000) : 0;
  reg[R_COP_TP] = coNguoi ? (uint16_t)(int16_t)lroundf(constrain((phai - trai) / tc, -1.f, 1.f) * 1000) : 0;
  reg[R_KG_GOT] = kgReg(got);
  reg[R_KG_MUI] = kgReg(mui);
}

static void cong(CongDon& c, double x) { c.n++; c.s += x; c.ss += x * x; }
static double trungBinhCD(const CongDon& c) { return c.n ? c.s / c.n : 0; }
static double lechChuan(const CongDon& c) {
  if (c.n < 2) return 0;
  double m = c.s / c.n, v = c.ss / c.n - m * m;
  return v > 0 ? sqrt(v) : 0;
}

static void batDauLuot() { luotTrai = luotTP = luotTS = luotKg = {}; }

// Mỗi mẫu mới: cộng vào lượt đo nếu có người đứng. Dùng kg chưa lọc EMA, vì bộ lọc làm mất phần lắc nhanh.
static void congMauLuot() {
  float k[8];
  for (int i = 0; i < 8; i++) k[i] = hong[i] ? kg[i] : (raw[i] - offset_[i]) / heSo[i];
  float trai = k[O_TRAI[0]] + k[O_TRAI[1]] + k[O_TRAI[2]] + k[O_TRAI[3]];
  float phai = k[O_PHAI[0]] + k[O_PHAI[1]] + k[O_PHAI[2]] + k[O_PHAI[3]];
  float got = k[O_GOT[0]] + k[O_GOT[1]] + k[O_GOT[2]] + k[O_GOT[3]];
  float mui = k[O_MUI[0]] + k[O_MUI[1]] + k[O_MUI[2]] + k[O_MUI[3]];
  float tc = trai + phai;
  if (tc < NGUONG_CO_NGUOI_KG) return;
  cong(luotTrai, trai / tc * 1000);
  cong(luotTP, (phai - trai) / tc * 1000);
  cong(luotTS, (mui - got) / tc * 1000);
  cong(luotKg, tc);
  reg[R_LUOT_N] = luotKg.n > 65535 ? 65535 : (uint16_t)luotKg.n;
  reg[R_LUOT_PT_TRAI] = (uint16_t)lround(trungBinhCD(luotTrai));
  reg[R_LUOT_LAC_TP] = (uint16_t)lround(lechChuan(luotTP));
  reg[R_LUOT_LAC_TS] = (uint16_t)lround(lechChuan(luotTS));
  reg[R_LUOT_KG] = kgReg(trungBinhCD(luotKg));
}

static void xuLyLenh() {
  coLenhMoi = false;
  if (reg[REG_LENH] == 3) truBi();
  if (reg[REG_LENH] == 4) {
    batDauLuot();
    for (int i = R_LUOT_N; i <= R_LUOT_KG; i++) reg[i] = 0;
  }
  // 1 tắt còi, 2 bật còi: bàn cân không có còi, chỉ nhận rồi bỏ qua
  reg[REG_LENH] = 0;
}

// ---------------- Hiệu chuẩn
// Mỗi lần đặt vật W kg, 4 load cell của tấm cho 4 số đếm d1..d4 (đã trừ bì).
// Tổng kg phải bằng W: d1*g1 + d2*g2 + d3*g3 + d4*g4 = W, với g = 1/hệ số.
// 4 lần đặt ở 4 chỗ khác nhau -> 4 phương trình, giải ra g1..g4.
static double datD[2][4][4];   // [tấm][lần đặt][load cell]
static double datW[2][4];
static bool daDat[2][4];

static const int* oCuaTam(int t) { return t == 0 ? O_TRAI : O_PHAI; }

static void lenhDat(int t, int lan, float w) {
  double tb[8];
  if (!trungBinh(20, tb, true)) {
    Serial.println("LOI: HX711 khong tra so");
    return;
  }
  for (int k = 0; k < 4; k++) datD[t][lan][k] = tb[oCuaTam(t)[k]];
  datW[t][lan] = w;
  daDat[t][lan] = true;
  Serial.printf("Da ghi lan %d tam %c, %.2f kg: %.0f %.0f %.0f %.0f\n", lan + 1, t ? 'P' : 'T', w,
                datD[t][lan][0], datD[t][lan][1], datD[t][lan][2], datD[t][lan][3]);
}

static void lenhTinh(int t) {
  double a[4][5];
  double lon = 0;
  for (int r = 0; r < 4; r++) {
    if (!daDat[t][r]) {
      Serial.printf("LOI: chua co lan dat %d\n", r + 1);
      return;
    }
    for (int k = 0; k < 4; k++) {
      a[r][k] = datD[t][r][k];
      lon = max(lon, fabs(a[r][k]));
    }
    a[r][4] = datW[t][r];
  }
  // Khử Gauss, chọn phần tử chốt lớn nhất trong cột
  for (int c = 0; c < 4; c++) {
    int p = c;
    for (int r = c + 1; r < 4; r++)
      if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
    if (fabs(a[p][c]) < 1e-6 * lon) {
      Serial.println("LOI: 4 cho dat qua giong nhau, dat lai o 4 goc khac nhau");
      return;
    }
    for (int k = 0; k < 5; k++) std::swap(a[c][k], a[p][k]);
    for (int r = 0; r < 4; r++) {
      if (r == c) continue;
      double f = a[r][c] / a[c][c];
      for (int k = c; k < 5; k++) a[r][k] -= f * a[c][k];
    }
  }
  for (int k = 0; k < 4; k++) {
    double g = a[k][4] / a[k][k];
    if (fabs(g) < 1e-12) {
      Serial.println("LOI: ket qua vo ly, kiem tra day load cell");
      return;
    }
    heSo[oCuaTam(t)[k]] = 1.0 / g;
  }
  pref.putBytes("heso", heSo, sizeof(heSo));
  for (int r = 0; r < 4; r++) daDat[t][r] = false;
  Serial.printf("Da luu he so tam %c: %.0f %.0f %.0f %.0f\n", t ? 'P' : 'T', heSo[oCuaTam(t)[0]],
                heSo[oCuaTam(t)[1]], heSo[oCuaTam(t)[2]], heSo[oCuaTam(t)[3]]);
}

static void lenhIn() {
  for (int i = 0; i < 8; i++)
    Serial.printf("O%d: %6.2f kg  he so %8.0f%s\n", i, kg[i], heSo[i], hong[i] ? "  HONG" : "");
  Serial.print("Thanh ghi 0-23:");
  for (int i = 0; i < N_REG; i++) Serial.printf(" %u", reg[i]);
  Serial.println();
}

static void docLenhSerial() {
  static String dong;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch != '\n' && ch != '\r') {
      if (dong.length() < 40) dong += ch;
      continue;
    }
    dong.trim();
    char tam = 0;
    int lan = 0;
    float w = 0;
    if (dong == "in") lenhIn();
    else if (dong == "tare") truBi();
    else if (sscanf(dong.c_str(), "dat %c %d %f", &tam, &lan, &w) == 3 && (tam == 'T' || tam == 'P') && lan >= 1 && lan <= 4 && w > 0)
      lenhDat(tam == 'P', lan - 1, w);
    else if (sscanf(dong.c_str(), "tinh %c", &tam) == 1 && (tam == 'T' || tam == 'P'))
      lenhTinh(tam == 'P');
    else if (sscanf(dong.c_str(), "heso %d %f", &lan, &w) == 2 && lan >= 0 && lan <= 7 && fabs(w) > 1) {
      heSo[lan] = w;
      pref.putBytes("heso", heSo, sizeof(heSo));
      Serial.printf("Da luu he so O%d = %.0f\n", lan, w);
    } else if (dong.length())
      Serial.println("Lenh: in | tare | dat T|P 1-4 kg | tinh T|P | heso 0-7 so");
    dong = "";
  }
}

void setup() {
  pinMode(PIN_HX_SCK, OUTPUT);
  digitalWrite(PIN_HX_SCK, LOW);
  for (int i = 0; i < 8; i++) {
    pinMode(PIN_HX_DOUT[i], INPUT);
    lanSanSang[i] = millis();
  }

  pref.begin("bancan", false);
  if (pref.getBytes("heso", heSo, sizeof(heSo)) != sizeof(heSo))
    memcpy(heSo, HE_SO_MAC_DINH, sizeof(heSo));

#if MODBUS_QUA_USB
  Serial.begin(MB_BAUD);
  Serial.setDebugOutput(false);
  delay(1000);
  truBi();
  mbBegin(Serial, -1);
#else
  Serial.begin(115200);
  Serial2.begin(MB_BAUD, SERIAL_8N1, PIN_RS485_RX, PIN_RS485_TX);
  delay(1000);
  truBi();
  mbBegin(Serial2, PIN_RS485_DE);
  Serial.printf("Ban can Modbus dia chi %d, %d baud. Go \"in\" de xem so do.\n", MB_DIA_CHI, MB_BAUD);
#endif
  capNhatThanhGhi();
}

void loop() {
  mbPoll();
  if (docHx711()) {
    for (int i = 0; i < 8; i++)
      if (!hong[i]) kg[i] += HE_SO_LOC * ((raw[i] - offset_[i]) / heSo[i] - kg[i]);
    reg[R_NHIP]++;
    capNhatThanhGhi();
    congMauLuot();
  }
  if (coLenhMoi) xuLyLenh();
#if !MODBUS_QUA_USB
  docLenhSerial();
#endif
}
