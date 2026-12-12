#include "y1_luma.h"
using namespace y1luma;
static_assert(mono(146) == 0 && mono(147) == 1);
static_assert(gray(95) == 0 && gray(96) == 2);
static_assert(gray(146) == 2 && gray(147) == 3);
static_assert(gray(214) == 3 && gray(215) == 1);
static_assert(gray(palette[0]) == 0 && gray(palette[1]) == 1 &&
              gray(palette[2]) == 2 && gray(palette[3]) == 3);
static_assert(blend(176, 74, 0) == 176 && blend(176, 74, 255) == 74);
static_assert(mono(blend(255, 74, 128)) == 1 && gray(blend(255, 74, 128)) == 3);
static_assert(mono(blend(255, 74, 160)) == 0 && gray(blend(255, 74, 160)) == 2);
static_assert(mono(blend(74, 255, 128)) == 1);
int main() {}
