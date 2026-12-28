/************************************************************************************************************
 * 请先阅读 \...\01程序设计\ 路径文件夹下的《编译环境搭建及代码调试说明》.pdf文件，确保环境搭建正确，编译参数设置正确。
 * 项目涉及核心软硬件版本信息如下：
  * 1. Arduino IDE版本：2.3.4
  * 2. ESP开发板：ESP32S3
  * 3. SimpleFOC版本：2.3.5 (部分内容已修改适配IDE版本)
 * 项目文件架构如下：
  * 项目主文件：Desktop-Level_Wheeled-Legged_Robot.ino ，用来实现项目的主逻辑。
  * 项目库文件：
    * 1. OLED_Display.h ：实现OLED显示功能。
    * 2. OLED_Images.h ：用来存放OLED的显示图片。
    * 3. PS2X_lib.h ：实现手柄遥控功能。
    * 4. Voice_Module.h ：实现语音模块功能。
    * 5. myServo.h ：实现舵机控制功能。
    * 6. WebConfig.h ：实现网页配置功能。
    * 7. myBluetooth.h ：实现蓝牙通信功能,由用户个人自行开发。
************************************************************************************************************/
#include <atomic>
#include "BalanceGate.h"
#include <SimpleFOC.h>
#include <MPU6050_tockn.h>
#include <myServo.h>
#include "ble_ota.h"
#include "OLED_Display.h"
#include "PS2X_lib.h"
#include "Voice_Module.h"
#include "WebConfig.h"
#include "ota_app.h"
#include "ota_api.h"

WebConfig webConfig;
RobotConfig robotConfig;

// ==========================================================参数定义(调参使用)================================================
/*******************************************************************************************************************
 *！！！！！！！！！！！！！！！！强烈建议先阅读代码，了解代码实现原理后再进行调参！！！！！！！！！！！！！！！！！！
 * 此处将可能调整的参数放置在此处，已在网页做好调参接口。具体调整策略需要根据 具体代码实现 和 机器人现象 进行调整。
 * 未尽参数请在代码中查看修改调试。
*******************************************************************************************************************/
int SERVO_L_INIT_ANGLE = 90;//此值应是安装大臂时，不会出现结构干涉的角度值
int SERVO_R_INIT_ANGLE = 90;//此值应是安装大臂时，不会出现结构干涉的角度值
float ANGLE_ZEROPOINT_LOW;
float ANGLE_ZEROPOINT_HIGH;
int DEADZONE_THRESHOLD;
#define CENTER_VALUE 127
float SPEED_RATIO_LOW;
float SPEED_RATIO_HIGH;
float RC_1T0_SMOOTH_FACTOR_LOW;
float RC_1T0_SMOOTH_FACTOR_HIGH;
float RC_0T1_SMOOTH_FACTOR_LOW;
float RC_0T1_SMOOTH_FACTOR_HIGH;
float RC_HIGH_1T0_SMOOTH_FACTOR;
float RC_HIGH_0T1_SMOOTH_FACTOR;
float JOY_Y_SCALE;
float JOY_X_SCALE;
int PEEK_ANGLE_DELTA_L;
int PEEK_ANGLE_DELTA_R;
int SPIN_SPEED_RETIO;
// ============================================================引脚定义(修改需更换硬件)===================================================
#define PIN_SDA_I2CONE 6   // I2C SDA引脚
#define PIN_SCL_I2CONE 5   // I2C SCL引脚
#define PIN_SDA_I2CTWO 47  // I2C SDA引脚
#define PIN_SCL_I2CTWO 21  // I2C SCL引脚
#define PIN_BATTERY 8      // 电池电压检测引脚

#define PIN_MOTOR_POLE_PAIRS 7  //电机极对数
#define PIN_MOTORL_U 16         //左侧电机U引脚
#define PIN_MOTORL_V 15         //左侧电机V引脚
#define PIN_MOTORL_W 7          //左侧电机W引脚
#define PIN_MOTORR_U 14         //右侧电机U引脚
#define PIN_MOTORR_V 13         //右侧电机V引脚
#define PIN_MOTORR_W 12         //右侧电机W引脚

#define SERVO_L_PIN 4   // 左侧舵机引脚
#define SERVO_R_PIN 11  // 右侧舵机引脚

#define PIN_SPEECH_RX 18  //语音模块接收引脚
#define PIN_SPEECH_TX 17  //语音模块发送引脚

#define PS2_DAT 10  // 数据引脚
#define PS2_CMD 9   // 命令引脚
#define PS2_SEL 46  // 选择引脚
#define PS2_CLK 3   // 时钟引脚
// ==========================================================对象实例定义=================================================
BLDCMotor motorL = BLDCMotor(PIN_MOTOR_POLE_PAIRS);                                 //电机对象
BLDCDriver3PWM driverL = BLDCDriver3PWM(PIN_MOTORL_U, PIN_MOTORL_V, PIN_MOTORL_W);  //左侧电机驱动对象
BLDCMotor motorR = BLDCMotor(PIN_MOTOR_POLE_PAIRS);                                 //右侧电机对象
BLDCDriver3PWM driverR = BLDCDriver3PWM(PIN_MOTORR_U, PIN_MOTORR_V, PIN_MOTORR_W);  //右侧电机驱动对象

TwoWire I2Cone = TwoWire(0);  //I2C对象，通道0
TwoWire I2Ctwo = TwoWire(1);  //I2C对象，通道1

MagneticSensorI2C sensorL = MagneticSensorI2C(AS5600_I2C);  //左侧编码器对象
MagneticSensorI2C sensorR = MagneticSensorI2C(AS5600_I2C);  //右侧编码器对象

MPU6050 mpu6050(I2Ctwo);  //陀螺仪对象

//PID控制器对象，注意此处的具体参数不起作用，只做控制器对象的实例化。PID参数实现由 height_mode_params 数组控制。
// 参数： P I D ramp斜坡限制 limit输出限制
PIDController pid_angle(0.2, 0, 0, 100000, 8);
PIDController pid_gyro(0.01, 0, 0, 100000, 8);
PIDController pid_distance(0.2, 0, 0, 100000, 8);
PIDController pid_speed(0.2, 0, 0, 100000, 8);
PIDController pid_yaw_angle(0.1, 0, 0, 100000, 8);
PIDController pid_yaw_gyro(0.01, 0, 0, 100000, 8);
PIDController pid_lqr_u(1, 0, 0, 100000, 8);

LowPassFilter lpf_battery(0.1);  //电池电压低通滤波器对象

OLED_Display oled;  // OLED显示屏对象，默认地址0x3C

HardwareSerial SerialTwo(1);  // 串口对象，默认串口不可占用

VoiceModule voiceModule(SerialTwo, PIN_SPEECH_RX, PIN_SPEECH_TX, 115200);  //语音模块对象

PS2X remote;  //遥控器对象

Commander command = Commander(Serial);  // 串口通信控制器对象

MyServo servoL(SERVO_L_PIN, SERVO_L_INIT_ANGLE, 0, 180);  //左侧舵机对象
MyServo servoR(SERVO_R_PIN, SERVO_R_INIT_ANGLE, 0, 180);  //右侧舵机对象

// ====================================================================全局变量定义=========================================================
// 速度设置
int remoteErrorFlag = 0;

unsigned long RemoteRunTime_prev = 0;
unsigned long webTime_prev = 0;

// 腿高模式参数结构体
typedef struct {
  float angle_zeropoint;  // 平衡零点角度
  float pid_p[7];         // PID P参数数组 [angle, gyro, distance, speed, yaw_angle, yaw_gyro, lqr_u]
  float pid_i[7];         // PID I参数数组
  float pid_d[7];         // PID D参数数组
} HeightModeParams;

// 腿高模式参数数组
HeightModeParams height_mode_params[2];  // 0: 低腿模式, 1: 高腿模式

//语音指令，为0时表示无指令
char voice_command = 0;

//LQR自平衡控制器参数
float LQR_angle = 0;                          // 俯仰角（机器人前后倾斜角度）
float LQR_gyro = 0;                           // 俯仰角速度（机器人前后倾斜的速度）
float LQR_speed = 0;                          // 轮速（机器人移动速度）
float LQR_distance = 0;                       // 位移（机器人移动距离）
float angle_control = 0;                      // 倾角控制量
float gyro_control = 0;                       // 角速度控制量
float speed_control = 0;                      // 速度控制量
float distance_control = 0;                   // 位移控制量
float LQR_u = 0;                              // 最终控制输出
float angle_zeropoint = ANGLE_ZEROPOINT_LOW;  // 平衡零点角度（机器人平衡时的目标角度）
float distance_zeropoint = 0;                 // 轮部位移零点偏置

//YAW轴控制数据
float YAW_gyro = 0;                // 偏航角速度（机器人转向速度）
float YAW_angle = 0;               // 偏航角（机器人当前朝向角度）
float YAW_angle_last = 0;          // 上一时刻的偏航角
float YAW_angle_total = 0;         // 累积偏航角（记录机器人总转向角度）
float YAW_angle_zero_point = 0;    // 每次接管时重设偏航零点
float YAW_output = 0;              // 偏航控制输出

//逻辑处理标志位
float robot_speed_curr = 0;  // 记录当前轮部转速
float robot_speed_prev = 0;  // 记录上一时刻的轮部转速
std::atomic<bool> angleMonitorMode{false};  // 实时角度监控模式标志

// 舵机当前角度全局变量
int current_Angle_servoL = SERVO_L_INIT_ANGLE;  // 左侧舵机当前角度
int current_Angle_servoR = SERVO_R_INIT_ANGLE;  // 右侧舵机当前角度

float target_speed;
unsigned long lastTime_speed = 0;
unsigned long motion_start_time = 0;
uint8_t motion_flag = 0;
std::atomic<uint8_t> battery_status_flag{0};  // 电池状态，1表示满电，2表示半电，3表示低电

typedef struct {                 //机器人状态结构体
  int rotation_factor = 0;       // 自转因子
  uint8_t height_mode = 0;       // 腿高模式
  uint8_t speed_mode = 0;        // 速度模式
  float speed_factor = 1;        // 速度因子
  uint8_t speed_mode_prev = 0;   // 保存腿高模式切换时的速度模式
  float saved_speed_factor = 1;  // 保存腿高模式切换时的速度因子
  int roll = 0;                  // 机器人横滚角度（左右倾斜）
  int joy_y_curr = 0;            // 摇杆Y轴值（通常控制前进后退）
  int joy_y_prev = 0;            // 上一次摇杆Y轴值
  float joy_y_smooth = 0;        // 平滑后的摇杆Y轴值
  int joy_x_curr = 0;            // 摇杆X轴值（通常控制左右转向）
  int joy_x_prev = 0;            // 上一次摇杆X轴值
} ZHXRob;

ZHXRob ZHXrob;
BalanceGate balanceGate;
std::atomic<bool> balancing{false};

// ===================================================================初始化=====================================================================
float getCurrentAngle() {
  return LQR_angle;
}

void setAngleMonitorMode(bool enabled) {
  angleMonitorMode = enabled;
  Serial.print("Angle Monitor Mode: ");
  Serial.println(enabled ? "ON" : "OFF");
}

// 正式版自动初始化驱动；维护版及初始化失败时仍可通过 BLE 反复升级。
std::atomic<bool> robotReady{false};

// 先关 PWM，再清掉 SimpleFOC 下一次 loopFOC 会使用的电压和旧指令。
void stopBalance() {
  if (motorL.enabled) motorL.disable();
  if (motorR.enabled) motorR.disable();
  motorL.target = motorR.target = 0;
  motorL.voltage.q = motorR.voltage.q = 0;
  motorL.voltage.d = motorR.voltage.d = 0;
  balancing = false;
  LQR_u = YAW_output = target_speed = 0;
  motion_flag = 0;
  ZHXrob = ZHXRob{};
  if (!robotReady) return;
  HeightMode_Params(0);
  current_Angle_servoL = SERVO_L_INIT_ANGLE;
  current_Angle_servoR = SERVO_R_INIT_ANGLE;
  servoL.setAngle(current_Angle_servoL, 0);
  servoR.setAngle(current_Angle_servoR, 0);
}

void otaAppStopMotors() {
  balanceGate.reset();
  stopBalance();
}

void startBalance() {
  // 待机时轮子和车身都可能被移动，以接管瞬间的位置和朝向作为新原点。
  distance_zeropoint = LQR_distance;
  YAW_angle_last = YAW_angle;
  YAW_angle_total = YAW_angle_zero_point = 0;
  robot_speed_curr = robot_speed_prev = LQR_speed;
  lastTime_speed = RemoteRunTime_prev = millis();
  pid_angle.reset();
  pid_gyro.reset();
  pid_speed.reset();
  pid_distance.reset();
  pid_yaw_angle.reset();
  pid_yaw_gyro.reset();
  pid_lqr_u.reset();
  motorL.enable();
  motorR.enable();
  balancing = true;
}

// 低电开机时不执行带动力的校准，充电后重新上电，避免电压回弹时突然转轮。
bool checkStartupBattery() {
  uint32_t sum = 0;
  for (int i = 0; i < 32; ++i) {
    sum += analogRead(PIN_BATTERY);
    delay(1);
  }
  battery_status_flag = batteryLevel(sum / 32.0f, 0, false);
  return battery_status_flag != 3;
}

/* BLE 升级闭环通道：与局域网 HTTP API 共用 otaBleCommand 业务逻辑 */
static const BleOtaHandlers bleAppHandlers = {
  "app",
  otaBleCommand,
  nullptr, nullptr, nullptr, nullptr,
  nullptr
};

static bool sensorPresent(TwoWire &bus, uint8_t address) {
  bus.beginTransmission(address);
  return bus.endTransmission() == 0;
}

void setup() {
  Serial.begin(115200);

  webConfig.begin();
  webConfig.setAngleCallback(getCurrentAngle);
  webConfig.setMonitorModeCallback(setAngleMonitorMode);
  otaAppSetup(webConfig.getServer(), otaAppStopMotors);
  otaApiSetup(webConfig.getServer(), &webConfig);
  robotConfig = webConfig.getConfig();
  
  SERVO_L_INIT_ANGLE = robotConfig.servo_l_init_angle;
  current_Angle_servoL = SERVO_L_INIT_ANGLE;
  SERVO_R_INIT_ANGLE = robotConfig.servo_r_init_angle;
  current_Angle_servoR = SERVO_R_INIT_ANGLE;
  ANGLE_ZEROPOINT_LOW = robotConfig.angle_zeropoint_low;
  ANGLE_ZEROPOINT_HIGH = robotConfig.angle_zeropoint_high;
  DEADZONE_THRESHOLD = robotConfig.deadzone_threshold;
  SPEED_RATIO_LOW = robotConfig.speed_ratio_low;
  SPEED_RATIO_HIGH = robotConfig.speed_ratio_high;
  RC_1T0_SMOOTH_FACTOR_LOW = robotConfig.rc_1t0_smooth_low;
  RC_1T0_SMOOTH_FACTOR_HIGH = robotConfig.rc_1t0_smooth_high;
  RC_0T1_SMOOTH_FACTOR_LOW = robotConfig.rc_0t1_smooth_low;
  RC_0T1_SMOOTH_FACTOR_HIGH = robotConfig.rc_0t1_smooth_high;
  RC_HIGH_1T0_SMOOTH_FACTOR = robotConfig.rc_high_1t0_smooth;
  RC_HIGH_0T1_SMOOTH_FACTOR = robotConfig.rc_high_0t1_smooth;
  JOY_Y_SCALE = robotConfig.joy_y_scale;
  JOY_X_SCALE = robotConfig.joy_x_scale;
  PEEK_ANGLE_DELTA_L = robotConfig.peek_angle_delta_l;
  PEEK_ANGLE_DELTA_R = robotConfig.peek_angle_delta_r;
  SPIN_SPEED_RETIO = robotConfig.spin_speed_ratio;
  
#ifndef ROBOT_OTA_MAINTENANCE
  Serial.printf("[OTA] APP IP: %s | AP IP: %s | running=%s\n",
                WiFi.localIP().toString().c_str(),
                WiFi.softAPIP().toString().c_str(),
                otaCurrentPartition().c_str());
#endif
  Serial.println("[OTA] 升级入口: /ota/enter  或长按板载 BOOT 键 3 秒");

  bleOtaStart(&bleAppHandlers, OTA_BLE_NAME);
  webConfig.startWebTask();
#ifdef ROBOT_OTA_MAINTENANCE
  Serial.println("[OTA] Maintenance build, actuators disabled");
  return;
#endif
  voiceModule.begin();
  delay(300);

  if (!I2Cone.begin(PIN_SDA_I2CONE, PIN_SCL_I2CONE, 400000UL) ||
      !I2Ctwo.begin(PIN_SDA_I2CTWO, PIN_SCL_I2CTWO, 400000UL) ||
      !sensorPresent(I2Ctwo, MPU6050_ADDR) ||
      !sensorPresent(I2Cone, 0x36) || !sensorPresent(I2Ctwo, 0x36)) {
    Serial.println("[OTA] IMU or AS5600 missing, actuators disabled");
    return;
  }

  oled.init(&I2Cone);
  if (!checkStartupBattery()) return;
  servoL.init();
  servoR.init();
  mpu6050.begin();
  mpu6050.calcGyroOffsets(true);
  if (otaAppPoll()) return;

  sensorL.init(&I2Cone);
  sensorR.init(&I2Ctwo);

  motorL.linkSensor(&sensorL);
  motorR.linkSensor(&sensorR);

  motorL.voltage_sensor_align = 6;
  motorR.voltage_sensor_align = 6;
  driverL.voltage_power_supply = 7.4;
  driverR.voltage_power_supply = 7.4;
  if (!driverL.init() || !driverR.init()) return;

  motorL.linkDriver(&driverL);
  motorR.linkDriver(&driverR);

  motorL.torque_controller = TorqueControlType::voltage;  //电机L力矩控制类型为电压控制
  motorR.torque_controller = TorqueControlType::voltage;  //电机R力矩控制类型为电压控制
  motorL.controller = MotionControlType::torque;          //电机L运动控制类型为力矩控制
  motorR.controller = MotionControlType::torque;          //电机R运动控制类型为力矩控制

  motorL.PID_velocity.P = 0.2;
  motorL.PID_velocity.I = 5;
  motorL.PID_velocity.D = 0;
  motorR.PID_velocity.P = 0.2;
  motorR.PID_velocity.I = 5;
  motorR.PID_velocity.D = 0;

  motorL.useMonitoring(Serial);
  motorR.useMonitoring(Serial);
  if (!checkStartupBattery()) return;
  if (!motorL.init() || !motorL.initFOC()) {
    otaAppStopMotors();
    return;
  }
  motorL.disable();
  if (otaAppPoll() || !checkStartupBattery()) return;
  if (!motorR.init() || !motorR.initFOC()) {
    otaAppStopMotors();
    return;
  }

  motorR.disable();
  if (otaAppPoll() || !checkStartupBattery()) return;

  remoteErrorFlag = remote.config_gamepad(PS2_CLK, PS2_CMD, PS2_SEL, PS2_DAT);

  delay(500);

  // 初始化腿高模式参数
  // 低腿模式参数
  height_mode_params[0].angle_zeropoint = ANGLE_ZEROPOINT_LOW;  // 低腿模式平衡零点角度
  // PID 参数 [angle, gyro, distance, speed, yaw_angle, yaw_gyro, lqr_u]
  memcpy(height_mode_params[0].pid_p, robotConfig.low_pid_p, sizeof(robotConfig.low_pid_p));
  memcpy(height_mode_params[0].pid_i, robotConfig.low_pid_i, sizeof(robotConfig.low_pid_i));
  memcpy(height_mode_params[0].pid_d, robotConfig.low_pid_d, sizeof(robotConfig.low_pid_d));

  // 高腿模式参数
  height_mode_params[1].angle_zeropoint = ANGLE_ZEROPOINT_HIGH;  // 高腿模式平衡零点角度
  // PID 参数 [angle, gyro, distance, speed, yaw_angle, yaw_gyro, lqr_u]
  memcpy(height_mode_params[1].pid_p, robotConfig.high_pid_p, sizeof(robotConfig.high_pid_p));
  memcpy(height_mode_params[1].pid_i, robotConfig.high_pid_i, sizeof(robotConfig.high_pid_i));
  memcpy(height_mode_params[1].pid_d, robotConfig.high_pid_d, sizeof(robotConfig.high_pid_d));

  // 校准期间 IMU 停采数秒，重新以当前重力方向初始化姿态，保留陀螺仪偏置。
  mpu6050.begin();
  HeightMode_Params(0);
  servoL.setAngle(current_Angle_servoL, 0);
  servoR.setAngle(current_Angle_servoR, 0);
  robotReady = true;
}

// ===================================================================主循环=====================================================================
void loop() {
  if (otaAppPoll()) return;   // 收到升级请求：安全停车并重启进入 BOOT

  if (!robotReady) {
    if (battery_status_flag == 3) oled.update(3, false, false);
    delay(2);
    return;
  }

  if (webConfig.hasUpdate()) {
    Serial.println("=== PARAM UPDATE RECEIVED!");
    robotConfig = webConfig.getConfig();
    applyConfigUpdate();
    webConfig.clearUpdateFlag();
  }
  
  mpu6050.update();
  LQR_angle = mpu6050.getAngleY();
  LQR_gyro = mpu6050.getGyroY();
  YAW_angle = mpu6050.getAngleZ();
  YAW_gyro = mpu6050.getGyroZ();
  Voltage_Detection();
  const uint8_t battery = battery_status_flag;
  // MPU6050_tockn 在 I²C 读取失败时会把 -1 填入原始寄存器。
  const bool imuOK = !(mpu6050.getRawAccX() == -1 && mpu6050.getRawAccY() == -1 &&
                       mpu6050.getRawAccZ() == -1);
  const bool allowed = imuOK && !angleMonitorMode && (battery == 1 || battery == 2);
  const bool run = balanceGate.update(millis(), LQR_angle, mpu6050.getAngleX(),
                                      mpu6050.getAccZ(), allowed);
  if (!run && balancing) stopBalance();

  // 待机时只读取编码器，及时丢弃语音命令，避免扶正后补执行。
  if (!balancing) {
    sensorL.update();
    sensorR.update();
    motorL.move();
    motorR.move();
    while (voiceModule.available()) voiceModule.readCommand();
  }
  LQR_distance = 0.5f * (-motorL.shaft_angle + motorR.shaft_angle);
  LQR_speed = 0.5f * (-motorL.shaft_velocity + motorR.shaft_velocity);
  if (!run) {
    robot_speed_curr = LQR_speed;
    oled.update(battery, false, false);
    return;
  }
  if (!balancing) startBalance();
  Pseudo_LQR_Update();  // LQR自平衡控制
  YawSteer_Update();    // 偏航角控制
  VoiceCmd_Update();    // 语音指令更新

  motorL.target = (-0.5) * (LQR_u + YAW_output);
  motorR.target = (0.5) * (LQR_u - YAW_output);
  ZHXrob.joy_y_prev = ZHXrob.joy_y_curr;
  ZHXrob.joy_x_prev = ZHXrob.joy_x_curr;
  motorL.loopFOC();
  motorR.loopFOC();
  motorL.move();
  motorR.move();

  if (millis() - RemoteRunTime_prev >= 50) {
    remote.read_gamepad();
    RemoteCmd_Update();
    RemoteRunTime_prev = millis();
  }
  oled.update(battery, true, ZHXrob.joy_y_curr || ZHXrob.joy_x_curr || ZHXrob.rotation_factor);
}
// ==================================================================运动控制=====================================================================

/*
 * @brief LQR自平衡控制函数
 * @remark LQR平衡算式，实际使用中为便于调参，将算式分解为4个P控制，采用PIDController方法在commander中实时调试,
    QR_u = LQR_k1*(LQR_angle - angle_zeropoint) + LQR_k2*LQR_gyro + LQR_k3*(LQR_distance - distance_zeropoint) + LQR_k4*LQR_speed
 *
 */
void Pseudo_LQR_Update() {
  //计算自平衡输出
  angle_control = pid_angle(LQR_angle - angle_zeropoint);
  gyro_control = pid_gyro(LQR_gyro);

  unsigned long currentTime = millis();
  if (lastTime_speed == 0) { lastTime_speed = currentTime; }
  // 当遥控信号有效时，更新时间差和位移零点
  if (ZHXrob.joy_y_curr != 0) {
    target_speed = ZHXrob.joy_y_curr * ZHXrob.speed_factor;
    float dt = (currentTime - lastTime_speed) / 1000.0f;
    distance_zeropoint += target_speed * dt;
    pid_lqr_u.error_prev = 0;
  } else {
    target_speed = 0;
  }

  // 摇杆Y轴从有到无的变化处理
  if (ZHXrob.joy_y_curr == 0 && ZHXrob.joy_y_prev != 0) {
    distance_zeropoint = LQR_distance;
    pid_lqr_u.error_prev = 0;
  }
  // 被快速推动时的原地停车处理
  if (abs(LQR_speed) > 30) {
    distance_zeropoint = LQR_distance;
  }

  speed_control = pid_speed(LQR_speed - target_speed);
  distance_control = pid_distance(LQR_distance - distance_zeropoint);

  // 离地处理
  robot_speed_prev = robot_speed_curr;
  robot_speed_curr = LQR_speed;
  if (abs(robot_speed_curr - robot_speed_prev) > 10 || abs(robot_speed_curr) > 50 || abs(robot_speed_prev) > 50) {
    distance_zeropoint = LQR_distance;
    LQR_u = angle_control + gyro_control;
    pid_lqr_u.error_prev = 0;
  } else {  // 正常状态下完整输出平衡转矩
    LQR_u = angle_control + gyro_control + distance_control + speed_control;
  }
  lastTime_speed = currentTime;
}

/*
 * @brief yaw轴转向控制函数
 * @remark 计算并应用yaw轴转向控制。
 */
void YawSteer_Update() {
  YawAngle_Addup();

  YAW_angle_total += (ZHXrob.joy_x_curr * 0.2 * ZHXrob.speed_factor + ZHXrob.rotation_factor);
  float yaw_angle_control = pid_yaw_angle(YAW_angle_total - YAW_angle_zero_point);
  float yaw_gyro_control = pid_yaw_gyro(YAW_gyro);
  YAW_output = yaw_angle_control + yaw_gyro_control;
}

/*
 * @brief yaw轴角度累加函数
 * @remark 计算并累加yaw轴角度变化，处理360°边界问题。
 */
void YawAngle_Addup() {
  float yaw_angle_1, yaw_angle_2, yaw_addup_angle;

  // 计算两种可能的角度变化路径
  if (YAW_angle > YAW_angle_last)  // 当前角度大于上一时刻角度
  {
    // 路径1：直接差值（正向变化）
    yaw_angle_1 = YAW_angle - YAW_angle_last;
    // 路径2：跨越360度边界的差值（负向变化）
    yaw_angle_2 = YAW_angle - YAW_angle_last - 2 * PI;  // 例如：当前350度，上一时刻10度，跨越边界
  } else {
    // 路径1：直接差值（负向变化）
    yaw_angle_1 = YAW_angle - YAW_angle_last;
    // 路径2：跨越360度边界的差值（正向变化）
    yaw_angle_2 = YAW_angle - YAW_angle_last + 2 * PI;  // 例如：当前10度，上一时刻350度，跨越边界
  }

  // 选择变化量较小的路径作为实际角度变化
  if (abs(yaw_angle_1) > abs(yaw_angle_2))  // 如果路径2的变化量更小
  {
    yaw_addup_angle = yaw_angle_2;  // 选择跨越边界的路径
  } else {
    yaw_addup_angle = yaw_angle_1;  // 选择直接差值路径
  }
  YAW_angle_total = YAW_angle_total + yaw_addup_angle;
  YAW_angle_last = YAW_angle;
}

/*
 * @brief 加载腿高模式参数函数 
 * @param mode 腿高模式索引
 * @remark 根据腿高模式，加载对应的PID参数。
 */
void HeightMode_Params(uint8_t mode) {
  angle_zeropoint = height_mode_params[mode].angle_zeropoint;

  // 加载PID参数 [angle, gyro, distance, speed, yaw_angle, yaw_gyro, lqr_u, zeropoint, roll_angle, speedSync]
  pid_angle.P = height_mode_params[mode].pid_p[0];
  pid_angle.I = height_mode_params[mode].pid_i[0];
  pid_angle.D = height_mode_params[mode].pid_d[0];

  pid_gyro.P = height_mode_params[mode].pid_p[1];
  pid_gyro.I = height_mode_params[mode].pid_i[1];
  pid_gyro.D = height_mode_params[mode].pid_d[1];

  pid_distance.P = height_mode_params[mode].pid_p[2];
  pid_distance.I = height_mode_params[mode].pid_i[2];
  pid_distance.D = height_mode_params[mode].pid_d[2];

  pid_speed.P = height_mode_params[mode].pid_p[3];
  pid_speed.I = height_mode_params[mode].pid_i[3];
  pid_speed.D = height_mode_params[mode].pid_d[3];

  pid_yaw_angle.P = height_mode_params[mode].pid_p[4];
  pid_yaw_angle.I = height_mode_params[mode].pid_i[4];
  pid_yaw_angle.D = height_mode_params[mode].pid_d[4];

  pid_yaw_gyro.P = height_mode_params[mode].pid_p[5];
  pid_yaw_gyro.I = height_mode_params[mode].pid_i[5];
  pid_yaw_gyro.D = height_mode_params[mode].pid_d[5];

  pid_lqr_u.P = height_mode_params[mode].pid_p[6];
  pid_lqr_u.I = height_mode_params[mode].pid_i[6];
  pid_lqr_u.D = height_mode_params[mode].pid_d[6];
}

/*
 * @brief 实时更新配置参数
 * @remark 当用户点击网页的"实时更新"按钮时调用此函数
 */
void applyConfigUpdate() {
  SERVO_L_INIT_ANGLE = robotConfig.servo_l_init_angle;
  current_Angle_servoL = SERVO_L_INIT_ANGLE;
  SERVO_R_INIT_ANGLE = robotConfig.servo_r_init_angle;
  current_Angle_servoR = SERVO_R_INIT_ANGLE;
  ANGLE_ZEROPOINT_LOW = robotConfig.angle_zeropoint_low;
  ANGLE_ZEROPOINT_HIGH = robotConfig.angle_zeropoint_high;
  DEADZONE_THRESHOLD = robotConfig.deadzone_threshold;
  SPEED_RATIO_LOW = robotConfig.speed_ratio_low;
  SPEED_RATIO_HIGH = robotConfig.speed_ratio_high;
  RC_1T0_SMOOTH_FACTOR_LOW = robotConfig.rc_1t0_smooth_low;
  RC_1T0_SMOOTH_FACTOR_HIGH = robotConfig.rc_1t0_smooth_high;
  RC_0T1_SMOOTH_FACTOR_LOW = robotConfig.rc_0t1_smooth_low;
  RC_0T1_SMOOTH_FACTOR_HIGH = robotConfig.rc_0t1_smooth_high;
  RC_HIGH_1T0_SMOOTH_FACTOR = robotConfig.rc_high_1t0_smooth;
  RC_HIGH_0T1_SMOOTH_FACTOR = robotConfig.rc_high_0t1_smooth;
  JOY_Y_SCALE = robotConfig.joy_y_scale;
  JOY_X_SCALE = robotConfig.joy_x_scale;
  PEEK_ANGLE_DELTA_L = robotConfig.peek_angle_delta_l;
  PEEK_ANGLE_DELTA_R = robotConfig.peek_angle_delta_r;
  SPIN_SPEED_RETIO = robotConfig.spin_speed_ratio;
  
  height_mode_params[0].angle_zeropoint = ANGLE_ZEROPOINT_LOW;
  memcpy(height_mode_params[0].pid_p, robotConfig.low_pid_p, sizeof(robotConfig.low_pid_p));
  memcpy(height_mode_params[0].pid_i, robotConfig.low_pid_i, sizeof(robotConfig.low_pid_i));
  memcpy(height_mode_params[0].pid_d, robotConfig.low_pid_d, sizeof(robotConfig.low_pid_d));
  
  height_mode_params[1].angle_zeropoint = ANGLE_ZEROPOINT_HIGH;
  memcpy(height_mode_params[1].pid_p, robotConfig.high_pid_p, sizeof(robotConfig.high_pid_p));
  memcpy(height_mode_params[1].pid_i, robotConfig.high_pid_i, sizeof(robotConfig.high_pid_i));
  memcpy(height_mode_params[1].pid_d, robotConfig.high_pid_d, sizeof(robotConfig.high_pid_d));
  
  HeightMode_Params(ZHXrob.height_mode);
}

/*
 * @brief 应急停止函数
 * @remark 倾倒后恢复起立状态，映射到重启按键
 */
void Emergency_Handle() {
  motorL.target = 0;
  motorR.target = 0;
  current_Angle_servoL = SERVO_L_INIT_ANGLE;
  current_Angle_servoR = SERVO_R_INIT_ANGLE;
  servoL.setAngle(current_Angle_servoL, 50);
  servoR.setAngle(current_Angle_servoR, 50);
  ZHXrob.height_mode = 0;
  delay(100);
}

/*
 * @brief 电池电压检测函数
 * @remark 电池状态:1-满电、2-半电、3-低电。
 */
void Voltage_Detection() {
  const float adc = lpf_battery(analogRead(PIN_BATTERY));
  battery_status_flag = batteryLevel(adc, battery_status_flag, balancing);
}

// ==================================================================命令解析=====================================================================
/*
 * @brief 切换腿高模式
 * @remark 1）切换后，会保存当前速度设置，切换前会恢复之前保存的速度设置。
 * @remark 2）切换后，会加载对应腿高模式的参数，更新舵机角度。
 */
void HeightMode_Switch() {
  if (ZHXrob.height_mode == 0) {
    ZHXrob.speed_mode_prev = ZHXrob.speed_mode;
    ZHXrob.saved_speed_factor = ZHXrob.speed_factor;
    ZHXrob.speed_mode = 0;
    ZHXrob.speed_factor = 1;
  } else {
    ZHXrob.speed_mode = ZHXrob.speed_mode_prev;
    ZHXrob.speed_factor = ZHXrob.saved_speed_factor;
  }

  ZHXrob.height_mode = (ZHXrob.height_mode + 1) % 2;

  HeightMode_Params(ZHXrob.height_mode);
  current_Angle_servoL = SERVO_L_INIT_ANGLE - (PEEK_ANGLE_DELTA_L * ZHXrob.height_mode);
  current_Angle_servoR = SERVO_R_INIT_ANGLE + (PEEK_ANGLE_DELTA_R * ZHXrob.height_mode);

  servoL.setAngle(current_Angle_servoL, 50);
  servoR.setAngle(current_Angle_servoR, 50);
}

/*
 * @brief 切换速度模式
 * @remark 1）切换后，会保存当前速度设置，切换前会恢复之前保存的速度设置。
 * @remark 2）切换后，会更新速度因子，以适应不同的腿高模式。
 */
void SpeedMode_Switch() {
  if (ZHXrob.height_mode == 0) {
    ZHXrob.speed_mode = (ZHXrob.speed_mode + 1) % 2;
  } else {
    ZHXrob.speed_mode = 0;
  }
  if (ZHXrob.speed_mode == 0) {
    ZHXrob.speed_factor = SPEED_RATIO_LOW;
  } else {
    ZHXrob.speed_factor = SPEED_RATIO_HIGH;
  }
}

/*
 * @brief 平滑处理摇杆值的函数
 * @param rawValue 原始摇杆值
 * @param smoothingFactor 平滑因子，-1表示自动选择
 * @return 平滑后的摇杆值
 * @remark 1）根据速度模式和腿高模式自动选择平滑因子，以改善倾倒情况；
 * @remark 2）较大平滑因子响应较快但可能不太平稳，较小平滑因子响应较慢但较平稳。
 */
float smooth_Joystick_Y(int rawValue, float smoothingFactor = -1) {
  bool currentInDeadzone = abs(rawValue - CENTER_VALUE) <= DEADZONE_THRESHOLD;
  bool previousInDeadzone = (ZHXrob.joy_y_smooth == 0);

  if (smoothingFactor < 0) {
    if (ZHXrob.height_mode == 1) {
      if (!previousInDeadzone && currentInDeadzone) {
        smoothingFactor = RC_HIGH_1T0_SMOOTH_FACTOR;
      } else if (previousInDeadzone && !currentInDeadzone) {
        smoothingFactor = RC_HIGH_0T1_SMOOTH_FACTOR;
      } else {
        smoothingFactor = RC_HIGH_0T1_SMOOTH_FACTOR;
      }
    } else {
      if (!previousInDeadzone && currentInDeadzone) {
        smoothingFactor = (ZHXrob.speed_mode == 0) ? RC_1T0_SMOOTH_FACTOR_LOW : RC_1T0_SMOOTH_FACTOR_HIGH;
      } else if (previousInDeadzone && !currentInDeadzone) {
        smoothingFactor = (ZHXrob.speed_mode == 0) ? RC_0T1_SMOOTH_FACTOR_LOW : RC_0T1_SMOOTH_FACTOR_HIGH;
      } else {
        smoothingFactor = 0.15;  // 高腿模式固定平滑因子
      }
    }
  }
  float targetValue = 0;
  if (abs(rawValue - CENTER_VALUE) > DEADZONE_THRESHOLD) {
    targetValue = (CENTER_VALUE - rawValue) * 0.1f;
  } else {
    targetValue = 0;
  }
  ZHXrob.joy_y_smooth = ZHXrob.joy_y_smooth * (1 - smoothingFactor) + targetValue * smoothingFactor;
  if (currentInDeadzone) {
    ZHXrob.joy_y_smooth = 0;
  }

  return ZHXrob.joy_y_smooth;
}

/*
 * @brief 手柄按键映射函数
 * @remark 1）根据手柄按键状态，更新机器人运动参数。
 * @remark 2）包括腿高模式切换、速度模式切换、重启按键控制、探头控制、自转控制等。
 */
void RemoteCmd_Update() {
  if (remoteErrorFlag == 1) {  // 手柄连接错误
    return;
  }
  remote.read_gamepad();

  // 底盘控制
  if (motion_flag == 0) {  //避免和语音控制冲突
    int rawY = remote.Analog(PSS_LY) * JOY_Y_SCALE;
    ZHXrob.joy_y_curr = smooth_Joystick_Y(rawY);
    if (abs(remote.Analog(PSS_LX) - CENTER_VALUE) > DEADZONE_THRESHOLD) {
      float xValue = (remote.Analog(PSS_LX) - CENTER_VALUE) * 0.01f * JOY_X_SCALE;
      if (ZHXrob.joy_y_curr < 0) {
        xValue = -xValue;
      }
      ZHXrob.joy_x_curr = xValue;
    } else {
      ZHXrob.joy_x_curr = 0;
    }
  }
  // 腿高模式控制
  if (remote.ButtonPressed(PSB_R1)) {
    if (ZHXrob.height_mode == 0) {
      if (ZHXrob.joy_y_curr == 0 && ZHXrob.joy_x_curr == 0) {
        voiceModule.sendCommand(1, 0X01);
        HeightMode_Switch();
      }
    } else {
      voiceModule.sendCommand(1, 0X01);
      HeightMode_Switch();
    }
  }
  // 速度模式控制
  if (remote.ButtonPressed(PSB_R2)) {
    voiceModule.sendCommand(2, 0X02);
    SpeedMode_Switch();
  }
  // 重启按键控制
  if (remote.ButtonPressed(PSB_L3)) {
    voiceModule.sendCommand(3, 0X03);
    Emergency_Handle();
  }
  // 左探头
  if (remote.ButtonPressed(PSB_SQUARE)) { voiceModule.sendCommand(4, 0X04); }
  if (remote.Button(PSB_SQUARE)) {
    if (ZHXrob.height_mode == 0) {
      servoR.setAngle(current_Angle_servoR + PEEK_ANGLE_DELTA_R);
    } else {
      servoL.setAngle(current_Angle_servoL + PEEK_ANGLE_DELTA_L);
    }
  } else if (!remote.Button(PSB_CIRCLE)) {
    servoL.setAngle(current_Angle_servoL);
    servoR.setAngle(current_Angle_servoR);
  }
  // 右探头
  if (remote.ButtonPressed(PSB_CIRCLE)) { voiceModule.sendCommand(4, 0X04); }
  if (remote.Button(PSB_CIRCLE)) {
    if (ZHXrob.height_mode == 1) {
      servoR.setAngle(current_Angle_servoR - PEEK_ANGLE_DELTA_R);
    } else {
      servoL.setAngle(current_Angle_servoL - PEEK_ANGLE_DELTA_L);
    }
  } else if (!remote.Button(PSB_SQUARE)) {
    servoL.setAngle(current_Angle_servoL);
    servoR.setAngle(current_Angle_servoR);
  }
  // 自转控制
  if (remote.Button(PSB_L1) && ZHXrob.joy_y_curr == 0 && ZHXrob.joy_x_curr == 0) {  //左自转
    ZHXrob.rotation_factor = SPIN_SPEED_RETIO;
  } else if (remote.Button(PSB_L2) && ZHXrob.joy_y_curr == 0 && ZHXrob.joy_x_curr == 0) {  //右自转
    ZHXrob.rotation_factor = -SPIN_SPEED_RETIO;
  } else if (remote.ButtonReleased(PSB_L1) || remote.ButtonReleased(PSB_L2)) {
    ZHXrob.rotation_factor = 0;
    YAW_angle_total = YAW_angle_zero_point;
  }
}

/*
 * @brief 语音指令更新函数
 * @remark 根据语音指令控制机器人简单运动。
 */
void VoiceCmd_Update() {
  //读取语音命令，从串口读取
  if (voiceModule.available() > 0) {
    while (voiceModule.available() > 0) {
      voice_command = voiceModule.readCommand();
    }
    motion_start_time = millis();
    switch (voice_command) {
      case 0x51:
        break;
      case 0x11:  //起立
        if (ZHXrob.height_mode == 0) {
          ZHXrob.speed_mode_prev = ZHXrob.speed_mode;
          ZHXrob.saved_speed_factor = ZHXrob.speed_factor;
          ZHXrob.speed_mode = 0;
          ZHXrob.speed_factor = 1;
          ZHXrob.height_mode = 1;
          HeightMode_Params(ZHXrob.height_mode);
          current_Angle_servoL = SERVO_L_INIT_ANGLE - (PEEK_ANGLE_DELTA_L * ZHXrob.height_mode);
          current_Angle_servoR = SERVO_R_INIT_ANGLE + (PEEK_ANGLE_DELTA_R * ZHXrob.height_mode);
          servoL.setAngle(current_Angle_servoL, 50);
          servoR.setAngle(current_Angle_servoR, 50);
        }
        break;
      case 0x12:  //坐下
        if (ZHXrob.height_mode == 1) {
          ZHXrob.speed_mode = ZHXrob.speed_mode_prev;
          ZHXrob.speed_factor = ZHXrob.saved_speed_factor;
          ZHXrob.height_mode = 0;
          HeightMode_Params(ZHXrob.height_mode);
          current_Angle_servoL = SERVO_L_INIT_ANGLE - (PEEK_ANGLE_DELTA_L * ZHXrob.height_mode);
          current_Angle_servoR = SERVO_R_INIT_ANGLE + (PEEK_ANGLE_DELTA_R * ZHXrob.height_mode);
          servoL.setAngle(current_Angle_servoL, 50);
          servoR.setAngle(current_Angle_servoR, 50);
        }
        break;
      case 0x13:  //前进
        {
          motion_flag = 3;
          ZHXrob.joy_y_curr = 7 * ZHXrob.speed_factor;
        }
        break;
      case 0x14:  //后退
        {
          motion_flag = 4;
          ZHXrob.joy_y_curr = -7 * ZHXrob.speed_factor;
        }
        break;
      case 0x15:  //左转
        {
          motion_flag = 5;
          ZHXrob.joy_x_curr = -1 * ZHXrob.speed_factor;
        }
        break;
      case 0x16:  //右转
        {
          motion_flag = 6;
          ZHXrob.joy_x_curr = 1 * ZHXrob.speed_factor;
        }
        break;
      default: break;
    }
  }
  if (millis() - motion_start_time >= 1000 && motion_flag != 0) {  //避免指令冲突
    ZHXrob.joy_y_curr = 0;
    ZHXrob.joy_x_curr = 0;
    motion_flag = 0;
    distance_zeropoint = LQR_distance;
    pid_lqr_u.error_prev = 0;
  }
}
