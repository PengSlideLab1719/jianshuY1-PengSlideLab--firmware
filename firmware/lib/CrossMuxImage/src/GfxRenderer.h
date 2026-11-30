#pragma once
#include <stdint.h>

class Screen;

class GfxRenderer {
public:
    GfxRenderer(Screen& screen, bool monochrome) : screen_(screen), monochrome_(monochrome) {}
    int getScreenWidth() const;
    int getScreenHeight() const;
    bool isGrayscale16Active() const { return false; }
    void drawGrayscale16Pixel(int, int, uint8_t) {}
    void writePixel(int x, int y, uint8_t level) const;
private:
    Screen& screen_;
    bool monochrome_;
};
