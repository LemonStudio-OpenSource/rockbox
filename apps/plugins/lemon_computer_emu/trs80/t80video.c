#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "t80core.h"
#include "t80video.h"
#include "t80font.h"

/* ============================================================
   TRS-80 Model I video renderer.
   The display is 64 columns x 16 rows of 5x7 characters, stored at
   $3C00-$3FFF (each row is 64 bytes).  We render into a 320x192
   framebuffer at exactly 320/64 = 5 px per column and 192/16 = 12 px
   per row, then the UI blits it with lcd_bitmap_part (same as apple2).
   ============================================================ */

uint16_t* t80_fb = NULL;

#define T80_COLS 64
#define T80_ROWS 16
#define T80_VIDEO_BASE 0x3C00

#define COLOR_PHOSPHOR 0x0FEF  /* light green, same family as apple2 */

void t80_video_init(uint16_t* fb) {
    t80_fb = fb;
    if (t80_fb)
        memset(t80_fb, 0, (size_t)T80_FB_W * T80_FB_H * sizeof(uint16_t));
}

static void t80_draw_char(int col, int row, uint8_t ch, uint16_t color) {
    int x = col * 5;
    int y = row * 12;
    /* Model I has a six-bit character generator: 00-1F and 40-5F
       both select @.._. Bit 7 selects six semigraphics blocks. */
    if (!(ch & 0x80)) {
        ch &= 0x3F;
        if (ch < 0x20) ch += 0x40;
    }
    /* UI keeps eight scanlines: fit all three graphics bands there. */
    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 5; c++) {
            bool ink;
            if (ch & 0x80)
                ink = (ch & (1 << ((r * 3 / 8) * 2 + (c >= 2)))) != 0;
            else
                ink = (t80font7[ch - 0x20][r] & (0x10 >> c)) != 0;
            if (ink)
                t80_fb[(y + r) * T80_FB_W + x + c] = color;
        }
    }
}

void t80_render_video(void) {
    int row, col;
    if (!t80_fb) return;
    memset(t80_fb, 0, (size_t)T80_FB_W * T80_FB_H * sizeof(uint16_t));
    for (row = 0; row < T80_ROWS; row++) {
        for (col = 0; col < T80_COLS; col++) {
            uint8_t b = le_ram[T80_VIDEO_BASE + row * T80_COLS + col];
            t80_draw_char(col, row, b, COLOR_PHOSPHOR);
        }
    }
}
