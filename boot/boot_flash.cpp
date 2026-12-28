/* HTTP 和 BLE 的写入操作都由 BOOT loop 串行执行。按需擦除，避免整槽擦除阻塞连接。 */
#include "boot_flash.h"
#include "ota_common.h"
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <stdio.h>
#include <string.h>

static esp_ota_handle_t sHandle = 0;
static const esp_partition_t *sTarget = nullptr;
static uint32_t sExpected = 0;
static uint32_t sWritten = 0;
static bool sActive = false;

// Arduino 的 app_desc 中 project_name 对所有 sketch 都相同。校验 APP 专用标记，
// 防止通过浏览器把同芯片的 BOOT 或厂商示例设为启动应用。支持分片跨界。
// 模式拆为首字节和余串，BOOT 自身的只读数据中不能出现完整 APP 标识。
static constexpr char markerSuffix[] = "ota_proto\":2,\"flash_mode\":\"dio\"";
static size_t markerBytes;
static bool foundApp;
static void checkMarker(const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len && !foundApp; ++i) {
    if (markerBytes && data[i] == markerSuffix[markerBytes - 1]) {
      foundApp = ++markerBytes == sizeof(markerSuffix);
    } else {
      markerBytes = data[i] == '"';
    }
  }
}

static void setErr(char *err, size_t cap, const char *msg) {
  if (err && cap) snprintf(err, cap, "%s", msg);
}

String bootLastApp() {
  String selected = otaBootPartition();
  if (selected == "ota_0" || selected == "ota_1") return selected;
  Preferences prefs;
  String last;
  if (prefs.begin(OTA_NVS_NAMESPACE, true)) {
    last = prefs.getString("last_app", "");
    prefs.end();
  }
  if (last == "ota_0" || last == "ota_1") return last;
  // 兼容没有 last_app 的旧设备。旧 BOOT 总是写入 ota_0。
  for (const char *name : {"ota_0", "ota_1"}) {
    const auto *part = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, name);
    esp_app_desc_t desc;
    if (part && esp_ota_get_partition_description(part, &desc) == ESP_OK) return name;
  }
  return "";
}

const esp_partition_t *bootUpdateTarget() {
  const char *label = bootLastApp() == "ota_0" ? "ota_1" : "ota_0";
  return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, label);
}

bool bootFlashBegin(uint32_t size, char *err, size_t errCap) {
  if (sActive) { setErr(err, errCap, "session already active"); return false; }
  if (size == 0) { setErr(err, errCap, "empty image"); return false; }
  sTarget = bootUpdateTarget();
  if (!sTarget) { setErr(err, errCap, "no OTA slot"); return false; }
  if (size != OTA_SIZE_UNKNOWN && size > sTarget->size) { setErr(err, errCap, "image larger than OTA slot"); return false; }
  String last = bootLastApp();
  if (last.length()) otaSetPrevSlot(last);
  esp_err_t e = esp_ota_begin(sTarget, OTA_WITH_SEQUENTIAL_WRITES, &sHandle);
  if (e != ESP_OK) { setErr(err, errCap, esp_err_to_name(e)); return false; }
  foundApp = false;
  markerBytes = 0;
  sExpected = size;
  sWritten = 0;
  sActive = true;
  return true;
}

bool bootFlashReady() { return sActive; }

bool bootFlashWrite(const uint8_t *data, size_t len, char *err, size_t errCap) {
  if (!sActive) { setErr(err, errCap, "no active session"); return false; }
  if (!data || len == 0) { setErr(err, errCap, "empty chunk"); return false; }
  if (len > sTarget->size - sWritten || len > sExpected - sWritten) {
    setErr(err, errCap, "size overflow"); return false;
  }
  esp_err_t e = esp_ota_write(sHandle, data, len);
  if (e != ESP_OK) { setErr(err, errCap, esp_err_to_name(e)); return false; }
  if (!foundApp) checkMarker(data, len);
  sWritten += (uint32_t)len;
  return true;
}

bool bootFlashEnd(char *err, size_t errCap) {
  if (!sActive) { setErr(err, errCap, "no active session"); return false; }
  if (!foundApp || (sExpected != OTA_SIZE_UNKNOWN && sWritten != sExpected)) {
    bootFlashAbort();
    setErr(err, errCap, foundApp ? "incomplete image" : "missing OTA APP marker");
    return false;
  }
  esp_err_t e = esp_ota_end(sHandle);
  if (e != ESP_OK) {
    snprintf(err, errCap, "esp_ota_end %s", esp_err_to_name(e));
    sActive = false; sHandle = 0; sTarget = nullptr;
    return false;
  }
  e = esp_ota_set_boot_partition(sTarget);
  if (e != ESP_OK) {
    snprintf(err, errCap, "set_boot %s", esp_err_to_name(e));
    sActive = false; sHandle = 0; sTarget = nullptr;
    return false;
  }
  const char *label = sTarget->label;
  uint32_t n = sWritten;
  sActive = false; sHandle = 0; sTarget = nullptr;
  Serial.printf("[OTA] flash OK -> %s (%u bytes)\n", label, (unsigned)n);
  (void)err; (void)errCap;
  return true;
}

void bootFlashAbort() {
  if (sActive) esp_ota_abort(sHandle);
  sActive = false;
  sHandle = 0;
  sTarget = nullptr;
  sExpected = sWritten = 0;
}
