#include "OLED_Display.h"

/**
 * @brief OLED初始化命令数组
 * @details 包含OLED显示屏的基本配置命令，用于初始化显示参数
 */
const unsigned char OLED_Display::OLED_INIT_CMD[] = {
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

/**
 * @brief 构造函数实现
 * @param sdaPin SDA引脚
 * @param sclPin SCL引脚
 * @param addr I2C地址
 * @details 初始化OLED类的成员变量
 */
OLED_Display::OLED_Display(uint8_t sdaPin, uint8_t sclPin, uint8_t addr)
    : _addr(addr), _sdaPin(sdaPin), _sclPin(sclPin) {}

/**
 * @brief 初始化函数实现
 * @param wire I2C总线实例指针
 * @details 配置I2C总线并发送初始化命令到OLED显示屏
 */
void OLED_Display::init(TwoWire *wire) {
    _wire = wire;
    
    // 发送初始化命令
    for (uint8_t i = 0; i < sizeof(OLED_INIT_CMD); i++) {
        sendCommand(OLED_INIT_CMD[i]);
    }
    clear();
    displayReversePicture(full_power);
}

/**
 * @brief 发送命令函数实现
 * @param command 命令字节
 * @details 向OLED显示屏发送控制命令
 */
void OLED_Display::sendCommand(uint8_t command) {
    _wire->beginTransmission(_addr);
    _wire->write(0x00); // 写命令
    _wire->write(command);
    _wire->endTransmission();
}

/**
 * @brief 发送数据函数实现
 * @param data 数据字节
 * @details 向OLED显示屏发送显示数据
 */
void OLED_Display::sendData(uint8_t data) {
    _wire->beginTransmission(_addr);
    _wire->write(0x40); // 写数据
    _wire->write(data);
    _wire->endTransmission();
}

/**
 * @brief 设置列地址函数实现
 * @param column 列地址
 * @details 设置OLED显示屏的当前操作列地址
 */
void OLED_Display::setColumn(uint8_t column) {
    sendCommand(0x10 | (column >> 4));    // 设置列地址高位
    sendCommand(0x00 | (column & 0x0f));   // 设置列地址低位  
}

/**
 * @brief 设置页地址函数实现
 * @param page 页地址
 * @details 设置OLED显示屏的当前操作页地址
 */
void OLED_Display::setPage(uint8_t page) {
    sendCommand(0xb0 + page);
}

/**
 * @brief 清屏函数实现
 * @details 将OLED屏幕上的所有像素点设置为熄灭状态
 */
void OLED_Display::clear() {
    for (uint8_t page = 0; page < OLED_PAGE_NUMBER; page++) {
        setPage(page);
        setColumn(0);
        for (uint8_t column = 0; column < OLED_COLUMN_NUMBER; column++) {
            sendData(0x00);
        }
    }
}

/**
 * @brief 全屏显示函数实现
 * @details 将OLED屏幕上的所有像素点设置为点亮状态
 */
void OLED_Display::full() {
    for (uint8_t page = 0; page < OLED_PAGE_NUMBER; page++) {
        setPage(page);
        setColumn(0);
        for (uint8_t column = 0; column < OLED_COLUMN_NUMBER; column++) {
            sendData(0xff);
        }
    }
}

/**
 * @brief 显示图片函数实现
 * @param image 图片数据指针
 * @details 将指定的图片数据显示在OLED屏幕上
 */
void OLED_Display::displayPicture(const unsigned char *image) {
    for (uint8_t page = 0; page < OLED_PAGE_NUMBER; page++) {
        setPage(page);
        setColumn(0);
        for (uint8_t column = 0; column < OLED_COLUMN_NUMBER; column++) {
            sendData(*image++);
        }
    }
}

/**
 * @brief 反转显示图片函数实现
 * @param image 图片数据指针
 * @details 将指定的图片数据反转后显示在OLED屏幕上（黑变白，白变黑）
 */
void OLED_Display::displayReversePicture(const unsigned char *image) {
    for (uint8_t page = 0; page < OLED_PAGE_NUMBER; page++) {
        setPage(page);
        setColumn(0);
        for (uint8_t column = 0; column < OLED_COLUMN_NUMBER; column++) {
            uint8_t data = *image++;
            data = ~data;
            sendData(data);
        }
    }
}

/**
 * @brief 屏幕闪烁函数实现
 * @param image 图片数据指针
 * @param blinkCount 闪烁次数（默认5次）
 * @param onTime 亮时间（默认500ms）
 * @param offTime 灭时间（默认500ms）
 * @details 实现屏幕闪烁效果，闪烁时间可调
 */
void OLED_Display::blink(const unsigned char *image, uint16_t blinkCount, uint16_t onTime, uint16_t offTime) {
    for (uint16_t i = 0; i < blinkCount; i++) {
        // 显示图像
        displayReversePicture(image);
        delay(onTime);
        // 清屏
        clear();
        delay(offTime);
    }
    // 最后恢复显示图像
    clear();
}