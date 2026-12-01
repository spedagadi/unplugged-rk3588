#pragma once

#include <stddef.h>
#include <string.h>

struct info_rect { int x, y, w, h; };

static inline struct info_rect info_bitmap_bounds(const unsigned char *p,
                                                   int w, int h, int stride)
{
    struct info_rect r = {w, h, 0, 0};
    int right = -1, bottom = -1;
    for (int y = 0; y < h; ++y) {
        const unsigned char *row = p + (size_t)y * stride;
        for (int x = 0; x < w; ++x) {
            if (!row[x * 4 + 3]) continue;
            if (x < r.x) r.x = x;
            if (y < r.y) r.y = y;
            if (x > right) right = x;
            bottom = y;
        }
    }
    if (right >= 0) { r.w = right - r.x + 1; r.h = bottom - r.y + 1; }
    return r;
}

static inline struct info_rect info_bitmap_damage(const unsigned char *old,
                                                   const unsigned char *next,
                                                   int w, int h, int stride)
{
    struct info_rect r = {w, h, 0, 0};
    int right = -1, bottom = -1;
    for (int y = 0; y < h; ++y) {
        const unsigned char *a = old + (size_t)y * stride;
        const unsigned char *b = next + (size_t)y * stride;
        if (!memcmp(a, b, (size_t)w * 4)) continue;
        for (int x = 0; x < w; ++x) {
            if (!memcmp(a + x * 4, b + x * 4, 4)) continue;
            if (x < r.x) r.x = x;
            if (y < r.y) r.y = y;
            if (x > right) right = x;
            bottom = y;
        }
    }
    if (right >= 0) { r.w = right - r.x + 1; r.h = bottom - r.y + 1; }
    return r;
}
