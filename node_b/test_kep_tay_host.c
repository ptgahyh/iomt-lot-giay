/*
  Thử phần logic của kẹp tay trên máy tính (không cần ESP32):
    gcc -Wall -Wextra -Ikep_tay_mqtt test_kep_tay_host.c -o t && ./t
  Chạy "./t --in-mau" để in các dòng JSON mẫu (test_kep_tay_gateway.py đưa chúng vào gateway thật).
*/
#include "kep_tay_logic.h"

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("SAI dòng %d: %s\n", __LINE__, #c); } } while (0)

static const char* tele(uint32_t fcnt, int finger, int hrv, int hr, int sv, int spo2, int batt) {
  static char buf[96];
  kt_reading_t r = {fcnt, finger, hrv, hr, sv, spo2, batt};
  if (kt_telemetry_json(buf, sizeof(buf), &r) < 0) return "LOI";
  return buf;
}

int main(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "--in-mau")) {
    puts(tele(12, 1, 1, 78, 1, 97, 85));
    puts(tele(13, 1, 1, 80, 0, 0, -1));
    puts(tele(14, 0, 1, 80, 1, 97, -1));
    puts(tele(15, 1, 1, 82, 1, 88, -1));
    char a[40];
    kt_ack_json(a, sizeof(a), 3, 1);
    puts(a);
    return 0;
  }

  /* đúng từng ký tự với ví dụ trong docs/protocol.md mục 8 */
  CHECK(!strcmp(tele(12, 1, 1, 78, 1, 97, 85), "{\"fcnt\":12,\"hr\":78,\"spo2\":97,\"finger\":true,\"batt\":85}"));
  /* không đo pin: bỏ batt; spo2 chưa ra: bỏ spo2 */
  CHECK(!strcmp(tele(13, 1, 1, 80, 0, 0, -1), "{\"fcnt\":13,\"hr\":80,\"finger\":true}"));
  /* không có ngón tay: không gửi hr/spo2 dù thuật toán báo hợp lệ */
  CHECK(!strcmp(tele(14, 0, 1, 80, 1, 97, -1), "{\"fcnt\":14,\"finger\":false}"));
  CHECK(!strcmp(tele(4000000000u, 1, 1, 220, 1, 100, 100),
                "{\"fcnt\":4000000000,\"hr\":220,\"spo2\":100,\"finger\":true,\"batt\":100}"));
  /* bộ đệm quá nhỏ thì báo lỗi, không ghi tràn */
  {
    char small[20];
    kt_reading_t r = {12, 1, 1, 78, 1, 97, 85};
    CHECK(kt_telemetry_json(small, sizeof(small), &r) == -1);
  }

  char a[40];
  CHECK(kt_ack_json(a, sizeof(a), 3, 1) > 0 && !strcmp(a, "{\"seq\":3,\"ok\":true}"));
  CHECK(kt_ack_json(a, sizeof(a), 70000, 0) > 0 && !strcmp(a, "{\"seq\":70000,\"ok\":false}"));

  CHECK(!kt_hr_plausible(29) && kt_hr_plausible(30) && kt_hr_plausible(220) && !kt_hr_plausible(221));
  CHECK(!kt_hr_plausible(-999));
  CHECK(!kt_spo2_plausible(69) && kt_spo2_plausible(70) && kt_spo2_plausible(100) && !kt_spo2_plausible(101));

  /* trung vị nhịp tim: 5 số lẻ, ít hơn 5 số, số chẵn lấy phần tử giữa sau sắp xếp, rỗng */
  {
    int a5[5] = {125, 62, 88, 83, 71};
    int a3[3] = {70, 90, 80};
    int a2[2] = {60, 100};
    CHECK(kt_hr_median(a5, 5) == 83);
    CHECK(kt_hr_median(a3, 3) == 80);
    CHECK(kt_hr_median(a2, 2) == 100);
    CHECK(kt_hr_median(a5, 1) == 125);
    CHECK(kt_hr_median(a5, 0) == 0);
    CHECK(a5[0] == 125 && a5[1] == 62);   /* không làm thay đổi mảng gốc */
  }

  /* nhịp tim ổn định: cần >= 3 số, 3 số gần nhất lệch <= 15 */
  {
    int ok3[3] = {80, 88, 95};      /* lệch đúng 15: ổn định */
    int bad3[3] = {80, 88, 96};     /* lệch 16: chưa ổn định */
    int mix[5] = {214, 100, 90, 85, 88};   /* số rác cũ không ảnh hưởng, chỉ xét 3 số cuối */
    CHECK(kt_hr_stable(ok3, 3));
    CHECK(!kt_hr_stable(bad3, 3));
    CHECK(!kt_hr_stable(ok3, 2));
    CHECK(kt_hr_stable(mix, 5));
    CHECK(!kt_hr_stable(mix, 3));   /* {214,100,90} */
  }

  kt_cmd_t c;
  /* đúng dạng gateway gửi (json.dumps của Python có khoảng trắng) */
  CHECK(kt_parse_cmd("{\"seq\": 3, \"cmd\": \"buzzer_on\", \"arg\": 5}", &c) && c.seq == 3 && c.cmd == KT_CMD_BUZZER_ON && c.arg == 5);
  CHECK(kt_parse_cmd("{\"seq\":4,\"cmd\":\"buzzer_off\",\"arg\":0}", &c) && c.seq == 4 && c.cmd == KT_CMD_BUZZER_OFF && c.arg == 0);
  CHECK(kt_parse_cmd("{\"cmd\": \"set_period\", \"arg\": 10, \"seq\": 65535}", &c) && c.seq == 65535 && c.cmd == KT_CMD_SET_PERIOD && c.arg == 10);
  CHECK(kt_parse_cmd("{\"seq\": 7, \"cmd\": \"blink\"}", &c) && c.cmd == KT_CMD_BLINK && c.arg == 0);
  /* lệnh lạ: vẫn đọc được seq để trả ack ok=false */
  CHECK(kt_parse_cmd("{\"seq\": 8, \"cmd\": \"reboot\", \"arg\": 1}", &c) && c.seq == 8 && c.cmd == KT_CMD_UNKNOWN);
  CHECK(kt_parse_cmd("{\"seq\": 9, \"cmd\": \"buzzer_onx\"}", &c) && c.cmd == KT_CMD_UNKNOWN);
  /* JSON không dùng được */
  CHECK(!kt_parse_cmd("", &c));
  CHECK(!kt_parse_cmd("not json", &c));
  CHECK(!kt_parse_cmd("{\"cmd\": \"blink\"}", &c));
  CHECK(!kt_parse_cmd("{\"seq\": 1}", &c));
  CHECK(!kt_parse_cmd("{\"seq\": \"x\", \"cmd\": \"blink\"}", &c));
  CHECK(!kt_parse_cmd("{\"seq\": 1, \"cmd\": 5}", &c));
  CHECK(!kt_parse_cmd("{\"seq\": 1, \"cmd\": \"blink", &c));

  /* lệnh đo lúc nghỉ */
  CHECK(kt_parse_cmd("{\"seq\":5,\"cmd\":\"rest_check\",\"arg\":60}", &c) && c.seq == 5 && c.cmd == KT_CMD_REST_CHECK && c.arg == 60);
  {
    int v[6] = {97, 95, 99, 96, 98, 94};
    CHECK(kt_median(v, 5) == 97 && kt_median(v, 6) == 97 && kt_median(v, 0) == 0 && v[0] == 97);
  }
  {
    kt_rest_t s;
    char j[96];
    memset(&s, 0, sizeof(s));
    s.seq = 5;
    kt_reading_t no = {1, 0, 0, 0, 0, 0, -1};          /* chưa kẹp ngón tay */
    kt_reading_t warm = {2, 1, 0, 0, 0, 0, -1};        /* có ngón tay, chưa ra số */
    kt_reading_t a = {3, 1, 1, 80, 1, 97, -1}, b = {4, 1, 1, 76, 1, 95, -1}, d = {5, 1, 1, 78, 1, 98, -1};
    kt_rest_add(&s, &no);
    kt_rest_add(&s, &warm);
    CHECK(kt_rest_json(j, sizeof(j), &s) > 0 && !strcmp(j, "{\"seq\":5,\"n\":2,\"n_ok\":0,\"finger\":true}"));
    kt_rest_add(&s, &a);
    kt_rest_add(&s, &b);
    kt_rest_add(&s, &d);
    CHECK(kt_rest_json(j, sizeof(j), &s) > 0 &&
          !strcmp(j, "{\"seq\":5,\"n\":5,\"n_ok\":3,\"finger\":true,\"hr\":78,\"spo2\":97}"));
    memset(&s, 0, sizeof(s));
    kt_rest_add(&s, &no);
    kt_rest_add(&s, &no);
    kt_rest_add(&s, &a);
    CHECK(kt_rest_json(j, sizeof(j), &s) > 0 && !strcmp(j, "{\"seq\":0,\"n\":3,\"n_ok\":1,\"finger\":false}"));
  }

  printf("%d/%d kiểm tra đạt\n", checks - fails, checks);
  return fails ? 1 : 0;
}
