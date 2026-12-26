#pragma once

#include <Arduino.h>
#include <Wire.h>

class OLED_Display {
public:
    void init(TwoWire *wire);
    void update(uint8_t battery, bool balancing, bool moving);

private:
    enum class Face { Sleep, Smile, Blink, Happy, Low, LowAlert };
    static constexpr uint8_t address = 0x3C;
    static constexpr size_t width = 128;
    static constexpr size_t pages = 4;
    static constexpr size_t chunk = 8;
    TwoWire *bus = nullptr;
    uint8_t frame[width * pages] = {};
    uint8_t sent[width * pages] = {};
    Face face = Face::Sleep;
    uint8_t level = 0;
    size_t cursor = 0;
    bool positioned = false;
    uint32_t lastWrite = 0;
    uint32_t interval = 2;

    template<size_t N> void draw(size_t x, const uint32_t (&sprite)[N]);
    void render();
    bool write(uint8_t control, const uint8_t *bytes, size_t count);
    bool flushStep(bool force);
};
