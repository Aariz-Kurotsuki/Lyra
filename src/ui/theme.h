#ifndef ATE_UI_THEME_H
#define ATE_UI_THEME_H

#include <stddef.h>

#include "core/highlight.h"

typedef struct {
    const char *id;
    const char *name;
    const char *bg;
    const char *gutter_bg;
    const char *fg;
    const char *dim;
    const char *sel;
    const char *sel_text;
    const char *cur_line;
    const char *cursor;
    const char *border;
    const char *header_bg;
    const char *status_bg;
    const char *status_fg;
    const char *button_bg;
    const char *button_hover;
    const char *menu_bg;
    const char *tok[ATE_TOK_COUNT];
} AteTheme;

const AteTheme *ate_theme_get(const char *id);
const char *ate_theme_default_id(void);
size_t ate_theme_count(void);
const AteTheme *ate_theme_at(size_t i);

#endif
