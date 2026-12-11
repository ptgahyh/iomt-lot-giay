/*
  ban_can_modbus.h - đường RS-485 / Modbus RTU tới bàn cân thăng bằng (node C).
  Bảng thanh ghi: docs/protocol.md mục 9. Firmware bàn cân: node_c/ban_can_modbus.

  Luồng "bancan" hỏi bàn cân mỗi SCALE_POLL_MS: đọc thanh ghi 0..23 (FC03).
  Nhịp sống (thanh ghi 4) đứng yên 3 lần liền -> sự kiện SCALE_STUCK (chương trình bàn cân bị treo).
  Lệnh ghi vào thanh ghi 10 (FC06): 3 trừ bì (từ web, hoặc khi KTV chọn người bệnh), 4 bắt đầu lượt đo (gateway tự gửi).
  Chạy ở luồng riêng vì bàn cân không trả lời thì thư viện chờ tới 2 s.
*/
#pragma once
#include <ModbusMaster.h>
#include "chung.h"

#define SCALE_STUCK_POLLS 3

struct ScaleCmd {
  uint8_t node_id;
  uint16_t value;
  int32_t rpc_id;
  char okText[48];     // trả lời web khi bàn cân nhận lệnh
};

static ModbusMaster mb;
static QueueHandle_t scaleCmdQ;
uint32_t scaleOk = 0, scaleErr = 0;

static void rs485Tx() { if (PIN_RS485_DE >= 0) digitalWrite(PIN_RS485_DE, HIGH); }
static void rs485Rx() { if (PIN_RS485_DE >= 0) digitalWrite(PIN_RS485_DE, LOW); }

// Gọi từ loop. value: 3 trừ bì, 4 bắt đầu lượt đo. rpc_id < 0: lệnh không đến từ web.
bool scaleQueueCommand(uint8_t node_id, uint16_t value, int32_t rpc_id, const char* okText = "ban can da nhan") {
  ScaleCmd c = {node_id, value, rpc_id, {}};
  strncpy(c.okText, okText, sizeof(c.okText) - 1);
  return xQueueSend(scaleCmdQ, &c, 0) == pdTRUE;
}

static void scaleTask(void*) {
  uint16_t lastHb[N_NODES] = {};
  uint8_t stuck[N_NODES] = {};
  bool hbSeen[N_NODES] = {};
  for (;;) {
    ScaleCmd c;
    while (xQueueReceive(scaleCmdQ, &c, 0) == pdTRUE) {
      const NodeCfg* n = nodeById(c.node_id);
      if (!n) continue;
      mb.begin(n->unit, Serial2);
      bool ok = mb.writeSingleRegister(10, c.value) == mb.ku8MBSuccess;
      postCmdResult(c.node_id, c.rpc_id, ok, ok ? c.okText : "ban can khong tra loi");
      if (!ok && c.value == 4) postEvent("WARN", "SESSION_CMD", c.node_id, "ban can khong nhan lenh bat dau luot do");
    }

    for (int i = 0; i < N_NODES; i++) {
      if (NODES[i].kind != K_SCALE) continue;
      mb.begin(NODES[i].unit, Serial2);
      uint8_t r = mb.readHoldingRegisters(0, SCALE_N_REG);
      if (r != mb.ku8MBSuccess) {
        scaleErr++;
        continue;
      }
      scaleOk++;
      Item it = {};
      it.type = IT_SCALE;
      it.node_id = NODES[i].id;
      for (int k = 0; k < SCALE_N_REG; k++) it.scale.reg[k] = mb.getResponseBuffer(k);
      xQueueSend(itemQ, &it, 0);

      uint16_t hb = it.scale.reg[4];
      stuck[i] = (hbSeen[i] && hb == lastHb[i]) ? stuck[i] + 1 : 0;
      lastHb[i] = hb;
      hbSeen[i] = true;
      if (stuck[i] == SCALE_STUCK_POLLS)
        postEvent("WARN", "SCALE_STUCK", NODES[i].id, "nhip song dung o %u qua %d lan hoi", hb, SCALE_STUCK_POLLS);
    }
    vTaskDelay(pdMS_TO_TICKS(SCALE_POLL_MS));
  }
}

void scaleBegin() {
  if (PIN_RS485_DE >= 0) {
    pinMode(PIN_RS485_DE, OUTPUT);
    rs485Rx();
  }
  Serial2.begin(SCALE_BAUD, SERIAL_8N1, PIN_RS485_RX, PIN_RS485_TX);
  mb.preTransmission(rs485Tx);
  mb.postTransmission(rs485Rx);
  scaleCmdQ = xQueueCreate(4, sizeof(ScaleCmd));
  xTaskCreatePinnedToCore(scaleTask, "bancan", 4096, nullptr, 1, nullptr, 0);
}
