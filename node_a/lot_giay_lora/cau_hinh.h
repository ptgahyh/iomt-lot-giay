/*
  cau_hinh.h - mọi thứ cần sửa cho từng mạch nằm ở đây, không phải sửa file .ino.
*/
#pragma once
#include <stdint.h>

// ----------------------------------------------------------------- node
#define NODE_ID 1            // phải có trong sổ đăng ký của gateway (config.toml)
#define MY_SLOT 1            // khe tdma của node này (cột slot trong config.toml)
#define FW_VERSION 3

// Khóa. 0 = dùng KHÓA THỬ bên dưới (khớp gateway/config.example.toml).
// 1 = dùng keys.h do gateway/tools/genkeys.py sinh ra (chép keys.h vào thư mục này).
#define USE_KEYS_H 0

#if !USE_KEYS_H
static const uint8_t KEY[16] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
static const uint8_t NET_KEY[16] = {0x2B, 0x7E, 0x15, 0x16, 0x28, 0xAE, 0xD2, 0xA6,
                                    0xAB, 0xF7, 0x15, 0x88, 0x09, 0xCF, 0x4F, 0x3C};
#endif

// ----------------------------------------------------------------- cách dùng kênh
// Phải giống [lora].mode trong config.toml của gateway (docs/protocol.md mục 6).
#define MODE_FREE 0          // gửi lúc nào cũng được (làm trước, để thử ACK)
#define MODE_TDMA 1          // chia khe theo beacon
#define MODE_POLL 2          // gateway hỏi lần lượt
#ifndef CHANNEL_MODE
#define CHANNEL_MODE MODE_FREE
#endif

#ifndef DEFAULT_PERIOD_S
#define DEFAULT_PERIOD_S 60
#endif
// giây giữa 2 gói DATA. Demo dùng 15. Gateway đổi được bằng lệnh SET_PERIOD.

// ----------------------------------------------------------------- chân (mạch lót giày của Tuấn Nghĩa)
// 6 FSR, tất cả là ADC1 nên đọc được cả khi bật Wi-Fi.
// THỨ TỰ: gót trái, má trong trái, má ngoài trái, gót phải, má trong phải, má ngoài phải.
// Chân đã đo trên mạch thật (07/12/2026): gót T = D32, má trong T = VP (36), má ngoài T = D34,
// gót P = D33, má trong P = D35, má ngoài P = VN (39).
static const int FSR_PINS[6] = {32, 36, 34, 33, 35, 39};

// Ngưỡng đếm bước cho mạch này (điện trở kéo xuống 180 Ω). Đo ngày 07/12/2026 khi đứng, thang 0..4095:
// gót chạm đất 1480..2180, gót nhấc lên hoặc không ai mang 0..35. Mới đo lúc đứng, chưa đo lúc đi bộ.
#define GAIT_HEEL_ON 800
#define GAIT_HEEL_OFF 300

// Ra-02 (SX1278). Giống ESP32 cầu nối của gateway.
#define PIN_NSS 5
#define PIN_DIO0 26
#define PIN_RST 14
// SCK 18, MISO 19, MOSI 23 là chân SPI mặc định của ESP32, không cần khai báo.

#define PIN_LED 2            // LED có sẵn trên ESP32 DevKit
#define PIN_BUZZER -1        // chân còi, -1 = chưa gắn (lệnh còi sẽ nháy LED thay)
#define PIN_BUTTON 0         // nút BOOT: bấm = gửi ALARM (để demo báo động khi chưa có MPU6050)

// ----------------------------------------------------------------- lấy mẫu
#define SAMPLE_HZ 200        // 200 mẫu/giây mỗi kênh (chu kỳ 5 ms)

// ----------------------------------------------------------------- MPU6050 (tùy chọn)
// 1 = có gắn MPU6050 (SDA 21, SCL 22): điền peak_acc và tự gửi ALARM khi phát hiện ngã.
#ifndef HAS_MPU6050
#define HAS_MPU6050 0
#endif
#define PIN_SDA 21
#define PIN_SCL 22

// ----------------------------------------------------------------- radio
// PHẢI GIỐNG HỆT cầu nối của gateway (docs/protocol.md mục 1).
#define LORA_FREQ_MHZ 433.5
#define LORA_BW_KHZ 125.0
#define LORA_SF 7
#define LORA_CR 5            // 4/5
#define LORA_SYNC_WORD 0x12
#define LORA_POWER_DBM 14    // 25 mW. Có thể thử hạ xuống (2..14) để tiết kiệm pin sau khi đo tầm xa.
#define LORA_PREAMBLE 8

// 1 = mỗi giây in số đọc 6 cảm biến ra Serial (dòng "# F ..."), để xem và chỉnh ngưỡng.
#define DEBUG_PRINT 1
