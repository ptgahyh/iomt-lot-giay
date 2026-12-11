/*
  cau_hinh.h - cấu hình bàn cân thăng bằng (node C).
  Phần cứng: PCB bàn cân đồ án Cơ sinh: ESP32 DevKit + 8 HX711, 2 tấm trái/phải, mỗi tấm 4 load cell.
*/
#pragma once

// ---------------- Modbus
#define MB_DIA_CHI 1        // địa chỉ Modbus, khớp "unit" của node Giuong 01 trong gateway_esp32/cau_hinh.h
#define MB_BAUD 9600        // 9600 8N1, theo docs/protocol.md mục 9

// 0: Modbus qua module TTL-RS485 (bình thường). Cửa sổ Serial dùng để gõ lệnh hiệu chuẩn.
// 1: Modbus qua chính cáp USB (thử khi chưa có module TTL-RS485). Lúc này không gõ lệnh được.
#define MODBUS_QUA_USB 0

// Module TTL-RS485 3,3 V. Hàn dây vào 3 chân còn trống trên PCB.
#define PIN_RS485_RX 26     // nối RO / RXD của module
#define PIN_RS485_TX 27     // nối DI / TXD của module
#define PIN_RS485_DE 33     // nối DE và RE (chập lại). Module tự đổi chiều thì để -1

// ---------------- HX711 (theo firmware cũ blue.ino: 8 HX711 chung chân SCK)
#define PIN_HX_SCK 4
static const int PIN_HX_DOUT[8] = {13, 14, 16, 17, 21, 23, 25, 32};

// Vị trí từng load cell theo thứ tự ở trên (theo chương trình cũ fixxxxx.py):
//   0,1,6,7 = tấm trái; 2,3,4,5 = tấm phải; 0-3 = gót; 4-7 = mũi
static const int O_TRAI[4] = {0, 1, 6, 7};
static const int O_PHAI[4] = {2, 3, 4, 5};
static const int O_GOT[4] = {0, 1, 2, 3};
static const int O_MUI[4] = {4, 5, 6, 7};

// Hệ số chia (số đếm / kg) lấy từ blue.ino. Chỉ dùng tới khi hiệu chuẩn lại bằng lệnh "dat"/"tinh";
// hệ số mới được lưu vào flash và thay bộ này.
static const float HE_SO_MAC_DINH[8] = {8843, -13963, 12042, -12500, -3977, 13900, 13500, -14000};

// ---------------- Xử lý số đo
#define HE_SO_LOC 0.2f          // lọc EMA mỗi mẫu: kg = kg + 0.2*(mẫu mới - kg)
#define NGUONG_CO_NGUOI_KG 5.0f // tổng dưới ngưỡng này coi là bàn cân trống
#define HX_HONG_MS 300          // HX711 không sẵn sàng quá lâu thế này thì báo lỗi
