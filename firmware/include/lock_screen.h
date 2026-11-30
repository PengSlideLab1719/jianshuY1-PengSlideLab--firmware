#pragma once

#include "screen.h"

namespace lockui {
constexpr int HintWidth = 31;

inline void defaultImage(Screen& screen) {
    screen.centered(screen.width() / 2, screen.height() / 2 - 22, "已锁屏", 44, 0, true);
}

// Draw a filled disk with four gray levels at its edge, independent of the selected font.
inline void blackDot(Screen& screen, int cx, int cy, int radius) {
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const int distance = dx * dx + dy * dy - radius * radius;
            if (distance <= -radius) screen.point(cx + dx, cy + dy, 0);
            else if (distance <= 0) screen.point(cx + dx, cy + dy, 2);
            else if (distance < radius) screen.point(cx + dx, cy + dy, 3);
        }
    }
}

inline void hints(Screen& screen, bool temporary, bool immersive) {
    if (immersive) return;
    const int left = screen.width() - HintWidth;
    const int cx = left + HintWidth / 2;
    const int height = screen.height();
    screen.box(left, 0, HintWidth, height, 1);
    screen.centered(cx, 123, "▲", 20, 0, true);
    if (temporary) blackDot(screen, cx, height / 3 + 8, 9);
    const char* cursor = temporary ? "按电源键后按﹁▲﹂解锁并保留便签，﹁●﹂解锁并删除便签"
                                   : "按电源键后按﹁▲﹂以解锁";
    const int size = temporary ? 16 : 18;
    const int step = temporary ? 17 : 20;
    int glyphCount = 0;
    for (const char* next = cursor; *next; ++glyphCount) utf8Next(next);
    int y = height - 4 - size - (glyphCount - 1) * step;
    while (*cursor) {
        const auto ch = utf8Next(cursor);
        if (ch == 0x25cf) blackDot(screen, cx, y + size / 2, size / 2 - 1);
        else screen.glyph(cx - screen.advance(ch, size) / 2, y, ch, size);
        y += step;
    }
}
}
