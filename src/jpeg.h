#pragma once
#include <stdint.h>
// decodes a baseline jpeg into out (0xRRGGBB, w*h pixels, at most max_px). 0 = ok, -1 = can't
int jpeg_decode(const uint8_t* d, int n, uint32_t* out, int max_px, int* w, int* h);
