#pragma once
#include <Arduino.h>
#include <SPI.h>
#include "y1_board.h"
#include "y1_refresh_policy.h"

class Y1Epd {
public:
    enum class Refresh { Frame, Full, ReaderTurn, ReaderRedraw, ReaderFull, LockNotice, StandbyFull, LockFull };
    using Frame = y1refresh::Frame;
    using Pixels = y1refresh::Pixels;
    static constexpr bool isReading(Refresh mode) {
        return mode == Refresh::ReaderTurn || mode == Refresh::ReaderRedraw || mode == Refresh::ReaderFull;
    }
    bool begin();
    void clear(uint8_t color = 1);
    bool load(const uint8_t* pixels, size_t size);
    void pixel(int x, int y, uint8_t color, uint8_t coverage = 255);
    uint8_t readPixel(int x, int y) const;
    void rect(int x, int y, int w, int h, uint8_t color = 0);
    void text(int x, int y, const char* text, int scale = 3);
    bool refresh(Refresh mode = Refresh::Frame, unsigned fullRefreshPages = 0,
                 Frame format = Frame::Mono, bool readerImage = false,
                 Pixels pixels = Pixels::FollowFrame);
    void setSunlightMode(bool enabled);
    bool powerDown();
    void idle();
#ifdef Y1_LOCK_TRACE
    void armLockTrace() { lockTrace_ = true; }
    void logLockSleep();
#endif

private:
    SPIClass spi_{FSPI};
    uint8_t* frame_ = nullptr;
    uint8_t* displayed_ = nullptr;
    bool displayedValid_ = false;
    bool powered_ = false;
    bool sunlightMode_ = false;
    bool initialized_ = false;
    bool hasMonoGc_ = false;
    uint8_t waveform_ = 0;
    uint32_t refreshedAt_ = 0;
    unsigned readerTurnsSinceFull_ = 0;
    unsigned systemUpdatesSinceFull_ = 0;
    void command(uint8_t value, const uint8_t* data = nullptr, size_t size = 0);
    void writeFrame(bool mono, bool white = false);
    void startData();
    void endData();
    void reset();
    bool ready(const char* phase, uint32_t timeoutMs, bool expectBusy = false);
    bool powerOff(bool sleepPanel, bool lockFrame = false);
#ifdef Y1_LOCK_TRACE
    bool lockTrace_ = false;
    bool traceBusy(const char* phase, uint32_t timeoutMs);
#endif
    void initialize(uint8_t waveform);
};

