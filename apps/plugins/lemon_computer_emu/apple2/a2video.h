#ifndef A2VIDEO_H
#define A2VIDEO_H
#include <stdint.h>
#include "a2core.h"

/* framebuffer: le_fb[] from core/mempool.h, shared with the TRS-80
   renderer (the array itself is defined in core/mempool.c) */
#define A2_FB_W LE_FB_W
#define A2_FB_H LE_FB_H

/* Apple II+ character ROM: 64 glyphs repeated across video attributes. */
static inline unsigned char a2_text_char(uint8_t value) {
    unsigned char ch = value & 0x3f;
    return ch < 0x20 ? ch + 0x40 : ch;
}

void a2_render_video(void);

#endif
