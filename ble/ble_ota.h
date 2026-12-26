/* ble_ota.h —— BOOT / APP 共用的 BLE 升级与闭环调试通道
 *
 * 在兼容原厂 NUS 服务 (6E400001-...) 的基础上扩展：
 *   RX  6E400002-...  WRITE / WRITE_NR : JSON 命令（'\n' 结尾，支持分片）
 *   TX  6E400003-...  NOTIFY           : JSON 响应 / 遥测（自动按 MTU 分片）
 *   FW  6E400004-...  WRITE_NR         : LE32 文件偏移 + 固件分片（仅 BOOT 使用）
 *
 * 命令集（JSON）：
 *   {"cmd":"ping"}
 *   {"cmd":"auth","pass":"..."}                 默认密码见 ota_net NVS
 *   {"cmd":"status"} / {"cmd":"telemetry"}       APP 遥测
 *   {"cmd":"config"} / {"cmd":"config_set",...}  APP 参数
 *   {"cmd":"ota_enter"} / {"cmd":"bootapp"} / {"cmd":"rollback"} / {"cmd":"reboot"}
 *   {"cmd":"fw_begin","proto":2,"size":N,"crc":C}          BOOT 固件会话开始
 *   {"cmd":"fw_sync"}                          每窗口确认累计字节数和 CRC
 *   {"cmd":"fw_end","reboot":true}               BOOT 校验并切换启动分区
 *   {"cmd":"fw_abort"}                           中止会话
 *
 * 使用：在 setup() 中调用 bleOtaStart(&handlers)，在 loop() 中调用 bleOtaPoll()。
 */
#ifndef BLE_OTA_H
#define BLE_OTA_H

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

struct BleOtaHandlers {
  const char *role;   /* "app" 或 "boot" */

  /* 必须由业务侧实现的命令处理：返回 true 表示已处理并填充 reply */
  bool (*onCommand)(const char *json, char *reply, size_t replyCap);

  /* 仅 BOOT 需要；APP 可全部传 nullptr */
  int  (*onFwBegin)(uint32_t size, uint32_t crc, char *err, size_t errCap);
  int  (*onFwWrite)(const uint8_t *data, size_t len, char *err, size_t errCap);
  int  (*onFwEnd)(bool reboot, char *err, size_t errCap);
  void (*onFwAbort)();

  /* 可选：连接状态变化（用于暂停 BLE 广播 / 降低冲突） */
  void (*onConnect)(bool connected);
};

void bleOtaStart(const BleOtaHandlers *handlers, const char *deviceName = "ZHX_TEC");
void bleOtaPoll();
bool bleOtaConnected();
uint16_t bleOtaMtu();
bool bleOtaNotify(const char *jsonLine);   /* 主动推送一条 JSON（自动加 \n 并分片） */

/* JSON 小工具（供业务侧复用） */
bool bleJsonNumber(const char *s, const char *key, float &out);
bool bleJsonUInt(const char *s, const char *key, uint32_t &out);
bool bleJsonBool(const char *s, const char *key, bool &out);
bool bleJsonString(const char *s, const char *key, char *out, size_t cap);

#endif /* BLE_OTA_H */
