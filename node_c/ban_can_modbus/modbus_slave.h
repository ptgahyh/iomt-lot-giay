/*
  modbus_slave.h - Modbus RTU phía thiết bị, chỉ làm 2 hàm gateway dùng:
    FC03 đọc nhiều thanh ghi, FC06 ghi một thanh ghi (chỉ thanh ghi lệnh 10).
  Khung tin kết thúc khi đường truyền im quá 3,5 ký tự (ở 9600 baud khoảng 4 ms).
  Khung sai CRC hoặc gửi cho địa chỉ khác thì bỏ qua, không trả lời.
*/
#pragma once
#include <Arduino.h>
#include "cau_hinh.h"

#define N_REG 24      // thanh ghi 0..23 (11..18 để dành, 19..23 = kết quả lượt đo)
#define REG_LENH 10

uint16_t reg[N_REG];
volatile bool coLenhMoi = false;   // gateway vừa ghi thanh ghi 10

static HardwareSerial* mbPort;
static int mbDe;
static uint8_t mbBuf[64];
static int mbLen = 0;
static uint32_t mbLastByteUs = 0;
static uint32_t mbGapUs;

static uint16_t crc16(const uint8_t* p, int n) {
  uint16_t c = 0xFFFF;
  for (int i = 0; i < n; i++) {
    c ^= p[i];
    for (int b = 0; b < 8; b++) c = (c & 1) ? (c >> 1) ^ 0xA001 : c >> 1;
  }
  return c;
}

static void mbSend(uint8_t* f, int n) {
  uint16_t c = crc16(f, n);
  f[n] = c & 0xFF;
  f[n + 1] = c >> 8;
  if (mbDe >= 0) digitalWrite(mbDe, HIGH);
  mbPort->write(f, n + 2);
  mbPort->flush();               // chờ gửi hết rồi mới trả đường dây
  if (mbDe >= 0) digitalWrite(mbDe, LOW);
}

static void mbException(uint8_t unit, uint8_t fc, uint8_t code) {
  uint8_t f[5] = {unit, (uint8_t)(fc | 0x80), code};
  mbSend(f, 3);
}

static void mbHandle(const uint8_t* f, int n) {
  if (n < 8) return;
  if (crc16(f, n - 2) != (f[n - 2] | (f[n - 1] << 8))) return;
  uint8_t unit = f[0];
  if (unit != MB_DIA_CHI && unit != 0) return;   // 0 = gửi chung, không trả lời
  bool reply = unit != 0;
  uint8_t fc = f[1];
  uint16_t addr = (f[2] << 8) | f[3];
  uint16_t val = (f[4] << 8) | f[5];

  if (fc == 3) {
    if (!reply) return;
    if (val < 1 || addr + val > N_REG) return mbException(unit, fc, 2);
    uint8_t r[3 + 2 * N_REG + 2] = {unit, 3, (uint8_t)(2 * val)};
    for (int i = 0; i < val; i++) {
      r[3 + 2 * i] = reg[addr + i] >> 8;
      r[4 + 2 * i] = reg[addr + i] & 0xFF;
    }
    mbSend(r, 3 + 2 * val);
  } else if (fc == 6) {
    if (addr != REG_LENH) return reply ? mbException(unit, fc, 2) : void();
    if (val > 4) return reply ? mbException(unit, fc, 3) : void();
    reg[REG_LENH] = val;
    coLenhMoi = true;
    if (reply) {
      uint8_t r[8];
      memcpy(r, f, 6);
      mbSend(r, 6);              // FC06 trả lời bằng chính khung đã nhận
    }
  } else if (reply) {
    mbException(unit, fc, 1);
  }
}

void mbBegin(HardwareSerial& port, int dePin) {
  mbPort = &port;
  mbDe = dePin;
  if (mbDe >= 0) {
    pinMode(mbDe, OUTPUT);
    digitalWrite(mbDe, LOW);
  }
  mbGapUs = 3500000UL * 11 / MB_BAUD + 500;   // 3,5 ký tự (11 bit/ký tự) + dư 0,5 ms
}

// Gọi liên tục trong loop()
void mbPoll() {
  while (mbPort->available()) {
    uint8_t b = mbPort->read();
    if (mbLen < (int)sizeof(mbBuf)) mbBuf[mbLen++] = b;
    mbLastByteUs = micros();
  }
  if (mbLen > 0 && micros() - mbLastByteUs > mbGapUs) {
    mbHandle(mbBuf, mbLen);
    mbLen = 0;
  }
}
