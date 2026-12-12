#pragma once
#include <stdint.h>

namespace y1luma {
// Y1 stock palette in controller code order, not brightness order.
constexpr uint8_t palette[] = {74, 255, 118, 176};
constexpr uint8_t white = palette[1];

constexpr uint8_t mono(uint8_t luma) { return luma <= 146 ? 0 : 1; }
constexpr uint8_t gray(uint8_t luma) {
    return luma <= 95 ? 0 : luma <= 146 ? 2 : luma <= 214 ? 3 : 1;
}

constexpr uint8_t blend(uint8_t paper, uint8_t ink, uint8_t coverage) {
    return (paper * (255u - coverage) + ink * coverage + 127u) / 255u;
}

constexpr uint8_t monoGroup(const uint8_t* p) {
    return (mono(p[0]) << 6) | (mono(p[1]) << 4) | (mono(p[2]) << 2) | mono(p[3]);
}

constexpr uint8_t grayGroup(const uint8_t* p) {
    return (gray(p[0]) << 6) | (gray(p[1]) << 4) | (gray(p[2]) << 2) | gray(p[3]);
}
}
