/*
  cau_hinh.h - mọi thứ cần sửa cho gateway ESP32 nằm ở đây, không phải sửa file khác.
  KHÔNG đẩy mật khẩu Wi-Fi và token ThingsBoard thật lên GitHub.
*/
#pragma once
#include <stdint.h>

// ----------------------------------------------------------------- Wi-Fi
// Gateway phát Wi-Fi riêng cho kẹp tay (địa chỉ gateway luôn là 192.168.4.1).
#define AP_SSID "IoMT-GW"
#define AP_PASS "iomt12345"          // ít nhất 8 ký tự

// Wi-Fi có Internet (2,4 GHz) để đẩy lên ThingsBoard và lấy giờ, và token ThingsBoard:
// điền trong bi_mat.h (chép từ bi_mat.example.h). bi_mat.h không bị đẩy lên GitHub.
// Không có bi_mat.h thì gateway chạy không cần Internet (không lên cloud).
#if __has_include("bi_mat.h")
#include "bi_mat.h"
#else
#define STA_SSID ""
#define STA_PASS ""
#define TB_TOKEN ""
#endif

// ----------------------------------------------------------------- ThingsBoard
#define TB_HOST "eu.thingsboard.cloud"   // tài khoản nhóm đăng ký ở máy chủ EU
#define TB_PORT 1883

// ----------------------------------------------------------------- LoRa (docs/protocol.md mục 1 và 6)
#define LORA_MODE_FREE 0             // node gửi lúc nào cũng được
#define LORA_MODE_TDMA 1             // gateway phát beacon, node gửi trong khe của mình
#ifndef LORA_MODE
#define LORA_MODE LORA_MODE_FREE     // PHẢI GIỐNG CHANNEL_MODE trên lót giày và node giả
#endif
#define SLOT_MS 2000                 // tdma: độ dài 1 khe
#define FREE_SLOTS 5                 // tdma: số khe tự do cuối chu kỳ (cho ALARM)
#define BEACON_PERIOD_S 60           // tdma: chu kỳ beacon

#define LORA_FREQ_MHZ 433.5
#define LORA_BW_KHZ 125.0
#define LORA_SF 7
#define LORA_CR 5                    // 4/5
#define LORA_SYNC_WORD 0x12
#define LORA_POWER_DBM 14
#define LORA_PREAMBLE 8

// Ra-02 (SX1278) nối giống cầu nối LoRa cũ và lót giày
#define PIN_NSS 5
#define PIN_DIO0 26
#define PIN_RST 14
// SCK 18, MISO 19, MOSI 23: chân SPI mặc định

// Khóa ký beacon. KHÓA THỬ (RFC 4493), giống gateway/config.example.toml.
static const uint8_t NET_KEY[16] = {0x2B, 0x7E, 0x15, 0x16, 0x28, 0xAE, 0xD2, 0xA6,
                                    0xAB, 0xF7, 0x15, 0x88, 0x09, 0xCF, 0x4F, 0x3C};

// ----------------------------------------------------------------- RS-485 (bàn cân, Modbus RTU)
// Module TTL-RS485 loại 3,3 V. Loại tự đổi chiều thì để PIN_RS485_DE = -1.
// Loại có chân DE/RE (vd. MAX3485): nối DE và RE chung vào 1 chân, điền số chân đó.
#define PIN_RS485_RX 16              // nối chân RO / RXD của module
#define PIN_RS485_TX 17              // nối chân DI / TXD của module
#define PIN_RS485_DE -1
#define SCALE_BAUD 9600
#define SCALE_POLL_MS 2000           // hỏi bàn cân mỗi 2 s

// ----------------------------------------------------------------- theo dõi node
#define WARN_AFTER 2.0f              // quá 2 chu kỳ không nghe thấy -> WARNING
#define LOST_AFTER 4.0f              // quá 4 chu kỳ -> DISCONNECTED

// ----------------------------------------------------------------- sổ đăng ký 10 node
// insole: key 16 byte (KHÓA THỬ, giống config.example.toml) và slot (tdma).
// wrist:  pass là mật khẩu MQTT; username = id; client id phải bắt đầu bằng "wrist<id>".
// scale:  unit là địa chỉ Modbus.
// patient: bệnh nhân đeo node. Bàn cân dùng chung cho mọi bệnh nhân nên để trống.
enum Kind : uint8_t { K_INSOLE, K_WRIST, K_SCALE };

struct NodeCfg {
  uint8_t id;
  const char* name;      // tên hiện trên ThingsBoard, không trùng
  Kind kind;
  uint16_t period_s;     // chu kỳ gửi bình thường, để tính WARNING / DISCONNECTED
  uint8_t slot;          // insole + tdma
  uint8_t unit;          // scale
  const char* patient;
  uint8_t key[16];       // insole
  const char* pass;      // wrist
};

#define K16(x) {x, x, x, x, x, x, x, x, x, x, x, x, x, x, x, x}
#define NOKEY K16(0)

static const NodeCfg NODES[] = {
    // lót giày thật (mạch BME3)
    {1, "Lot giay 01", K_INSOLE, 60, 1, 0, "BN01", K16(0x01), nullptr},
    // 5 lót giày giả: 1 bộ ESP32 + Ra-02 chạy sim/node_gia_lora
    {2, "Lot giay 02", K_INSOLE, 60, 2, 0, "BN02", K16(0x02), nullptr},
    {3, "Lot giay 03", K_INSOLE, 60, 3, 0, "BN03", K16(0x03), nullptr},
    {4, "Lot giay 04", K_INSOLE, 60, 4, 0, "BN04", K16(0x04), nullptr},
    {5, "Lot giay 05", K_INSOLE, 60, 5, 0, "BN05", K16(0x05), nullptr},
    {6, "Lot giay 06", K_INSOLE, 60, 6, 0, "BN06", K16(0x06), nullptr},
    // kẹp tay thật (pw123 khớp cau_hinh.h mặc định của kẹp tay)
    {21, "Kep tay 01", K_WRIST, 5, 0, 0, "BN01", NOKEY, "pw123"},
    // 2 kẹp tay giả chạy trên laptop: sim/wrist_mqtt_sim.py
    {22, "Kep tay 02", K_WRIST, 5, 0, 0, "BN02", NOKEY, "pw22"},
    {23, "Kep tay 03", K_WRIST, 5, 0, 0, "BN03", NOKEY, "pw23"},
    // bàn cân thật: node_c/ban_can_modbus (thử không có bàn cân: sim/bed_modbus_sim.py qua dây USB-RS485)
    {31, "Ban can 01", K_SCALE, 2, 0, 1, "", NOKEY, nullptr},
};
static const int N_NODES = sizeof(NODES) / sizeof(NODES[0]);
