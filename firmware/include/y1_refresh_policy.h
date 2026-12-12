#pragma once
#include <stdint.h>

namespace y1refresh {
constexpr uint8_t Gc = 0;
constexpr uint8_t Du = 6;
constexpr unsigned DuPasses = 2;
constexpr unsigned SystemUpdatesPerFullRefresh = 20;
enum class Frame { Mono, GrayCanvas, GrayImage, TextAfterImage };
enum class Pixels { FollowFrame, Mono, Gray };

struct ReadingPage {
    bool hasImage = false;
    bool grayImage = false;
    bool followsImage = false;
};

struct ScreenFrame {
    Frame path;
    Pixels pixels;
    bool imageForRefresh;
};

constexpr ScreenFrame screenFrame(bool reading, bool rawImage, ReadingPage page = {}) {
    if (reading && page.followsImage && !page.hasImage)
        return {Frame::TextAfterImage, Pixels::Mono, false};
    const Frame path = rawImage ? Frame::GrayImage :
        reading && page.grayImage ? Frame::GrayCanvas : Frame::Mono;
    return {path, reading && !page.hasImage ? Pixels::Mono : Pixels::Gray, reading && page.grayImage};
}

constexpr bool monoPath(Frame frame) {
    return frame == Frame::Mono || frame == Frame::TextAfterImage;
}

constexpr bool encodeMono(Frame frame, Pixels pixels) {
    return pixels == Pixels::Mono || (pixels == Pixels::FollowFrame && monoPath(frame));
}
constexpr uint32_t InitBusyMs = 500;
constexpr uint32_t PowerBusyMs = 5000;
constexpr uint32_t RefreshBusyMs = 120000;

constexpr bool monoBootstrap(Frame frame, bool hasMonoGc) {
    return frame == Frame::Mono && !hasMonoGc;
}

struct Plan {
    uint8_t waveform;
    unsigned passes;
    bool restartReaderCount;
    bool maySkipSameMono;
};

constexpr Plan plan(bool force, bool pageTurn, unsigned turns, unsigned interval,
                    bool image, Frame frame, bool hasMonoGc) {
    const bool scheduled = pageTurn && interval && turns >= interval - 1;
    // An image transition clears the panel without changing the existing
    // reading schedule. If it coincides with a scheduled GC, one pass does both.
    const bool requestedGc = force || scheduled || frame == Frame::TextAfterImage ||
                             (frame == Frame::GrayCanvas && image);
    const bool bootstrap = monoBootstrap(frame, hasMonoGc);
    const bool gc = requestedGc || bootstrap || frame == Frame::GrayImage;
    return {gc ? Gc : Du, gc ? 1u : DuPasses, force || scheduled,
            frame == Frame::Mono && !requestedGc && hasMonoGc};
}

}
