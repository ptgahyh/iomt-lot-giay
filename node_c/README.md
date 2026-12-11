# Node C: bàn cân thăng bằng RS-485/Modbus (TV4)

Bàn cân thật từ đồ án Cơ sinh: 2 tấm trái/phải, mỗi tấm 4 load cell, 8 HX711 + ESP32 DevKit trên PCB.
Firmware ở `ban_can_modbus/`. Bảng thanh ghi xem `docs/protocol.md` mục 9.

## Đấu dây RS-485

ESP32 xuất tín hiệu TTL, còn RS-485 là tín hiệu vi sai (A/B). Vì vậy **phía bàn cân cần module TTL-RS485 loại 3,3 V**
(MAX3485 hoặc SP3485). Dongle USB-RS485 chỉ dùng được ở phía laptop.

| Module TTL-RS485 | ESP32 bàn cân |
|---|---|
| RO / RXD | GPIO 26 |
| DI / TXD | GPIO 27 |
| DE + RE (chập lại) | GPIO 33 (module tự đổi chiều thì không nối, đặt `PIN_RS485_DE -1`) |
| VCC, GND | 3V3, GND |

PCB không có đường mạch tới 3 chân này nên phải hàn dây. Nối A–A, B–B sang gateway hoặc dongle USB-RS485, chung GND.

## Nạp và thử

1. Mở `ban_can_modbus/ban_can_modbus.ino`, board "ESP32 Dev Module", nạp. Lúc khởi động, bàn cân phải để trống vì máy tự trừ bì.
2. Mở Serial Monitor 115200, gõ `in` để xem kg từng load cell và các thanh ghi.
3. Laptop đóng vai gateway: `python ban_can_modbus\doc_thu.py COM5` (COM của dongle USB-RS485). Thêm `--tare` để gửi lệnh trừ bì.

Chưa có module TTL-RS485 thì có thể thử Modbus qua chính cáp USB của ESP32: đặt `MODBUS_QUA_USB 1` trong `cau_hinh.h`, nạp,
rồi chạy `doc_thu.py` với cổng COM của ESP32. Ở chế độ này không gõ lệnh hiệu chuẩn được.

## Lượt đo thăng bằng (độ lắc)

Gateway ghi lệnh 4 vào thanh ghi 10 khi người bệnh đã đứng yên trên bàn cân. Từ lúc đó, mỗi mẫu HX711 (khoảng 10 mẫu/s)
có người đứng được cộng dồn, tính trên kg **chưa lọc**: % trái trung bình, độ lệch chuẩn CoP trái–phải và trước–sau (độ lắc),
kg trung bình. Kết quả nằm ở thanh ghi 19–23, gateway đọc sau 30 s. Đơn vị độ lắc là phần nghìn của CoP (−1000…1000),
không phải mm, vì chưa đo khoảng cách giữa các load cell. Dùng để so các lượt đo với nhau, không so với tài liệu.

## Hiệu chuẩn

Hệ số mặc định lấy từ firmware cũ `blue.ino`, chưa kiểm lại. Nên hiệu chuẩn lại từng tấm:

```
tare
dat T 1 5.0     (đặt vật 5,0 kg gần góc thứ nhất của tấm trái)
dat T 2 5.0     (chuyển vật sang góc thứ hai)
dat T 3 5.0
dat T 4 5.0
tinh T          (tính và lưu hệ số vào flash)
```

Làm tương tự với tấm phải (`P`). Vì sao phải đặt 4 chỗ: vật đặt ở đâu thì lực vẫn chia cho cả 4 load cell, nên không đo riêng
được từng load cell. Nhưng tổng kg luôn phải bằng khối lượng vật: d1·g1 + d2·g2 + d3·g3 + d4·g4 = W (d là số đếm, g = 1/hệ số).
Đặt ở 4 chỗ khác nhau cho 4 phương trình, đủ để giải 4 ẩn g1–g4.

Kiểm lại: đặt vật ở giữa tấm, gõ `in`, tổng 4 load cell của tấm phải gần đúng khối lượng vật.

Lệnh `heso 0-7 <số>` ghi thẳng hệ số của một load cell vào flash. Đã dùng lệnh này ngày 11/12/2026 để ghi hệ số hiệu chuẩn
bằng người (59,4 kg, đứng nghiêng nhiều hướng trong 60 s, giải bình phương tối thiểu):
`7052, -15397, 10946, -11819, -5293, 25103, 16111, -14697` (O0→O7). Kiểm lại: tổng đọc 55,2–57,6 kg khi nghiêng
(trung bình 56,3 kg), nên chia đều cả 8 hệ số cho 1,0553 để tổng về 59,4 kg. Hệ số đang lưu trên bàn cân:
`6682, -14590, 10372, -11199, -5015, 23787, 15266, -13926`.

## Giả lập

```bat
python sim\bed_modbus_sim.py --serial COM7 --baud 9600
python sim\bed_modbus_sim.py --tcp 5020
```

Lệnh đầu chạy trên laptop thứ hai có USB-RS485. Lệnh sau dùng để thử trên 1 máy.
