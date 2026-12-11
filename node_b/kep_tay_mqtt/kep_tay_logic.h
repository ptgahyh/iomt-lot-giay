/*
  kep_tay_logic.h - phần không phụ thuộc phần cứng của kẹp tay: tạo JSON gửi đi, đọc JSON lệnh.
  C thuần, dùng chung cho firmware và bài thử trên máy tính (node_b/test_kep_tay_host.c).
  Định dạng: docs/protocol.md mục 8.
*/
#ifndef IOMT_KEP_TAY_LOGIC_H
#define IOMT_KEP_TAY_LOGIC_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  uint32_t fcnt;
  int finger;        /* 1 = có ngón tay */
  int hr_valid, hr;  /* nhịp tim, lần/phút */
  int spo2_valid, spo2;
  int batt;          /* %, <0 = không đo */
} kt_reading_t;

/* {"fcnt":12,"hr":78,"spo2":97,"finger":true,"batt":85}
   Không có ngón tay hoặc thuật toán chưa ra số: bỏ hẳn trường hr/spo2 (gateway chỉ nhận số). */
static inline int kt_telemetry_json(char* out, size_t cap, const kt_reading_t* r) {
  int n = snprintf(out, cap, "{\"fcnt\":%lu", (unsigned long)r->fcnt);
  if (r->finger && r->hr_valid && n < (int)cap) n += snprintf(out + n, cap - n, ",\"hr\":%d", r->hr);
  if (r->finger && r->spo2_valid && n < (int)cap) n += snprintf(out + n, cap - n, ",\"spo2\":%d", r->spo2);
  if (n < (int)cap) n += snprintf(out + n, cap - n, ",\"finger\":%s", r->finger ? "true" : "false");
  if (r->batt >= 0 && n < (int)cap) n += snprintf(out + n, cap - n, ",\"batt\":%d", r->batt);
  if (n < (int)cap) n += snprintf(out + n, cap - n, "}");
  return n < (int)cap ? n : -1;
}

static inline int kt_ack_json(char* out, size_t cap, long seq, int ok) {
  int n = snprintf(out, cap, "{\"seq\":%ld,\"ok\":%s}", seq, ok ? "true" : "false");
  return n < (int)cap ? n : -1;
}

/* Số liệu có hợp lý về sinh lý không (thuật toán của hãng đôi khi ra số vô nghĩa khi ngón tay động). */
static inline int kt_hr_plausible(int hr) { return hr >= 30 && hr <= 220; }
static inline int kt_spo2_plausible(int s) { return s >= 70 && s <= 100; }

/* Trung vị của n số nhịp tim gần nhất (n <= 5). Thuật toán của hãng cho số nhảy giữa các chu kỳ
   (đo thử: 60..125), lấy trung vị 5 chu kỳ thì ổn định hơn. n <= 0 trả 0. */
static inline int kt_hr_median(const int* v, int n) {
  int t[5];
  if (n <= 0) return 0;
  if (n > 5) n = 5;
  for (int i = 0; i < n; i++) t[i] = v[i];
  for (int i = 0; i < n; i++)
    for (int j = i + 1; j < n; j++)
      if (t[j] < t[i]) { int x = t[i]; t[i] = t[j]; t[j] = x; }
  return t[n / 2];
}

/* Nhịp tim có ổn định không: 3 giá trị thô gần nhất (n >= 3) lệch nhau không quá 15 lần/phút.
   Số nhảy loạn (ngón tay chưa yên) thì không gửi. */
static inline int kt_hr_stable(const int* v, int n) {
  if (n < 3) return 0;
  int lo = v[n - 1], hi = v[n - 1];
  for (int i = n - 3; i < n; i++) {
    if (v[i] < lo) lo = v[i];
    if (v[i] > hi) hi = v[i];
  }
  return hi - lo <= 15;
}

/* Lệnh "đo lúc nghỉ" (rest_check): gom các chu kỳ 5 s trong arg giây, gửi 1 kết quả lên iomt/wrist/<id>/rest:
     {"seq":7,"n":12,"n_ok":9,"finger":true,"hr":78,"spo2":97}
   n: số chu kỳ; n_ok: số chu kỳ có ngón tay và ra ít nhất 1 số hợp lệ.
   hr, spo2: trung vị các chu kỳ hợp lệ, chỉ gửi khi có ít nhất 3 số.
   finger: ngón tay có trên cảm biến ít nhất nửa số chu kỳ. */
#define KT_REST_MAX 60     /* tối đa 60 chu kỳ = 300 s */

typedef struct {
  long seq;
  int n, n_ok, n_finger, n_hr, n_spo2;
  int hr[KT_REST_MAX], spo2[KT_REST_MAX];
} kt_rest_t;

static inline void kt_rest_add(kt_rest_t* s, const kt_reading_t* r) {
  if (s->n >= KT_REST_MAX) return;
  s->n++;
  if (!r->finger) return;
  s->n_finger++;
  if (r->hr_valid) s->hr[s->n_hr++] = r->hr;
  if (r->spo2_valid) s->spo2[s->n_spo2++] = r->spo2;
  if (r->hr_valid || r->spo2_valid) s->n_ok++;
}

/* Trung vị n số (n <= KT_REST_MAX), không đổi mảng gốc. Số chẵn: lấy phần tử giữa phía trên. */
static inline int kt_median(const int* v, int n) {
  int t[KT_REST_MAX];
  if (n <= 0) return 0;
  if (n > KT_REST_MAX) n = KT_REST_MAX;
  for (int i = 0; i < n; i++) {
    int x = v[i], j = i;
    for (; j > 0 && t[j - 1] > x; j--) t[j] = t[j - 1];
    t[j] = x;
  }
  return t[n / 2];
}

static inline int kt_rest_json(char* out, size_t cap, const kt_rest_t* s) {
  int n = snprintf(out, cap, "{\"seq\":%ld,\"n\":%d,\"n_ok\":%d,\"finger\":%s", s->seq, s->n, s->n_ok,
                   s->n_finger * 2 >= s->n && s->n_finger > 0 ? "true" : "false");
  if (s->n_hr >= 3 && n < (int)cap) n += snprintf(out + n, cap - n, ",\"hr\":%d", kt_median(s->hr, s->n_hr));
  if (s->n_spo2 >= 3 && n < (int)cap) n += snprintf(out + n, cap - n, ",\"spo2\":%d", kt_median(s->spo2, s->n_spo2));
  if (n < (int)cap) n += snprintf(out + n, cap - n, "}");
  return n < (int)cap ? n : -1;
}

enum { KT_CMD_UNKNOWN = 0, KT_CMD_BUZZER_ON, KT_CMD_BUZZER_OFF, KT_CMD_SET_PERIOD, KT_CMD_BLINK, KT_CMD_REST_CHECK };

typedef struct {
  long seq;
  int cmd;
  long arg;
} kt_cmd_t;

/* Tìm "key" trong JSON phẳng, trả con trỏ tới giá trị (sau dấu hai chấm, đã bỏ khoảng trắng). */
static inline const char* kt_find(const char* json, const char* key) {
  char pat[24];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char* p = strstr(json, pat);
  if (!p) return NULL;
  p += strlen(pat);
  while (*p == ' ' || *p == '\t') p++;
  if (*p != ':') return NULL;
  p++;
  while (*p == ' ' || *p == '\t') p++;
  return p;
}

/* Đọc lệnh {"seq": 3, "cmd": "buzzer_on", "arg": 5}. Trả 1 nếu có seq và cmd (cmd lạ vẫn trả 1,
   với cmd = KT_CMD_UNKNOWN, để firmware trả ack ok=false). Trả 0 nếu JSON không dùng được. */
static inline int kt_parse_cmd(const char* json, kt_cmd_t* c) {
  const char* s = kt_find(json, "seq");
  const char* m = kt_find(json, "cmd");
  if (!s || !m || *m != '"') return 0;
  char* end;
  c->seq = strtol(s, &end, 10);
  if (end == s) return 0;
  m++;
  const char* q = strchr(m, '"');
  if (!q) return 0;
  size_t len = (size_t)(q - m);
  c->cmd = KT_CMD_UNKNOWN;
  if (len == 9 && !strncmp(m, "buzzer_on", 9)) c->cmd = KT_CMD_BUZZER_ON;
  else if (len == 10 && !strncmp(m, "buzzer_off", 10)) c->cmd = KT_CMD_BUZZER_OFF;
  else if (len == 10 && !strncmp(m, "set_period", 10)) c->cmd = KT_CMD_SET_PERIOD;
  else if (len == 5 && !strncmp(m, "blink", 5)) c->cmd = KT_CMD_BLINK;
  else if (len == 10 && !strncmp(m, "rest_check", 10)) c->cmd = KT_CMD_REST_CHECK;
  const char* a = kt_find(json, "arg");
  c->arg = a ? strtol(a, NULL, 10) : 0;
  return 1;
}

#endif
