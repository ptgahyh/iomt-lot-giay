"""Laptop đóng vai gateway: hỏi bàn cân qua Modbus RTU mỗi giây và in số đo.

    python doc_thu.py COM5            # qua USB-RS485, hoặc qua cáp USB của ESP32 nếu MODBUS_QUA_USB = 1
    python doc_thu.py COM5 --tare     # gửi lệnh trừ bì (ghi 3 vào thanh ghi 10) rồi đọc
"""
import argparse
import time

from pymodbus.client import ModbusSerialClient


def co_dau(x):
    return x - 65536 if x >= 32768 else x


ap = argparse.ArgumentParser()
ap.add_argument("port")
ap.add_argument("--dia-chi", type=int, default=1)
ap.add_argument("--tare", action="store_true")
a = ap.parse_args()

mb = ModbusSerialClient(port=a.port, baudrate=9600, timeout=1)
mb.connect()
time.sleep(2)  # mở cổng USB có thể làm ESP32 khởi động lại

if a.tare:
    r = mb.write_register(10, 3, device_id=a.dia_chi)
    print("Tru bi:", "loi" if r.isError() else "da gui")

ok = loi = 0
while True:
    r = mb.read_holding_registers(0, count=19, device_id=a.dia_chi)
    if r.isError():
        loi += 1
        print(f"khong tra loi ({ok} ok, {loi} loi)")
    else:
        ok += 1
        g = r.registers
        print(f"trai {g[0]/10:5.1f} kg  phai {g[1]/10:5.1f} kg  trang thai {g[2]}  loi {g[3]:03b}  "
              f"nhip {g[4]:5d}  %trai {g[5]/10:5.1f}  CoP truoc-sau {co_dau(g[6]):5d}  "
              f"trai-phai {co_dau(g[7]):5d}  got {g[8]/10:5.1f}  mui {g[9]/10:5.1f}  ({ok} ok, {loi} loi)")
        print("  S1-S8 (kg): " + "  ".join(f"{x/10:5.1f}" for x in g[11:19]))
    time.sleep(1)
