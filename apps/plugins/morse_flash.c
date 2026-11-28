/***************************************************************************
 * Morse Flash - encode, transmit and practise Morse code on Rockbox.
 * ENCODE  : arrows move over the picker, SELECT inserts, CANCEL deletes,
 *           EXIT returns to the menu.
 * TRANSMIT: LEFT/RIGHT changes the unit length (60/90/120/150 ms),
 *           SELECT sends, EXIT aborts.
 * DRILL   : LEFT/RIGHT picks an answer, UP replays, SELECT confirms;
 *           ten questions per round with score, streak and a summary.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 ***************************************************************************/
#include "plugin.h"
#include "lib/pluginlib_actions.h"
#include "lib/cjk_font.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#if defined(HAVE_LCD_COLOR) && LCD_DEPTH > 1
#define MF_BG       LCD_RGBPACK(12, 19, 29)
#define MF_SURFACE  LCD_RGBPACK(23, 36, 51)
#define MF_EDGE     LCD_RGBPACK(49, 68, 86)
#define MF_TEXT     LCD_RGBPACK(232, 238, 242)
#define MF_MUTED    LCD_RGBPACK(147, 166, 181)
#define MF_ACCENT   LCD_RGBPACK(242, 179, 95)
#define MF_GOOD     LCD_RGBPACK(112, 219, 165)
#define MF_BAD      LCD_RGBPACK(255, 118, 118)
#elif LCD_DEPTH > 1
#define MF_BG       LCD_DEFAULT_BG
#define MF_SURFACE  LCD_LIGHTGRAY
#define MF_EDGE     LCD_DEFAULT_FG
#define MF_TEXT     LCD_DEFAULT_FG
#define MF_MUTED    LCD_DEFAULT_FG
#define MF_ACCENT   LCD_DEFAULT_FG
#define MF_GOOD     LCD_DEFAULT_FG
#define MF_BAD      LCD_DEFAULT_FG
#else
#define MF_BG       0
#define MF_SURFACE  0
#define MF_EDGE     0
#define MF_TEXT     0
#define MF_MUTED    0
#define MF_ACCENT   0
#define MF_GOOD     0
#define MF_BAD      0
#endif

#define MF_MSG_MAX     16
#define MF_PICK_COUNT  40
#define MF_QUIZ_COUNT  36
#define MF_TAPE_MAX    200
#define MF_QUESTIONS   10
#define MF_SPEEDS      4
#define MF_DIT         1
#define MF_DAH         3
#define MF_LETTER      4
#define MF_WORD        5
struct mf_morse { char ch; const char *code; };
static const struct mf_morse mf_morse_table[] =
{
    {'A', ".-"},     {'B', "-..."},   {'C', "-.-."},   {'D', "-.."},
    {'E', "."},      {'F', "..-."},   {'G', "--."},    {'H', "...."},
    {'I', ".."},     {'J', ".---"},   {'K', "-.-"},    {'L', ".-.."},
    {'M', "--"},     {'N', "-."},     {'O', "---"},    {'P', ".--."},
    {'Q', "--.-"},   {'R', ".-."},    {'S', "..."},    {'T', "-"},
    {'U', "..-"},    {'V', "...-"},   {'W', ".--"},    {'X', "-..-"},
    {'Y', "-.--"},   {'Z', "--.."},
    {'0', "-----"},  {'1', ".----"},  {'2', "..---"},  {'3', "...--"},
    {'4', "....-"},  {'5', "....."},  {'6', "-...."},  {'7', "--..."},
    {'8', "---.."},  {'9', "----."},
    {'.', ".-.-.-"}, {',', "--..--"}, {'?', "..--.."}, {'/', "-..-."},
    {'-', "-....-"}, {'(', "-.--."},  {')', "-.--.-"}, {' ', " "}
};
static const struct button_mapping *plugin_contexts[] = { pla_main_ctx };
static const char mf_picker[MF_PICK_COUNT] =
{
    'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J',
    'K', 'L', 'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T',
    'U', 'V', 'W', 'X', 'Y', 'Z',
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
    ' ', '.', '-', '\b'
};
static const char mf_quiz[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
static const int mf_speed[MF_SPEEDS] = { 60, 90, 120, 150 };
static char mf_msg[MF_MSG_MAX + 1] = "SOS";
static int mf_msg_len = 3;
static char mf_morse[MF_MSG_MAX * 8 + 8];
struct mf_tape { unsigned char e[MF_TAPE_MAX]; int head; int count; };
enum mf_view { MF_MENU, MF_ENCODE, MF_TRANSMIT, MF_DRILL, MF_QUIT };
static void mf_put(int x, int y, const char *s)
{ rb->lcd_putsxy(x, y, (const unsigned char *)s); }
static int mf_width(const char *s)
{
    int w = 0, h = 0;
    rb->lcd_getstringsize((const unsigned char *)s, &w, &h);
    return w;
}
static int mf_lh(void)
{
    int w = 0, h = 0;
    rb->lcd_getstringsize((const unsigned char *)"Ag", &w, &h);
    if (h < 6) h = 6;
    return h + 1;
}
static void mf_center(int y, const char *s)
{
    int x = (LCD_WIDTH - mf_width(s)) / 2;
    mf_put(x < 0 ? 0 : x, y, s);
}

static void mf_set_fg(unsigned color)
{
#if LCD_DEPTH > 1
    rb->lcd_set_foreground(color);
#else
    (void)color;
#endif
}

static void mf_ui_begin(void)
{
#if LCD_DEPTH > 1
    rb->lcd_set_background(MF_BG);
#endif
    mf_set_fg(MF_TEXT);
    rb->lcd_clear_display();
}

static int mf_header(const char *title, const char *tag)
{
    int lh = mf_lh();
    int h = lh + 8;
    int tw;

#if LCD_DEPTH > 1
    mf_set_fg(MF_SURFACE);
    rb->lcd_fillrect(0, 0, LCD_WIDTH, h);
    mf_set_fg(MF_ACCENT);
    rb->lcd_fillrect(0, h - 2, LCD_WIDTH, 2);
#endif
    mf_set_fg(MF_TEXT);
    mf_put(8, 4, title);
    if (tag != NULL)
    {
        tw = mf_width(tag);
        mf_set_fg(MF_MUTED);
        mf_put(LCD_WIDTH - tw - 8, 4, tag);
    }
    return h;
}

static void mf_panel(int x, int y, int w, int h)
{
    if (w <= 2 || h <= 2)
        return;
#if LCD_DEPTH > 1
    mf_set_fg(MF_SURFACE);
    rb->lcd_fillrect(x, y, w, h);
#endif
    mf_set_fg(MF_EDGE);
    rb->lcd_drawrect(x, y, w, h);
    mf_set_fg(MF_TEXT);
}

static void mf_footer(int y, const char *hint)
{
#if LCD_DEPTH > 1
    mf_set_fg(MF_SURFACE);
    rb->lcd_fillrect(0, y, LCD_WIDTH, LCD_HEIGHT - y);
    mf_set_fg(MF_EDGE);
    rb->lcd_fillrect(0, y, LCD_WIDTH, 1);
#else
    mf_set_fg(MF_EDGE);
    rb->lcd_drawline(0, y, LCD_WIDTH - 1, y);
#endif
    mf_set_fg(MF_MUTED);
    mf_put(8, y + 3, hint);
    mf_set_fg(MF_TEXT);
}

static void mf_status(int x, int y, const char *label, unsigned color)
{
    int w = mf_width(label) + 14;
#if LCD_DEPTH > 1
    mf_set_fg(color);
    rb->lcd_fillrect(x, y, w, mf_lh() + 4);
    mf_set_fg(MF_BG);
#else
    (void)color;
    mf_set_fg(MF_TEXT);
#endif
    mf_put(x + 7, y + 2, label);
    mf_set_fg(MF_TEXT);
}
static void mf_append(char *dst, int dstsz, const char *src)
{
    int len = (int)rb->strlen(dst);
    if (len < dstsz - 1) rb->strlcpy(dst + len, src, (size_t)(dstsz - len));
}
static const char *mf_code(char c)
{
    int i;
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (i = 0; i < (int)ARRAYLEN(mf_morse_table); i++)
        if (mf_morse_table[i].ch == c) return mf_morse_table[i].code;
    return NULL;
}
static void mf_build_morse(const char *msg, char *out, int outsz)
{
    int i;
    bool first = true;
    out[0] = '\0';
    for (i = 0; msg[i] != '\0'; i++) {
        const char *code = mf_code(msg[i]);
        if (code == NULL) continue;
        if (!first) mf_append(out, outsz, " ");
        mf_append(out, outsz, (msg[i] == ' ') ? "/" : code);
        first = false;
    }
}
static int mf_wrap(int x, int y, int maxw, int maxlines, const char *s, int lh)
{
    char line[96];
    int lines = 0;
    while (s[0] != '\0' && lines < maxlines) {
        int n = 0, last = -1, w = 0, h = 0, len;
        while (s[n] != '\0' && n < (int)sizeof line - 1) {
            line[n] = s[n];
            line[n + 1] = '\0';
            rb->lcd_getstringsize((const unsigned char *)line, &w, &h);
            if (w > maxw) break;
            if (s[n] == ' ') last = n;
            n++;
        }
        if (s[n] == '\0') len = n;
        else if (last > 0) len = last;
        else len = (n > 0) ? n : 1;
        if (len > (int)sizeof line - 1) len = (int)sizeof line - 1;
        /* never split a UTF-8 sequence at the wrap point */
        while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80)
            len--;
        rb->memcpy(line, s, (size_t)len);
        line[len] = '\0';
        rb->lcd_putsxy(x, y, (const unsigned char *)line);
        y += lh;
        lines++;
        s += len;
        while (s[0] == ' ') s++;
    }
    return y;
}
static long mf_ticks(int ms)
{
    long t = ((long)ms * HZ) / 1000;
    return (t < 1) ? 1 : t;
}
static void mf_backlight(void)
{
#ifdef HAVE_BACKLIGHT
    rb->backlight_on();
#endif
}
static void mf_flash(bool on)
{
#ifdef HAVE_BACKLIGHT
    if (on) rb->backlight_on();
    else rb->backlight_off();
#endif
#if LCD_DEPTH > 1
    if (on) { rb->lcd_set_foreground(LCD_WHITE); rb->lcd_set_background(LCD_BLACK); }
    else { rb->lcd_set_foreground(LCD_DEFAULT_FG); rb->lcd_set_background(LCD_DEFAULT_BG); }
#endif
    if (on) rb->lcd_fillrect(0, 0, LCD_WIDTH, LCD_HEIGHT);
    else rb->lcd_clear_display();
    rb->lcd_update();
}
/* Poll in one-tick slices so the wait yields and EXIT can interrupt. */
static int mf_wait(long deadline)
{
    while ((long)(*rb->current_tick - deadline) < 0) {
        int a = pluginlib_getaction(1, plugin_contexts,
                                    (int)ARRAYLEN(plugin_contexts));
        if (a == PLA_EXIT) return -1;
    }
    return 0;
}
static void mf_tape_push(struct mf_tape *t, unsigned char v)
{
    t->e[t->head] = v;
    t->head = (t->head + 1) % MF_TAPE_MAX;
    if (t->count < MF_TAPE_MAX) t->count++;
}
static void mf_draw_tape(const struct mf_tape *t, int y0, int ymax)
{
    int u = LCD_WIDTH / 44, bh = 6, gap = 3;
    int x = 0, y = y0, start, i;
    if (u < 3) u = 3;
    if (u > 8) u = 8;
    if (y + bh > ymax) return;
    start = (t->count >= MF_TAPE_MAX) ? t->head : 0;
    for (i = 0; i < t->count; i++) {
        unsigned char e = t->e[(start + i) % MF_TAPE_MAX];
        int w;
        if (e == MF_LETTER) {
            x += 2 * u;
            if (x >= LCD_WIDTH) { x = 0; y += bh + gap; }
            continue;
        }
        if (e == MF_WORD) {
            x += 6 * u;
            if (x >= LCD_WIDTH) { x = 0; y += bh + gap; }
            continue;
        }
        w = (e == MF_DAH) ? 3 * u : u;
        if (x + w > LCD_WIDTH) { x = 0; y += bh + gap; }
        if (y + bh > ymax) return;
        rb->lcd_fillrect(x, y, w, bh);
        x += w + u;
    }
}
static void mf_draw_tx(int playing, int speed, const struct mf_tape *tape, const char *footer)
{
    char buf[MF_MSG_MAX + 24];
    int lh = mf_lh();
    int header_h, footer_y, card_y, card_h, tape_y;

    mf_ui_begin();
    header_h = mf_header("发报", "MORSE");
    footer_y = LCD_HEIGHT - lh - 10;
    card_y = header_h + 5;
    card_h = 2 * lh + 20;
    mf_panel(7, card_y, LCD_WIDTH - 14, card_h);

    if (playing)
        mf_status(15, card_y + 6, "发报中", MF_GOOD);
    else
        mf_status(15, card_y + 6, "待命", MF_ACCENT);

    mf_set_fg(MF_MUTED);
    if (playing)
        mf_put(104, card_y + 9, "正在逐字闪示");
    else
    {
        rb->snprintf(buf, sizeof buf, "速度 %d 毫秒  ·  左右调整",
                     mf_speed[speed]);
        mf_put(104, card_y + 9, buf);
    }

    if (mf_msg_len > 0)
        rb->snprintf(buf, sizeof buf, "电文  %s", mf_msg);
    else
        rb->strlcpy(buf, "电文  (空)", sizeof buf);
    mf_set_fg(MF_TEXT);
    mf_wrap(15, card_y + lh + 9, LCD_WIDTH - 30, 1, buf, lh);

    tape_y = card_y + card_h + 7;
    mf_panel(7, tape_y, LCD_WIDTH - 14, footer_y - tape_y - 5);
    mf_set_fg(MF_MUTED);
    mf_put(15, tape_y + 5, "时序记录");
    mf_set_fg(MF_ACCENT);
    mf_draw_tape(tape, tape_y + lh + 4, footer_y - 8);

    mf_footer(footer_y, footer);
    rb->lcd_update();
}
static int mf_send(const char *msg, int unit_ms, struct mf_tape *tape)
{
    long tu = mf_ticks(unit_ms);
    int i;
    for (i = 0; msg[i] != '\0'; i++) {
        const char *code = mf_code(msg[i]);
        int k;
        if (code == NULL) continue;
        if (msg[i] == ' ') {
            mf_tape_push(tape, MF_WORD);
            mf_draw_tx(1, 0, tape, "退出停止");
            if (mf_wait(*rb->current_tick + 6 * tu) < 0) return -1;
            continue;
        }
        for (k = 0; code[k] != '\0'; k++) {
            int units = (code[k] == '-') ? 3 : 1;
            long t0;
            mf_tape_push(tape, (units == 3) ? MF_DAH : MF_DIT);
            t0 = *rb->current_tick;
            mf_flash(true);
            if (mf_wait(t0 + units * tu) < 0) { mf_flash(false); return -1; }
            mf_flash(false);
            mf_draw_tx(1, 0, tape, "退出停止");
            if (mf_wait(t0 + (units + 1) * tu) < 0) return -1;
        }
        /* The element gap is spent; two more units complete the letter gap. */
        if (msg[i + 1] != '\0' && msg[i + 1] != ' ') {
            mf_tape_push(tape, MF_LETTER);
            mf_draw_tx(1, 0, tape, "退出停止");
            if (mf_wait(*rb->current_tick + 2 * tu) < 0) return -1;
        }
    }
    return 0;
}
static int transmit_view(void)
{
    struct mf_tape tape;
    int speed = 1, result = 0;
    tape.head = tape.count = 0;
    for (;;) {
        const char *footer;
        int a;
        switch (result) {
            case 1:  footer = "已发送! 再按选择"; break;
            case 2:  footer = "已中止";          break;
            case 3:  footer = "电文为空";     break;
            default: footer = "选择发报 退出菜单"; break;
        }
        mf_draw_tx(0, speed, &tape, footer);
        a = pluginlib_getaction(TIMEOUT_BLOCK, plugin_contexts,
                                (int)ARRAYLEN(plugin_contexts));
        if (a == PLA_EXIT || a == PLA_CANCEL) return MF_MENU;
        if (a == PLA_LEFT || a == PLA_LEFT_REPEAT) {
            if (speed > 0) speed--;
            result = 0;
        } else if (a == PLA_RIGHT || a == PLA_RIGHT_REPEAT) {
            if (speed < MF_SPEEDS - 1) speed++;
            result = 0;
        } else if (a == PLA_SELECT) {
            if (mf_msg_len < 1) { result = 3; continue; }
            tape.head = tape.count = 0;
            result = (mf_send(mf_msg, mf_speed[speed], &tape) < 0) ? 2 : 1;
            mf_flash(false);
            mf_backlight();
            rb->button_clear_queue();
        }
    }
}
static int mf_cols(void)
{ return (LCD_WIDTH >= 280) ? 8 : 5; }
static void mf_label(int item, char *out, int outsz)
{
    if (item == MF_PICK_COUNT - 1) rb->strlcpy(out, "删", outsz);
    else if (mf_picker[item] == ' ') rb->strlcpy(out, "空", outsz);
    else { out[0] = mf_picker[item]; out[1] = '\0'; }
}
static void mf_backspace(void)
{
    if (mf_msg_len > 0) mf_msg[--mf_msg_len] = '\0';
}
static void mf_insert(int item)
{
    if (item == MF_PICK_COUNT - 1) { mf_backspace(); return; }
    if (mf_msg_len < MF_MSG_MAX) {
        mf_msg[mf_msg_len++] = mf_picker[item];
        mf_msg[mf_msg_len] = '\0';
    }
}
static void mf_draw_encode(int sel)
{
    char buf[MF_MSG_MAX + 16];
    char mbuf[MF_MSG_MAX * 8 + 16];
    char label[8];
    int lh = mf_lh();
    int cols = mf_cols();
    int rows = (MF_PICK_COUNT + cols - 1) / cols;
    int header_h, footer_y, message_y, message_h, morse_y, morse_h;
    int cell_w = LCD_WIDTH / cols;
    int cell_h = lh + 3;
    int max_rows, sel_row, row_off, grid_y, r, c;

    mf_ui_begin();
    header_h = mf_header("编码", "MORSE");
    footer_y = LCD_HEIGHT - lh - 10;

    message_y = header_h + 5;
    message_h = lh + 16;
    mf_panel(7, message_y, LCD_WIDTH - 14, message_h);
    mf_set_fg(MF_MUTED);
    mf_put(15, message_y + 5, "电文");
    if (mf_msg_len > 0)
        rb->snprintf(buf, sizeof buf, "%s   %d/%d", mf_msg,
                     mf_msg_len, MF_MSG_MAX);
    else
        rb->snprintf(buf, sizeof buf, "(空)   0/%d", MF_MSG_MAX);
    mf_set_fg(MF_TEXT);
    mf_put(64, message_y + 5, buf);

    morse_y = message_y + message_h + 5;
    morse_h = 5 * lh + 8;
    if (morse_y + morse_h > footer_y - 5)
        morse_h = footer_y - morse_y - 5;
    mf_panel(7, morse_y, LCD_WIDTH - 14, morse_h);
    mf_set_fg(MF_MUTED);
    mf_put(15, morse_y + 4, "摩尔斯预览");
    mf_build_morse(mf_msg, mf_morse, (int)sizeof mf_morse);
    rb->snprintf(mbuf, sizeof mbuf, "%s", mf_morse[0] ? mf_morse : "(空)");
    mf_set_fg(MF_ACCENT);
    mf_wrap(15, morse_y + lh + 2, LCD_WIDTH - 30, 4, mbuf, lh);

    grid_y = morse_y + morse_h + 5;
    max_rows = (footer_y - grid_y - 3) / cell_h;
    if (max_rows < 1) max_rows = 1;
    if (max_rows > rows) max_rows = rows;
    sel_row = sel / cols;
    row_off = (sel_row >= max_rows) ? sel_row - max_rows + 1 : 0;
    if (row_off > rows - max_rows) row_off = rows - max_rows;
    if (row_off < 0) row_off = 0;

    for (r = 0; r < max_rows; r++)
    {
        for (c = 0; c < cols; c++)
        {
            int item = (row_off + r) * cols + c;
            int x = c * cell_w;
            int cy = grid_y + r * cell_h;
            int tw;
            if (item >= MF_PICK_COUNT) break;
            mf_label(item, label, (int)sizeof label);
            if (item == sel)
            {
#if LCD_DEPTH > 1
                mf_set_fg(MF_ACCENT);
                rb->lcd_fillrect(x + 2, cy + 1, cell_w - 4, cell_h - 1);
                mf_set_fg(MF_BG);
#else
                mf_set_fg(MF_TEXT);
#endif
            }
            else
                mf_set_fg(MF_TEXT);
            tw = mf_width(label);
            mf_put(x + (cell_w - tw) / 2, cy + 2, label);
            if (item == sel && cell_w > 4 && cell_h > 5)
            {
                mf_set_fg(MF_ACCENT);
                rb->lcd_drawrect(x + 1, cy, cell_w - 2, cell_h);
            }
        }
    }
    mf_footer(footer_y, "方向移动 选择添加 取消删除 退出返回");
    rb->lcd_update();
}
static int encode_view(void)
{
    int sel = 0;
    for (;;) {
        int a, cols;
        mf_draw_encode(sel);
        a = pluginlib_getaction(TIMEOUT_BLOCK, plugin_contexts,
                                (int)ARRAYLEN(plugin_contexts));
        cols = mf_cols();
        if (a == PLA_EXIT) return MF_MENU;
        else if (a == PLA_UP || a == PLA_UP_REPEAT)
            sel = (sel + MF_PICK_COUNT - cols) % MF_PICK_COUNT;
        else if (a == PLA_DOWN || a == PLA_DOWN_REPEAT)
            sel = (sel + cols) % MF_PICK_COUNT;
        else if (a == PLA_LEFT || a == PLA_LEFT_REPEAT)
            sel = (sel + MF_PICK_COUNT - 1) % MF_PICK_COUNT;
        else if (a == PLA_RIGHT || a == PLA_RIGHT_REPEAT)
            sel = (sel + 1) % MF_PICK_COUNT;
        else if (a == PLA_SELECT) mf_insert(sel);
        else if (a == PLA_CANCEL) mf_backspace();
    }
}
static int mf_play(const char *code, int unit_ms)
{
    long tu = mf_ticks(unit_ms);
    int k;
    for (k = 0; code[k] != '\0'; k++) {
        int units = (code[k] == '-') ? 3 : 1;
        long t0 = *rb->current_tick;
        mf_flash(true);
        if (mf_wait(t0 + units * tu) < 0) { mf_flash(false); return -1; }
        mf_flash(false);
        if (mf_wait(t0 + (units + 1) * tu) < 0) return -1;
    }
    return 0;
}
static int mf_play_target(char target)
{
    const char *code = mf_code(target);
    int rc = (code != NULL) ? mf_play(code, 90) : 0;
    mf_flash(false);
    mf_backlight();
    return rc;
}
static char mf_question(char cand[4])
{
    int t = rb->rand() % MF_QUIZ_COUNT;
    int step = 5 + 2 * (rb->rand() % 3);   /* 5, 7 or 9: 4 distinct picks */
    char target = mf_quiz[t];
    int i;
    cand[0] = target;
    for (i = 1; i < 4; i++)
        cand[i] = mf_quiz[(t + i * step) % MF_QUIZ_COUNT];
    for (i = 3; i > 0; i--) {
        int r = rb->rand() % (i + 1);
        char tmp = cand[i];
        cand[i] = cand[r];
        cand[r] = tmp;
    }
    return target;
}
static void mf_draw_drill(int q, int score, int streak, const char cand[4],
                          int sel, int answered, int correct, char target)
{
    char buf[48];
    int lh = mf_lh();
    int header_h, footer_y, card_y, card_h, choice_y;
    int box_w = LCD_WIDTH / 4;
    int box_h = lh + 14;
    int i;

    mf_ui_begin();
    header_h = mf_header("听辨训练", "QUIZ");
    footer_y = LCD_HEIGHT - lh - 10;
    card_y = header_h + 5;
    card_h = 2 * lh + 15;
    mf_panel(7, card_y, LCD_WIDTH - 14, card_h);

    rb->snprintf(buf, sizeof buf, "第 %d/%d 题", q + 1, MF_QUESTIONS);
    mf_set_fg(MF_TEXT);
    mf_put(15, card_y + 6, buf);
    rb->snprintf(buf, sizeof buf, "得分 %d", score);
    mf_set_fg(MF_ACCENT);
    mf_put(132, card_y + 6, buf);
    rb->snprintf(buf, sizeof buf, "连击 %d", streak);
    mf_set_fg(MF_MUTED);
    mf_put(232, card_y + 6, buf);

    if (answered)
        mf_status(15, card_y + lh + 4, correct ? "正确" : "错误",
                  correct ? MF_GOOD : MF_BAD);
    else
        mf_status(15, card_y + lh + 4, "聆听", MF_ACCENT);
    mf_set_fg(MF_MUTED);
    mf_put(98, card_y + lh + 7,
           answered ? "结果将自动进入下一题" : "你听到了哪个字符?");

    choice_y = footer_y - box_h - lh - 13;
    if (choice_y < card_y + card_h + 8)
        choice_y = card_y + card_h + 8;
    for (i = 0; i < 4; i++)
    {
        int x = i * box_w;
        char label[2];
        label[0] = cand[i];
        label[1] = '\0';
        if (i == sel)
        {
#if LCD_DEPTH > 1
            mf_set_fg(MF_ACCENT);
            rb->lcd_fillrect(x + 3, choice_y, box_w - 6, box_h);
            mf_set_fg(MF_BG);
#else
            mf_set_fg(MF_TEXT);
#endif
        }
        else
        {
#if LCD_DEPTH > 1
            mf_set_fg(MF_SURFACE);
            rb->lcd_fillrect(x + 3, choice_y, box_w - 6, box_h);
#endif
            mf_set_fg(MF_TEXT);
        }
        mf_put(x + (box_w - mf_width(label)) / 2, choice_y + 6, label);
#if LCD_DEPTH > 1
        mf_set_fg(i == sel ? MF_ACCENT : MF_EDGE);
        rb->lcd_drawrect(x + 2, choice_y - 1, box_w - 4, box_h + 2);
#else
        if (i == sel)
        {
            mf_set_fg(MF_TEXT);
            rb->lcd_drawrect(x + 2, choice_y - 1, box_w - 4, box_h + 2);
        }
#endif
    }
    if (answered && !correct)
    {
        rb->snprintf(buf, sizeof buf, "答案是 %c", target);
        mf_set_fg(MF_BAD);
        mf_put(15, choice_y + box_h + 4, buf);
    }
    else if (!answered)
    {
        mf_set_fg(MF_MUTED);
        mf_put(15, choice_y + box_h + 4, "左右:选择 选择:确认");
    }
    mf_footer(footer_y, answered ? "稍候进入下一题  退出:返回" :
              "上重播 左右选 中键确认 退出返回");
    rb->lcd_update();
}
static void mf_summary(int score, int best)
{
    char buf[40];
    int lh = mf_lh();
    int header_h, card_y, card_h, y, i;

    mf_ui_begin();
    header_h = mf_header("本轮结束", "RESULT");
    card_y = header_h + 17;
    card_h = 3 * lh + 42;
    mf_panel(35, card_y, LCD_WIDTH - 70, card_h);
    y = card_y + 10;
    rb->snprintf(buf, sizeof buf, "得分 %d / %d", score, MF_QUESTIONS);
    mf_set_fg(MF_TEXT);
    mf_center(y, buf);
    y += lh + 8;
    for (i = 0; i < MF_QUESTIONS; i++)
    {
        mf_set_fg(i < score ? MF_GOOD : MF_EDGE);
        rb->lcd_fillrect(64 + i * 19, y, 13, 6);
    }
    y += 14;
    rb->snprintf(buf, sizeof buf, "最佳连击 %d", best);
    mf_set_fg(MF_ACCENT);
    mf_center(y, buf);
    mf_set_fg(MF_MUTED);
    mf_center(y + lh + 5, (score == MF_QUESTIONS) ? "完美通关" : "继续练习");
    mf_footer(LCD_HEIGHT - lh - 10, "选择:菜单  退出:返回");
    rb->lcd_update();
}
static int drill_view(void)
{
    int q, score = 0, streak = 0, best = 0;
    char cand[4];
    for (q = 0; q < MF_QUESTIONS; q++) {
        char target = mf_question(cand);
        int sel = 0;
        if (mf_play_target(target) < 0) return MF_MENU;
        for (;;) {
            int a, correct;
            mf_draw_drill(q, score, streak, cand, sel, 0, 0, target);
            a = pluginlib_getaction(TIMEOUT_BLOCK, plugin_contexts,
                                    (int)ARRAYLEN(plugin_contexts));
            if (a == PLA_EXIT || a == PLA_CANCEL) return MF_MENU;
            if (a == PLA_LEFT || a == PLA_LEFT_REPEAT
#ifdef HAVE_SCROLLWHEEL
                || a == PLA_SCROLL_BACK || a == PLA_SCROLL_BACK_REPEAT
#endif
                ) sel = (sel + 3) % 4;
            else if (a == PLA_RIGHT || a == PLA_RIGHT_REPEAT
#ifdef HAVE_SCROLLWHEEL
                || a == PLA_SCROLL_FWD || a == PLA_SCROLL_FWD_REPEAT
#endif
                ) sel = (sel + 1) % 4;
            else if (a == PLA_UP) {
                if (mf_play_target(target) < 0) return MF_MENU;
            } else if (a == PLA_SELECT) {
                correct = (cand[sel] == target) ? 1 : 0;
                if (correct) {
                    score++;
                    streak++;
                    if (streak > best) best = streak;
                } else streak = 0;
                mf_draw_drill(q, score, streak, cand, sel, 1, correct, target);
                if (mf_wait(*rb->current_tick + mf_ticks(900)) < 0)
                    return MF_MENU;
                break;
            }
        }
    }
    mf_summary(score, best);
    for (;;) {
        int a = pluginlib_getaction(TIMEOUT_BLOCK, plugin_contexts,
                                    (int)ARRAYLEN(plugin_contexts));
        if (a == PLA_EXIT || a == PLA_CANCEL || a == PLA_SELECT)
            return MF_MENU;
    }
}
static void mf_draw_menu(int sel)
{
    static const char *items[] = { "编码", "发报", "听辨", "退出" };
    static const char *subs[] = { "编辑文字并预览", "按节奏闪示", "十题练习", "离开插件" };
    int lh = mf_lh();
    int item_h = lh + 12;
    int header_h, footer_y, y0, i;

    mf_ui_begin();
    header_h = mf_header("摩尔斯电码", "MORSE");
    footer_y = LCD_HEIGHT - lh - 10;
    y0 = header_h + (footer_y - header_h - 4 - 4 * item_h) / 2;
    mf_panel(27, y0 - 7, LCD_WIDTH - 54, 4 * item_h + 14);
    for (i = 0; i < (int)ARRAYLEN(items); i++)
    {
        int ty = y0 + i * item_h;
        if (i == sel)
        {
#if LCD_DEPTH > 1
            mf_set_fg(MF_ACCENT);
            rb->lcd_fillrect(34, ty - 3, LCD_WIDTH - 68, item_h - 1);
            mf_set_fg(MF_BG);
#else
            mf_set_fg(MF_TEXT);
#endif
        }
        else
            mf_set_fg(MF_TEXT);
        mf_put(48, ty + 1, items[i]);
        mf_set_fg(i == sel ? MF_BG : MF_MUTED);
        mf_put(111, ty + 1, subs[i]);
#if LCD_DEPTH == 1
        if (i == sel)
        {
            mf_set_fg(MF_TEXT);
            rb->lcd_drawrect(34, ty - 3, LCD_WIDTH - 68, item_h - 1);
        }
#endif
        if (i != (int)ARRAYLEN(items) - 1)
        {
            mf_set_fg(i == sel ? MF_ACCENT : MF_EDGE);
            rb->lcd_fillrect(44, ty + item_h - 3, LCD_WIDTH - 88, 1);
        }
    }
    mf_footer(footer_y, "滚轮/上下:移动 选择:打开 退出:离开");
    rb->lcd_update();
}
static int menu_view(void)
{
    int sel = 0;
    for (;;) {
        int a;
        mf_draw_menu(sel);
        a = pluginlib_getaction(TIMEOUT_BLOCK, plugin_contexts,
                                (int)ARRAYLEN(plugin_contexts));
        if (a == PLA_EXIT || a == PLA_CANCEL) return MF_QUIT;
        if (a == PLA_UP || a == PLA_UP_REPEAT) sel = (sel + 3) % 4;
        else if (a == PLA_DOWN || a == PLA_DOWN_REPEAT) sel = (sel + 1) % 4;
#ifdef HAVE_SCROLLWHEEL
        else if (a == PLA_SCROLL_BACK || a == PLA_SCROLL_BACK_REPEAT)
            sel = (sel + 3) % 4;
        else if (a == PLA_SCROLL_FWD || a == PLA_SCROLL_FWD_REPEAT)
            sel = (sel + 1) % 4;
#endif
        else if (a == PLA_SELECT) {
            if (sel == 0) return MF_ENCODE;
            if (sel == 1) return MF_TRANSMIT;
            if (sel == 2) return MF_DRILL;
            return MF_QUIT;
        }
    }
}
enum plugin_status plugin_start(const void *parameter)
{
    enum mf_view view = MF_MENU;
    int font_id;
    (void)parameter;
#if LCD_DEPTH > 1
    rb->lcd_set_foreground(LCD_DEFAULT_FG);
    rb->lcd_set_background(LCD_DEFAULT_BG);
#endif
    rb->lcd_set_drawmode(DRMODE_SOLID);
    font_id = rb_cjk_load();
    rb->srand((unsigned int)*rb->current_tick);
    while (view != MF_QUIT) {
        switch (view) {
            case MF_ENCODE:   view = encode_view();   break;
            case MF_TRANSMIT: view = transmit_view(); break;
            case MF_DRILL:    view = drill_view();    break;
            default:          view = menu_view();     break;
        }
    }
#if LCD_DEPTH > 1
    rb->lcd_set_foreground(LCD_DEFAULT_FG);
    rb->lcd_set_background(LCD_DEFAULT_BG);
#endif
    rb->lcd_clear_display();
    rb->lcd_update();
    mf_backlight();
    rb_cjk_unload(font_id);
    return PLUGIN_OK;
}
