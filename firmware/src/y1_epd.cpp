#include "y1_epd.h"
#include "y1_luma.h"
#include <esp_heap_caps.h>
#include <driver/gpio.h>

namespace {
constexpr uint32_t PanelHoldMs = 650;
constexpr uint32_t LockSettleMs = 20;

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

bool Y1Epd::begin() {
    if (!frame_) frame_ = static_cast<uint8_t*>(heap_caps_malloc(
        y1hw::LumaFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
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
    powered_ = initialized_ = hasMonoGc_ = displayedValid_ = false;
    readerTurnsSinceFull_ = systemUpdatesSinceFull_ = 0;
    reset();
    return ready("boot reset", 1000);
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
    delay(10);
    delay(10);
}

bool Y1Epd::ready(const char* phase, uint32_t timeoutMs, bool expectBusy) {
    const uint32_t started = millis();
    if (expectBusy) {
        while (digitalRead(y1hw::EpdBusy) == HIGH) {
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

#ifdef Y1_LOCK_TRACE
bool Y1Epd::traceBusy(const char* phase, uint32_t timeoutMs) {
    const uint32_t started = micros();
    const int initial = digitalRead(y1hw::EpdBusy);
    int level = initial;
    // Preserve the first sample that the normal waiter would have used, then
    // check whether BUSY actually asserts shortly after an initial HIGH.
    while (level == HIGH && uint32_t(micros() - started) < 50000) {
        delayMicroseconds(25);
        level = digitalRead(y1hw::EpdBusy);
    }
    if (level == HIGH) {
        Serial.printf("LOCK TRACE %s: first=%d; no BUSY-low seen in 50 ms\n", phase, initial);
        return true;
    }
    const uint32_t fell = micros() - started;
    while (digitalRead(y1hw::EpdBusy) == LOW && uint32_t(micros() - started) < timeoutMs * 1000u) delay(1);
    const bool done = digitalRead(y1hw::EpdBusy) == HIGH;
    const uint32_t elapsed = micros() - started;
    Serial.printf("LOCK TRACE %s: first=%d low_at=%lu us %s_at=%lu us\n", phase, initial,
                  static_cast<unsigned long>(fell), done ? "high" : "timeout",
                  static_cast<unsigned long>(elapsed));
    return done;
}

void Y1Epd::logLockSleep() {
    if (!lockTrace_) return;
    lockTrace_ = false;
    Serial.printf("LOCK TRACE C: entering MCU deep sleep at %lu ms, BUSY=%d\n",
                  millis(), digitalRead(y1hw::EpdBusy));
}
#endif

void Y1Epd::initialize(uint8_t waveform) {
    // Factory 1.0.11: reset, select a nonzero waveform, then initialize.
    static constexpr uint8_t config[][9] = {
        {0x4d,1,0x78}, {0x00,2,0x07,0x29},
        {0x06,7,0x0d,0x12,0x30,0x20,0x19,0x34,0x10},
        {0x01,2,0x07,0x00}, {0x03,3,0x10,0x54,0x44},
        {0x30,1,0x08}, {0x50,1,0x37}, {0xf0,1,0x7d},
        {0x61,4,0x02,0xf8,0x02,0x38},
        {0x65,4,0x00,0x00,0x20,0x00}, {0xe3,1,0x22}, {0xe9,1,0x01}
    };
    reset();
    if (waveform) command(0x8f, &waveform, 1);
    for (const auto& entry : config) command(entry[0], entry + 2, entry[1]);
    waveform_ = waveform;
    initialized_ = true;
    // Factory waits here, but the result of this wait doesn't gate frame upload.
    ready("init", y1refresh::InitBusyMs);
}

bool Y1Epd::powerOff(bool sleepPanel, bool lockFrame) {
    if (!powered_) return true;
    const uint8_t zero = 0;
    command(0x02, &zero, 1);
    powered_ = false;
#ifdef Y1_LOCK_TRACE
    if (lockTrace_) return traceBusy("POF", y1refresh::PowerBusyMs);
#endif
    // Lock waits for the actual BUSY cycle, including a delayed falling edge.
    if (sunlightMode_ && !lockFrame) delay(5);
    if (!ready("power off", y1refresh::PowerBusyMs, lockFrame)) {
        initialized_ = displayedValid_ = false;
        return false;
    }
    if (sleepPanel) {
        constexpr uint8_t sleepKey = 0xa5;
        command(0x07, &sleepKey, 1);
        initialized_ = false;
        Serial.printf("EPD: panel deep sleep sent\n");
    }
    return true;
}

void Y1Epd::setSunlightMode(bool enabled) {
    if (enabled && !sunlightMode_) refreshedAt_ = millis();
    sunlightMode_ = enabled;
}

bool Y1Epd::powerDown() { return powerOff(sunlightMode_); }

void Y1Epd::idle() {
    if (sunlightMode_ && powered_ && millis() - refreshedAt_ >= PanelHoldMs) powerDown();
}

void Y1Epd::clear(uint8_t color) {
    if (frame_) memset(frame_, y1luma::palette[color & 3], y1hw::LumaFrameBytes);
}

bool Y1Epd::load(const uint8_t* pixels, size_t size) {
    if (!frame_ || size != y1hw::GrayFrameBytes) return false;
    // System images and the existing transfer/cache format stay packed 2bpp.
    for (size_t i = 0; i < size; ++i) {
        const uint8_t packed = pixels[i];
        auto* dst = frame_ + i * 4;
        for (int j = 0; j < 4; ++j) dst[j] = y1luma::palette[(packed >> (6 - j * 2)) & 3];
    }
    return true;
}

void Y1Epd::pixel(int x, int y, uint8_t color, uint8_t coverage) {
    if (!frame_ || x < 0 || y < 0 || x >= y1hw::Width || y >= y1hw::Height) return;
    uint8_t& point = frame_[y * y1hw::Width + x];
    const uint8_t ink = y1luma::palette[color & 3];
    point = coverage == 255 ? ink : y1luma::blend(point, ink, coverage);
}

uint8_t Y1Epd::readPixel(int x, int y) const {
    if (!frame_ || x < 0 || y < 0 || x >= y1hw::Width || y >= y1hw::Height) return 1;
    return y1luma::gray(frame_[y * y1hw::Width + x]);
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

void Y1Epd::writeFrame(bool mono, bool white) {
    command(0x10);
    startData();
    constexpr int RowsPerStrip = 8;
    uint8_t strip[RowsPerStrip * y1hw::ControllerRowBytes];
    static_assert(y1hw::ControllerHeight % RowsPerStrip == 0, "Y1 bands are eight rows");
    if (white) {
        memset(strip, 0x55, sizeof(strip));
        for (int band = 0; band < y1hw::ControllerHeight; band += RowsPerStrip) {
            spi_.writeBytes(strip, sizeof(strip));
            yield();
        }
        endData();
        return;
    }
    // Pack adjacent source columns together to avoid repeatedly striding PSRAM.
    for (int band = 0; band < y1hw::ControllerHeight; band += RowsPerStrip) {
        const int right = y1hw::Width - 1 - band;
        for (int byte = 0; byte < y1hw::ControllerRowBytes; ++byte) {
            const int y = byte * 4;
            const auto* src = frame_ + y * y1hw::Width + right;
            for (int row = 0; row < RowsPerStrip; ++row) {
                uint8_t packed = 0;
                for (int px = 0; px < 4; ++px) {
                    // White padding: logical 758 columns, controller 760.
                    const uint8_t luma = y + px < y1hw::Height ? src[px * y1hw::Width - row] : y1luma::white;
                    packed = (packed << 2) | (mono ? y1luma::mono(luma) : y1luma::gray(luma));
                }
                strip[row * y1hw::ControllerRowBytes + byte] = packed;
            }
        }
        spi_.writeBytes(strip, sizeof(strip));
        yield();
    }
    endData();
}

bool Y1Epd::refresh(Refresh mode, unsigned fullRefreshPages, Frame format, bool readerImage, Pixels pixels) {
    if (!frame_ || !spi_.bus()) return false;
    const bool reading = isReading(mode);
    const bool turnedPage = mode == Refresh::ReaderTurn;
    const bool systemUpdate = mode == Refresh::Frame;
    const bool lockFrame = mode == Refresh::LockFull;
    const bool standby = mode == Refresh::StandbyFull || lockFrame;
    const bool requestedFull = mode == Refresh::Full || mode == Refresh::ReaderFull || standby;
    const bool monoPath = y1refresh::monoPath(format);
    const bool mono = y1refresh::encodeMono(format, pixels);
    const auto packDisplayed = [mono](const uint8_t* p) {
        return mono ? y1luma::monoGroup(p) : y1luma::grayGroup(p);
    };
    const bool rawImage = format == Frame::GrayImage && !standby;
    auto plan = y1refresh::plan(requestedFull, turnedPage, readerTurnsSinceFull_,
                               fullRefreshPages, readerImage, format, hasMonoGc_);
    // Skip an identical redraw on the normal frame path. Compare the actual
    // output shades so a gray-only UI change is not lost.
    if (plan.maySkipSameMono && displayedValid_ && (initialized_ || sunlightMode_)) {
        int i = 0;
        while (i < y1hw::GrayFrameBytes && packDisplayed(frame_ + i * 4) == displayed_[i]) ++i;
        if (i == y1hw::GrayFrameBytes) {
            if (turnedPage) ++readerTurnsSinceFull_;
            return true;
        }
    }
    // Count only real system updates. An identical redraw must not spend the
    // periodic full refresh, and a lock notice leaves it to the final lock screen.
    if (systemUpdate && plan.waveform != y1refresh::Gc &&
        systemUpdatesSinceFull_ + 1 >= y1refresh::SystemUpdatesPerFullRefresh) {
        plan = y1refresh::plan(true, false, 0, 0, readerImage, format, hasMonoGc_);
    }
    const bool full = plan.waveform == y1refresh::Gc;
    const bool whiteBefore = full && (standby || reading);
    const bool fastAfterWhite = full && reading;
    const uint8_t targetWaveform = fastAfterWhite ? y1refresh::Du : plan.waveform;
    const unsigned targetPasses = fastAfterWhite ? y1refresh::DuPasses : plan.passes;
    const bool reuse = !whiteBefore && !rawImage && initialized_ && powered_ && waveform_ == targetWaveform;
    if (!monoPath) displayedValid_ = false;
    const auto wait = [&](const char* phase, uint32_t timeoutMs, bool expectBusy = false) {
#ifdef Y1_LOCK_TRACE
        if (standby && lockTrace_) return traceBusy(phase, timeoutMs);
#endif
        return ready(phase, timeoutMs, expectBusy && (lockFrame || sunlightMode_));
    };
    const auto push = [&](uint8_t waveform, unsigned passes, bool white, bool resetDirect) {
        if (!initialized_ || !powered_ || waveform_ != waveform || resetDirect) {
            // Keep the original direct reset for the independent packed-gray entry.
            if (resetDirect) powered_ = false;
            else if (!powerOff(false)) return false;
            initialize(waveform);
        }
        writeFrame(mono, white);
        if (!powered_) {
            command(0x04);
            powered_ = true;
            if (!wait("power on", y1refresh::PowerBusyMs, true)) return false;
        }
        const uint8_t zero = 0;
        for (unsigned pass = 0; pass < passes; ++pass) {
            command(0x12, &zero, 1);
            const char* phase = white ? "white GC" : (waveform == y1refresh::Gc ? "GC" : "DU");
            if (!wait(phase, y1refresh::RefreshBusyMs, true)) return false;
        }
        return true;
    };

    // Start both lock triggers with HV off. A sleeping panel is already off;
    // don't send it another POF. The next push must reset and initialize it.
    if (lockFrame) {
        if (!powerOff(false, true)) return false;
        delay(LockSettleMs);
        Serial.printf("EPD: lock power settled %lu ms\n", static_cast<unsigned long>(LockSettleMs));
    }
    // Keep power between the two lock frames. Only raw images bypass POF.
    if ((whiteBefore && !push(y1refresh::Gc, plan.passes, true, rawImage)) ||
        !push(targetWaveform, targetPasses, false, rawImage && !whiteBefore)) {
        powerOff(false);
        displayedValid_ = initialized_ = false;
        return false;
    }
    // Standard mode keeps the controller active across normal UI and reader frames.
    // Sunlight mode sleeps after full updates and after a short burst of fast turns.
    const bool keepPowered = sunlightMode_ ? !full && mode != Refresh::LockNotice
                                           : !standby && !rawImage;
#ifdef Y1_LOCK_TRACE
    if (standby && lockTrace_) {
        constexpr unsigned ObserveMs = 6000;
        const int blue = y1hw::StatusLeds[2];
        digitalWrite(y1hw::StatusLedGreen, LOW);
        Serial.printf("LOCK TRACE A: target refresh returned at %lu ms; holding panel power\n", millis());
        delay(ObserveMs);
        digitalWrite(y1hw::StatusLedGreen, HIGH);
        digitalWrite(blue, LOW);
        Serial.printf("LOCK TRACE B: sending final POF at %lu ms\n", millis());
        const bool off = powerOff(false); // Observe POF alone in the separate diagnostic build.
        Serial.printf("LOCK TRACE B: POF wait %s at %lu ms; MCU still awake\n", off ? "returned" : "timed out", millis());
        delay(ObserveMs);
    } else
#endif
    if (keepPowered) {
        if (sunlightMode_) refreshedAt_ = millis();
    } else if (!powerOff(sunlightMode_, lockFrame)) return false;
    if (monoPath && full) hasMonoGc_ = true;
    displayedValid_ = monoPath && displayed_;
    if (displayedValid_) {
        for (int i = 0; i < y1hw::GrayFrameBytes; ++i) displayed_[i] = packDisplayed(frame_ + i * 4);
    }
    if (full) systemUpdatesSinceFull_ = 0;
    else if (systemUpdate) ++systemUpdatesSinceFull_;
    if (reading) {
        if (plan.restartReaderCount) readerTurnsSinceFull_ = 0;
        else if (turnedPage) ++readerTurnsSinceFull_;
    }
    Serial.printf("EPD: %s%s x%u, %s, reused=%u, powered=%u\n",
                  whiteBefore ? "white GC + " : "",
                  targetWaveform == y1refresh::Gc ? "GC" : "DU V1", targetPasses,
                  mono ? "mono" : (rawImage ? "gray image" : "gray canvas"),
                  unsigned(reuse), unsigned(powered_));
    return true;
}
