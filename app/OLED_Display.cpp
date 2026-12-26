#include "OLED_Display.h"
#include "OLED_Images.h"
#include <string.h>

/**
 * @brief OLED初始化命令数组
 * @details 包含OLED显示屏的基本配置命令，用于初始化显示参数
 */
static constexpr uint8_t OLED_INIT_CMD[] = {
  0xAE, // 关闭显示
  0xD5, // 设置时钟分频因子,震荡频率
  0x80, // [3:0],分频因子;[7:4],震荡频率
  0xA8, // 设置驱动路数
  0X1F, // 默认(1/32)
  0xD3, // 设置显示偏移
  0X00, // 默认为0
  0x40, // 设置显示开始行 [5:0],行数.
  0x8D, // 电荷泵设置
  0x14, // bit2，开启/关闭
  0x20, // 设置内存地址模式
  0x02, // [1:0],00，列地址模式;01，行地址模式;10,页地址模式;默认10;
  0xA1, // 段重定义设置,bit0:0,0->0;1,0->127;
  0xC8, // 设置COM扫描方向;bit3:0,普通模式;1,重定义模式 COM[N-1]->COM0;N:驱动路数
  0xDA, // 设置COM硬件引脚配置
  0x02, // [5:4]配置
  0x81, // 对比度设置
  0xEF, // 1~255;默认0X7F (亮度设置,越大越亮)
  0xD9, // 设置预充电周期
  0xf1, // [3:0],PHASE 1;[7:4],PHASE 2;
  0xDB, // 设置VCOMH 电压倍率
  0x30, // [6:4] 000,0.65*vcc;001,0.77*vcc;011,0.83*vcc;
  0xA4, // 全局显示开启;bit0:1,开启;0,关闭;(白屏/黑屏)
  0xA6, // 设置显示方式;bit0:1,反相显示;0,正常显示
  0xAF  // 开启显示
};

template<size_t N>
void OLED_Display::draw(size_t x, const uint32_t (&sprite)[N]) {
    for (size_t i = 0; i < N && x + i < width; ++i) {
        for (size_t page = 0; page < pages; ++page) {
            frame[page * width + x + i] |= sprite[i] >> (8 * page);
        }
    }
}

void OLED_Display::render() {
    using namespace OledImages;
    memset(frame, 0, sizeof(frame));
    if (face == Face::Low || face == Face::LowAlert) {
        draw(4, emptyCell);
        if (face == Face::LowAlert) draw(16, alert);
        draw(41, lowVoltage);
        return;
    }
    if (face == Face::Sleep) {
        draw(22, sleepEye);
        draw(86, sleepEye);
        draw(59, yawn);
        draw(108, snooze);
        return;
    }
    if (face == Face::Happy) {
        draw(21, happyEye);
        draw(85, happyEye);
        draw(50, grin);
    } else {
        const auto &eyes = face == Face::Blink ? blink : eye;
        draw(24, eyes);
        draw(88, eyes);
        draw(50, smile);
    }
    draw(11, cheek);
    draw(105, cheek);
    if (level == 1) draw(111, fullCell);
    if (level == 2) draw(111, halfCell);
}

bool OLED_Display::write(uint8_t control, const uint8_t *bytes, size_t count) {
    bus->beginTransmission(address);
    bus->write(control);
    bus->write(bytes, count);
    return bus->endTransmission() == 0;
}

// 左轮 AS5600 共享总线。一次只发一笔地址或数据，连续块沿用屏内列指针。
bool OLED_Display::flushStep(bool force) {
    while (cursor < sizeof(frame)) {
        if (!force && memcmp(frame + cursor, sent + cursor, chunk) == 0) {
            cursor += chunk;
            positioned = false;
            continue;
        }
        if (!positioned) {
            const uint8_t col = cursor % width;
            const uint8_t cmd[] = {uint8_t(0xB0 | (cursor / width)),
                                   uint8_t(col & 15), uint8_t(0x10 | (col >> 4))};
            positioned = write(0x00, cmd, sizeof(cmd));
            return positioned;
        }
        if (!write(0x40, frame + cursor, chunk)) {
            positioned = false;
            return false;
        }
        memcpy(sent + cursor, frame + cursor, chunk);
        cursor += chunk;
        positioned = cursor % width != 0;
        break;
    }
    return true;
}

void OLED_Display::init(TwoWire *wire) {
    bus = wire;
    if (!write(0x00, OLED_INIT_CMD, sizeof(OLED_INIT_CMD))) {
        bus = nullptr;
        return;
    }
    // 电机初始化前一次写完睡脸，随后校准期间不占用总线。
    render();
    while (cursor < sizeof(frame)) {
        if (!flushStep(true)) {
            bus = nullptr;
            return;
        }
    }
}

void OLED_Display::update(uint8_t battery, bool balancing, bool moving) {
    if (!bus) return;
    const uint32_t now = millis();
    if (now - lastWrite < interval) return;
    lastWrite = now;
    Face next = Face::Smile;
    if (battery == 3) {
        next = (now / 500) % 2 ? Face::Low : Face::LowAlert;
    } else if (!balancing) {
        next = Face::Blink;  // 闭眼微笑，和校准时的睡脸区分
    } else if (moving) {
        next = Face::Happy;
    } else if (now % 4000 >= 3820) {
        next = Face::Blink;
    }
    if (next != face || level != battery) {
        face = next;
        level = battery;
        render();
        cursor = 0;
        positioned = false;
    }
    // 写失败时退避，下一次先重新定位。
    interval = flushStep(false) ? 2 : 1000;
}
