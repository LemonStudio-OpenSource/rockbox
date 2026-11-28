/* Altair 8800 for Lemon Computer Emulator. GPL-2.0-or-later.
 * Three views share one live machine: front panel, switches, serial terminal.
 * Host labels use cached CJK glyphs; the ASCII terminal keeps its 6x8 grid.
 * All coordinates are integer-only; no offscreen framebuffer is allocated.
 */
#include "plugin.h"
#include "../lemon_computer_emu.h"
#include "../core/mempool.h"
#include "../core/ui.h"
#include "altair_hw.h"

#define BG       LCD_RGBPACK(12, 19, 29)
#define SURFACE  LCD_RGBPACK(23, 36, 51)
#define EDGE     LCD_RGBPACK(49, 68, 86)
#define TEXT     LCD_RGBPACK(232, 238, 242)
#define MUTED    LCD_RGBPACK(147, 166, 181)
#define ACCENT   LCD_RGBPACK(242, 179, 95)
#define LIT      LCD_RGBPACK(255, 104, 57)
#define UNLIT    LCD_RGBPACK(75, 40, 37)
#define GREEN    LCD_RGBPACK(112, 219, 165)
#define ROM_PATH "/lemon_computer_emu/roms/altair8800/4kbas32.bin"
#define CONTENT_TOP 39
#define FOOTER_TOP (LCD_HEIGHT - 30)
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

enum altair_page { PAGE_PANEL, PAGE_SWITCHES, PAGE_TERMINAL, PAGE_COUNT };
static enum altair_page page;
static int selection;
static int tty_back;
static int tty_pan;
static bool uppercase_input;
static const char *program_name;
static const char * const page_names[] = { "面板", "开关", "终端" };
static const char * const operations[] = {
    "检查", "查下一", "写入", "写下一", "单步", "复位", "全关", "全开"
};

enum demo_kind { DEMO_CONST, DEMO_ADD, DEMO_LOGIC, DEMO_ROTATE,
                 DEMO_MEMORY, DEMO_SENSE, DEMO_BRANCH, DEMO_INR,
                 DEMO_DCR, DEMO_DAD, DEMO_MOV, DEMO_XCHG, DEMO_STACK,
                 DEMO_ADC16, DEMO_POPCOUNT, DEMO_PCHL };
struct demo_case {
    enum demo_kind kind;
    const char *name;
    const char *principle;
    unsigned char a, b, c, d;
};
#define DC(n,v) { DEMO_CONST,n,"MVI A 装入立即数，OUT FF 驱动输出锁存器。",v,0,0,0 }
#define DA(n,a,b) { DEMO_ADD,n,"ADD B 相加；结果保留低 8 位。",a,b,0,0 }
#define DL(n,a,b,op,p) { DEMO_LOGIC,n,p,a,b,op,0 }
#define DR(n,a,op,p) { DEMO_ROTATE,n,p,a,op,0,0 }
#define DM(n,v) { DEMO_MEMORY,n,"STA/LDA 往返访问 2000H，再输出读回值。",v,0,0,0 }
#define DS(n,v) { DEMO_SENSE,n,"IN FF 读取 A15..A8 感测开关，再输出该字节。",v,0,0,0 }
#define DBR(n,a,b,e,u) { DEMO_BRANCH,n,"CPI 比较后由 JZ 分支；相等/不等路径输出不同值。",a,b,e,u }
#define DN(k,n,p) { k,n,p,0,0,0,0 }
static const struct demo_case demo_cases[] = {
    DC("立即数输出 00",0x00), DC("立即数输出 01",0x01),
    DC("立即数输出 03",0x03), DC("立即数输出 0F",0x0f),
    DC("立即数输出 10",0x10), DC("立即数输出 18",0x18),
    DC("立即数输出 33",0x33), DC("立即数输出 55",0x55),
    DC("立即数输出 7F",0x7f), DC("立即数输出 80",0x80),
    DC("立即数输出 AA",0xaa), DC("立即数输出 FF",0xff),
    DA("加法 00+01",0x00,0x01), DA("加法 01+01",0x01,0x01),
    DA("加法 03+05",0x03,0x05), DA("加法 0F+01",0x0f,0x01),
    DA("加法 10+20",0x10,0x20), DA("加法 33+22",0x33,0x22),
    DA("加法 55+55",0x55,0x55), DA("加法 7F+01",0x7f,0x01),
    DA("加法 80+80",0x80,0x80), DA("加法 FF+01",0xff,0x01),
    DL("与运算 F0&0F",0xf0,0x0f,0xa0,"ANA B 按位与，仅双方为 1 的位保留。"),
    DL("与运算 AA&55",0xaa,0x55,0xa0,"ANA B 按位与，交错位互相清零。"),
    DL("与运算 FF&3C",0xff,0x3c,0xa0,"ANA B 用 3C 掩码保留指定低位。"),
    DL("与运算 5A&0F",0x5a,0x0f,0xa0,"ANA B 用 0F 掩码提取低半字节。"),
    DL("异或 00^FF",0x00,0xff,0xa8,"XRA B 按位异或，不同位为 1。"),
    DL("异或 AA^FF",0xaa,0xff,0xa8,"XRA B 与 FF 异或会逐位翻转。"),
    DL("异或 55^0F",0x55,0x0f,0xa8,"XRA B 翻转掩码中为 1 的位。"),
    DL("异或 3C^3C",0x3c,0x3c,0xa8,"相同数异或得到 00。"),
    DL("或运算 00|81",0x00,0x81,0xb0,"ORA B 按位或，任一输入为 1 就置位。"),
    DL("或运算 0F|F0",0x0f,0xf0,0xb0,"两个半字节合并成 FF。"),
    DL("或运算 55|AA",0x55,0xaa,0xb0,"互补位图按位或得到 FF。"),
    DL("或运算 80|01",0x80,0x01,0xb0,"ORA B 同时置位最高位与最低位。"),
    DR("循环左转 81",0x81,0x07,"RLC 将最高位绕回最低位：81→03。"),
    DR("循环左转 55",0x55,0x07,"RLC 循环移位交错位图：55→AA。"),
    DR("循环右转 03",0x03,0x0f,"RRC 将最低位绕回最高位：03→81。"),
    DR("循环右转 80",0x80,0x0f,"RRC 最高位右移一位：80→40。"),
    DR("带进位左转 40",0x40,0x17,"RESET 后进位为 0；RAL 左移并送出旧最高位。"),
    DR("带进位左转 80",0x80,0x17,"RAL 将 80 左移成 00，并把旧最高位送入进位。"),
    DR("带进位右转 02",0x02,0x1f,"RESET 后进位为 0；RAR 右移并送出旧最低位。"),
    DR("带进位右转 01",0x01,0x1f,"RAR 将 01 右移成 00，并把旧最低位送入进位。"),
    DM("内存往返 00",0x00), DM("内存往返 5A",0x5a),
    DM("内存往返 A5",0xa5), DM("内存往返 FF",0xff),
    DS("感测开关输入 01",0x01), DS("感测开关输入 55",0x55),
    DS("感测开关输入 A5",0xa5), DS("感测开关输入 FF",0xff),
    DBR("条件分支：相等",0x05,0x05,0xe1,0x1e),
    DBR("条件分支：不等",0x05,0x03,0xe1,0x1e),
    DBR("条件分支：FF 相等",0xff,0xff,0xaa,0x55),
    DBR("条件分支：00 不等",0x00,0x01,0xaa,0x55),
    DN(DEMO_INR,"INR A：FF 回绕","INR A 加一；FF 回绕到 00，进位标志保持不变。"),
    DN(DEMO_DCR,"DCR A：00 回绕","DCR A 减一；00 回绕到 FF，演示零值下溢。"),
    DN(DEMO_DAD,"DAD BC：16 位加法","DAD BC 把 BC 加到 HL；观察 12FF+0001 的高字节 13。"),
    DN(DEMO_MOV,"MOV：寄存器往返","MOV B,A 保存累加器；清 A 后用 MOV A,B 恢复。"),
    DN(DEMO_XCHG,"XCHG：交换寄存器对","XCHG 交换 DE 与 HL；MOV A,L 输出交换后的低字节。"),
    DN(DEMO_STACK,"PUSH/POP：保存 PSW","PUSH PSW 入栈保存 A/标志，POP PSW 恢复并还原 SP。"),
    DN(DEMO_ADC16,"ADC：跨字节进位","低字节 ADD 产生 CY；高字节 ADC 把进位累加得到 01。"),
    DN(DEMO_POPCOUNT,"循环位计数：B1","RRC 将每位送入 CY；JNC 跳过零位，循环计数置位数。"),
    DN(DEMO_PCHL,"PCHL：HL 间接跳转","PCHL 令 PC=HL，跳过陷阱代码后输出 42。")
};
#define DEMO_COUNT COUNT(demo_cases)
#define USER_DEMO_DIR "/lemon_computer_emu/demo/altair/altair8800"
#define USER_DEMO_MAX 24
#define USER_DEMO_FILE_MAX 63
#define USER_DEMO_FILE_SIZE 2048
#define USER_DEMO_BYTES 32
#define USER_DEMO_STEPS (USER_DEMO_BYTES + 7)
enum user_step_kind { USER_SW_START, USER_EXAMINE, USER_DEPOSIT,
    USER_DEPOSIT_NEXT, USER_SW_FINAL, USER_RUN };
struct user_demo_step { enum user_step_kind kind; };
struct user_demo {
    char name[40], principle[32], expected[40];
    uint16_t start, switches;
    unsigned char bytes[USER_DEMO_BYTES];
    int byte_count;
    struct user_demo_step steps[USER_DEMO_STEPS];
    int step_count;
};
struct user_demo_index {
    char filename[USER_DEMO_FILE_MAX + 1];
    char name[40];
};
static struct user_demo_index user_demo_index[USER_DEMO_MAX];
static int user_demo_count;
static char active_user_demo_name[40];

static void prepare_lcd(void)
{
    rb->lcd_set_viewport(NULL);
    rb->lcd_setfont(FONT_SYSFIXED);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_background(BG);
    rb->lcd_set_foreground(TEXT);
}

static void text_at(int x, int y, const char *text, unsigned int color)
{
    rb->lcd_set_foreground(color);
    rb->lcd_set_drawmode(DRMODE_FG);
    le_ui_putsxy(x, y, text);
    rb->lcd_set_drawmode(DRMODE_SOLID);
}

static void centered(int x, int y, int width, const char *text,
                     unsigned int color)
{
    int len = le_ui_width(text);
    text_at(x + (width - len) / 2, y, text, color);
}

static void box(int x, int y, int width, int height, unsigned int color)
{
    rb->lcd_set_foreground(color);
    rb->lcd_fillrect(x, y, width, height);
}

static void led(int x, int y, int size, bool on)
{
    box(x, y, size, size, on ? LIT : UNLIT);
    if (on && size >= 6)
        box(x + 1, y + 1, size - 3, 2, ACCENT);
}

static void led_word(int x, int y, int width, unsigned int word,
                     int bits, bool labels)
{
    int step = width / bits;
    int size = step >= 16 ? 10 : 8;
    int i;
    for (i = 0; i < bits; i++) {
        int cx = x + i * step + (step - size) / 2;
        char label[2];
        led(cx, y, size, (word & (1u << (bits - 1 - i))) != 0);
        if (labels) {
            label[0] = "0123456789ABCDEF"[bits - 1 - i];
            label[1] = '\0';
            centered(x + i * step, y + size + 3, step, label, MUTED);
        }
    }
}

static void frame(void)
{
    int i;
    int tab_w = (LCD_WIDTH - 12) / PAGE_COUNT;
    const char *state = altair.cpu.halted ? "停机" :
                        altair.running ? "运行" : "停止";
    prepare_lcd();
    rb->lcd_clear_display();
    text_at(6, 5, "ALTAIR 8800", ACCENT);
    text_at(LCD_WIDTH - 6 - le_ui_width(state), 5,
            state, altair.running ? GREEN : MUTED);
    for (i = 0; i < PAGE_COUNT; i++) {
        int x = 6 + tab_w * i;
        box(x, 20, tab_w - 2, 16, i == (int)page ? EDGE : SURFACE);
        if (i == (int)page)
            box(x, 35, tab_w - 2, 2, ACCENT);
        centered(x, 20, tab_w - 2, page_names[i],
                 i == (int)page ? TEXT : MUTED);
    }
    box(6, FOOTER_TOP - 2, LCD_WIDTH - 12, 1, EDGE);
}

static void footer(const char *first, const char *second)
{
    text_at(6, FOOTER_TOP, first, TEXT);
    text_at(6, FOOTER_TOP + 15, second, MUTED);
}

static void draw_panel(void)
{
    char line[80];
    int extra = (LCD_HEIGHT - 176) / 4;
    int half = (LCD_WIDTH - 12) / 2;
    int y;
    static const char * const names[] = { "运行", "等待", "停机", "中断", "输入", "输出" };
    bool flags[6];
    int i;
    int status_width = (LCD_WIDTH - 12) / COUNT(names);

    rb->snprintf(line, sizeof(line), "地址 %04X   PC %04X",
                 (unsigned int)altair.address, altair.cpu.PC);
    text_at(6, CONTENT_TOP, line, MUTED);
    led_word(6, 54, LCD_WIDTH - 12, altair.address, 16, true);
    y = 78 + extra;
    rb->snprintf(line, sizeof(line), "数据 %02X", (unsigned int)altair.data);
    text_at(6, y, line, MUTED);
    rb->snprintf(line, sizeof(line), "输出 FF %02X", (unsigned int)altair.output);
    text_at(6 + half, y, line, MUTED);
    led_word(6, y + 16, half - 4, altair.data, 8, true);
    led_word(6 + half, y + 16, half - 4, altair.output, 8, true);

    y = 116 + 2 * extra;
    flags[0] = altair.running;
    flags[1] = !altair.running;
    flags[2] = altair.cpu.halted != 0;
    flags[3] = altair.cpu.INTE != 0;
    flags[4] = altair.io_valid && !altair.io_write;
    flags[5] = altair.io_valid && altair.io_write;
    for (i = 0; i < COUNT(names); i++) {
        int x = 6 + i * status_width;
        box(x, y, status_width - 3, 16, SURFACE);
        box(x + 1, y + 6, 2, 3, flags[i] ? GREEN : EDGE);
        centered(x + 4, y, status_width - 7, names[i], flags[i] ? TEXT : MUTED);
    }
    rb->snprintf(line, sizeof(line), "A %02X SP %04X %s %02X:%02X",
                 altair.cpu.A, altair.cpu.SP,
                 !altair.io_valid ? "---" : altair.io_write ? "OUT" : "IN ",
                 (unsigned int)altair.io_port, (unsigned int)altair.io_data);
    text_at(6, 134 + 3 * extra, line, TEXT);
    footer("中键单步 播放键启停", "左右换页 菜单键选项");
}

static void draw_switches(void)
{
    int row, col;
    int step = (LCD_WIDTH - 12) / 8;
    int extra = (LCD_HEIGHT - 176) / 3;
    char line[40];
    for (row = 0; row < 2; row++) {
        int y = 44 + row * (29 + extra);
        for (col = 0; col < 8; col++) {
            int index = row * 8 + col;
            int bit = 15 - index;
            int x = 6 + col * step;
            bool on = (altair.switches & (1u << bit)) != 0;
            char label[4];
            rb->snprintf(label, sizeof(label), "%d", bit);
            centered(x, y, step - 2, label,
                     selection == index ? ACCENT : MUTED);
            box(x + 1, y + 10, step - 4, 16,
                selection == index ? ACCENT : EDGE);
            box(x + 3, y + 12, step - 8, 12, SURFACE);
            box(x + 5, y + (on ? 12 : 18), step - 12, 6,
                on ? ACCENT : MUTED);
        }
    }
    rb->snprintf(line, sizeof(line), "SW=%04X SENSE=%02X [%04X]=%02X",
                 (unsigned int)altair.switches,
                 (unsigned int)(altair.switches >> 8),
                 (unsigned int)altair.address, (unsigned int)altair_peek(altair.address));
    text_at(6, 104 + extra, line, TEXT);
    for (row = 0; row < 2; row++) {
        for (col = 0; col < 4; col++) {
            int op = row * 4 + col;
            int width = (LCD_WIDTH - 12) / 4;
            int x = 6 + col * width;
            int y = 113 + extra + row * 16;
            bool active = selection == 16 + op;
            box(x, y, width - 3, 15, active ? ACCENT : SURFACE);
            centered(x, y, width - 3, operations[op], active ? BG : TEXT);
        }
    }
    footer("滚轮选择 中键执行", "左右换页 播放启停 菜单选项");
}

static void draw_terminal(void)
{
    int rows = (FOOTER_TOP - 2 - 56) / 8;
    int cols = (LCD_WIDTH - 12) / 6;
    int top;
    int i;
    char line[128];
    if (cols > ALTAIR_TTY_COLS)
        cols = ALTAIR_TTY_COLS;
    if (tty_pan > ALTAIR_TTY_COLS - cols)
        tty_pan = ALTAIR_TTY_COLS - cols;
    top = (int)altair.tty_row - rows + 1 - tty_back;
    if (top < 0)
        top = 0;
    rb->snprintf(line, sizeof(line), "%s 列%d-%d%s", program_name,
                 tty_pan + 1, tty_pan + cols, tty_back ? " 历史" : "");
    text_at(6, CONTENT_TOP, line, MUTED);
    for (i = 0; i < rows && top + i < ALTAIR_TTY_ROWS; i++) {
        rb->memcpy(line, altair_terminal_line(top + i) + tty_pan, cols);
        line[cols] = '\0';
        text_at(6, 56 + i * 8, line, TEXT);
    }
    if (tty_back == 0 && altair.tty_row >= (unsigned int)top &&
        altair.tty_row < (unsigned int)(top + rows) &&
        altair.tty_col >= (unsigned int)tty_pan &&
        altair.tty_col < (unsigned int)(tty_pan + cols)) {
        box(6 + (altair.tty_col - tty_pan) * 6,
            56 + (altair.tty_row - top) * 8 + 7, 6, 1, ACCENT);
    }
    footer("中键输入 滚轮查看历史", "左右换页 播放启停 菜单选项");
}

static void draw(void)
{
    frame();
    if (page == PAGE_PANEL)
        draw_panel();
    else if (page == PAGE_SWITCHES)
        draw_switches();
    else
        draw_terminal();
    rb->lcd_update();
}

static bool demo_streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int demo_hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool demo_hex_word(const char *s, uint16_t *value)
{
    unsigned int v = 0;
    int n = 0, d;
    while (*s) {
        d = demo_hex_digit(*s++);
        if (d < 0 || ++n > 4) return false;
        v = (v << 4) | (unsigned int)d;
    }
    if (n == 0) return false;
    *value = (uint16_t)v;
    return true;
}

static bool demo_hex_bytes(const char *s, unsigned char *bytes, int *count)
{
    int n = 0, hi, lo;
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        if (n >= USER_DEMO_BYTES) return false;
        hi = demo_hex_digit(*s++);
        if (hi < 0) return false;
        lo = demo_hex_digit(*s++);
        if (lo < 0) return false;
        if (*s && *s != ' ' && *s != '\t') return false;
        bytes[n++] = (unsigned char)((hi << 4) | lo);
    }
    if (n == 0) return false;
    *count = n;
    return true;
}

static bool demo_ascii_field(char *out, size_t capacity, const char *value)
{
    size_t n = rb->strlen(value), i;
    if (n == 0 || n >= capacity) return false;
    for (i = 0; i < n; i++)
        if ((unsigned char)value[i] < 32 || (unsigned char)value[i] > 126)
            return false;
    rb->memcpy(out, value, n + 1);
    return true;
}

static bool demo_prefix(const char *line, const char *prefix)
{
    while (*prefix && *line == *prefix) { line++; prefix++; }
    return *prefix == '\0';
}

static bool user_step_add(struct user_demo *demo, enum user_step_kind kind)
{
    if (demo->step_count >= USER_DEMO_STEPS) return false;
    demo->steps[demo->step_count++].kind = kind;
    return true;
}

static bool parse_user_demo(const char *filename, struct user_demo *demo)
{
    char path[MAX_PATH];
    char content[USER_DEMO_FILE_SIZE + 1];
    char line[256];
    int fd, line_len, pos, end, i;
    off_t size;
    ssize_t got;
    bool header = false, have_name = false, have_principle = false;
    bool have_expect = false, have_start = false, have_switches = false;
    bool have_bytes = false;
    unsigned int filename_len = rb->strlen(filename);

    if (filename_len == 0 || filename_len > USER_DEMO_FILE_MAX)
        return false;
    for (i = 0; i < (int)filename_len; i++) {
        char c = filename[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return false;
    }
    if (filename_len < 5 || filename[filename_len - 4] != '.')
        return false;
    if (!((filename[filename_len - 3] == 'a' || filename[filename_len - 3] == 'A') &&
          (filename[filename_len - 2] == '8') &&
          (filename[filename_len - 1] == 'd' || filename[filename_len - 1] == 'D')))
        return false;
    if (rb->snprintf(path, sizeof(path), "%s/%s", USER_DEMO_DIR, filename) < 0)
        return false;
    fd = rb->open(path, O_RDONLY);
    if (fd < 0) return false;
    size = rb->ffilesize(fd);
    if (size <= 0 || size > USER_DEMO_FILE_SIZE) {
        rb->close(fd);
        return false;
    }
    got = rb->read(fd, content, (size_t)size);
    rb->close(fd);
    if (got != size) return false;
    content[size] = '\0';
    for (i = 0; i < (int)size; i++)
        if (content[i] == '\0') return false;

    rb->memset(demo, 0, sizeof(*demo));
    pos = 0;
    while (pos < (int)size) {
        end = pos;
        while (end < (int)size && content[end] != '\n') end++;
        line_len = end - pos;
        if (line_len >= (int)sizeof(line)) return false;
        rb->memcpy(line, content + pos, line_len);
        line[line_len] = '\0';
        if (line_len && line[line_len - 1] == '\r')
            line[--line_len] = '\0';
        pos = end < (int)size ? end + 1 : end;
        while (*line == ' ' || *line == '\t')
            rb->memmove(line, line + 1, rb->strlen(line));
        line_len = rb->strlen(line);
        while (line_len > 0 && (line[line_len - 1] == ' ' || line[line_len - 1] == '\t'))
            line[--line_len] = '\0';
        if (!line[0] || line[0] == '#') continue;
        if (!header) {
            if (!demo_streq(line, "A8DEMO 1")) return false;
            header = true;
            continue;
        }
        if (demo_prefix(line, "name=")) {
            if (have_name || !demo_ascii_field(demo->name, sizeof(demo->name), line + 5)) return false;
            have_name = true;
        } else if (demo_prefix(line, "principle=")) {
            if (have_principle || !demo_ascii_field(demo->principle, sizeof(demo->principle), line + 10)) return false;
            have_principle = true;
        } else if (demo_prefix(line, "expect=")) {
            if (have_expect || !demo_ascii_field(demo->expected, sizeof(demo->expected), line + 7)) return false;
            have_expect = true;
        } else if (demo_prefix(line, "start=")) {
            if (have_start || !demo_hex_word(line + 6, &demo->start)) return false;
            have_start = true;
        } else if (demo_prefix(line, "switches=")) {
            if (have_switches || !demo_hex_word(line + 9, &demo->switches)) return false;
            have_switches = true;
        } else if (demo_prefix(line, "bytes=")) {
            if (have_bytes || !demo_hex_bytes(line + 6, demo->bytes, &demo->byte_count)) return false;
            have_bytes = true;
        } else if (demo_prefix(line, "step=")) {
            const char *action = line + 5;
            enum user_step_kind kind;
            if (demo_streq(action, "SWITCHES START")) kind = USER_SW_START;
            else if (demo_streq(action, "EXAMINE")) kind = USER_EXAMINE;
            else if (demo_streq(action, "DEPOSIT")) kind = USER_DEPOSIT;
            else if (demo_streq(action, "DEPOSIT NEXT")) kind = USER_DEPOSIT_NEXT;
            else if (demo_streq(action, "SWITCHES FINAL")) kind = USER_SW_FINAL;
            else if (demo_streq(action, "RUN")) kind = USER_RUN;
            else return false;
            if (!user_step_add(demo, kind)) return false;
        } else {
            return false;
        }
    }
    if (!header || !have_name || !have_principle || !have_expect ||
        !have_start || !have_switches || !have_bytes || demo->byte_count < 1)
        return false;
    if ((unsigned long)demo->start + (unsigned long)demo->byte_count > 65536UL)
        return false;
    if (demo->step_count != demo->byte_count + 6 ||
        demo->steps[0].kind != USER_SW_START ||
        demo->steps[1].kind != USER_EXAMINE ||
        demo->steps[2].kind != USER_DEPOSIT ||
        demo->steps[demo->byte_count + 2].kind != USER_SW_START ||
        demo->steps[demo->byte_count + 3].kind != USER_EXAMINE ||
        demo->steps[demo->byte_count + 4].kind != USER_SW_FINAL ||
        demo->steps[demo->byte_count + 5].kind != USER_RUN)
        return false;
    for (i = 3; i < demo->byte_count + 2; i++)
        if (demo->steps[i].kind != USER_DEPOSIT_NEXT) return false;
    return true;
}

static void scan_user_demos(void)
{
    DIR *dir;
    struct dirent *entry;
    struct user_demo parsed;
    unsigned int n;
    user_demo_count = 0;
    dir = rb->opendir(USER_DEMO_DIR);
    if (!dir) return;
    while (user_demo_count < USER_DEMO_MAX && (entry = rb->readdir(dir)) != NULL) {
        if (rb->dir_get_info(dir, entry).attribute & ATTR_DIRECTORY) continue;
        n = rb->strlen(entry->d_name);
        if (n == 0 || n > USER_DEMO_FILE_MAX) continue;
        if (!parse_user_demo(entry->d_name, &parsed)) continue;
        rb->strlcpy(user_demo_index[user_demo_count].filename,
                    entry->d_name, sizeof(user_demo_index[0].filename));
        rb->strlcpy(user_demo_index[user_demo_count].name,
                    parsed.name, sizeof(user_demo_index[0].name));
        user_demo_count++;
    }
    rb->closedir(dir);
}

static int demo_make_code(const struct demo_case *demo, unsigned char *code)
{
    int n = 0;
#define EMIT(v) do { code[n++] = (unsigned char)(v); } while (0)
    switch (demo->kind) {
    case DEMO_CONST:
        EMIT(0x3e); EMIT(demo->a); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_ADD:
        EMIT(0x3e); EMIT(demo->a); EMIT(0x06); EMIT(demo->b);
        EMIT(0x80); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_LOGIC:
        EMIT(0x3e); EMIT(demo->a); EMIT(0x06); EMIT(demo->b);
        EMIT(demo->c); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_ROTATE:
        EMIT(0x3e); EMIT(demo->a); EMIT(demo->b);
        EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_MEMORY:
        EMIT(0x3e); EMIT(demo->a); EMIT(0x32); EMIT(0x00); EMIT(0x20);
        EMIT(0x3a); EMIT(0x00); EMIT(0x20); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_SENSE:
        EMIT(0xdb); EMIT(0xff); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_BRANCH:
        EMIT(0x3e); EMIT(demo->a); EMIT(0xfe); EMIT(demo->b);
        EMIT(0xca); EMIT(0x0c); EMIT(0x00);
        EMIT(0x3e); EMIT(demo->d); EMIT(0xc3); EMIT(0x0e); EMIT(0x00);
        EMIT(0x3e); EMIT(demo->c); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_INR:
        EMIT(0x3e); EMIT(0xff); EMIT(0x3c); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_DCR:
        EMIT(0x3e); EMIT(0x00); EMIT(0x3d); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_DAD:
        EMIT(0x21); EMIT(0xff); EMIT(0x12);
        EMIT(0x01); EMIT(0x01); EMIT(0x00); EMIT(0x09);
        EMIT(0x7c); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_MOV:
        EMIT(0x3e); EMIT(0x5a); EMIT(0x47); EMIT(0x3e); EMIT(0x00);
        EMIT(0x78); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_XCHG:
        EMIT(0x21); EMIT(0x34); EMIT(0x12); EMIT(0x11); EMIT(0xcd); EMIT(0xab);
        EMIT(0xeb); EMIT(0x7d); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_STACK:
        EMIT(0x31); EMIT(0x00); EMIT(0x21); EMIT(0x3e); EMIT(0x5a);
        EMIT(0xf5); EMIT(0x3e); EMIT(0x00); EMIT(0xf1);
        EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_ADC16:
        EMIT(0x3e); EMIT(0xff); EMIT(0x06); EMIT(0x01); EMIT(0x80);
        EMIT(0x06); EMIT(0x00); EMIT(0x88); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_POPCOUNT:
        EMIT(0x3e); EMIT(0xb1); EMIT(0x06); EMIT(0x00); EMIT(0x0e); EMIT(0x08);
        EMIT(0x0f); EMIT(0xd2); EMIT(0x0b); EMIT(0x00); EMIT(0x04); EMIT(0x0d);
        EMIT(0xc2); EMIT(0x06); EMIT(0x00); EMIT(0x78); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    case DEMO_PCHL:
        EMIT(0x21); EMIT(0x09); EMIT(0x00); EMIT(0xe9);
        EMIT(0x3e); EMIT(0xee); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        EMIT(0x3e); EMIT(0x42); EMIT(0xd3); EMIT(0xff); EMIT(0x76);
        break;
    }
#undef EMIT
    return n;
}

static unsigned char demo_result(const struct demo_case *demo)
{
    switch (demo->kind) {
    case DEMO_CONST: case DEMO_MEMORY: return demo->a;
    case DEMO_ADD: return (unsigned char)(demo->a + demo->b);
    case DEMO_LOGIC:
        if (demo->c == 0xa0) return demo->a & demo->b;
        if (demo->c == 0xa8) return demo->a ^ demo->b;
        return demo->a | demo->b;
    case DEMO_ROTATE:
        if (demo->b == 0x07) return (unsigned char)((demo->a << 1) | (demo->a >> 7));
        if (demo->b == 0x0f) return (unsigned char)((demo->a >> 1) | (demo->a << 7));
        if (demo->b == 0x17) return (unsigned char)(demo->a << 1);
        return (unsigned char)(demo->a >> 1);
    case DEMO_SENSE: return demo->a;
    case DEMO_BRANCH: return demo->a == demo->b ? demo->c : demo->d;
    case DEMO_INR: return 0x00;
    case DEMO_DCR: return 0xff;
    case DEMO_DAD: return 0x13;
    case DEMO_MOV: return 0x5a;
    case DEMO_XCHG: return 0xcd;
    case DEMO_STACK: return 0x5a;
    case DEMO_ADC16: return 0x01;
    case DEMO_POPCOUNT: return 0x04;
    case DEMO_PCHL: return 0x42;
    }
    return 0;
}

static void install_builtin_demo(int index)
{
    unsigned char code[24];
    const struct demo_case *demo = &demo_cases[index];
    int count = demo_make_code(demo, code);
    altair_init();
    rb->memcpy(le_ram, code, count);
    altair.switches = demo->kind == DEMO_SENSE ? (uint16_t)(demo->a << 8) : 0;
    altair.cpu.PC = 0;
    altair.address = 0;
    altair.data = le_ram[0];
    altair.running = true;
    program_name = demo->name;
    page = PAGE_PANEL;
    tty_back = tty_pan = 0;
}

static bool install_user_demo(const char *filename)
{
    struct user_demo demo;
    int i, byte = 0;
    if (!parse_user_demo(filename, &demo)) return false;
    altair_init();
    for (i = 0; i < demo.step_count; i++) {
        switch (demo.steps[i].kind) {
        case USER_SW_START: altair.switches = demo.start; break;
        case USER_EXAMINE: altair_examine(false); break;
        case USER_DEPOSIT:
            altair.switches = demo.bytes[byte++];
            altair_deposit(false);
            break;
        case USER_DEPOSIT_NEXT:
            altair.switches = demo.bytes[byte++];
            altair_deposit(true);
            break;
        case USER_SW_FINAL: altair.switches = demo.switches; break;
        case USER_RUN: altair.running = true; break;
        }
    }
    rb->strlcpy(active_user_demo_name, demo.name, sizeof(active_user_demo_name));
    program_name = active_user_demo_name;
    page = PAGE_PANEL;
    tty_back = tty_pan = 0;
    return true;
}
static void byte_bits(unsigned char value, char bits[9])
{
    int i;
    for (i = 0; i < 8; i++)
        bits[i] = value & (1u << (7 - i)) ? '1' : '0';
    bits[8] = '\0';
}

static int append_help_wrapped(const char *prefix, const char *text,
                               const char *lines[], char storage[][80],
                               int count)
{
    char chunk[80];
    size_t len = 0;
    const char *p = text;
#define FLUSH_CHUNK() do { \
    if (count >= 48) return count; \
    rb->memcpy(storage[count], chunk, len + 1); \
    lines[count] = storage[count]; count++; len = 0; chunk[0] = '\0'; \
} while (0)
    rb->strlcpy(chunk, prefix, sizeof(chunk));
    len = rb->strlen(chunk);
    while (*p) {
        size_t glyph = 1;
        while (((unsigned char)p[glyph] & 0xc0) == 0x80) glyph++;
        if (len + glyph >= sizeof(chunk)) {
            FLUSH_CHUNK();
            continue;
        }
        rb->memcpy(chunk + len, p, glyph);
        chunk[len + glyph] = '\0';
        if (le_ui_width(chunk) > LCD_WIDTH - 12) {
            chunk[len] = '\0';
            if (len > 0) FLUSH_CHUNK();
            else p += glyph;
            continue;
        }
        len += glyph;
        p += glyph;
    }
    if (len > 0) FLUSH_CHUNK();
#undef FLUSH_CHUNK
    return count;
}

static void show_demo_help(const char *source, const char *name,
                           const char *principle, const char *expected,
                           uint16_t start, uint16_t final_switches,
                           const unsigned char *bytes, int byte_count)
{
    const char *lines[48];
    char storage[48][80];
    char bits[9], high_bits[9], low_bits[9];
    int count = 0, i;
#define ADD_STATIC(s) do { lines[count++] = (s); } while (0)
#define ADD_FORMAT(...) do { \
    rb->snprintf(storage[count], sizeof(storage[count]), __VA_ARGS__); \
    lines[count] = storage[count]; count++; \
} while (0)
    ADD_FORMAT("%s：%s", source, name);
    count = append_help_wrapped("原理：", principle, lines, storage, count);
    count = append_help_wrapped("观察：", expected, lines, storage, count);
    ADD_STATIC("");
    ADD_STATIC("手动复现（开关页）：");
    ADD_FORMAT("SW=%04X，按 EXAM 设 PC=%04X。", (unsigned int)start, (unsigned int)start);
    ADD_STATIC("滚轮选位，中键拨动开关。");
    ADD_STATIC("A15..A8先关，A7..A0按行内二进制拨。");
    for (i = 0; i < byte_count; i++) {
        byte_bits(bytes[i], bits);
        ADD_FORMAT("%04X SW=00%02X %s [%s]", (unsigned int)(start + i),
                   (unsigned int)bytes[i], i == 0 ? "DEP" : "DEP+", bits);
    }
    ADD_FORMAT("写完 SW=%04X，EXAM 设 PC=%04X。", (unsigned int)start, (unsigned int)start);
    byte_bits((unsigned char)(final_switches >> 8), high_bits);
    byte_bits((unsigned char)final_switches, low_bits);
    ADD_FORMAT("最后 SW=%04X，A15..8=%s A7..0=%s", (unsigned int)final_switches,
               high_bits, low_bits);
    ADD_STATIC("按 PLAY 运行，看“观察”结果。");
    ADD_STATIC("中键启动会自动复现装入步骤。");
#undef ADD_FORMAT
#undef ADD_STATIC
    le_ui_help(lines, count);
}

static void show_builtin_help(int index)
{
    unsigned char code[24];
    const struct demo_case *demo = &demo_cases[index];
    uint16_t switches = demo->kind == DEMO_SENSE ?
                        (uint16_t)(demo->a << 8) : 0;
    int count = demo_make_code(demo, code);
    char expected[48];
    rb->snprintf(expected, sizeof(expected), "OUT FF=%02X，随后 HLT", (unsigned int)demo_result(demo));
    show_demo_help("内置", demo->name, demo->principle, expected,
                   0, switches, code, count);
}

static void show_user_help(const struct user_demo *demo)
{
    char expected[96];
    rb->snprintf(expected, sizeof(expected), "%s", demo->expected);
    show_demo_help("用户", demo->name, demo->principle, expected,
                   demo->start, demo->switches, demo->bytes, demo->byte_count);
}

static int demo_total(void)
{
    return DEMO_COUNT + user_demo_count;
}

/* Greedy width-aware wrap; keeps long CJK explanations inside the panel. */
static void draw_wrapped(int x, int y, int width, int max_lines,
                         const char *text, unsigned int color)
{
    char line[128];
    int used = 0, lines = 0;
    while (*text && lines < max_lines) {
        size_t glyph = 1;
        while (((unsigned char)text[glyph] & 0xc0) == 0x80) glyph++;
        if (used + glyph >= sizeof(line)) break;
        rb->memcpy(line + used, text, glyph);
        line[used + glyph] = '\0';
        if (le_ui_width(line) > width) {
            line[used] = '\0';
            if (used == 0) {
                text += glyph;      /* single glyph wider than the panel */
                continue;
            }
            text_at(x, y + lines * 18, line, color);
            lines++;
            used = 0;
            line[0] = '\0';
            continue;
        }
        used += glyph;
        text += glyph;
    }
    if (used > 0 && lines < max_lines) {
        line[used] = '\0';
        text_at(x, y + lines * 18, line, color);
    }
}

static void draw_demo_browser(int selected)
{
    char line[128];
    bool builtin = selected < DEMO_COUNT;
    struct user_demo user;
    const char *name, *principle;
    int index = selected - DEMO_COUNT;
    unsigned char result = 0;
    bool valid = true;

    if (builtin) {
        const struct demo_case *demo = &demo_cases[selected];
        name = demo->name;
        principle = demo->principle;
        result = demo_result(demo);
    } else if (index >= 0 && index < user_demo_count &&
               parse_user_demo(user_demo_index[index].filename, &user)) {
        name = user.name;
        principle = user.principle;
    } else {
        name = "文件已变更或无效";
        principle = "重新扫描目录后可继续使用其他用例。";
        valid = false;
    }

    prepare_lcd();
    rb->lcd_clear_display();
    text_at(8, 5, "ALTAIR 8800 / 演示程序", ACCENT);
    box(8, 28, LCD_WIDTH - 16, 1, EDGE);
    if (builtin)
        rb->snprintf(line, sizeof(line), "内置演示 %02d / %02d",
                     selected + 1, DEMO_COUNT);
    else
        rb->snprintf(line, sizeof(line), "用户文件 %02d / %02d",
                     index + 1, user_demo_count);
    text_at(8, 39, line, builtin ? GREEN : ACCENT);
    text_at(8, 63, name, TEXT);
    box(8, 88, LCD_WIDTH - 16, 58, SURFACE);
    draw_wrapped(14, 94, LCD_WIDTH - 28, 3, principle, MUTED);
    if (builtin) {
        rb->snprintf(line, sizeof(line), "预期 OUT FF = %02X，随后 HLT", (unsigned int)result);
        text_at(8, 152, line, TEXT);
        if (user_demo_count == 0)
            text_at(8, 170, "暂无有效用户例，可放入 .a8d 文件。", MUTED);
    } else if (valid) {
        rb->snprintf(line, sizeof(line), "起始 %04X 字节 %d 末 SW %04X",
                     (unsigned int)user.start, user.byte_count, (unsigned int)user.switches);
        text_at(8, 152, line, TEXT);
        draw_wrapped(8, 170, LCD_WIDTH - 16, 1, user.expected, MUTED);
    } else if (user_demo_count == 0) {
        text_at(8, 152, "目录不存在或没有有效 .a8d 文件。", MUTED);
    }
    text_at(8, 188, "按 PLAY 看原理与复现步骤。", ACCENT);
    text_at(8, LCD_HEIGHT - 30, "滚轮/左右选例", TEXT);
    text_at(8, LCD_HEIGHT - 15, "中键运行  播放原理  菜单返回", MUTED);
    rb->lcd_update();
}

static enum plugin_status demo_browser(void)
{
    static int selected;
    int total, btn;
    scan_user_demos();
    total = demo_total();
    if (total <= 0) return PLUGIN_OK;
    if (selected >= total) selected = total - 1;
    for (;;) {
        draw_demo_browser(selected);
        btn = rb->button_get(true);
        if (btn & BUTTON_REL) continue;
        switch (btn & ~BUTTON_REPEAT) {
        case BUTTON_SCROLL_FWD:
        case BUTTON_RIGHT:
            selected = (selected + 1) % total;
            break;
        case BUTTON_SCROLL_BACK:
        case BUTTON_LEFT:
            selected = (selected + total - 1) % total;
            break;
        case BUTTON_SELECT:
            if (btn & BUTTON_REPEAT) break;
            if (selected < DEMO_COUNT) {
                install_builtin_demo(selected);
                return PLUGIN_OK;
            } else {
                int index = selected - DEMO_COUNT;
                if (index >= 0 && index < user_demo_count &&
                    install_user_demo(user_demo_index[index].filename))
                    return PLUGIN_OK;
                le_ui_splash(HZ, "用户用例无效；检查文件格式");
                scan_user_demos();
                total = demo_total();
                if (selected >= total) selected = total - 1;
                if (total <= 0) return PLUGIN_OK;
            }
            break;
        case BUTTON_PLAY:
            if (btn & BUTTON_REPEAT) break;
            if (selected < DEMO_COUNT)
                show_builtin_help(selected);
            else {
                struct user_demo user;
                int index = selected - DEMO_COUNT;
                if (index >= 0 && index < user_demo_count &&
                    parse_user_demo(user_demo_index[index].filename, &user))
                    show_user_help(&user);
                else
                    le_ui_splash(HZ, "无法读取该用户用例");
            }
            break;
        case BUTTON_MENU:
            if (!(btn & BUTTON_REPEAT)) return PLUGIN_OK;
            break;
        default:
            if (rb->default_event_handler(btn) == SYS_USB_CONNECTED)
                return PLUGIN_USB_CONNECTED;
            break;
        }
    }
}
static void toggle_run(void)
{
    if (!altair.running && altair.cpu.halted)
        le_ui_splash(HZ, "已停机：检查新地址或复位");
    else
        altair.running = !altair.running;
}

static void switch_action(void)
{
    if (selection < 16) {
        altair.switches ^= 1u << (15 - selection);
        return;
    }
    switch (selection - 16) {
    case 0: altair_examine(false); break;
    case 1: altair_examine(true); break;
    case 2: altair_deposit(false); break;
    case 3: altair_deposit(true); break;
    case 4: altair.running = false; altair_step(); break;
    case 5: altair_reset_cpu(); break;
    case 6: altair.switches = 0; break;
    case 7: altair.switches = 0xffff; break;
    }
}

static enum plugin_status send_line(void)
{
    char input[128];
    unsigned int i, length;
    int result;
    input[0] = '\0';
    rb->lcd_setfont(FONT_UI);
    result = rb->kbd_input(input, sizeof(input), NULL);
    if (result < 0)
        return PLUGIN_OK;
    length = rb->strlen(input);
    for (i = 0; i < length; i++) {
        if ((unsigned char)input[i] >= 0x80) {
            le_ui_splash(HZ, "串口终端仅接受 ASCII 字符");
            return PLUGIN_OK;
        }
        if (uppercase_input && input[i] >= 'a' && input[i] <= 'z')
            input[i] -= 'a' - 'A';
    }
    input[length++] = '\r';
    if (!altair_receive(input, length))
        le_ui_splash(HZ, "输入队列已满，请先运行 CPU");
    else {
        tty_back = 0;
        page = PAGE_TERMINAL;
    }
    return PLUGIN_OK;
}

static bool choose_binary(char *path, size_t size)
{
    struct browse_context browse = {
        .dirfilter = SHOW_ALL,
        .flags = BROWSE_SELECTONLY | BROWSE_NO_CONTEXT_MENU,
        .title = "加载 Altair 二进制文件",
        .icon = Icon_NOICON,
        .root = "/",
        .buf = path,
        .bufsize = size,
    };
    rb->lcd_setfont(FONT_UI);
    rb->rockbox_browse(&browse);
    return (browse.flags & BROWSE_SELECTED) != 0;
}

static bool hex_address(uint16_t *address)
{
    char input[12];
    unsigned int value = 0;
    int i;
    rb->strlcpy(input, "0000", sizeof(input));
    if (rb->kbd_input(input, sizeof(input), NULL) < 0)
        return false;
    if (rb->strlen(input) == 0 || rb->strlen(input) > 4)
        return false;
    for (i = 0; input[i]; i++) {
        char c = input[i];
        unsigned int digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return false;
        value = value * 16 + digit;
    }
    *address = value;
    return true;
}

static void load_basic(void)
{
    if (!altair_load_binary(ROM_PATH, 0, 0x4000)) {
        le_ui_splash(HZ * 2, "BASIC 文件缺失或无效\naltair8800/4kbas32.bin");
        return;
    }
    altair.switches = 0; /* Select 88-SIO before BASIC reads IN FF. */
    program_name = "4K BASIC";
    page = PAGE_TERMINAL;
    tty_back = tty_pan = 0;
    altair.running = true;
    le_ui_splash(HZ * 2, "按提示逐行输入：\n16384 → 32 → Y");
}

static void load_binary(void)
{
    char path[MAX_PATH];
    uint16_t address;
    if (!choose_binary(path, sizeof(path)))
        return;
    if (!hex_address(&address)) {
        le_ui_splash(HZ, "地址须为 1 至 4 位十六进制数");
        return;
    }
    if (!altair_load_binary(path, address, LE_RAM_SIZE)) {
        le_ui_splash(HZ * 2, "加载失败，请检查大小和地址");
        return;
    }
    program_name = "二进制";
    tty_back = tty_pan = 0;
    page = PAGE_PANEL;
}

static enum plugin_status help(void)
{
    static const char * const lines[] = {
        "Altair 8800 操作指南", "",
        "左右键切换三个页面。", "播放键切换运行与停止。",
        "菜单键打开机器选项。", "",
        "面板：中键停止并执行", "一条 8080 指令。", "",
        "开关：滚轮选择位或操作，", "中键切换开关或执行操作。",
        "高八位 A15..A8 为感测输入。", "低八位 A7..A0 为写入数据。",
        "检查：开关值设为地址及 PC。", "查下一：地址加一并设置 PC。",
        "写入：低八位写入当前地址。", "写下一：地址加一，再写入。",
        "复位保留 RAM 和开关。", "加载程序或演示会替换 RAM。", "",
        "终端：中键打开系统键盘。", "确认后向串口发送一行。",
        "空行发送回车。滚轮查历史。", "菜单中的右移可查看右侧列。", "",
        "4K BASIC 启动时依次输入：", "16384，然后 32，然后 Y。",
        "试试：PRINT 2+2", "菜单可发送 Ctrl-C 中断。",
        "SIO 端口：00/01 和 10/11。", "IN FF 读取高八位开关。",
        "OUT FF 控制输出指示灯。", "",
        "停机后检查新地址或复位。", "RAM、ROM、终端共用内存池。",
        "返回电脑列表后统一清零。"
    };
    return le_ui_help(lines, COUNT(lines));
}

static enum plugin_status options(bool *exit_machine)
{
    int selected = 0;
    int choice;
    struct viewport menu_vp;
    MENUITEM_STRINGLIST(menu, "Altair 8800", NULL,
        "继续", "前面板", "开关输入", "串行终端",
        "加载 4K BASIC", "加载二进制文件…", "演示程序",
        "发送一行…", "发送回车", "发送 Ctrl-C",
        "终端向右平移", "清空终端", "切换自动大写",
        "复位 CPU（保留内存）", "帮助与操作", "返回电脑列表");
    rb->viewport_set_defaults(&menu_vp, SCREEN_MAIN);
    menu_vp.font = le_ui_font;
    rb->lcd_setfont(le_ui_font);
    choice = rb->do_menu(&menu, &selected, &menu_vp, false);
    rb->lcd_set_viewport(NULL);
    if (choice == MENU_ATTACHED_USB)
        return PLUGIN_USB_CONNECTED;
    switch (choice) {
    case 1: page = PAGE_PANEL; break;
    case 2: page = PAGE_SWITCHES; break;
    case 3: page = PAGE_TERMINAL; break;
    case 4: load_basic(); break;
    case 5: load_binary(); break;
    case 6: return demo_browser();
    case 7: return send_line();
    case 8:
        if (!altair_receive("\r", 1)) le_ui_splash(HZ, "输入队列已满");
        break;
    case 9:
        if (!altair_receive("\003", 1)) le_ui_splash(HZ, "输入队列已满");
        break;
    case 10: {
        int cols = (LCD_WIDTH - 12) / 6;
        int max_pan = ALTAIR_TTY_COLS - cols;
        tty_pan += 12;
        if (tty_pan > max_pan) tty_pan = tty_pan == max_pan + 12 ? 0 : max_pan;
        page = PAGE_TERMINAL;
        break;
    }
    case 11: altair_clear_terminal(); tty_back = 0; break;
    case 12:
        uppercase_input = !uppercase_input;
        le_ui_splash(HZ, uppercase_input ? "自动转大写：开" : "自动转大写：关");
        break;
    case 13: altair_reset_cpu(); break;
    case 14: return help();
    case 15: *exit_machine = true; break;
    }
    return PLUGIN_OK;
}

enum plugin_status altair_run(const void *parameter)
{
    enum plugin_status status = PLUGIN_OK;
    unsigned int cycle_budget = 0;
    long last_tick, last_draw;
    bool exit_machine = false;
    fb_data *backdrop = rb->lcd_get_backdrop();
    (void)parameter;
    rb->lcd_set_backdrop(NULL);
#ifdef HAVE_WHEEL_POSITION
    rb->wheel_send_events(true);
#endif
    rb->button_clear_queue();
    page = PAGE_PANEL;
    selection = tty_back = tty_pan = 0;
    uppercase_input = true;
    scan_user_demos();
    program_name = "流水灯";
    altair_demo(false);
    altair.running = true;
    last_tick = *rb->current_tick;
    last_draw = last_tick - HZ;
    while (!exit_machine) {
        int btn;
        long now = *rb->current_tick;
        long elapsed = now - last_tick;
        if (elapsed > 0) {
            if (elapsed > HZ / 10) elapsed = HZ / 10;
            if (altair.running) {
                cycle_budget += elapsed * (2000000u / HZ);
                if (cycle_budget > 100000u) cycle_budget = 100000u;
            }
            last_tick = now;
        }
        if (altair.running && cycle_budget) {
            unsigned int before = altair.cpu.cyc;
            unsigned int slice = cycle_budget < 10000 ? cycle_budget : 10000;
            unsigned int spent;
            altair_run_cycles(slice);
            spent = altair.cpu.cyc - before;
            cycle_budget = spent < cycle_budget ? cycle_budget - spent : 0;
        }
        else
            cycle_budget = 0;
        if (now - last_draw >= HZ / 20) {
            draw();
            last_draw = now;
        }
        btn = cycle_budget ? rb->button_get(false) : rb->button_get_w_tmo(1);
        if (btn == BUTTON_NONE) {
            rb->yield();
            continue;
        }
        if (btn & BUTTON_REL)
            continue;
        switch (btn & ~BUTTON_REPEAT) {
        case BUTTON_LEFT:
            page = (page + PAGE_COUNT - 1) % PAGE_COUNT;
            break;
        case BUTTON_RIGHT:
            page = (page + 1) % PAGE_COUNT;
            break;
        case BUTTON_SCROLL_FWD:
        case BUTTON_SCROLL_BACK: {
            int delta = (btn & BUTTON_SCROLL_FWD) ? 1 : -1;
            if (page == PAGE_SWITCHES)
                selection = (selection + delta + 24) % 24;
            else if (page == PAGE_TERMINAL) {
                tty_back -= delta;
                if (tty_back < 0) tty_back = 0;
                if (tty_back > (int)altair.tty_row) tty_back = altair.tty_row;
            }
            break;
        }
        case BUTTON_SELECT:
            if (btn & BUTTON_REPEAT) break;
            if (page == PAGE_SWITCHES)
                switch_action();
            else if (page == PAGE_TERMINAL)
                status = send_line();
            else {
                altair.running = false;
                altair_step();
            }
            break;
        case BUTTON_PLAY:
            if (!(btn & BUTTON_REPEAT)) toggle_run();
            break;
        case BUTTON_MENU:
            if (!(btn & BUTTON_REPEAT))
                status = options(&exit_machine);
            break;
        default:
            if (rb->default_event_handler(btn) == SYS_USB_CONNECTED)
                status = PLUGIN_USB_CONNECTED;
            break;
        }
        if (status != PLUGIN_OK)
            break;
        /* Native menus/keyboard may block for seconds: never catch up that time. */
        last_tick = *rb->current_tick;
        cycle_budget = 0;
        last_draw = last_tick - HZ;
    }
    altair.running = false;
    rb->memset(&altair, 0, sizeof(altair));
    rb->lcd_setfont(FONT_UI);
    rb->lcd_set_viewport(NULL);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_backdrop(backdrop);
    rb->button_clear_queue();
#ifdef HAVE_WHEEL_POSITION
    rb->wheel_send_events(true);
#endif
    return status;
}
