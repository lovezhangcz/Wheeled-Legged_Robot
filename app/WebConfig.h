#ifndef WEBCONFIG_H
#define WEBCONFIG_H

#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

typedef struct {
  int servo_l_init_angle;
  int servo_r_init_angle;
  float angle_zeropoint_low;
  float angle_zeropoint_high;
  int deadzone_threshold;
  float speed_ratio_low;
  float speed_ratio_high;
  float rc_1t0_smooth_low;
  float rc_1t0_smooth_high;
  float rc_0t1_smooth_low;
  float rc_0t1_smooth_high;
  float rc_high_1t0_smooth;
  float rc_high_0t1_smooth;
  float joy_y_scale;
  float joy_x_scale;
  int peek_angle_delta_l;
  int peek_angle_delta_r;
  int spin_speed_ratio;
  
  float low_pid_p[7];
  float low_pid_i[7];
  float low_pid_d[7];
  float high_pid_p[7];
  float high_pid_i[7];
  float high_pid_d[7];
} RobotConfig;

class WebConfig {
public:
  WebConfig();
  void begin();
  WebServer* getServer();
  void startWebTask();
  RobotConfig getConfig();
  void saveConfig(RobotConfig config);
  void applyConfig(RobotConfig config);   // 仅内存生效，不写 NVS（用于闭环在线试参）
  void loadDefaultConfig();
  bool hasUpdate();
  void clearUpdateFlag();
  void setAngleCallback(float (*callback)());
  void setMonitorModeCallback(void (*callback)(bool));
  
private:
  WebServer *server;
  Preferences preferences;
  RobotConfig config;
  bool updateFlag;
  float (*getAngleCallback)();
  void (*monitorModeCallback)(bool);
  
  SemaphoreHandle_t configMutex;
  TaskHandle_t webTaskHandle;
  
  static void webTask(void *pvParameters);
  void handleRoot();
  void handleSave();
  void handleUpdate();
  void handleReset();
  void handleGetConfig();
  void handleGetAngle();
  void handleSetMonitorMode();
  String generateHTML();
  void loadConfig();
};

#endif
