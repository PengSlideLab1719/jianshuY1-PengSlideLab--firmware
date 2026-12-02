#pragma once

#include <FS.h>
#include "y1_epd.h"

uint32_t utf8Next(const char*& text);

class Screen {
public:
    explicit Screen(Y1Epd& panel) : panel_(panel) {}
    int width() const;
    int height() const;
    int advance(uint32_t ch, int size) const;
    enum class FontLoad { Apply, Boot, Wake };
    bool loadFont(fs::FS& storage, const String& path, int size = 24, FontLoad mode = FontLoad::Apply);
    bool hasFont() const;
    bool prepareFontSize(int size) const;
    void resetFont();
    void useCustomFont(bool enabled) { useCustom_ = enabled; }
    void layout(int rotation, bool inverse = false);
    void clear();
    void box(int x, int y, int w, int h, int ink = 0);
    void point(int x, int y, int ink) { dot(x, y, ink); }
    void glyph(int x, int y, uint32_t ch, int size, int ink = 0, bool bold = false);
    void label(int x, int y, const String& text, int size, int limit = 0, int ink = 0, bool bold = false);
    void bookLabel(int x, int y, const String& text, int size, int limit, bool bold = false) {
        const bool previous = useCustom_;
        useCustom_ = false;
        label(x, y, text, size, limit, 0, bold);
        useCustom_ = previous;
    }
    void centered(int x, int y, const String& text, int size, int ink = 0, bool bold = false);
    int measure(const String& text, int size) const;
    bool image(File& file, int mode);
    bool image(const uint8_t* pixels, size_t size);
    void readPortraitPixels(int x, int y, int width, int height, uint8_t* colors) const;
    void drawPortraitPixels(int x, int y, int width, int height, const uint8_t* colors);
    bool refresh(Y1Epd::Refresh mode = Y1Epd::Refresh::Frame, unsigned fullRefreshPages = 0) {
        return panel_.refresh(mode, fullRefreshPages);
    }

private:
    void dot(int x, int y, int ink);
    Y1Epd& panel_;
    int rotation_ = 0;
    bool inverse_ = false;
    uint8_t* customFont_ = nullptr;
    bool useCustom_ = false;
};
