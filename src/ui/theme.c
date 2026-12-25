#include "ui/theme.h"

#include <string.h>

/* Lyra is dark-only by design: dark surfaces avoid contrast and focus
 * regressions in the custom Cairo editor, panel and dialog styling. */
static const AteTheme themes[] = {
    {"black-blue", "Black · Blue",
     "#050505", "#0a0a0a", "#f5f5f5", "#8c8c8c",
     "#1e3a5f", "#ffffff", "#10151d", "#60a5fa", "#2a2a2a",
     "#0d0d0d", "#0d0d0d", "#f5f5f5", "#141414", "#1b2430", "#101010",
     {"#60a5fa", "#38bdf8", "#86efac", "#6b7280", "#fbbf24",
      "#c4b5fd", "#7dd3fc", "#38bdf8", "#9ca3af"}},
    {"black", "Black",
     "#050505", "#0a0a0a", "#f5f5f5", "#8c8c8c",
     "#3f3f46", "#ffffff", "#121212", "#ffffff", "#2a2a2a",
     "#0d0d0d", "#0d0d0d", "#f5f5f5", "#141414", "#242424", "#101010",
     {"#ffffff", "#d4d4d4", "#e5e5e5", "#737373", "#f0f0f0",
      "#c8c8c8", "#fafafa", "#e5e5e5", "#a3a3a3"}},
    {"black-gold", "Black · Gold",
     "#050505", "#0a0905", "#f5f5f5", "#8c8c8c",
     "#4a3a12", "#ffffff", "#17130a", "#fbbf24", "#2a2a2a",
     "#0d0d0d", "#0d0d0d", "#f5f5f5", "#141414", "#2a2312", "#101010",
     {"#fbbf24", "#fcd34d", "#a3be8c", "#78716c", "#f59e0b",
      "#fde68a", "#fcd34d", "#f59e0b", "#a8a29e"}},
    {"black-rose", "Black · Rose",
     "#050505", "#0a0709", "#f5f5f5", "#9a8f97",
     "#5b2140", "#ffffff", "#190f15", "#f472b6", "#2a2a2a",
     "#0d0d0d", "#0d0d0d", "#f5f5f5", "#141414", "#2a1722", "#101010",
     {"#f472b6", "#fb7185", "#86efac", "#7a6c75", "#fbbf24",
      "#fda4af", "#f9a8d4", "#fb7185", "#a8a29e"}},
    {"midnight", "Midnight",
     "#0f172a", "#0c1324", "#dbe6ff", "#93a6c9",
     "#2c4a73", "#ffffff", "#16213a", "#38bdf8", "#263551",
     "#121c30", "#121c30", "#dbe6ff", "#172136", "#22304d", "#172136",
     {"#7dd3fc", "#67e8f9", "#86efac", "#64748b", "#fbbf24",
      "#c4b5fd", "#38bdf8", "#38bdf8", "#93a6c9"}},
    {"nord", "Nord",
     "#2e3440", "#272c36", "#eceff4", "#a7b1c4",
     "#4c5a73", "#eceff4", "#343b4a", "#88c0d0", "#4c566a",
     "#2b303b", "#2b303b", "#eceff4", "#3b4252", "#434c5e", "#3b4252",
     {"#81a1c1", "#8fbcbb", "#a3be8c", "#7f8a9e", "#b48ead",
      "#d08770", "#88c0d0", "#88c0d0", "#d8dee9"}},
};

static int lower_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    for (; *a && *b; a++, b++) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

const char *ate_theme_default_id(void) { return themes[0].id; }

size_t ate_theme_count(void) { return sizeof themes / sizeof themes[0]; }

const AteTheme *ate_theme_at(size_t i) {
    if (i >= ate_theme_count()) return NULL;
    return &themes[i];
}

const AteTheme *ate_theme_get(const char *id) {
    if (id) {
        for (size_t i = 0; i < ate_theme_count(); i++) {
            if (lower_eq(id, themes[i].id)) return &themes[i];
        }
    }
    return &themes[0];
}
