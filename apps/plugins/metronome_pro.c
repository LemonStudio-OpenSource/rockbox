/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2004 Matthias Wientapper, 2014-2015 Thomas Orgis
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 * Music-preserving metronome, silent TAP measurement and iPod video UI.
 ****************************************************************************/
#include "plugin.h"
#include "lib/pluginlib_actions.h"
#include "lib/pluginlib_exit.h"
#include "fixedpoint.h"

#include "lib/cjk_font.h"

#define C_BG      LCD_RGBPACK(12, 19, 29)
#define C_SURFACE LCD_RGBPACK(23, 36, 51)
#define C_EDGE    LCD_RGBPACK(49, 68, 86)
#define C_FG      LCD_RGBPACK(232, 238, 242)
#define C_DIM     LCD_RGBPACK(147, 166, 181)
#define C_ORG     LCD_RGBPACK(242, 179, 95)
#define C_HL      LCD_RGBPACK(115, 210, 172)
#define C_RED     LCD_RGBPACK(239, 113, 113)

/* The official metronome's 2-ms timer; no audio API is called in its ISR. */
#if defined(SIMULATOR)
static const unsigned int timerfreq_div = 1024;
#else
static const unsigned int timerfreq_div = 500;
#endif

enum metronome_errors { MERR_NOTHING, MERR_MISSING, MERR_OOM, MERR_TEMPO,
                        MERR_METER, MERR_VOLUME, MERR_PATTERN };
static int fd = -1;
static int fp_rint(long value)
{ return (int)((value + (value > 0 ? 32768 : -32768)) / 65536); }

/* Use the plugin arena, never the audio buffer that contains the song. */
static unsigned char *mem_end, *mem_free_region, *mem_checkpointer;
static void mem_init(void)
{
    size_t size;
    unsigned char *raw = rb->plugin_get_buffer(&size);
    mem_end = raw + size;
    mem_free_region = (unsigned char *)ALIGN_UP((uintptr_t)raw, sizeof(void *));
    mem_checkpointer = mem_free_region;
}
static void mem_checkpoint(void) { mem_checkpointer = mem_free_region; }
static void mem_reset(void) { mem_free_region = mem_checkpointer; }
static void *mem_allocate(size_t bytes)
{
    void *result = mem_free_region;
    const size_t align = sizeof(void *);
    if (bytes > (size_t)(mem_end - mem_free_region) || bytes > SIZE_MAX - (align - 1)) return NULL;
    bytes = (bytes + align - 1) & ~(align - 1);
    if (bytes > (size_t)(mem_end - mem_free_region)) return NULL;
    mem_free_region += bytes;
    return result;
}

struct part;
struct part /* One part of a track, with one tempo (range), meter, etc. */
{
    struct part *prev, *next; /* linked list links*/
    unsigned int id;            /* index (in order, please) */
    char *label;
    unsigned int bars;          /* Duration of part in bars. */
    unsigned int beats_per_bar; /* 3 in 3/4 */
    unsigned int base_beat;     /* 4 in 3/4 to adjust bpm value */
    unsigned int bpm;           /* base tempo (1/4 notes per minute) */
    unsigned int bpm2;          /* end tempo  */
    unsigned int *beat_bpm;     /* either NULL or (bars*beats_per_bar) values */
    long accel;                 /* fixed-point acceleration in 1/min (really) */
    int volume;                 /* volume offset in integer dB */
    /* Store pattern characters verbatim for max. 64 beats (no string
       termination). One could save storage here by encoding things in bits,
       or by allocating dynamically to begin with. */
    char *pattern;
};

static struct part *part_list = NULL; /* linked list of parts */
static struct part *part      = NULL; /* current part */
static unsigned int parts     = 0; /* total number of parts */
static unsigned int bad_parts = 0; /* Count parts with parsing errors. */

/* Initialize a part that is not yet placed into the list. */
static void part_init(struct part *ps)
{
    ps->prev = NULL;
    ps->next = NULL;
    ps->id = 0;
    ps->label = NULL;
    ps->bars = 0;
    ps->beats_per_bar = 4;
    ps->base_beat = 4;
    ps->bpm = 120;
    ps->bpm2 = 120;
    ps->beat_bpm = NULL;
    ps->accel = 0;
    ps->volume = 0;
    ps->pattern = NULL;
}

/* Add to the list. */
static void part_add(struct part *ps)
{
    if(part)
    {
        part->next = ps;
        ps->prev = part;
        part = ps;
    }
    else part = part_list = ps;

    ps->id = parts++;
}

/* Stay away from zero. */
static unsigned int positive(long long value)
{
    return value > 0 ? value : 1;
}

static bool track_mode;
static int loop;
static unsigned int beat, bar, bpm;
static volatile unsigned int period, minitick;
static long period_diff;
static bool beating;
static volatile int display_state;
static volatile bool display_trigger, sound_paused = true;
static char buffer[64];
static char *linebuf;
static size_t linebuf_size;

/* Music stays on PLAYBACK; short native beeps use Rockbox's BEEP mixer. */
enum { MP_PLAY = LAST_PLUGINLIB_ACTION + 1, MP_MENU };
#if CONFIG_KEYPAD == IPOD_4G_PAD
static const struct button_mapping mp_ipod_ctx[] = {
    { ACTION_NONE, BUTTON_MENU, BUTTON_NONE },
    { PLA_EXIT, BUTTON_MENU | BUTTON_REPEAT, BUTTON_MENU },
    { MP_MENU, BUTTON_MENU | BUTTON_REL, BUTTON_MENU },
    { MP_PLAY, BUTTON_PLAY, BUTTON_NONE },
    { ACTION_NONE, BUTTON_PLAY | BUTTON_REPEAT, BUTTON_NONE },
    { ACTION_NONE, BUTTON_PLAY | BUTTON_REL, BUTTON_NONE },
    LAST_ITEM_IN_LIST__NEXTLIST(CONTEXT_PLUGIN),
};
static const struct button_mapping *mp_contexts[] = { mp_ipod_ctx, pla_main_ctx };
#else
static const struct button_mapping *mp_contexts[] = { pla_main_ctx };
#endif

#define MP_SETTINGS_FILE ROCKBOX_DIR "/metronome_pro.cfg"
#define MP_MENU_ROWS 8
#define MP_TAP_WINDOW 8
static int ui_page, ui_focus, ui_row; /* instrument, settings, help */
static bool ui_edit, tap_mode;
static volatile unsigned int subdivisions = 1;
static unsigned int click_level = 35;
static bool accent_first = true;
static unsigned int user_bpm = 120, user_beats = 4, user_base = 4;
static volatile unsigned int sub_index, clock_beats, clock_subs;
static unsigned int consumed_beats, consumed_subs;
static volatile bool timer_owned, timer_failed;
static bool click_owned, ui_ready, app_ready, cleanup_done, boost_owned;
static int click_offset;
static unsigned int tap_intervals[MP_TAP_WINDOW], tap_samples, tap_head;
static unsigned int tap_sum, tap_hits, tap_bpm10, tap_quality;
static long tap_last_tick, tap_flash_until;
static int ui_font = -1, previous_font, previous_drawmode;
static int previous_keyclick;
static bool keyclick_owned;
static unsigned int previous_fg, previous_bg;
static struct viewport *previous_viewport;
#ifdef HAVE_LCD_COLOR
static fb_data *previous_backdrop;
#endif

/* Overflow-safe prefix reader; callers validate the exact delimiter. */
static bool mp_number(const char *s, const char **end, unsigned int limit,
                      unsigned int *value)
{
    unsigned int n = 0, digit;
    if (*s == '+') s++;
    if (*s < '0' || *s > '9') return false;
    while (*s >= '0' && *s <= '9') {
        digit = (unsigned int)(*s++ - '0');
        if (digit > limit || n > (limit - digit) / 10) return false;
        n = n * 10 + digit;
    }
    *value = n;
    if (end) *end = s;
    return true;
}

static void load_preferences(void)
{
    int file = rb->open(MP_SETTINGS_FILE, O_RDONLY), n, i;
    char text[128];
    const char *cursor, *end;
    unsigned int v[7] = {0, 0, 0, 0, 0, 0, 35};
    if (file < 0) return;
    n = rb->read(file, text, sizeof(text) - 1);
    rb->close(file);
    if (n <= 0 || n == (int)sizeof(text) - 1) return;
    text[n] = 0;
    cursor = text;
    for (i = 0; i < 7; i++) {
        while (*cursor && (unsigned char)*cursor <= ' ') cursor++;
        if (!*cursor && i == 6) break; /* Six-field early development config. */
        if (!mp_number(cursor, &end, 10000, &v[i]) ||
            (*end && (unsigned char)*end > ' ')) return;
        cursor = end;
    }
    while (*cursor && (unsigned char)*cursor <= ' ') cursor++;
    if (*cursor || v[0] < 1 || v[0] > 400 || v[1] < 1 || v[1] > 12 ||
        v[2] < 1 || v[2] > 64 || (v[2] & (v[2] - 1)) ||
        v[3] < 1 || v[3] > 4 || v[4] > 1 || v[5] > 1 || v[6] > 100) return;
    user_bpm = v[0]; user_beats = v[1]; user_base = v[2];
    subdivisions = v[3]; accent_first = v[4] != 0;
    loop = v[5]; click_level = v[6];
}

static void save_preferences(void)
{
    char text[96];
    int n, file;
    if (!app_ready) return;
    n = rb->snprintf(text, sizeof(text), "%u %u %u %u %u %d %u\n", user_bpm,
                     user_beats, user_base, subdivisions, accent_first ? 1 : 0,
                     loop, click_level);
    file = rb->creat(MP_SETTINGS_FILE, 0666);
    if (file < 0) return;
    rb->write(file, text, n);
    rb->close(file);
}

static void ui_text(int x, int y, const char *text)
{ rb->lcd_putsxy(x, y, (const unsigned char *)text); }
static void ui_center(int x, int width, int y, const char *text)
{
    int w, h;
    rb->lcd_getstringsize((const unsigned char *)text, &w, &h);
    ui_text(x + MAX(0, (width - w) / 2), y, text);
}
static void ui_box(int x, int y, int w, int h, unsigned int color)
{ rb->lcd_set_foreground(color); rb->lcd_fillrect(x, y, w, h); }
static void ui_border(int x, int y, int w, int h, unsigned int color)
{ rb->lcd_set_foreground(color); rb->lcd_drawrect(x, y, w, h); }

/* Scale the installed font's real glyphs to a crisp 48-pixel BPM readout. */
static void ui_big_number(int y, unsigned int value)
{
    static unsigned char pixels[48 * 8];
    struct font *font = rb->font_get(ui_font);
    char text[16];
    int i, x, width = 0;
    const int height = 48;
    if (!font || !font->height) return;
    if (value) rb->snprintf(text, sizeof(text), "%u", value);
    else rb->strcpy(text, "--");
    for (i = 0; text[i]; i++)
        width += rb->font_get_width(font, (ucschar_t)text[i]) * height / font->height + 3;
    x = (LCD_WIDTH - width + 3) / 2;
    for (i = 0; text[i]; i++) {
        int tx, ty, sw = rb->font_get_width(font, (ucschar_t)text[i]);
        int w = sw * height / font->height;
        const unsigned char *bits = rb->font_get_bits(font, (ucschar_t)text[i]);
        if (!bits || sw <= 0 || w <= 0 || w > 48) continue;
        rb->memset(pixels, 0, sizeof(pixels));
        for (tx = 0; tx < w; tx++) for (ty = 0; ty < height; ty++) {
            int sx = tx * sw / w, sy = ty * font->height / height;
            if (bits[(sy / 8) * sw + sx] & (1 << (sy & 7)))
                pixels[(ty / 8) * w + tx] |= (unsigned char)(1 << (ty & 7));
        }
        rb->lcd_mono_bitmap_part(pixels, 0, 0, w, x, y, w, height);
        x += w + 3;
    }
}

static void ui_header(const char *title)
{
    int status = rb->audio_status();
    const char *badge = tap_mode ? ((status & AUDIO_STATUS_PLAY) ?
                         ((status & AUDIO_STATUS_PAUSE) ? "乐曲暂停" : "音乐播放") : "静音测速") :
                         timer_failed ? "计时失败" : sound_paused ? "已暂停" : "运行中";
    rb->lcd_set_foreground(C_FG); ui_text(10, 7, title);
    if (ui_page == 0) {
        rb->lcd_set_foreground(C_DIM);
        ui_text(138, 8, tap_mode || track_mode ? "菜单设置" : "右键TAP");
    }
    ui_box(LCD_WIDTH - 86, 5, 76, 23, C_SURFACE);
    rb->lcd_set_background(C_SURFACE);
    rb->lcd_set_foreground(timer_failed && !tap_mode ? C_RED : C_HL);
    ui_center(LCD_WIDTH - 86, 76, 8, badge);
    rb->lcd_set_background(C_BG);
    rb->lcd_set_foreground(C_EDGE); rb->lcd_hline(10, LCD_WIDTH - 11, 33);
}

static void ui_menu_value(int row, char *text, size_t size)
{
    switch (row) {
    case 0: rb->snprintf(text, size, "%s", tap_mode ? "TAP 测速" : "节拍器"); break;
    case 1: rb->snprintf(text, size, "%u", part->beats_per_bar); break;
    case 2: rb->snprintf(text, size, "1/%u", part->base_beat); break;
    case 3: rb->snprintf(text, size, "%u", subdivisions); break;
    case 4: rb->snprintf(text, size, "%s", accent_first ? "开启" : "关闭"); break;
    case 5: rb->snprintf(text, size, "%s", loop ? "开启" : "关闭"); break;
    default: text[0] = 0; break;
    }
    if (track_mode && (row == 1 || row == 2)) rb->snprintf(text, size, "曲谱指定");
}

static void metronome_draw(struct screen *display, int state)
{
    static const char *const rows[] = {
        "工作模式", "每小节拍数", "单位拍值", "每拍细分", "首拍重音", "曲谱循环", "操作帮助", "退出"
    };
    char text[112];
    int i, w, h;
    (void)display;
    rb->lcd_setfont(ui_font); rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_background(C_BG); rb->lcd_set_foreground(C_FG);
    rb->lcd_clear_display();
    ui_header(ui_page == 1 ? "节拍器设置" : ui_page == 2 ? "操作帮助" : tap_mode ? "TAP 测速" : "节拍器 PRO");
    if (ui_page == 2) {
        static const char *const help[] = {
            "节拍器：播放键开始 / 暂停",
            "中键切换参数，滚轮调节",
            "右键进入 TAP；左键重置小节",
            "TAP：中键打拍，右键重新测",
            "TAP：播放键控制音乐暂停",
            "TAP：左键应用速度回节拍器",
            "曲谱：左右键按小节跳转",
            "菜单返回；长按菜单退出"
        };
        rb->lcd_set_foreground(C_FG);
        for (i = 0; i < (int)ARRAYLEN(help); i++) ui_text(12, 43 + i * 21, help[i]);
        rb->lcd_set_foreground(C_DIM);
        ui_center(0, LCD_WIDTH, 220, "拍点音量独立，退出保留音乐");
    } else if (ui_page == 1) {
        int first = ui_row >= 6 ? 2 : 0;
        for (i = first; i < MIN(first + 6, MP_MENU_ROWS); i++) {
            int y = 41 + (i - first) * 28;
            if (i == ui_row) {
                ui_box(10, y, LCD_WIDTH - 20, 26, C_SURFACE);
                ui_border(10, y, LCD_WIDTH - 20, 26, ui_edit ? C_ORG : C_EDGE);
            }
            rb->lcd_set_background(i == ui_row ? C_SURFACE : C_BG);
            rb->lcd_set_foreground(i == ui_row ? C_FG : C_DIM);
            ui_text(17, y + 5, rows[i]);
            ui_menu_value(i, text, sizeof(text));
            rb->lcd_getstringsize((const unsigned char *)text, &w, &h);
            rb->lcd_set_foreground(i == ui_row && ui_edit ? C_ORG : C_FG);
            ui_text(LCD_WIDTH - 18 - w, y + 5, text);
        }
        rb->lcd_set_background(C_BG); rb->lcd_set_foreground(C_DIM);
        ui_center(0, LCD_WIDTH, 220, ui_edit ? "滚轮调节 中键完成 菜单返回" : "滚轮选项 中键更改 菜单返回");
    } else {
        ui_box(10, 42, LCD_WIDTH - 20, 101, C_SURFACE);
        ui_border(10, 42, LCD_WIDTH - 20, 101, tap_mode && state ? C_ORG : C_EDGE);
        rb->lcd_set_background(C_SURFACE); rb->lcd_set_foreground(C_DIM);
        if (tap_mode) rb->snprintf(text, sizeof(text), "跟随音乐敲中键 · 左键应用速度");
        else if (track_mode) rb->snprintf(text, sizeof(text), "曲谱 %u/%u  小节 %u", part->id + 1, parts, bar + 1);
        else rb->snprintf(text, sizeof(text), "TEMPO  %u/%u  细分 %u", part->beats_per_bar, part->base_beat, subdivisions);
        ui_center(10, LCD_WIDTH - 20, 48, text);
        rb->lcd_set_foreground(tap_mode || !sound_paused ? C_ORG : C_FG);
        ui_big_number(68, tap_mode ? (tap_bpm10 + 5) / 10 : bpm);
        rb->lcd_set_foreground(C_DIM);
        if (tap_mode) {
            if (!tap_hits) rb->snprintf(text, sizeof(text), "BPM · 连续打拍开始测速");
            else if (!tap_samples) rb->snprintf(text, sizeof(text), "已敲 1 次 · 等待下一拍");
            else rb->snprintf(text, sizeof(text), "%u.%u BPM · 最近 %u 个间隔", tap_bpm10 / 10, tap_bpm10 % 10, tap_samples);
        } else if (timer_failed) rb->snprintf(text, sizeof(text), "播放键重试；TAP 仍可使用");
        else rb->snprintf(text, sizeof(text), "BPM  第 %u / %u 拍", beat + 1, part->beats_per_bar);
        ui_center(10, LCD_WIDTH - 20, 123, text);
        rb->lcd_set_background(C_BG);
        if (tap_mode) {
            for (i = 0; i < MP_TAP_WINDOW; i++) {
                bool active = i < (int)tap_samples;
                int x = (LCD_WIDTH - 8 * 25 + 5) / 2 + i * 25;
                ui_box(x, 155, 20, 10, active ? C_ORG : C_SURFACE);
                ui_border(x, 155, 20, 10, active ? C_ORG : C_EDGE);
            }
        } else {
            unsigned int first = (beat / 8) * 8;
            unsigned int visible = MIN(8u, part->beats_per_bar - first), j;
            int start = (LCD_WIDTH - (int)visible * 34 + 4) / 2;
            for (j = 0; j < visible; j++) {
                unsigned int number = first + j;
                int x = start + j * 34;
                bool active = number == beat && !sound_paused && state != 0;
                ui_box(x, 151, 30, 18, active ? C_ORG : C_SURFACE);
                ui_border(x, 151, 30, 18, active ? C_ORG : C_EDGE);
                rb->lcd_set_background(active ? C_ORG : C_SURFACE);
                rb->lcd_set_foreground(active ? C_BG : number == 0 && accent_first ? C_ORG : C_DIM);
                rb->snprintf(text, sizeof(text), "%u", number + 1);
                ui_center(x, 30, 152, text);
            }
        }
        for (i = 0; i < 3; i++) {
            int x = 10 + i * 103;
            ui_box(x, 177, 94, 38, C_SURFACE);
            ui_border(x, 177, 94, 38, !tap_mode && i == ui_focus ? C_ORG : C_EDGE);
            rb->lcd_set_background(C_SURFACE);
            rb->lcd_set_foreground(!tap_mode && i == ui_focus ? C_ORG : C_DIM);
            ui_center(x, 94, 178, tap_mode ? (i == 0 ? "打拍次数" : i == 1 ? "稳定度" : "测量方式") :
                      (i == 0 ? "速度" : i == 1 ? "拍号" : "拍点音量"));
            if (tap_mode) {
                if (i == 0) rb->snprintf(text, sizeof(text), "%u", tap_hits);
                else if (i == 1) rb->snprintf(text, sizeof(text), tap_samples >= 2 ? "%u%%" : "--", tap_quality);
                else rb->snprintf(text, sizeof(text), "静音 TAP");
            } else if (i == 0) rb->snprintf(text, sizeof(text), "%u BPM", bpm);
            else if (i == 1) rb->snprintf(text, sizeof(text), "%u/%u", part->beats_per_bar, part->base_beat);
            else rb->snprintf(text, sizeof(text), "%u%%", click_level);
            rb->lcd_set_foreground(C_FG); ui_center(x, 94, 196, text);
        }
        rb->lcd_set_background(C_BG); rb->lcd_set_foreground(C_DIM);
        ui_center(0, LCD_WIDTH, 220, tap_mode ? "中键打拍 右键重测 播放控音乐" : "滚轮调节 中键切项 播放启停");
    }
    rb->lcd_set_background(C_BG);
    rb->lcd_update();
}

/* Audio and UI are serviced in the plugin thread, never in the timer ISR. */
static void trigger_display(int state)
{ display_state = state; display_trigger = true; }
static void draw_display(void)
{ metronome_draw(rb->screens[SCREEN_MAIN], display_state); }

/* Tempo-map gain offsets affect clicks only, never the user's music volume. */
static void tweak_volume(int offset)
{ click_offset = MIN(12, MAX(-96, offset)); }
static unsigned int click_amplitude(void)
{
    int64_t amp;
    if (click_offset <= -96) return 0;
    amp = (int64_t)32767 * click_level / 100;
    long gain = fp_factor((long)click_offset * 65536L, 16);
    amp = amp * gain / 65536;
    return (unsigned int)MIN((int64_t)32767, MAX((int64_t)0, amp));
}
static void play_click(unsigned int frequency, unsigned int duration, bool soft)
{
    unsigned int amplitude = click_amplitude();
    if (soft) amplitude /= 2;
    if (!amplitude) return;
    /* beep_play uses BEEP and follows the existing mixer sample rate. */
    rb->beep_play(frequency, duration, amplitude);
    click_owned = true;
}
static void play_tick(void) { play_click(2200, 9, false); }
static void play_tock(void) { play_click(1500, 7, false); }
static void stop_click(void)
{
    if (click_owned) rb->beep_play(0, 0, 0);
    click_owned = false;
}

static long accel_tempo(struct part *ps, uint64_t beat_offset)
{
    int64_t delta = (int64_t)ps->accel * (int64_t)beat_offset * 4 / ps->base_beat;
    int64_t value = (int64_t)ps->bpm * 65536 + delta;
    long low = MIN(ps->bpm, ps->bpm2) * 65536L;
    long high = MAX(ps->bpm, ps->bpm2) * 65536L;
    return (long)MIN((int64_t)high, MAX((int64_t)low, value));
}

static void calc_period(void)
{
    struct part *ps = part;
    int64_t period_fp;
    unsigned int tempo = ps->bpm;
    if (ps->beat_bpm) tempo = ps->beat_bpm[bar * ps->beats_per_bar + beat];
    if (!ps->accel || ps->beat_bpm) {
        bpm = tempo;
        period_fp = (int64_t)timerfreq_div * 60 * 4 * 65536 / (tempo * ps->base_beat);
    } else {
        uint64_t offset = (uint64_t)bar * ps->beats_per_bar + beat;
        long v0 = accel_tempo(ps, offset), v1 = accel_tempo(ps, offset + 1);
        int64_t seconds_fp;
        if (labs(v1 - v0) > 256) {
            long ratio = (long)((int64_t)v1 * 65536 / v0);
            seconds_fp = (int64_t)60 * 65536 * fp16_log(ratio) / ps->accel;
        } else seconds_fp = (int64_t)60 * 4 * 65536 * 65536 / (ps->base_beat * (int64_t)v1);
        seconds_fp = MAX((int64_t)1, seconds_fp);
        bpm = (unsigned int)MIN((int64_t)400, MAX((int64_t)1,
                    ((int64_t)60 * 4 * 65536 / ps->base_beat + seconds_fp / 2) / seconds_fp));
        period_fp = (int64_t)timerfreq_div * seconds_fp;
    }
    period_fp += period_diff;
    period = (unsigned int)MAX((int64_t)1, (period_fp + 32768) / 65536);
    period_diff = (long)(period_fp - (int64_t)period * 65536);
}

static void advance_beat(void)
{
    if (++beat == part->beats_per_bar) {
        beat = 0;
        ++bar;
        if (part->bars && bar >= part->bars) {
            bar = 0;
            if (part->next) part = part->next;
            else { part = part_list; if (!loop) sound_paused = true; }
            tweak_volume(part->volume);
        } else if (bar >= 1000000) bar = 999999;
    }
    calc_period();
}

static void play_ticktock(bool audible)
{
    char pattern;
    if (beating) advance_beat();
    if (sound_paused) { beating = false; trigger_display(0); return; }
    pattern = part->pattern ? part->pattern[beat] : (beat == 0 && accent_first ? 'X' : 'x');
    if (!accent_first && pattern == 'X') pattern = 'x';
    beating = true;
    if (pattern == 'X') { if (audible) play_tick(); trigger_display(1); }
    else if (pattern == 'x') { if (audible) play_tock(); trigger_display(2); }
    else trigger_display(3);
    rb->reset_poweroff_timer();
}

static void change_volume(int delta)
{
    click_level = (unsigned int)MIN(100, MAX(0, (int)click_level + delta * 5));
    if (!click_level) stop_click();
    trigger_display(display_state);
}
static void change_bpm(int direction)
{
    part->bpm = (unsigned int)MIN(400, MAX(1, (int)part->bpm + direction));
    part->bpm2 = part->bpm;
    user_bpm = part->bpm;
    period_diff = 0;
    calc_period();
    trigger_display(display_state);
}

static void timer_callback(void)
{
    unsigned int phase, span = period;
    if (sound_paused || !span) return;
    ++minitick;
    if (minitick >= span) {
        minitick = 0; sub_index = 0; ++clock_beats;
    } else {
        phase = minitick * subdivisions / span;
        if (phase > sub_index) { sub_index = phase; ++clock_subs; }
        if (minitick == MIN(MAX(1u, span / 2), timerfreq_div / 10)) trigger_display(0);
    }
}
static void timer_lost(void)
{
    timer_owned = false;
    timer_failed = sound_paused = true;
    trigger_display(0);
}
static void metronome_pause(void)
{
    sound_paused = true;
    if (timer_owned) { rb->timer_unregister(); timer_owned = false; }
    clock_beats = clock_subs = consumed_beats = consumed_subs = 0;
    minitick = sub_index = 0;
    beating = false;
    stop_click();
    trigger_display(0);
}
static void metronome_unpause(void)
{
    if (!sound_paused || tap_mode) return;
    beating = false;
    calc_period();
    minitick = sub_index = 0;
    clock_beats = clock_subs = consumed_beats = consumed_subs = 0;
    timer_failed = false;
    sound_paused = false;
    if (!rb->timer_register(1, timer_lost, TIMER_FREQ / timerfreq_div,
                            timer_callback IF_COP(, CPU))) {
        sound_paused = timer_failed = true;
        trigger_display(0);
        return;
    }
    timer_owned = true;
    play_ticktock(true);
}

static void cleanup(void)
{
    if (cleanup_done) return;
    cleanup_done = true;
    if (fd >= 0) { rb->close(fd); fd = -1; }
    if (keyclick_owned) {
        rb->global_settings->keyclick = previous_keyclick;
        keyclick_owned = false;
    }
    metronome_pause();
    save_preferences();
    if (boost_owned) {
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
        rb->cpu_boost(false);
#endif
        boost_owned = false;
    }
    if (ui_ready) {
        rb->lcd_setfont(previous_font);
        if (ui_font >= 0) { rb->font_unload(ui_font); ui_font = -1; }
#ifdef HAVE_LCD_COLOR
        rb->lcd_set_backdrop(previous_backdrop);
#endif
        rb->lcd_set_foreground(previous_fg); rb->lcd_set_background(previous_bg);
        rb->lcd_set_drawmode(previous_drawmode);
        rb->lcd_set_viewport(previous_viewport);
        ui_ready = false;
    }
}

/* Strict, bounded parsing of the official metronome tempo-map syntax. */
static bool mp_decimal(const char *s, double *value)
{
    double n = 0.0, scale = 1.0;
    int fraction = 0, exponent = 0, sign = 1, esign = 1, digits = 0, count = 0;
    bool dot = false;
    if (*s == '-' || *s == '+') { if (*s == '-') sign = -1; s++; }
    while ((*s >= '0' && *s <= '9') || *s == '.') {
        if (++count > 24) return false;
        if (*s == '.') { if (dot) return false; dot = true; }
        else {
            n = n * 10.0 + (*s - '0');
            if (n > 1.0e18) return false;
            digits++;
            if (dot) fraction++;
        }
        s++;
    }
    if (!digits) return false;
    if (*s == 'e' || *s == 'E') {
        s++;
        if (*s == '-' || *s == '+') { if (*s == '-') esign = -1; s++; }
        if (*s < '0' || *s > '9') return false;
        while (*s >= '0' && *s <= '9') {
            exponent = exponent * 10 + (*s++ - '0');
            if (exponent > 9) return false;
        }
    }
    if (*s) return false;
    exponent = exponent * esign - fraction;
    while (exponent > 0) { scale *= 10.0; exponent--; }
    while (exponent < 0) { scale /= 10.0; exponent++; }
    n = n * scale * sign;
    if (n < -32767.0 || n > 32767.0) return false;
    *value = n;
    return true;
}

static bool parse_meter(char *token, struct part *ps)
{
    const char *end;
    unsigned int beats, base;
    if (!mp_number(token, &end, 64, &beats) || !beats || *end++ != '/' ||
        !mp_number(end, &end, 64, &base) || !base || *end || (base & (base - 1))) return false;
    ps->beats_per_bar = beats; ps->base_beat = base;
    return true;
}

static bool parse_tempo(char *token, struct part *ps)
{
    const char *end;
    unsigned int tempo;
    if (!mp_number(token, &end, 400, &tempo) || !tempo) return false;
    ps->bpm = ps->bpm2 = tempo; ps->accel = 0;
    if (*end == '-') {
        double acceleration = 0.0, n;
        char operation;
        if (!mp_number(end + 1, &end, 400, &ps->bpm2) || !ps->bpm2) return false;
        operation = *end;
        if (operation == '/' || operation == '*') {
            if (!mp_decimal(end + 1, &n) || n <= 0.0) return false;
            acceleration = operation == '/' ? 1.0 / n : n;
        } else if (operation) return false;
        else if (ps->bars) acceleration = (double)((int)ps->bpm2 - (int)ps->bpm) / ps->bars;
        if (acceleration < 0.0) acceleration = -acceleration;
        acceleration *= (double)ps->base_beat / (4.0 * ps->beats_per_bar);
        if (acceleration > 32767.0) return false;
        if (ps->bpm2 < ps->bpm) acceleration = -acceleration;
        ps->accel = (long)(acceleration * 65536.0);
        return true;
    }
    if (*end == ',') {
        size_t count = (size_t)ps->beats_per_bar * ps->bars, i;
        const char *cursor = token;
        if (!count || count > 65536 || ps->beat_bpm) return false;
        ps->beat_bpm = mem_allocate(count * sizeof(*ps->beat_bpm));
        if (!ps->beat_bpm) return false;
        for (i = 0; i < count; i++) {
            if (!mp_number(cursor, &end, 400, &tempo) || !tempo) return false;
            ps->beat_bpm[i] = tempo;
            if (i + 1 < count) { if (*end != ',') return false; cursor = end + 1; }
            else if (*end) return false;
        }
        return true;
    }
    return *end == 0;
}

static bool parse_pattern(char *token, struct part *ps)
{
    size_t i, count = rb->strlen(token);
    if (count != ps->beats_per_bar) return false;
    for (i = 0; i < count; i++)
        if (token[i] != 'X' && token[i] != 'x' && token[i] != '.') return false;
    if (!ps->pattern) ps->pattern = mem_allocate(count);
    if (!ps->pattern) return false;
    rb->memcpy(ps->pattern, token, count);
    return true;
}

static bool parse_volume(char *token, struct part *ps)
{
    double factor;
    if (!mp_decimal(token, &factor) || factor < 0.0 || factor > 4.0) return false;
    ps->volume = factor < 0.004 ? -96 : fp_rint(fp_decibels((long)(factor * 65536.0), 16));
    return true;
}

/* Check condition, set error code and bail out if violated. */
#define CHECK(a, c) if(!(a)){ errcode = c; goto parse_part_revert; }

static void parse_part(char *line, unsigned int num)
{
    char *saveptr;
    char *toktok;
    char *token[5];
    struct part *ps;
    size_t tokens = 0;
    unsigned int errcode = MERR_NOTHING;

    while (isspace((unsigned char)*line)) line++;
    /* Skip comments and empty lines quickly. */
    if(line[0] == '#' || line[0] == 0) return;

    mem_checkpoint();
    CHECK(parts < 128, MERR_OOM);
    CHECK(ps = mem_allocate(sizeof(struct part)), MERR_OOM);
    part_init(ps);

    /* Check for and store label. */
    if( (toktok = rb->strchr(line, ':')) )
    {
       size_t len = toktok-line;
       CHECK(ps->label = mem_allocate(len+1), MERR_OOM);
       rb->memcpy(ps->label, line, len);
       ps->label[len] = 0;
       line = toktok+1;
    }

    CHECK(token[0] = rb->strtok_r(line, " \t", &saveptr), MERR_MISSING);
    tokens = 1;
    /* After the optional label, there can be up to 5 tokens of interest.
       Collect them in advance to make the parser code more sane. */
    while(    tokens < 5
          && (token[tokens] = rb->strtok_r(NULL, " \t", &saveptr)) )
    {
        if(token[tokens][0] == '#')
            break;
        ++tokens;
    }

    CHECK(tokens >= 2, MERR_MISSING);
    if (tokens == 5) {
        char *extra = rb->strtok_r(NULL, " \t", &saveptr);
        CHECK(!extra || extra[0] == '#', MERR_MISSING);
    }

    /* Now try to be smart about guessing which token can be what value.
       Remember: Always parse meter before pattern or tempo! */
    {
        const char *end;
        CHECK(mp_number(token[0], &end, 1000000, &ps->bars) && !*end, MERR_MISSING);
    }
    if(tokens == 2) /* <bars> <tempo> */
    {
       CHECK(parse_tempo(token[1], ps), MERR_TEMPO);
    } else
    if(tokens == 3)
    {
        /* <bars> <meter> <tempo> */
        if(parse_meter(token[1], ps))
        {
            CHECK(parse_tempo(token[2], ps), MERR_TEMPO);
        } else
        /* <bars> <tempo> <pattern> */
        if(parse_pattern(token[2], ps))
        {
            CHECK(parse_tempo(token[1], ps), MERR_TEMPO);
        } else
        /* <bars> <tempo> <volume> */
        {
            CHECK(parse_tempo(token[1], ps), MERR_TEMPO);
            CHECK(parse_volume(token[2], ps), MERR_VOLUME);
        }
    } else
    if(tokens == 4)
    {
        /* <bars> <meter> <tempo> <pattern> */
        if(parse_meter(token[1], ps) && parse_pattern(token[3], ps))
        {
            CHECK(parse_tempo(token[2], ps), MERR_TEMPO);
        } else
        /* <bars> <tempo> <pattern> <volume> */
        if(parse_pattern(token[2], ps))
        {
            CHECK(parse_tempo(token[1], ps), MERR_TEMPO);
            CHECK(parse_volume(token[3], ps), MERR_VOLUME);
        } else
        /* <bars> <meter> <tempo> <volume> */
        {
            CHECK(parse_meter(token[1], ps), MERR_METER);
            CHECK(parse_tempo(token[2], ps), MERR_TEMPO);
            CHECK(parse_volume(token[3], ps), MERR_VOLUME);
        }
    } else
    if(tokens == 5) /* the complete set */
    {
        /* <bars> <meter> <tempo> <pattern> <volume> */
        CHECK(parse_meter(token[1], ps), MERR_METER);
        CHECK(parse_tempo(token[2], ps), MERR_TEMPO);
        CHECK(parse_pattern(token[3], ps), MERR_PATTERN);
        CHECK(parse_volume(token[4], ps), MERR_VOLUME);
    }

    if(!ps->pattern)
    {
        /* For parsed parts default to emphasize every first beat. */
        CHECK(ps->pattern = mem_allocate(ps->beats_per_bar), MERR_OOM);
        memset(ps->pattern, 'x', ps->beats_per_bar);
        ps->pattern[0] = 'X';
    }

    part_add(ps);
    return; /* all good */

    /* Remove part after some error. */
parse_part_revert:
    rb->snprintf(buffer, sizeof(buffer), "ERR %u @line %u", errcode, num);
    ++bad_parts;
    mem_reset();
}

#undef CHECK

static void step_back(void)
{
    beating = false;
    beat = 0;
    if(bar)
    {
        /* Endless parts only know position 0 to step to. */
        if(part->bars) --bar;
        else bar = 0;
    }
    else if(part->prev)
    {
        part = part->prev;
        /* This will jump to bar 0 for endless parts. */
        bar = positive(part->bars)-1;
        tweak_volume(part->volume);
    }
    /* Always calculate period for acceleration. */
    calc_period();
    minitick = period;
}

static void step_forw(void)
{
    beating = false;
    /* Stepping forward in endless part always goes to the next one, if any. */
    if(part->bars == 0 || bar+1 == part->bars)
    {
        if(part->next)
        { /* Advanced one part. */
            part = part->next;
            bar = 0;
            beat = 0;
            tweak_volume(part->volume);
        }
    }
    else { ++bar; beat = 0; }
    /* Always calculate period for acceleration. */
    calc_period();
    minitick = period;
}

static void clear_tap(void)
{
    tap_samples = tap_head = tap_sum = tap_hits = tap_bpm10 = tap_quality = 0;
    tap_last_tick = tap_flash_until = 0;
    rb->memset(tap_intervals, 0, sizeof(tap_intervals));
    trigger_display(0);
}

static void tap(void)
{
    long now = *rb->current_tick;
    unsigned long elapsed = (unsigned long)now - (unsigned long)tap_last_tick;
    unsigned int i, deviation = 0;
    if (!tap_hits || elapsed > 3u * HZ) {
        clear_tap(); tap_hits = 1; tap_last_tick = now;
    } else {
        /* Ignore button bounce without moving the preceding valid tap. */
        if (elapsed < (60u * HZ + 399) / 400) return;
        tap_last_tick = now;
        if (tap_samples == MP_TAP_WINDOW) tap_sum -= tap_intervals[tap_head];
        else tap_samples++;
        tap_intervals[tap_head] = (unsigned int)elapsed;
        tap_head = (tap_head + 1) % MP_TAP_WINDOW;
        tap_sum += (unsigned int)elapsed;
        tap_hits = MIN(9999u, tap_hits + 1);
        tap_bpm10 = (600u * HZ * tap_samples + tap_sum / 2) / tap_sum;
        for (i = 0; i < tap_samples; i++) {
            int d = (int)(tap_intervals[i] * tap_samples) - (int)tap_sum;
            deviation = MAX(deviation, (unsigned int)abs(d));
        }
        tap_quality = 100 - MIN(100u, (deviation * 100 + tap_sum / 2) / tap_sum);
    }
    tap_flash_until = (long)((unsigned long)now + MAX(1, HZ / 10));
    trigger_display(1);
    rb->reset_poweroff_timer();
}

static void set_tap_mode(bool enabled)
{
    if (tap_mode == enabled) return;
    metronome_pause();
    if (!enabled && tap_bpm10 && !track_mode) {
        user_bpm = part->bpm = part->bpm2 = MIN(400u, MAX(1u, (tap_bpm10 + 5) / 10));
        period_diff = 0;
        calc_period();
    }
    tap_mode = enabled;
    if (enabled) clear_tap();
    trigger_display(0);
}

static void reset_position(void)
{
    bool running = !sound_paused;
    metronome_pause();
    beat = bar = 0;
    period_diff = 0;
    calc_period();
    if (running) metronome_unpause();
    trigger_display(running ? 1 : 0);
}

static void modify_setting(int item, int direction)
{
    if (item == 0) set_tap_mode(!tap_mode);
    else if (item == 1 && !track_mode) {
        part->beats_per_bar = MIN(12, MAX(1, (int)part->beats_per_bar + direction));
        user_beats = part->beats_per_bar;
        reset_position();
    } else if (item == 2 && !track_mode) {
        if (direction > 0 && part->base_beat < 64) part->base_beat *= 2;
        if (direction < 0 && part->base_beat > 1) part->base_beat /= 2;
        user_base = part->base_beat;
        reset_position();
    } else if (item == 3) {
        subdivisions = MIN(4, MAX(1, (int)subdivisions + direction));
        sub_index = period ? MIN(minitick, period) * subdivisions / period : 0;
        consumed_subs = clock_subs;
    } else if (item == 4) accent_first = !accent_first;
    else if (item == 5) loop = !loop;
    trigger_display(display_state);
}

static bool handle_action(int action)
{
    int delta = 0;
    bool select = action == PLA_SELECT_REL;
    if (action == PLA_EXIT) return false;
    if (action == MP_PLAY || action == PLA_CANCEL) {
        if (tap_mode) {
            int status = rb->audio_status();
            if (status & AUDIO_STATUS_PAUSE) rb->audio_resume();
            else if (status & AUDIO_STATUS_PLAY) rb->audio_pause();
            trigger_display(display_state);
        } else if (sound_paused) metronome_unpause();
        else metronome_pause();
        return true;
    }
    if (action == MP_MENU) {
        if (ui_page == 2) ui_page = 1;
        else if (ui_page == 1 && ui_edit) ui_edit = false;
        else if (ui_page == 1) ui_page = 0;
        else ui_page = 1;
        trigger_display(display_state);
        return true;
    }
    switch (action) {
#ifdef HAVE_SCROLLWHEEL
    case PLA_SCROLL_FWD: case PLA_SCROLL_FWD_REPEAT: delta = 1; break;
    case PLA_SCROLL_BACK: case PLA_SCROLL_BACK_REPEAT: delta = -1; break;
#endif
    case PLA_UP: case PLA_UP_REPEAT: delta = -1; break;
    case PLA_DOWN: case PLA_DOWN_REPEAT: delta = 1; break;
    }
    if (ui_page == 2) return true;
    if (ui_page == 1) {
        if (delta) {
            if (ui_edit) modify_setting(ui_row, delta);
            else ui_row = (ui_row + delta + MP_MENU_ROWS) % MP_MENU_ROWS;
        }
        if (select) {
            if (ui_row == 7) return false;
            if (ui_row == 6) { ui_page = 2; ui_edit = false; }
            else if (ui_row == 0 || ui_row == 4 || ui_row == 5) modify_setting(ui_row, 1);
            else if (track_mode && (ui_row == 1 || ui_row == 2)) ui_edit = false;
            else ui_edit = !ui_edit;
        }
        if (delta || select) trigger_display(display_state);
        return true;
    }
    if (tap_mode) {
        if (action == PLA_SELECT) tap(); /* Press edge, not release or repeat. */
        else if (action == PLA_RIGHT) clear_tap();
        else if (action == PLA_LEFT) set_tap_mode(false);
        return true;
    }
    if (select) {
        ui_focus = (ui_focus + 1) % 3;
        if (track_mode && ui_focus != 2) ui_focus = 2;
        trigger_display(display_state);
    }
    if (delta) {
        if (track_mode || ui_focus == 2) change_volume(delta);
        else if (ui_focus == 1) modify_setting(1, delta);
        else change_bpm(delta);
    }
    if (action == PLA_LEFT || action == PLA_LEFT_REPEAT) {
        if (track_mode) {
            bool running = !sound_paused;
            metronome_pause(); step_back();
            if (running) metronome_unpause();
        } else if (action == PLA_LEFT) reset_position();
        trigger_display(display_state);
    }
    if (action == PLA_RIGHT || action == PLA_RIGHT_REPEAT) {
        if (track_mode) {
            bool running = !sound_paused;
            metronome_pause(); step_forw();
            if (running) metronome_unpause();
            trigger_display(display_state);
        } else if (action == PLA_RIGHT) set_tap_mode(true);
    }
    return true;
}

enum plugin_status plugin_start(const void *file)
{
    long next_redraw, next_status;
    int last_status;
    bool tap_lit = false;
    cleanup_done = timer_owned = ui_ready = app_ready = false;
    timer_failed = click_owned = boost_owned = keyclick_owned = false;
    ui_font = -1; fd = -1;
    part_list = part = NULL;
    parts = bad_parts = beat = bar = 0;
    beating = false; sound_paused = true;
    ui_page = ui_focus = ui_row = 0;
    ui_edit = tap_mode = false;
    period_diff = 0; period = minitick = sub_index = 0;
    clock_beats = clock_subs = consumed_beats = consumed_subs = 0;
    user_bpm = 120; user_beats = user_base = 4;
    subdivisions = 1; click_level = 35; accent_first = true; loop = 0;
    atexit(cleanup);
    previous_viewport = rb->lcd_set_viewport(NULL);
    {
        struct viewport *canvas = rb->lcd_set_viewport(NULL);
        previous_font = canvas ? canvas->font : FONT_UI;
    }
    previous_fg = rb->lcd_get_foreground(); previous_bg = rb->lcd_get_background();
    previous_drawmode = rb->lcd_get_drawmode();
#ifdef HAVE_LCD_COLOR
    previous_backdrop = rb->lcd_get_backdrop(); rb->lcd_set_backdrop(NULL);
#endif
    ui_ready = true;
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    rb->cpu_boost(true); boost_owned = true;
#endif
    ui_font = rb_cjk_load();
    if (ui_font < 0) {
        rb->splash(2 * HZ, "Install 16-GNU-Unifont.fnt");
        return PLUGIN_ERROR;
    }
    load_preferences(); mem_init(); clear_tap();
    if (file) {
        unsigned int line = 0;
        int length;
        fd = rb->open(file, O_RDONLY);
        if (fd < 0) { rb->splash(2 * HZ, "Cannot open tempo map"); return PLUGIN_ERROR; }
        linebuf_size = 4096;
        linebuf = mem_allocate(linebuf_size);
        if (!linebuf) return PLUGIN_ERROR;
        while ((length = rb->read_line(fd, linebuf, linebuf_size)) > 0) {
            ++line;
            if (rb->strlen(linebuf) == linebuf_size - 1) {
                /* read_line leaves the remainder of a full physical line.
                   Never interpret its tail as a separate tempo-map part. */
                ++bad_parts;
                do { length = rb->read_line(fd, linebuf, linebuf_size); }
                while (length > 0 && rb->strlen(linebuf) == linebuf_size - 1);
                if (length < 0) break;
            } else parse_part(linebuf, line);
        }
        rb->close(fd); fd = -1;
        if (length < 0) { rb->splash(2 * HZ, "Tempo map read error"); return PLUGIN_ERROR; }
        if (!parts) { rb->splash(2 * HZ, "No valid tempo-map parts"); return PLUGIN_ERROR; }
        if (bad_parts) rb->splash(HZ, "Invalid tempo-map parts skipped");
        track_mode = true; ui_focus = 2;
    } else {
        struct part *ps = mem_allocate(sizeof(struct part));
        if (!ps) return PLUGIN_ERROR;
        part_init(ps); ps->bpm = ps->bpm2 = user_bpm;
        ps->beats_per_bar = user_beats; ps->base_beat = user_base;
        part_add(ps); track_mode = false;
    }
    part = part_list; app_ready = true;
    tweak_volume(part->volume); calc_period();
    /* A song keeps playing, and opens directly into silent TAP measurement. */
    tap_mode = !track_mode && (rb->audio_status() & AUDIO_STATUS_PLAY) != 0;
    /* Software UI keyclicks share BEEP; temporarily suppress and restore. */
    previous_keyclick = rb->global_settings->keyclick;
    rb->global_settings->keyclick = 0; keyclick_owned = true;
    rb->button_clear_queue(); display_state = 0;
    draw_display(); display_trigger = false;
    next_redraw = next_status = *rb->current_tick;
    last_status = rb->audio_status();
    while (true) {
        int button, status;
        if (!sound_paused && consumed_beats != clock_beats) {
            unsigned int target = clock_beats;
            while (consumed_beats != target && !sound_paused) {
                ++consumed_beats;
                play_ticktock(consumed_beats == target);
            }
            consumed_subs = clock_subs;
        } else if (!sound_paused && consumed_subs != clock_subs) {
            consumed_subs = clock_subs;
            /* A silent pattern beat also suppresses its subdivisions. */
            if (!part->pattern || part->pattern[beat] != '.') play_click(1100, 4, true);
        }
        if (sound_paused && timer_owned) metronome_pause();
        if (timer_failed) stop_click();
        button = pluginlib_getaction(sound_paused ? MAX(1, HZ / 10) : TIMEOUT_NOBLOCK,
                                     mp_contexts, ARRAYLEN(mp_contexts));
        exit_on_usb(button);
        if (!handle_action(button)) return PLUGIN_OK;
        if (tap_mode && tap_lit != TIME_BEFORE(*rb->current_tick, tap_flash_until)) {
            tap_lit = TIME_BEFORE(*rb->current_tick, tap_flash_until);
            trigger_display(tap_lit ? 1 : 0);
        }
        if (!TIME_BEFORE(*rb->current_tick, next_status)) {
            status = rb->audio_status();
            if (status != last_status) { last_status = status; trigger_display(display_state); }
            next_status = (long)((unsigned long)*rb->current_tick + HZ);
        }
        if (display_trigger && !TIME_BEFORE(*rb->current_tick, next_redraw)) {
            display_trigger = false;
            draw_display();
            next_redraw = (long)((unsigned long)*rb->current_tick + MAX(1, HZ / 25));
        }
        rb->yield();
    }
}
