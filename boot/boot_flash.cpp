/* boot_flash.cpp —— OTA 固件写入会话，供 HTTP 与 BLE 共用
 *
 * 注意：esp_ota_begin() 会擦除整个 OTA 分区（约 2MB），耗时可达数十秒。
 * 若在 BLE onWrite 回调或 Arduino loop() 中同步执行，会分别阻塞 BLE 协议栈
 * 或 bleOtaPoll()，导致命令回复/fw_ready 通知发不出去。
 * 因此 BLE 通道的擦除交给独立低优先级任务，主循环只轮询完成标志；
 * HTTP 通道（同属主循环上下文）仍由 bootFlashWrite() 内的 ensureStarted() 同步完成。
 */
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
static volatile bool sActive = false;
static bool sPending = false;
static volatile bool sEraseTaskRunning = false;
static volatile bool sEraseDone = false;
static volatile bool sAbortRequested = false;
static volatile esp_err_t sEraseErr = ESP_OK;

static void setErr(char *err, size_t cap, const char *msg) {
  if (err && cap) snprintf(err, cap, "%s", msg);
}

/* 独立任务：擦除 OTA 分区（不阻塞 loop 与 BLE 任务） */
static void eraseTask(void *) {
  const esp_partition_t *target = sTarget;   /* 先复制，避免 abort 时被清空 */
  esp_err_t e = esp_ota_begin(target, OTA_SIZE_UNKNOWN, &sHandle);
  sEraseErr = e;
  if (e == ESP_OK) {
    if (sAbortRequested) {
      esp_ota_abort(sHandle);
      sActive = false;
      sHandle = 0;
    } else {
      sWritten = 0;
      sActive = true;
      Serial.printf("[OTA] flash begin -> %s (%u bytes)\n", target->label, (unsigned)sExpected);
    }
  }
  sEraseDone = true;
  sEraseTaskRunning = false;
  vTaskDelete(nullptr);
}

/* 主循环上下文的同步擦除（HTTP 通道用） */
static bool startEraseSync(char *err, size_t cap) {
  if (sActive) return true;
  if (!sPending || !sTarget) { setErr(err, cap, "no active session"); return false; }
  sPending = false;
  esp_err_t e = esp_ota_begin(sTarget, OTA_SIZE_UNKNOWN, &sHandle);
  if (e != ESP_OK) {
    setErr(err, cap, esp_err_to_name(e));
    sTarget = nullptr;
    sExpected = 0;
    return false;
  }
  sWritten = 0;
  sActive = true;
  Serial.printf("[OTA] flash begin -> %s (%u bytes)\n", sTarget->label, (unsigned)sExpected);
  return true;
}

static bool ensureStarted(char *err, size_t cap) {
  if (sActive) return true;
  if (sPending) return startEraseSync(err, cap) && sActive;
  if (sEraseTaskRunning) {           /* 理论上不会发生：BLE 客户端会等 fw_ready */
    while (sEraseTaskRunning) delay(10);
    return sActive;
  }
  setErr(err, cap, "no active session");
  return false;
}

bool bootFlashBegin(uint32_t size, char *err, size_t errCap) {
  if (sActive || sPending || sEraseTaskRunning) {
    setErr(err, errCap, "session already active"); return false;
  }
  if (size == 0) { setErr(err, errCap, "empty image"); return false; }
  sTarget = esp_ota_get_next_update_partition(nullptr);
  if (sTarget == nullptr) { setErr(err, errCap, "no OTA slot"); return false; }
  if (size > sTarget->size) { setErr(err, errCap, "image larger than OTA slot"); return false; }

  String before = otaBootPartition();
  if (before == "ota_0" || before == "ota_1") otaSetPrevSlot(before);

  sExpected = size;
  sWritten = 0;
  sEraseErr = ESP_OK;
  sEraseDone = false;
  sAbortRequested = false;
  sPending = true;
  Serial.printf("[OTA] flash queued -> %s (%u bytes)\n", sTarget->label, (unsigned)size);
  return true;
}

/* 主循环调用；不阻塞。返回 true 表示本次刚刚完成擦除并进入可写状态 */
bool bootFlashPoll(char *err, size_t errCap) {
  if (sEraseDone) {
    sEraseDone = false;
    if (sEraseErr != ESP_OK) {
      setErr(err, errCap, esp_err_to_name(sEraseErr));
      sTarget = nullptr;
      sExpected = 0;
      return false;
    }
    return true;
  }
  if (sPending && !sEraseTaskRunning) {
    sPending = false;
    sEraseTaskRunning = true;
    xTaskCreate(eraseTask, "ota_erase", 8192, nullptr, 1, nullptr);
  }
  return false;
}

bool bootFlashReady() { return sActive; }

bool bootFlashWrite(const uint8_t *data, size_t len, char *err, size_t errCap) {
  if (!ensureStarted(err, errCap)) return false;
  if (!data || len == 0) { setErr(err, errCap, "empty chunk"); return false; }
  if ((uint64_t)sWritten + (uint64_t)len > (uint64_t)sExpected) {
    setErr(err, errCap, "size overflow"); return false;
  }
  esp_err_t e = esp_ota_write(sHandle, data, len);
  if (e != ESP_OK) { setErr(err, errCap, esp_err_to_name(e)); return false; }
  sWritten += (uint32_t)len;
  return true;
}

bool bootFlashEnd(char *err, size_t errCap) {
  if (!ensureStarted(err, errCap)) return false;
  esp_err_t e = esp_ota_end(sHandle);
  if (e != ESP_OK) {
    setErr(err, errCap, esp_err_to_name(e));
    sActive = false; sHandle = 0; sTarget = nullptr;
    return false;
  }
  e = esp_ota_set_boot_partition(sTarget);
  if (e != ESP_OK) {
    setErr(err, errCap, esp_err_to_name(e));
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
  if (sEraseTaskRunning) {
    sAbortRequested = true;          /* 由 eraseTask 收尾，避免释放正在使用的分区 */
    sPending = false;
    sExpected = 0;
    sWritten = 0;
    return;
  }
  if (sActive) {
    esp_ota_abort(sHandle);
    Serial.printf("[OTA] flash aborted at %u/%u bytes\n", (unsigned)sWritten, (unsigned)sExpected);
  }
  sActive = false;
  sPending = false;
  sEraseDone = false;
  sHandle = 0;
  sTarget = nullptr;
  sExpected = 0;
  sWritten = 0;
}

uint32_t bootFlashWritten() { return sWritten; }
