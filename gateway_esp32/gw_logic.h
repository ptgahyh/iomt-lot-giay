/*
  gw_logic.h - phần "suy nghĩ" của gateway, không đụng phần cứng:
    1. bảo mật LoRa: chặn gói cũ phát lại, nhận ra gói gửi lại do mất ACK, HELLO khi node khởi động lại
    2. lệnh đi kèm ACK cho lót giày (chờ cờ CMD_DONE, bỏ sau 3 lần)
    3. chấm điểm nguy cơ (edge computing)
    4. trạng thái ONLINE / WARNING / DISCONNECTED
  Chuyển từ bản Python cũ: security.py, lora_service.py, risk.py, monitor.py (cùng quy tắc, cùng ngưỡng).
  gw_selftest() kiểm các quy tắc này, chạy mỗi lần gateway khởi động.
*/
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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

static inline bool is_night(int hour) { return hour >= 22 || (hour >= 0 && hour < 6); }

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

// state: 0 trống, 1 nằm, 2 ngồi mép giường, 3 chưa rõ. hour = -1 nếu chưa có giờ (chưa nối Internet).
static inline void risk_bed(uint16_t state, uint16_t err_flags, int hour, Risk& r) {
  if (hour >= 0 && is_night(hour)) {
    if (state == 0) r.add(60, "roi giuong ban dem");
    else if (state == 2) r.add(35, "ngoi mep giuong ban dem");
  }
  if (err_flags & 0x03) r.add(20, "cam bien can loi");
}

static const char* const BED_STATE_NAME[] = {"EMPTY", "LYING", "SITTING_EDGE", "UNKNOWN"};
static inline const char* bed_state_name(uint16_t s) { return s < 4 ? BED_STATE_NAME[s] : "INVALID"; }

// ================================================================= 4. trạng thái node (monitor.py)
enum NodeStatus : uint8_t { ST_NEVER, ST_ONLINE, ST_WARNING, ST_DISCONNECTED };
static const char* const STATUS_NAME[] = {"NEVER_SEEN", "ONLINE", "WARNING", "DISCONNECTED"};

static inline NodeStatus status_by_age(uint32_t age_ms, uint16_t period_s, float warn_after, float lost_after) {
  float age_s = age_ms / 1000.0f;
  if (age_s > period_s * lost_after) return ST_DISCONNECTED;
  if (age_s > period_s * warn_after) return ST_WARNING;
  return ST_ONLINE;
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
  risk_bed(0, 0, 23, r);
  expect(r.score == 60, "roi giuong 23h = 60");
  r = {};
  risk_bed(0, 0, 14, r);
  expect(r.score == 0, "roi giuong 14h = 0");
  r = {};
  risk_bed(0, 0, -1, r);
  expect(r.score == 0, "chua co gio thi bo qua");

  // trạng thái
  expect(status_by_age(5000, 60, 2, 4) == ST_ONLINE, "ONLINE");
  expect(status_by_age(130000, 60, 2, 4) == ST_WARNING, "WARNING");
  expect(status_by_age(250000, 60, 2, 4) == ST_DISCONNECTED, "DISCONNECTED");
  return fail;
}
