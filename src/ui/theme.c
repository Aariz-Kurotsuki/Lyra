#include "ui/theme.h"

#include <string.h>

static const AteTheme themes[] = {
    {"blue-rose", "Blue Rose",
     "#f8fbff", "#e7eef9", "#1f2a3d", "#5e6f88",
     "#bdd6f7", "#1f2a3d", "#edf4ff", "#467ed8", "#bfcfe4",
     "#e7eef9", "#e7eef9", "#1f2a3d", "#e2eaf6", "#d5e3f7", "#f8fbff",
     {"#365fbf", "#2b7896", "#2f7d5b", "#8a9ab1", "#a35a2a",
      "#7a4fbf", "#2c63c7", "#2f6fd0", "#6b7f99"}},
    {"rose", "Rose",
     "#fff8fa", "#f2e5ea", "#3a2430", "#7a5c68",
     "#eebfd0", "#3a2430", "#f9eaf0", "#d9467a", "#d9bfc9",
     "#f2e5ea", "#efe1e7", "#3a2430", "#f6dfe7", "#efd0dc", "#fff8fa",
     {"#b43368", "#9c4f73", "#2f7d6b", "#b69aa8", "#b06a3e",
      "#8f4fa8", "#c02f66", "#2f6fbf", "#7a5c68"}},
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
    {"paper", "Paper",
     "#fbfaf7", "#f1efe9", "#2a2a2a", "#77736a",
     "#d9e6f5", "#2a2a2a", "#f5f2ea", "#2f6fd0", "#d8d3c8",
     "#f1efe9", "#f1efe9", "#2a2a2a", "#e7e3da", "#ddd8cc", "#fbfaf7",
     {"#1f4f9c", "#2b6f7a", "#2f7d5b", "#9a958a", "#a35a2a",
      "#7a4fbf", "#1f4f9c", "#2f6fd0", "#6b665d"}},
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
