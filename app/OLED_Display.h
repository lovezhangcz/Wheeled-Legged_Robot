#ifndef OLED_DISPLAY_H
#define OLED_DISPLAY_H

#include <Arduino.h>
#include <Wire.h>
#include "OLED_Images.h"

class OLED_Display {
public:
    OLED_Display(uint8_t sdaPin, uint8_t sclPin, uint8_t addr = 0x3C);
    void init(TwoWire *wire);
    void clear();
    void full();
    void displayPicture(const unsigned char *image);
    void displayReversePicture(const unsigned char *image);
    void blink(const unsigned char *image, uint16_t blinkCount = 5, uint16_t onTime = 500, uint16_t offTime = 500);
    
private:
    static const uint8_t OLED_COLUMN_NUMBER = 128;
    static const uint8_t OLED_LINE_NUMBER = 32;
    static const uint8_t OLED_PAGE_NUMBER = OLED_LINE_NUMBER / 8;
    uint8_t _addr;
    uint8_t _sdaPin;
    uint8_t _sclPin;
    TwoWire *_wire;
    void sendCommand(uint8_t command);
    void sendData(uint8_t data);
    void setColumn(uint8_t column);
    void setPage(uint8_t page);
    static const unsigned char OLED_INIT_CMD[];
};

#endif