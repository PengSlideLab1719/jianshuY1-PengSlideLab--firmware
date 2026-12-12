#include "y1_refresh_policy.h"
using namespace y1refresh;

static_assert(plan(false, false, 0, 20, false, Frame::Mono, false).waveform == Gc);
static_assert(plan(true, false, 0, 20, false, Frame::Mono, true).passes == 1);
static_assert(plan(false, true, 18, 20, false, Frame::Mono, true).waveform == Du);
static_assert(plan(false, true, 18, 20, false, Frame::Mono, true).passes == 2);
static_assert(plan(false, true, 19, 20, false, Frame::Mono, true).restartReaderCount);
static_assert(!plan(false, true, 19, 20, false, Frame::Mono, true).maySkipSameMono);
static_assert(plan(false, false, 19, 20, false, Frame::Mono, true).maySkipSameMono);
static_assert(plan(false, true, 2, 20, true, Frame::GrayCanvas, true).waveform == Gc);
static_assert(!plan(false, true, 2, 20, true, Frame::GrayCanvas, true).restartReaderCount);
static_assert(plan(false, true, 3, 20, false, Frame::GrayCanvas, false).waveform == Du);
static_assert(plan(false, false, 3, 20, false, Frame::GrayImage, true).waveform == Gc);
constexpr auto afterImage = screenFrame(true, false, {false, false, true});
static_assert(afterImage.path == Frame::TextAfterImage && encodeMono(afterImage.path, afterImage.pixels));
static_assert(plan(false, true, 2, 20, false, afterImage.path, true).passes == 1);
static_assert(!plan(false, true, 2, 20, false, afterImage.path, true).restartReaderCount);
static_assert(plan(false, true, 19, 20, false, afterImage.path, true).restartReaderCount);
int main() {}
