#include <stdint.h>
#include <stdarg.h>
#include "plugin.h"
#include "../core/logger.h"
#include "../core/mempool.h"
#include "../core/ui.h"
#include "t80core.h"
#include "t80video.h"

/* ============================================================
   TRS-80 Model I / III (Level II) emulator for Rockbox (UI layer)

   Layout (320x240):
     0   - 30   machine title and live CPU status
     30  - 158  TRS-80 video (64x16 chars, original 5x7 glyphs)
     161 - 187  keyboard heading and a separate ASCII input line
     187 - 223  virtual keyboard (3 rows x 20 cols, 10-Fixed)
     223 - 240  host operation hints
   Only empty video scanlines are compacted on a 320x240 display.

   Keyboard: virtual keys (including shifted symbols such as ! " ( )
   ) are turned straight into matrix presses during replay.  The
   TRS-80 keyboard is memory-mapped at $3800-$3BFF and is scanned by
   the ROM driver; while a key is held its row bit reads 1 ("pressed
   = set", matching the real hardware).  PLAY submits the typed text,
   LEFT backspaces, RIGHT resets, MENU exits.
   ============================================================ */


/* ---------------- logging ----------------
   The framebuffer is a static array shared with the Apple II renderer
   (core/mempool.h), so the plugin buffer is free and the log can use
   the same shared scratch area as the other two emulators. */
#define TRS80_LOG_PATH "/lemon_computer_emu/logs/tandy/trs80/trs80.log"
#define TRS80_LOG_CAP  (32 * 1024)

static logger_t trs80_log;

static void log_init(void) {
    size_t cap = 0;
    char* buf = le_log_buffer(TRS80_LOG_CAP, &cap);

    if (!buf || cap == 0) {
        buf = NULL;
        cap = 0;
    }
    logger_init(&trs80_log, buf, cap, TRS80_LOG_PATH);
}

static void trs80_log_msg(const char* fmt, ...) {
    char tmp[256];
    va_list args;

    if (!trs80_log.enabled)
        return;

    va_start(args, fmt);
    rb->vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);

    logger_log(&trs80_log, "%s\n", tmp);
}

#define LOG(fmt, ...) trs80_log_msg(fmt, ##__VA_ARGS__)

/* ============================================================
   Load ROMs (paths unchanged)
   ============================================================ */
#define ROM_A_PATH  "/lemon_computer_emu/roms/tandy/trs80/rom_a_L2_v13.bin"
#define ROM_B_PATH  "/lemon_computer_emu/roms/tandy/trs80/rom_b_L2_v13.bin"
#define SAVE_PATH   "/lemon_computer_emu/states/tandy/trs80/state.bin"
#define PROG_DIR    "/lemon_computer_emu/programs/tandy/trs80"
#define PROG_DEFAULT "/lemon_computer_emu/programs/tandy/trs80/TRS80_PROGRAM.txt"

/* The video framebuffer is the shared le_fb[] array from
   core/mempool.c (also used by the Apple II renderer), so no part of
   the plugin buffer has to be reserved any more. */
static void t80_video_setup(void) {
    t80_video_init(le_fb);
}

/* ROM images are staged in the shared le_rom[] area, see core/mempool.h */
#define ROM_A_SIZE 0x2000
#define ROM_B_SIZE 0x1000
#define ROM_A_BUF  (le_rom)
#define ROM_B_BUF  (le_rom + ROM_A_SIZE)

static bool load_roms(void) {
    int fd = rb->open(ROM_A_PATH, O_RDONLY);
    if (fd < 0) { LOG("ROM A open failed"); return false; }
    off_t s = rb->ffilesize(fd);
    if (s < (off_t)ROM_A_SIZE) {
        LOG("ROM A too small: %d", (int)s);
        rb->close(fd);
        return false;
    }
    if (rb->read(fd, ROM_A_BUF, ROM_A_SIZE) != (ssize_t)ROM_A_SIZE) {
        rb->close(fd);
        return false;
    }
    rb->close(fd);

    fd = rb->open(ROM_B_PATH, O_RDONLY);
    if (fd < 0) { LOG("ROM B open failed"); return false; }
    s = rb->ffilesize(fd);
    if (s < (off_t)ROM_B_SIZE) {
        LOG("ROM B too small: %d", (int)s);
        rb->close(fd);
        return false;
    }
    if (rb->read(fd, ROM_B_BUF, ROM_B_SIZE) != (ssize_t)ROM_B_SIZE) {
        rb->close(fd);
        return false;
    }
    rb->close(fd);

    trs80_load_rom_a(ROM_A_BUF, ROM_A_SIZE);
    trs80_load_rom_b(ROM_B_BUF, ROM_B_SIZE);
    LOG("TRS-80 Level II v1.3 ROMs loaded");
    return true;
}

/* ============================================================
   Host UI: match the Altair palette; emulated phosphor stays untouched.
   All host regions are reserved before fitting the video into its area.
   ============================================================ */
#define VIDEO_W       320
#define VIDEO_TOP     30
#define VIDEO_H       192
#define VIDEO_ROW_H   8
#define VIDEO_ROWS    16
#define VIDEO_COMPACT_H (VIDEO_ROWS * VIDEO_ROW_H)
#define KEY_H         12
#define KEY_ROWS      3
#define KEY_COLS      20
#define KEY_TOTAL     (KEY_ROWS * KEY_COLS)
#define KB_PAGES      3
#define FOOTER_TOP    (LCD_HEIGHT - 17)
#define KEY_TOP       (FOOTER_TOP - KEY_ROWS * KEY_H)
#define INPUT_TOP     (KEY_TOP - 10)
#define KEY_TITLE_TOP (INPUT_TOP - 16)
#define VIDEO_BOTTOM  (KEY_TITLE_TOP - 2)

#define COLOR_BG      LCD_RGBPACK(12, 19, 29)
#define COLOR_SURFACE LCD_RGBPACK(23, 36, 51)
#define COLOR_EDGE    LCD_RGBPACK(49, 68, 86)
#define COLOR_TEXT    LCD_RGBPACK(232, 238, 242)
#define COLOR_MUTED   LCD_RGBPACK(147, 166, 181)
#define COLOR_ACCENT  LCD_RGBPACK(242, 179, 95)
#define COLOR_GREEN   LCD_RGBPACK(112, 219, 165)

/* 10-Fixed is only for the ASCII virtual keys, never for host CJK text. */
static int fixed_font_id = -1;
static fb_data *saved_backdrop;
static struct viewport *saved_viewport;
static unsigned int saved_foreground, saved_background;
static int saved_drawmode;

static enum plugin_status trs80_cleanup(enum plugin_status status) {
    logger_flush(&trs80_log);
    rb->lcd_set_viewport(NULL);
    rb->lcd_setfont(FONT_UI);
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
    fixed_font_id = rb->font_load("/.rockbox/fonts/10-Fixed.fnt");
    if (fixed_font_id < 0) {
        le_ui_splash(HZ * 2, "找不到 10-Fixed.fnt 字体");
        return false;
    }
    rb->lcd_setfont(fixed_font_id);
    return true;
}

/* ============================================================
   Virtual keyboard (3 pages, mirrors apple2)
   ============================================================ */
static int kb_page = 0;
static int kb_index = 0;

static const char kb_page_main[KEY_ROWS][KEY_COLS + 1] = {
    "ABCDEFGHIJKLMNOPQRST",
    "UVWXYZ 0123456789.,:",
    "@()*+<=>?_!\"#$%&'/;P"
};
static const char kb_page_digit[KEY_ROWS][KEY_COLS + 1] = {
    "0123456789+-*/=<>  ",
    ".,;:!?@_\"#$%&'()  ",
    "                   P"
};
static const char kb_page_sym[KEY_ROWS][KEY_COLS + 1] = {
    "!\"#$%&'()*+<=>?@ , ",
    "0123456789-./:;_=?  ",
    "                   P"
};

static const char (*kb_layouts[KB_PAGES])[KEY_COLS + 1] = {
    kb_page_main, kb_page_digit, kb_page_sym
};

static char kb_get(int r, int c) { return kb_layouts[kb_page][r][c]; }
static int  kb_cell_page(int r, int c) { return (r == KEY_ROWS - 1 && c == KEY_COLS - 1); }

/* ============================================================
   Char -> matrix (row/bit/shift), using the real TRS-80 Model I
   keyboard shift layout.  See t80core.h for the matrix rows.
   ============================================================ */
static bool char_to_matrix_ex(char ch, int* row, int* bit, bool* shift) {
    *shift = false;
    if (ch == '\r' || ch == '\n') { *row = 6; *bit = 0; return true; }  /* ENTER */
    if (ch == ' ')                { *row = 6; *bit = 7; return true; }  /* SPACE */

    /* shifted digits: 0..9 -> _ ! " # $ % & ' ( )  (underscore key for 0) */
    static const char shifted_digits[] = "_!\"#$%&'";
    for (int i = 0; i < 8; i++) {
        if (ch == shifted_digits[i]) { *row = 4; *bit = i; *shift = true; return true; }
    }
    if (ch == '(') { *row = 5; *bit = 0; *shift = true; return true; }  /* 8 key */
    if (ch == ')') { *row = 5; *bit = 1; *shift = true; return true; }  /* 9 key */
    if (ch == '*') { *row = 5; *bit = 2; *shift = true; return true; }  /* ':' key */
    if (ch == '+') { *row = 5; *bit = 3; *shift = true; return true; }  /* ';' key */
    if (ch == '<') { *row = 5; *bit = 4; *shift = true; return true; }  /* ',' key */
    if (ch == '=') { *row = 5; *bit = 5; *shift = true; return true; }  /* '-' key */
    if (ch == '>') { *row = 5; *bit = 6; *shift = true; return true; }  /* '.' key */
    if (ch == '?') { *row = 5; *bit = 7; *shift = true; return true; }  /* '/' key */

    /* ordinary keys: @ A-Z 0-9 : ; , - . / */
    static const char row0[] = "@ABCDEFG";
    static const char row1[] = "HIJKLMNO";
    static const char row2[] = "PQRSTUVW";
    static const char row3[] = "XYZ";
    static const char row4[] = "01234567";
    static const char row5[] = "89:;,-./";
    for (int i = 1; i <= 7; i++) if (ch == row0[i]) { *row = 0; *bit = i; return true; }
    if (ch == '@') { *row = 0; *bit = 0; return true; }
    for (int i = 0; i < 8; i++) if (ch == row1[i]) { *row = 1; *bit = i; return true; }
    for (int i = 0; i < 8; i++) if (ch == row2[i]) { *row = 2; *bit = i; return true; }
    for (int i = 0; i < 3; i++) if (ch == row3[i]) { *row = 3; *bit = i; return true; }
    for (int i = 0; i < 8; i++) if (ch == row4[i]) { *row = 4; *bit = i; return true; }
    for (int i = 0; i < 8; i++) if (ch == row5[i]) { *row = 5; *bit = i; return true; }

    return false;
}

/* ============================================================
   input_buf + replay (matrix pokes)
   ============================================================ */
static char input_buf[128];
static int  input_len = 0;
static enum plugin_status command_status;

static char replay_buf[4096];
static int  replay_len = 0;
static int  replay_pos = -1;
/* 40 ms pressed/released at the Model I clock; enough for ROM debounce.
   A line terminator gets extra release time while BASIC parses the line. */
#define TRS80_CLOCK_HZ 1774080
#define REPLAY_KEY_CYCLES (TRS80_CLOCK_HZ / 25)
static int  replay_cycles = 0;

static char lp_lines[2][64];
static int  lp_timer = 0;

/* Rebuild the keyboard matrix from the current hold state.
   NOTE: rows idle at 0x00; a held key sets its bit (matches real HW). */
static void rebuild_keyboard(void) {
    for (int i = 0; i < 8; i++) trs_kb_row[i] = 0x00;

    if (replay_pos >= 0 && replay_pos < replay_len && replay_cycles > 0) {
        int r, b;
        bool sh;
        if (char_to_matrix_ex(replay_buf[replay_pos], &r, &b, &sh)) {
            trs_kb_row[r] |= (uint8_t)(1 << b);
            if (sh) trs_kb_row[7] |= (uint8_t)(1 << 0);
        }
    }
}

static void start_replay(void) {
    if (replay_len == 0) return;
    replay_pos = 0;
    replay_cycles = REPLAY_KEY_CYCLES;
    rebuild_keyboard();
}

static void step_replay(int cycles) {
    if (replay_pos < 0) return;
    if (replay_cycles < 0) {
        replay_cycles += cycles;
        if (replay_cycles >= 0) {
            replay_cycles = REPLAY_KEY_CYCLES;
            rebuild_keyboard();
        }
    } else {
        replay_cycles -= cycles;
        if (replay_cycles <= 0) {
            bool newline = replay_buf[replay_pos] == '\r';
            for (int i = 0; i < 8; i++) trs_kb_row[i] = 0;
            if (++replay_pos >= replay_len) {
                replay_len = 0;
                replay_pos = -1;
            } else {
                replay_cycles = -REPLAY_KEY_CYCLES * (newline ? 5 : 1);
            }
        }
    }
}

static bool load_program_from_path(const char* path) {
    int fd = rb->open(path, O_RDONLY);
    if (fd < 0) return false;
    size_t size = rb->ffilesize(fd);
    if (size == 0) { rb->close(fd); return false; }
    if (size > sizeof(replay_buf) - 1) size = sizeof(replay_buf) - 1;
    ssize_t rd = rb->read(fd, replay_buf, size);
    rb->close(fd);
    if (rd <= 0) return false;
    replay_len = 0;
    for (ssize_t i = 0; i < rd; i++) {
        char ch = replay_buf[i];
        if (ch == '\r') {
            if (i + 1 < rd && replay_buf[i + 1] == '\n') i++;
            replay_buf[replay_len++] = '\r';
        } else {
            replay_buf[replay_len++] = ch == '\n' ? '\r' : ch;
        }
    }
    start_replay();
    return true;
}

/* ============================================================
   Save / Restore / LP (format: 64K RAM + raw Z80 block,
   reusing the existing on-disk format for compatibility)
   ============================================================ */
static bool save_state(void) {
    rb->mkdir("/lemon_computer_emu");
    rb->mkdir("/lemon_computer_emu/states");
    rb->mkdir("/lemon_computer_emu/states/tandy");
    rb->mkdir("/lemon_computer_emu/states/tandy/trs80");
    int fd = rb->open(SAVE_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    rb->write(fd, le_ram, 65536);
    Z80 tmp;
    trs80_save_cpu(&tmp);
    rb->write(fd, &tmp, sizeof(Z80));
    rb->close(fd);
    return true;
}

static bool restore_state(void) {
    int fd = rb->open(SAVE_PATH, O_RDONLY);
    if (fd < 0) return false;
    size_t sz = rb->ffilesize(fd);
    if (sz < 65536 + sizeof(Z80)) { rb->close(fd); return false; }
    rb->read(fd, le_ram, 65536);
    Z80 tmp;
    rb->read(fd, &tmp, sizeof(Z80));
    rb->close(fd);
    trs80_restore_cpu(&tmp);
    return true;
}

static void list_programs(void) {
    lp_lines[0][0] = 0;
    lp_lines[1][0] = 0;
    lp_timer = 180;

    DIR* dir = rb->opendir(PROG_DIR);
    if (!dir) {
        rb->snprintf(lp_lines[0], sizeof(lp_lines[0]), "找不到程序目录");
        return;
    }
    int idx = 0;
    struct dirent* e;
    while ((e = rb->readdir(dir)) != NULL && idx < 8) {
        if (e->d_name[0] == '.') continue;
        int nlen = rb->strlen(e->d_name);
        if (nlen < 5) continue;
        if (rb->strcasecmp(e->d_name + nlen - 4, ".txt") != 0) continue;
        int line = idx / 4;
        int cur = rb->strlen(lp_lines[line]);
        int room = (int)sizeof(lp_lines[line]) - cur;
        if (room > 1) {
            if (cur > 0)
                rb->snprintf(lp_lines[line] + cur, (size_t)room, " %s", e->d_name);
            else
                rb->snprintf(lp_lines[line], sizeof(lp_lines[line]), "%s", e->d_name);
        }
        idx++;
    }
    rb->closedir(dir);
    if (idx == 0)
        rb->snprintf(lp_lines[0], sizeof(lp_lines[0]), "目录中没有文本程序");
}

/* ============================================================
   Commands (same set as apple2)
   ============================================================ */
static void warm_reset(void);

static void cc_lookup(const char* abbr) {
    struct cc_entry { const char* abbr; const char* band; const char* name; };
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

/* Handle PLAY / short commands. Returns true when the caller should
   exit the emulator (EX command). */
static bool handle_play(void) {
    if (input_len == 1 && input_buf[0] == 'S') {
        if (save_state()) le_ui_splash(HZ, "状态已保存");
        else              le_ui_splash(HZ, "保存失败");
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len == 1 && input_buf[0] == 'R') {
        if (restore_state()) le_ui_splash(HZ, "状态已恢复");
        else                 le_ui_splash(HZ, "没有可用存档");
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len == 1 && input_buf[0] == 'P') {
        if (load_program_from_path(PROG_DEFAULT)) le_ui_splash(HZ, "正在载入程序");
        else                                      le_ui_splash(HZ, "未找到程序文件");
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len > 2 && input_buf[0] == 'P' && input_buf[1] == ' ') {
        char path[128];
        rb->snprintf(path, sizeof(path), "%s/%s", PROG_DIR, input_buf + 2);
        bool ok = load_program_from_path(path);
        if (ok) le_ui_splash(HZ, "正在载入程序");
        else    le_ui_splash(HZ, "未找到程序文件");
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len == 2 && input_buf[0] == 'L' && input_buf[1] == 'P') {
        list_programs();
        char programs[160];
        rb->snprintf(programs, sizeof(programs), "%s\n%s", lp_lines[0], lp_lines[1]);
        le_ui_splash(HZ * 3, programs);
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len == 1 && input_buf[0] == 'A') {
        le_ui_splash(HZ * 3, "Rockbox 的 TRS-80 模拟器");
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len == 1 && input_buf[0] == 'H') {
        static const char * const lines[] = {
            "TRS-80 快捷命令", "输入命令后按播放键确认。",
            "滚轮选键，中键输入。", "PG 或 >：切换键盘页。",
            "SP 或 _：输入空格。", "左键删除；右键复位。",
            "空输入按播放：发送回车。", "开机 MEM SIZE?：空输入按播放。",
            "S：保存；R：恢复存档。",
            "P：加载默认文本程序。", "P 文件名：加载指定程序。",
            "LP：查看程序列表。", "A：关于；H：帮助。",
            "RST：复位；EX：退出。", "B：BanG Dream! 彩蛋。",
            "CC 缩写：查询角色。", "菜单键返回电脑列表。"
        };
#ifdef HAVE_WHEEL_POSITION
        /* The host help scrolls with button events, unlike our raw wheel. */
        rb->wheel_send_events(true);
#endif
        command_status = le_ui_help(lines, sizeof(lines) / sizeof(lines[0]));
#ifdef HAVE_WHEEL_POSITION
        rb->wheel_send_events(false);
#endif
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len == 3 && input_buf[0] == 'R' && input_buf[1] == 'S'
        && input_buf[2] == 'T') {
        warm_reset();
        replay_pos = replay_len = 0;
        le_ui_splash(HZ, "已复位");
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len == 2 && input_buf[0] == 'E' && input_buf[1] == 'X') {
        le_ui_splash(HZ * 3, "正在返回电脑列表…");
        input_len = 0; input_buf[0] = 0;
        return true;
    }
    if (input_len == 1 && input_buf[0] == 'B') {
        le_ui_splash(HZ * 2, "Yes! BanG Dream!");
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    if (input_len >= 2 && input_buf[0] == 'C' && input_buf[1] == 'C') {
        int i = 2;
        while (i < input_len && input_buf[i] == ' ') i++;
        char abbr[32];
        int j = 0;
        while (i < input_len && j < 31) abbr[j++] = input_buf[i++];
        abbr[j] = 0;
        cc_lookup(abbr);
        input_len = 0; input_buf[0] = 0;
        return false;
    }
    return false;
}

/* submit input to the TRS-80.  Returns true when the caller should
   exit the emulator (EX command handled). */
static bool submit_input(void) {
    if (handle_play())
        return true; /* caller will exit */
    if (replay_pos >= 0) return false;  /* replay active */

    int n = 0;
    if (input_len == 0) {
        replay_buf[n++] = '\r';
    } else {
        for (int i = 0; i < input_len && n < (int)sizeof(replay_buf) - 1; i++)
            replay_buf[n++] = input_buf[i];
        replay_buf[n++] = '\r';
    }
    replay_len = n;
    input_len = 0;
    input_buf[0] = 0;
    start_replay();
    return false;
}

/* ============================================================
   UI
   ============================================================ */
/* warm reset: clear usable RAM (0x3000-0xFFFF) and re-hook the CPU */
static void warm_reset(void) {
    for (int i = 0x3000; i < 0x10000; i++) le_ram[i] = 0;
    trs80_reset();
}

static void ui_box(int x, int y, int width, int height,
                   unsigned int color) {
    if (width <= 0 || height <= 0) return;
    rb->lcd_set_foreground(color);
    rb->lcd_fillrect(x, y, width, height);
}

static void ui_text(int x, int y, const char *text, unsigned int color) {
    rb->lcd_set_foreground(color);
    rb->lcd_set_drawmode(DRMODE_FG);
    le_ui_putsxy(x, y, text);
    rb->lcd_set_drawmode(DRMODE_SOLID);
}

static void draw_status(void) {
    char buf[64];
    const char *state = replay_pos >= 0 ? "正在发送" : "输入就绪";
    ui_text(6, 5, "TRS-80 / LEVEL II", COLOR_ACCENT);
    ui_text(LCD_WIDTH - 6 - le_ui_width(state), 2, state,
            replay_pos >= 0 ? COLOR_ACCENT : COLOR_GREEN);
    rb->snprintf(buf, sizeof(buf), "PC:%04X  A:%02X  F:%02X",
                 trs80_get_pc(), trs80_get_a(), trs80_get_f());
    ui_text(6, 20, buf, COLOR_MUTED);
    if (LCD_WIDTH >= 280)
        ui_text(LCD_WIDTH - 72, 20, "64x16 ASCII", COLOR_MUTED);
    ui_box(6, VIDEO_TOP - 1, LCD_WIDTH - 12, 1, COLOR_EDGE);
}

static void draw_video(void) {
    int width = LCD_WIDTH < VIDEO_W ? LCD_WIDTH : VIDEO_W;
    int height = width * VIDEO_COMPACT_H / VIDEO_W;
    int available = VIDEO_BOTTOM - VIDEO_TOP;
    if (available <= 0) return;
    if (height > available) {
        height = available;
        width = height * VIDEO_W / VIDEO_COMPACT_H;
    }
    if (width <= 0 || height <= 0) return;
    t80_render_video();
    /* Text keeps all seven ink rows plus its cursor/descender row.
       Semigraphics also fit all three block bands in these eight rows.
       Forward compaction is safe: every source offset >= its destination.
       Smaller LCDs retain the existing nearest-neighbor fallback. */
    for (int y = 0; y < height; y++) {
        int compact_y = y * VIDEO_COMPACT_H / height;
        int source_y = (compact_y / VIDEO_ROW_H) * (VIDEO_H / VIDEO_ROWS)
                     + compact_y % VIDEO_ROW_H;
        int source = source_y * VIDEO_W;
        for (int x = 0; x < width; x++)
            le_fb[y * width + x] = le_fb[source + x * VIDEO_W / width];
    }
    ui_box(0, VIDEO_TOP, LCD_WIDTH, available, LCD_RGBPACK(0, 0, 0));
    rb->lcd_bitmap_part(le_fb, 0, 0, width, (LCD_WIDTH - width) / 2,
                        VIDEO_TOP + (available - height) / 2, width, height);
}

static void draw_input(void) {
    int visible = (LCD_WIDTH - 24) / 6;
    int start = input_len > visible ? input_len - visible : 0;
    ui_text(6, INPUT_TOP, ">", COLOR_ACCENT);
    if (input_len > 0) {
        ui_text(18, INPUT_TOP, input_buf + start, COLOR_TEXT);
        ui_box(18 + (input_len - start) * 6, INPUT_TOP + 7, 5, 1,
               COLOR_ACCENT);
    } else {
        const char *hint = LCD_WIDTH >= 280
            ? "H + PLAY: HELP  LEFT:DEL  RIGHT:RESET" : "H + PLAY: HELP";
        ui_text(18, INPUT_TOP, hint, COLOR_MUTED);
    }
}

static void draw_keyboard(void) {
    static const char * const pages[] = { "ABC", "123", "SYM" };
    char heading[48];
    ui_box(0, KEY_TITLE_TOP, LCD_WIDTH, 15, COLOR_SURFACE);
    ui_box(0, KEY_TITLE_TOP, 3, 15, COLOR_ACCENT);
    ui_text(6, KEY_TITLE_TOP, "滚轮选键", COLOR_TEXT);
    if (replay_pos >= 0)
        rb->snprintf(heading, sizeof(heading), "%d/%d  %s %d/3",
                     replay_pos + 1, replay_len, pages[kb_page], kb_page + 1);
    else
        rb->snprintf(heading, sizeof(heading), "%s %d/3", pages[kb_page],
                     kb_page + 1);
    if (le_ui_width(heading) + le_ui_width("滚轮选键") + 18 > LCD_WIDTH)
        rb->snprintf(heading, sizeof(heading), "%s %d/3", pages[kb_page],
                     kb_page + 1);
    ui_text(LCD_WIDTH - 6 - le_ui_width(heading), KEY_TITLE_TOP + 3,
            heading, COLOR_ACCENT);
    draw_input();
    rb->lcd_setfont(fixed_font_id);
    for (int r = 0; r < KEY_ROWS; r++) {
        int ly = KEY_TOP + r * KEY_H;
        for (int c = 0; c < KEY_COLS; c++) {
            char label[4];
            int lx = c * LCD_WIDTH / KEY_COLS;
            int cell_width = (c + 1) * LCD_WIDTH / KEY_COLS - lx;
            int text_width, text_height;
            bool selected = r * KEY_COLS + c == kb_index;
            if (kb_cell_page(r, c)) {
                rb->strlcpy(label, cell_width < 13 ? ">" : "PG", sizeof(label));
            } else {
                char ch = kb_get(r, c);
                if (ch == ' ')
                    rb->strlcpy(label, cell_width < 13 ? "_" : "SP", sizeof(label));
                else {
                    label[0] = ch ? ch : ' ';
                    label[1] = '\0';
                }
            }
            ui_box(lx, ly, cell_width - 1, KEY_H - 1,
                   selected ? COLOR_ACCENT : COLOR_SURFACE);
            rb->font_getstringsize((const unsigned char *)label, &text_width,
                                   &text_height, fixed_font_id);
            rb->lcd_set_foreground(selected ? COLOR_BG : COLOR_TEXT);
            rb->lcd_set_drawmode(DRMODE_FG);
            rb->lcd_putsxy(lx + (cell_width - 1 - text_width) / 2,
                           ly + (KEY_H - 1 - text_height) / 2, label);
            rb->lcd_set_drawmode(DRMODE_SOLID);
        }
    }
}

static void draw_ui(bool full, bool video, bool status, bool keyboard) {
    rb->lcd_set_viewport(NULL);
    rb->lcd_setfont(FONT_SYSFIXED);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_background(COLOR_BG);
    if (full) rb->lcd_clear_display();
    if (status || full) {
        ui_box(0, 0, LCD_WIDTH, VIDEO_TOP, COLOR_BG);
        draw_status();
    }
    if (video || full) {
        draw_video();
        trs80_video_clean();
    }
    if (keyboard || full) {
        ui_box(0, KEY_TITLE_TOP, LCD_WIDTH, LCD_HEIGHT - KEY_TITLE_TOP,
               COLOR_BG);
        draw_keyboard();
        ui_box(6, FOOTER_TOP, LCD_WIDTH - 12, 1, COLOR_EDGE);
        const char *hint = "中键输入 播放发送 菜单返回";
        if (le_ui_width(hint) > LCD_WIDTH - 12)
            hint = "中键输入 播放发送";
        ui_text(6, FOOTER_TOP + 2, hint, COLOR_MUTED);
    }
    rb->lcd_set_foreground(COLOR_TEXT);
    rb->lcd_set_background(COLOR_BG);
    if (full) rb->lcd_update();
    else {
        if (status) rb->lcd_update_rect(0, 0, LCD_WIDTH, VIDEO_TOP);
        if (video) rb->lcd_update_rect(0, VIDEO_TOP, LCD_WIDTH,
                                     VIDEO_BOTTOM - VIDEO_TOP);
        if (keyboard) rb->lcd_update_rect(0, KEY_TITLE_TOP, LCD_WIDTH,
                                         LCD_HEIGHT - KEY_TITLE_TOP);
    }
}

/* ============================================================
   Plugin entry
   ============================================================ */
#ifdef HAVE_WHEEL_POSITION
static int last_wheel = -1;
static int wheel_remainder = 0;
#endif

enum plugin_status trs80_run(const void* parameter) {
    (void)parameter;
    saved_viewport = rb->lcd_set_viewport(NULL);
    saved_backdrop = rb->lcd_get_backdrop();
    saved_foreground = rb->lcd_get_foreground();
    saved_background = rb->lcd_get_background();
    saved_drawmode = rb->lcd_get_drawmode();
    rb->lcd_set_backdrop(NULL);
    rb->button_clear_queue();
    log_init();

#ifdef HAVE_WHEEL_POSITION
    last_wheel = -1;
    wheel_remainder = 0;
    rb->wheel_send_events(false);
#endif

    LOG("=== TRS-80 START ===");

    if (!init_font()) {
        return trs80_cleanup(PLUGIN_ERROR);
    }

    /* the framebuffer and the RAM image are shared with the other
       emulators (core/mempool.h); no plugin buffer space is needed */
    t80_video_setup();

    /* wipe whatever the previously run machine left in the shared RAM */
    le_ram_clear();

    if (!load_roms()) {
        le_ui_splash(HZ * 2, "未找到 TRS-80 ROM 文件");
        return trs80_cleanup(PLUGIN_ERROR);
    }

    trs80_init(&trs80_log);
    warm_reset();
    kb_page = 0;
    kb_index = 0;
    input_len = 0; input_buf[0] = 0;
    command_status = PLUGIN_OK;
    replay_len = 0; replay_pos = -1; replay_cycles = 0;
    lp_timer = 0;

    int btn;
    long last_tick = *rb->current_tick;
    long next_video = last_tick;
    long next_status = last_tick;
    int cycle_credit = TRS80_CLOCK_HZ / HZ;
    int previous_replay = replay_pos;
    bool full_redraw = true;
    while (1) {
        long now = *rb->current_tick;
        long elapsed = now - last_tick;
        last_tick = now;
        /* Bound catch-up after host dialogs; never race through seconds of
           queued keys when returning from help, save or program selection. */
        if (elapsed > HZ / 10) elapsed = HZ / 10;
        cycle_credit += elapsed * (TRS80_CLOCK_HZ / HZ);
        if (cycle_credit > TRS80_CLOCK_HZ / 10)
            cycle_credit = TRS80_CLOCK_HZ / 10;
        /* Short slices keep event polling responsive; cycle_credit preserves
           the guest's overall timing across iterations. */
        int budget = TRS80_CLOCK_HZ / 500;
        while (cycle_credit > 0 && budget > 0) {
            int cycles = trs80_step();
            if (cycles <= 0) break;
            cycle_credit -= cycles;
            budget -= cycles;
            step_replay(cycles);
        }
        bool keyboard_dirty = replay_pos != previous_replay;
        previous_replay = replay_pos;
        if (lp_timer > 0) lp_timer--;

#ifdef HAVE_WHEEL_POSITION
        int old_index = kb_index;
        int wheel = rb->wheel_status();
        if (wheel >= 0 && last_wheel >= 0) {
            int delta = wheel - last_wheel;
            if (delta < -48) delta += 96;
            else if (delta > 48) delta -= 96;
            /* Keep odd wheel-position deltas instead of dropping them. */
            int wheel_delta = delta + wheel_remainder;
            int movement = wheel_delta / 2;
            wheel_remainder = wheel_delta % 2;
            if (movement)
                kb_index = (kb_index + movement + KEY_TOTAL) % KEY_TOTAL;
        } else {
            wheel_remainder = 0;
        }
        last_wheel = wheel;
        if (kb_index != old_index) keyboard_dirty = true;
#endif

        while ((btn = rb->button_get(false)) != 0) {
            if (btn & BUTTON_REL) continue;
            if (btn & BUTTON_REPEAT) {
                /* Repeat navigation only; keep key insertion and commands
                   edge-triggered. */
                if (!(btn & (BUTTON_SCROLL_FWD | BUTTON_SCROLL_BACK)))
                    continue;
                btn &= ~BUTTON_REPEAT;
            }
            keyboard_dirty = true;
            if (rb->default_event_handler(btn) == SYS_USB_CONNECTED)
                return trs80_cleanup(PLUGIN_USB_CONNECTED);

            if (btn == BUTTON_MENU) {
                LOG("=== TRS-80 EXIT ===");
                return trs80_cleanup(PLUGIN_OK);
            }
            if (btn == BUTTON_PLAY) {
                if (replay_pos < 0) {
                    if (submit_input()) {
                        return trs80_cleanup(PLUGIN_OK);
                    }
                    if (command_status != PLUGIN_OK)
                        return trs80_cleanup(command_status);
                    /* Host dialogs paint over the emulator. */
                    full_redraw = true;
                    last_tick = *rb->current_tick;
                    cycle_credit = 0;
#ifdef HAVE_WHEEL_POSITION
                    last_wheel = -1;
                    wheel_remainder = 0;
#endif
                }
            } else if (btn == BUTTON_SELECT) {
                int r = kb_index / KEY_COLS;
                int c = kb_index % KEY_COLS;
                if (kb_cell_page(r, c)) {
                    kb_page = (kb_page + 1) % KB_PAGES;
                } else {
                    char ch = kb_get(r, c);
                    if (ch && input_len < (int)sizeof(input_buf) - 1) {
                        input_buf[input_len++] = ch;
                        input_buf[input_len] = '\0';
                    }
                }
            } else if (btn == BUTTON_LEFT) {
                if (replay_pos < 0 && input_len > 0)
                    input_buf[--input_len] = '\0';
            } else if (btn == BUTTON_RIGHT) {
                warm_reset();
                input_len = 0; input_buf[0] = 0;
                replay_len = 0; replay_pos = -1; replay_cycles = 0;
            } else if (btn == BUTTON_SCROLL_FWD) {
                kb_index++;
                if (kb_index >= KEY_TOTAL) kb_index = 0;
            } else if (btn == BUTTON_SCROLL_BACK) {
                kb_index--;
                if (kb_index < 0) kb_index = KEY_TOTAL - 1;
            }
        }

        now = *rb->current_tick;
        bool video_dirty = trs80_video_dirty() && now >= next_video;
        bool status_dirty = now >= next_status || keyboard_dirty;
        if (full_redraw || keyboard_dirty || video_dirty || status_dirty) {
            draw_ui(full_redraw, video_dirty, status_dirty, keyboard_dirty);
            if (full_redraw || video_dirty) next_video = now + MAX(1, HZ / 20);
            if (full_redraw || status_dirty) next_status = now + MAX(1, HZ / 4);
            full_redraw = false;
        }
        rb->yield();
    }
}
