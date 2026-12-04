#include "y1_epd.h"
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <driver/gpio.h>

namespace {
constexpr uint8_t UpdatesPerFullRefresh = 20;
constexpr uint8_t UnknownPanelState = 0xff;
constexpr uint32_t PanelHoldMs = 650;
RTC_DATA_ATTR uint8_t updatesSinceFull = UnknownPanelState;

// Five columns per glyph; bit 0 is the top pixel.
const char Alphabet[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:-_/";
const uint8_t Glyphs[][5] = {
    {0,0,0,0,0},
    {0x7e,0x11,0x11,0x11,0x7e},{0x7f,0x49,0x49,0x49,0x36},
    {0x3e,0x41,0x41,0x41,0x22},{0x7f,0x41,0x41,0x22,0x1c},
    {0x7f,0x49,0x49,0x49,0x41},{0x7f,0x09,0x09,0x09,0x01},
    {0x3e,0x41,0x49,0x49,0x7a},{0x7f,0x08,0x08,0x08,0x7f},
    {0,0x41,0x7f,0x41,0},{0x20,0x40,0x41,0x3f,0x01},
    {0x7f,0x08,0x14,0x22,0x41},{0x7f,0x40,0x40,0x40,0x40},
    {0x7f,0x02,0x0c,0x02,0x7f},{0x7f,0x04,0x08,0x10,0x7f},
    {0x3e,0x41,0x41,0x41,0x3e},{0x7f,0x09,0x09,0x09,0x06},
    {0x3e,0x41,0x51,0x21,0x5e},{0x7f,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7f,0x01,0x01},
    {0x3f,0x40,0x40,0x40,0x3f},{0x1f,0x20,0x40,0x20,0x1f},
    {0x3f,0x40,0x38,0x40,0x3f},{0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},
    {0x3e,0x51,0x49,0x45,0x3e},{0,0x42,0x7f,0x40,0},
    {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4b,0x31},
    {0x18,0x14,0x12,0x7f,0x10},{0x27,0x45,0x45,0x45,0x39},
    {0x3c,0x4a,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1e},
    {0,0x36,0x36,0,0},{0x08,0x08,0x08,0x08,0x08},
    {0x40,0x40,0x40,0x40,0x40},{0x20,0x10,0x08,0x04,0x02}
};
static_assert(sizeof(Glyphs) / sizeof(Glyphs[0]) == sizeof(Alphabet) - 1,
              "Each character must have a glyph");
}

bool Y1Epd::begin(bool resumeFromSleep) {
    if (!resumeFromSleep) updatesSinceFull = UnknownPanelState;
    if (!frame_) frame_ = static_cast<uint8_t*>(heap_caps_malloc(
        y1hw::GrayFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!frame_) return false;
    if (!displayed_) displayed_ = static_cast<uint8_t*>(heap_caps_malloc(
        y1hw::GrayFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    digitalWrite(y1hw::EpdCs, HIGH);
    digitalWrite(y1hw::EpdReset, HIGH);
    pinMode(y1hw::EpdCs, OUTPUT);
    pinMode(y1hw::EpdDc, OUTPUT);
    pinMode(y1hw::EpdBusy, INPUT_PULLUP);
    spi_.begin(y1hw::EpdSck, -1, y1hw::EpdMosi, -1);
    // Arduino-ESP32 2.x treats MISO=-1 as GPIO13 on FSPI. Restore
    // output mode on the panel reset pin after SPI has attached its pins.
    pinMode(y1hw::EpdReset, OUTPUT);
    digitalWrite(y1hw::EpdReset, HIGH);
    if (!spi_.bus()) return false;
    gpio_set_drive_capability(static_cast<gpio_num_t>(y1hw::EpdSck), GPIO_DRIVE_CAP_0);
    gpio_set_drive_capability(static_cast<gpio_num_t>(y1hw::EpdMosi), GPIO_DRIVE_CAP_2);
    clear();
    return true;
}

void Y1Epd::command(uint8_t value, const uint8_t* data, size_t size) {
    spi_.beginTransaction(SPISettings(y1hw::EpdHz, MSBFIRST, SPI_MODE0));
    digitalWrite(y1hw::EpdDc, LOW);
    digitalWrite(y1hw::EpdCs, LOW);
    spi_.write(value);
    digitalWrite(y1hw::EpdCs, HIGH);
    spi_.endTransaction();
    if (size) {
        startData();
        spi_.writeBytes(data, size);
        endData();
    }
}

void Y1Epd::startData() {
    spi_.beginTransaction(SPISettings(y1hw::EpdHz, MSBFIRST, SPI_MODE0));
    digitalWrite(y1hw::EpdDc, HIGH);
    digitalWrite(y1hw::EpdCs, LOW);
}

void Y1Epd::endData() {
    digitalWrite(y1hw::EpdCs, HIGH);
    spi_.endTransaction();
}

void Y1Epd::reset() {
    digitalWrite(y1hw::EpdReset, LOW);
    delay(10);
    digitalWrite(y1hw::EpdReset, HIGH);
    delay(20);
}

bool Y1Epd::ready(const char* phase, uint32_t timeoutMs, bool expectBusy) {
    uint32_t started = millis();
    if (expectBusy) {
        while (digitalRead(y1hw::EpdBusy)) {
            if (millis() - started >= 100) {
                Serial.printf("EPD: %s did not assert BUSY\n", phase);
                return false;
            }
            delay(1);
        }
    }
    while (!digitalRead(y1hw::EpdBusy)) {
        if (millis() - started >= timeoutMs) {
            Serial.printf("EPD: %s BUSY timeout\n", phase);
            return false;
        }
        delay(1);
    }
    Serial.printf("EPD: %s ready in %lu ms\n", phase,
                  static_cast<unsigned long>(millis() - started));
    return true;
}

bool Y1Epd::initialize(bool directUpdate) {
    // Both stock images initialize V1 DU with waveform ID 6 and GC with ID 0.
    // Use the stock Y1 panel settings for refresh completion and output release.
    static constexpr uint8_t config[][9] = {
        {0x4d,1,0x78}, {0x00,2,0x07,0x29},
        {0x06,7,0x0d,0x12,0x30,0x20,0x19,0x34,0x10},
        {0x01,2,0x07,0x00}, {0x03,3,0x10,0x54,0x44},
        {0x30,1,0x08}, {0x50,1,0x37}, {0xf0,1,0x7d},
        {0x61,4,0x02,0xf8,0x02,0x38},
        {0x65,4,0x00,0x00,0x20,0x00}, {0xe3,1,0x22}, {0xe9,1,0x01}
    };
    reset();
    if (!ready("reset", 1000)) return false;
    if (directUpdate) {
        constexpr uint8_t factoryDu = 0x06;
        command(0x8f, &factoryDu, 1);
    }
    for (const auto& entry : config) command(entry[0], entry + 2, entry[1]);
    return ready("init", 500);
}

bool Y1Epd::powerOff(AfterPowerOff next) {
    if (!powered_) return true;
    const uint8_t zero = 0;
    command(0x02, &zero, 1);
    delay(5);
    powered_ = false;
    if (!ready("power off", 5000)) return false;
    if (next == AfterPowerOff::DeepSleep) {
        // The next physical refresh runs initialize(), which wakes the panel by hardware reset.
        constexpr uint8_t sleepKey = 0xa5;
        command(0x07, &sleepKey, 1);
        Serial.println("EPD: panel deep sleep sent");
    }
    return true;
}

void Y1Epd::idle() {
    if (powered_ && millis() - refreshedAt_ >= PanelHoldMs && !powerOff(AfterPowerOff::DeepSleep)) {
        displayedValid_ = false;
        updatesSinceFull = UnknownPanelState;
    }
}

void Y1Epd::clear(uint8_t color) {
    if (frame_) memset(frame_, (color & 3) * 0x55, y1hw::GrayFrameBytes);
}

bool Y1Epd::load(const uint8_t* pixels, size_t size) {
    if (!frame_ || size != y1hw::GrayFrameBytes) return false;
    memcpy(frame_, pixels, size);
    return true;
}

void Y1Epd::pixel(int x, int y, uint8_t color) {
    if (!frame_ || x < 0 || y < 0 || x >= y1hw::Width || y >= y1hw::Height) return;
    int shift = 6 - 2 * (x & 3);
    uint8_t& byte = frame_[y * y1hw::GrayRowBytes + x / 4];
    byte = (byte & ~(3 << shift)) | ((color & 3) << shift);
}

uint8_t Y1Epd::readPixel(int x, int y) const {
    return (frame_[y * y1hw::GrayRowBytes + x / 4] >> (6 - 2 * (x & 3))) & 3;
}

void Y1Epd::rect(int x, int y, int w, int h, uint8_t color) {
    for (int row = y; row < y + h; ++row)
        for (int col = x; col < x + w; ++col) pixel(col, row, color);
}

void Y1Epd::text(int x, int y, const char* text, int scale) {
    int startX = x;
    while (*text) {
        char ch = *text++;
        if (ch == '\n') { x = startX; y += 9 * scale; continue; }
        const char* match = strchr(Alphabet, ch);
        if (match) {
            const uint8_t* glyph = Glyphs[match - Alphabet];
            for (int col = 0; col < 5; ++col)
                for (int row = 0; row < 7; ++row)
                    if (glyph[col] & (1 << row))
                        rect(x + col * scale, y + row * scale, scale, scale);
        }
        x += 6 * scale;
    }
}

bool Y1Epd::refresh(Refresh mode, unsigned fullRefreshPages) {
    if (!frame_ || !spi_.bus()) return false;
    const bool turnedPage = mode == Refresh::ReaderTurn;
    const bool reading = turnedPage || mode == Refresh::ReaderRedraw;
    if (turnedPage && readerTurnsSinceFull_ + 1 >= fullRefreshPages) mode = Refresh::Full;
    unsigned changedPixels = 0;
    if (displayedValid_) {
        for (int i = 0; i < y1hw::GrayFrameBytes; ++i) {
            const unsigned diff = frame_[i] ^ displayed_[i];
            changedPixels += __builtin_popcount((diff | (diff >> 1)) & 0x55);
        }
        if (!changedPixels && mode != Refresh::Full) {
            if (turnedPage) ++readerTurnsSinceFull_;
            return true;
        }
    } else if (mode != Refresh::WakeNotice) {
        // Ordinary updates need a previous PSRAM frame to detect unchanged pixels.
        mode = Refresh::Full;
    }
    // The final lock screen uses GC, so the transient notice can defer the
    // scheduled full refresh. An unknown panel state still needs GC recovery.
    if (updatesSinceFull == UnknownPanelState ||
        (!reading && mode != Refresh::LockNotice && updatesSinceFull + 1 >= UpdatesPerFullRefresh))
        mode = Refresh::Full;
    const bool directUpdate = mode != Refresh::Full;
    // Only DU stays powered between draws. Changing to GC requires a reset.
    const bool reuse = directUpdate && powered_;
    if (!reuse) {
        if (!powerOff(AfterPowerOff::Standby) || !initialize(directUpdate)) {
            updatesSinceFull = UnknownPanelState;
            displayedValid_ = false;
            return false;
        }
    }
    command(0x10);
    startData();
    uint8_t row[y1hw::ControllerRowBytes];
    for (int nativeY = 0; nativeY < y1hw::ControllerHeight; ++nativeY) {
        const int x = y1hw::Width - 1 - nativeY;
        const int shift = 6 - 2 * (x & 3);
        for (int byte = 0; byte < y1hw::ControllerRowBytes; ++byte) {
            uint8_t packed = 0;
            for (int px = 0; px < 4; ++px) {
                const int y = byte * 4 + px;
                uint8_t code = 1;
                if (y < y1hw::Height) {
                    const int index = y * y1hw::GrayRowBytes + x / 4;
                    code = (frame_[index] >> shift) & 3;
                }
                packed = (packed << 2) | code;
            }
            row[byte] = packed;
        }
        spi_.writeBytes(row, sizeof(row));
        if ((nativeY & 7) == 7) yield();
    }
    endData();
    bool refreshed = true;
    if (!powered_) {
        command(0x04);
        powered_ = true;
        refreshed = ready("power on", 5000, true);
    }
    const uint8_t zero = 0;
    const unsigned passes = directUpdate ? 2 : 1;
    for (unsigned pass = 0; refreshed && pass < passes; ++pass) {
        command(0x12, &zero, 1);
        refreshed = ready(directUpdate ? "DU refresh" : "full refresh", 5000, true);
    }
    const bool keptPowered = directUpdate && refreshed && mode != Refresh::LockNotice;
    if (keptPowered) refreshedAt_ = millis();
    const auto next = refreshed ? AfterPowerOff::DeepSleep : AfterPowerOff::Standby;
    const bool success = (keptPowered || powerOff(next)) && refreshed;
    displayedValid_ = success && displayed_;
    if (displayedValid_) memcpy(displayed_, frame_, y1hw::GrayFrameBytes);
    if (!success) {
        updatesSinceFull = UnknownPanelState;
        return mode != Refresh::Full && refresh(Refresh::Full);
    }
    if (mode == Refresh::Full) {
        updatesSinceFull = 0;
        readerTurnsSinceFull_ = 0;
    } else {
        if (updatesSinceFull < UnknownPanelState - 1) ++updatesSinceFull;
        if (turnedPage) ++readerTurnsSinceFull_;
    }
    Serial.printf("EPD: %s, changed pixels=%u, updates since full=%u, reused power=%u\n",
                  directUpdate ? "DU V1" : "GC full",
                  changedPixels, unsigned(updatesSinceFull), unsigned(reuse));
    return true;
}

