#include <stdint.h>
#include <stdarg.h>
#include "plugin.h"
#include "../core/logger.h"
#include "../core/mempool.h"
#include "../core/ui.h"
#include "a2core.h"
#include "a2video.h"

/* ============================================================
   Apple II emulator for Rockbox (UI layer)

   Layout: separate host header, native-size 09-Fixed text or
   aspect-fitted graphics, plus the existing keyboard and action hints.
   Start with all 40x24 text cells visible; SELECT opens the keyboard.
   The V cell on the 123 page returns to the complete video view.

   Keyboard: keys go into a FIFO and are fed to the Apple II
   keyboard latch when it is free. BACKSPACE sends 0x08 0x20 0x08
   so GETLN deletes the char, the space erases the glyph on the
   text page, and the second backspace removes the space from
   the GETLN buffer again.

   Apple II+ has no lowercase, so there is no lowercase page.
   ============================================================ */


   /* ---------------- logging ---------------- */
#define APPLE2_LOG_PATH "/lemon_computer_emu/logs/apple/apple2/apple2.log"
#define APPLE2_LOG_CAP  (32 * 1024)

static logger_t apple2_log;

static void log_init(void) {
    size_t cap = 0;
    /* shared with the other two emulators, see core/mempool.h */
    char *buf = le_log_buffer(APPLE2_LOG_CAP, &cap);

    if (!buf || cap == 0) {
        buf = NULL;
        cap = 0;
    }
    logger_init(&apple2_log, buf, cap, APPLE2_LOG_PATH);
}

static void apple2_log_msg(const char *fmt, ...) {
    char tmp[256];
    va_list args;

    if (!apple2_log.enabled)
        return;

    va_start(args, fmt);
    rb->vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);

    logger_log(&apple2_log, "%s\n", tmp);
}

#define LOG(fmt, ...) apple2_log_msg(fmt, ##__VA_ARGS__)

/* ============================================================
   Load ROM
   ============================================================ */
static bool load_rom(void) {
    const char* path = "/lemon_computer_emu/roms/apple/apple2/apple2.rom";
    int fd = rb->open(path, O_RDONLY);
    if (fd < 0) return false;
    off_t size = rb->ffilesize(fd);
    LOG("ROM size %ld", (long)size);
    if (size <= 0) {
        rb->close(fd);
        return false;
    }
    /* le_rom[] is the shared ROM staging area from core/mempool.h */
    uint32_t rd;
    if (size > (off_t)sizeof(le_rom)) {
        off_t offset = size - (off_t)sizeof(le_rom);
        if (rb->lseek(fd, offset, SEEK_SET) != offset) {
            rb->close(fd);
            return false;
        }
        rd = sizeof(le_rom);
    } else {
        rd = (uint32_t)size;
    }
    if (rb->read(fd, le_rom, rd) != (ssize_t)rd) {
        rb->close(fd);
        return false;
    }
    rb->close(fd);
    a2_load_rom(le_rom, rd);
    return true;
}

/* ============================================================
   Host layout; the emulated framebuffer and palette stay unchanged.
   ============================================================ */
#define VIDEO_W       A2_FB_W
#define VIDEO_H       A2_FB_H
#define VIDEO_TOP     22
#define FOOTER_TOP    (LCD_HEIGHT - 17)
#define KEY_H         12
#define KEY_ROWS      3
#define KEY_COLS      20
#define KEY_TOP       (FOOTER_TOP - KEY_ROWS * KEY_H - 3)
#define KEY_LABEL_TOP (KEY_TOP - 17)
#define KEY_TOTAL     (KEY_ROWS * KEY_COLS)
#define KB_PAGES      3

#define COLOR_BG      LCD_RGBPACK(12, 19, 29)
#define COLOR_SURFACE LCD_RGBPACK(23, 36, 51)
#define COLOR_EDGE    LCD_RGBPACK(49, 68, 86)
#define COLOR_TEXT    LCD_RGBPACK(232, 238, 242)
#define COLOR_MUTED   LCD_RGBPACK(147, 166, 181)
#define COLOR_ACCENT  LCD_RGBPACK(242, 179, 95)

/* ============================================================
   Font
   ============================================================ */
static int fixed_font_id = -1;
static int text_cell_w = 6, text_cell_h = 9;
static struct viewport *saved_viewport;
static fb_data *saved_backdrop;
static unsigned int saved_foreground, saved_background;
static int saved_drawmode, saved_font;

static enum plugin_status apple2_cleanup(enum plugin_status status) {
    logger_flush(&apple2_log);
    rb->lcd_set_viewport(NULL);
    rb->lcd_setfont(saved_font);
    if (fixed_font_id >= 0) {
        rb->font_unload(fixed_font_id);
        fixed_font_id = -1;
    }
    rb->lcd_set_drawmode(saved_drawmode);
    rb->lcd_set_foreground(saved_foreground);
    rb->lcd_set_background(saved_background);
    rb->lcd_set_backdrop(saved_backdrop);
    rb->lcd_set_viewport(saved_viewport);
    rb->button_clear_queue();
#ifdef HAVE_WHEEL_POSITION
    rb->wheel_send_events(true);
#endif
    return status;
}

static bool init_font(void) {
    fixed_font_id = rb->font_load("/.rockbox/fonts/09-Fixed.fnt");
    if (fixed_font_id >= 0) {
        struct font *font = rb->font_get(fixed_font_id);
        if (font->maxwidth != 6 || font->height != 9 || font->depth != 0) {
            rb->font_unload(fixed_font_id);
            fixed_font_id = -1;
        }
    }
    if (fixed_font_id < 0) {
        le_ui_splash(HZ * 2, "未找到有效 09-Fixed，使用系统字体");
        fixed_font_id = FONT_SYSFIXED;
    }
    struct font *font = rb->font_get(fixed_font_id);
    text_cell_w = font->maxwidth;
    text_cell_h = font->height;
    rb->lcd_setfont(fixed_font_id);
    return true;
}

/* ============================================================
   Virtual keyboard
   ============================================================ */
static int kb_page = 0;
static int kb_index = 0;
static bool video_view;
static const char * const kb_names[KB_PAGES] = { "ABC", "123", "SYM" };

static const char kb_page_upper[KEY_ROWS][KEY_COLS + 1] = {
    "ABCDEFGHIJKLMNOPQRST",
    "UVWXYZ 0123456789.,:",
    "!?\"'()[]{}+-*/<>_@#P"
};
static const char kb_page_digit[KEY_ROWS][KEY_COLS + 1] = {
    "0123456789+-*/=<>  ",
    ".,;:!?\"'()[]{}%#@&",
    "^_|~`\\            P"
};
static const char kb_page_sym[KEY_ROWS][KEY_COLS + 1] = {
    "!\"#$%&'()*+,-./:;<",
    "=>?@[\\]^_`{|}~    ",
    "                   P"
};

static const char (*kb_layouts[KB_PAGES])[KEY_COLS + 1] = {
    kb_page_upper, kb_page_digit, kb_page_sym
};

static char kb_get(int r, int c) { return kb_layouts[kb_page][r][c]; }
static int kb_cell_page(int r, int c) { return (r == 2 && c == 19); }
/* This was a NUL/no-op cell; no existing ASCII key is replaced. */
static int kb_cell_video(int r, int c) { return (kb_page == 1 && r == 0 && c == 19); }
static int kb_cell_space(int r, int c){ return (kb_page == 0
                                              && r == 1 && c == 6); }

/* ============================================================
   Key FIFO
   ============================================================ */
#define KEY_QUEUE_SIZE 256
static uint8_t key_queue[KEY_QUEUE_SIZE];
static volatile int key_q_head = 0;
static volatile int key_q_tail = 0;

static inline int key_q_empty(void) { return key_q_head == key_q_tail; }
static inline int key_q_full(void)  { return ((key_q_tail + 1) % KEY_QUEUE_SIZE)
                                          == key_q_head; }
static inline void key_q_push(uint8_t c) {
    if (!key_q_full()) {
        key_queue[key_q_tail] = c;
        key_q_tail = (key_q_tail + 1) % KEY_QUEUE_SIZE;
    }
}
static inline uint8_t key_q_pop(void) {
    if (key_q_empty()) return 0;
    uint8_t c = key_queue[key_q_head];
    key_q_head = (key_q_head + 1) % KEY_QUEUE_SIZE;
    return c;
}
static inline void key_q_clear(void) { key_q_head = key_q_tail = 0; }

/* ============================================================
   Shadow buffer for short-command detection
   ============================================================ */
static char shadow_buf[128];
static int  shadow_len = 0;
static enum plugin_status command_status;

/* ============================================================
   Playback for P / LOAD
   ============================================================ */
static char playback_buf[4096];
static int  playback_len = 0;
static int  playback_pos = 0;

/* ============================================================
   Save / Restore
   ============================================================ */
static bool save_state(void) {
    rb->mkdir("/lemon_computer_emu");
    rb->mkdir("/lemon_computer_emu/states");
    rb->mkdir("/lemon_computer_emu/states/apple");
    rb->mkdir("/lemon_computer_emu/states/apple/apple2");
    int fd = rb->open("/lemon_computer_emu/states/apple/apple2/apple2_ram.bin",
        O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    rb->write(fd, le_ram, 65536);
    uint8_t st[8];
    st[0] = a2_get_pc() & 0xFF;
    st[1] = (a2_get_pc() >> 8) & 0xFF;
    st[2] = a2_get_a();
    st[3] = a2_get_x();
    st[4] = a2_get_y();
    st[5] = a2_get_p();
    st[6] = 0;
    st[7] = 0x01;
    rb->write(fd, st, sizeof(st));
    rb->close(fd);
    return true;
}
static bool restore_state(void) {
    int fd = rb->open("/lemon_computer_emu/states/apple/apple2/apple2_ram.bin", O_RDONLY);
    if (fd < 0) return false;
    size_t size = rb->ffilesize(fd);
    if (size < 65536 + 8) { rb->close(fd); return false; }
    rb->read(fd, le_ram, 65536);
    uint8_t st[8];
    rb->read(fd, st, sizeof(st));
    rb->close(fd);
    uint16_t pc = st[0] | (st[1] << 8);
    a2_set_regs(pc, st[2], st[3], st[4], st[5]);
    return true;
}

/* ============================================================
   Program load
   ============================================================ */
static bool load_program_from_path(const char *path) {
    int fd = rb->open(path, O_RDONLY);
    if (fd < 0) return false;
    size_t size = rb->ffilesize(fd);
    if (size == 0) { rb->close(fd); return false; }
    char temp[sizeof(playback_buf)];
    if (size > sizeof(temp) - 1) size = sizeof(temp) - 1;
    rb->read(fd, temp, size);
    rb->close(fd);
    playback_len = 0;
    for (size_t i = 0; i < size && playback_len < (int)sizeof(playback_buf) - 1; i++) {
        char c = temp[i];
        if (c == '\n') playback_buf[playback_len++] = '\r';
        else if (c == '\r') { if (i + 1 >= size || temp[i + 1] != '\n') playback_buf[playback_len++] = '\r'; }
        else playback_buf[playback_len++] = c;
    }
    playback_pos = 0;
    return true;
}

/* ============================================================
   CC lookup
   ============================================================ */
static void cc_lookup(const char *abbr) {
    struct cc_entry { const char *abbr; const char *band; const char *name; };
    static const struct cc_entry table[] = {
        {"KSM","Poppin'Party","Toyama Kasumi"},
        {"ARS","Poppin'Party","Ichigaya Arisa"},
        {"SAYA","Poppin'Party","Yamabuki Saaya"},
        {"OTAE","Poppin'Party","Hanazono Tae"},
        {"RIMI","Poppin'Party","Ushigome Rimi"},
        {"KKR","Hello, Happy World!","Tsurumaki Kokoro"},
        {"MSK","Hello, Happy World!","Okusawa Misaki"},
        {"HGM","Hello, Happy World!","Kitazawa Hagumi"},
        {"KN","Hello, Happy World!","Matsubara Kanon"},
        {"KOR","Hello, Happy World!","Seta Kaoru"},
        {"MOCA","Afterglow","Aoba Moca"},
        {"HMR","Afterglow","Uehara Himari"},
        {"TSUGU","Afterglow","Hazawa Tsugumi"},
        {"RAN","Afterglow","Mitake Ran"},
        {"SOYA","Afterglow","Udagawa Tomoe"},
        {"CST","Pastel*Palettes","Shirasagi Chisato"},
        {"HINA","Pastel*Palettes","Hikawa Hina"},
        {"EVE","Pastel*Palettes","Wakamiya Eve"},
        {"MAYA","Pastel*Palettes","Yamato Maya"},
        {"AYA","Pastel*Palettes","Maruyama Aya"},
        {"YKN","Roselia","Minato Yukina"},
        {"LISA","Roselia","Imai Lisa"},
        {"RINRIN","Roselia","Shirokane Rinko"},
        {"AKO","Roselia","Udagawa Ako"},
        {"SAYO","Roselia","Hikawa Sayo"},
        {"MSR","Morfonica","Kurata Mashiro"},
        {"TOKO","Morfonica","Kirigaya Touko"},
        {"NNM","Morfonica","Hiromachi Nanami"},
        {"TKS","Morfonica","Futaba Tsukushi"},
        {"RUI","Morfonica","Yashio Rui"},
        {"CHUCHU","RAISE A SUILEN","Tamade Chiyu"},
        {"PAREO","RAISE A SUILEN","Nyubara Reona"},
        {"MASKING","RAISE A SUILEN","Satou Masuki"},
        {"LAYER","RAISE A SUILEN","Wakana Rei"},
        {"LOCK","RAISE A SUILEN","Asahi Rokka"},
        {"ANON","MyGO!!!!!","Chihaya Anon"},
        {"TOMO","MyGO!!!!!","Takamatsu Tomori"},
        {"TAKI","MyGO!!!!!","Shiina Taki"},
        {"SOYO","MyGO!!!!!","Nagasaki Soyo"},
        {"RANA","MyGO!!!!!","Kaname Raana"},
    };
    for (unsigned i = 0; i < sizeof(table)/sizeof(table[0]); i++) {
        if (rb->strcasecmp(abbr, table[i].abbr) == 0) {
            char out[128];
            rb->snprintf(out, sizeof(out), "%s - %s", table[i].band,
                         table[i].name);
            le_ui_splash(HZ * 3, out);
            return;
        }
    }
    le_ui_splash(HZ * 2, "未找到这个角色缩写");
}

/* ============================================================
   Erase the typed command from the Apple II screen
   ============================================================ */
static void erase_typed(void) {
    for (int i = 0; i < shadow_len; i++) {
        key_q_push(0x08);
        key_q_push(0x20);
        key_q_push(0x08);
    }
    shadow_len = 0;
}

/* ============================================================
   Handle PLAY / short commands
   ============================================================ */
static bool handle_play(void) {
    shadow_buf[shadow_len] = '\0';
    if (shadow_len == 1 && shadow_buf[0] == 'S') {
        erase_typed();
        if (save_state()) le_ui_splash(HZ, "状态已保存");
        else              le_ui_splash(HZ, "保存失败");
        return false;
    }
    if (shadow_len == 1 && shadow_buf[0] == 'R') {
        erase_typed();
        if (restore_state()) le_ui_splash(HZ, "状态已恢复");
        else                 le_ui_splash(HZ, "没有可用存档");
        return false;
    }
    if (shadow_len == 1 && shadow_buf[0] == 'P') {
        erase_typed();
        if (load_program_from_path("/lemon_computer_emu/programs/apple/apple2/apple2_program.txt"))
            le_ui_splash(HZ, "正在载入程序");
        else
            le_ui_splash(HZ, "未找到程序文件");
        return false;
    }
    if (shadow_len > 2 && shadow_buf[0] == 'P' &&
        shadow_buf[1] == ' ') {
        char path[128];
        rb->snprintf(path, sizeof(path), "/lemon_computer_emu/programs/apple/apple2/%s", shadow_buf +
            2);
        erase_typed();
        if (load_program_from_path(path)) le_ui_splash(HZ, "正在载入程序");
        else                              le_ui_splash(HZ, "未找到程序文件");
        return false;
    }
    if (shadow_len == 2 && shadow_buf[0] == 'L' && shadow_buf[1]
        == 'P') {
        erase_typed();
        DIR* dir = rb->opendir("/lemon_computer_emu/programs/apple/apple2");
        if (dir) {
            for (int i = 0x400; i < 0x800; i++) le_ram[i] = 0xA0;
            int row = 0;
            struct dirent *entry;
            while ((entry = rb->readdir(dir)) != NULL && row < 23)
            {
                if (entry->d_name[0] == '.') continue;
                int lb = ((row & 0x07) << 7) | (((row >> 3)
                         & 3) * 0x28);
                int len = rb->strlen(entry->d_name);
                if (len > 40) len = 40;
                for (int i = 0; i < len; i++)
                    le_ram[0x400 + lb + i] = (uint8_t)entry->d_name[i] |
                                             0x80;
                row++;
            }
            rb->closedir(dir);
        } else {
            le_ui_splash(HZ * 2, "找不到程序目录");
        }
        return false;
    }
    if (shadow_len == 1 && shadow_buf[0] == 'A') {
        erase_typed();
        le_ui_splash(HZ * 3, "Rockbox 的 Apple II 模拟器");
        return false;
    }
    if (shadow_len == 1 && shadow_buf[0] == 'H') {
        erase_typed();
        static const char * const lines[] = {
            "Apple II 操作指南", "输入命令后按播放键确认。", "",
            "滚轮选键，中键输入。", "PG 或 > 切换三页键盘。",
            "SP 或 _ 输入空格。", "左键退格；右键复位。",
            "123 页右上角 V：完整视频。", "视频视图中键打开键盘。",
            "文字使用 09-Fixed 原尺寸。", "键盘视图文字跟随光标。", "",
            "S：保存；R：恢复存档。", "P：加载默认文本程序。",
            "P 文件名：加载指定程序。", "LP：列出全部程序。",
            "A：关于；H：帮助。", "RST：复位；EX：退出。",
            "B：BanG Dream! 彩蛋。", "CC 缩写：查询角色。",
            "菜单键直接返回电脑列表。"
        };
#ifdef HAVE_WHEEL_POSITION
        rb->wheel_send_events(true);
#endif
        command_status = le_ui_help(lines, sizeof(lines) / sizeof(lines[0]));
#ifdef HAVE_WHEEL_POSITION
        rb->wheel_send_events(false);
#endif
        return false;
    }
    if (shadow_len == 3 && shadow_buf[0] == 'R' && shadow_buf[1]
        == 'S' && shadow_buf[2] == 'T') {
        erase_typed();
        a2_reset();
        key_q_clear();
        playback_pos = playback_len = 0;
        le_ui_splash(HZ, "已复位");
        return false;
    }
    if (shadow_len == 2 && shadow_buf[0] == 'E' && shadow_buf[1]
        == 'X') {
        erase_typed();
        return true;
    }
    if (shadow_len == 1 && shadow_buf[0] == 'B') {
        erase_typed();
        le_ui_splash(HZ * 2, "Yes! BanG Dream!");
        return false;
    }
    if (shadow_len >= 2 && shadow_buf[0] == 'C' &&
        shadow_buf[1] == 'C') {
        int i = 2;
        while (i < shadow_len && shadow_buf[i] == ' ') i++;
        erase_typed();
        cc_lookup(shadow_buf + i);
        return false;
    }
    key_q_push('\r');
    shadow_len = 0;
    return false;
}

/* ============================================================
   UI
   ============================================================ */
/* Host labels use the shared CJK font; keys and video stay ASCII. */
static void text_at(int x, int y, const char *text, unsigned int color) {
    rb->lcd_set_foreground(color);
    rb->lcd_set_drawmode(DRMODE_FG);
    le_ui_putsxy(x, y, text);
    rb->lcd_set_drawmode(DRMODE_SOLID);
}

static void box(int x, int y, int w, int h, unsigned int color) {
    rb->lcd_set_foreground(color);
    rb->lcd_fillrect(x, y, w, h);
}

static void draw_status(void) {
    char buf[64];
    const char *mode = a2_sw_text ? "TEXT" : a2_sw_hires ? "HIRES" : "LORES";
    text_at(6, 5, "APPLE II", COLOR_ACCENT);
    if (video_view && a2_sw_text)
        text_at(64, 5, "中键:键盘", COLOR_MUTED);
    rb->snprintf(buf, sizeof(buf), "%s%s PC:%04X", mode,
                 !a2_sw_text && a2_sw_mixed ? "+M" : "", a2_get_pc());
    text_at(LCD_WIDTH - 6 - le_ui_width(buf), 5, buf, COLOR_MUTED);
    box(6, 19, LCD_WIDTH - 12, 1, COLOR_EDGE);
}

static void draw_keyboard(void) {
    int r, c;
    char heading[64];
    const char *hint = kb_page == 1 ? "V视频 中键打开" : "左删 右复位 H帮助";
    rb->snprintf(heading, sizeof(heading), "键盘 %s %d/3", kb_names[kb_page],
                 kb_page + 1);
    text_at(6, KEY_LABEL_TOP, heading, COLOR_ACCENT);
    /* Shorten labels for the 220px screen instead of overlapping them. */
    if (le_ui_width(heading) + le_ui_width(hint) + 20 > LCD_WIDTH)
        hint = "左删 右复位";
    text_at(LCD_WIDTH - 6 - le_ui_width(hint), KEY_LABEL_TOP, hint, COLOR_MUTED);
    rb->lcd_setfont(fixed_font_id);
    for (r = 0; r < KEY_ROWS; r++) {
        int ly = KEY_TOP + r * KEY_H;
        for (c = 0; c < KEY_COLS; c++) {
            char label[4];
            int lx = 6 + c * (LCD_WIDTH - 12) / KEY_COLS;
            int cw = 6 + (c + 1) * (LCD_WIDTH - 12) / KEY_COLS - lx;
            bool sel = (r * KEY_COLS + c == kb_index);
            int tw;
            if (kb_cell_page(r, c)) {
                rb->strlcpy(label, cw < 12 ? ">" : "PG", sizeof(label));
            } else if (kb_cell_space(r, c)) {
                rb->strlcpy(label, cw < 12 ? "_" : "SP", sizeof(label));
            } else if (kb_cell_video(r, c)) {
                rb->strlcpy(label, "V", sizeof(label));
            } else {
                char ch = kb_get(r, c);
                label[0] = ch ? ch : ' ';
                label[1] = '\0';
            }
            box(lx, ly, cw - 1, KEY_H - 1,
                sel ? COLOR_ACCENT : COLOR_SURFACE);
            rb->lcd_set_foreground(sel ? COLOR_BG : COLOR_TEXT);
            rb->lcd_set_drawmode(DRMODE_FG);
            tw = rb->font_getstringsize((const unsigned char *)label,
                                        NULL, NULL, fixed_font_id);
            rb->lcd_putsxy(lx + (cw - 1 - tw) / 2, ly + 1,
                           (const unsigned char *)label);
            rb->lcd_set_drawmode(DRMODE_SOLID);
        }
    }
}

/* Read the actual Apple II text page, never a scaled bitmap of its glyphs.
 * The II+ has 64 glyphs: bits 0..5 select @.._ / space..?, while bits
 * 6..7 select inverse, flashing or normal video, not lowercase ASCII. */
static void draw_text_rows(int first_row, int rows, int y) {
    int base = a2_sw_page2 ? 0x0800 : 0x0400;
    int x = (LCD_WIDTH - 40 * text_cell_w) / 2;
    bool flash_inverse = ((*rb->current_tick / (HZ / 4)) & 1) != 0;
    unsigned int phosphor = LCD_RGBPACK(8, 252, 120);
    rb->lcd_setfont(fixed_font_id);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    for (int row = first_row; row < first_row + rows; row++) {
        int offset = ((row & 7) << 7) | ((row >> 3) * 0x28);
        for (int col = 0; col < 40; ) {
            int start = col, len = 0;
            unsigned char glyphs[41];
            uint8_t b = le_ram[base + offset + col];
            bool inverse = b < 0x40 || (b < 0x80 && flash_inverse);
            /* Batch equal attributes into runs to keep iPod redraws cheap. */
            do {
                glyphs[len++] = a2_text_char(b);
                if (++col == 40) break;
                b = le_ram[base + offset + col];
            } while (inverse == (b < 0x40 || (b < 0x80 && flash_inverse)));
            glyphs[len] = 0;
            rb->lcd_set_foreground(inverse ? LCD_RGBPACK(0, 0, 0) : phosphor);
            rb->lcd_set_background(inverse ? phosphor : LCD_RGBPACK(0, 0, 0));
            rb->lcd_putsxy(x + start * text_cell_w,
                           y + (row - first_row) * text_cell_h, glyphs);
        }
    }
    rb->lcd_set_background(COLOR_BG);
}

static void draw_video(void) {
    int bottom = video_view ? FOOTER_TOP - 3 : KEY_LABEL_TOP - 3;
    int available, width, height, x, y;
    if (a2_sw_text) {
        /* 09-Fixed is 6x9: all 40x24 cells fit at 240x216. The full
         * text view uses the footer area too, keeping the host header. */
        if (video_view)
            bottom = LCD_HEIGHT;
        available = bottom - VIDEO_TOP;
        int rows = available / text_cell_h;
        if (rows > 24) rows = 24;
        if (rows <= 0) return;
        /* Monitor CV ($25) keeps the input line visible with the keyboard.
         * The complete view always displays every row of the text page. */
        int first = (int)le_ram[0x25] - rows + 1;
        if (first < 0) first = 0;
        if (first > 24 - rows) first = 24 - rows;
        y = VIDEO_TOP + (available - rows * text_cell_h) / 2;
        draw_text_rows(first, rows, y);
        return;
    }

    bool mixed = a2_sw_mixed != 0;
    int source_h = mixed ? 160 : VIDEO_H;
    int text_y = bottom - 4 * text_cell_h;
    if (mixed)
        bottom = text_y;
    available = bottom - VIDEO_TOP;
    width = LCD_WIDTH < VIDEO_W ? LCD_WIDTH : VIDEO_W;
    height = width * source_h / VIDEO_W;
    if (available <= 0 || width <= 0)
        return;
    if (height > available) {
        height = available;
        width = height * VIDEO_W / source_h;
    }
    if (width <= 0 || height <= 0)
        return;
    a2_render_video();
    /* Graphics keep their existing source colors. In mixed mode, sample
     * only the 160 graphic lines; draw the four text rows independently
     * with the same native-size font as TEXT, without dropping strokes. */
    if (width != VIDEO_W || height != source_h) {
        for (y = 0; y < height; y++) {
            int source = (y * source_h / height) * VIDEO_W;
            for (x = 0; x < width; x++)
                le_fb[y * width + x] = le_fb[source + x * VIDEO_W / width];
        }
    }
    x = (LCD_WIDTH - width) / 2;
    y = VIDEO_TOP + (available - height) / 2;
    if (x > 0) {
        rb->lcd_set_foreground(COLOR_EDGE);
        rb->lcd_drawrect(x - 1, y - 1, width + 2, height + 2);
    }
    rb->lcd_bitmap_part(le_fb, 0, 0, width, x, y, width, height);
    if (mixed)
        draw_text_rows(20, 4, text_y);
}

static void draw_ui(void) {
    const char *hint;
    rb->lcd_set_viewport(NULL);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_background(COLOR_BG);
    rb->lcd_clear_display();
    draw_status();
    draw_video();
    if (video_view) {
        hint = "中键打开键盘 菜单返回列表";
    } else {
        draw_keyboard();
        hint = "滚轮选键 中键输入 播放确认 菜单返回";
        if (le_ui_width(hint) > LCD_WIDTH - 12)
            hint = "滚轮选 中键输 播放确认 菜单";
    }
    if (!(video_view && a2_sw_text)) {
        box(6, FOOTER_TOP - 2, LCD_WIDTH - 12, 1, COLOR_EDGE);
        text_at(6, FOOTER_TOP, hint, COLOR_MUTED);
    }
    rb->lcd_update();
}

/* ============================================================
   Plugin entry
   ============================================================ */
#ifdef HAVE_WHEEL_POSITION
static int last_wheel = -1;
#endif

enum plugin_status apple2_run(const void *parameter) {
    (void)parameter;
    saved_viewport = rb->lcd_set_viewport(NULL);
    /* Save the default viewport we draw into, even if the caller used another. */
    struct viewport *lcd_vp = rb->lcd_set_viewport(NULL);
    saved_font = lcd_vp ? lcd_vp->font : FONT_UI;
    saved_foreground = rb->lcd_get_foreground();
    saved_background = rb->lcd_get_background();
    saved_drawmode = rb->lcd_get_drawmode();
    saved_backdrop = rb->lcd_get_backdrop();
    rb->lcd_set_backdrop(NULL);
    rb->button_clear_queue();
    log_init();

#ifdef HAVE_WHEEL_POSITION
    last_wheel = -1;
    rb->wheel_send_events(false);
#endif

    LOG("=== Apple II START ===");

    if (!init_font()) {
        return apple2_cleanup(PLUGIN_ERROR);
    }

    /* the RAM image is shared with the other emulators, so wipe whatever
       the previously run machine left behind before loading the ROM */
    le_ram_clear();

    if (!load_rom()) {
        le_ui_splash(HZ * 2, "未找到 ROM 文件");
        return apple2_cleanup(PLUGIN_ERROR);
    }

    a2_init(&apple2_log);
    a2_reset();
    shadow_len = 0;
    command_status = PLUGIN_OK;
    kb_page = kb_index = 0;
    /* Start with every text row visible at native font size. */
    video_view = true;
    playback_len = playback_pos = 0;
    key_q_clear();

    int btn;
    while (1) {
        if (a2_kbd_key == 0 && !key_q_empty()) {
            a2_press_key(key_q_pop());
        }
        if (a2_kbd_key == 0 && playback_pos < playback_len &&
            key_q_empty()) {
            a2_press_key(playback_buf[playback_pos++]);
        }

        for (int i = 0; i < 3000; i++) {
            if (!a2_step()) break;
        }

#ifdef HAVE_WHEEL_POSITION
        int wheel = rb->wheel_status();
        if (!video_view && wheel >= 0 && last_wheel >= 0) {
            int delta = wheel - last_wheel;
            if (delta < -48) delta += 96;
            else if (delta > 48) delta -= 96;
            if (delta >= 2) {
                kb_index += delta / 2;
                if (kb_index >= KEY_TOTAL) kb_index -= KEY_TOTAL;
            } else if (delta <= -2) {
                kb_index += delta / 2;
                if (kb_index < 0) kb_index += KEY_TOTAL;
            }
        }
        last_wheel = wheel;
#endif

        while ((btn = rb->button_get(false)) != 0) {
            if (btn & BUTTON_REL) continue;
            if (btn & BUTTON_REPEAT) continue;
            if (rb->default_event_handler(btn) == SYS_USB_CONNECTED)
                return apple2_cleanup(PLUGIN_USB_CONNECTED);

            if (btn == BUTTON_MENU) {
                LOG("=== Apple II EXIT ===");
                return apple2_cleanup(PLUGIN_OK);
            }
            if (btn == BUTTON_PLAY) {
                if (handle_play()) {
                    return apple2_cleanup(PLUGIN_OK);
                }
                if (command_status != PLUGIN_OK)
                    return apple2_cleanup(command_status);
#ifdef HAVE_WHEEL_POSITION
                last_wheel = -1;
#endif
            } else if (btn == BUTTON_SELECT) {
                int r = kb_index / KEY_COLS;
                int c = kb_index % KEY_COLS;
                if (video_view) {
                    video_view = false;
                } else if (kb_cell_video(r, c)) {
                    video_view = true;
                } else if (kb_cell_page(r, c)) {
                    kb_page = (kb_page + 1) % KB_PAGES;
                } else if (kb_cell_space(r, c)) {
                    key_q_push(' ');
                    if (shadow_len < (int)sizeof(shadow_buf) - 1)
                        shadow_buf[shadow_len++] = ' ';
                } else {
                    char ch = kb_get(r, c);
                    if (ch) {
                        key_q_push(ch);
                        if (shadow_len < (int)sizeof(shadow_buf) - 1)
                            shadow_buf[shadow_len++] = ch;
                    }
                }
            } else if (btn == BUTTON_LEFT) {
                key_q_push(0x08);
                key_q_push(0x20);
                key_q_push(0x08);
                if (shadow_len > 0) shadow_len--;
            } else if (btn == BUTTON_RIGHT) {
                key_q_clear();
                playback_pos = playback_len = 0;
                shadow_len = 0;
                a2_reset();
            } else if (btn == BUTTON_SCROLL_FWD) {
                if (video_view) continue;
                kb_index++;
                if (kb_index >= KEY_TOTAL) kb_index = 0;
            } else if (kb_index >= 0 && btn == BUTTON_SCROLL_BACK) {
                if (video_view) continue;
                kb_index--;
                if (kb_index < 0) kb_index = KEY_TOTAL - 1;
            }
        }

        draw_ui();
        rb->yield();
    }
}
