#include "WebConfig.h"
#include "ota_common.h"
#include "ble_ota.h"

const char* AP_SSID = "ZHX_Robot";
const char* AP_PASSWORD = "12345678";

WebConfig::WebConfig() {
  server = new WebServer(80);
  updateFlag = false;
  getAngleCallback = nullptr;
  monitorModeCallback = nullptr;
  loadDefaultConfig();
  configMutex = xSemaphoreCreateMutex();
}

void WebConfig::begin() {
  Serial.println("WebConfig starting...");

#ifdef ROBOT_OTA_MAINTENANCE
  loadConfig();
#else
  // 局域网 OTA 改造：优先使用 boot 页面写入的共享 WiFi 配置连路由器；
  // 未配网或连接失败时回退原厂 AP，保证始终可以本地调参。
  RobotNetConfig netCfg;
  if (otaNetLoad(netCfg)) {
    otaNetConnect(netCfg, OTA_CONNECT_TIMEOUT_MS, AP_SSID, AP_PASSWORD);
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    Serial.printf("[OTA] Fallback AP: %s / %s  IP: %s\n",
                  AP_SSID, AP_PASSWORD, WiFi.softAPIP().toString().c_str());
  }

  loadConfig();
  Serial.println("Config loaded");
  
  server->on("/", std::bind(&WebConfig::handleRoot, this));
  server->on("/save", std::bind(&WebConfig::handleSave, this));
  server->on("/update", std::bind(&WebConfig::handleUpdate, this));
  server->on("/reset", std::bind(&WebConfig::handleReset, this));
  server->on("/getConfig", std::bind(&WebConfig::handleGetConfig, this));
  server->on("/getAngle", std::bind(&WebConfig::handleGetAngle, this));
  server->on("/setMonitorMode", std::bind(&WebConfig::handleSetMonitorMode, this));
  Serial.println("Routes set");
  
  server->begin();
  Serial.println("Web server started!");
  Serial.print("STA IP: ");
  Serial.println(WiFi.localIP());
  Serial.print("AP IP: ");
  Serial.println(WiFi.softAPIP());
#endif
}

WebServer* WebConfig::getServer() {
  return server;
}

void WebConfig::applyConfig(RobotConfig newConfig) {
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    config = newConfig;
    updateFlag = true;   // 由 loop() 中的 applyConfigUpdate() 立即生效
    xSemaphoreGive(configMutex);
  }
}

void WebConfig::startWebTask() {
  xTaskCreatePinnedToCore(
    webTask,
    "WebTask",
    12288,
    this,
    1,
    &webTaskHandle,
    0
  );
}

void WebConfig::webTask(void *pvParameters) {
  WebConfig *webConfig = static_cast<WebConfig*>(pvParameters);
  
  for (;;) {
    bleOtaPoll();
#ifndef ROBOT_OTA_MAINTENANCE
    webConfig->server->handleClient();
#endif
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

bool WebConfig::hasUpdate() {
  return updateFlag;
}

void WebConfig::clearUpdateFlag() {
  updateFlag = false;
}

RobotConfig WebConfig::getConfig() {
  RobotConfig tempConfig;
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    tempConfig = config;
    xSemaphoreGive(configMutex);
  }
  return tempConfig;
}

void WebConfig::saveConfig(RobotConfig newConfig) {
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    config = newConfig;
    xSemaphoreGive(configMutex);
  }
  
  preferences.begin("robot_config", false);
  
  preferences.putInt("servo_l_init", config.servo_l_init_angle);
  preferences.putInt("servo_r_init", config.servo_r_init_angle);
  preferences.putFloat("angle_zero_low", config.angle_zeropoint_low);
  preferences.putFloat("angle_zero_high", config.angle_zeropoint_high);
  preferences.putInt("deadzone", config.deadzone_threshold);
  preferences.putFloat("speed_low", config.speed_ratio_low);
  preferences.putFloat("speed_high", config.speed_ratio_high);
  preferences.putFloat("rc1t0_low", config.rc_1t0_smooth_low);
  preferences.putFloat("rc1t0_high", config.rc_1t0_smooth_high);
  preferences.putFloat("rc0t1_low", config.rc_0t1_smooth_low);
  preferences.putFloat("rc0t1_high", config.rc_0t1_smooth_high);
  preferences.putFloat("rc_high_1t0", config.rc_high_1t0_smooth);
  preferences.putFloat("rc_high_0t1", config.rc_high_0t1_smooth);
  preferences.putFloat("joy_y_scale", config.joy_y_scale);
  preferences.putFloat("joy_x_scale", config.joy_x_scale);
  preferences.putInt("peek_angle_l", config.peek_angle_delta_l);
  preferences.putInt("peek_angle_r", config.peek_angle_delta_r);
  preferences.putInt("spin_ratio", config.spin_speed_ratio);
  
  for (int i = 0; i < 7; i++) {
    preferences.putFloat(("low_p" + String(i)).c_str(), config.low_pid_p[i]);
    preferences.putFloat(("low_i" + String(i)).c_str(), config.low_pid_i[i]);
    preferences.putFloat(("low_d" + String(i)).c_str(), config.low_pid_d[i]);
    preferences.putFloat(("high_p" + String(i)).c_str(), config.high_pid_p[i]);
    preferences.putFloat(("high_i" + String(i)).c_str(), config.high_pid_i[i]);
    preferences.putFloat(("high_d" + String(i)).c_str(), config.high_pid_d[i]);
  }
  
  preferences.end();
}

void WebConfig::loadDefaultConfig() {
  config.servo_l_init_angle = 90;
  config.servo_r_init_angle = 90;
  config.angle_zeropoint_low = 5.5;
  config.angle_zeropoint_high = 5;
  config.deadzone_threshold = 15;
  config.speed_ratio_low = 1.0f;
  config.speed_ratio_high = 1.8f;
  config.rc_1t0_smooth_low = 0.3f;
  config.rc_1t0_smooth_high = 0.25f;
  config.rc_0t1_smooth_low = 0.15f;
  config.rc_0t1_smooth_high = 0.1f;
  config.rc_high_1t0_smooth = 0.2f;
  config.rc_high_0t1_smooth = 0.15f;
  config.joy_y_scale = 1.0f;
  config.joy_x_scale = 1.0f;
  config.peek_angle_delta_l = 20;
  config.peek_angle_delta_r = 20;
  config.spin_speed_ratio = 3;
  
  float low_p[] = {0.2, 0.01, 0.2, 0.2, 0.1, 0.01, 1};
  float low_i[] = {0, 0, 0, 0, 0, 0, 0};
  float low_d[] = {0, 0, 0, 0, 0, 0, 0};
  float high_p[] = {0.3, 0.02, 0.23, 0.23, 0.1, 0.01, 1};
  float high_i[] = {0, 0, 0, 0, 0, 0, 0};
  float high_d[] = {0, 0, 0, 0, 0, 0, 0};
  
  memcpy(config.low_pid_p, low_p, sizeof(low_p));
  memcpy(config.low_pid_i, low_i, sizeof(low_i));
  memcpy(config.low_pid_d, low_d, sizeof(low_d));
  memcpy(config.high_pid_p, high_p, sizeof(high_p));
  memcpy(config.high_pid_i, high_i, sizeof(high_i));
  memcpy(config.high_pid_d, high_d, sizeof(high_d));
}

void WebConfig::loadConfig() {
  preferences.begin("robot_config", true);
  
  if (!preferences.isKey("servo_l_init")) {
    preferences.end();
    return;
  }
  
  config.servo_l_init_angle = preferences.getInt("servo_l_init", 90);
  config.servo_r_init_angle = preferences.getInt("servo_r_init", 90);
  config.angle_zeropoint_low = preferences.getFloat("angle_zero_low", 7);
  config.angle_zeropoint_high = preferences.getFloat("angle_zero_high", 5);
  config.deadzone_threshold = preferences.getInt("deadzone", 15);
  config.speed_ratio_low = preferences.getFloat("speed_low", 1.0f);
  config.speed_ratio_high = preferences.getFloat("speed_high", 1.8f);
  config.rc_1t0_smooth_low = preferences.getFloat("rc1t0_low", 0.3f);
  config.rc_1t0_smooth_high = preferences.getFloat("rc1t0_high", 0.25f);
  config.rc_0t1_smooth_low = preferences.getFloat("rc0t1_low", 0.15f);
  config.rc_0t1_smooth_high = preferences.getFloat("rc0t1_high", 0.1f);
  config.rc_high_1t0_smooth = preferences.getFloat("rc_high_1t0", 0.2f);
  config.rc_high_0t1_smooth = preferences.getFloat("rc_high_0t1", 0.15f);
  config.joy_y_scale = preferences.getFloat("joy_y_scale", 1.0f);
  config.joy_x_scale = preferences.getFloat("joy_x_scale", 1.0f);
  config.peek_angle_delta_l = preferences.getInt("peek_angle_l", 20);
  config.peek_angle_delta_r = preferences.getInt("peek_angle_r", 20);
  config.spin_speed_ratio = preferences.getInt("spin_ratio", 3);
  
  for (int i = 0; i < 7; i++) {
    config.low_pid_p[i] = preferences.getFloat(("low_p" + String(i)).c_str(), 0);
    config.low_pid_i[i] = preferences.getFloat(("low_i" + String(i)).c_str(), 0);
    config.low_pid_d[i] = preferences.getFloat(("low_d" + String(i)).c_str(), 0);
    config.high_pid_p[i] = preferences.getFloat(("high_p" + String(i)).c_str(), 0);
    config.high_pid_i[i] = preferences.getFloat(("high_i" + String(i)).c_str(), 0);
    config.high_pid_d[i] = preferences.getFloat(("high_d" + String(i)).c_str(), 0);
  }
  
  if (config.low_pid_p[0] == 0) {
    float low_p[] = {0.2, 0.01, 0.2, 0.2, 0.1, 0.01, 1};
    float low_i[] = {0, 0, 0, 0, 0, 0, 0};
    float low_d[] = {0, 0, 0, 0, 0, 0, 0};
    float high_p[] = {0.3, 0.02, 0.23, 0.23, 0.1, 0.01, 1};
    float high_i[] = {0, 0, 0, 0, 0, 0, 0};
    float high_d[] = {0, 0, 0, 0, 0, 0, 0};
    
    memcpy(config.low_pid_p, low_p, sizeof(low_p));
    memcpy(config.low_pid_i, low_i, sizeof(low_i));
    memcpy(config.low_pid_d, low_d, sizeof(low_d));
    memcpy(config.high_pid_p, high_p, sizeof(high_p));
    memcpy(config.high_pid_i, high_i, sizeof(high_i));
    memcpy(config.high_pid_d, high_d, sizeof(high_d));
  }
  
  preferences.end();
}

void WebConfig::handleRoot() {
  Serial.println("HTTP: GET /");
  server->send(200, "text/html", generateHTML());
}

void WebConfig::handleSave() {
  Serial.println("HTTP: GET /save");
  
  RobotConfig newConfig;
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    newConfig = config;
    xSemaphoreGive(configMutex);
  }
  
  if (server->hasArg("servo_l_init")) newConfig.servo_l_init_angle = server->arg("servo_l_init").toInt();
  if (server->hasArg("servo_r_init")) newConfig.servo_r_init_angle = server->arg("servo_r_init").toInt();
  if (server->hasArg("angle_zero_low")) newConfig.angle_zeropoint_low = server->arg("angle_zero_low").toFloat();
  if (server->hasArg("angle_zero_high")) newConfig.angle_zeropoint_high = server->arg("angle_zero_high").toFloat();
  if (server->hasArg("deadzone")) newConfig.deadzone_threshold = server->arg("deadzone").toInt();
  if (server->hasArg("speed_low")) newConfig.speed_ratio_low = server->arg("speed_low").toFloat();
  if (server->hasArg("speed_high")) newConfig.speed_ratio_high = server->arg("speed_high").toFloat();
  if (server->hasArg("rc1t0_low")) newConfig.rc_1t0_smooth_low = server->arg("rc1t0_low").toFloat();
  if (server->hasArg("rc1t0_high")) newConfig.rc_1t0_smooth_high = server->arg("rc1t0_high").toFloat();
  if (server->hasArg("rc0t1_low")) newConfig.rc_0t1_smooth_low = server->arg("rc0t1_low").toFloat();
  if (server->hasArg("rc0t1_high")) newConfig.rc_0t1_smooth_high = server->arg("rc0t1_high").toFloat();
  if (server->hasArg("rc_high_1t0")) newConfig.rc_high_1t0_smooth = server->arg("rc_high_1t0").toFloat();
  if (server->hasArg("rc_high_0t1")) newConfig.rc_high_0t1_smooth = server->arg("rc_high_0t1").toFloat();
  if (server->hasArg("joy_y_scale")) newConfig.joy_y_scale = server->arg("joy_y_scale").toFloat();
  if (server->hasArg("joy_x_scale")) newConfig.joy_x_scale = server->arg("joy_x_scale").toFloat();
  if (server->hasArg("peek_angle_l")) newConfig.peek_angle_delta_l = server->arg("peek_angle_l").toInt();
  if (server->hasArg("peek_angle_r")) newConfig.peek_angle_delta_r = server->arg("peek_angle_r").toInt();
  if (server->hasArg("spin_ratio")) newConfig.spin_speed_ratio = server->arg("spin_ratio").toInt();
  
  for (int i = 0; i < 7; i++) {
    if (server->hasArg("low_p" + String(i))) newConfig.low_pid_p[i] = server->arg("low_p" + String(i)).toFloat();
    if (server->hasArg("low_i" + String(i))) newConfig.low_pid_i[i] = server->arg("low_i" + String(i)).toFloat();
    if (server->hasArg("low_d" + String(i))) newConfig.low_pid_d[i] = server->arg("low_d" + String(i)).toFloat();
    if (server->hasArg("high_p" + String(i))) newConfig.high_pid_p[i] = server->arg("high_p" + String(i)).toFloat();
    if (server->hasArg("high_i" + String(i))) newConfig.high_pid_i[i] = server->arg("high_i" + String(i)).toFloat();
    if (server->hasArg("high_d" + String(i))) newConfig.high_pid_d[i] = server->arg("high_d" + String(i)).toFloat();
  }
  
  saveConfig(newConfig);
  server->send(200, "application/json", "{\"success\":true,\"message\":\"Config saved\"}");
}

void WebConfig::handleUpdate() {
  Serial.println("=== HTTP: GET /update ===");
  
  RobotConfig newConfig;
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    newConfig = config;
    xSemaphoreGive(configMutex);
  }
  
  if (server->hasArg("servo_l_init")) newConfig.servo_l_init_angle = server->arg("servo_l_init").toInt();
  if (server->hasArg("servo_r_init")) newConfig.servo_r_init_angle = server->arg("servo_r_init").toInt();
  if (server->hasArg("angle_zero_low")) newConfig.angle_zeropoint_low = server->arg("angle_zero_low").toFloat();
  if (server->hasArg("angle_zero_high")) newConfig.angle_zeropoint_high = server->arg("angle_zero_high").toFloat();
  if (server->hasArg("deadzone")) newConfig.deadzone_threshold = server->arg("deadzone").toInt();
  if (server->hasArg("speed_low")) newConfig.speed_ratio_low = server->arg("speed_low").toFloat();
  if (server->hasArg("speed_high")) newConfig.speed_ratio_high = server->arg("speed_high").toFloat();
  if (server->hasArg("rc1t0_low")) newConfig.rc_1t0_smooth_low = server->arg("rc1t0_low").toFloat();
  if (server->hasArg("rc1t0_high")) newConfig.rc_1t0_smooth_high = server->arg("rc1t0_high").toFloat();
  if (server->hasArg("rc0t1_low")) newConfig.rc_0t1_smooth_low = server->arg("rc0t1_low").toFloat();
  if (server->hasArg("rc0t1_high")) newConfig.rc_0t1_smooth_high = server->arg("rc0t1_high").toFloat();
  if (server->hasArg("rc_high_1t0")) newConfig.rc_high_1t0_smooth = server->arg("rc_high_1t0").toFloat();
  if (server->hasArg("rc_high_0t1")) newConfig.rc_high_0t1_smooth = server->arg("rc_high_0t1").toFloat();
  if (server->hasArg("joy_y_scale")) newConfig.joy_y_scale = server->arg("joy_y_scale").toFloat();
  if (server->hasArg("joy_x_scale")) newConfig.joy_x_scale = server->arg("joy_x_scale").toFloat();
  if (server->hasArg("peek_angle_l")) newConfig.peek_angle_delta_l = server->arg("peek_angle_l").toInt();
  if (server->hasArg("peek_angle_r")) newConfig.peek_angle_delta_r = server->arg("peek_angle_r").toInt();
  if (server->hasArg("spin_ratio")) newConfig.spin_speed_ratio = server->arg("spin_ratio").toInt();
  
  for (int i = 0; i < 7; i++) {
    if (server->hasArg("low_p" + String(i))) newConfig.low_pid_p[i] = server->arg("low_p" + String(i)).toFloat();
    if (server->hasArg("low_i" + String(i))) newConfig.low_pid_i[i] = server->arg("low_i" + String(i)).toFloat();
    if (server->hasArg("low_d" + String(i))) newConfig.low_pid_d[i] = server->arg("low_d" + String(i)).toFloat();
    if (server->hasArg("high_p" + String(i))) newConfig.high_pid_p[i] = server->arg("high_p" + String(i)).toFloat();
    if (server->hasArg("high_i" + String(i))) newConfig.high_pid_i[i] = server->arg("high_i" + String(i)).toFloat();
    if (server->hasArg("high_d" + String(i))) newConfig.high_pid_d[i] = server->arg("high_d" + String(i)).toFloat();
  }
  
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    config = newConfig;
    xSemaphoreGive(configMutex);
  }
  updateFlag = true;
  
  Serial.print("Update done: servo_l=");
  Serial.println(newConfig.servo_l_init_angle);
  
  server->send(200, "application/json", "{\"success\":true,\"message\":\"Parameters updated\"}");
}

void WebConfig::handleReset() {
  Serial.println("HTTP: GET /reset");
  
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    loadDefaultConfig();
    xSemaphoreGive(configMutex);
  }
  server->send(200, "application/json", "{\"success\":true,\"message\":\"Default config restored\",\"reload\":true}");
}

void WebConfig::handleGetConfig() {
  String json = "{";
  
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    json += "\"servo_l_init\":" + String(config.servo_l_init_angle) + ",";
    json += "\"servo_r_init\":" + String(config.servo_r_init_angle) + ",";
    json += "\"angle_zero_low\":" + String(config.angle_zeropoint_low) + ",";
    json += "\"angle_zero_high\":" + String(config.angle_zeropoint_high) + ",";
    json += "\"deadzone\":" + String(config.deadzone_threshold) + ",";
    json += "\"speed_low\":" + String(config.speed_ratio_low) + ",";
    json += "\"speed_high\":" + String(config.speed_ratio_high) + ",";
    json += "\"rc1t0_low\":" + String(config.rc_1t0_smooth_low) + ",";
    json += "\"rc1t0_high\":" + String(config.rc_1t0_smooth_high) + ",";
    json += "\"rc0t1_low\":" + String(config.rc_0t1_smooth_low) + ",";
    json += "\"rc0t1_high\":" + String(config.rc_0t1_smooth_high) + ",";
    json += "\"rc_high_1t0\":" + String(config.rc_high_1t0_smooth) + ",";
    json += "\"rc_high_0t1\":" + String(config.rc_high_0t1_smooth) + ",";
    json += "\"joy_y_scale\":" + String(config.joy_y_scale) + ",";
    json += "\"joy_x_scale\":" + String(config.joy_x_scale) + ",";
    json += "\"peek_angle_l\":" + String(config.peek_angle_delta_l) + ",";
    json += "\"peek_angle_r\":" + String(config.peek_angle_delta_r) + ",";
    json += "\"spin_ratio\":" + String(config.spin_speed_ratio);
    xSemaphoreGive(configMutex);
  }
  
  json += "}";
  server->send(200, "application/json", json);
}

String WebConfig::generateHTML() {
  RobotConfig tempConfig;
  if (xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    tempConfig = config;
    xSemaphoreGive(configMutex);
  }
  
  String html = "<!DOCTYPE html><html lang=\"zh-CN\"><head>";
  html += "<meta charset=\"UTF-8\">";
  html += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">";
  html += "<title>机器人参数配置</title>";
  html += "<style>";
  html += "* { margin: 0; padding: 0; box-sizing: border-box; }";
  html += "body { font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', 'PingFang SC', 'Hiragino Sans GB', 'Microsoft YaHei', sans-serif; background: #ffffff; min-height: 100vh; padding: 0; overflow: hidden; }";
  html += ".container { max-width: 1920px; margin: 0 auto; background: rgba(255, 255, 255, 0.98); padding: 0; animation: slideUp 0.5s ease-out; height: 100vh; display: flex; flex-direction: column; position: relative; margin-left: 40px; margin-right: 40px; }";
  html += "@keyframes slideUp { from { opacity: 0; transform: translateY(20px); } to { opacity: 1; transform: translateY(0); } }";
  html += ".header { position: sticky; top: 0; z-index: 100; background: rgba(255, 255, 255, 0.98); backdrop-filter: blur(10px); padding: 12px 20px; border-bottom: 1px solid #e2e8f0; display: flex; justify-content: space-between; align-items: flex-start; gap: 20px; }";
  html += ".header-left { display: flex; flex-direction: column; gap: 2px; }";
  html += "h1 { font-size: 20px; font-weight: 700; color: #2d3748; letter-spacing: 0.5px; }";
  html += ".subtitle { color: #718096; font-size: 11px; }";
  html += ".header-right { display: flex; align-items: flex-start; gap: 12px; }";
  html += ".btn-group { display: flex; gap: 8px; }";
  html += "button { cursor: pointer; border: none; border-radius: 10px; font-weight: 600; transition: all 0.15s cubic-bezier(0.4, 0, 0.2, 1); letter-spacing: 0.3px; background: white; color: #2d3748; box-shadow: 0 2px 8px rgba(0, 0, 0, 0.08); position: relative; overflow: hidden; }";
  html += "button::before { content: ''; position: absolute; top: 50%; left: 50%; width: 0; height: 0; border-radius: 50%; background: rgba(102, 126, 234, 0.15); transform: translate(-50%, -50%); transition: width 0.3s, height 0.3s; }";
  html += "button:hover::before { width: 300px; height: 300px; }";
  html += "button:hover { transform: translateY(-3px) scale(1.02); box-shadow: 0 8px 24px rgba(0, 0, 0, 0.15); }";
  html += "button:active { transform: translateY(-1px) scale(0.98); box-shadow: 0 2px 8px rgba(0, 0, 0, 0.08); }";
  html += "button:active::before { background: rgba(102, 126, 234, 0.25); }";
  html += ".control-btn { padding: 8px 12px; font-size: 12px; min-width: 40px; height: 36px; display: flex; align-items: center; justify-content: center; }";
  html += ".action-btn { padding: 10px 22px; font-size: 13px; height: 40px; }";
  html += ".content-wrapper { flex: 1; overflow-y: auto; padding: 16px 20px; overflow-x: visible; }";
  html += ".section { margin-bottom: 12px; overflow: visible; }";
  html += ".section-title { font-size: 14px; font-weight: 700; color: #4a5568; margin-bottom: 6px; padding-left: 10px; border-left: 3px solid #667eea; display: flex; justify-content: space-between; align-items: center; }";
  html += ".params-grid { display: grid; grid-template-columns: repeat(4, 1fr); gap: 6px; }";
  html += ".form-group { display: flex; align-items: center; gap: 6px; background: #f7fafc; padding: 6px 10px; border-radius: 8px; border: 2px solid transparent; transition: all 0.2s ease; cursor: pointer; user-select: none; user-select: none; position: relative; overflow: visible; }";
  html += ".form-group:hover { border-color: #667eea; box-shadow: 0 2px 8px rgba(102, 126, 234, 0.12); }";
  html += ".form-group.selected { border-color: #667eea; background: #f0f4ff; box-shadow: 0 0 0 3px rgba(102, 126, 234, 0.15); }";
  html += ".form-group.editing input { border-color: #f59e0b; }";
  html += "label { font-size: 12px; font-weight: 600; color: #4a5568; white-space: nowrap; min-width: 70px; }";
  html += "input { width: 45px; padding: 4px 6px; font-size: 12px; border: 1px solid #e2e8f0; border-radius: 6px; background: white; transition: all 0.2s ease; text-align: center; font-weight: 500; -moz-appe}";
  html += "input::-webkit-outer-spin-button, input::-webkit-inner-spin-button { -webkit-appearance: none; margin: 0; }";
  html += "input:focus { outline: none; border-color: #667eea; box-shadow: 0 0 0 3px rgba(102, 126, 234, 0.1); }";
  html += ".pid-container { background: #f7fafc; padding: 8px; border-radius: 8px; border: 1px solid #e2e8f0; }";
  html += ".pid-table { width: 100%; border-collapse: collapse; }";
  html += ".pid-table th, .pid-table td { padding: 4px 2px; text-align: center; border-bottom: 1px solid #e2e8f0; font-size: 11px; }";
  html += ".pid-table th { background: linear-gradient(135deg, #667eea 0%, #764ba2 100%); color: white; font-weight: 600; }";
  html += ".pid-table th:first-child { border-radius: 8px 0 0 0; }";
  html += ".pid-table th:last-child { border-radius: 0 8px 0 0; }";
  html += ".pid-table td:first-child { font-weight: 600; color: #4a5568; background: #edf2f7; font-size: 12px; }";
  html += ".pid-cell { display: flex; align-items: center; justify-content: center; padding: 3px; border-radius: 6px; cursor: pointer; transition: all 0.2s ease; border: 2px solid transparent; }";
  html += ".pid-cell:hover { background: #e6f0ff; }";
  html += ".pid-cell.selected { background: #f0f4ff; border-color: #667eea; box-shadow: 0 0 0 3px rgba(102, 126, 234, 0.15); }";
  html += ".pid-cell.editing input { border-color: #f59e0b; }";
  html += ".pid-cell input { width: 60px; font-size: 11px; }";
  html += ".pid-help-btn { padding: 5px 14px; border-radius: 10px; background: white; color: #2d3748; border: none; cursor: pointer; font-size: 11px; font-weight: 600; transition: all 0.2s ease; box-shadow: 0 2px 8px rgba(0, 0, 0, 0.08); }";
  html += ".pid-help-btn:hover { transform: translateY(-2px) scale(1.02); box-shadow: 0 6px 16px rgba(0, 0, 0, 0.12); }";
  html += ".params-section { display: grid; grid-template-columns: repeat(3, 1fr); gap: 12px; overflow: visible; }";
  html += ".params-group { background: white; border-radius: 12px; padding: 14px 16px; box-shadow: 0 2px 12px rgba(0, 0, 0, 0.06); border: 1px solid #e2e8f0; overflow: visible; }";
  html += ".params-group-title { font-size: 13px; font-weight: 700; color: #2d3748; margin-bottom: 10px; display: flex; align-items: center; gap: 8px; }";
  html += ".params-group-title::before { content: ''; width: 4px; height: 16px; border-radius: 2px; background: linear-gradient(135deg, #667eea 0%, #764ba2 100%); }";
  html += ".params-group-grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(180px, 1fr)); gap: 8px; overflow: visible; }";
  html += ".modal { display: none; position: fixed; top: 0; left: 0; width: 100%; height: 100%; background: rgba(0, 0, 0, 0.6); z-index: 1000; align-items: center; justify-content: center; animation: fadeIn 0.25s ease; }";
  html += ".modal.show { display: flex; }";
  html += "@keyframes fadeIn { from { opacity: 0; } to { opacity: 1; } }";
  html += ".modal-content { background: white; border-radius: 16px; padding: 28px; max-width: 520px; width: 90%; max-height: 75vh; overflow-y: auto; animation: slideDown 0.35s ease; }";
  html += "@keyframes slideDown { from { opacity: 0; transform: translateY(-20px); } to { opacity: 1; transform: translateY(0); } }";
  html += ".modal-title { font-size: 18px; font-weight: 700; color: #2d3748; margin-bottom: 16px; border-bottom: 2px solid #667eea; padding-bottom: 10px; }";
  html += ".modal-body { color: #4a5568; line-height: 1.7; font-size: 13px; }";
  html += ".modal-body p { margin-bottom: 10px; }";
  html += ".modal-close { margin-top: 20px; padding: 11px 32px; border-radius: 10px; background: white; color: #2d3748; border: none; cursor: pointer; font-size: 13px; font-weight: 600; transition: all 0.25s ease; width: 100%; box-shadow: 0 2px 8px rgba(0, 0, 0, 0.08); }";
  html += ".modal-close:hover { transform: translateY(-2px) scale(1.02); box-shadow: 0 6px 16px rgba(0, 0, 0, 0.12); }";
  html += ".toast { position: fixed; top: 30px; left: 50%; transform: translateX(-50%) translateY(-100px); background: white; padding: 16px 32px; border-radius: 12px; box-shadow: 0 10px 40px rgba(0, 0, 0, 0.2); z-index: 2000; display: flex; align-items: center; gap: 12px; transition: all 0.4s cubic-bezier(0.68, -0.55, 0.265, 1.55); }";
  html += ".toast.show { transform: translateX(-50%) translateY(0); }";
  html += ".toast-icon { font-size: 20px; }";
  html += ".toast-text { font-size: 14px; font-weight: 600; color: #2d3748; }";
  html += "#globalControls { display: flex; }";
  html += ".control-btn { transition: all 0.15s ease; }";
  html += ".control-btn.disabled { opacity: 0.4; cursor: not-allowed; }";
  html += ".toggle-container { display: flex; align-items: center; margin-left: 4px; }";
  html += ".toggle-btn { width: 36px; height: 36px; border-radius: 50%; border: none; cursor: pointer; background-color: #cbd5e0; transition: all 0.3s ease; display: flex; align-items: center; justify-content: center; box-shadow: 0 2px 8px rgba(0,0,0,0.15); position: relative; }";
  html += ".toggle-btn::before { content: ''; width: 18px; height: 18px; border-radius: 50%; background-color: white; transition: all 0.3s ease; position: absolute; top: 50%; left: 50%; transform: translate(-50%, -50%); }";
  html += ".toggle-btn.active { background: linear-gradient(135deg, #667eea 0%, #764ba2 100%); }";
  html += ".toggle-btn.active::before { width: 16px; height: 16px; transform: translate(-50%, -50%); }";
  html += ".toggle-btn:hover { transform: scale(1.05); box-shadow: 0 4px 12px rgba(0,0,0,0.2); }";
  html += ".help-text-display { width: 500px; min-height: 36px; max-height: 72px; display: block; padding: 4px 12px; font-size: 11px; color: #4a5568; line-height: 1.4; overflow: hidden; flex-shrink: 0; margin-left: -200px; }";
  html += ".help-text-display h4 { font-size: 11px; font-weight: 600; color: #2d3748; margin-right: 6px; display: inline; }";
  html += ".help-text-display p { font-size: 11px; color: #718096; display: inline; margin: 0; }";
  html += "</style></head><body>";
  html += "<div class=\"container\">";
  html += "<div class=\"header\">";
  html += "<div class=\"header-left\">";
  html += "<h1>🤖 机器人参数配置</h1>";
  html += "<p class=\"subtitle\">智械工坊</p>";
  html += "</div>";
  html += "<div class=\"header-right\">";
  html += "<div id=\"helpTextDisplay\" class=\"help-text-display\"></div>";
  html += "<div class=\"btn-group\" id=\"globalControls\">";
  html += "<button type=\"button\" class=\"control-btn\" onclick=\"adjustSelected(-1)\" title=\"减少当前选中参数的值\">−</button>";
  html += "<button type=\"button\" class=\"control-btn\" onclick=\"adjustSelected(1)\" title=\"增加当前选中参数的值\">+</button>";
  html += "<button type=\"button\" class=\"control-btn\" onclick=\"toggleSelectedStep()\" id=\"globalStepBtn\" title=\"调整步长值\">1</button>";
  html += "<button type=\"button\" class=\"control-btn\" onclick=\"restoreSelected()\" title=\"恢复选中参数到初始值\">↺</button>";
  html += "</div>";
  html += "<div class=\"btn-group\">";
  html += "<div style=\"display: flex; align-items: center;\">";
  html += "<button type=\"button\" class=\"action-btn\" onclick=\"submitForm('/update', '配置已应用')\" title=\"应用当前参数到机器人（直接生效，重启失效）\">⚡ 应用配置</button>";
  html += "<div class=\"toggle-container\">";
  html += "<button type=\"button\" class=\"toggle-btn\" id=\"realTimeToggle\" title=\"实时应用已关闭 - 需点击应用配置按钮\" onclick=\"toggleRealTime()\"></button>";
  html += "</div>";
  html += "</div>";
  html += "<button type=\"button\" class=\"action-btn\" onclick=\"submitForm('/save', '配置已保存')\" title=\"保存当前参数到存储器（重启生效，断电保存）\">💾 保存配置</button>";
  html += "<button type=\"button\" class=\"action-btn\" onclick=\"resetConfig()\" title=\"恢复所有参数为默认值\">🔄 恢复默认</button>";
  html += "</div>";
  html += "</div>";
  html += "</div>";
  html += "<div class=\"content-wrapper\">";
  html += "<form id=\"configForm\">";
  
  html += "<div class=\"section\">";
  html += "<h2 class=\"section-title\">基础参数</h2>";
  html += "<div class=\"params-section\">";
  
  html += "<div class=\"params-group\">";
  html += "<div class=\"params-group-title\">舵机参数</div>";
  html += "<div class=\"params-group-grid\">";
  html += "<div class=\"form-group\" onclick=\"selectParam('servo_l_init')\" ondblclick=\"editParam('servo_l_init')\">";
  html += "<label>左舵机角度</label>";
  html += "<input type=\"number\" name=\"servo_l_init\" id=\"servo_l_init\" value=\"" + String(tempConfig.servo_l_init_angle) + "\" data-step=\"1\" data-type=\"int\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('servo_r_init')\" ondblclick=\"editParam('servo_r_init')\">";
  html += "<label>右舵机角度</label>";
  html += "<input type=\"number\" name=\"servo_r_init\" id=\"servo_r_init\" value=\"" + String(tempConfig.servo_r_init_angle) + "\" data-step=\"1\" data-type=\"int\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('peek_angle_l')\" ondblclick=\"editParam('peek_angle_l')\">";
  html += "<label>左舵机PEEK角度</label>";
  html += "<input type=\"number\" name=\"peek_angle_l\" id=\"peek_angle_l\" value=\"" + String(tempConfig.peek_angle_delta_l) + "\" data-step=\"1\" data-type=\"int\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('peek_angle_r')\" ondblclick=\"editParam('peek_angle_r')\">";
  html += "<label>右舵机PEEK角度</label>";
  html += "<input type=\"number\" name=\"peek_angle_r\" id=\"peek_angle_r\" value=\"" + String(tempConfig.peek_angle_delta_r) + "\" data-step=\"1\" data-type=\"int\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "</div></div>";
  
  html += "<div class=\"params-group\">";
  html += "<div class=\"params-group-title\">平衡参数</div>";
  html += "<div class=\"params-group-grid\">";
  html += "<div class=\"form-group\" onclick=\"selectParam('angle_zero_low')\" ondblclick=\"editParam('angle_zero_low')\">";
  html += "<label>平衡零点(低)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"angle_zero_low\" id=\"angle_zero_low\" value=\"" + String(tempConfig.angle_zeropoint_low) + "\" data-step=\"0.1\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('angle_zero_high')\" ondblclick=\"editParam('angle_zero_high')\">";
  html += "<label>平衡零点(高)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"angle_zero_high\" id=\"angle_zero_high\" value=\"" + String(tempConfig.angle_zeropoint_high) + "\" data-step=\"0.1\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "</div>";
  html += "<div style=\"margin-top: 10px; display: flex; gap: 10px; align-items: center;\">";
  html += "<div class=\"form-group\" style=\"flex: 1; margin-bottom: 0;\">";
  html += "<label>平衡角度值 [mpu6050.AngleY]</label>";
  html += "<input type=\"text\" id=\"realtime_angle\" value=\"0.00\" readonly style=\"background-color: #f0f0f0; color: #333;\">";
  html += "</div>";
  html += "<button type=\"button\" id=\"toggle_angle_btn\" onclick=\"toggleAngleUpdate()\" style=\"width: 23px; height: 23px; background-color: #e2ebe2ff; border: none; border-radius: 50%; cursor: pointer; padding: 0;\"></button>";
  html += "</div>";
  html += "</div>";
  
  html += "<div class=\"params-group\">";
  html += "<div class=\"params-group-title\">速度参数</div>";
  html += "<div class=\"params-group-grid\">";
  html += "<div class=\"form-group\" onclick=\"selectParam('speed_low')\" ondblclick=\"editParam('speed_low')\">";
  html += "<label>速度比(低)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"speed_low\" id=\"speed_low\" value=\"" + String(tempConfig.speed_ratio_low) + "\" data-step=\"0.1\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('speed_high')\" ondblclick=\"editParam('speed_high')\">";
  html += "<label>速度比(高)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"speed_high\" id=\"speed_high\" value=\"" + String(tempConfig.speed_ratio_high) + "\" data-step=\"0.1\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "</div></div>";
  
  html += "<div class=\"params-group\">";
  html += "<div class=\"params-group-title\">低腿平滑系数</div>";
  html += "<div class=\"params-group-grid\">";
  html += "<div class=\"form-group\" onclick=\"selectParam('rc1t0_low')\" ondblclick=\"editParam('rc1t0_low')\">";
  html += "<label>平滑1→0(低)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"rc1t0_low\" id=\"rc1t0_low\" value=\"" + String(tempConfig.rc_1t0_smooth_low) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('rc1t0_high')\" ondblclick=\"editParam('rc1t0_high')\">";
  html += "<label>平滑1→0(高)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"rc1t0_high\" id=\"rc1t0_high\" value=\"" + String(tempConfig.rc_1t0_smooth_high) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('rc0t1_low')\" ondblclick=\"editParam('rc0t1_low')\">";
  html += "<label>平滑0→1(低)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"rc0t1_low\" id=\"rc0t1_low\" value=\"" + String(tempConfig.rc_0t1_smooth_low) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('rc0t1_high')\" ondblclick=\"editParam('rc0t1_high')\">";
  html += "<label>平滑0→1(高)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"rc0t1_high\" id=\"rc0t1_high\" value=\"" + String(tempConfig.rc_0t1_smooth_high) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "</div></div>";
  
  html += "<div class=\"params-group\">";
  html += "<div class=\"params-group-title\">高腿平滑系数</div>";
  html += "<div class=\"params-group-grid\">";
  html += "<div class=\"form-group\" onclick=\"selectParam('rc_high_1t0')\" ondblclick=\"editParam('rc_high_1t0')\">";
  html += "<label>平滑1→0(高腿)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"rc_high_1t0\" id=\"rc_high_1t0\" value=\"" + String(tempConfig.rc_high_1t0_smooth) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('rc_high_0t1')\" ondblclick=\"editParam('rc_high_0t1')\">";
  html += "<label>平滑0→1(高腿)</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"rc_high_0t1\" id=\"rc_high_0t1\" value=\"" + String(tempConfig.rc_high_0t1_smooth) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "</div></div>";
  
  html += "<div class=\"params-group\">";
  html += "<div class=\"params-group-title\">摇杆参数</div>";
  html += "<div class=\"params-group-grid\">";
  html += "<div class=\"form-group\" onclick=\"selectParam('joy_y_scale')\" ondblclick=\"editParam('joy_y_scale')\">";
  html += "<label>Y轴缩放</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"joy_y_scale\" id=\"joy_y_scale\" value=\"" + String(tempConfig.joy_y_scale) + "\" data-step=\"0.1\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('joy_x_scale')\" ondblclick=\"editParam('joy_x_scale')\">";
  html += "<label>X轴缩放</label>";
  html += "<input type=\"number\" step=\"0.01\" name=\"joy_x_scale\" id=\"joy_x_scale\" value=\"" + String(tempConfig.joy_x_scale) + "\" data-step=\"0.1\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('deadzone')\" ondblclick=\"editParam('deadzone')\">";
  html += "<label>死区阈值</label>";
  html += "<input type=\"number\" name=\"deadzone\" id=\"deadzone\" value=\"" + String(tempConfig.deadzone_threshold) + "\" data-step=\"1\" data-type=\"int\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "<div class=\"form-group\" onclick=\"selectParam('spin_ratio')\" ondblclick=\"editParam('spin_ratio')\">";
  html += "<label>旋转速度比</label>";
  html += "<input type=\"number\" name=\"spin_ratio\" id=\"spin_ratio\" value=\"" + String(tempConfig.spin_speed_ratio) + "\" data-step=\"1\" data-type=\"int\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
  html += "</div>";
  html += "</div></div>";
  
  html += "</div></div>";
  
  html += "<div class=\"section\">";
  html += "<h2 class=\"section-title\">低腿模式 PID<button type=\"button\" class=\"pid-help-btn\" onclick=\"showHelp('pid')\">📖 说明</button></h2>";
  html += "<div class=\"pid-container\">";
  html += "<table class=\"pid-table\">";
  html += "<tr><th>参数</th><th>pitch角度 [pid_angle]</th><th>pitch角速度 [pid_gyro]</th><th>距离 [pid_distance]</th><th>速度 [pid_speed]</th><th>偏航角 [pid_yaw]</th><th>偏航角速度 [pid_yaw_rate]</th></tr>";
  
  html += "<tr><td>P</td>";
  for (int i = 0; i < 6; i++) {
    html += "<td><div class=\"pid-cell\" onclick=\"selectParam('low_p" + String(i) + "')\" ondblclick=\"editParam('low_p" + String(i) + "')\">";
    html += "<input type=\"number\" step=\"0.01\" name=\"low_p" + String(i) + "\" id=\"low_p" + String(i) + "\" value=\"" + String(tempConfig.low_pid_p[i]) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
    html += "</div></td>";
  }
  html += "</tr>";
  
  html += "<tr><td>I</td>";
  for (int i = 0; i < 6; i++) {
    html += "<td><div class=\"pid-cell\" onclick=\"selectParam('low_i" + String(i) + "')\" ondblclick=\"editParam('low_i" + String(i) + "')\">";
    html += "<input type=\"number\" step=\"0.01\" name=\"low_i" + String(i) + "\" id=\"low_i" + String(i) + "\" value=\"" + String(tempConfig.low_pid_i[i]) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
    html += "</div></td>";
  }
  html += "</tr>";
  
  html += "<tr><td>D</td>";
  for (int i = 0; i < 6; i++) {
    html += "<td><div class=\"pid-cell\" onclick=\"selectParam('low_d" + String(i) + "')\" ondblclick=\"editParam('low_d" + String(i) + "')\">";
    html += "<input type=\"number\" step=\"0.01\" name=\"low_d" + String(i) + "\" id=\"low_d" + String(i) + "\" value=\"" + String(tempConfig.low_pid_d[i]) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
    html += "</div></td>";
  }
  html += "</tr>";
  
  html += "</table></div></div>";
  
  html += "<div class=\"section\">";
  html += "<h2 class=\"section-title\">高腿模式 PID<button type=\"button\" class=\"pid-help-btn\" onclick=\"showHelp('pid')\">📖 说明</button></h2>";
  html += "<div class=\"pid-container\">";
  html += "<table class=\"pid-table\">";
  html += "<tr><th>参数</th><th>pitch角度 [pid_angle]</th><th>pitch角速度 [pid_gyro]</th><th>距离 [pid_distance]</th><th>速度 [pid_speed]</th><th>偏航角 [pid_yaw]</th><th>偏航角速度 [pid_yaw_rate]</th></tr>";
  
  html += "<tr><td>P</td>";
  for (int i = 0; i < 6; i++) {
    html += "<td><div class=\"pid-cell\" onclick=\"selectParam('high_p" + String(i) + "')\" ondblclick=\"editParam('high_p" + String(i) + "')\">";
    html += "<input type=\"number\" step=\"0.01\" name=\"high_p" + String(i) + "\" id=\"high_p" + String(i) + "\" value=\"" + String(tempConfig.high_pid_p[i]) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
    html += "</div></td>";
  }
  html += "</tr>";
  
  html += "<tr><td>I</td>";
  for (int i = 0; i < 6; i++) {
    html += "<td><div class=\"pid-cell\" onclick=\"selectParam('high_i" + String(i) + "')\" ondblclick=\"editParam('high_i" + String(i) + "')\">";
    html += "<input type=\"number\" step=\"0.01\" name=\"high_i" + String(i) + "\" id=\"high_i" + String(i) + "\" value=\"" + String(tempConfig.high_pid_i[i]) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
    html += "</div></td>";
  }
  html += "</tr>";
  
  html += "<tr><td>D</td>";
  for (int i = 0; i < 6; i++) {
    html += "<td><div class=\"pid-cell\" onclick=\"selectParam('high_d" + String(i) + "')\" ondblclick=\"editParam('high_d" + String(i) + "')\">";
    html += "<input type=\"number\" step=\"0.01\" name=\"high_d" + String(i) + "\" id=\"high_d" + String(i) + "\" value=\"" + String(tempConfig.high_pid_d[i]) + "\" data-step=\"0.01\" data-type=\"float2\" onclick=\"event.stopPropagation()\" ondblclick=\"event.stopPropagation()\">";
    html += "</div></td>";
  }
  html += "</tr>";
  
  html += "</table></div></div>";
  
  html += "</form>";
  html += "</div>";
  
  html += "<div class=\"modal\" id=\"helpModal\">";
  html += "<div class=\"modal-content\">";
  html += "<h2 class=\"modal-title\" id=\"modalTitle\"></h2>";
  html += "<div class=\"modal-body\" id=\"modalBody\"></div>";
  html += "<button class=\"modal-close\" onclick=\"closeHelp()\">返回</button>";
  html += "</div>";
  html += "</div>";
  
  html += "<div class=\"toast\" id=\"toast\">";
  html += "<span class=\"toast-icon\">✓</span>";
  html += "<span class=\"toast-text\" id=\"toastText\"></span>";
  html += "</div>";
  
  html += "<script>";
  html += "const helpData = {";
  html += "  servo_l_init: {title:'左舵机初始角度 [SERVO_L_INIT_ANGLE]',body:'设置左腿舵机的初始角度（0-180度）。左侧舵机开机初始角度,值越大机器人高度越低'},";
  html += "  servo_r_init: {title:'右舵机初始角度 [SERVO_R_INIT_ANGLE]',body:'设置右腿舵机的初始角度（0-180度）。右侧舵机开机初始角度,值越小机器人高度越低'},";
  html += "  peek_angle_l: {title:'左舵机PEEK角度 [PEEK_ANGLE_DELTA_L]',body:'左舵机在PEEK和高低腿切换时的角度增量，同时影响腿高模式的高度。角度设置结合机器人结构限制，超出会损坏舵机。建议值：15-30'},";
  html += "  peek_angle_r: {title:'右舵机PEEK角度 [PEEK_ANGLE_DELTA_R]',body:'右舵机在PEEK和高低腿切换时的角度增量，同时影响腿高模式的高度。角度设置结合机器人结构限制，超出会损坏舵机。建议值：15-30'},";
  html += "  angle_zero_low: {title:'平衡零点（低腿） [ANGLE_ZEROPOINT_LOW]',body:'低腿模式下机器人保持平衡的目标角度。需据实际情况调整，使机器人能稳定站立'},";
  html += "  angle_zero_high: {title:'平衡零点（高腿） [ANGLE_ZEROPOINT_HIGH]',body:'高腿模式下机器人保持平衡的目标角度。需据实际情况调整，使机器人能稳定站立'},";
  html += "  deadzone: {title:'死区阈值 [DEADZONE_THRESHOLD]',body:'遥控器输入的死区范围。在死区内的遥控器输入会被忽略，防止轻微抖动导致机器人误动作。'},";
  html += "  speed_low: {title:'速度比（低腿） [SPEED_RATIO_LOW]',body:'低腿模式下的电机速度倍率。数值越大，机器人移动速度越快'},";
  html += "  speed_high: {title:'速度比（高腿） [SPEED_RATIO_HIGH]',body:'高腿模式下的电机速度倍率。数值越大，机器人移动速度越快'},";
  html += "  rc1t0_low: {title:'平滑系数1t0（低腿低速） [RC_1T0_SMOOTH_FACTOR_LOW]',body:'低腿模式下，低速时摇杆命令从有到无的平滑过渡系数。数值越小，过渡越平滑，但响应稍慢'},";
  html += "  rc1t0_high: {title:'平滑系数1t0（低腿高速） [RC_1T0_SMOOTH_FACTOR_HIGH]',body:'低腿模式下，高速时摇杆命令从有到无的平滑过渡系数。数值越小，过渡越平滑，但响应稍慢'},";
  html += "  rc0t1_low: {title:'平滑系数0t1（低腿低速） [RC_0T1_SMOOTH_FACTOR_LOW]',body:'低腿模式下，低速时摇杆命令从无到有的平滑过渡系数。数值越小，过渡越平滑，但响应稍慢'},";
  html += "  rc0t1_high: {title:'平滑系数0t1（低腿高速） [RC_0T1_SMOOTH_FACTOR_HIGH]',body:'低腿模式下，高速时摇杆命令从无到有的平滑过渡系数。数值越小，过渡越平滑，但响应稍慢'},";
  html += "  rc_high_1t0: {title:'平滑系数1t0（高腿） [RC_HIGH_1T0_SMOOTH_FACTOR]',body:'高腿模式下，摇杆命令从有到无的平滑过渡系数。数值越小，过渡越平滑，但响应稍慢'},";
  html += "  rc_high_0t1: {title:'平滑系数0t1（高腿） [RC_HIGH_0T1_SMOOTH_FACTOR]',body:'高腿模式下，摇杆命令从无到有的平滑过渡系数。数值越小，过渡越平滑，但响应稍慢'},";
  html += "  joy_y_scale: {title:'Y轴摇杆缩放系数 [JOY_Y_SCALE]',body:'Y轴（前进后退）摇杆输入的缩放系数。数值越大，摇杆灵敏度越高'},";
  html += "  joy_x_scale: {title:'X轴摇杆缩放系数 [JOY_X_SCALE]',body:'X轴（左右转向）摇杆输入的缩放系数。数值越大，摇杆灵敏度越高'},";
  html += "  spin_ratio: {title:'旋转速度比 [SPIN_SPEED_RETIO]',body:'机器人原地旋转时的速度倍率。数值越大，旋转速度越快'},";
  html += "  pid: {title:'PID参数说明',body:'P（比例项）：响应当前误差，值越大响应越快，但过大可能导致震荡。<br><br>I（积分项）：消除稳态误差，值越大消除误差越快，但过大可能导致超调。<br><br>D（微分项）：预测误差变化趋势，起到阻尼作用，减少震荡。<br><br>调整顺序：先调P，再加D，最后微调I'}";
  html += "};";
  
  html += "function showHelp(key) {";
  html += "  const data = helpData[key];";
  html += "  if (!data) return;";
  html += "  document.getElementById('modalTitle').textContent = data.title;";
  html += "  document.getElementById('modalBody').innerHTML = data.body;";
  html += "  document.getElementById('helpModal').classList.add('show');";
  html += "}";
  html += "function closeHelp() {";
  html += "  document.getElementById('helpModal').classList.remove('show');";
  html += "}";
  html += "let selectedParam = null;";
  html += "const initialValues = {};";
  html += "  document.addEventListener('DOMContentLoaded', function() {";
  html += "  document.querySelectorAll('input[type=\"number\"]').forEach(function(input) {";
  html += "    initialValues[input.id] = input.value;";
  html += "    input.addEventListener('keypress', function(e) {";
  html += "      if (e.key === 'Enter') {";
  html += "        input.blur();";
  html += "        const realTimeToggle = document.getElementById('realTimeToggle');";
  html += "        if (realTimeToggle && realTimeToggle.classList.contains('active')) {";
  html += "          submitSingleUpdate(input.id, input.value, true);";
  html += "        }";
  html += "      }";
  html += "    });";
  html += "  });";
  html += "  document.addEventListener('click', function(e) {";
  html += "    if (!e.target.closest('.form-group') && !e.target.closest('.pid-cell') && !e.target.closest('.btn-group')) {";
  html += "      clearSelection();";
  html += "    }";
  html += "  });";
  html += "  updateControlButtons();";
  html += "});";
  html += "function toggleRealTime() {";
  html += "  const btn = document.getElementById('realTimeToggle');";
  html += "  btn.classList.toggle('active');";
  html += "  if (btn.classList.contains('active')) {";
  html += "    btn.title = '实时应用已开启 - 调整参数立即应用';";
  html += "  } else {";
  html += "    btn.title = '实时应用已关闭 - 需点击左侧应用配置按钮';";
  html += "  }";
  html += "}";
  html += "function selectParam(id) {";
  html += "  if (selectedParam) {";
  html += "    const prev = document.getElementById(selectedParam);";
  html += "    if (prev) prev.parentElement.classList.remove('selected');";
  html += "  }";
  html += "  selectedParam = id;";
  html += "  const element = document.getElementById(id);";
  html += "  if (element) {";
  html += "    element.parentElement.classList.add('selected');";
  html += "    const step = element.dataset.step;";
  html += "    document.getElementById('globalStepBtn').textContent = step;";
  html += "  }";
  html += "  updateHelpText(id);";
  html += "  updateControlButtons();";
  html += "}";
  html += "function updateHelpText(id) {";
  html += "  const helpDisplay = document.getElementById('helpTextDisplay');";
  html += "  const data = helpData[id];";
  html += "  if (data) {";
  html += "    helpDisplay.innerHTML = '<h4>' + data.title + '：</h4><p>' + data.body + '</p>';";
  html += "  } else {";
  html += "    helpDisplay.innerHTML = '';";
  html += "  }";
  html += "}";
  html += "function clearSelection() {";
  html += "  if (selectedParam) {";
  html += "    const prev = document.getElementById(selectedParam);";
  html += "    if (prev) prev.parentElement.classList.remove('selected');";
  html += "  }";
  html += "  selectedParam = null;";
  html += "  document.getElementById('helpTextDisplay').innerHTML = '';";
  html += "  updateControlButtons();";
  html += "}";
  html += "function updateControlButtons() {";
  html += "  const buttons = document.querySelectorAll('#globalControls .control-btn');";
  html += "  if (!selectedParam) {";
  html += "    buttons.forEach(btn => btn.classList.add('disabled'));";
  html += "  } else {";
  html += "    buttons.forEach(btn => btn.classList.remove('disabled'));";
  html += "  }";
  html += "}";
  html += "function editParam(id) {";
  html += "  selectParam(id);";
  html += "  const input = document.getElementById(id);";
  html += "  if (input) {";
  html += "    input.focus();";
  html += "    input.select();";
  html += "    input.parentElement.classList.add('editing');";
  html += "    input.onblur = function() {";
  html += "      input.parentElement.classList.remove('editing');";
  html += "    };";
  html += "  }";
  html += "}";
  html += "function adjustSelected(delta) {";
  html += "  if (!selectedParam) return;";
  html += "  const input = document.getElementById(selectedParam);";
  html += "  if (!input) return;";
  html += "  const step = parseFloat(input.dataset.step) || 1;";
  html += "  let val = parseFloat(input.value) || 0;";
  html += "  val = Math.round((val + delta * step) * 1000) / 1000;";
  html += "  input.value = val;";
  html += "  const realTimeToggle = document.getElementById('realTimeToggle');";
  html += "  if (realTimeToggle && realTimeToggle.classList.contains('active')) {";
  html += "    submitSingleUpdate(selectedParam, val, false);";
  html += "  }";
  html += "}";
  html += "function submitSingleUpdate(id, value, showToast = true) {";
  html += "  const url = '/update?' + id + '=' + encodeURIComponent(value);";
  html += "  fetch(url)";
  html += "    .then(response => response.json())";
  html += "    .then(data => { if (data.success && showToast) { showToast('参数已应用'); } })";
  html += "    .catch(err => console.error(err));";
  html += "}";
  html += "function toggleSelectedStep() {";
  html += "  if (!selectedParam) return;";
  html += "  const input = document.getElementById(selectedParam);";
  html += "  const btn = document.getElementById('globalStepBtn');";
  html += "  if (!input || !btn) return;";
  html += "  const current = parseFloat(btn.textContent);";
  html += "  const type = input.dataset.type;";
  html += "  let steps;";
  html += "  if (type === 'int') {";
  html += "    steps = [1, 5, 10];";
  html += "  } else if (type === 'float2') {";
  html += "    steps = [0.01, 0.1, 1];";
  html += "  } else {";
  html += "    steps = [0.1, 1];";
  html += "  }";
  html += "  const idx = steps.indexOf(current);";
  html += "  const next = steps[(idx + 1) % steps.length];";
  html += "  btn.textContent = next;";
  html += "  input.dataset.step = next;";
  html += "}";
  html += "function restoreSelected() {";
  html += "  if (!selectedParam) return;";
  html += "  const input = document.getElementById(selectedParam);";
  html += "  if (input && initialValues[selectedParam]) {";
  html += "    input.value = initialValues[selectedParam];";
  html += "  }";
  html += "}";
  html += "function adjustValue(id, delta) {";
  html += "  const input = document.getElementById(id);";
  html += "  const step = parseFloat(input.dataset.step) || 1;";
  html += "  let val = parseFloat(input.value) || 0;";
  html += "  val = Math.round((val + delta * step) * 1000) / 1000;";
  html += "  input.value = val;";
  html += "}";
  html += "function toggleStep(id) {";
  html += "  const btn = document.getElementById('step_' + id);";
  html += "  const input = document.getElementById(id);";
  html += "  const current = parseInt(btn.textContent);";
  html += "  const steps = [1, 5, 10];";
  html += "  const idx = steps.indexOf(current);";
  html += "  const next = steps[(idx + 1) % steps.length];";
  html += "  btn.textContent = next;";
  html += "  input.dataset.step = next;";
  html += "}";
  html += "function toggleStepPrecise(id) {";
  html += "  const btn = document.getElementById('step_' + id);";
  html += "  const input = document.getElementById(id);";
  html += "  const current = parseFloat(btn.textContent);";
  html += "  const steps = [0.01, 0.1, 1];";
  html += "  const idx = steps.indexOf(current);";
  html += "  const next = steps[(idx + 1) % steps.length];";
  html += "  btn.textContent = next;";
  html += "  input.dataset.step = next;";
  html += "}";
  html += "function applySingle(id) {";
  html += "  const input = document.getElementById(id);";
  html += "  const value = input.value;";
  html += "  const url = '/update?' + id + '=' + encodeURIComponent(value);";
  html += "  fetch(url)";
  html += "    .then(response => response.json())";
  html += "    .then(data => { if (data.success) { input.style.borderColor = '#38ef7d'; setTimeout(() => input.style.borderColor = '#e2e8f0', 1000); } })";
  html += "    .catch(err => console.error(err));";
  html += "}";
  html += "function showToast(message) {";
  html += "  const toast = document.getElementById('toast');";
  html += "  document.getElementById('toastText').textContent = message;";
  html += "  toast.classList.add('show');";
  html += "  setTimeout(function() {";
  html += "    toast.classList.remove('show');";
  html += "  }, 2000);";
  html += "}";
  html += "function submitForm(url, message) {";
  html += "  const form = document.getElementById('configForm');";
  html += "  const formData = new FormData(form);";
  html += "  const params = new URLSearchParams(formData);";
  html += "  fetch(url + '?' + params.toString())";
  html += "    .then(response => response.json())";
  html += "    .then(data => { if (data.success) { showToast(message); if (data.reload) { setTimeout(() => location.reload(), 1000); } } })";
  html += "    .catch(err => console.error(err));";
  html += "}";
  html += "let angleUpdateInterval = null;";
  html += "let isAngleUpdating = false;";
  html += "function toggleAngleUpdate() {";
  html += "  const btn = document.getElementById('toggle_angle_btn');";
  html += "  if (isAngleUpdating) {";
  html += "    clearInterval(angleUpdateInterval);";
  html += "    angleUpdateInterval = null;";
  html += "    isAngleUpdating = false;";
  html += "    btn.style.backgroundColor = '#e2ebe2ff';";
  html += "    fetch('/setMonitorMode?enabled=0');";
  html += "  } else {";
  html += "    isAngleUpdating = true;";
  html += "    btn.style.backgroundColor = '#643cf5ff';";
  html += "    fetch('/setMonitorMode?enabled=1');";
  html += "    fetchAngle();";
  html += "    angleUpdateInterval = setInterval(fetchAngle, 20);";
  html += "  }";
  html += "}";
  html += "function fetchAngle() {";
  html += "  fetch('/getAngle')";
  html += "    .then(response => response.json())";
  html += "    .then(data => {";
  html += "      const input = document.getElementById('realtime_angle');";
  html += "      if (input) {";
  html += "        input.value = data.angle.toFixed(2);";
  html += "      }";
  html += "    })";
  html += "    .catch(err => console.error(err));";
  html += "}";
  html += "function resetConfig() {";
  html += "  if (confirm('确定要恢复默认配置吗？')) {";
  html += "    fetch('/reset')";
  html += "      .then(response => response.json())";
  html += "      .then(data => { if (data.success && data.reload) { setTimeout(() => location.reload(), 500); } })";
  html += "      .catch(err => console.error(err));";
  html += "  }";
  html += "}";
  html += "</script>";
  html += "</div>";
  html += "</body></html>";
  return html;
}

void WebConfig::setAngleCallback(float (*callback)()) {
  getAngleCallback = callback;
}

void WebConfig::setMonitorModeCallback(void (*callback)(bool)) {
  monitorModeCallback = callback;
}

void WebConfig::handleGetAngle() {
  float angle = 0.0f;
  if (getAngleCallback != nullptr) {
    angle = getAngleCallback();
  }
  String json = "{\"angle\":" + String(angle, 2) + "}";
  server->send(200, "application/json", json);
}

void WebConfig::handleSetMonitorMode() {
  bool enabled = server->hasArg("enabled") && server->arg("enabled") == "1";
  if (monitorModeCallback != nullptr) {
    monitorModeCallback(enabled);
  }
  String json = "{\"success\":true,\"enabled\":" + String(enabled ? "true" : "false") + "}";
  server->send(200, "application/json", json);
}