/* ota_api.cpp —— 机器可读的局域网 JSON API（零第三方依赖） */
#include "ota_api.h"
#include "ota_app.h"
#include "ble_ota.h"
#include <atomic>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(CONFIG_ESPTOOLPY_FLASHMODE_DIO)
#error "This board needs DIO 80 MHz (FlashMode=dio) for reliable OTA flash reads"
#endif

// 来自 app.ino 的实时状态变量
extern float LQR_angle;
extern float LQR_gyro;
extern float LQR_speed;
extern float LQR_distance;
extern float LQR_u;
extern float YAW_gyro;
extern float YAW_angle;
extern float YAW_output;
extern float robot_speed_curr;
extern float angle_zeropoint;
extern int current_Angle_servoL;
extern int current_Angle_servoR;
extern std::atomic<uint8_t> battery_status_flag;
extern std::atomic<bool> balancing;
extern std::atomic<bool> angleMonitorMode;
extern std::atomic<bool> robotReady;
static char imageSha[65];

static WebServer *apiServer = nullptr;
static WebConfig *apiConfig = nullptr;

static String num(float v) {
  if (!isfinite(v)) return "0";
  String s = String(v, 3);
  if (s == "-0.000") s = "0.000";
  return s;
}

/* 极简 JSON 解析：只支持平铺键值、数字数组与布尔，满足闭环调参需要 */
static int findKey(const String &s, const char *key) {
  String k = String("\"") + key + "\"";
  return s.indexOf(k);
}

static bool jsonNumber(const String &s, const char *key, float &out) {
  int i = findKey(s, key);
  if (i < 0) return false;
  i = s.indexOf(':', i + (int)strlen(key) + 2);
  if (i < 0) return false;
  i++;
  while (i < (int)s.length() && isspace((unsigned char)s[i])) i++;
  const char *p = s.c_str() + i;
  char *end = nullptr;
  float v = strtof(p, &end);
  if (end == p) return false;
  out = v;
  return true;
}

static bool jsonBool(const String &s, const char *key, bool &out) {
  int i = findKey(s, key);
  if (i < 0) return false;
  i = s.indexOf(':', i + (int)strlen(key) + 2);
  if (i < 0) return false;
  i++;
  while (i < (int)s.length() && isspace((unsigned char)s[i])) i++;
  if (s.substring(i, i + 4) == "true") { out = true; return true; }
  if (s.substring(i, i + 5) == "false") { out = false; return true; }
  return false;
}

static bool jsonArray(const String &s, const char *key, float *out, int n) {
  int i = findKey(s, key);
  if (i < 0) return false;
  i = s.indexOf('[', i + (int)strlen(key) + 2);
  int e = s.indexOf(']', i + 1);
  if (i < 0 || e < 0) return false;
  String arr = s.substring(i + 1, e);
  int pos = 0;
  for (int k = 0; k < n; k++) {
    int comma = arr.indexOf(',', pos);
    String tok = (comma < 0) ? arr.substring(pos) : arr.substring(pos, comma);
    tok.trim();
    out[k] = tok.toFloat();
    if (comma < 0) break;
    pos = comma + 1;
  }
  return true;
}

static String statusJson() {
  RobotNetConfig cfg;
  otaNetLoad(cfg);
  String json = "{";
  json += OTA_ID_JSON "\"role\":\"app\",\"ota_proto\":2,\"flash_mode\":\"dio\",";
  json += "\"sha256\":\"" + String(imageSha) + "\",";
  json += "\"balancing\":" + String(balancing ? "true" : "false") + ",";
  json += "\"battery_flag\":" + String((int)battery_status_flag) + ",";
  json += "\"robot_ready\":" + String(robotReady ? "true" : "false") + ",";
#ifdef ROBOT_OTA_MAINTENANCE
  json += "\"maintenance\":true,\"ip\":\"0.0.0.0\",\"rssi\":0,";
#else
  json += "\"maintenance\":false,";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"rssi\":" + String(WiFi.RSSI()) + ",";
#endif
  json += "\"running\":\"" + otaCurrentPartition() + "\",";
  json += "\"next_boot\":\"" + otaBootPartition() + "\",";
  json += "\"prev_slot\":\"" + otaPrevSlot() + "\",";
  json += "\"build\":\"" + String(__DATE__) + " " + __TIME__ + "\",";
  json += "\"uptime_ms\":" + String(millis()) + ",";
  json += "\"mdns\":\"" + String(cfg.mdnsName) + ".local\",";
  json += "\"monitor_mode\":" + String(angleMonitorMode ? "true" : "false");
  json += "}";
  return json;
}

static String telemetryJson() {
  if (!robotReady) return "{\"ok\":false,\"error\":\"robot not ready\"}";
  String json = "{";
  json += "\"role\":\"app\",\"t_ms\":" + String(millis()) + ",";
  json += "\"balancing\":" + String(balancing ? "true" : "false") + ",";
  json += "\"angle\":" + num(LQR_angle) + ",";
  json += "\"gyro\":" + num(LQR_gyro) + ",";
  json += "\"speed\":" + num(LQR_speed) + ",";
  json += "\"distance\":" + num(LQR_distance) + ",";
  json += "\"wheel_speed\":" + num(robot_speed_curr) + ",";
  json += "\"lqr_u\":" + num(LQR_u) + ",";
  json += "\"yaw_angle\":" + num(YAW_angle) + ",";
  json += "\"yaw_gyro\":" + num(YAW_gyro) + ",";
  json += "\"yaw_output\":" + num(YAW_output) + ",";
  json += "\"angle_zeropoint\":" + num(angle_zeropoint) + ",";
  json += "\"servo_l\":" + String(current_Angle_servoL) + ",";
  json += "\"servo_r\":" + String(current_Angle_servoR) + ",";
  json += "\"battery_flag\":" + String((int)battery_status_flag) + ",";
  json += "\"monitor_mode\":" + String(angleMonitorMode ? "true" : "false") + ",";
  json += "\"rssi\":" + String(WiFi.RSSI());
  json += "}";
  return json;
}

static void handleApiStatus() {
  apiServer->send(200, "application/json", statusJson());
}

static void handleApiTelemetry() {
  apiServer->send(200, "application/json", telemetryJson());
}

static String configToJson(const RobotConfig &c) {
  String j = "{";
  j += "\"servo_l_init\":" + String(c.servo_l_init_angle) + ",";
  j += "\"servo_r_init\":" + String(c.servo_r_init_angle) + ",";
  j += "\"angle_zero_low\":" + num(c.angle_zeropoint_low) + ",";
  j += "\"angle_zero_high\":" + num(c.angle_zeropoint_high) + ",";
  j += "\"deadzone\":" + String(c.deadzone_threshold) + ",";
  j += "\"speed_low\":" + num(c.speed_ratio_low) + ",";
  j += "\"speed_high\":" + num(c.speed_ratio_high) + ",";
  j += "\"rc1t0_low\":" + num(c.rc_1t0_smooth_low) + ",";
  j += "\"rc1t0_high\":" + num(c.rc_1t0_smooth_high) + ",";
  j += "\"rc0t1_low\":" + num(c.rc_0t1_smooth_low) + ",";
  j += "\"rc0t1_high\":" + num(c.rc_0t1_smooth_high) + ",";
  j += "\"rc_high_1t0\":" + num(c.rc_high_1t0_smooth) + ",";
  j += "\"rc_high_0t1\":" + num(c.rc_high_0t1_smooth) + ",";
  j += "\"joy_y_scale\":" + num(c.joy_y_scale) + ",";
  j += "\"joy_x_scale\":" + num(c.joy_x_scale) + ",";
  j += "\"peek_angle_l\":" + String(c.peek_angle_delta_l) + ",";
  j += "\"peek_angle_r\":" + String(c.peek_angle_delta_r) + ",";
  j += "\"spin_ratio\":" + String(c.spin_speed_ratio) + ",";
  const char *groups[6] = {"low_p", "low_i", "low_d", "high_p", "high_i", "high_d"};
  const float *arrays[6] = {c.low_pid_p, c.low_pid_i, c.low_pid_d,
                            c.high_pid_p, c.high_pid_i, c.high_pid_d};
  for (int g = 0; g < 6; g++) {
    j += String("\"") + groups[g] + "\":[";
    for (int i = 0; i < 7; i++) {
      if (i) j += ",";
      j += num(arrays[g][i]);
    }
    j += "],";
  }
  j += "\"persist\":false";
  j += "}";
  return j;
}

static void handleApiGetConfig() {
  apiServer->send(200, "application/json", configToJson(apiConfig->getConfig()));
}

static bool applyConfigJson(const String &body, bool persist) {
  if (apiConfig == nullptr) return false;
  RobotConfig c = apiConfig->getConfig();
  float v;
  if (jsonNumber(body, "servo_l_init", v)) c.servo_l_init_angle = (int)lroundf(v);
  if (jsonNumber(body, "servo_r_init", v)) c.servo_r_init_angle = (int)lroundf(v);
  if (jsonNumber(body, "angle_zero_low", v)) c.angle_zeropoint_low = v;
  if (jsonNumber(body, "angle_zero_high", v)) c.angle_zeropoint_high = v;
  if (jsonNumber(body, "deadzone", v)) c.deadzone_threshold = (int)lroundf(v);
  if (jsonNumber(body, "speed_low", v)) c.speed_ratio_low = v;
  if (jsonNumber(body, "speed_high", v)) c.speed_ratio_high = v;
  if (jsonNumber(body, "rc1t0_low", v)) c.rc_1t0_smooth_low = v;
  if (jsonNumber(body, "rc1t0_high", v)) c.rc_1t0_smooth_high = v;
  if (jsonNumber(body, "rc0t1_low", v)) c.rc_0t1_smooth_low = v;
  if (jsonNumber(body, "rc0t1_high", v)) c.rc_0t1_smooth_high = v;
  if (jsonNumber(body, "rc_high_1t0", v)) c.rc_high_1t0_smooth = v;
  if (jsonNumber(body, "rc_high_0t1", v)) c.rc_high_0t1_smooth = v;
  if (jsonNumber(body, "joy_y_scale", v)) c.joy_y_scale = v;
  if (jsonNumber(body, "joy_x_scale", v)) c.joy_x_scale = v;
  if (jsonNumber(body, "peek_angle_l", v)) c.peek_angle_delta_l = (int)lroundf(v);
  if (jsonNumber(body, "peek_angle_r", v)) c.peek_angle_delta_r = (int)lroundf(v);
  if (jsonNumber(body, "spin_ratio", v)) c.spin_speed_ratio = (int)lroundf(v);

  float arr[7];
  const char *groups[6] = {"low_p", "low_i", "low_d", "high_p", "high_i", "high_d"};
  float *arrays[6] = {c.low_pid_p, c.low_pid_i, c.low_pid_d,
                      c.high_pid_p, c.high_pid_i, c.high_pid_d};
  for (int g = 0; g < 6; g++) {
    if (jsonArray(body, groups[g], arr, 7)) {
      for (int i = 0; i < 7; i++) arrays[g][i] = arr[i];
    }
  }

  if (persist) apiConfig->saveConfig(c);   // 写 NVS
  apiConfig->applyConfig(c);               // 立即生效（updateFlag -> applyConfigUpdate）
  return true;
}

static void handleApiPostConfig() {
  RobotNetConfig net;
  otaNetLoad(net);
  if (!otaCheckAuth(*apiServer, net)) return;

  String body = apiServer->arg("plain");
  if (body.length() == 0) body = apiServer->arg("body");
  if (body.length() == 0) {
    apiServer->send(400, "application/json", "{\"ok\":false,\"error\":\"empty JSON body\"}");
    return;
  }
  bool persist = false;
  jsonBool(body, "persist", persist);
  applyConfigJson(body, persist);
  apiServer->send(200, "application/json",
                  persist ? "{\"ok\":true,\"persist\":true}"
                          : "{\"ok\":true,\"persist\":false}");
}

static void handleApiOtaEnter() {
  RobotNetConfig net;
  otaNetLoad(net);
  if (!otaCheckAuth(*apiServer, net)) return;
  otaAppRequestEnterBoot(1500);
  apiServer->send(200, "application/json",
                  "{\"ok\":true,\"action\":\"enter_boot\",\"reboot\":true}");
}

void otaApiSetup(WebServer *server, WebConfig *webConfig) {
  uint8_t digest[32];
  if (esp_partition_get_sha256(esp_ota_get_running_partition(), digest) == ESP_OK) {
    for (unsigned i = 0; i < sizeof(digest); ++i) {
      snprintf(imageSha + 2 * i, 3, "%02x", digest[i]);
    }
  }
  apiServer = server;
  apiConfig = webConfig;
  if (apiServer == nullptr || apiConfig == nullptr) return;
  apiServer->on("/api/status", HTTP_GET, handleApiStatus);
  apiServer->on("/api/telemetry", HTTP_GET, handleApiTelemetry);
  apiServer->on("/api/config", HTTP_GET, handleApiGetConfig);
  apiServer->on("/api/config", HTTP_POST, handleApiPostConfig);
  apiServer->on("/api/ota/enter", HTTP_POST, handleApiOtaEnter);
  apiServer->on("/api/ota/enter", HTTP_GET, handleApiOtaEnter);
  Serial.println("[OTA] JSON API ready: /api/status /api/telemetry /api/config /api/ota/enter");
}

/* BLE 通道复用同一套遥测 / 调参 / 进升级模式逻辑 */
bool otaBleCommand(const char *json, char *reply, size_t cap) {
  if (!json || !reply || cap == 0) return false;

  if (strstr(json, "\"status\"") != nullptr) {
    snprintf(reply, cap, "%s", statusJson().c_str());
    return true;
  }
  if (strstr(json, "\"telemetry\"") != nullptr) {
    snprintf(reply, cap, "%s", telemetryJson().c_str());
    return true;
  }
  if (strstr(json, "\"config_set\"") != nullptr) {
    bool persist = false;
    jsonBool(json, "persist", persist);
    bool ok = applyConfigJson(String(json), persist);
    snprintf(reply, cap, "{\"ok\":%s,\"action\":\"config_set\",\"persist\":%s}",
             ok ? "true" : "false", persist ? "true" : "false");
    return true;
  }
  if (strstr(json, "\"config\"") != nullptr) {
    snprintf(reply, cap, "%s", configToJson(apiConfig->getConfig()).c_str());
    return true;
  }
  if (strstr(json, "\"ota_enter\"") != nullptr) {
    otaAppRequestEnterBoot(1500);
    snprintf(reply, cap, "{\"ok\":true,\"action\":\"enter_boot\",\"reboot\":true}");
    return true;
  }
  if (strstr(json, "\"net_set\"") != nullptr) {
    /* 复用 ble_ota 的字符串解析，把 WiFi 配网写入共享 NVS（重启后生效） */
    RobotNetConfig cfg;
    otaNetLoad(cfg);
    char tmp[65] = {0};
    if (bleJsonString(json, "ssid", tmp, sizeof(tmp))) strncpy(cfg.ssid, tmp, sizeof(cfg.ssid) - 1);
    if (bleJsonString(json, "pass", tmp, sizeof(tmp))) strncpy(cfg.password, tmp, sizeof(cfg.password) - 1);
    if (bleJsonString(json, "ota_pass", tmp, sizeof(tmp)) && tmp[0])
      strncpy(cfg.otaPassword, tmp, sizeof(cfg.otaPassword) - 1);
    uint32_t v = 0;
    if (bleJsonUInt(json, "ip", v))
      cfg.localIP = IPAddress((v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    if (bleJsonUInt(json, "gw", v))
      cfg.gateway = IPAddress((v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    if (bleJsonUInt(json, "sn", v))
      cfg.subnet = IPAddress((v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    if (bleJsonUInt(json, "dns", v))
      cfg.dns = IPAddress((v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    bool st = false;
    if (bleJsonBool(json, "static", st)) cfg.useStaticIP = st;
    otaNetSave(cfg);
    snprintf(reply, cap, "{\"ok\":true,\"action\":\"net_set\",\"ssid\":\"%s\",\"reboot\":true}", cfg.ssid);
    return true;
  }
  return false;
}
