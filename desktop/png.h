#pragma once
#include <stdint.h>
// decodes a png into out (0xRRGGBB, w*h pixels). room = bytes available at out: the pixels plus
// scratch space for the decompressed rows. 0 = ok, -1 = can't
int png_decode(const uint8_t* d, int n, uint32_t* out, int room, int* w, int* h);
// w*h pixels, each row stride pixels after the last, as a png into out. its size, or 0 = no room.
// room for (w*3+1)*h*5/4+1000 bytes is always enough; the first rows are kept in tmp, (w*3+1)*h bytes
int png_encode(const uint32_t* px, int stride, int w, int h, uint8_t* tmp, uint8_t* out, int room);
