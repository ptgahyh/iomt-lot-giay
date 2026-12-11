/*
  gw_logic.h - phần "suy nghĩ" của gateway, không đụng phần cứng:
    1. bảo mật LoRa: chặn gói cũ phát lại, nhận ra gói gửi lại do mất ACK, HELLO khi node khởi động lại
    2. lệnh đi kèm ACK cho lót giày (chờ cờ CMD_DONE, bỏ sau 3 lần)
    3. chấm điểm nguy cơ (edge computing)
    4. trạng thái ONLINE / WARNING / DISCONNECTED
    5. edge ghép nhiều node: lượt đo bàn cân 30 s, hiệu chỉnh lót giày theo bàn cân,
       chỉ chấm SpO2/nhịp tim khi lót giày cùng người bệnh báo đang nghỉ
  Chuyển từ bản Python cũ: security.py, lora_service.py, risk.py, monitor.py (cùng quy tắc, cùng ngưỡng).
  gw_selftest() kiểm các quy tắc này, chạy mỗi lần gateway khởi động.
*/
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

// ================================================================= 1. bảo mật LoRa (protocol.md mục 5)
// fcnt "mới hơn" theo kiểu quay vòng 16 bit (giống số thứ tự TCP)
static inline bool fcnt_newer(uint16_t n, uint16_t last) {
  uint16_t d = (uint16_t)(n - last);
  return d != 0 && d < 0x8000;
}

#define NONCE_KEEP 8   // nhớ 8 nonce HELLO gần nhất mỗi node (bản Python nhớ tất cả trong SQLite)

struct SecState {      // lưu vào bộ nhớ NVS để khởi động lại gateway không mở lỗ hổng
  uint8_t has_fcnt;
  uint8_t has_nonce;
  uint16_t last_fcnt;
  uint32_t last_nonce;
  uint32_t nonces[NONCE_KEEP];
  uint8_t n_nonces;
  uint8_t nonce_pos;
};

enum Verdict : uint8_t { V_ACCEPT, V_DUPLICATE, V_UNKNOWN_NODE, V_BAD_FRAME, V_BAD_MIC, V_REPLAY, V_COUNT };
static const char* const VERDICT_NAME[V_COUNT] = {"ACCEPT", "DUPLICATE", "UNKNOWN_NODE",
                                                  "BAD_FRAME", "BAD_MIC", "REPLAY"};

// HELLO (đã đúng MIC). changed = true nếu phải lưu lại SecState.
static inline Verdict check_hello(SecState& st, uint16_t fcnt, uint32_t nonce, bool& changed) {
  changed = false;
  if (fcnt != 0) return V_BAD_FRAME;
  if (st.has_nonce && nonce == st.last_nonce && st.has_fcnt && st.last_fcnt == 0)
    return V_DUPLICATE;                                   // HELLO gửi lại vì mất ACK
  for (int i = 0; i < st.n_nonces; i++)
    if (st.nonces[i] == nonce) return V_REPLAY;           // HELLO cũ bị phát lại
  st.nonces[st.nonce_pos] = nonce;
  st.nonce_pos = (st.nonce_pos + 1) % NONCE_KEEP;
  if (st.n_nonces < NONCE_KEEP) st.n_nonces++;
  st.last_nonce = nonce;
  st.has_nonce = 1;
  st.last_fcnt = 0;
  st.has_fcnt = 1;
  changed = true;
  return V_ACCEPT;
}

// DATA / ALARM (đã đúng MIC). same_frame = gói y hệt gói được nhận lần trước.
static inline Verdict check_data(SecState& st, uint16_t fcnt, bool same_frame, bool& changed) {
  changed = false;
  if (st.has_fcnt) {
    if (fcnt == st.last_fcnt) return same_frame ? V_DUPLICATE : V_REPLAY;
    if (!fcnt_newer(fcnt, st.last_fcnt)) return V_REPLAY;
  }
  st.last_fcnt = fcnt;
  st.has_fcnt = 1;
  changed = true;
  return V_ACCEPT;
}

// ================================================================= 2. lệnh đi kèm ACK (protocol.md mục 4)
#define MAX_CMD_TRIES 3

struct PendingCmd {
  bool active;
  uint8_t cmd, arg;
  bool sent;
  uint8_t tries;
};

enum CmdOutcome : uint8_t { CO_NONE, CO_DONE, CO_FAILED };

// Gọi mỗi lần sắp trả ACK. Cập nhật lệnh theo cờ CMD_DONE, chọn lệnh gắn vào ACK.
// has_flags = false với HELLO (không có bản tóm tắt).
static inline CmdOutcome take_cmd_for_ack(PendingCmd& p, bool has_flags, uint8_t flags,
                                          uint8_t& cmd, uint8_t& arg) {
  cmd = 0;
  arg = 0;
  if (!p.active) return CO_NONE;
  if (p.sent) {
    if (has_flags && (flags & 0x10)) {                    // IOMT_FLAG_CMD_DONE
      p.active = false;
      return CO_DONE;
    }
    if (p.tries >= MAX_CMD_TRIES) {
      p.active = false;
      return CO_FAILED;
    }
  }
  p.sent = true;
  p.tries++;
  cmd = p.cmd;
  arg = p.arg;
  return CO_NONE;
}

// ================================================================= 3. chấm điểm nguy cơ (risk.py)
// ĐÂY LÀ NGƯỠNG TẠM để chạy hệ thống, chưa phải tiêu chuẩn lâm sàng. Nhóm duyệt rồi sửa ở đây.
struct Risk {
  uint8_t score;
  char reasons[160];
  void add(uint8_t points, const char* why) {
    if (points > score) score = points;
    size_t n = strlen(reasons);
    if (n && n < sizeof(reasons) - 2) { strcat(reasons, "; "); n += 2; }
    strncat(reasons, why, sizeof(reasons) - n - 1);
  }
  const char* level() const { return score >= 70 ? "ALARM" : score >= 30 ? "WARNING" : "NORMAL"; }
};

// activity: 3 = WALKING. flags theo protocol.md mục 3.
static inline void risk_insole(uint8_t flags, uint8_t activity, uint8_t left_share, Risk& r) {
  if (flags & 0x01) r.add(100, "phat hien nga");
  if (flags & 0x08) r.add(40, "nam yen qua lau");
  if (flags & 0x04) r.add(20, "cam bien lot giay loi");
  if (flags & 0x02) r.add(10, "pin lot giay yeu");
  if (activity == 3 && (left_share < 25 || left_share > 75)) {
    char s[48];
    snprintf(s, sizeof(s), "don luc lech mot ben (%u%% chan trai)", left_share);
    r.add(30, s);
  }
}

// hr / spo2 < 0 nghĩa là không có trong bản tin
static inline void risk_wrist(bool finger_off, int hr, int spo2, Risk& r) {
  if (finger_off) return;                                 // không đặt ngón tay: số liệu vô nghĩa
  char s[40];
  if (spo2 >= 0) {
    if (spo2 < 90) { snprintf(s, sizeof(s), "SpO2 thap %d%%", spo2); r.add(80, s); }
    else if (spo2 < 94) { snprintf(s, sizeof(s), "SpO2 hoi thap %d%%", spo2); r.add(40, s); }
  }
  if (hr >= 0) {
    if (hr > 130 || hr < 40) { snprintf(s, sizeof(s), "nhip tim bat thuong %d", hr); r.add(80, s); }
    else if (hr > 110 || hr < 50) { snprintf(s, sizeof(s), "nhip tim can theo doi %d", hr); r.add(40, s); }
  }
}

// Bàn cân chỉ đo khi người bệnh đứng lên lúc đầu/cuối buổi, không theo dõi liên tục,
// nên chỉ báo khi cảm biến lỗi. err_flags: bit0 HX711 trái, bit1 HX711 phải.
static inline void risk_scale(uint16_t err_flags, Risk& r) {
  if (err_flags & 0x03) r.add(20, "cam bien ban can loi");
}

// Thanh ghi 2 của bàn cân: 0 trống, 1 có người đứng, 3 có lỗi
static inline const char* scale_state_name(uint16_t s) {
  return s == 0 ? "EMPTY" : s == 1 ? "STANDING" : s == 3 ? "ERROR" : "INVALID";
}

// ================================================================= 4. trạng thái node (monitor.py)
enum NodeStatus : uint8_t { ST_NEVER, ST_ONLINE, ST_WARNING, ST_DISCONNECTED };
static const char* const STATUS_NAME[] = {"NEVER_SEEN", "ONLINE", "WARNING", "DISCONNECTED"};

static inline NodeStatus status_by_age(uint32_t age_ms, uint16_t period_s, float warn_after, float lost_after) {
  float age_s = age_ms / 1000.0f;
  if (age_s > period_s * lost_after) return ST_DISCONNECTED;
  if (age_s > period_s * warn_after) return ST_WARNING;
  return ST_ONLINE;
}

// ================================================================= 5. edge ghép nhiều node
// 5a. Lượt đo thăng bằng trên bàn cân. Người bệnh bước lên (STANDING) -> chờ 3 s cho đứng yên ->
//     gateway ra lệnh 4 (bàn cân bắt đầu cộng dồn) -> đủ 30 s thì lấy kết quả ở thanh ghi 19..23.
//     Bước xuống trước 30 s: bỏ lượt, KTV cho đo lại.
#define SCALE_SETTLE_MS 3000
#define SCALE_SESSION_MS 30000

enum ScalePhase : uint8_t { SP_IDLE, SP_SETTLE, SP_MEASURE, SP_WAIT_EMPTY };
enum ScaleAction : uint8_t { SA_NONE, SA_START, SA_DONE, SA_SHORT };
struct ScaleSession {
  ScalePhase phase;
  uint32_t t;          // lúc vào pha hiện tại (ms)
};

// Gọi mỗi lần đọc bàn cân. standing = thanh ghi 2 bằng 1.
static inline ScaleAction scale_session_step(ScaleSession& s, bool standing, uint32_t now) {
  switch (s.phase) {
    case SP_IDLE:
      if (standing) { s.phase = SP_SETTLE; s.t = now; }
      return SA_NONE;
    case SP_SETTLE:
      if (!standing) { s.phase = SP_IDLE; return SA_NONE; }
      if (now - s.t >= SCALE_SETTLE_MS) { s.phase = SP_MEASURE; s.t = now; return SA_START; }
      return SA_NONE;
    case SP_MEASURE:
      if (!standing) { s.phase = SP_IDLE; return SA_SHORT; }
      if (now - s.t >= SCALE_SESSION_MS) { s.phase = SP_WAIT_EMPTY; return SA_DONE; }
      return SA_NONE;
    default:                                              // đã có kết quả, chờ bước xuống
      if (!standing) s.phase = SP_IDLE;
      return SA_NONE;
  }
}

struct Balance {
  uint16_t n;          // số mẫu bàn cân đã cộng
  float kg, left_pct;  // kg trung bình, % trái trung bình
  float sway_ml, sway_ap, sway;   // độ lệch chuẩn CoP trái-phải, trước-sau, gộp (phần nghìn)
};

// r = thanh ghi 19..23 của bàn cân
static inline Balance balance_from_regs(const uint16_t* r) {
  Balance b;
  b.n = r[0];
  b.left_pct = r[1] / 10.0f;
  b.sway_ml = r[2];
  b.sway_ap = r[3];
  b.sway = sqrtf(b.sway_ml * b.sway_ml + b.sway_ap * b.sway_ap);
  b.kg = r[4] / 10.0f;
  return b;
}

// Lượt đầu buổi của mỗi người bệnh (lưu flash). date = yyyymmdd, 0 = chưa có giờ.
struct BalanceBase {
  uint32_t date;
  float kg, left_pct, sway;
};

// Trả true nếu đây là lượt đầu buổi trong ngày (ghi vào base). Ngược lại tính chênh so với lượt đầu buổi.
static inline bool balance_compare(BalanceBase& base, uint32_t date, const Balance& b,
                                   float& d_left, float& d_sway, float& d_kg) {
  if (base.date != date) {
    base = {date, b.kg, b.left_pct, b.sway};
    return true;
  }
  d_left = b.left_pct - base.left_pct;
  d_sway = b.sway - base.sway;
  d_kg = b.kg - base.kg;
  return false;
}

// 5b. Hiệu chỉnh lót giày theo bàn cân. FSR 2 chân nhạy khác nhau, nên tỷ số tải trái/phải của lót giày
//     lệch một hệ số k so với bàn cân. Lấy k lúc đứng yên trên bàn cân (cùng lúc), rồi nhân vào các gói sau:
//       k = [S / (100 - S)] / [L / (100 - L)]      S: % trái bàn cân, L: % trái lót giày
//       % trái đã hiệu chỉnh = 100 k L / (k L + 100 - L)
//     Chỉ nhận khi cả 2 đứng bằng 2 chân (20..80 %) và k trong 1/3..3 (lệch hơn là lót giày có vấn đề).
static inline bool calib_gain(float scale_left, float insole_left, float& k) {
  if (scale_left < 20 || scale_left > 80 || insole_left < 20 || insole_left > 80) return false;
  float g = (scale_left / (100 - scale_left)) / (insole_left / (100 - insole_left));
  if (g < 1.0f / 3 || g > 3) return false;
  k = g;
  return true;
}

static inline uint8_t calib_apply(uint8_t left_share, float k) {
  float l = left_share;
  float d = k * l + 100 - l;
  return d <= 0 ? left_share : (uint8_t)lroundf(100 * k * l / d);
}

// 5c. Người bệnh đang đi hay nghỉ, theo gói lót giày gần nhất cùng người bệnh.
//     Gói cũ hơn WARN_AFTER chu kỳ, hoặc activity 0 (chưa rõ) -> không biết.
enum RestState : uint8_t { RS_UNKNOWN, RS_RESTING, RS_WALKING };

static inline RestState rest_state(bool seen, uint8_t activity, uint32_t age_ms, uint16_t period_s, float warn_after) {
  if (!seen || activity == 0 || age_ms > period_s * warn_after * 1000) return RS_UNKNOWN;
  return activity == 3 ? RS_WALKING : RS_RESTING;
}

// SpO2/nhịp tim lúc đi bị nhiễu do cử động và nhịp tim tăng do gắng sức: không chấm.
// Không biết đang đi hay nghỉ thì vẫn chấm, để không bỏ sót SpO2 thấp thật.
static inline void risk_wrist_rest(RestState rs, bool finger_off, int hr, int spo2, Risk& r) {
  if (rs == RS_WALKING) {
    r.add(0, "dang di: khong cham SpO2/nhip tim");
    return;
  }
  risk_wrist(finger_off, hr, spo2, r);
  if (rs == RS_UNKNOWN) r.add(0, "chua ro dang di hay nghi");
}

// ================================================================= tự kiểm
// Trả về số lỗi (0 = đúng hết). In từng lỗi ra Serial qua hàm print truyền vào.
static inline int gw_selftest(void (*print)(const char*)) {
  int fail = 0;
  auto expect = [&](bool ok, const char* what) {
    if (!ok) { fail++; print(what); }
  };
  bool ch;

  // fcnt quay vòng
  expect(fcnt_newer(1, 0), "fcnt 1 > 0");
  expect(fcnt_newer(0, 0xFFFF), "fcnt quay vong 0 > 65535");
  expect(!fcnt_newer(5, 5), "fcnt 5 khong > 5");
  expect(!fcnt_newer(4, 5), "fcnt 4 khong > 5");

  // HELLO rồi DATA, gửi lại, phát lại
  SecState st = {};
  expect(check_hello(st, 0, 0xAABBCCDD, ch) == V_ACCEPT && ch, "HELLO dau tien");
  expect(check_hello(st, 0, 0xAABBCCDD, ch) == V_DUPLICATE, "HELLO gui lai = DUPLICATE");
  expect(check_hello(st, 3, 0x11111111, ch) == V_BAD_FRAME, "HELLO fcnt khac 0");
  expect(check_data(st, 1, false, ch) == V_ACCEPT, "DATA fcnt 1");
  expect(check_data(st, 1, true, ch) == V_DUPLICATE, "DATA gui lai y het");
  expect(check_data(st, 1, false, ch) == V_REPLAY, "DATA cung fcnt khac noi dung");
  expect(check_data(st, 2, false, ch) == V_ACCEPT, "DATA fcnt 2");
  expect(check_data(st, 1, false, ch) == V_REPLAY, "DATA fcnt cu");
  expect(check_hello(st, 0, 0xAABBCCDD, ch) == V_REPLAY, "HELLO cu phat lai");
  expect(check_hello(st, 0, 0x12345678, ch) == V_ACCEPT, "HELLO moi sau khoi dong lai");
  expect(check_data(st, 1, false, ch) == V_ACCEPT, "DATA fcnt 1 sau HELLO moi");

  // lệnh: gửi, node báo CMD_DONE
  PendingCmd p = {true, 2, 5, false, 0};
  uint8_t c, a;
  expect(take_cmd_for_ack(p, true, 0, c, a) == CO_NONE && c == 2 && a == 5, "lenh gan vao ACK");
  expect(take_cmd_for_ack(p, true, 0x10, c, a) == CO_DONE && c == 0 && !p.active, "CMD_DONE");
  // lệnh: node không bao giờ báo xong -> FAILED sau 3 lần
  p = {true, 1, 0, false, 0};
  take_cmd_for_ack(p, true, 0, c, a);
  take_cmd_for_ack(p, true, 0, c, a);
  take_cmd_for_ack(p, true, 0, c, a);
  expect(take_cmd_for_ack(p, true, 0, c, a) == CO_FAILED && !p.active, "CMD_FAILED sau 3 lan");

  // nguy cơ
  Risk r = {};
  risk_insole(0x01, 3, 50, r);
  expect(r.score == 100 && !strcmp(r.level(), "ALARM"), "nga = 100");
  r = {};
  risk_insole(0, 3, 80, r);
  expect(r.score == 30 && !strcmp(r.level(), "WARNING"), "lech chan = 30");
  r = {};
  risk_insole(0, 2, 80, r);
  expect(r.score == 0, "dung yen lech chan khong tinh");
  r = {};
  risk_wrist(false, 78, 88, r);
  expect(r.score == 80, "SpO2 88 = 80");
  r = {};
  risk_wrist(true, 200, 70, r);
  expect(r.score == 0, "khong dat ngon tay = 0");
  r = {};
  risk_scale(0x02, r);
  expect(r.score == 20, "ban can loi HX711 = 20");
  r = {};
  risk_scale(0x04, r);
  expect(r.score == 0, "chua tru bi khong tinh diem");
  expect(!strcmp(scale_state_name(1), "STANDING"), "trang thai 1 = STANDING");

  // trạng thái
  expect(status_by_age(5000, 60, 2, 4) == ST_ONLINE, "ONLINE");
  expect(status_by_age(130000, 60, 2, 4) == ST_WARNING, "WARNING");
  expect(status_by_age(250000, 60, 2, 4) == ST_DISCONNECTED, "DISCONNECTED");

  // lượt đo bàn cân: bước lên, đứng 3 s, đo 30 s, bước xuống
  ScaleSession ss = {};
  expect(scale_session_step(ss, true, 1000) == SA_NONE && ss.phase == SP_SETTLE, "buoc len -> cho dung yen");
  expect(scale_session_step(ss, true, 3000) == SA_NONE, "chua du 3 s");
  expect(scale_session_step(ss, true, 4000) == SA_START, "du 3 s -> lenh 4");
  expect(scale_session_step(ss, true, 33000) == SA_NONE, "chua du 30 s");
  expect(scale_session_step(ss, true, 34000) == SA_DONE, "du 30 s -> ket qua");
  expect(scale_session_step(ss, true, 70000) == SA_NONE, "dung tiep khong do lan 2");
  expect(scale_session_step(ss, false, 72000) == SA_NONE && ss.phase == SP_IDLE, "buoc xuong");
  ss = {};
  scale_session_step(ss, true, 0);
  scale_session_step(ss, true, 3000);
  expect(scale_session_step(ss, false, 20000) == SA_SHORT, "buoc xuong truoc 30 s = do lai");
  ss = {};
  scale_session_step(ss, true, 0);
  expect(scale_session_step(ss, false, 2000) == SA_NONE && ss.phase == SP_IDLE, "buoc len roi xuong ngay");

  uint16_t r19[5] = {300, 523, 30, 40, 598};
  Balance b = balance_from_regs(r19);
  expect(b.n == 300 && fabsf(b.left_pct - 52.3f) < 0.01f && fabsf(b.sway - 50) < 0.01f &&
             fabsf(b.kg - 59.8f) < 0.01f, "doc thanh ghi 19..23");
  BalanceBase base = {};
  float dl = 0, dsw = 0, dkg = 0;
  expect(balance_compare(base, 20261212, b, dl, dsw, dkg) && base.date == 20261212, "luot dau buoi");
  Balance b2 = b;
  b2.left_pct = 55.3f;
  b2.sway = 65;
  expect(!balance_compare(base, 20261212, b2, dl, dsw, dkg) && fabsf(dl - 3) < 0.01f && fabsf(dsw - 15) < 0.01f,
         "cuoi buoi so voi dau buoi");
  expect(balance_compare(base, 20261213, b2, dl, dsw, dkg), "ngay moi = luot dau buoi moi");

  // hiệu chỉnh lót giày
  float k = 0;
  expect(calib_gain(50, 50, k) && fabsf(k - 1) < 0.001f && calib_apply(37, k) == 37, "khong lech: k = 1");
  expect(calib_gain(60, 50, k) && fabsf(k - 1.5f) < 0.001f && calib_apply(50, k) == 60, "lot giay 50 -> 60");
  expect(calib_apply(100, k) == 100 && calib_apply(0, k) == 0, "dung 1 chan van 0 / 100");
  expect(!calib_gain(95, 50, k), "dung 1 chan tren ban can: khong hieu chinh");
  expect(!calib_gain(78, 22, k), "lech qua 3 lan: khong hieu chinh");

  // chấm SpO2 theo lót giày cùng người bệnh
  expect(rest_state(true, 3, 5000, 10, 2) == RS_WALKING, "lot giay dang di");
  expect(rest_state(true, 1, 5000, 10, 2) == RS_RESTING && rest_state(true, 2, 5000, 10, 2) == RS_RESTING,
         "lot giay ngoi / dung = nghi");
  expect(rest_state(true, 3, 25000, 10, 2) == RS_UNKNOWN, "goi lot giay cu = chua ro");
  expect(rest_state(false, 0, 0, 10, 2) == RS_UNKNOWN, "chua thay lot giay = chua ro");
  r = {};
  risk_wrist_rest(RS_WALKING, false, 140, 85, r);
  expect(r.score == 0, "dang di: khong cham SpO2 85");
  r = {};
  risk_wrist_rest(RS_RESTING, false, 78, 85, r);
  expect(r.score == 80, "dang nghi: SpO2 85 = 80");
  r = {};
  risk_wrist_rest(RS_UNKNOWN, false, 78, 85, r);
  expect(r.score == 80, "chua ro: van cham SpO2 85");
  return fail;
}
