#pragma once
#include <Arduino.h>

// The Y1 framebuffer stays owned by the panel.
namespace buildscratch {
inline uint8_t* claim(size_t) { return nullptr; }
inline void release(uint8_t*) {}
}
