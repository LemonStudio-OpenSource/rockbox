#include "plugin.h"
#include "lemon_computer_emu.h"
#include "core/mempool.h"
#include "core/ui.h"

int le_ui_font = FONT_UI;

/* One cached font shared by every host view. The full on-disk CJK font
 * uses the font API's glyph cache and is never copied into plugin BSS. */
static int load_ui_font(void)
{
    static const char * const paths[] = {
        "/lemon_computer_emu/ui-cn.fnt",
        ROCKBOX_DIR "/fonts/09-WenQangYi-Song.fnt",
        ROCKBOX_DIR "/fonts/10-WenQangYi-Song.fnt"
    };
    unsigned int i;
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        int id = rb->font_load(paths[i]);
        if (id >= 0) {
            struct font *font = rb->font_get(id);
            if (font->height <= 15)
                return id;
            rb->font_unload(id);
        }
    }
    return -1;
}

void le_ui_splash(int ticks, const char *text)
{
    struct viewport vp;
    struct viewport *saved;
    const char *start = text;
    char line[192];
    int y = 12;
    rb->viewport_set_defaults(&vp, SCREEN_MAIN);
    vp.x = vp.y = 0;
    vp.width = LCD_WIDTH;
    vp.height = LCD_HEIGHT;
    vp.font = le_ui_font;
    saved = rb->lcd_set_viewport(&vp);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_background(LCD_RGBPACK(12, 19, 29));
    rb->lcd_set_foreground(LCD_RGBPACK(232, 238, 242));
    rb->lcd_clear_display();
    while (*start && y + 15 <= LCD_HEIGHT) {
        size_t length = 0;
        while (start[length] && start[length] != '\n') {
            size_t next = length + 1;
            while (((unsigned char)start[next] & 0xc0) == 0x80)
                next++;
            if (next >= sizeof(line))
                break;
            rb->memcpy(line, start, next);
            line[next] = '\0';
            if (le_ui_width(line) > LCD_WIDTH - 16)
                break;
            length = next;
        }
        if (!length && *start != '\n')
            break;
        rb->memcpy(line, start, length);
        line[length] = '\0';
        le_ui_putsxy((LCD_WIDTH - le_ui_width(line)) / 2, y, line);
        start += length;
        if (*start == '\n') start++;
        y += 17;
    }
    rb->lcd_update();
    if (ticks > 0) rb->sleep(ticks);
    rb->lcd_set_viewport(saved);
}

enum plugin_status le_ui_help(const char * const *lines, int count)
{
    int top = 0;
    const int visible = (LCD_HEIGHT - 24) / 16;
    for (;;) {
        int i, btn;
        rb->lcd_set_viewport(NULL);
        rb->lcd_set_drawmode(DRMODE_SOLID);
        rb->lcd_set_background(LCD_RGBPACK(12, 19, 29));
        rb->lcd_set_foreground(LCD_RGBPACK(232, 238, 242));
        rb->lcd_clear_display();
        for (i = 0; i < visible && top + i < count; i++)
            le_ui_putsxy(6, 4 + i * 16, lines[top + i]);
        rb->lcd_set_foreground(LCD_RGBPACK(147, 166, 181));
        le_ui_putsxy(6, LCD_HEIGHT - 17, "滚轮翻阅  菜单或中键返回");
        rb->lcd_update();
        btn = rb->button_get(true);
        if (btn & BUTTON_REL) continue;
        switch (btn & ~BUTTON_REPEAT) {
        case BUTTON_MENU:
        case BUTTON_SELECT:
            return PLUGIN_OK;
        case BUTTON_SCROLL_FWD:
        case BUTTON_RIGHT:
            if (top + visible < count) top++;
            break;
        case BUTTON_SCROLL_BACK:
        case BUTTON_LEFT:
            if (top > 0) top--;
            break;
        default:
            if (rb->default_event_handler(btn) == SYS_USB_CONNECTED)
                return PLUGIN_USB_CONNECTED;
            break;
        }
    }
}

typedef enum plugin_status (*emu_run_fn)(const void *parameter);

struct emu_entry {
    const char *name;
    const char *description;
    emu_run_fn run;
};

static const struct emu_entry emu_table[] = {
    { "APPLE 1", "6502 · 串行终端", apple1_run },
    { "APPLE II", "6502 · 彩色图形", apple2_run },
    { "TRS-80", "Z80 · 二级 BASIC", trs80_run },
    { "ALTAIR 8800", "8080 · 面板与终端", altair_run },
};

#define EMU_COUNT ((int)(sizeof(emu_table) / sizeof(emu_table[0])))
#define COLOR_BG LCD_RGBPACK(12, 19, 29)
#define COLOR_FG LCD_RGBPACK(232, 238, 242)
#define COLOR_MUTED LCD_RGBPACK(147, 166, 181)
#define COLOR_ACCENT LCD_RGBPACK(242, 179, 95)
#define COLOR_CARD LCD_RGBPACK(23, 36, 51)
#define COLOR_SELECTED LCD_RGBPACK(49, 68, 86)

static void prepare_menu(void)
{
    rb->lcd_set_viewport(NULL);
    rb->lcd_setfont(FONT_SYSFIXED);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_background(COLOR_BG);
    rb->lcd_set_foreground(COLOR_FG);
}

static void draw_menu(int sel)
{
    int i;
    int step = (LCD_HEIGHT - 64) / EMU_COUNT;
    prepare_menu();
    rb->lcd_clear_display();
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(COLOR_ACCENT);
    le_ui_putsxy(8, 4, "柠檬电脑模拟器");
    rb->lcd_set_foreground(COLOR_MUTED);
    le_ui_putsxy(8, 23, "LEMON / 4 COMPUTERS");
    for (i = 0; i < EMU_COUNT; i++) {
        int y = 36 + i * step;
        int text_y = y + (step - 3 - 23) / 2;
        rb->lcd_set_foreground(i == sel ? COLOR_SELECTED : COLOR_CARD);
        rb->lcd_fillrect(8, y, LCD_WIDTH - 16, step - 3);
        if (i == sel) {
            rb->lcd_set_foreground(COLOR_ACCENT);
            rb->lcd_fillrect(8, y, 3, step - 3);
        }
        rb->lcd_set_foreground(i == sel ? COLOR_ACCENT : COLOR_FG);
        le_ui_putsxy(17, text_y, emu_table[i].name);
        rb->lcd_set_foreground(COLOR_MUTED);
        le_ui_putsxy(17, text_y + 8, emu_table[i].description);
    }
    rb->lcd_set_foreground(COLOR_FG);
    le_ui_putsxy(8, LCD_HEIGHT - 19, "滚轮选择 中键进入 菜单退出");
    rb->lcd_update();
}

/* -1 exits, -2 forwards USB; selection survives returning from a machine. */
static int menu_loop(void)
{
    static int sel;
    draw_menu(sel);
    for (;;) {
        int btn = rb->button_get(true);
        if (btn & BUTTON_REL)
            continue;
        switch (btn & ~BUTTON_REPEAT) {
        case BUTTON_SELECT:
            if (!(btn & BUTTON_REPEAT)) return sel;
            break;
        case BUTTON_MENU:
            if (!(btn & BUTTON_REPEAT)) return -1;
            break;
        case BUTTON_SCROLL_FWD:
        case BUTTON_RIGHT:
            sel = (sel + 1) % EMU_COUNT;
            draw_menu(sel);
            break;
        case BUTTON_SCROLL_BACK:
        case BUTTON_LEFT:
            sel = (sel + EMU_COUNT - 1) % EMU_COUNT;
            draw_menu(sel);
            break;
        default:
            if (rb->default_event_handler(btn) == SYS_USB_CONNECTED)
                return -2;
            break;
        }
    }
}

enum plugin_status plugin_start(const void *parameter)
{
    fb_data *backdrop = rb->lcd_get_backdrop();
    enum plugin_status result = PLUGIN_OK;
    int ui_font;
    (void)parameter;
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    /* Keep menus, font loading and every emulator boosted until plugin exit. */
    rb->cpu_boost(true);
#endif
    ui_font = load_ui_font();
    if (ui_font < 0) {
        rb->splash(HZ * 3, "Install /lemon_computer_emu/ui-cn.fnt");
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
        rb->cpu_boost(false);
#endif
        return PLUGIN_ERROR;
    }
    le_ui_font = ui_font;
    rb->lcd_set_backdrop(NULL);
    for (;;) {
        int sel;
        enum plugin_status status;
#ifdef HAVE_WHEEL_POSITION
        rb->wheel_send_events(true);
#endif
        rb->button_clear_queue();
        sel = menu_loop();
        if (sel < 0) {
            result = sel == -2 ? PLUGIN_USB_CONNECTED : PLUGIN_OK;
            break;
        }
        rb->lcd_set_drawmode(DRMODE_SOLID);
        rb->lcd_set_background(LCD_RGBPACK(0, 0, 0));
        rb->lcd_set_foreground(LCD_RGBPACK(255, 255, 255));
        status = emu_table[sel].run(NULL);
        /* The owner has stopped and flushed its log; release every shared
         * byte now, rather than retaining one image per emulated computer. */
        le_pool_clear();
        prepare_menu();
        rb->button_clear_queue();
        if (status != PLUGIN_OK && status != PLUGIN_ERROR) {
            result = status;
            break;
        }
    }
    le_pool_clear();
#ifdef HAVE_WHEEL_POSITION
    rb->wheel_send_events(true);
#endif
    rb->lcd_setfont(FONT_UI);
    rb->font_unload(ui_font);
    le_ui_font = FONT_UI;
    rb->lcd_set_backdrop(backdrop);
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    rb->cpu_boost(false);
#endif
    return result;
}
