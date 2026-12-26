#include "myServo.h"

/**
 * @brief 构造函数实现
 * @param pin 舵机信号引脚
 * @param initAngle 初始角度
 * @param compensate 角度补偿值
 * @param minPulse 最小脉冲宽度
 * @param maxPulse 最大脉冲宽度
 */
MyServo::MyServo(int pin, int initAngle, int minAngle, int maxAngle, int minPulse, int maxPulse, int compensate){
    _pin = pin;
    _initAngle = initAngle;
    _compensate = compensate;
    _minPulse = minPulse;
    _maxPulse = maxPulse;
    _currentAngle = initAngle;
    
    // 如果未指定最小和最大角度，则自动计算
    if (minAngle == -1 && maxAngle == -1) {
        _minAngle = initAngle - SERVO_ANGLE_DELTA;
        _maxAngle = initAngle + SERVO_ANGLE_DELTA;
    } else {
        _minAngle = minAngle;
        _maxAngle = maxAngle;
    }
}

/**
 * @brief 初始化函数实现
 * @details 绑定舵机引脚并设置初始角度
 */
void MyServo::init() {
    _servo.attach(_pin, _minPulse, _maxPulse);
    
    setAngle(_initAngle, 0);
}

/**
 * @brief 设置舵机角度实现
 * @param targetAngle 目标角度
 * @param delayTime 到位等待时间（ms）
 */
void MyServo::setAngle(float targetAngle, int delayTime) {
    targetAngle += _compensate;
    targetAngle = constrain(targetAngle, _minAngle, _maxAngle);
    
    _currentAngle = targetAngle;
    _servo.write(targetAngle);
    
    if (delayTime > 0) {
        delay(delayTime);
    }
}

/**
 * @brief 获取当前角度实现
 * @return float 当前角度
 */
float MyServo::getCurrentAngle() {
    return _currentAngle;
}

/**
 * @brief 获取舵机对象实现
 * @return Servo& 舵机对象引用
 */
Servo& MyServo::getServo() {
    return _servo;
}
