/* ota_app.h —— APP 工程侧的局域网 OTA 入口
 * 作用：
 *   1) 在 WebConfig 的 80 端口服务上追加 /ota/enter 与 /ota/status；
 *   2) 支持板载 BOOT 键（GPIO0）长按 3 秒进入 BOOT 升级模式；
 *   3) 触发后先安全停车，再设置启动分区为 factory 并重启到 BOOT。
 */
#ifndef OTA_APP_H
#define OTA_APP_H

#include "ota_common.h"

typedef void (*OtaStopMotorsCallback)();

void otaAppSetup(WebServer *server, OtaStopMotorsCallback stopCb = nullptr);
void otaAppRequestEnterBoot(uint32_t delayMs = 1500);

/* 必须在 loop() 最开头调用；返回 true 表示已进入重启流程，调用方应立即 return */
bool otaAppPoll();

#endif
