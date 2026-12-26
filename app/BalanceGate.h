#pragma once

#include <math.h>
#include <stdint.h>

// 1 满电，2 半电，3 低电。沿用原厂启动阈值及带载时的低电迟滞。
inline uint8_t batteryLevel(float adc, uint8_t previous, bool running) {
    if (!isfinite(adc) || adc >= 4095 || adc < 2000) return 3;
    if ((!running || previous == 0 || previous == 3) && adc <= 2220) return 3;
    if (adc > 2410 || (previous == 1 && adc >= 2380)) return 1;
    return 2;
}

// 只在确实从倾斜姿态扶正后接管。角度以 IMU 直立 0° 为基准，独立于 PID 零点。
class BalanceGate {
public:
    bool update(uint32_t now, float pitch, float roll, float accZ, bool allowed) {
        if (!allowed || !isfinite(pitch) || !isfinite(roll) || !isfinite(accZ)) {
            reset();
            return false;
        }
        const float angle = fmaxf(fabsf(pitch), fabsf(roll));
        if (active) {
            // 斜向翻倒时 IMU 库的两个轴都可能不到 90°，用持续反向重力补判。
            if (angle > 90 || held(now, accZ < 0, 30)) reset();
            return active;
        }
        if (!tilted) {
            if (held(now, angle > 10, 100)) {
                tilted = true;
                timing = false;
            }
            return false;
        }
        if (held(now, angle <= 10 && accZ > 0.8f, 200)) {
            active = true;
            timing = false;
        }
        return active;
    }

    void reset() { active = tilted = timing = false; }

private:
    bool active = false;
    bool tilted = false;
    bool timing = false;
    uint32_t since = 0;

    bool held(uint32_t now, bool condition, uint32_t duration) {
        if (!condition) {
            timing = false;
            return false;
        }
        if (!timing) {
            since = now;
            timing = true;
        }
        return now - since >= duration;
    }
};
