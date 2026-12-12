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
    bool image(const uint8_t* pixels, size_t size, bool grayscale = true);
    void readPortraitPixels(int x, int y, int width, int height, uint8_t* colors) const;
    void drawPortraitPixels(int x, int y, int width, int height, const uint8_t* colors);
    bool refreshLockFrame() {
        constexpr auto mode = Y1Epd::Refresh::LockFull;
        if (panel_.refresh(mode, 0, Y1Epd::Frame::GrayImage, false, Y1Epd::Pixels::Gray)) return true;
        return panel_.refresh(mode, 0, Y1Epd::Frame::Mono);
    }

    bool refresh(Y1Epd::Refresh mode = Y1Epd::Refresh::Frame, unsigned fullRefreshPages = 0,
                 y1refresh::ReadingPage page = {}) {
        using Frame = Y1Epd::Frame;
        const auto frame = y1refresh::screenFrame(Y1Epd::isReading(mode), rawImage_, page);
        if (panel_.refresh(mode, fullRefreshPages, frame.path, frame.imageForRefresh, frame.pixels)) return true;
        if (mode == Y1Epd::Refresh::StandbyFull) {
            return panel_.refresh(mode, fullRefreshPages, Frame::Mono);
        }
        // Preserve a pending scheduled/forced refresh if the gray send fails.
        if (frame.path == Frame::GrayCanvas || (frame.path == Frame::GrayImage && mode == Y1Epd::Refresh::Full)) {
            return panel_.refresh(mode, fullRefreshPages, Frame::Mono);
        }
        return false;
    }

private:
    void dot(int x, int y, int ink, uint8_t coverage = 255);
    Y1Epd& panel_;
    int rotation_ = 0;
    bool inverse_ = false;
    bool rawImage_ = false;
    uint8_t* customFont_ = nullptr;
    bool useCustom_ = false;
};
