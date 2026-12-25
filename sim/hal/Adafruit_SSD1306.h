#pragma once
#include "Adafruit_GFX.h"
#include <Wire.h>
#define SSD1306_WHITE 1
#define SSD1306_BLACK 0
#define SSD1306_INVERSE 2
#define WHITE 1
#define BLACK 0
#define SSD1306_SWITCHCAPVCC 0x02
#define SSD1306_SETCONTRAST 0x81
#define SSD1306_COLUMNADDR 0x21
#define SSD1306_PAGEADDR 0x22
#define SSD1306_CHARGEPUMP 0x8D
#define SSD1306_DISPLAYOFF 0xAE
#define SSD1306_DISPLAYON 0xAF

void sim_oled_frame(const uint8_t* buf);
void sim_oled_invert(bool on);
void sim_oled_command(uint8_t c);

class Adafruit_SSD1306 : public Adafruit_GFX {
public:
    Adafruit_SSD1306(uint8_t w, uint8_t h, TwoWire*, int8_t) : Adafruit_GFX(w, h) {}
    bool begin(uint8_t = SSD1306_SWITCHCAPVCC, uint8_t = 0x3C, bool = true, bool = true) { return true; }
    void clearDisplay() { memset(buf, 0, sizeof buf); }
    void display() { pushes++; sim_oled_frame(buf); }
    void invertDisplay(bool on) { sim_oled_invert(on); }
    void dim(bool) {}
    void ssd1306_command(uint8_t c) { sim_oled_command(c); }
    uint8_t* getBuffer() { return buf; }
    void drawPixel(int16_t x, int16_t y, uint16_t c) override {
        if (x < 0 || y < 0 || x >= width() || y >= height()) return;
        uint8_t& b = buf[x + (y / 8) * 128]; uint8_t m = 1 << (y & 7);
        if (c == 1) b |= m; else if (c == 0) b &= ~m; else b ^= m;
    }
    unsigned long pushes = 0;
private:
    uint8_t buf[128 * 32 / 8] = {};
};
