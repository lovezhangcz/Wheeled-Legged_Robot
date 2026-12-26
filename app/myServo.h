#ifndef MY_SERVO_H
#define MY_SERVO_H

#include <ESP32Servo.h>  // 需在Arduino IDE安装ESP32Servo库

// 舵机角度增量常量
#define SERVO_ANGLE_DELTA 30   // 舵机角度限制范围

class MyServo {
public:
    MyServo(int pin, int initAngle = 0, int minAngle = -1, int maxAngle = -1, int minPulse = 500, int maxPulse = 2500, int compensate = 0);
    void init();
    void setAngle(float targetAngle, int delayTime = 0);
    float getCurrentAngle();
    Servo& getServo();
    
private:
    Servo _servo;  // 舵机对象
    int _pin;               // 舵机信号引脚
    int _initAngle;         // 初始角度
    int _compensate;        // 角度补偿值
    int _minPulse;          // 最小脉冲宽度
    int _maxPulse;          // 最大脉冲宽度
    float _currentAngle;    // 当前角度
    int _minAngle;          // 最小角度
    int _maxAngle;          // 最大角度
};

#endif // MY_SERVO_H
