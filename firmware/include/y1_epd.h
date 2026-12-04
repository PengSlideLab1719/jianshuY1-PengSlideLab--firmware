#pragma once
#include <Arduino.h>
#include <SPI.h>
#include "y1_board.h"

class Y1Epd {
public:
    enum class Refresh { Frame, Full, LockNotice, WakeNotice, ReaderTurn, ReaderRedraw };
    bool begin(bool resumeFromSleep = false);
    void clear(uint8_t color = 1);
    bool load(const uint8_t* pixels, size_t size);
    void pixel(int x, int y, uint8_t color);
    uint8_t readPixel(int x, int y) const;
    void rect(int x, int y, int w, int h, uint8_t color = 0);
    void text(int x, int y, const char* text, int scale = 3);
    bool refresh(Refresh mode = Refresh::Frame, unsigned fullRefreshPages = 0);
    void idle();

private:
    SPIClass spi_{FSPI};
    uint8_t* frame_ = nullptr;
    uint8_t* displayed_ = nullptr;
    bool displayedValid_ = false;
    bool powered_ = false;
    uint32_t refreshedAt_ = 0;
    unsigned readerTurnsSinceFull_ = 0;
    void command(uint8_t value, const uint8_t* data = nullptr, size_t size = 0);
    void startData();
    void endData();
    void reset();
    bool ready(const char* phase, uint32_t timeoutMs, bool expectBusy = false);
    bool initialize(bool directUpdate);
    enum class AfterPowerOff { Standby, DeepSleep };
    bool powerOff(AfterPowerOff next);
};

