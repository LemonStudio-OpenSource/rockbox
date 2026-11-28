/***************************************************************************
 * Moon phase almanac for Rockbox
 *
 * A small astronomy almanac: lunar age, illumination, a rendered moon
 * disc, the next new/full moon dates and a month calendar with a tiny
 * moon icon in every day cell.
 *
 * Integer fixed point only, classic mean lunation:
 *   age = (JD - JD(2000-01-06 18:14 UT)) mod 29.530588853 days
 * JD is the Julian Day Number of the selected day at 12:00 UT, scaled
 * by 100000 (1e-5 day).  Synodic month 2953059 units, epoch
 * 245155026000 units.  Illumination = (1 - cos(phase angle)) / 2 with
 * Bhaskara I's fixed point sine (error well below 1 percent).
 *
 * GPLv2 or later.  No warranty.
 **************************************************************************/

#include "plugin.h"
#include "lib/pluginlib_actions.h"
#include "lib/cjk_font.h"

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

/* 1e-5 day units: 29.530588853 * 1e5 = 2953058.8853 -> 2953059 */
#define SYNODIC_X100000    2953059L
#define DAY_X100000        100000L
#define EPOCH_JD_X100000   245155026000LL  /* 2000-01-06 18:14 UT * 1e5    */
#define PHASE_WINDOW       70000L          /* +/- 0.7 day                 */

#define JDN_MIN            2415021L        /* 1900-01-01                  */
#define JDN_MAX            2524593L        /* 2199-12-31                  */

#define VIEW_MOON          0
#define VIEW_CALENDAR      1

enum
{
    PHASE_NEW = 0, PHASE_WAXING_CRESCENT, PHASE_FIRST_QUARTER,
    PHASE_WAXING_GIBBOUS, PHASE_FULL, PHASE_WANING_GIBBOUS,
    PHASE_LAST_QUARTER, PHASE_WANING_CRESCENT, PHASE_COUNT
};

struct moon_info
{
    int illum;          /* 0..100 percent                           */
    int cos10000;       /* cosine of phase angle, -10000..10000     */
    int waxing;         /* 1 while the lit fraction grows           */
    int phase;          /* PHASE_*                                  */
    int days_new;       /* days to the next new moon                */
    int days_full;      /* days to the next full moon               */
};

static const struct button_mapping *plugin_contexts[] = { pla_main_ctx };

static int32_t g_jdn;   /* selected day as a Julian Day Number          */
static int g_view;      /* VIEW_MOON or VIEW_CALENDAR                   */

static const char *const phase_names[PHASE_COUNT] =
{
    "新月", "娥眉月", "上弦月", "盈凸月",
    "满月", "亏凸月", "下弦月", "残月"
};

static const char *const month_names[12] =
{
    "1月", "2月", "3月", "4月", "5月", "6月",
    "7月", "8月", "9月", "10月", "11月", "12月"
};

static const char *const weekday_names[2][7] =
{
    { "日", "一", "二", "三", "四", "五", "六" },
    { "日", "一", "二", "三", "四", "五", "六" }
};

/* ---- calendar helpers ------------------------------------------------- */

static int days_in_month(int year, int month)
{
    static const signed char dm[12] =
        { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

    if (month < 1 || month > 12)
        return 31;
    if (month == 2 && ((year % 4 == 0 && year % 100 != 0)
                       || year % 400 == 0))
        return 29;
    return dm[month - 1];
}

/* Gregorian date -> Julian Day Number. */
static int32_t jdn_from_date(int year, int month, int day)
{
    int a = (14 - month) / 12;
    int y = year + 4800 - a;
    int m = month + 12 * a - 3;

    return (int32_t)(day + (153 * m + 2) / 5 + 365 * y + y / 4 - y / 100
                     + y / 400 - 32045);
}

/* Julian Day Number -> Gregorian date. */
static void date_from_jdn(int32_t jdn, int *year, int *month, int *day)
{
    int32_t a = jdn + 32044;
    int32_t b = (4 * a + 3) / 146097;
    int32_t c = a - (146097 * b) / 4;
    int32_t d = (4 * c + 3) / 1461;
    int32_t e = c - (1461 * d) / 4;
    int32_t m = (5 * e + 2) / 153;

    *day = (int)(e - (153 * m + 2) / 5 + 1);
    *month = (int)(m + 3 - 12 * (m / 10));
    *year = (int)(100 * b + d - 4800 + m / 10);
}

static void step_day(int delta)
{
    g_jdn += delta;
    if (g_jdn < JDN_MIN) g_jdn = JDN_MIN;
    if (g_jdn > JDN_MAX) g_jdn = JDN_MAX;
}

static void step_month(int delta)
{
    int year, month, day, dim;

    date_from_jdn(g_jdn, &year, &month, &day);
    month += delta;
    while (month < 1)
    {
        month += 12; year--;
    }
    while (month > 12)
    {
        month -= 12; year++;
    }
    dim = days_in_month(year, month);
    if (day > dim)
        day = dim;
    g_jdn = jdn_from_date(year, month, day);
    if (g_jdn < JDN_MIN) g_jdn = JDN_MIN;
    if (g_jdn > JDN_MAX) g_jdn = JDN_MAX;
}

/* ---- astronomy -------------------------------------------------------- */

/* Bhaskara I's sine approximation, x10 in 0..1800 (tenths of a degree).
 * Returns sin(x) * 10000.  The denominator is at least 3240000. */
static int sin_deg10(int x10)
{
    int32_t p = (int32_t)x10 * (1800 - x10);
    int64_t num = (int64_t)4 * (int64_t)p * 10000;
    int32_t den = 4050000 - p;

    return (int)(num / den);
}

/* cos(phase angle), phase angle in tenths of a degree. */
static int cos_deg10(int deg10)
{
    int x = deg10 + 900;

    if (x >= 3600)
        x -= 3600;
    if (x > 1800)
        return -sin_deg10(x - 1800);
    return sin_deg10(x);
}

static int32_t dist32(int32_t a, int32_t b)
{
    return (a > b) ? a - b : b - a;
}

/* Phase name from the lunar age (1e-5 day units) and illumination. */
static int phase_of(int32_t age, int illum)
{
    int32_t half = SYNODIC_X100000 / 2;
    int32_t quarter = SYNODIC_X100000 / 4;

    if (illum == 0)         /* 0 percent is always a new moon day     */
        return PHASE_NEW;
    if (illum >= 100)       /* and 100 percent is always a full moon  */
        return PHASE_FULL;
    if ((age <= half ? age : SYNODIC_X100000 - age) <= PHASE_WINDOW)
        return PHASE_NEW;
    if (dist32(age, half) <= PHASE_WINDOW)
        return PHASE_FULL;
    if (age <= half)
    {
        if (dist32(age, quarter) <= PHASE_WINDOW)
            return PHASE_FIRST_QUARTER;
        return (age < quarter) ? PHASE_WAXING_CRESCENT
                               : PHASE_WAXING_GIBBOUS;
    }
    if (dist32(age, quarter * 3) <= PHASE_WINDOW)
        return PHASE_LAST_QUARTER;
    return (age < quarter * 3) ? PHASE_WANING_GIBBOUS
                               : PHASE_WANING_CRESCENT;
}

/* Fill in illumination, phase name and the next new/full moons. */
static void moon_calc(int32_t jdn, struct moon_info *mi)
{
    int64_t age, rem;
    int deg10;
    /* sample the selected day at 12:00 UT */
    age = ((int64_t)jdn * DAY_X100000 - EPOCH_JD_X100000)
          % SYNODIC_X100000;
    if (age < 0) age += SYNODIC_X100000;
    deg10 = (int)((age * 3600 + SYNODIC_X100000 / 2) / SYNODIC_X100000);
    if (deg10 >= 3600) deg10 -= 3600;
    mi->cos10000 = cos_deg10(deg10);
    mi->illum = (10000 - mi->cos10000) / 200;
    mi->waxing = (deg10 < 1800) ? 1 : 0;
    mi->phase = phase_of((int32_t)age, mi->illum);

    /* round the remaining time to the nearest calendar day */
    rem = SYNODIC_X100000 - age;
    mi->days_new = (int)((rem + DAY_X100000 / 2) / DAY_X100000);
    if (age <= SYNODIC_X100000 / 2)
        rem = SYNODIC_X100000 / 2 - age;
    else
        rem = SYNODIC_X100000 + SYNODIC_X100000 / 2 - age;
    mi->days_full = (int)((rem + DAY_X100000 / 2) / DAY_X100000);
}

#if defined(HAVE_LCD_COLOR) && LCD_DEPTH > 1
#define MOON_BG       LCD_RGBPACK(12, 19, 29)
#define MOON_SURFACE  LCD_RGBPACK(23, 36, 51)
#define MOON_EDGE     LCD_RGBPACK(49, 68, 86)
#define MOON_TEXT     LCD_RGBPACK(232, 238, 242)
#define MOON_MUTED    LCD_RGBPACK(147, 166, 181)
#define MOON_ACCENT   LCD_RGBPACK(242, 179, 95)
#define MOON_GOOD     LCD_RGBPACK(112, 219, 165)
#define MOON_DARK     LCD_RGBPACK(55, 66, 80)
#define MOON_LIT      LCD_RGBPACK(248, 214, 132)
#elif LCD_DEPTH > 1
#define MOON_BG       LCD_DEFAULT_BG
#define MOON_SURFACE  LCD_LIGHTGRAY
#define MOON_EDGE     LCD_DEFAULT_FG
#define MOON_TEXT     LCD_DEFAULT_FG
#define MOON_MUTED    LCD_DEFAULT_FG
#define MOON_ACCENT   LCD_DEFAULT_FG
#define MOON_GOOD     LCD_DEFAULT_FG
#define MOON_DARK     LCD_LIGHTGRAY
#define MOON_LIT      LCD_DEFAULT_FG
#else
#define MOON_BG       0
#define MOON_SURFACE  0
#define MOON_EDGE     0
#define MOON_TEXT     0
#define MOON_MUTED    0
#define MOON_ACCENT   0
#define MOON_GOOD     0
#define MOON_DARK     0
#define MOON_LIT      0
#endif

static void put_text(int x, int y, const char *text)
{
    rb->lcd_putsxy(x, y, (const unsigned char *)text);
}

static int font_height(void)
{
    int w = 6;
    int h = 8;
    rb->lcd_getstringsize((const unsigned char *)"A", &w, &h);
    return (h > 0) ? h : 8;
}

static int text_width(const char *text)
{
    int w = 0;
    rb->lcd_getstringsize((const unsigned char *)text, &w, NULL);
    return w;
}

static void moon_set_fg(unsigned color)
{
#if LCD_DEPTH > 1
    rb->lcd_set_foreground(color);
#else
    (void)color;
#endif
}

static void moon_ui_begin(void)
{
#if LCD_DEPTH > 1
    rb->lcd_set_background(MOON_BG);
#endif
    moon_set_fg(MOON_TEXT);
    rb->lcd_clear_display();
}

static int moon_header(const char *title, const char *tag)
{
    int fh = font_height();
    int h = fh + 8;
    int tw;

#if LCD_DEPTH > 1
    moon_set_fg(MOON_SURFACE);
    rb->lcd_fillrect(0, 0, LCD_WIDTH, h);
    moon_set_fg(MOON_ACCENT);
    rb->lcd_fillrect(0, h - 2, LCD_WIDTH, 2);
#endif
    moon_set_fg(MOON_TEXT);
    put_text(8, 4, title);
    if (tag != NULL)
    {
        tw = text_width(tag);
        moon_set_fg(MOON_MUTED);
        put_text(LCD_WIDTH - tw - 8, 4, tag);
    }
    return h;
}

static void moon_panel(int x, int y, int w, int h)
{
    if (w <= 2 || h <= 2)
        return;
#if LCD_DEPTH > 1
    moon_set_fg(MOON_SURFACE);
    rb->lcd_fillrect(x, y, w, h);
#endif
    moon_set_fg(MOON_EDGE);
    rb->lcd_drawrect(x, y, w, h);
    moon_set_fg(MOON_TEXT);
}

static void moon_footer(int y, const char *hint)
{
#if LCD_DEPTH > 1
    moon_set_fg(MOON_SURFACE);
    rb->lcd_fillrect(0, y, LCD_WIDTH, LCD_HEIGHT - y);
    moon_set_fg(MOON_EDGE);
    rb->lcd_fillrect(0, y, LCD_WIDTH, 1);
#else
    moon_set_fg(MOON_EDGE);
    rb->lcd_drawline(0, y, LCD_WIDTH - 1, y);
#endif
    moon_set_fg(MOON_MUTED);
    put_text(8, y + 3, hint);
}

/* Integer square root for the scanline half width of the disc. */
static int isqrt_i(int value)
{
    int lo = 0;
    int hi = 128;
    int mid;
    while (lo < hi)
    {
        mid = (lo + hi + 1) / 2;
        if (mid * mid <= value)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

/* One horizontal run of the moon.  On colour/greyscale the caller has set
 * the foreground colour; on 1 bit LCDs the dark side is a 50 percent
 * checkerboard so that the disc stays visible. */
static void moon_hspan(int x, int y, int width, int dark)
{
    if (width <= 0)
        return;
#if LCD_DEPTH > 1
    (void)dark;
    rb->lcd_fillrect(x, y, width, 1);
#else
    if (dark)
    {
        int i;
        for (i = 0; i < width; i++)
        {
            if (((x + i + y) & 1) == 0)
                rb->lcd_drawpixel(x + i, y);
        }
    }
    else
    {
        rb->lcd_fillrect(x, y, width, 1);
    }
#endif
}

/* Draw a moon disc.  The terminator is an ellipse: on each scanline its
 * offset from the centre is cos(phase) times that scanline's half width.
 * Waxing means the lit limb is on the right, waning on the left. */
static void draw_disc(int cx, int cy, int r, int illum, int cos10000,
                      int waxing)
{
    int dy, t;
    if (r < 1 || r > 80) return;
    moon_set_fg(MOON_DARK);
    for (dy = -r; dy <= r; dy++)
    {
        int w = isqrt_i(r * r - dy * dy);
        int dark_x, dark_w;
        t = (int)(((int32_t)cos10000 * w) / 10000);
        dark_x = waxing ? -w : -t + 1;
        dark_w = w + t;
        if (illum <= 0) { dark_x = -w; dark_w = 2 * w + 1; }
        if (illum >= 100) dark_w = 0;
        moon_hspan(cx + dark_x, cy + dy, dark_w, 1);
    }
    moon_set_fg(MOON_LIT);
    for (dy = -r; dy <= r && illum > 0; dy++)
    {
        int w = isqrt_i(r * r - dy * dy);
        int lit_x, lit_w;
        t = (int)(((int32_t)cos10000 * w) / 10000);
        lit_x = waxing ? t : -w;
        lit_w = w - t + 1;
        if (illum >= 100) { lit_x = -w; lit_w = 2 * w + 1; }
        moon_hspan(cx + lit_x, cy + dy, lit_w, 0);
    }
    moon_set_fg(MOON_TEXT);
}

/* ---- moon view -------------------------------------------------------- */

static void draw_moon_view(void)
{
    struct moon_info mi;
    char buf[48];
    int year, month, day, ny, nm, nd;
    int fh, header_h, footer_y, card_y, card_h;
    int top, bottom, radius, cx, cy, info_y, tw;

    date_from_jdn(g_jdn, &year, &month, &day);
    moon_calc(g_jdn, &mi);
    fh = font_height();

    moon_ui_begin();
    header_h = moon_header("月相", "ALMANAC");
    footer_y = LCD_HEIGHT - fh - 10;

    card_y = header_h + 5;
    card_h = 2 * fh + 14;
    moon_panel(7, card_y, LCD_WIDTH - 14, card_h);
    rb->snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
    moon_set_fg(MOON_ACCENT);
    put_text(15, card_y + 5, buf);
    rb->snprintf(buf, sizeof(buf), "%d%%", mi.illum);
    tw = text_width(buf);
    moon_set_fg(MOON_TEXT);
    put_text(LCD_WIDTH - tw - 15, card_y + 5, buf);
    moon_set_fg(MOON_MUTED);
    put_text(15, card_y + fh + 5, phase_names[mi.phase]);
    moon_set_fg(MOON_EDGE);
    rb->lcd_fillrect(15, card_y + card_h - 5, LCD_WIDTH - 30, 1);

    /* Keep the disc prominent while reserving a compact two-line event card. */
    top = card_y + card_h + 7;
    bottom = footer_y - 2 * fh - 13;
    radius = (bottom - top) / 2 - 2;
    if (radius > (LCD_WIDTH - 18) / 2) radius = (LCD_WIDTH - 18) / 2;
    if (radius > 80) radius = 80;
    if (radius < 3) radius = 0;
    if (radius > 0)
    {
        cx = LCD_WIDTH / 2;
        cy = (top + bottom) / 2;
        draw_disc(cx, cy, radius, mi.illum, mi.cos10000, mi.waxing);
    }

    info_y = bottom + 4;
    moon_panel(7, info_y, LCD_WIDTH - 14, 2 * fh + 8);
    date_from_jdn(g_jdn + mi.days_new, &ny, &nm, &nd);
    rb->snprintf(buf, sizeof(buf), "新月 %04d-%02d-%02d · %d天",
                 ny, nm, nd, mi.days_new);
    moon_set_fg(MOON_TEXT);
    put_text(15, info_y + 4, buf);
    date_from_jdn(g_jdn + mi.days_full, &ny, &nm, &nd);
    rb->snprintf(buf, sizeof(buf), "满月 %04d-%02d-%02d · %d天",
                 ny, nm, nd, mi.days_full);
    moon_set_fg(MOON_TEXT);
    put_text(15, info_y + fh + 4, buf);

    moon_footer(footer_y, "左右:日期 上下:月份 选择:月历");
}

/* ---- calendar view ---------------------------------------------------- */

static void draw_calendar_view(void)
{
    struct moon_info mi;
    char buf[48];
    int year, month, day, fh, tw;
    int header_h, footer_y, card_y, card_h;
    int cell_w, cell_h, grid_x, weekday_y, grid_top, grid_bottom;
    int first_jdn, first_wday, ndays, show_icons, icon_r;
    int i, daynum, col, row, x, gy;

    date_from_jdn(g_jdn, &year, &month, &day);
    moon_calc(g_jdn, &mi);
    fh = font_height();

    moon_ui_begin();
    header_h = moon_header("月历", "CALENDAR");
    footer_y = LCD_HEIGHT - fh - 10;

    card_y = header_h + 5;
    card_h = 2 * fh + 5;
    moon_panel(7, card_y, LCD_WIDTH - 14, card_h);
    rb->snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
    moon_set_fg(MOON_ACCENT);
    put_text(15, card_y + 4, buf);
    rb->snprintf(buf, sizeof(buf), "%d%%", mi.illum);
    tw = text_width(buf);
    moon_set_fg(MOON_TEXT);
    put_text(LCD_WIDTH - tw - 15, card_y + 4, buf);
    rb->snprintf(buf, sizeof(buf), "%04d年%s", year, month_names[month - 1]);
    tw = text_width(buf);
    moon_set_fg(MOON_TEXT);
    put_text(LCD_WIDTH - tw - 15, card_y + fh + 4, buf);
    moon_set_fg(MOON_MUTED);
    put_text(15, card_y + fh + 4, phase_names[mi.phase]);

    cell_w = (LCD_WIDTH - 14) / 7;
    if (cell_w < 7) cell_w = 7;
    if (cell_w > 46) cell_w = 46;
    grid_x = (LCD_WIDTH - 7 * cell_w) / 2;
    weekday_y = card_y + card_h + 4;
    grid_top = weekday_y + fh + 3;
    grid_bottom = footer_y - 2;
    cell_h = (grid_bottom - grid_top) / 6;
    if (cell_h < 1) cell_h = 1;
    if (cell_h > 30) cell_h = 30;
    show_icons = (cell_h >= fh + 4 && cell_w >= 9);
    icon_r = (cell_h >= fh + 8) ? 2 : 1;

    moon_panel(grid_x - 3, weekday_y - 3, 7 * cell_w + 6,
               grid_bottom - weekday_y + 4);
    first_jdn = jdn_from_date(year, month, 1);
    first_wday = (int)((first_jdn + 1) % 7);
    ndays = days_in_month(year, month);

    for (col = 0; col < 7; col++)
    {
        const char *name = weekday_names[0][col];
        tw = text_width(name);
        moon_set_fg(col == 0 ? MOON_ACCENT : MOON_MUTED);
        put_text(grid_x + col * cell_w + (cell_w - tw) / 2,
                 weekday_y, name);
    }

    for (i = 0; i < first_wday + ndays; i++)
    {
        struct moon_info ci;
        int32_t cj;

        daynum = i - first_wday + 1;
        col = i % 7;
        row = i / 7;
        if (row >= 6)
            break;
        if (daynum < 1)
            continue;

        x = grid_x + col * cell_w;
        gy = grid_top + row * cell_h;
        cj = first_jdn + (daynum - 1);
        moon_calc(cj, &ci);

        if (cj == g_jdn)
        {
#if LCD_DEPTH > 1
            moon_set_fg(MOON_ACCENT);
            rb->lcd_fillrect(x + 1, gy + 1, cell_w - 2, cell_h - 2);
#endif
        }
        moon_set_fg(cj == g_jdn ? MOON_BG : (col == 0 ? MOON_ACCENT : MOON_TEXT));
        rb->snprintf(buf, sizeof(buf), "%d", daynum);
        tw = text_width(buf);
        put_text(x + (cell_w - tw) / 2, gy + 1, buf);

        if (show_icons)
        {
            int icon_size = 2 * icon_r + 1;
            int icon_x = x + (cell_w - icon_size) / 2;
            int icon_y = gy + fh + 1;
            draw_disc(icon_x + icon_r, icon_y + icon_r, icon_r,
                      ci.illum, ci.cos10000, ci.waxing);
        }

        if (cj == g_jdn && cell_w > 4 && cell_h > 4)
        {
            moon_set_fg(MOON_ACCENT);
            rb->lcd_drawrect(x + 1, gy + 1, cell_w - 2, cell_h - 2);
        }
    }

    moon_footer(footer_y, "左右:月份 上下:日期 选择:月相");
}

/* ---- plugin entry point ----------------------------------------------- */

enum plugin_status plugin_start(const void *parameter)
{
    struct tm *now;
    int year = 2026, month = 1, day = 1;
    int action;
    int font_id;

    (void)parameter;
    /* default to today; without a valid RTC fall back to a fixed date that
     * can still be navigated with the keys */
    now = rb->get_time();
    if (now != NULL
        && now->tm_year + 1900 >= 1971 && now->tm_year + 1900 <= 2199
        && now->tm_mon >= 0 && now->tm_mon < 12
        && now->tm_mday >= 1 && now->tm_mday <= 31)
    {
        year = now->tm_year + 1900;
        month = now->tm_mon + 1;
        day = now->tm_mday;
    }

    g_jdn = jdn_from_date(year, month, day);
    g_view = VIEW_MOON;
#if LCD_DEPTH > 1
    rb->lcd_set_backdrop(NULL);
    rb->lcd_set_foreground(LCD_DEFAULT_FG);
    rb->lcd_set_background(LCD_DEFAULT_BG);
#endif
    rb->lcd_set_drawmode(DRMODE_SOLID);
    font_id = rb_cjk_load();
    while (1)
    {
        if (g_view == VIEW_MOON)
            draw_moon_view();
        else
            draw_calendar_view();
        rb->lcd_update();

        action = pluginlib_getaction(TIMEOUT_BLOCK, plugin_contexts,
                                     ARRAYLEN(plugin_contexts));

        switch (action)
        {
        case PLA_EXIT: case PLA_CANCEL:
#if LCD_DEPTH > 1
            rb->lcd_set_foreground(LCD_DEFAULT_FG);
            rb->lcd_set_background(LCD_DEFAULT_BG);
#endif
            rb_cjk_unload(font_id);
            return PLUGIN_OK;
        case PLA_SELECT:
            g_view = (g_view == VIEW_MOON) ? VIEW_CALENDAR : VIEW_MOON;
            break;
        case PLA_LEFT: case PLA_LEFT_REPEAT:
        case PLA_RIGHT: case PLA_RIGHT_REPEAT:
        {
            int d = (action == PLA_LEFT || action == PLA_LEFT_REPEAT) ? -1 : 1;
            if (g_view == VIEW_MOON) step_day(d); else step_month(d);
            break;
        }
        case PLA_UP: case PLA_UP_REPEAT:
        case PLA_DOWN: case PLA_DOWN_REPEAT:
        {
            int d = (action == PLA_UP || action == PLA_UP_REPEAT) ? -1 : 1;
            if (g_view == VIEW_MOON) step_month(d); else step_day(d);
            break;
        }
        default:
            break;
        }
    }
}
