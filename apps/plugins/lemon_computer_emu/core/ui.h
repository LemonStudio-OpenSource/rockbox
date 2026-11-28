/* Shared host UI. Emulated displays and keyboards remain ASCII. */
#ifndef LEMON_UI_H
#define LEMON_UI_H

#include "plugin.h"

/* Loaded once by the launcher; no per-machine font buffers. */
extern int le_ui_font;

static inline bool le_ui_is_utf8(const char *text)
{
    while (*text) {
        if ((unsigned char)*text++ >= 0x80)
            return true;
    }
    return false;
}

static inline int le_ui_text_font(const char *text)
{
    return le_ui_is_utf8(text) ? le_ui_font : FONT_SYSFIXED;
}

static inline int le_ui_width(const char *text)
{
    return rb->font_getstringsize((const unsigned char *)text, NULL, NULL,
                                 le_ui_text_font(text));
}

static inline void le_ui_putsxy(int x, int y, const char *text)
{
    rb->lcd_setfont(le_ui_text_font(text));
    rb->lcd_putsxy(x, y, (const unsigned char *)text);
}

/* Separate host dialogs: never push UTF-8 through an emulated ASCII screen. */
void le_ui_splash(int ticks, const char *text);
enum plugin_status le_ui_help(const char * const *lines, int count);

#endif
