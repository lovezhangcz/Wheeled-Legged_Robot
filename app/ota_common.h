/* ota_common.h —— boot 与 app 工程共用的局域网 OTA 基础模块
 * 目标平台：ESP32-S3 / Arduino-ESP32 3.1.3
 * 共用分区表：partitions.csv（factory = boot，ota_0 / ota_1 = app 双槽）
 * 注意：boot/ 与 app/ 中的 ota_common.{h,cpp} 必须保持完全一致。
 */
#ifndef OTA_COMMON_H
#define OTA_COMMON_H

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>

#define OTA_NVS_NAMESPACE     "ota_net"
#define OTA_DEFAULT_MDNS      "wheelrobot"
#define OTA_DEFAULT_AP_PASS   "12345678"
#define OTA_DEFAULT_OTA_USER  "admin"
#define OTA_DEFAULT_OTA_PASS  "12345678"
#define OTA_CONNECT_TIMEOUT_MS 15000

struct RobotNetConfig {
  char ssid[33];
  char password[65];
  char otaUser[33];
  char otaPassword[33];
  char mdnsName[32];
  bool useStaticIP;
  IPAddress localIP;
  IPAddress gateway;
  IPAddress subnet;
  IPAddress dns;

  RobotNetConfig();
};

/* 从 NVS 读取共享网络配置；首次烧录返回 false */
bool otaNetLoad(RobotNetConfig &cfg);

/* 保存共享网络配置到 NVS（boot 配网页调用） */
void otaNetSave(const RobotNetConfig &cfg);

/* 连接共同局域网；失败时如提供 fallbackApSsid 则启动 AP 配网兜底 */
bool otaNetConnect(const RobotNetConfig &cfg, uint32_t timeoutMs = OTA_CONNECT_TIMEOUT_MS,
                   const char *fallbackApSsid = nullptr,
                   const char *fallbackApPass = OTA_DEFAULT_AP_PASS);

/* HTTP Basic Auth 鉴权；失败时自动回 401 */
bool otaCheckAuth(WebServer &server, const RobotNetConfig &cfg);

String otaCurrentPartition();       // 当前运行分区 label
String otaBootPartition();          // 下次启动分区 label
String otaPrevSlot();               // 上一次成功运行的 app 槽位（用于回滚）
void   otaSetPrevSlot(const String &label);
bool   otaSetBootPartition(const char *label);
String otaBuildInfo(const char *role);
void   otaPrintStatus(const char *role);

#endif
