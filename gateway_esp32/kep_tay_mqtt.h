/*
  kep_tay_mqtt.h - broker MQTT nhỏ chạy ngay trên gateway, cho kẹp tay (thay Mosquitto + mqtt_local.py cũ).
  Topic giữ nguyên docs/protocol.md mục 8:
    iomt/wrist/<id>/telemetry   kẹp tay -> gateway
    iomt/wrist/<id>/cmd         gateway -> kẹp tay
    iomt/wrist/<id>/ack         kẹp tay -> gateway
    iomt/wrist/<id>/rest        kẹp tay -> gateway: kết quả 1 lần "đo lúc nghỉ" (lệnh rest_check)

  Phân quyền (thay cho file passwd + acl của Mosquitto):
    - Đăng nhập: username = id, mật khẩu đúng như sổ đăng ký, client id bắt đầu bằng "wrist<id>".
    - Kẹp tay chỉ ghi được vào topic có id của chính nó. Ghi sang topic node khác bị chặn và báo SECURITY.
    - Kẹp tay chỉ nhận được lệnh của chính nó. Các kẹp tay không đọc được tin của nhau.
*/
#pragma once
#include <PicoMQTT.h>
#include <ArduinoJson.h>
#include "chung.h"

#define WRIST_PREFIX "iomt/wrist/"

// "iomt/wrist/22/telemetry" -> 22, leaf = "telemetry". Trả -1 nếu topic không đúng dạng.
static int wristTopicId(const char* topic, const char** leaf) {
  size_t p = strlen(WRIST_PREFIX);
  if (strncmp(topic, WRIST_PREFIX, p) != 0) return -1;
  char* end;
  long id = strtol(topic + p, &end, 10);
  if (end == topic + p || *end != '/' || id < 1 || id > 254) return -1;
  if (leaf) *leaf = end + 1;
  return (int)id;
}

// client id "wrist22" hoặc "wrist22-sim" -> 22; khác dạng -> -1
static int wristClientId(const char* cid) {
  if (strncmp(cid, "wrist", 5) != 0) return -1;
  char* end;
  long id = strtol(cid + 5, &end, 10);
  if (end == cid + 5 || (*end != '\0' && *end != '-')) return -1;
  return (int)id;
}

class WristBroker : public PicoMQTT::Server {
 public:
  using PicoMQTT::Server::Server;
  uint32_t rejected = 0;

  // Giống Server::loop của thư viện, chỉ thêm biến "current" để biết ai đang gửi tin.
  void loop() override {
    ::Client* c = server->accept_client();
    if (c) {
      clients.push_back(std::unique_ptr<Client>(new Client(*this, c)));
      on_connected(clients.back()->get_client_id());
    }
    for (auto it = clients.begin(); it != clients.end();) {
      Client& cl = **it;
      current = &cl;
      cl.loop();
      current = nullptr;
      if (!cl.connected()) {
        on_disconnected(cl.get_client_id());
        clients.erase(it++);
      } else {
        ++it;
      }
    }
  }

  int connectedCount() const { return clients.size(); }

 protected:
  Client* current = nullptr;    // kẹp tay đang được xử lý; nullptr = chính gateway đang gửi

  PicoMQTT::ConnectReturnCode auth(const char* client_id, const char* user, const char* pass) override {
    int id = user ? atoi(user) : -1;
    const NodeCfg* n = id > 0 ? nodeById(id) : nullptr;
    bool ok = n && n->kind == K_WRIST && pass && n->pass && strcmp(pass, n->pass) == 0 &&
              wristClientId(client_id) == id;
    if (!ok) {
      rejected++;
      postEvent("SECURITY", "BAD_LOGIN", 0, "tu choi MQTT: client %s, user %s", client_id, user ? user : "-");
      return PicoMQTT::CRC_BAD_USERNAME_OR_PASSWORD;
    }
    Serial.printf("# kep tay %d da ket noi (%s)\n", id, client_id);
    return PicoMQTT::CRC_ACCEPTED;
  }

  // Tin kẹp tay gửi lên: chỉ nhận nếu id trong topic = id của người gửi
  void on_message(const char* topic, PicoMQTT::IncomingPacket& packet) override {
    int sender = current ? wristClientId(current->get_client_id()) : -1;
    int tid = wristTopicId(topic, nullptr);
    if (current && (tid < 0 || tid != sender)) {
      rejected++;
      postEvent("SECURITY", "BAD_TOPIC", sender > 0 ? sender : 0, "kep tay %d ghi vao topic %s: chan",
                sender, topic);
      return;                   // không gọi callback: tin bị bỏ
    }
    PicoMQTT::Server::on_message(topic, packet);
  }

  // Ai được nhận tin này? Chỉ lệnh do gateway gửi, và chỉ tới đúng kẹp tay đó.
  PicoMQTT::PrintMux get_subscribed(const char* topic) override {
    PicoMQTT::PrintMux ret;
    if (current) return ret;    // tin của kẹp tay không chuyển tiếp cho kẹp tay khác
    const char* leaf;
    int tid = wristTopicId(topic, &leaf);
    if (tid < 0 || strcmp(leaf, "cmd") != 0) return ret;
    for (auto& cl : clients)
      if (wristClientId(cl->get_client_id()) == tid && cl->get_subscription(topic)) ret.add(cl->get_print());
    return ret;
  }
};

static WristBroker broker(1883);

// ---------------------------------------------------------------- dữ liệu kẹp tay -> gateway
static int wristLastFcnt[N_NODES];
static bool wristHasFcnt[N_NODES];

// Đặt trong file chính: xử lý một bản tin kẹp tay đã hợp lệ (rest = kết quả đo lúc nghỉ)
void processWrist(uint8_t id, JsonDocument& d, bool rest);

// Lệnh chờ kẹp tay trả ack: seq -> mã RPC của ThingsBoard
struct WristWait { uint8_t node_id; uint32_t seq; int32_t rpc_id; };
static WristWait wristWait[8];
static uint32_t wristSeq = 0;

void cmdResultToCloud(uint8_t node_id, int32_t rpc_id, bool ok, const char* detail);   // file chính

// Dùng cho cả telemetry (5 s/lần) và rest (kết quả đo lúc nghỉ)
static void onWristData(char* topic, char* payload) {
  const char* leaf = "";
  int id = wristTopicId(topic, &leaf);
  bool rest = !strcmp(leaf, "rest");
  int i = nodeIndex(id);
  if (i < 0 || NODES[i].kind != K_WRIST) {
    postEvent("SECURITY", "UNKNOWN_NODE", 0, "kep tay id %d chua dang ky", id);
    return;
  }
  JsonDocument d;
  if (deserializeJson(d, payload) || !d.is<JsonObject>()) {
    postEvent("WARN", "BAD_FRAME", id, "JSON hong");
    return;
  }
  if (d["fcnt"].is<int>()) {
    int f = d["fcnt"];
    // fcnt nhỏ (<=3) coi như kẹp tay vừa khởi động lại (giống bản Python)
    if (wristHasFcnt[i] && f <= wristLastFcnt[i] && f > 3) {
      postEvent("SECURITY", "REPLAY", id, "fcnt %d khong moi hon %d", f, wristLastFcnt[i]);
      return;
    }
    wristLastFcnt[i] = f;
    wristHasFcnt[i] = true;
  }
  for (const char* k : {"hr", "spo2", "batt", "temp", "n", "n_ok"}) {
    if (!d[k].isNull() && (!(d[k].is<float>() || d[k].is<int>()) || d[k].is<bool>())) {
      postEvent("WARN", "BAD_FRAME", id, "%s khong phai so", k);
      return;
    }
  }
  processWrist(id, d, rest);
}

static void onWristAck(char* topic, char* payload) {
  int id = wristTopicId(topic, nullptr);
  JsonDocument d;
  if (deserializeJson(d, payload)) return;
  uint32_t seq = d["seq"] | 0;
  bool ok = d["ok"] | false;
  for (auto& w : wristWait) {
    if (w.node_id == id && w.seq == seq) {
      cmdResultToCloud(id, w.rpc_id, ok, ok ? "kep tay xac nhan" : "kep tay bao loi");
      w.node_id = 0;
    }
  }
}

// ---------------------------------------------------------------- lệnh gateway -> kẹp tay
bool wristSendCommand(uint8_t id, const char* method, int arg, int32_t rpc_id) {
  uint32_t seq = ++wristSeq;
  char topic[40], body[80];
  snprintf(topic, sizeof(topic), WRIST_PREFIX "%u/cmd", id);
  snprintf(body, sizeof(body), "{\"seq\":%lu,\"cmd\":\"%s\",\"arg\":%d}", (unsigned long)seq, method, arg);
  if (rpc_id >= 0) wristWait[seq % 8] = {id, seq, rpc_id};
  return broker.publish(topic, body);
}

void wristBegin() {
  broker.subscribe(WRIST_PREFIX "+/telemetry", onWristData);
  broker.subscribe(WRIST_PREFIX "+/rest", onWristData);
  broker.subscribe(WRIST_PREFIX "+/ack", onWristAck);
  broker.begin();
}
