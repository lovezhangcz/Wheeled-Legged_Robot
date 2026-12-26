/* ble_ota.cpp —— BOOT / APP 共用的 BLE 升级与闭环调试通道实现 */
#include "ble_ota.h"
#include "ble_proto.h"
#include "ota_common.h"

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define BLE_NUS_SERVICE_UUID "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_RX_UUID      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_TX_UUID      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_FW_UUID      "6E400004-B5A3-F393-E0A9-E50E24DCCA9E"

#define BLE_TX_QUEUE_SIZE    2048
#define BLE_PROGRESS_EVERY   32

static const BleOtaHandlers *gHandlers = nullptr;
static BLEServer *gServer = nullptr;
static BLECharacteristic *gTxChar = nullptr;
static bool gConnected = false;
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
  uint16_t mtu = BLEDevice::getMTU();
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

void bleOtaPoll() {
  if (!gTxChar || !gConnected) return;
  if (gTxOff >= gTxLen) { gTxLen = gTxOff = 0; return; }
  uint8_t chunk[BLE_PROTO_MAX_TX];
  size_t n = ble_proto_split(gTxQueue, gTxLen, maxPayload(),
                             chunk, sizeof(chunk), &gTxOff);
  if (n == 0) {
    gTxLen = gTxOff = 0;
    return;
  }
  gTxChar->setValue(chunk, n);
  gTxChar->notify();
}

/* ---------------- 命令处理 ---------------- */

static void replyError(const char *code, const char *msg) {
  char resp[256];
  snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"%s:%s\"}", code, msg);
  bleOtaNotify(resp);
}

static void handleCommand(const char *line) {
  if (!gHandlers || !line || line[0] == '\0') return;
  char reply[1800];
  reply[0] = '\0';

  /* 1) 通用命令 */
  if (strncmp(line, "{\"cmd\":\"ping\"", 14) == 0 ||
      strstr(line, "\"ping\"") != nullptr) {
    snprintf(reply, sizeof(reply),
             "{\"ok\":true,\"role\":\"%s\",\"authed\":%s,\"mtu\":%u,\"fw_active\":%u}",
             gHandlers->role, gAuthed ? "true" : "false",
             (unsigned)BLEDevice::getMTU(), (unsigned)gFw.active);
    bleOtaNotify(reply);
    return;
  }

  if (strstr(line, "\"auth\"") != nullptr) {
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
  bool isStatus = (strstr(line, "\"status\"") != nullptr);
  if (!gAuthed && !isStatus) {
    replyError("auth", "send auth first");
    return;
  }

  /* 2) 固件会话命令（BOOT） */
  if (strstr(line, "\"fw_begin\"") != nullptr) {
    if (!gHandlers->onFwBegin) { replyError("fw", "role has no flash"); return; }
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
             "{\"ok\":true,\"action\":\"fw_begin\",\"size\":%u,\"crc\":%u,\"mtu\":%u}",
             (unsigned)size, (unsigned)crc, (unsigned)BLEDevice::getMTU());
    bleOtaNotify(reply);
    return;
  }

  if (strstr(line, "\"fw_end\"") != nullptr) {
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
    int rc = gHandlers->onFwEnd && gHandlers->onFwEnd(reboot, err, sizeof(err));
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

  if (strstr(line, "\"fw_abort\"") != nullptr) {
    if (gHandlers->onFwAbort) gHandlers->onFwAbort();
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
  void onConnect(BLEServer *pServer) {
    gConnected = true;
    gAuthed = false;
    ble_line_init(&gRxLine);
    ble_fw_abort(&gFw);
    gTxLen = gTxOff = 0;
    /* 请求较大 MTU（由客户端发起，这里记录协商结果） */
    Serial.printf("[BLE] connected, mtu=%u\n", (unsigned)BLEDevice::getMTU());
    if (gHandlers && gHandlers->onConnect) gHandlers->onConnect(true);
  }
  void onDisconnect(BLEServer *pServer) {
    gConnected = false;
    gAuthed = false;
    ble_fw_abort(&gFw);
    gTxLen = gTxOff = 0;
    if (gHandlers && gHandlers->onFwAbort) gHandlers->onFwAbort();
    if (gHandlers && gHandlers->onConnect) gHandlers->onConnect(false);
    BLEDevice::startAdvertising();
    Serial.println("[BLE] disconnected, advertising restarted");
  }
};

class BleOtaRxCb : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) {
    String v = pCharacteristic->getValue();
    if (v.length() == 0) return;
    char line[BLE_PROTO_MAX_LINE];
    if (ble_line_feed(&gRxLine, (const uint8_t *)v.c_str(), v.length(),
                      line, sizeof(line))) {
      if (gRxLine.overflow) {
        replyError("rx", "line too long");
      } else {
        handleCommand(line);
      }
    }
  }
};

class BleOtaFwCb : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) {
    String v = pCharacteristic->getValue();
    if (v.length() == 0) return;
    if (!gAuthed) { replyError("auth", "send auth first"); return; }
    if (!gFw.active) { replyError("fw", "send fw_begin first"); return; }
    if (!gHandlers || !gHandlers->onFwWrite) { replyError("fw", "no flash"); return; }
    char err[128] = {0};
    int rc = gHandlers->onFwWrite((const uint8_t *)v.c_str(), v.length(), err, sizeof(err));
    if (rc != 0) {
      replyError("fw_write", err[0] ? err : "failed");
      gHandlers->onFwAbort();
      ble_fw_abort(&gFw);
      return;
    }
    if (ble_fw_feed(&gFw, (const uint8_t *)v.c_str(), v.length()) != 0) {
      replyError("fw_write", "size overflow");
      gHandlers->onFwAbort();
      ble_fw_abort(&gFw);
      return;
    }
    if ((gFw.packets % BLE_PROGRESS_EVERY) == 0 ||
        gFw.received == gFw.expected_size) {
      char resp[160];
      snprintf(resp, sizeof(resp),
               "{\"evt\":\"fw_progress\",\"written\":%u,\"total\":%u,\"crc\":%u}",
               (unsigned)gFw.received, (unsigned)gFw.expected_size,
               (unsigned)gFw.crc);
      /* 进度通知可能撞上正在发送的响应，允许丢弃 */
      bleOtaNotify(resp);
    }
  }
};

/* ---------------- 启动 ---------------- */

void bleOtaStart(const BleOtaHandlers *handlers, const char *deviceName) {
  gHandlers = handlers;
  ble_line_init(&gRxLine);
  ble_fw_abort(&gFw);
  gTxLen = gTxOff = 0;

  BLEDevice::init(deviceName ? deviceName : "ZHX_TEC");
  gServer = BLEDevice::createServer();
  gServer->setCallbacks(new BleOtaServerCb());

  BLEService *pService = gServer->createService(BLE_NUS_SERVICE_UUID);

  BLECharacteristic *pRx = pService->createCharacteristic(
    BLE_NUS_RX_UUID,
    BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  pRx->setCallbacks(new BleOtaRxCb());

  gTxChar = pService->createCharacteristic(
    BLE_NUS_TX_UUID, BLECharacteristic::PROPERTY_NOTIFY);
  gTxChar->addDescriptor(new BLE2902());

  BLECharacteristic *pFw = pService->createCharacteristic(
    BLE_NUS_FW_UUID, BLECharacteristic::PROPERTY_WRITE_NR);
  pFw->setCallbacks(new BleOtaFwCb());

  pService->start();
  BLEAdvertising *pAdv = BLEDevice::getAdvertising();
  pAdv->addServiceUUID(BLE_NUS_SERVICE_UUID);
  pAdv->setScanResponse(true);
  pAdv->start();

  Serial.printf("[BLE] GATT ready: %s | role=%s | RX/TX/FW=%s/%s/%s\n",
                deviceName ? deviceName : "ZHX_TEC",
                handlers ? handlers->role : "?",
                BLE_NUS_RX_UUID, BLE_NUS_TX_UUID, BLE_NUS_FW_UUID);
}

bool bleOtaConnected() { return gConnected; }
uint16_t bleOtaMtu() { return BLEDevice::getMTU(); }
