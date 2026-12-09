/*
  giuong_modbus.h - đường RS-485 / Modbus RTU tới giường (thay cho modbus_poller.py cũ).
  Bảng thanh ghi: docs/protocol.md mục 9.

  Luồng "giuong" hỏi mỗi giường mỗi BED_POLL_MS: đọc 5 thanh ghi 0..4 (FC03).
  Nhịp sống (thanh ghi 4) đứng yên 3 lần liền -> sự kiện BED_STUCK (chương trình giường bị treo).
  Lệnh từ web ghi vào thanh ghi 10 (FC06): 1 tắt còi, 2 bật còi, 3 trừ bì.
  Chạy ở luồng riêng vì giường không trả lời thì thư viện chờ tới 2 s.
*/
#pragma once
#include <ModbusMaster.h>
#include "chung.h"

#define BED_STUCK_POLLS 3

struct BedCmd {
  uint8_t node_id;
  uint16_t value;
  int32_t rpc_id;
};

static ModbusMaster mb;
static QueueHandle_t bedCmdQ;
uint32_t bedOk = 0, bedErr = 0;

static void rs485Tx() { if (PIN_RS485_DE >= 0) digitalWrite(PIN_RS485_DE, HIGH); }
static void rs485Rx() { if (PIN_RS485_DE >= 0) digitalWrite(PIN_RS485_DE, LOW); }

// Gọi từ loop khi có lệnh RPC cho giường. value: 1 tắt còi, 2 bật còi, 3 trừ bì.
bool bedQueueCommand(uint8_t node_id, uint16_t value, int32_t rpc_id) {
  BedCmd c = {node_id, value, rpc_id};
  return xQueueSend(bedCmdQ, &c, 0) == pdTRUE;
}

static void bedTask(void*) {
  uint16_t lastHb[N_NODES] = {};
  uint8_t stuck[N_NODES] = {};
  bool hbSeen[N_NODES] = {};
  for (;;) {
    BedCmd c;
    while (xQueueReceive(bedCmdQ, &c, 0) == pdTRUE) {
      const NodeCfg* n = nodeById(c.node_id);
      if (!n) continue;
      mb.begin(n->unit, Serial2);
      bool ok = mb.writeSingleRegister(10, c.value) == mb.ku8MBSuccess;
      postCmdResult(c.node_id, c.rpc_id, ok, ok ? "giuong da nhan" : "giuong khong tra loi");
    }

    for (int i = 0; i < N_NODES; i++) {
      if (NODES[i].kind != K_BED) continue;
      mb.begin(NODES[i].unit, Serial2);
      uint8_t r = mb.readHoldingRegisters(0, 5);
      if (r != mb.ku8MBSuccess) {
        bedErr++;
        continue;
      }
      bedOk++;
      Item it = {};
      it.type = IT_BED;
      it.node_id = NODES[i].id;
      for (int k = 0; k < 5; k++) it.bed.reg[k] = mb.getResponseBuffer(k);
      xQueueSend(itemQ, &it, 0);

      uint16_t hb = it.bed.reg[4];
      stuck[i] = (hbSeen[i] && hb == lastHb[i]) ? stuck[i] + 1 : 0;
      lastHb[i] = hb;
      hbSeen[i] = true;
      if (stuck[i] == BED_STUCK_POLLS)
        postEvent("WARN", "BED_STUCK", NODES[i].id, "nhip song dung o %u qua %d lan hoi", hb, BED_STUCK_POLLS);
    }
    vTaskDelay(pdMS_TO_TICKS(BED_POLL_MS));
  }
}

void bedBegin() {
  if (PIN_RS485_DE >= 0) {
    pinMode(PIN_RS485_DE, OUTPUT);
    rs485Rx();
  }
  Serial2.begin(BED_BAUD, SERIAL_8N1, PIN_RS485_RX, PIN_RS485_TX);
  mb.preTransmission(rs485Tx);
  mb.postTransmission(rs485Rx);
  bedCmdQ = xQueueCreate(4, sizeof(BedCmd));
  xTaskCreatePinnedToCore(bedTask, "giuong", 4096, nullptr, 1, nullptr, 0);
}
