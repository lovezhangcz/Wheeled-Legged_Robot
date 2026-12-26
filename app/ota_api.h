/* ota_api.h —— 机器可读的局域网 JSON API（供脚本 / AI 自动闭环调试）
 * GET  /api/status      设备与分区状态
 * GET  /api/telemetry   实时倾角/角速度/轮速/控制量/电量（高频采样）
 * GET  /api/config      完整参数（含低/高腿 7×3 PID 数组）
 * POST /api/config      JSON 局部更新参数；persist=true 时写 NVS，否则仅在线生效
 * POST /api/ota/enter   安全停车并重启进入 BOOT 升级模式（返回 JSON）
 */
#ifndef OTA_API_H
#define OTA_API_H

#include "ota_common.h"
#include "WebConfig.h"
#include <stddef.h>

void otaApiSetup(WebServer *server, WebConfig *webConfig);

/* BLE 通道复用同一套业务处理，返回 true 表示已填充 reply */
bool otaBleCommand(const char *json, char *reply, size_t cap);

#endif
