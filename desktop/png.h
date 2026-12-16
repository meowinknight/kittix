#pragma once
#include <stdint.h>
// decodes a png into out (0xRRGGBB, w*h pixels). room = bytes available at out: the pixels plus
// scratch space for the decompressed rows. 0 = ok, -1 = can't
int png_decode(const uint8_t* d, int n, uint32_t* out, int room, int* w, int* h);
