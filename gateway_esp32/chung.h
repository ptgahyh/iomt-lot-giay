/*
  chung.h - kiểu dữ liệu dùng chung giữa các phần của gateway.

  Gateway chạy 3 luồng (task FreeRTOS) để việc chậm không làm trễ việc gấp:
    lora   (nhân 1, ưu tiên cao)  nhận gói, kiểm tra bảo mật, trả ACK trong vài chục ms
    bancan (nhân 0, ưu tiên thấp) hỏi bàn cân qua RS-485; bàn cân không trả lời thì chờ tới 2 s
    loop   (nhân 1)               broker MQTT cho kẹp tay, chấm điểm, ThingsBoard, theo dõi node
  Hai luồng lora và bancan gửi kết quả về loop qua hàng đợi itemQ.
*/
#pragma once
#include <Arduino.h>
#include "cau_hinh.h"
#include "gw_logic.h"
#include "iomt_packet.h"

enum ItemType : uint8_t { IT_INSOLE, IT_SCALE, IT_EVENT, IT_CMD_RESULT };

#define SCALE_N_REG 24                 // bàn cân: đọc thanh ghi 0..23 (19..23 = kết quả lượt đo)

struct Item {
  ItemType type;
  uint8_t node_id;               // 0 = không gắn với node nào (vd. node lạ)
  union {
    struct { iomt_summary_t s; uint16_t fcnt; int16_t rssi; float snr; bool alarm; } ins;
    struct { uint16_t reg[SCALE_N_REG]; } scale;
    struct { char level[9]; char code[14]; char msg[72]; } ev;
    struct { int32_t rpc_id; bool ok; char detail[48]; } res;
  };
};

extern QueueHandle_t itemQ;

static inline int nodeIndex(uint8_t id) {
  for (int i = 0; i < N_NODES; i++)
    if (NODES[i].id == id) return i;
  return -1;
}

static inline const NodeCfg* nodeById(uint8_t id) {
  int i = nodeIndex(id);
  return i < 0 ? nullptr : &NODES[i];
}

// level: INFO, WARN, SECURITY, ALARM. Gọi được từ mọi luồng.
static inline void postEvent(const char* level, const char* code, uint8_t node_id, const char* fmt, ...) {
  Item it = {};
  it.type = IT_EVENT;
  it.node_id = node_id;
  strncpy(it.ev.level, level, sizeof(it.ev.level) - 1);
  strncpy(it.ev.code, code, sizeof(it.ev.code) - 1);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(it.ev.msg, sizeof(it.ev.msg), fmt, ap);
  va_end(ap);
  if (xQueueSend(itemQ, &it, 0) != pdTRUE) Serial.println("# hang doi day, bo 1 su kien");
}

static inline void postCmdResult(uint8_t node_id, int32_t rpc_id, bool ok, const char* detail) {
  if (rpc_id < 0) return;                       // lệnh không đến từ ThingsBoard
  Item it = {};
  it.type = IT_CMD_RESULT;
  it.node_id = node_id;
  it.res.rpc_id = rpc_id;
  it.res.ok = ok;
  strncpy(it.res.detail, detail, sizeof(it.res.detail) - 1);
  xQueueSend(itemQ, &it, 0);
}
