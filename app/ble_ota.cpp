/* ble_ota.cpp —— BOOT / APP 共用的 BLE 升级与闭环调试通道实现 */
#include "ble_ota.h"
#include "ble_proto.h"
#include "ota_common.h"

#ifdef OTA_CAMERA
#include <NimBLEDevice.h>
#else
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#endif
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define BLE_NUS_SERVICE_UUID "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_RX_UUID      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_TX_UUID      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_FW_UUID      "6E400004-B5A3-F393-E0A9-E50E24DCCA9E"

#define BLE_TX_QUEUE_SIZE    2048
// GATT 回调不能等待擦写。每个窗口最多 12 个数据帧和 1 个同步请求。
struct RxFrame {
  uint32_t generation;
  bool firmware;
  uint16_t len;
  uint8_t bytes[512];
};
static QueueHandle_t gRxQueue;
static std::atomic<uint32_t> gGeneration{0};
static std::atomic<uint16_t> gMtu{23};
static uint32_t gLastActivity;
static constexpr unsigned WINDOW = 12;

static const BleOtaHandlers *gHandlers = nullptr;
static BLEServer *gServer = nullptr;
static BLECharacteristic *gTxChar = nullptr;
static std::atomic<bool> gConnected{false};
static bool gAuthed = false;
static ble_line_t gRxLine;
static ble_fw_state_t gFw;
static uint32_t gExpectedCrc = 0;

static char   gTxQueue[BLE_TX_QUEUE_SIZE];
static size_t gTxLen = 0;
static size_t gTxOff = 0;

/* ---------------- JSON 小工具 ---------------- */

static int jsonFind(const char *s, const char *key) {
  char pat[64];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(s, pat);
  return p ? (int)(p - s) : -1;
}

bool bleJsonNumber(const char *s, const char *key, float &out) {
  if (!s) return false;
  int i = jsonFind(s, key);
  if (i < 0) return false;
  const char *p = strchr(s + i + (int)strlen(key) + 2, ':');
  if (!p) return false;
  p++;
  while (*p && isspace((unsigned char)*p)) p++;
  char *end = nullptr;
  float v = strtof(p, &end);
  if (end == p) return false;
  out = v;
  return true;
}

bool bleJsonUInt(const char *s, const char *key, uint32_t &out) {
  /* 必须用 strtoul 而非 float：CRC32 可到 4.29e9，float 只有 24 位有效位 */
  if (!s) return false;
  int i = jsonFind(s, key);
  if (i < 0) return false;
  const char *p = strchr(s + i + (int)strlen(key) + 2, ':');
  if (!p) return false;
  p++;
  while (*p && isspace((unsigned char)*p)) p++;
  if (*p < '0' || *p > '9') return false;
  char *end = nullptr;
  unsigned long v = strtoul(p, &end, 10);
  if (end == p) return false;
  out = (uint32_t)v;
  return true;
}

bool bleJsonBool(const char *s, const char *key, bool &out) {
  if (!s) return false;
  int i = jsonFind(s, key);
  if (i < 0) return false;
  const char *p = strchr(s + i + (int)strlen(key) + 2, ':');
  if (!p) return false;
  p++;
  while (*p && isspace((unsigned char)*p)) p++;
  if (strncmp(p, "true", 4) == 0)  { out = true;  return true; }
  if (strncmp(p, "false", 5) == 0) { out = false; return true; }
  return false;
}

bool bleJsonString(const char *s, const char *key, char *out, size_t cap) {
  if (!s || !out || cap == 0) return false;
  int i = jsonFind(s, key);
  if (i < 0) return false;
  const char *p = strchr(s + i + (int)strlen(key) + 2, ':');
  if (!p) return false;
  p++;
  while (*p && isspace((unsigned char)*p)) p++;
  if (*p != '"') return false;
  p++;
  size_t n = 0;
  while (*p && *p != '"' && n + 1 < cap) {
    if (*p == '\\' && p[1]) {
      p++;
      if (*p == 'n') out[n++] = '\n';
      else if (*p == 't') out[n++] = '\t';
      else out[n++] = *p;
      p++;
    } else {
      out[n++] = *p++;
    }
  }
  out[n] = '\0';
  return true;
}

/* ---------------- TX 队列 ---------------- */

static uint16_t maxPayload() {
  uint16_t mtu = gMtu.load();
  if (mtu < 26) mtu = 23;        /* 默认 MTU 23 -> 有效 20 字节 */
  uint16_t p = (uint16_t)(mtu - 3);
  return p > BLE_PROTO_MAX_TX ? BLE_PROTO_MAX_TX : p;
}

bool bleOtaNotify(const char *jsonLine) {
  if (!gTxChar || !gConnected || !jsonLine) return false;
  size_t n = strlen(jsonLine);
  if (n >= BLE_TX_QUEUE_SIZE - 2) return false;
  if (gTxLen != gTxOff) return false;   /* 上一帧尚未发完，丢弃低优先级通知 */
  memcpy(gTxQueue, jsonLine, n);
  gTxQueue[n] = '\n';
  gTxLen = n + 1;
  gTxOff = 0;
  return true;
}

static void sendNext() {
  if (!gTxChar || !gConnected) return;
  if (gTxOff >= gTxLen) { gTxLen = gTxOff = 0; return; }
  uint8_t chunk[BLE_PROTO_MAX_TX];
  size_t n = ble_proto_split(gTxQueue, gTxLen, maxPayload(),
                             chunk, sizeof(chunk), &gTxOff);
  if (n == 0) {
    gTxLen = gTxOff = 0;
    return;
  }
#ifdef OTA_CAMERA
  // NimBLE 的无参 notify 会合并尚未发出的更新，分片须单独入队。
  if (!gTxChar->notify(chunk, n)) {
    gTxOff -= n;
    delay(2);
  }
#else
  gTxChar->setValue(chunk, n);
  gTxChar->notify();
#endif
}

/* ---------------- 命令处理 ---------------- */

static void replyError(const char *code, const char *msg) {
  char resp[256];
  snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"%s:%s\"}", code, msg);
  bleOtaNotify(resp);
}

static void handleCommand(const char *line) {
  if (!gHandlers || !line || line[0] == '\0') return;
  char cmd[32];
  if (!bleJsonString(line, "cmd", cmd, sizeof(cmd))) { replyError("cmd", "missing"); return; }
  char reply[1800];
  reply[0] = '\0';

  /* 1) 通用命令 */
  if (!strcmp(cmd, "ping")) {
    snprintf(reply, sizeof(reply),
             "{" OTA_ID_JSON "\"ok\":true,\"role\":\"%s\",\"authed\":%s,\"mtu\":%u,\"fw_active\":%u}",
             gHandlers->role, gAuthed ? "true" : "false",
             (unsigned)gMtu.load(), (unsigned)gFw.active);
    bleOtaNotify(reply);
    return;
  }

  if (!strcmp(cmd, "auth")) {
    RobotNetConfig cfg;
    otaNetLoad(cfg);
    char pass[65] = {0};
    if (!bleJsonString(line, "pass", pass, sizeof(pass))) {
      replyError("auth", "missing pass");
      return;
    }
    if (strcmp(pass, cfg.otaPassword) == 0) {
      gAuthed = true;
      snprintf(reply, sizeof(reply), "{\"ok\":true,\"authed\":true,\"role\":\"%s\"}",
               gHandlers->role);
      bleOtaNotify(reply);
    } else {
      gAuthed = false;
      replyError("auth", "bad password");
    }
    return;
  }

  /* 未鉴权仅允许 ping / auth / status */
  bool isStatus = !strcmp(cmd, "status");
  if (!gAuthed && !isStatus) {
    replyError("auth", "send auth first");
    return;
  }

  if (!strcmp(cmd, "fw_sync")) {
    if (!gFw.active) { replyError("fw", "no active session"); return; }
    snprintf(reply, sizeof(reply),
             "{\"ok\":true,\"action\":\"fw_sync\",\"written\":%u,\"crc\":%u}",
             (unsigned)gFw.received, (unsigned)gFw.crc);
    bleOtaNotify(reply);
    return;
  }
  if (gFw.active && strcmp(cmd, "fw_end") && strcmp(cmd, "fw_abort")) {
    replyError("fw", "session active");
    return;
  }

  /* 2) 固件会话命令（BOOT） */
  if (!strcmp(cmd, "fw_begin")) {
    if (!gHandlers->onFwBegin) { replyError("fw", "role has no flash"); return; }
    uint32_t proto = 0;
    if (!bleJsonUInt(line, "proto", proto) || proto != 2) {
      replyError("fw", "use proto 2"); return;
    }
    uint32_t size = 0, crc = 0;
    if (!bleJsonUInt(line, "size", size) || size == 0 ||
        !bleJsonUInt(line, "crc", crc)) {
      replyError("fw", "need size and crc");
      return;
    }
    char err[128] = {0};
    int rc = gHandlers->onFwBegin(size, crc, err, sizeof(err));
    if (rc != 0) {
      replyError("fw_begin", err[0] ? err : "failed");
      return;
    }
    gExpectedCrc = crc;
    ble_fw_begin(&gFw, size, crc);
    snprintf(reply, sizeof(reply),
             "{\"ok\":true,\"action\":\"fw_ready\",\"window\":%u,\"size\":%u,\"crc\":%u,\"mtu\":%u}",
             WINDOW, (unsigned)size, (unsigned)crc, (unsigned)gMtu.load());
    bleOtaNotify(reply);
    return;
  }

  if (!strcmp(cmd, "fw_end")) {
    if (!gFw.active) { replyError("fw", "no active session"); return; }
    if (!ble_fw_complete(&gFw)) {
      snprintf(reply, sizeof(reply),
               "{\"ok\":false,\"error\":\"fw:incomplete %u/%u\"}",
               (unsigned)gFw.received, (unsigned)gFw.expected_size);
      bleOtaNotify(reply);
      return;
    }
    if (gFw.crc != gExpectedCrc) {
      snprintf(reply, sizeof(reply),
               "{\"ok\":false,\"error\":\"fw:crc mismatch got=%u want=%u\"}",
               (unsigned)gFw.crc, (unsigned)gExpectedCrc);
      if (gHandlers->onFwAbort) gHandlers->onFwAbort();
      ble_fw_abort(&gFw);
      bleOtaNotify(reply);
      return;
    }
    bool reboot = true;
    bleJsonBool(line, "reboot", reboot);
    char err[160] = {0};
    int rc = gHandlers->onFwEnd ? gHandlers->onFwEnd(reboot, err, sizeof(err)) : -1;
    ble_fw_abort(&gFw);
    gExpectedCrc = 0;
    if (rc != 0) {
      replyError("fw_end", err[0] ? err : "failed");
      return;
    }
    snprintf(reply, sizeof(reply),
             "{\"ok\":true,\"action\":\"fw_end\",\"reboot\":%s}",
             reboot ? "true" : "false");
    bleOtaNotify(reply);
    return;
  }

  if (!strcmp(cmd, "fw_abort")) {
    if (gFw.active && gHandlers->onFwAbort) gHandlers->onFwAbort();
    ble_fw_abort(&gFw);
    bleOtaNotify("{\"ok\":true,\"action\":\"fw_abort\"}");
    return;
  }

  /* 3) 其余命令交给业务侧（APP / BOOT 各自实现） */
  if (gHandlers->onCommand && gHandlers->onCommand(line, reply, sizeof(reply))) {
    bleOtaNotify(reply[0] ? reply : "{\"ok\":true}");
    return;
  }
  replyError("cmd", "unknown command");
}

/* ---------------- BLE GATT 回调 ---------------- */

class BleOtaServerCb : public BLEServerCallbacks {
#ifdef OTA_CAMERA
  void onConnect(BLEServer *server, NimBLEConnInfo &info) override {
    gMtu = info.getMTU();
    if (gMtu == 23) ble_gattc_exchange_mtu(info.getConnHandle(), nullptr, nullptr);
    if (gHandlers->onFwWrite) server->updateConnParams(info.getConnHandle(), 6, 12, 0, 500);
#else
  void onConnect(BLEServer *server, esp_ble_gatts_cb_param_t *param) override {
    // BOOT 请求 7.5~15 ms 的连接间隔。中心设备可以保留原参数。
    if (gHandlers->onFwWrite) server->updateConnParams(param->connect.remote_bda, 6, 12, 0, 500);
    gMtu = 23;
#endif
    gConnected = true;
    ++gGeneration;
  }
#ifdef OTA_CAMERA
  void onMTUChange(uint16_t mtu, NimBLEConnInfo &) override { gMtu = mtu; }
  void onDisconnect(BLEServer *, NimBLEConnInfo &, int) override {
#else
  void onMtuChanged(BLEServer *, esp_ble_gatts_cb_param_t *param) override {
    gMtu = param->mtu.mtu;
  }
  void onDisconnect(BLEServer *) override {
#endif
    gConnected = false;
    ++gGeneration;
    BLEDevice::startAdvertising();
  }
};

class BleOtaRxCb : public BLECharacteristicCallbacks {
  bool firmware;
public:
  explicit BleOtaRxCb(bool fw) : firmware(fw) {}
#ifdef OTA_CAMERA
  void onWrite(BLECharacteristic *c, NimBLEConnInfo &info) override {
    gMtu = info.getMTU();
#else
  void onWrite(BLECharacteristic *c) override {
#endif
    RxFrame f;
    if (!c->getLength() || c->getLength() > sizeof(f.bytes)) return;
    f.generation = gGeneration.load();
    f.firmware = firmware;
    f.len = c->getLength();
#ifdef OTA_CAMERA
    memcpy(f.bytes, c->getValue().data(), f.len);
#else
    memcpy(f.bytes, c->getData(), f.len);
#endif
    // 队列满时由 fw_sync 确认缺口，客户端从最后成功写入的位置重发。
    xQueueSend(gRxQueue, &f, 0);
  }
};

static void abortTransfer() {
  if (gFw.active && gHandlers->onFwAbort) gHandlers->onFwAbort();
  ble_fw_abort(&gFw);
}

static void handleFirmware(const RxFrame &f) {
  if (!gAuthed || !gFw.active || !gHandlers->onFwWrite || f.len <= 4) return;
  uint32_t offset;
  memcpy(&offset, f.bytes, sizeof(offset)); // ESP32-S3 和协议均为小端
  if (offset != gFw.received) return;       // 重复包或缺口之后的包都不能追加到 Flash
  const size_t n = f.len - sizeof(offset);
  char err[128] = {0};
  if (n > gFw.expected_size - gFw.received ||
      gHandlers->onFwWrite(f.bytes + 4, n, err, sizeof(err)) != 0 ||
      ble_fw_feed(&gFw, f.bytes + 4, n) != 0) {
    abortTransfer();
    replyError("fw_write", err[0] ? err : "size overflow");
  }
}

void bleOtaPoll() {
  static uint32_t generation = 0;
  if (!gRxQueue) return;
  const uint32_t current = gGeneration.load();
  if (generation != current) {
    generation = current;
    gAuthed = false;
    gTxLen = gTxOff = 0;
    ble_line_init(&gRxLine);
    abortTransfer();
    if (gHandlers->onConnect) gHandlers->onConnect(gConnected.load());
  }
  if (gFw.active && millis() - gLastActivity > 30000) abortTransfer();
  if (gTxOff < gTxLen) { sendNext(); return; }
  RxFrame f;
  if (xQueueReceive(gRxQueue, &f, 0) != pdTRUE || !gConnected ||
      f.generation != generation || generation != gGeneration.load()) return;
  gLastActivity = millis();
  if (f.firmware) {
    handleFirmware(f);
  } else {
    char line[BLE_PROTO_MAX_LINE];
    if (ble_line_feed(&gRxLine, f.bytes, f.len, line, sizeof(line))) {
      handleCommand(line);
    }
  }
  if (generation == gGeneration.load()) sendNext();
}

/* ---------------- 启动 ---------------- */

void bleOtaStart(const BleOtaHandlers *handlers, const char *deviceName) {
  gRxQueue = xQueueCreate(handlers->onFwWrite ? WINDOW + 4 : 4, sizeof(RxFrame));
  if (!gRxQueue) { Serial.println("[BLE] RX queue allocation failed"); return; }
  gHandlers = handlers;
  ble_line_init(&gRxLine);
  ble_fw_abort(&gFw);
  gTxLen = gTxOff = 0;

  BLEDevice::init(deviceName ? deviceName : "ZHX_TEC");
  BLEDevice::setMTU(517);
  gServer = BLEDevice::createServer();
  gServer->setCallbacks(new BleOtaServerCb());

  BLEService *pService = gServer->createService(BLE_NUS_SERVICE_UUID);

#ifdef OTA_CAMERA
  auto *pRx = pService->createCharacteristic(BLE_NUS_RX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  gTxChar = pService->createCharacteristic(BLE_NUS_TX_UUID, NIMBLE_PROPERTY::NOTIFY);
  auto *pFw = pService->createCharacteristic(BLE_NUS_FW_UUID, NIMBLE_PROPERTY::WRITE_NR);
#else
  BLECharacteristic *pRx = pService->createCharacteristic(
    BLE_NUS_RX_UUID,
    BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);

  gTxChar = pService->createCharacteristic(
    BLE_NUS_TX_UUID, BLECharacteristic::PROPERTY_NOTIFY);
  gTxChar->addDescriptor(new BLE2902());

  BLECharacteristic *pFw = pService->createCharacteristic(
    BLE_NUS_FW_UUID, BLECharacteristic::PROPERTY_WRITE_NR);
#endif
  pRx->setCallbacks(new BleOtaRxCb(false));
  pFw->setCallbacks(new BleOtaRxCb(true));

  pService->start();
  BLEAdvertising *pAdv = BLEDevice::getAdvertising();
  pAdv->addServiceUUID(BLE_NUS_SERVICE_UUID);
#ifdef OTA_CAMERA
  pAdv->enableScanResponse(true);
  pAdv->setName(deviceName);
#else
  pAdv->setScanResponse(true);
#endif
  pAdv->start();

  Serial.printf("[BLE] GATT ready: %s | role=%s | RX/TX/FW=%s/%s/%s\n",
                deviceName ? deviceName : "ZHX_TEC",
                handlers ? handlers->role : "?",
                BLE_NUS_RX_UUID, BLE_NUS_TX_UUID, BLE_NUS_FW_UUID);
}

bool bleOtaConnected() { return gConnected; }
uint16_t bleOtaMtu() { return gMtu.load(); }
