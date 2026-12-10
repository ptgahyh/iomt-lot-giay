# Gateway trên 1 con ESP32

Thay cho chương trình Python trên laptop / Raspberry Pi (thư mục `gateway/`). Lót giày, kẹp tay, giường và `docs/protocol.md` giữ nguyên.

```
lót giày 01 (thật) ─────────────┐
node giả LoRa (5 lót giày 02–06) ┴─ LoRa 433 ──┐
kẹp tay 01 (thật) ──────────────┐              │
laptop: 2 kẹp tay giả (22, 23) ─┴─ Wi-Fi/MQTT ─┼──> ESP32 gateway ──Wi-Fi điện thoại──> ThingsBoard
laptop: giường giả (31) ─────────── RS-485 ────┘     (192.168.4.1)
```

**10 node:** 6 lót giày (id 1–6), 3 kẹp tay (21–23), 1 giường (31). Sổ đăng ký nằm trong `cau_hinh.h`.

## Phần cứng

| Món | Số lượng | Ghi chú |
|---|---|---|
| ESP32 DevKit | 2 | 1 làm gateway, 1 làm node giả LoRa |
| Ra-02 SX1278 433 MHz + anten | 2 | 1 cho gateway, 1 cho node giả |
| Module TTL–RS485 **loại 3,3 V** | 1 | **cần mua**. Vd. module chip MAX3485, hoặc loại tự đổi chiều ghi hỗ trợ 3,3 V. Module MAX485 thường chạy 5 V, cắm thẳng vào ESP32 dễ hỏng chân RX |
| Dây USB–RS485 (CH340) | 1 | đã có, cắm laptop để chạy giường giả |

### Nối dây gateway

| Ra-02 | ESP32 | | Module RS485 | ESP32 |
|---|---|---|---|---|
| 3.3V | 3V3 (không cắm 5V) | | VCC | 3V3 |
| GND | GND | | GND | GND |
| NSS | GPIO 5 | | RO / RXD | GPIO 16 |
| SCK | GPIO 18 | | DI / TXD | GPIO 17 |
| MISO | GPIO 19 | | DE + RE (nếu có) | 1 chân trống, điền vào `PIN_RS485_DE` |
| MOSI | GPIO 23 | | | |
| RST | GPIO 14 | | | |
| DIO0 | GPIO 26 | | | |

Hai đầu dây RS-485: **A nối A, B nối B** (module gateway ↔ dây USB–RS485 của laptop).

**Luôn gắn anten trước khi cấp điện.**

Node giả LoRa nối Ra-02 giống hệt gateway.

## Nạp firmware

Arduino IDE hoặc `arduino-cli`, board **ESP32 Dev Module**, core esp32 3.3.12.

Cài thư viện: RadioLib 7.8.1, PicoMQTT 1.3.0, ModbusMaster 2.0.1, ArduinoJson 7.4.3.

1. **Gateway:** chép `bi_mat.example.h` thành `bi_mat.h` (cùng thư mục) rồi điền. `bi_mat.h` không bị đẩy lên GitHub:
   - `STA_SSID` / `STA_PASS`: Wi-Fi **2,4 GHz** có Internet (Wi-Fi nhà hoặc điểm phát điện thoại).
   - `TB_TOKEN`: token thiết bị gateway trên ThingsBoard (tick "Is gateway").

   Không có `bi_mat.h` thì gateway vẫn chạy, chỉ không lên Internet. `LORA_MODE` (chế độ dùng kênh LoRa) nằm trong `cau_hinh.h`.

   Rồi nạp `gateway_esp32/`.
2. **Node giả LoRa:** nạp `sim/node_gia_lora/`. `CHANNEL_MODE` phải giống `LORA_MODE` của gateway.
3. **Lót giày thật:** giữ nguyên firmware. Chỉ cần `CHANNEL_MODE` giống gateway.
4. **Kẹp tay thật:** sửa trong `cau_hinh.h` của kẹp tay:
   - `WIFI_SSID "IoMT-GW"`, `WIFI_PASS "iomt12345"`
   - `MQTT_HOST "192.168.4.1"`

   Mật khẩu `pw123` giữ nguyên.

Mở Serial Monitor 115200 của gateway, phải thấy:
```
# gw_logic selftest: OK
# iomt_packet selftest OK
# Wi-Fi kep tay: IoMT-GW, gateway o 192.168.4.1
# san sang: 10 node
```

## Chạy demo đủ 10 node

1. Cắm điện gateway, node giả LoRa và lót giày thật.
2. Laptop nối Wi-Fi `IoMT-GW`. Mở 2 cửa sổ cmd ở thư mục gốc repo, chạy (cần `pip install -r gateway/requirements.txt` một lần):
   ```bat
   python sim\wrist_mqtt_sim.py --host 192.168.4.1 --ids 22 23 --password pw{id}
   python sim\bed_modbus_sim.py --serial COM7 --units 1
   ```
   `COM7` là cổng của dây USB–RS485, xem trong Device Manager.

   Chạy trong PowerShell thì đặt `'pw{id}'` trong nháy đơn, nếu không PowerShell hiểu `{id}` là khối lệnh.

   Gateway đã nối Wi-Fi nhà (điền `STA_SSID` trong `bi_mat.h`) thì laptop ở lại Wi-Fi nhà cũng được: thay `192.168.4.1` bằng địa chỉ ở dòng `# Wi-Fi Internet: ...` trên Serial Monitor. Wi-Fi của gateway phải là 2,4 GHz.
3. Bật kẹp tay thật.

Serial Monitor của gateway in:
- mỗi bản ghi thành một dòng `R <tên node> {...}`, có `risk_score`, `risk_level`;
- mỗi sự kiện thành một dòng `E [...]`;
- mỗi phút một dòng thống kê: số node ONLINE, số gói LoRa bị chặn theo từng loại, thời gian trả ACK trung bình và lớn nhất, RAM trống.

Chép các dòng này làm số liệu cho báo cáo.

Lệnh từ web ThingsBoard dùng như cũ (`docs/protocol.md` mục 10).

## Gateway làm gì (ứng với yêu cầu đồ án)

| Yêu cầu | Ở đâu |
|---|---|
| ≥ 3 loại kết nối | LoRa `lora_gw.h`, Wi-Fi/MQTT `kep_tay_mqtt.h`, RS-485/Modbus `giuong_modbus.h` |
| Hai chiều | LoRa: lệnh đi kèm ACK. MQTT: topic `cmd` / `ack`. Modbus: ghi thanh ghi 10 |
| Edge computing | `gw_logic.h`: chấm điểm nguy cơ, kiểm tra chéo ngã với giường, theo dõi ONLINE/WARNING/DISCONNECTED |
| Quản lý 10 node | sổ đăng ký `cau_hinh.h`; LoRa chia khe tdma |
| Bảo mật | LoRa: MIC AES-CMAC, chống phát lại (fcnt lưu flash), chặn node lạ. MQTT: mật khẩu riêng từng kẹp tay; kẹp tay chỉ ghi được và chỉ đọc được topic của chính nó |

## Khác bản Python cũ

| | Python (laptop/Pi) | ESP32 |
|---|---|---|
| Broker kẹp tay | Mosquitto | PicoMQTT chạy trên gateway. Chỉ hỗ trợ QoS 0 khi chuyển tin |
| Lưu số liệu | SQLite, xuất CSV | Không lưu lâu dài. Số liệu nằm trên ThingsBoard (xuất CSV ở đó) và log Serial |
| Gửi bù khi mất mạng | không giới hạn (SQLite) | giữ tối đa 150 bản ghi trong RAM, đầy thì bỏ cái cũ nhất, mất điện thì mất |
| Nonce HELLO đã dùng | nhớ tất cả | nhớ 8 cái gần nhất mỗi node |
| Chế độ LoRa | free / tdma / poll | free / tdma (bỏ poll vì chỉ là phương án lùi) |

Ngưỡng nguy cơ giữ nguyên bản Python, vẫn là **ngưỡng tạm, cần nhóm duyệt**.

Gateway chưa có giờ (chưa nối Internet) thì bỏ qua 2 luật "ban đêm" của giường.

## Trạng thái

- Đã biên dịch được với core esp32 3.3.12 và các thư viện trên. Cả 2 chế độ free và tdma, cả gateway và node giả.
- **Đã thử trên mạch thật (09/12/2026),** gateway và lót giày đặt cạnh nhau trên bàn:
  - selftest `gw_logic` và `iomt_packet`: OK.
  - LoRa, chế độ free: lót giày thật 01 vào mạng (HELLO có ACK, RSSI −72 dBm, SNR 8 dB), đủ 6 cảm biến lực. Node giả 02–06 cũng vào mạng. ACK trung bình 53–58 ms, lớn nhất 101 ms. Không có gói sai MIC, phát lại hay node lạ.
  - MQTT: kẹp tay giả đăng nhập và gửi được, cả qua Wi-Fi nhà (STA) lẫn Wi-Fi `IoMT-GW` (ping 2–5 ms).
  - Theo dõi node: ONLINE → WARNING → DISCONNECTED đúng khi node ngừng gửi.
- **ThingsBoard Cloud (10/12/2026),** máy chủ `eu.thingsboard.cloud`, gateway mới qua Wi-Fi nhà, chạy lót giày thật 01 và 2 kẹp tay giả (22, 23):
  - Thiết bị con tự tạo (Lot giay 01, Kep tay 02/03...), có telemetry `hr`, `spo2`, `risk_score`, `risk_level` và sự kiện STATUS; giờ trên web khớp giờ Việt Nam.
  - 1 phút gửi 25 bản ghi, hàng chờ 0, không bỏ bản nào. ACK LoRa trung bình 55–61 ms, lớn nhất 72 ms.
  - Lệnh RPC `blink 3` từ widget RPC debug terminal tới Kep tay 02: kẹp tay giả nhận lệnh, web nhận `{"ok":true,"detail":"kep tay xac nhan"}`.
  - Chưa thấy Lot giay 02/04/05 và Giuong 01 trên web (các node này chưa chạy). Cột State "Active" của ThingsBoard không phản ánh node có chạy hay không; xem thuộc tính `status`.
  - Đã sửa 3 lỗi khi thử: core 3.3.12 reset (assert `udp_new_ip_type`) nếu nối ThingsBoard lúc NTP đang tra DNS → chỉ nối sau khi có giờ; NTP bật lúc chưa có IP thì không bao giờ có giờ → bật khi có IP; router nhà từ chối lần nối Wi-Fi đầu (lỗi 202) và core thôi thử → gateway tự nối lại mỗi 15 s.
  - RAM: bản đầu giảm đều 191 716 → 166 284 B trong 12 phút, vì ô hàng chờ cloud gửi xong vẫn giữ vùng nhớ cũ (`m.json = String()` của core không trả RAM). Đã sửa; đo lại 6 phút (phút 6–12, gửi 150 bản ghi): RAM trống đứng yên 184 044–185 848 B.
- **Chưa thử:** chế độ tdma, kẹp tay thật, giường RS-485 (chưa có module 3,3 V).
- **Lưu ý Wi-Fi:** khi gateway không tìm thấy Wi-Fi điện thoại, nó quét kênh liên tục, kẹp tay có thể rớt mạng. Không có Internet thì để `STA_SSID ""` trong `bi_mat.h` (hoặc xóa `bi_mat.h`).
