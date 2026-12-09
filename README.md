# Đồ án IoMT: lót giày, kẹp tay, giường và gateway

Môn IoT trong y tế, nhóm 4 người.

```
lót giày (ESP32 + 6 FSR + MPU6050) ──LoRa 433──┐
kẹp tay  (ESP32 + MAX30102) ───────Wi-Fi/MQTT──┼──> gateway ESP32 ──> ThingsBoard
giường   (STM32 + HX711, hoặc giả lập) ─RS-485─┘
```

**Gateway chạy trên 1 con ESP32** (`gateway_esp32/`, 10 node), thay cho Raspberry Pi. Bản Python trên laptop (`gateway/`) vẫn giữ để chạy bộ giả lập không cần phần cứng.

## Thư mục

| Thư mục | Ai | Nội dung |
|---|---|---|
| `node_a/` | TV1 | Lót giày LoRa. Đã có sẵn `iomt_packet.h` (đóng gói + MIC, đã kiểm tra khớp từng byte với gateway) |
| `node_b/` | TV3 | Kẹp tay Wi-Fi/MQTT |
| `node_c/` | TV4 | Giường RS-485/Modbus |
| `gateway_esp32/` | TV2 | **Gateway ESP32**: LoRa + broker MQTT + Modbus + chấm điểm + ThingsBoard. Xem `gateway_esp32/README.md` |
| `gateway/` | TV2 | Bản gateway Python cũ (laptop) + firmware ESP32 cầu nối LoRa + cấu hình Mosquitto |
| `sim/` | cả nhóm | Bộ giả lập: cầu nối LoRa + 12 lót giày, kẹp tay MQTT, giường Modbus; `sim/node_gia_lora/` là 1 ESP32 phát thay 5 lót giày |
| `docs/` | cả nhóm | **`protocol.md` là bản thỏa thuận giữa các node và gateway**, `test_vectors.md` là các gói mẫu, `ket_qua_thu_nghiem.md` là kết quả thử trên bộ giả lập |

## Chạy thử toàn hệ thống trên 1 laptop, không cần phần cứng

Cần Python 3.11+ và Mosquitto. Các lệnh dưới đây viết cho cmd của Windows.

```bat
cd gateway
pip install -r requirements.txt
copy config.example.toml config.toml
```

Sửa `config.toml` để chạy với bộ giả lập:
- `[lora] port = "socket://127.0.0.1:7000"`
- `[modbus] method = "tcp"` và `port = "127.0.0.1:5020"`
- `[cloud] token = "<token gateway trên ThingsBoard>"` (để trống thì chỉ lưu SQLite)

Sau đó mở 4 cửa sổ cmd ở thư mục gốc repo:

```bat
python sim\bed_modbus_sim.py --tcp 5020
python sim\fake_lora_bridge.py -c gateway\config.toml --period 30 --fall-every 10
cd gateway && python -m iomt_gateway
python sim\wrist_mqtt_sim.py -c gateway\config.toml --period 5
```

Gateway in ra từng node chuyển sang ONLINE, các báo động, và cứ mỗi phút một dòng thống kê. Xem thêm `gateway/README.md`.

Bộ giả lập LoRa có tính cả va chạm sóng. Ở chế độ `free`, 12 node gửi dày sẽ va chạm nhiều, đúng như ngoài đời. Muốn so sánh 3 chế độ thì đổi `[lora] mode` thành `tdma` hoặc `poll`. Kết quả đã đo nằm ở `docs/ket_qua_thu_nghiem.md`.

## Demo nhanh bằng một lệnh (có bảng điều khiển trên trình duyệt)

Từ thư mục gốc repo, sau khi đã `pip install -r gateway/requirements.txt`:

```bat
python sim\chay_demo.py
```

Lệnh này tự chạy giường giả, cầu nối LoRa giả (12 lót giày, chia khe tdma), gateway và bảng điều khiển, rồi mở trình duyệt ở http://127.0.0.1:8080. Không đụng `gateway\config.toml`. Thêm `--wrist` để có 6 kẹp tay (cần Mosquitto, xem `gateway/README.md`), `--mode free` để xem chế độ gửi tự do hay va chạm. Bấm Ctrl+C để dừng. Bảng điều khiển (`gateway/iomt_gateway/dashboard.py`) chỉ đọc file SQLite của gateway, nên dùng được cả khi chạy gateway với mạch thật: `cd gateway && python -m iomt_gateway.dashboard -c config.toml`.

## Quy tắc chung

- Không đẩy `config.toml`, `keys.h`, `passwd` lên GitHub (`.gitignore` đã chặn sẵn).
- Đổi giao thức thì sửa `docs/protocol.md` **trước**, báo nhóm, rồi mới sửa code.
- Luôn `git pull` trước khi làm.
