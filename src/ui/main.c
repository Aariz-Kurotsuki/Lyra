#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#include <X11/Xatom.h>
#endif

#include "core/extension.h"
#include "core/fileio.h"
#include "core/gitrepo.h"
#include "core/mesh.h"
#include "core/session.h"
#include "core/status.h"
#include "ui/editor.h"
#include "ui/project_ui.h"
#include "ui/theme.h"

#ifndef ATE_VERSION
#define ATE_VERSION "0.6.0"
#endif

#define ATE_MAX_TABS ATE_SESSION_MAX_TABS
#define ATE_RECENT_MAX 8

typedef struct {
    char theme[32];
    char font[64];
    int font_size;
    int tab_width;
    bool auto_indent;
    bool line_numbers;
    bool relative_line_numbers;
    bool indent_guides;
    bool restore_session;
    int header_transparency; /* percent 0..80, default 0 (opaque) */
    bool header_blur;        /* ask compositor to blur behind header bars */
    int sidebar_transparency; /* percent 0..80, default 0 (opaque) */
    bool sidebar_blur;        /* ask compositor to blur behind side panels */
} Config;

typedef struct App App;
typedef struct Tab {
    App *app;
    GtkWidget *page;
    GtkWidget *editor_widget;
    AteEditor *ed;
    GtkWidget *change_revealer;
    GtkWidget *change_label;
    GtkWidget *change_reload_btn;
    GtkWidget *change_dismiss_btn;
    GFileMonitor *monitor;
    guint change_timer;
    gint64 disk_mtime_sec;
    gint64 disk_mtime_nsec;
    goffset disk_size;
    bool disk_exists;
    GtkWidget *tab_holder;
    GtkWidget *tab_btn;
    GtkWidget *tab_close;
} Tab;

struct App {
    GtkWidget *window;
    GtkWidget *headerbar;
    bool glass;          /* compositor + RGBA visual available (or forced) */
    bool blur_region_set;
    Tab *tabs[ATE_MAX_TABS];
    size_t tab_count;
    size_t active;
    Tab *tab;
    AteEditor *ed;
    const AteTheme *theme;
    Config cfg;
    GtkCssProvider *css;
    GtkWidget *title_label;
    GtkWidget *subtitle_label;
    GtkWidget *status_lang;
    GtkWidget *status_theme;
    GtkWidget *status_pos;
    GtkWidget *status_dirty;
    GtkWidget *status_mesh;
    GtkWidget *status_repo;
    GtkWidget *menu_host_file;
    GtkWidget *menu_host_repo;
    AteGitRepo repo;
    bool repo_ok;
    const AteExtension *repo_host;
    char repo_path[1024];
    char repo_label_text[512];
    char host_menu_id[ATE_EXT_ID_LEN];
    GtkWidget *tabbar_scroll;
    GtkWidget *tabbox;
    GtkWidget *stack;
    GtkWidget *home_page;
    GtkWidget *home_new_btn;
    GtkWidget *home_recent_section;
    GtkWidget *home_recent_box;
    GtkWidget *home_project;
    char *recent[ATE_RECENT_MAX];
    size_t nrecent;
    bool on_home;
    AteProjectUi *pui;
    GtkWidget *sidebar_rev;
    GtkWidget *search_rev;
    GtkWidget *quick_rev;
    GtkWidget *find_revealer;
    GtkWidget *find_entry;
    GtkWidget *find_count;
    GtkWidget *find_case;
    GtkWidget *replace_entry;
    GtkWidget *replace_all_btn;
    GtkWidget *theme_btns[16];
    guint status_timer;
    bool suppress_find_ui;
    bool suppress_change;
    bool find_note;
    bool destroying;
};

/* Prototypes for functions used before their definitions. */
static void update_ui(App *app);
static void update_tab_label(App *app, Tab *t);
static void schedule_status(App *app);
static void update_find_count(App *app);
static void session_sync(App *app);
static void show_error(App *app, const char *msg);
static void apply_theme(App *app, const AteTheme *theme);
static Tab *tab_create(App *app);
static void tab_set_active(App *app, size_t idx);
static void on_tab_clicked(GtkButton *b, gpointer data);
static void on_tab_close_clicked(GtkButton *b, gpointer data);
static void close_tab(App *app, Tab *t);
static void new_tab(App *app);
static bool open_path(App *app, const char *path, size_t line, size_t col);
static void watch_disarm(Tab *t);
static void watch_arm(Tab *t, const char *path);
static bool save_current_tab(App *app, Tab *t);
static bool save_as_dialog(App *app, Tab *t);
static bool confirm_discard_tab(App *app, Tab *t);
static bool confirm_discard_all(App *app);
static void hide_change_bar(Tab *t);
static void show_change_bar(Tab *t, const char *msg, bool can_reload);
static void toggle_sidebar(App *app);
static void show_quick_open(App *app);
static void show_project_search(App *app);
static void show_find(App *app);
static void show_replace(App *app);
static void goto_line_dialog(App *app);
static void panel_glass_dialog(App *app);
static void apply_editor_config(App *app);
static void show_home(App *app);
static void recent_add(App *app, const char *path);
static void home_refresh_recent(App *app);
static void home_update_project(App *app);

static char *trim_inplace(char *s) {
    if (!s) return s;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
    return s;
}

static bool parse_bool(const char *v, bool *out) {
    if (!v) return false;
    if (!strcmp(v, "true") || !strcmp(v, "1") || !strcmp(v, "yes") ||
        !strcmp(v, "on")) {
        *out = true;
        return true;
    }
    if (!strcmp(v, "false") || !strcmp(v, "0") || !strcmp(v, "no") ||
        !strcmp(v, "off")) {
        *out = false;
        return true;
    }
    return false;
}

static void config_defaults(Config *c) {
    memset(c, 0, sizeof *c);
    snprintf(c->theme, sizeof c->theme, "%s", ate_theme_default_id());
    snprintf(c->font, sizeof c->font, "Monospace");
    c->font_size = 11;
    c->tab_width = 4;
    c->auto_indent = true;
    c->line_numbers = true;
    c->relative_line_numbers = true;
    c->indent_guides = true;
    c->restore_session = true;
    c->header_transparency = 0;
    c->header_blur = false;
    c->sidebar_transparency = 0;
    c->sidebar_blur = false;
}

static int clamp_transparency(int v) {
    if (v < 0) return 0;
    if (v > 80) return 80;
    return v;
}

static int parse_transparency(const char *v, int fallback) {
    if (!v) return fallback;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v) return fallback;
    if (end && *end == '%') end++;
    if (!end || *end != '\0') return fallback;
    if (n < 0) n = 0;
    if (n > 80) n = 80;
    return (int)n;
}

static char *config_path(void) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0])
        return g_build_filename(xdg, "atlas-edit", "atlas-edit.conf", NULL);
    const char *home = getenv("HOME");
    if (!home || !home[0]) return NULL;
    return g_build_filename(home, ".config", "atlas-edit", "atlas-edit.conf",
                            NULL);
}

static void config_load(Config *c) {
    config_defaults(c);
    char *path = config_path();
    if (!path) return;
    FILE *f = fopen(path, "r");
    g_free(path);
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_inplace(line);
        char *val = trim_inplace(eq + 1);
        if (!key[0] || !val[0]) continue;
        if (!strcmp(key, "theme")) {
            snprintf(c->theme, sizeof c->theme, "%s", val);
        } else if (!strcmp(key, "font")) {
            snprintf(c->font, sizeof c->font, "%s", val);
        } else if (!strcmp(key, "font_size")) {
            int v = atoi(val);
            if (v >= 6 && v <= 40) c->font_size = v;
        } else if (!strcmp(key, "tab_width")) {
            int v = atoi(val);
            if (v >= 1 && v <= 12) c->tab_width = v;
        } else if (!strcmp(key, "auto_indent")) {
            bool b;
            if (parse_bool(val, &b)) c->auto_indent = b;
        } else if (!strcmp(key, "line_numbers")) {
            bool b;
            if (parse_bool(val, &b)) c->line_numbers = b;
        } else if (!strcmp(key, "relative_line_numbers")) {
            bool b;
            if (parse_bool(val, &b)) c->relative_line_numbers = b;
        } else if (!strcmp(key, "indent_guides")) {
            bool b;
            if (parse_bool(val, &b)) c->indent_guides = b;
        } else if (!strcmp(key, "restore_session")) {
            bool b;
            if (parse_bool(val, &b)) c->restore_session = b;
        } else if (!strcmp(key, "header_transparency")) {
            c->header_transparency =
                parse_transparency(val, c->header_transparency);
        } else if (!strcmp(key, "header_blur")) {
            bool b;
            if (parse_bool(val, &b)) c->header_blur = b;
        } else if (!strcmp(key, "sidebar_transparency")) {
            c->sidebar_transparency =
                parse_transparency(val, c->sidebar_transparency);
        } else if (!strcmp(key, "sidebar_blur")) {
            bool b;
            if (parse_bool(val, &b)) c->sidebar_blur = b;
        }
    }
    fclose(f);
    const char *env_theme = getenv("ATLAS_EDIT_THEME");
    if (env_theme && env_theme[0])
        snprintf(c->theme, sizeof c->theme, "%s", env_theme);
}

static void config_save(const Config *c) {
    if (!c) return;
    char *path = config_path();
    if (!path) return;
    char *dir = g_path_get_dirname(path);
    if (dir) {
        g_mkdir_with_parents(dir, 0700);
        g_free(dir);
    }
    GString *s = g_string_new(NULL);
    g_string_append_printf(
        s,
        "theme=%s\nfont=%s\nfont_size=%d\ntab_width=%d\n"
        "auto_indent=%s\nline_numbers=%s\nrelative_line_numbers=%s\n"
        "indent_guides=%s\nrestore_session=%s\n"
        "header_transparency=%d\nheader_blur=%s\n"
        "sidebar_transparency=%d\nsidebar_blur=%s\n",
        c->theme, c->font, c->font_size, c->tab_width,
        c->auto_indent ? "true" : "false",
        c->line_numbers ? "true" : "false",
        c->relative_line_numbers ? "true" : "false",
        c->indent_guides ? "true" : "false",
        c->restore_session ? "true" : "false",
        clamp_transparency(c->header_transparency),
        c->header_blur ? "true" : "false",
        clamp_transparency(c->sidebar_transparency),
        c->sidebar_blur ? "true" : "false");
    g_file_set_contents(path, s->str, (gssize)s->len, NULL);
    g_string_free(s, TRUE);
    g_free(path);
}

static void css_rgb_alpha(const char *hex, double alpha, char *out,
                          size_t cap) {
    unsigned r = 0, g = 0, b = 0;
    const char *h = hex ? hex : "";
    if (h[0] == '#') h++;
    if (strlen(h) >= 6 && sscanf(h, "%2x%2x%2x", &r, &g, &b) == 3) {
        snprintf(out, cap, "rgba(%u, %u, %u, %.3f)", r, g, b, alpha);
    } else {
        snprintf(out, cap, "%s", hex && hex[0] ? hex : "transparent");
    }
}

static char *build_css(App *app) {
    const AteTheme *t = app->theme;
    GString *s = g_string_new(NULL);
#define CSS(...) g_string_append_printf(s, __VA_ARGS__)
    int ht = clamp_transparency(app->cfg.header_transparency);
    int st = clamp_transparency(app->cfg.sidebar_transparency);
    bool hdr_glass = app->glass && ht > 0;
    bool side_glass = app->glass && st > 0;
    bool any_glass = hdr_glass || side_glass;
    char hdr_bg[96], side_bg[96];
    if (hdr_glass) {
        css_rgb_alpha(t->header_bg, (double)(100 - ht) / 100.0, hdr_bg,
                      sizeof hdr_bg);
    } else {
        snprintf(hdr_bg, sizeof hdr_bg, "%s", t->header_bg);
    }
    if (side_glass) {
        css_rgb_alpha(t->header_bg, (double)(100 - st) / 100.0, side_bg,
                      sizeof side_bg);
    } else {
        snprintf(side_bg, sizeof side_bg, "%s", t->header_bg);
    }
    CSS("window.ate-window { background-color: %s; color: %s; }\n",
        any_glass ? "transparent" : t->bg, t->fg);
    CSS(".ate-window > box { background-color: %s; }\n",
        any_glass ? "transparent" : t->bg);
    CSS("headerbar.ate-header { background-image: none; background-color: %s;"
        " color: %s; border-bottom: 1px solid %s; box-shadow: none;"
        " min-height: 44px; padding: 0 6px; }\n",
        hdr_bg, t->fg, t->border);
    CSS("headerbar.ate-header button { background-image: none;"
        " background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; box-shadow: none; padding: 4px 7px;"
        " min-height: 0; min-width: 0; }\n",
        t->button_bg, t->fg, t->border);
    CSS("headerbar.ate-header button:hover { background-color: %s; }\n",
        t->button_hover);
    CSS("headerbar.ate-header button:checked { background-color: %s;"
        " border-color: %s; }\n",
        t->button_hover, t->cursor);
    CSS(".ate-title { color: %s; font-weight: 600; }\n", t->fg);
    CSS(".ate-subtitle { color: %s; font-size: 11px; }\n", t->dim);
    CSS(".ate-dim { color: %s; }\n", t->dim);
    CSS(".ate-editor-wrap { background-color: %s; }\n", t->bg);
    /* Tab strip */
    CSS(".ate-tabbar { background-color: %s; border-bottom: 1px solid %s; }\n",
        hdr_bg, t->border);
    CSS(".ate-tabbar viewport, .ate-tabbar box { background-color: %s; }\n",
        hdr_bg);
    CSS(".ate-tabbar scrollbar { background-color: %s; border: none;"
        " min-height: 6px; }\n",
        hdr_bg);
    CSS(".ate-tabbar scrollbar slider { background-color: %s;"
        " border-radius: 4px; min-width: 24px; min-height: 4px;"
        " margin: 1px; }\n",
        t->dim);
    CSS(".ate-tab { background-color: %s; border: 1px solid %s;"
        " border-bottom: none; border-radius: 7px 7px 0 0;"
        " margin: 4px 1px 0 1px; padding: 0; }\n",
        t->button_bg, t->border);
    CSS(".ate-tab:hover { background-color: %s; }\n", t->button_hover);
    CSS(".ate-tab button { background-image: none; background-color: transparent;"
        " color: %s; border: none; box-shadow: none; padding: 3px 6px;"
        " min-height: 0; min-width: 0; }\n",
        t->fg);
    CSS(".ate-tab button:hover { background-color: transparent; color: %s; }\n",
        t->cursor);
    CSS(".ate-tab .ate-tab-close { color: %s; padding: 3px 4px; }\n", t->dim);
    CSS(".ate-tab .ate-tab-close:hover { color: %s; }\n", t->fg);
    CSS(".ate-tab.ate-tab-active { background-color: %s; border-color: %s;"
        " border-bottom: 2px solid %s; }\n",
        t->bg, t->border, t->cursor);
    CSS(".ate-tab.ate-tab-active button { color: %s; font-weight: 600; }\n",
        t->fg);
    /* Sidebar and search panels */
    CSS(".ate-sidebar { background-color: %s; border-right: 1px solid %s; }\n",
        side_bg, t->border);
    CSS(".ate-panel-head { padding: 8px 6px 4px 10px; }\n");
    CSS(".ate-panel-title { color: %s; font-weight: 600; font-size: 12px; }\n",
        t->fg);
    CSS(".ate-panel-path { color: %s; font-size: 11px; padding: 6px 4px; }\n",
        t->dim);
    CSS(".ate-panel-foot { border-top: 1px solid %s; margin-top: 4px; }\n",
        t->border);
    CSS(".ate-sidebar-empty { padding: 16px; }\n");
    CSS("treeview.ate-tree { background-color: transparent; color: %s; }\n",
        t->fg);
    CSS("treeview.ate-tree:selected, treeview.ate-tree:selected:focus {"
        " background-color: %s; color: %s; }\n",
        t->button_hover, t->fg);
    CSS(".ate-sidebar button { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 6px;"
        " box-shadow: none; padding: 4px 7px; min-height: 0; min-width: 0; }\n",
        t->button_bg, t->fg, t->border);
    CSS(".ate-sidebar button:hover { background-color: %s; }\n",
        t->button_hover);
    CSS(".ate-search-panel { background-color: %s; border-left: 1px solid %s;"
        " padding: 8px; }\n",
        side_bg, t->border);
    CSS(".ate-search-panel entry { background-image: none;"
        " background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; padding: 4px 8px; box-shadow: none; }\n",
        t->bg, t->fg, t->border);
    CSS(".ate-search-panel button { background-image: none;"
        " background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; box-shadow: none; padding: 4px 7px;"
        " min-height: 0; min-width: 0; }\n",
        t->button_bg, t->fg, t->border);
    CSS(".ate-search-panel button:hover { background-color: %s; }\n",
        t->button_hover);
    CSS(".ate-search-panel button:checked { background-color: %s;"
        " color: %s; border-color: %s; }\n",
        t->sel, t->sel_text, t->cursor);
    /* Result lists and quick open */
    CSS(".ate-list { background-color: transparent; }\n");
    CSS(".ate-list row { padding: 4px 6px; border-radius: 5px; color: %s; }\n",
        t->fg);
    CSS(".ate-list row:hover { background-color: %s; }\n", t->button_hover);
    CSS(".ate-list row:selected, .ate-list row:selected:focus {"
        " background-color: %s; color: %s; }\n",
        t->sel, t->sel_text);
    CSS(".ate-list row:selected .ate-row-title,"
        " .ate-list row:selected .ate-row-sub { color: %s; }\n",
        t->sel_text);
    CSS(".ate-row-title { color: %s; font-weight: 600; }\n", t->fg);
    CSS(".ate-row-sub { color: %s; font-size: 11px; }\n", t->dim);
    CSS(".ate-quickopen { background-color: %s; color: %s;"
        " border: 1px solid %s; border-radius: 10px; padding: 8px;"
        " box-shadow: 0 8px 24px rgba(0, 0, 0, 0.28); }\n",
        t->menu_bg, t->fg, t->border);
    CSS(".ate-quickopen entry { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 6px;"
        " padding: 6px 8px; box-shadow: none; }\n",
        t->bg, t->fg, t->border);
    CSS(".ate-scrim { background-color: rgba(0, 0, 0, 0.22); }\n");
    /* Find bar */
    CSS(".ate-find-bar { background-color: %s; border-top: 1px solid %s;"
        " padding: 5px 8px; }\n",
        t->header_bg, t->border);
    CSS(".ate-find-bar entry { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 6px;"
        " padding: 4px 8px; box-shadow: none; }\n",
        t->bg, t->fg, t->border);
    CSS(".ate-find-bar button { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 6px;"
        " box-shadow: none; padding: 4px 7px; }\n",
        t->button_bg, t->fg, t->border);
    CSS(".ate-find-bar button:hover { background-color: %s; }\n",
        t->button_hover);
    /* Status bar */
    CSS(".ate-status { background-color: %s; color: %s;"
        " border-top: 1px solid %s; padding: 3px 10px; font-size: 11px; }\n",
        t->status_bg, t->status_fg, t->border);
    CSS(".ate-status label { color: %s; }\n", t->status_fg);
    CSS(".ate-status .ate-dim { color: %s; }\n", t->dim);
    CSS(".ate-status .ate-accent { color: %s; font-weight: 600; }\n",
        t->cursor);
    /* Scrollbars */
    CSS("scrollbar { background-color: %s; border: none; }\n", t->bg);
    CSS("scrollbar.vertical { border-left: 1px solid %s; }\n", t->border);
    CSS("scrollbar slider { background-color: %s; border-radius: 4px;"
        " min-width: 4px; min-height: 4px; margin: 2px; }\n",
        t->dim);
    /* Menu popover */
    CSS("popover.ate-menu { background-color: %s; color: %s;"
        " border: 1px solid %s; }\n",
        t->menu_bg, t->fg, t->border);
    CSS("popover.ate-menu scrolledwindow, popover.ate-menu viewport"
        " { background-color: transparent; border: none; }\n");
    CSS("popover.ate-menu button { background-image: none;"
        " background-color: transparent; color: %s; border: none;"
        " box-shadow: none; padding: 5px 10px; }\n",
        t->fg);
    CSS("popover.ate-menu button:hover { background-color: %s; }\n",
        t->button_hover);
    CSS(".ate-menu-title { color: %s; font-size: 11px; font-weight: 600;"
        " padding: 4px 10px 2px; }\n",
        t->dim);
    CSS(".ate-menu-sep { background-color: %s; min-height: 1px;"
        " margin: 4px 6px; }\n",
        t->border);
    /* External-change notice bar */
    CSS(".ate-change-bar { background-color: %s; color: %s;"
        " border-bottom: 1px solid %s; padding: 5px 8px; font-size: 11px; }\n",
        t->header_bg, t->fg, t->border);
    CSS(".ate-change-bar label { color: %s; }\n", t->fg);
    CSS(".ate-change-bar button { background-image: none;"
        " background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; box-shadow: none; padding: 4px 8px; }\n",
        t->button_bg, t->fg, t->border);
    CSS(".ate-change-bar button:hover { background-color: %s; }\n",
        t->button_hover);
    CSS(".ate-change-bar button:disabled { opacity: 0.45; }\n");
    /* Tooltips */
    CSS("tooltip { background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; padding: 4px 8px; }\n",
        t->menu_bg, t->fg, t->border);
    CSS("tooltip * { color: %s; }\n", t->fg);
    /* In-app dialogs (message, go-to-line, about) */
    CSS("dialog.ate-dialog, messagedialog.ate-dialog { background-color: %s;"
        " color: %s; }\n",
        t->header_bg, t->fg);
    CSS("dialog.ate-dialog label, messagedialog.ate-dialog label {"
        " color: %s; }\n",
        t->fg);
    CSS("messagedialog.ate-dialog label.dim-label { color: %s; }\n", t->dim);
    CSS("dialog.ate-dialog button, messagedialog.ate-dialog button {"
        " background-image: none; background-color: %s; color: %s;"
        " border: 1px solid %s; border-radius: 6px; box-shadow: none;"
        " padding: 5px 12px; min-height: 0; }\n",
        t->button_bg, t->fg, t->border);
    CSS("dialog.ate-dialog button:hover,"
        " messagedialog.ate-dialog button:hover { background-color: %s; }\n",
        t->button_hover);
    CSS("dialog.ate-dialog entry, dialog.ate-dialog spinbutton {"
        " background-image: none; background-color: %s; color: %s;"
        " border: 1px solid %s; border-radius: 6px; box-shadow: none;"
        " padding: 4px 8px; }\n",
        t->bg, t->fg, t->border);
    CSS("dialog.ate-dialog .dialog-action-area button { min-width: 88px; }\n");
    /* Home page */
    CSS(".ate-home { background-color: %s; }\n", t->bg);
    CSS(".ate-home-card { background-color: %s; border: 1px solid %s;"
        " border-radius: 16px; padding: 24px 26px; }\n",
        t->menu_bg, t->border);
    CSS(".ate-home-title { font-size: 18px; font-weight: 700; color: %s; }\n",
        t->fg);
    CSS(".ate-home-sub { font-size: 12px; color: %s; }\n", t->dim);
    CSS(".ate-home-section { font-size: 10px; font-weight: 700; color: %s; }\n",
        t->dim);
    CSS(".ate-home-project { font-size: 11px; color: %s;"
        " background-color: %s; border-radius: 8px; padding: 8px 10px; }\n",
        t->dim, t->button_bg);
    CSS(".ate-home-hint { font-size: 11px; color: %s; }\n", t->dim);
    CSS(".ate-home button.ate-home-action { background-image: none;"
        " background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 10px; box-shadow: none; padding: 10px 12px;"
        " min-height: 0; }\n",
        t->button_bg, t->fg, t->border);
    CSS(".ate-home button.ate-home-action:hover { background-color: %s;"
        " border-color: %s; }\n",
        t->button_hover, t->cursor);
    CSS(".ate-home .ate-home-action-title { font-weight: 600; color: %s; }\n",
        t->fg);
    CSS(".ate-home .ate-home-action-sub { font-size: 11px; color: %s; }\n",
        t->dim);
    CSS(".ate-home-action image, .ate-home-logo { color: %s; }\n", t->cursor);
    CSS(".ate-home button.ate-home-recent { background-image: none;"
        " background-color: transparent; color: %s; border: none;"
        " border-radius: 8px; box-shadow: none; padding: 6px 8px;"
        " min-height: 0; }\n",
        t->fg);
    CSS(".ate-home button.ate-home-recent:hover { background-color: %s; }\n",
        t->button_hover);
    CSS(".ate-home-recent-title { color: %s; font-weight: 600; }\n", t->fg);
    CSS(".ate-home-recent-sub { color: %s; font-size: 11px; }\n", t->dim);
#undef CSS
    return g_string_free(s, FALSE);
}

static void style_dialog(GtkWidget *d) {
    if (!d) return;
    gtk_style_context_add_class(gtk_widget_get_style_context(d), "ate-dialog");
}

static void show_error(App *app, const char *msg) {
    GtkWidget *d = gtk_message_dialog_new(
        GTK_WINDOW(app->window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", msg ? msg : "Error");
    gtk_window_set_title(GTK_WINDOW(d), "Lyra");
    style_dialog(d);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static char *display_dir(const char *path) {
    if (!path || !path[0]) return g_strdup("New file");
    char *dir = g_path_get_dirname(path);
    const char *home = getenv("HOME");
    if (home && home[0] && strncmp(dir, home, strlen(home)) == 0) {
        const char *rest = dir + strlen(home);
        if (*rest == '\0') {
            char *out = g_strdup("~");
            g_free(dir);
            return out;
        }
        if (*rest == '/') {
            char *out = g_strconcat("~", rest, NULL);
            g_free(dir);
            return out;
        }
    }
    return dir;
}

static void update_theme_buttons(App *app) {
    for (size_t i = 0; i < ate_theme_count() && i < 16; i++) {
        const AteTheme *t = ate_theme_at(i);
        if (!app->theme_btns[i]) continue;
        char *label = g_strdup_printf("%s %s", t == app->theme ? "●" : " ", t->name);
        gtk_button_set_label(GTK_BUTTON(app->theme_btns[i]), label);
        g_free(label);
    }
}

static void update_tab_label(App *app, Tab *t) {
    (void)app;
    if (!t || !t->ed || !t->tab_btn) return;
    const char *title = ate_editor_title(t->ed);
    bool mod = ate_editor_modified(t->ed);
    char *label = g_strdup_printf("%s%s", mod ? "● " : "", title);
    gtk_button_set_label(GTK_BUTTON(t->tab_btn), label);
    g_free(label);
    const char *p = ate_editor_path(t->ed);
    gtk_widget_set_tooltip_text(t->tab_btn, (p && p[0]) ? p : "Unsaved document");
}

/* Cached git metadata for the active tab's path: avoids re-reading .git on
 * every keystroke while still picking up Save As or tab switches. */
static void repo_refresh(App *app) {
    const char *path = app->ed ? ate_editor_path(app->ed) : NULL;
    if (!path || !path[0]) {
        app->repo_path[0] = '\0';
        app->repo_ok = false;
        app->repo_host = NULL;
        memset(&app->repo, 0, sizeof app->repo);
        return;
    }
    if (app->repo_path[0] && !strcmp(app->repo_path, path)) return;
    size_t n = strlen(path);
    if (n >= sizeof app->repo_path) {
        app->repo_path[0] = '\0';
        app->repo_ok = false;
        app->repo_host = NULL;
        return;
    }
    memcpy(app->repo_path, path, n + 1);
    memset(&app->repo, 0, sizeof app->repo);
    app->repo_ok = ate_git_repo_lookup(path, &app->repo);
    app->repo_host = app->repo_ok
                         ? ate_ext_find_host(ate_ext_global(), app->repo.host)
                         : NULL;
}

static void update_host_menu(App *app) {
    const char *name = app->repo_host ? app->repo_host->name : NULL;
    char want[ATE_EXT_ID_LEN];
    snprintf(want, sizeof want, "%s", name ? name : "");
    if (!strcmp(want, app->host_menu_id)) return;
    memcpy(app->host_menu_id, want, sizeof want);
    char *file_label = name ? g_strdup_printf("Open File on %s", name)
                            : g_strdup("Open File on Host");
    char *repo_label = name ? g_strdup_printf("Open Repository on %s", name)
                            : g_strdup("Open Repository on Host");
    if (app->menu_host_file)
        gtk_button_set_label(GTK_BUTTON(app->menu_host_file), file_label);
    if (app->menu_host_repo)
        gtk_button_set_label(GTK_BUTTON(app->menu_host_repo), repo_label);
    g_free(file_label);
    g_free(repo_label);
}

static void update_repo_status(App *app) {
    if (!app->status_repo) return;
    char text[512] = "";
    char tip[1600] = "";
    if (app->repo_ok) {
        if (app->repo.owner[0] && app->repo.repo[0]) {
            if (app->repo.branch[0])
                snprintf(text, sizeof text, "%s/%s · %s", app->repo.owner,
                         app->repo.repo, app->repo.branch);
            else
                snprintf(text, sizeof text, "%s/%s", app->repo.owner,
                         app->repo.repo);
        } else if (app->repo.branch[0]) {
            snprintf(text, sizeof text, "%s", app->repo.branch);
        }
        if (app->repo.remote_url[0])
            snprintf(tip, sizeof tip, "%s%s%s", app->repo.root,
                     app->repo.branch[0] ? "\nbranch: " : "",
                     app->repo.branch[0] ? app->repo.branch : "");
        else if (app->repo.root[0])
            snprintf(tip, sizeof tip, "%s", app->repo.root);
    }
    if (strcmp(text, app->repo_label_text)) {
        snprintf(app->repo_label_text, sizeof app->repo_label_text, "%s", text);
        gtk_label_set_text(GTK_LABEL(app->status_repo), text);
    }
    const char *old_tip = g_object_get_data(G_OBJECT(app->status_repo), "ate-tip");
    if (!old_tip || strcmp(old_tip, tip)) {
        g_object_set_data_full(G_OBJECT(app->status_repo), "ate-tip",
                               g_strdup(tip), g_free);
        gtk_widget_set_tooltip_text(app->status_repo, tip[0] ? tip : NULL);
    }
}

static void update_ui(App *app) {
    if (!app) return;
    if (app->on_home || !app->ed) {
        gtk_window_set_title(GTK_WINDOW(app->window), "Lyra");
        if (app->title_label)
            gtk_label_set_text(GTK_LABEL(app->title_label), "Lyra");
        if (app->subtitle_label)
            gtk_label_set_text(GTK_LABEL(app->subtitle_label),
                               "ATLAS text editor");
        if (app->status_lang)
            gtk_label_set_text(GTK_LABEL(app->status_lang), "Home");
        if (app->status_theme)
            gtk_label_set_text(GTK_LABEL(app->status_theme), app->theme->name);
        if (app->status_pos)
            gtk_label_set_text(GTK_LABEL(app->status_pos), "");
        if (app->status_dirty) {
            gtk_label_set_text(GTK_LABEL(app->status_dirty), "");
            gtk_style_context_remove_class(
                gtk_widget_get_style_context(app->status_dirty), "ate-accent");
        }
        app->repo_path[0] = '\0';
        app->repo_ok = false;
        app->repo_host = NULL;
        update_host_menu(app);
        update_repo_status(app);
        return;
    }
    repo_refresh(app);
    update_host_menu(app);
    update_repo_status(app);
    const char *title = ate_editor_title(app->ed);
    bool mod = ate_editor_modified(app->ed);
    char *wtitle = g_strdup_printf("%s%s — Lyra", title, mod ? "*" : "");
    gtk_window_set_title(GTK_WINDOW(app->window), wtitle);
    g_free(wtitle);
    gtk_label_set_text(GTK_LABEL(app->title_label), title);
    char *sub = display_dir(ate_editor_path(app->ed));
    gtk_label_set_text(GTK_LABEL(app->subtitle_label), sub);
    g_free(sub);
    gtk_label_set_text(GTK_LABEL(app->status_lang),
                       ate_editor_lang_name(app->ed));
    gtk_label_set_text(GTK_LABEL(app->status_theme), app->theme->name);
    char pos[96];
    snprintf(pos, sizeof pos, "Ln %zu, Col %zu", ate_editor_line(app->ed) + 1,
             ate_editor_display_col(app->ed));
    gtk_label_set_text(GTK_LABEL(app->status_pos), pos);
    gtk_label_set_text(GTK_LABEL(app->status_dirty),
                       mod ? "● Modified" : "Saved");
    GtkStyleContext *sc = gtk_widget_get_style_context(app->status_dirty);
    if (mod)
        gtk_style_context_add_class(sc, "ate-accent");
    else
        gtk_style_context_remove_class(sc, "ate-accent");
}

static void session_sync(App *app) {
    if (!app || !app->cfg.restore_session) return;
    AteSession s;
    memset(&s, 0, sizeof s);
    int active_named = -1;
    for (size_t i = 0; i < app->tab_count && s.tab_count < ATE_MAX_TABS; i++) {
        Tab *t = app->tabs[i];
        const char *p = t && t->ed ? ate_editor_path(t->ed) : NULL;
        if (!p || !p[0]) continue;
        char *abs = g_canonicalize_filename(p, NULL);
        if (!abs) continue;
        if (strlen(abs) >= sizeof s.tabs[0].path) {
            g_free(abs);
            continue;
        }
        AteSessionTab *st = &s.tabs[s.tab_count];
        memcpy(st->path, abs, strlen(abs) + 1);
        st->line = ate_editor_line(t->ed) + 1;
        st->col = ate_editor_col(t->ed) + 1;
        if (t == app->tabs[app->active]) active_named = (int)s.tab_count;
        s.tab_count++;
        g_free(abs);
    }
    if (active_named >= 0)
        s.active = (size_t)active_named;
    else
        s.active = 0;
    const char *proj = app->pui ? ate_project_ui_project(app->pui) : NULL;
    if (proj && proj[0] && strlen(proj) < sizeof s.project)
        memcpy(s.project, proj, strlen(proj) + 1);
    if (app->pui) s.sidebar = ate_project_ui_sidebar_visible(app->pui);
    if (s.tab_count == 0 && s.project[0] == '\0') {
        ate_session_remove();
        return;
    }
    ate_session_save(&s);
}

static gboolean status_timer_cb(gpointer data) {
    App *app = data;
    app->status_timer = 0;
    if (app->destroying) return G_SOURCE_REMOVE;
    if (app->ed) {
        AteStatus st = {
            .path = ate_editor_path(app->ed),
            .modified = ate_editor_modified(app->ed),
            .line = ate_editor_line(app->ed) + 1,
            .col = ate_editor_display_col(app->ed),
            .lines = ate_editor_lines(app->ed),
            .lang = ate_editor_lang_name(app->ed),
            .theme = app->theme->id,
        };
        ate_status_write(&st);
    }
    session_sync(app);
    return G_SOURCE_REMOVE;
}

static void schedule_status(App *app) {
    if (!app || app->destroying) return;
    if (app->status_timer) g_source_remove(app->status_timer);
    app->status_timer = g_timeout_add(180, status_timer_cb, app);
}

static void on_editor_changed(void *data) {
    Tab *t = data;
    if (!t || !t->app || t->app->destroying) return;
    App *app = t->app;
    update_tab_label(app, t);
    if (app->suppress_change) return;
    if (t != app->tab) {
        schedule_status(app);
        return;
    }
    update_ui(app);
    schedule_status(app);
    if (!app->suppress_find_ui) {
        app->find_note = false;
        update_find_count(app);
    }
}

/* Ask a compositor to blur only the chrome panels (title bar, tab strip and
 * the project/search side panels) via the widely supported
 * _KDE_NET_WM_BLUR_BEHIND_REGION hint. Unsupported compositors simply ignore
 * the property. */
static void update_blur_region(App *app) {
#ifdef GDK_WINDOWING_X11
    if (!app || !app->window) return;
    GdkWindow *gw = gtk_widget_get_window(app->window);
    if (!gw || !GDK_IS_X11_WINDOW(gw)) return;
    Display *dpy = GDK_WINDOW_XDISPLAY(gw);
    Window xid = GDK_WINDOW_XID(gw);
    Atom atom = XInternAtom(dpy, "_KDE_NET_WM_BLUR_BEHIND_REGION", False);
    if (!atom) return;
    bool hdr = app->glass && app->cfg.header_blur &&
               clamp_transparency(app->cfg.header_transparency) > 0;
    bool side = app->glass && app->cfg.sidebar_blur &&
                clamp_transparency(app->cfg.sidebar_transparency) > 0;
    if (!hdr && !side) {
        if (app->blur_region_set) {
            XDeleteProperty(dpy, xid, atom);
            XFlush(dpy);
            app->blur_region_set = false;
        }
        return;
    }
    GtkWidget *widgets[4] = {app->headerbar, app->tabbar_scroll,
                             app->sidebar_rev, app->search_rev};
    bool wants[4] = {hdr, hdr, side, side};
    unsigned long rects[16];
    int n = 0;
    for (int i = 0; i < 4; i++) {
        if (!wants[i]) continue;
        GtkWidget *w = widgets[i];
        if (!w || !gtk_widget_get_visible(w) || !gtk_widget_get_mapped(w))
            continue;
        int width = gtk_widget_get_allocated_width(w);
        int height = gtk_widget_get_allocated_height(w);
        if (width < 2 || height < 2) continue;
        int x = 0, y = 0;
        if (!gtk_widget_translate_coordinates(w, app->window, 0, 0, &x, &y))
            continue;
        if (x < 0) {
            width += x;
            x = 0;
        }
        if (y < 0) {
            height += y;
            y = 0;
        }
        if (width < 2 || height < 2) continue;
        rects[n * 4 + 0] = (unsigned long)x;
        rects[n * 4 + 1] = (unsigned long)y;
        rects[n * 4 + 2] = (unsigned long)width;
        rects[n * 4 + 3] = (unsigned long)height;
        n++;
    }
    if (n <= 0) {
        if (app->blur_region_set) {
            XDeleteProperty(dpy, xid, atom);
            XFlush(dpy);
            app->blur_region_set = false;
        }
        return;
    }
    XChangeProperty(dpy, xid, atom, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)rects, n * 4);
    XFlush(dpy);
    app->blur_region_set = true;
#else
    (void)app;
#endif
}

static gboolean on_window_size_allocate(GtkWidget *widget,
                                        GdkRectangle *allocation,
                                        gpointer data) {
    (void)widget;
    (void)allocation;
    update_blur_region(data);
    return FALSE;
}

static void on_panel_reveal_notify(GObject *obj, GParamSpec *pspec,
                                   gpointer data) {
    (void)obj;
    (void)pspec;
    update_blur_region(data);
}

static void apply_theme(App *app, const AteTheme *theme) {
    if (!app || !theme) return;
    app->theme = theme;
    char *css = build_css(app);
    const char *dump_path = getenv("ATLAS_EDIT_DUMP_CSS");
    if (dump_path && dump_path[0])
        g_file_set_contents(dump_path, css, -1, NULL);
    gtk_css_provider_load_from_data(app->css, css, -1, NULL);
    g_free(css);
    update_blur_region(app);
    app->suppress_change = true;
    for (size_t i = 0; i < app->tab_count; i++) {
        Tab *t = app->tabs[i];
        if (t && t->ed) ate_editor_set_theme(t->ed, theme);
    }
    app->suppress_change = false;
    update_theme_buttons(app);
    update_ui(app);
    schedule_status(app);
}


/* ---------- External change watch (per tab) ---------- */

static void hide_change_bar(Tab *t) {
    if (t && t->change_revealer)
        gtk_revealer_set_reveal_child(GTK_REVEALER(t->change_revealer), FALSE);
}

static void show_change_bar(Tab *t, const char *msg, bool can_reload) {
    if (!t || !t->change_revealer) return;
    gtk_label_set_text(GTK_LABEL(t->change_label), msg ? msg : "");
    if (t->change_reload_btn)
        gtk_widget_set_sensitive(t->change_reload_btn, can_reload);
    gtk_revealer_set_reveal_child(GTK_REVEALER(t->change_revealer), TRUE);
}

static bool stat_disk(const char *path, gint64 *sec, gint64 *nsec,
                      goffset *size) {
    if (!path || !path[0]) return false;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if (sec) *sec = (gint64)st.st_mtim.tv_sec;
    if (nsec) *nsec = (gint64)st.st_mtim.tv_nsec;
    if (size) *size = (goffset)st.st_size;
    return true;
}

static void watch_update_stamp(Tab *t) {
    if (!t) return;
    const char *path = t->ed ? ate_editor_path(t->ed) : NULL;
    gint64 sec = 0, nsec = 0;
    goffset size = 0;
    bool exists = stat_disk(path, &sec, &nsec, &size);
    t->disk_exists = exists;
    t->disk_mtime_sec = exists ? sec : 0;
    t->disk_mtime_nsec = exists ? nsec : 0;
    t->disk_size = exists ? size : 0;
}

static void watch_disarm(Tab *t) {
    if (!t) return;
    if (t->change_timer) {
        g_source_remove(t->change_timer);
        t->change_timer = 0;
    }
    if (t->monitor) {
        g_signal_handlers_disconnect_by_data(t->monitor, t);
        g_file_monitor_cancel(t->monitor);
        g_object_unref(t->monitor);
        t->monitor = NULL;
    }
    t->disk_exists = false;
    t->disk_mtime_sec = 0;
    t->disk_mtime_nsec = 0;
    t->disk_size = 0;
    hide_change_bar(t);
}

static gboolean check_external_change(gpointer data) {
    Tab *t = data;
    App *app = t ? t->app : NULL;
    if (!t || !app || app->destroying) return G_SOURCE_REMOVE;
    t->change_timer = 0;
    if (!t->ed) return G_SOURCE_REMOVE;
    const char *path = ate_editor_path(t->ed);
    if (!path || !path[0]) return G_SOURCE_REMOVE;
    gint64 sec = 0, nsec = 0;
    goffset size = 0;
    bool exists = stat_disk(path, &sec, &nsec, &size);
    if (!exists) {
        if (!t->disk_exists) return G_SOURCE_REMOVE;
        t->disk_exists = false;
        t->disk_mtime_sec = 0;
        t->disk_mtime_nsec = 0;
        t->disk_size = 0;
        show_change_bar(t, "File was removed on disk. Save to recreate it.",
                        false);
        return G_SOURCE_REMOVE;
    }
    if (t->disk_exists && sec == t->disk_mtime_sec &&
        nsec == t->disk_mtime_nsec && size == t->disk_size)
        return G_SOURCE_REMOVE;

    char *disk_data = NULL;
    size_t len = 0;
    char err[256] = "";
    if (ate_file_read(path, &disk_data, &len, err, sizeof err) != 0) {
        t->disk_exists = true;
        t->disk_mtime_sec = sec;
        t->disk_mtime_nsec = nsec;
        t->disk_size = size;
        char *msg =
            g_strdup_printf("File changed on disk, but could not be read: %s",
                            err);
        show_change_bar(t, msg, false);
        g_free(msg);
        return G_SOURCE_REMOVE;
    }
    bool utf8 = ate_utf8_valid(disk_data, len);
    bool same = utf8 && ate_editor_matches_data(t->ed, disk_data, len);
    free(disk_data);
    t->disk_exists = true;
    t->disk_mtime_sec = sec;
    t->disk_mtime_nsec = nsec;
    t->disk_size = size;
    if (!utf8) {
        show_change_bar(t,
                        "File changed on disk (not UTF-8 text); reload skipped.",
                        false);
        return G_SOURCE_REMOVE;
    }
    if (same) {
        hide_change_bar(t);
        return G_SOURCE_REMOVE;
    }
    if (!ate_editor_modified(t->ed)) {
        char rerr[512] = "";
        if (ate_editor_reload(t->ed, rerr, sizeof rerr) == 0) {
            hide_change_bar(t);
        } else {
            char *msg =
                g_strdup_printf("Could not reload changed file:\n%s", rerr);
            show_change_bar(t, msg, true);
            g_free(msg);
        }
    } else {
        show_change_bar(t,
                        "File changed on disk. Reloading will discard your changes.",
                        true);
    }
    return G_SOURCE_REMOVE;
}

static void on_file_monitor_changed(GFileMonitor *mon, GFile *file,
                                    GFile *other, GFileMonitorEvent ev,
                                    gpointer data) {
    (void)mon;
    (void)file;
    (void)other;
    Tab *t = data;
    if (!t || !t->app || t->app->destroying) return;
    if (ev == G_FILE_MONITOR_EVENT_PRE_UNMOUNT ||
        ev == G_FILE_MONITOR_EVENT_UNMOUNTED)
        return;
    if (t->change_timer) g_source_remove(t->change_timer);
    t->change_timer = g_timeout_add(220, check_external_change, t);
}

static void watch_arm(Tab *t, const char *path) {
    if (!t) return;
    watch_disarm(t);
    if (!path || !path[0]) return;
    watch_update_stamp(t);
    GError *err = NULL;
    GFile *file = g_file_new_for_path(path);
    if (!file) return;
    t->monitor = g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, &err);
    if (t->monitor)
        g_signal_connect(t->monitor, "changed",
                         G_CALLBACK(on_file_monitor_changed), t);
    if (err) g_error_free(err);
    g_object_unref(file);
}

static void on_change_reload_clicked(GtkButton *b, gpointer data) {
    (void)b;
    Tab *t = data;
    if (!t || !t->app || !t->ed) return;
    App *app = t->app;
    const char *path = ate_editor_path(t->ed);
    if (!path || !path[0]) return;
    if (ate_editor_modified(t->ed)) {
        GtkWidget *d = gtk_message_dialog_new(
            GTK_WINDOW(app->window),
            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s",
            "Reload from disk and discard your unsaved changes?");
        gtk_window_set_title(GTK_WINDOW(d), "Lyra");
        style_dialog(d);
        gtk_dialog_add_button(GTK_DIALOG(d), "_Cancel", GTK_RESPONSE_CANCEL);
        gtk_dialog_add_button(GTK_DIALOG(d), "_Reload", GTK_RESPONSE_ACCEPT);
        gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
        int resp = gtk_dialog_run(GTK_DIALOG(d));
        gtk_widget_destroy(d);
        if (resp != GTK_RESPONSE_ACCEPT) return;
    }
    char err[512] = "";
    if (ate_editor_reload(t->ed, err, sizeof err) != 0) {
        char *msg = g_strdup_printf("Could not reload file:\n%s", err);
        show_change_bar(t, msg, false);
        g_free(msg);
        return;
    }
    watch_update_stamp(t);
    hide_change_bar(t);
    update_tab_label(app, t);
    if (t == app->tab) update_ui(app);
    schedule_status(app);
    if (t == app->tab) ate_editor_focus_text(t->ed);
}

static void on_change_dismiss_clicked(GtkButton *b, gpointer data) {
    (void)b;
    Tab *t = data;
    if (!t || !t->app) return;
    watch_update_stamp(t);
    hide_change_bar(t);
    if (t == t->app->tab && t->ed) ate_editor_focus_text(t->ed);
}

/* ---------- Saving and confirmations ---------- */

static bool save_as_dialog(App *app, Tab *t) {
    if (!app || !t || !t->ed) return false;
    GtkWidget *d = gtk_file_chooser_dialog_new(
        "Save As", GTK_WINDOW(app->window), GTK_FILE_CHOOSER_ACTION_SAVE,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
    const char *cur = ate_editor_path(t->ed);
    if (cur && cur[0]) {
        char *dir = g_path_get_dirname(cur);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), dir);
        g_free(dir);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d),
                                          ate_editor_title(t->ed));
    } else {
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), "untitled.txt");
    }
    bool ok = false;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        if (path) {
            char err[512] = "";
            ok = ate_editor_save(t->ed, path, err, sizeof err);
            if (!ok) {
                char *msg = g_strdup_printf("Could not save file:\n%s", err);
                show_error(app, msg);
                g_free(msg);
            }
            g_free(path);
        }
    }
    gtk_widget_destroy(d);
    if (ok) {
        watch_arm(t, ate_editor_path(t->ed));
        const char *saved = ate_editor_path(t->ed);
        if (saved && saved[0]) recent_add(app, saved);
        update_tab_label(app, t);
        if (t == app->tab) update_ui(app);
        schedule_status(app);
    }
    return ok;
}

static bool save_current_tab(App *app, Tab *t) {
    if (!app || !t || !t->ed) return false;
    const char *path = ate_editor_path(t->ed);
    if (!path || !path[0]) return save_as_dialog(app, t);
    char err[512] = "";
    if (!ate_editor_save_current(t->ed, err, sizeof err)) {
        char *msg = g_strdup_printf("Could not save file:\n%s", err);
        show_error(app, msg);
        g_free(msg);
        return false;
    }
    watch_arm(t, ate_editor_path(t->ed));
    update_tab_label(app, t);
    if (t == app->tab) update_ui(app);
    schedule_status(app);
    return true;
}

static bool confirm_discard_tab(App *app, Tab *t) {
    if (!app || !t || !t->ed || !ate_editor_modified(t->ed)) return true;
    char *msg = g_strdup_printf("Save changes to \"%s\" before closing?",
                                ate_editor_title(t->ed));
    GtkWidget *d = gtk_message_dialog_new(
        GTK_WINDOW(app->window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", msg);
    g_free(msg);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
                                             "Your changes will be lost if you don't save them.");
    style_dialog(d);
    gtk_dialog_add_button(GTK_DIALOG(d), "_Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(d), "_Discard", GTK_RESPONSE_NO);
    gtk_dialog_add_button(GTK_DIALOG(d), "_Save", GTK_RESPONSE_YES);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_YES);
    int resp = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    if (resp == GTK_RESPONSE_YES) return save_current_tab(app, t);
    if (resp == GTK_RESPONSE_NO) return true;
    return false;
}

static bool confirm_discard_all(App *app) {
    if (!app) return true;
    for (size_t i = 0; i < app->tab_count; i++) {
        Tab *t = app->tabs[i];
        if (t && t->ed && ate_editor_modified(t->ed)) {
            if (i != app->active) tab_set_active(app, i);
            if (!confirm_discard_tab(app, t)) return false;
        }
    }
    return true;
}

/* ---------- Tabs ---------- */

static bool is_pristine_tab(Tab *t) {
    if (!t || !t->ed) return false;
    const char *p = ate_editor_path(t->ed);
    if (p && p[0]) return false;
    if (ate_editor_modified(t->ed)) return false;
    return ate_editor_matches_data(t->ed, "", 0);
}

static size_t tab_index(App *app, Tab *t) {
    if (!app || !t) return (size_t)-1;
    for (size_t i = 0; i < app->tab_count; i++)
        if (app->tabs[i] == t) return i;
    return (size_t)-1;
}

static void tab_set_active(App *app, size_t idx) {
    if (!app || idx >= app->tab_count) return;
    app->active = idx;
    app->tab = app->tabs[idx];
    app->ed = app->tab ? app->tab->ed : NULL;
    app->on_home = false;
    if (app->tab && app->stack && app->tab->page)
        gtk_stack_set_visible_child(GTK_STACK(app->stack), app->tab->page);
    for (size_t i = 0; i < app->tab_count; i++) {
        Tab *t = app->tabs[i];
        if (!t || !t->tab_holder) continue;
        GtkStyleContext *sc = gtk_widget_get_style_context(t->tab_holder);
        if (i == idx)
            gtk_style_context_add_class(sc, "ate-tab-active");
        else
            gtk_style_context_remove_class(sc, "ate-tab-active");
    }
    update_tab_label(app, app->tab);
    update_ui(app);
    update_find_count(app);
    schedule_status(app);
}

static Tab *tab_create(App *app) {
    if (!app || !app->stack || !app->tabbox) return NULL;
    if (app->tab_count >= ATE_MAX_TABS) return NULL;
    Tab *t = g_new0(Tab, 1);
    t->app = app;

    t->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    t->change_revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(t->change_revealer),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(t->change_revealer), 120);
    gtk_revealer_set_reveal_child(GTK_REVEALER(t->change_revealer), FALSE);
    GtkWidget *cbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(cbar),
                                "ate-change-bar");
    t->change_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(t->change_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(t->change_label), 0.0f);
    gtk_widget_set_hexpand(t->change_label, TRUE);
    t->change_reload_btn = gtk_button_new_with_label("Reload");
    gtk_widget_set_tooltip_text(t->change_reload_btn,
                                "Reload the file from disk");
    t->change_dismiss_btn = gtk_button_new_with_label("Dismiss");
    gtk_widget_set_tooltip_text(t->change_dismiss_btn,
                                "Keep the editor buffer and ignore this change");
    g_signal_connect(t->change_reload_btn, "clicked",
                     G_CALLBACK(on_change_reload_clicked), t);
    g_signal_connect(t->change_dismiss_btn, "clicked",
                     G_CALLBACK(on_change_dismiss_clicked), t);
    gtk_box_pack_start(GTK_BOX(cbar), t->change_label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(cbar), t->change_reload_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cbar), t->change_dismiss_btn, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(t->change_revealer), cbar);
    gtk_box_pack_start(GTK_BOX(t->page), t->change_revealer, FALSE, FALSE, 0);

    t->editor_widget = ate_editor_new(&t->ed, app->theme);
    if (!t->editor_widget || !t->ed) {
        g_free(t);
        return NULL;
    }
    gtk_widget_set_vexpand(t->editor_widget, TRUE);
    gtk_box_pack_start(GTK_BOX(t->page), t->editor_widget, TRUE, TRUE, 0);
    ate_editor_configure(t->ed, app->cfg.font, app->cfg.font_size,
                         app->cfg.tab_width, app->cfg.auto_indent,
                         app->cfg.line_numbers, app->cfg.relative_line_numbers,
                         app->cfg.indent_guides);
    ate_editor_set_change_cb(t->ed, on_editor_changed, t);
    gtk_container_add(GTK_CONTAINER(app->stack), t->page);

    t->tab_holder = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(t->tab_holder),
                                "ate-tab");
    t->tab_btn = gtk_button_new_with_label("Untitled");
    gtk_button_set_relief(GTK_BUTTON(t->tab_btn), GTK_RELIEF_NONE);
    gtk_widget_set_focus_on_click(t->tab_btn, FALSE);
    g_signal_connect(t->tab_btn, "clicked", G_CALLBACK(on_tab_clicked), t);
    t->tab_close = gtk_button_new_from_icon_name("window-close-symbolic",
                                                 GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(t->tab_close), GTK_RELIEF_NONE);
    gtk_widget_set_focus_on_click(t->tab_close, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(t->tab_close),
                                "ate-tab-close");
    gtk_widget_set_tooltip_text(t->tab_close, "Close tab (Ctrl+W)");
    g_signal_connect(t->tab_close, "clicked",
                     G_CALLBACK(on_tab_close_clicked), t);
    gtk_box_pack_start(GTK_BOX(t->tab_holder), t->tab_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(t->tab_holder), t->tab_close, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->tabbox), t->tab_holder, FALSE, FALSE, 0);

    app->tabs[app->tab_count++] = t;
    gtk_widget_show_all(t->page);
    gtk_revealer_set_reveal_child(GTK_REVEALER(t->change_revealer), FALSE);
    gtk_widget_show_all(t->tab_holder);
    update_tab_label(app, t);
    tab_set_active(app, app->tab_count - 1);
    return t;
}

static void tab_remove(App *app, size_t idx) {
    if (!app || idx >= app->tab_count) return;
    Tab *t = app->tabs[idx];
    size_t active_before = app->active;
    bool was_active = (t == app->tab);
    if (was_active) {
        app->tab = NULL;
        app->ed = NULL;
    }
    watch_disarm(t);
    if (t->ed) {
        ate_editor_set_change_cb(t->ed, NULL, NULL);
    }
    if (t->page) {
        gtk_widget_destroy(t->page);
        t->page = NULL;
        t->editor_widget = NULL;
        t->change_revealer = NULL;
    }
    if (t->tab_holder) {
        gtk_widget_destroy(t->tab_holder);
        t->tab_holder = NULL;
    }
    if (t->ed) {
        ate_editor_free(t->ed);
        t->ed = NULL;
    }
    for (size_t i = idx; i + 1 < app->tab_count; i++)
        app->tabs[i] = app->tabs[i + 1];
    app->tab_count--;
    app->tabs[app->tab_count] = NULL;
    g_free(t);
    if (app->tab_count == 0) {
        app->active = 0;
        app->tab = NULL;
        app->ed = NULL;
        return;
    }
    size_t na;
    if (idx < active_before)
        na = active_before - 1;
    else if (idx == active_before)
        na = idx < app->tab_count ? idx : app->tab_count - 1;
    else
        na = active_before;
    if (na >= app->tab_count) na = app->tab_count - 1;
    tab_set_active(app, na);
}

static void new_tab(App *app) {
    if (!app) return;
    if (app->tab && is_pristine_tab(app->tab)) {
        Tab *t = app->tab;
        watch_disarm(t);
        ate_editor_new_document(t->ed);
        update_tab_label(app, t);
        update_ui(app);
        schedule_status(app);
        ate_editor_focus_text(t->ed);
        return;
    }
    if (app->tab_count >= ATE_MAX_TABS) {
        show_error(app, "Maximum of 32 tabs is open. Close a tab first.");
        return;
    }
    Tab *t = tab_create(app);
    if (!t) return;
    watch_disarm(t);
    ate_editor_new_document(t->ed);
    update_tab_label(app, t);
    update_ui(app);
    schedule_status(app);
    ate_editor_focus_text(t->ed);
}

static void close_tab(App *app, Tab *t) {
    if (!app || !t) return;
    size_t idx = tab_index(app, t);
    if (idx == (size_t)-1) return;
    bool was_home = app->on_home;
    if (t->ed && ate_editor_modified(t->ed)) {
        if (idx != app->active) tab_set_active(app, idx);
        if (!confirm_discard_tab(app, t)) {
            if (was_home) show_home(app);
            return;
        }
    }
    tab_remove(app, idx);
    if (app->tab_count == 0 || was_home) {
        show_home(app);
        return;
    }
    if (app->ed) ate_editor_focus_text(app->ed);
}

static void on_tab_clicked(GtkButton *b, gpointer data) {
    (void)b;
    Tab *t = data;
    if (!t || !t->app) return;
    App *app = t->app;
    size_t idx = tab_index(app, t);
    if (idx == (size_t)-1) return;
    if (app->on_home || idx != app->active) tab_set_active(app, idx);
    ate_editor_focus_text(t->ed);
}

static void on_tab_close_clicked(GtkButton *b, gpointer data) {
    (void)b;
    Tab *t = data;
    if (!t || !t->app) return;
    close_tab(t->app, t);
}

static void switch_tab(App *app, long delta) {
    if (!app || app->tab_count < 2) return;
    long n = (long)app->tab_count;
    long cur = (long)app->active;
    long next = (cur + delta) % n;
    if (next < 0) next += n;
    tab_set_active(app, (size_t)next);
    if (app->ed) ate_editor_focus_text(app->ed);
}

static void select_tab_index(App *app, size_t idx) {
    if (!app || idx >= app->tab_count) return;
    if (app->on_home || idx != app->active) tab_set_active(app, idx);
    if (app->ed) ate_editor_focus_text(app->ed);
}

static bool open_path(App *app, const char *path, size_t line, size_t col) {
    if (!app || !app->stack || !path || !path[0]) return false;
    char *canon = g_canonicalize_filename(path, NULL);
    if (!canon) return false;
    if (g_file_test(canon, G_FILE_TEST_IS_DIR)) {
        show_error(app, "Cannot open a folder as a file.");
        g_free(canon);
        return false;
    }
    for (size_t i = 0; i < app->tab_count; i++) {
        Tab *t = app->tabs[i];
        const char *p = t && t->ed ? ate_editor_path(t->ed) : NULL;
        if (!p || !p[0]) continue;
        char *cp = g_canonicalize_filename(p, NULL);
        bool same = cp && strcmp(cp, canon) == 0;
        g_free(cp);
        if (same) {
            if (app->on_home || i != app->active) tab_set_active(app, i);
            if (line > 0)
                ate_editor_goto_position(t->ed, line, col ? col : 1);
            update_ui(app);
            schedule_status(app);
            ate_editor_focus_text(t->ed);
            g_free(canon);
            return true;
        }
    }
    Tab *t = NULL;
    bool created = false;
    if (app->tab && is_pristine_tab(app->tab)) {
        t = app->tab;
    } else if (app->tab_count < ATE_MAX_TABS) {
        t = tab_create(app);
        created = true;
    } else {
        show_error(app, "Maximum of 32 tabs is open. Close a tab first.");
        g_free(canon);
        return false;
    }
    if (!t) {
        g_free(canon);
        return false;
    }
    char err[512] = "";
    if (ate_editor_open(t->ed, canon, err, sizeof err) != 0) {
        if (created) {
            size_t idx = tab_index(app, t);
            if (idx != (size_t)-1) tab_remove(app, idx);
            if (app->tab_count == 0) show_home(app);
        }
        char *msg = g_strdup_printf("Could not open file:\n%s", err);
        show_error(app, msg);
        g_free(msg);
        g_free(canon);
        return false;
    }
    watch_arm(t, ate_editor_path(t->ed));
    recent_add(app, ate_editor_path(t->ed));
    if (line > 0) ate_editor_goto_position(t->ed, line, col ? col : 1);
    update_tab_label(app, t);
    update_ui(app);
    schedule_status(app);
    ate_editor_focus_text(t->ed);
    g_free(canon);
    return true;
}

/* ---------- Project tools callbacks ---------- */

static void pui_open_cb(void *user, const char *path, size_t line, size_t col) {
    App *app = user;
    if (app && !app->destroying) open_path(app, path, line, col);
}

static void pui_project_changed_cb(void *user, const char *root) {
    App *app = user;
    if (!app || app->destroying || !app->pui) return;
    ate_project_ui_set_project(app->pui, root);
    if (root && root[0]) ate_project_ui_set_sidebar_visible(app->pui, TRUE);
    home_update_project(app);
    schedule_status(app);
}

static const char *pui_active_path_cb(void *user) {
    App *app = user;
    if (!app || !app->ed) return "";
    const char *p = ate_editor_path(app->ed);
    return p ? p : "";
}

static void pui_focus_cb(void *user) {
    App *app = user;
    if (app && app->ed) ate_editor_focus_text(app->ed);
}

static void toggle_sidebar(App *app) {
    if (!app || !app->pui) return;
    bool vis = ate_project_ui_sidebar_visible(app->pui);
    ate_project_ui_set_sidebar_visible(app->pui, !vis);
    schedule_status(app);
}

static void show_quick_open(App *app) {
    if (!app || !app->pui) return;
    if (ate_project_ui_quick_open_visible(app->pui)) {
        ate_project_ui_hide_quick_open(app->pui);
        if (app->ed) ate_editor_focus_text(app->ed);
    } else {
        ate_project_ui_show_quick_open(app->pui);
    }
}

static void show_project_search(App *app) {
    if (!app || !app->pui) return;
    if (ate_project_ui_quick_open_visible(app->pui))
        ate_project_ui_hide_quick_open(app->pui);
    if (ate_project_ui_search_visible(app->pui))
        ate_project_ui_focus_search(app->pui);
    else
        ate_project_ui_show_search(app->pui);
}


/* ---------- File dialogs ---------- */

static void on_open_response(GtkWidget *d, int resp, gpointer data) {
    App *app = data;
    if (resp == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        if (path) {
            open_path(app, path, 0, 0);
            g_free(path);
        }
    }
    gtk_widget_destroy(d);
}

static void add_file_filters(GtkFileChooser *fc) {
    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_set_name(all, "All files");
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(fc, all);
    GtkFileFilter *code = gtk_file_filter_new();
    gtk_file_filter_set_name(code, "Source and text files");
    const char *patterns[] = {"*.c",  "*.h",  "*.cc", "*.cpp", "*.hpp",
                              "*.py", "*.js", "*.ts", "*.json", "*.md",
                              "*.sh", "*.txt", "*.conf", NULL};
    for (int i = 0; patterns[i]; i++) gtk_file_filter_add_pattern(code, patterns[i]);
    gtk_file_chooser_add_filter(fc, code);
}

static void open_dialog(App *app) {
    GtkWidget *d = gtk_file_chooser_dialog_new(
        "Open File", GTK_WINDOW(app->window), GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    add_file_filters(GTK_FILE_CHOOSER(d));
    g_signal_connect(d, "response", G_CALLBACK(on_open_response), app);
    gtk_widget_show(d);
}

static void on_new_clicked(GtkButton *b, gpointer data) {
    (void)b;
    new_tab(data);
}

static void on_open_clicked(GtkButton *b, gpointer data) {
    (void)b;
    open_dialog(data);
}

static void on_save_clicked(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    if (!app || !app->tab) return;
    save_current_tab(app, app->tab);
    if (app->ed) ate_editor_focus_text(app->ed);
}

static void on_sidebar_clicked(GtkButton *b, gpointer data) {
    (void)b;
    toggle_sidebar(data);
}

static void on_quickopen_clicked(GtkButton *b, gpointer data) {
    (void)b;
    show_quick_open(data);
}

/* ---------- Find and replace in the active file ---------- */

static void update_find_count(App *app) {
    if (!app || !app->find_count || !app->find_revealer || !app->ed) return;
    if (!gtk_revealer_get_reveal_child(GTK_REVEALER(app->find_revealer)))
        return;
    const char *needle = gtk_entry_get_text(GTK_ENTRY(app->find_entry));
    if (!needle || !needle[0]) {
        gtk_label_set_text(GTK_LABEL(app->find_count), "");
        return;
    }
    bool cs = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->find_case));
    size_t matches = ate_editor_count_matches(app->ed, needle, cs);
    char buf[48];
    if (matches == 1)
        snprintf(buf, sizeof buf, "1 match");
    else
        snprintf(buf, sizeof buf, "%zu matches", matches);
    gtk_label_set_text(GTK_LABEL(app->find_count), buf);
}

static void find_do(App *app, bool forward) {
    if (!app || !app->ed) return;
    const char *needle = gtk_entry_get_text(GTK_ENTRY(app->find_entry));
    bool cs = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->find_case));
    ate_editor_find(app->ed, needle, forward, cs);
    ate_editor_focus_text(app->ed);
    if (gtk_revealer_get_reveal_child(GTK_REVEALER(app->find_revealer)))
        gtk_widget_grab_focus(app->find_entry);
}

static void on_find_next(GtkWidget *w, gpointer data) {
    (void)w;
    find_do(data, true);
}
static void on_find_prev(GtkWidget *w, gpointer data) {
    (void)w;
    find_do(data, false);
}
static void on_replace_changed(GtkEditable *e, gpointer data) {
    (void)e;
    App *app = data;
    app->find_note = false;
}
static gboolean on_find_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    App *app = data;
    if ((ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) &&
        (ev->state & GDK_SHIFT_MASK)) {
        find_do(app, false);
        return TRUE;
    }
    if ((ev->keyval == GDK_KEY_Down || ev->keyval == GDK_KEY_KP_Down) &&
        app && app->replace_entry && !(ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK))) {
        gtk_widget_grab_focus(app->replace_entry);
        return TRUE;
    }
    return FALSE;
}

static void on_find_changed(GtkEditable *e, gpointer data) {
    (void)e;
    App *app = data;
    app->find_note = false;
    update_find_count(app);
    if (!app->ed || !app->find_revealer ||
        !gtk_revealer_get_reveal_child(GTK_REVEALER(app->find_revealer)))
        return;
    const char *needle = gtk_entry_get_text(GTK_ENTRY(app->find_entry));
    if (!needle || !needle[0]) return;
    bool cs = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->find_case));
    ate_editor_find(app->ed, needle, true, cs);
}
static void on_find_case_toggled(GtkToggleButton *b, gpointer data) {
    (void)b;
    App *app = data;
    app->find_note = false;
    update_find_count(app);
}
static void on_replace_all(GtkWidget *w, gpointer data) {
    (void)w;
    App *app = data;
    if (!app || !app->ed) return;
    const char *needle = gtk_entry_get_text(GTK_ENTRY(app->find_entry));
    const char *repl =
        app->replace_entry ? gtk_entry_get_text(GTK_ENTRY(app->replace_entry))
                           : "";
    if (!needle || !needle[0]) {
        gtk_widget_grab_focus(app->find_entry);
        return;
    }
    bool cs = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->find_case));
    app->suppress_find_ui = true;
    app->find_note = false;
    long replaced =
        ate_editor_replace_all(app->ed, needle, repl ? repl : "", cs);
    app->suppress_find_ui = false;
    char buf[64];
    if (replaced < 0)
        snprintf(buf, sizeof buf, "Replace failed");
    else if (replaced == 0)
        snprintf(buf, sizeof buf, "No matches");
    else if (replaced == 1)
        snprintf(buf, sizeof buf, "Replaced 1 match");
    else
        snprintf(buf, sizeof buf, "Replaced %ld matches", replaced);
    gtk_label_set_text(GTK_LABEL(app->find_count), buf);
    app->find_note = true;
}
static void on_replace_entry_activate(GtkEntry *e, gpointer data) {
    (void)e;
    on_replace_all(NULL, data);
}
static gboolean on_replace_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    App *app = data;
    if ((ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_KP_Up) &&
        app && app->find_entry && !(ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK))) {
        gtk_widget_grab_focus(app->find_entry);
        return TRUE;
    }
    return FALSE;
}
static void on_find_close(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    app->find_note = false;
    gtk_revealer_set_reveal_child(GTK_REVEALER(app->find_revealer), FALSE);
    if (app->ed) ate_editor_focus_text(app->ed);
}
static void show_find(App *app) {
    if (!app || !app->ed) return;
    app->find_note = false;
    gtk_revealer_set_reveal_child(GTK_REVEALER(app->find_revealer), TRUE);
    char *sel = NULL;
    size_t len = 0;
    if (ate_editor_selection_text(app->ed, &sel, &len) && len > 0 &&
        len < 200) {
        gtk_entry_set_text(GTK_ENTRY(app->find_entry), sel);
    }
    free(sel);
    update_find_count(app);
    gtk_widget_grab_focus(app->find_entry);
    gtk_editable_select_region(GTK_EDITABLE(app->find_entry), 0, -1);
}

static void show_replace(App *app) {
    if (!app || !app->ed) return;
    show_find(app);
    /* Focus stays in Find so you can type the needle immediately; Down (or
     * clicking) moves to Replace, Up moves back. */
    gtk_widget_grab_focus(app->find_entry);
}

static void goto_line_dialog(App *app) {
    if (!app || !app->ed) return;
    GtkWidget *d = gtk_dialog_new_with_buttons(
        "Go to Line", GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
        GTK_RESPONSE_CANCEL, "_Go", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(d);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    GtkWidget *label = gtk_label_new("Line number:");
    double max = (double)(ate_editor_lines(app->ed) ? ate_editor_lines(app->ed) : 1);
    GtkAdjustment *adj = gtk_adjustment_new(1, 1, max, 1, 10, 0);
    GtkWidget *spin = gtk_spin_button_new(adj, 1, 0);
    gtk_entry_set_activates_default(GTK_ENTRY(spin), TRUE);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), spin, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(d);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        int line = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spin));
        if (line > 0) ate_editor_goto_line(app->ed, (size_t)line);
    }
    gtk_widget_destroy(d);
    ate_editor_focus_text(app->ed);
}

static void open_terminal_here(App *app) {
    char *prog = g_find_program_in_path("atlas-terminal");
    if (!prog) {
        show_error(app,
                   "atlas-terminal was not found in PATH.\n"
                   "Install ATLAS-Terminal to open folders from Lyra.");
        return;
    }
    const char *path = app->ed ? ate_editor_path(app->ed) : NULL;
    char *dir = NULL;
    if (path && path[0]) {
        dir = g_path_get_dirname(path);
    } else if (app->pui && ate_project_ui_project(app->pui)) {
        dir = g_strdup(ate_project_ui_project(app->pui));
    } else {
        dir = g_strdup(g_get_home_dir());
    }
    GError *err = NULL;
    gchar *argv[] = {prog, NULL};
    if (!g_spawn_async(dir, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL,
                       &err)) {
        char *msg = g_strdup_printf("Could not start atlas-terminal:\n%s",
                                    err ? err->message : "unknown error");
        show_error(app, msg);
        g_free(msg);
        if (err) g_error_free(err);
    }
    g_free(dir);
    g_free(prog);
}

static void open_on_host(App *app, bool repo_only) {
    if (!app || !app->ed) {
        show_error(app, "Open a saved file first.");
        return;
    }
    const char *path = ate_editor_path(app->ed);
    if (!path || !path[0]) {
        show_error(app, "Save the file first so its repository can be found.");
        return;
    }
    repo_refresh(app);
    const AteGitRepo *repo = &app->repo;
    if (!app->repo_ok) {
        show_error(app, "This file is not inside a git repository.");
        return;
    }
    if (!repo->host[0] || !repo->owner[0] || !repo->repo[0]) {
        show_error(app,
                   "This repository has no usable remote URL (add an origin).");
        return;
    }
    if (!app->repo_host) {
        char *msg = g_strdup_printf(
            "No host extension matches %s.\n"
            "Add a kind=host .ly file under ~/.config/atlas-edit/extensions/.",
            repo->host);
        show_error(app, msg);
        g_free(msg);
        return;
    }
    char *url;
    if (repo_only) {
        url = ate_ext_expand_url(app->repo_host->repo_url, repo->host,
                                 repo->owner, repo->repo, repo->branch, "", 0);
    } else {
        char rel[1024];
        if (!ate_git_file_rel(repo, path, rel, sizeof rel)) {
            show_error(app, "This file is outside the repository root.");
            return;
        }
        const char *branch = repo->branch[0] ? repo->branch : "HEAD";
        url = ate_ext_expand_url(app->repo_host->file_url, repo->host,
                                 repo->owner, repo->repo, branch, rel,
                                 ate_editor_line(app->ed) + 1);
    }
    if (!url) {
        show_error(app, "Could not build the host URL from the extension.");
        return;
    }
    if (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0) {
        free(url);
        show_error(app,
                   "The host extension produced a non-HTTP URL; refusing to open it.");
        return;
    }
    char *prog = g_find_program_in_path("xdg-open");
    if (!prog) {
        free(url);
        show_error(app,
                   "xdg-open was not found in PATH, so the browser could not be opened.");
        return;
    }
    GError *err = NULL;
    gchar *argv[] = {prog, url, NULL};
    if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL,
                       &err)) {
        char *msg = g_strdup_printf("Could not open browser:\n%s",
                                    err ? err->message : "unknown error");
        show_error(app, msg);
        g_free(msg);
        if (err) g_error_free(err);
    }
    g_free(prog);
    free(url);
}

/* ---------- Home page and recent files ---------- */

static char *home_short_path(const char *path) {
    if (!path || !path[0]) return g_strdup("");
    const char *home = g_getenv("HOME");
    if (!home || !home[0]) home = g_get_home_dir();
    if (home && home[0] && strncmp(path, home, strlen(home)) == 0) {
        const char *rest = path + strlen(home);
        if (*rest == '\0') return g_strdup("~");
        if (*rest == '/') return g_strconcat("~", rest, NULL);
    }
    return g_strdup(path);
}

static char *recent_file_path(void) {
    const char *v = getenv("ATLAS_STATE_DIR");
    if (!v || !v[0]) v = getenv("XDG_STATE_HOME");
    char *root = NULL;
    if (v && v[0]) {
        root = g_strdup(v);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) home = g_get_home_dir();
        if (!home || !home[0]) return NULL;
        root = g_build_filename(home, ".local", "state", NULL);
    }
    if (!root) return NULL;
    char *dir = g_build_filename(root, "atlas-edit", NULL);
    g_free(root);
    if (!dir) return NULL;
    char *path = g_build_filename(dir, "recent.txt", NULL);
    g_free(dir);
    return path;
}

static void recent_save(App *app) {
    if (!app) return;
    char *path = recent_file_path();
    if (!path) return;
    char *dir = g_path_get_dirname(path);
    if (dir) g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    GString *s = g_string_new(NULL);
    for (size_t i = 0; i < app->nrecent; i++) {
        g_string_append(s, app->recent[i]);
        g_string_append_c(s, '\n');
    }
    if (s->len > 0) g_file_set_contents(path, s->str, (gssize)s->len, NULL);
    g_string_free(s, TRUE);
    g_free(path);
}

static void recent_load(App *app) {
    if (!app) return;
    char *path = recent_file_path();
    if (!path) return;
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > 16384) {
        g_free(path);
        return;
    }
    char *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &data, &len, NULL)) {
        g_free(path);
        return;
    }
    g_free(path);
    char **lines = g_strsplit(data, "\n", -1);
    g_free(data);
    for (int i = 0; lines && lines[i] && app->nrecent < ATE_RECENT_MAX; i++) {
        char *line = lines[i];
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == ' '))
            line[--n] = '\0';
        if (n < 2 || line[0] != '/' || n >= 1024) continue;
        if (!g_utf8_validate(line, (gssize)n, NULL)) continue;
        bool bad = false;
        for (size_t k = 0; k < n; k++) {
            unsigned char c = (unsigned char)line[k];
            if (c < 0x20 || c == 0x7f) {
                bad = true;
                break;
            }
        }
        if (bad) continue;
        if (!g_file_test(line, G_FILE_TEST_IS_REGULAR)) continue;
        char *canon = g_canonicalize_filename(line, NULL);
        if (!canon) continue;
        bool dup = false;
        for (size_t k = 0; k < app->nrecent; k++) {
            if (strcmp(app->recent[k], canon) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            g_free(canon);
            continue;
        }
        app->recent[app->nrecent++] = canon;
    }
    g_strfreev(lines);
}

static void recent_add(App *app, const char *path) {
    if (!app || !path || !path[0]) return;
    char *canon = g_canonicalize_filename(path, NULL);
    if (!canon) return;
    size_t w = 0;
    for (size_t i = 0; i < app->nrecent; i++) {
        if (strcmp(app->recent[i], canon) == 0) {
            g_free(app->recent[i]);
            continue;
        }
        app->recent[w++] = app->recent[i];
    }
    app->nrecent = w;
    if (app->nrecent >= ATE_RECENT_MAX) {
        g_free(app->recent[ATE_RECENT_MAX - 1]);
        app->nrecent = ATE_RECENT_MAX - 1;
    }
    for (size_t i = app->nrecent; i > 0; i--)
        app->recent[i] = app->recent[i - 1];
    app->recent[0] = canon;
    app->nrecent++;
    recent_save(app);
    home_refresh_recent(app);
}

static void on_home_recent_clicked(GtkButton *b, gpointer data) {
    App *app = data;
    const char *path = g_object_get_data(G_OBJECT(b), "ate-recent-path");
    if (app && path && path[0]) open_path(app, path, 0, 0);
}

static void home_refresh_recent(App *app) {
    if (!app || !app->home_recent_box || !app->home_recent_section) return;
    GList *kids =
        gtk_container_get_children(GTK_CONTAINER(app->home_recent_box));
    for (GList *l = kids; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(kids);
    int shown = 0;
    for (size_t i = 0; i < app->nrecent && shown < 6; i++) {
        const char *p = app->recent[i];
        if (!p || !g_file_test(p, G_FILE_TEST_IS_REGULAR)) continue;
        GtkWidget *b = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_tooltip_text(b, p);
        gtk_widget_set_hexpand(b, TRUE);
        gtk_widget_set_halign(b, GTK_ALIGN_FILL);
        gtk_style_context_add_class(gtk_widget_get_style_context(b),
                                    "ate-home-recent");
        g_object_set_data_full(G_OBJECT(b), "ate-recent-path", g_strdup(p),
                               g_free);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        GtkWidget *icon = gtk_image_new_from_icon_name(
            "text-x-generic-symbolic", GTK_ICON_SIZE_BUTTON);
        gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
        GtkWidget *tv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_set_hexpand(tv, TRUE);
        char *base = g_path_get_basename(p);
        char *dir = g_path_get_dirname(p);
        char *shortdir = home_short_path(dir);
        GtkWidget *tl = gtk_label_new(base && base[0] ? base : p);
        gtk_label_set_xalign(GTK_LABEL(tl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(tl), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(tl),
                                    "ate-home-recent-title");
        GtkWidget *sl = gtk_label_new(shortdir ? shortdir : dir);
        gtk_label_set_xalign(GTK_LABEL(sl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(sl), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(sl),
                                    "ate-home-recent-sub");
        gtk_box_pack_start(GTK_BOX(tv), tl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(tv), sl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), tv, TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(b), row);
        g_signal_connect(b, "clicked", G_CALLBACK(on_home_recent_clicked), app);
        gtk_box_pack_start(GTK_BOX(app->home_recent_box), b, FALSE, FALSE, 0);
        gtk_widget_show_all(b);
        g_free(base);
        g_free(dir);
        g_free(shortdir);
        shown++;
    }
    GList *sec_kids =
        gtk_container_get_children(GTK_CONTAINER(app->home_recent_section));
    for (GList *l = sec_kids; l; l = l->next)
        gtk_widget_show_all(GTK_WIDGET(l->data));
    g_list_free(sec_kids);
    gtk_widget_set_visible(app->home_recent_section, shown > 0);
}

static void home_update_project(App *app) {
    if (!app || !app->home_project) return;
    const char *proj = app->pui ? ate_project_ui_project(app->pui) : NULL;
    if (proj && proj[0]) {
        char *shortp = home_short_path(proj);
        char *txt = g_strdup_printf("Project folder: %s   ·   Ctrl+P quick open",
                                    shortp ? shortp : proj);
        gtk_label_set_text(GTK_LABEL(app->home_project), txt);
        g_free(txt);
        g_free(shortp);
        gtk_widget_set_visible(app->home_project, TRUE);
    } else {
        gtk_widget_set_visible(app->home_project, FALSE);
    }
}

static GtkWidget *home_action_button(App *app, const char *icon_name,
                                     const char *title, const char *sub,
                                     GCallback cb) {
    GtkWidget *b = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
    gtk_widget_set_hexpand(b, TRUE);
    gtk_widget_set_halign(b, GTK_ALIGN_FILL);
    gtk_style_context_add_class(gtk_widget_get_style_context(b),
                                "ate-home-action");
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *icon = gtk_image_new_from_icon_name(
        icon_name, GTK_ICON_SIZE_LARGE_TOOLBAR);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
    GtkWidget *tv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(tv, TRUE);
    GtkWidget *tl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(tl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(tl),
                                "ate-home-action-title");
    GtkWidget *sl = gtk_label_new(sub);
    gtk_label_set_xalign(GTK_LABEL(sl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(sl),
                                "ate-home-action-sub");
    gtk_box_pack_start(GTK_BOX(tv), tl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tv), sl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), tv, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(b), row);
    g_signal_connect(b, "clicked", cb, app);
    return b;
}

static void on_home_new_clicked(GtkButton *b, gpointer data) {
    (void)b;
    new_tab(data);
}

static void on_home_open_file_clicked(GtkButton *b, gpointer data) {
    (void)b;
    open_dialog(data);
}

static void on_home_open_folder_clicked(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    if (app && app->pui) ate_project_ui_choose_folder(app->pui);
}

static GtkWidget *build_home_page(App *app) {
    GtkWidget *home = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(home),
                                "ate-home");
    GtkWidget *center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_vexpand(center, TRUE);
    gtk_box_pack_start(GTK_BOX(home), center, TRUE, TRUE, 0);

    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_style_context_add_class(gtk_widget_get_style_context(card),
                                "ate-home-card");
    gtk_widget_set_size_request(card, 620, -1);
    gtk_box_pack_start(GTK_BOX(center), card, FALSE, FALSE, 0);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    GtkWidget *logo = gtk_image_new_from_icon_name("accessories-text-editor",
                                                   GTK_ICON_SIZE_DIALOG);
    gtk_widget_set_valign(logo, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(logo),
                                "ate-home-logo");
    GtkWidget *htext = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    GtkWidget *htitle = gtk_label_new("What would you like to edit?");
    gtk_label_set_xalign(GTK_LABEL(htitle), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(htitle),
                                "ate-home-title");
    GtkWidget *hsub = gtk_label_new(
        "Open a file, start a new document, or choose a project folder.");
    gtk_label_set_line_wrap(GTK_LABEL(hsub), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(hsub), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign(GTK_LABEL(hsub), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(hsub),
                                "ate-home-sub");
    gtk_box_pack_start(GTK_BOX(htext), htitle, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(htext), hsub, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(head), logo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(head), htext, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(card), head, FALSE, FALSE, 0);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *bnew = home_action_button(
        app, "document-new-symbolic", "New File",
        "Start with an empty document", G_CALLBACK(on_home_new_clicked));
    gtk_widget_set_tooltip_text(bnew, "New file (Ctrl+N)");
    app->home_new_btn = bnew;
    gtk_box_pack_start(GTK_BOX(actions), bnew, FALSE, FALSE, 0);
    GtkWidget *bopen = home_action_button(
        app, "document-open-symbolic", "Open File…", "Pick a file from disk",
        G_CALLBACK(on_home_open_file_clicked));
    gtk_widget_set_tooltip_text(bopen, "Open file (Ctrl+O)");
    gtk_box_pack_start(GTK_BOX(actions), bopen, FALSE, FALSE, 0);
    GtkWidget *bfolder = home_action_button(
        app, "folder-open-symbolic", "Open Folder…",
        "Work with a project in the sidebar",
        G_CALLBACK(on_home_open_folder_clicked));
    gtk_widget_set_tooltip_text(bfolder, "Open folder as project");
    gtk_box_pack_start(GTK_BOX(actions), bfolder, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), actions, FALSE, FALSE, 0);

    app->home_project = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(app->home_project), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(app->home_project),
                            PANGO_ELLIPSIZE_MIDDLE);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->home_project),
                                "ate-home-project");
    gtk_widget_set_no_show_all(app->home_project, TRUE);
    gtk_box_pack_start(GTK_BOX(card), app->home_project, FALSE, FALSE, 0);

    app->home_recent_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *sech = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *secicon = gtk_image_new_from_icon_name(
        "document-open-recent-symbolic", GTK_ICON_SIZE_MENU);
    GtkWidget *seclabel = gtk_label_new("RECENT");
    gtk_label_set_xalign(GTK_LABEL(seclabel), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(seclabel),
                                "ate-home-section");
    gtk_box_pack_start(GTK_BOX(sech), secicon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sech), seclabel, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(app->home_recent_section), sech, FALSE, FALSE,
                       0);
    app->home_recent_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_pack_start(GTK_BOX(app->home_recent_section), app->home_recent_box,
                       FALSE, FALSE, 0);
    gtk_widget_set_no_show_all(app->home_recent_section, TRUE);
    gtk_box_pack_start(GTK_BOX(card), app->home_recent_section, FALSE, FALSE, 0);

    GtkWidget *hint = gtk_label_new(
        "Ctrl+N new  ·  Ctrl+O open  ·  Ctrl+P quick open");
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(hint),
                                "ate-home-hint");
    gtk_box_pack_start(GTK_BOX(card), hint, FALSE, FALSE, 0);

    home_refresh_recent(app);
    home_update_project(app);
    return home;
}

static void show_home(App *app) {
    if (!app || !app->home_page) return;
    app->on_home = true;
    app->tab = NULL;
    app->ed = NULL;
    if (app->pui) {
        if (ate_project_ui_quick_open_visible(app->pui))
            ate_project_ui_hide_quick_open(app->pui);
        if (ate_project_ui_search_visible(app->pui))
            ate_project_ui_hide_search(app->pui);
    }
    if (app->find_revealer)
        gtk_revealer_set_reveal_child(GTK_REVEALER(app->find_revealer), FALSE);
    for (size_t i = 0; i < app->tab_count; i++) {
        Tab *t = app->tabs[i];
        if (t && t->tab_holder)
            gtk_style_context_remove_class(
                gtk_widget_get_style_context(t->tab_holder), "ate-tab-active");
    }
    if (app->stack)
        gtk_stack_set_visible_child(GTK_STACK(app->stack), app->home_page);
    home_refresh_recent(app);
    home_update_project(app);
    update_ui(app);
    schedule_status(app);
    gtk_widget_child_focus(app->home_page, GTK_DIR_TAB_FORWARD);
}

/* ---------- Menus and shortcuts ---------- */

static void on_theme_clicked(GtkButton *b, gpointer data) {
    App *app = data;
    size_t idx = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(b), "ate-theme-idx"));
    const AteTheme *t = ate_theme_at(idx);
    if (t) {
        snprintf(app->cfg.theme, sizeof app->cfg.theme, "%s", t->id);
        apply_theme(app, t);
    }
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    if (app->ed) ate_editor_focus_text(app->ed);
}

static void apply_editor_config(App *app) {
    if (!app) return;
    for (size_t i = 0; i < app->tab_count; i++) {
        Tab *t = app->tabs[i];
        if (!t || !t->ed) continue;
        ate_editor_configure(t->ed, app->cfg.font, app->cfg.font_size,
                             app->cfg.tab_width, app->cfg.auto_indent,
                             app->cfg.line_numbers,
                             app->cfg.relative_line_numbers,
                             app->cfg.indent_guides);
    }
}

typedef struct {
    App *app;
    GtkWidget *lncheck;
    GtkWidget *relcheck;
    GtkWidget *guidecheck;
    GtkWidget *hscale;
    GtkWidget *hvalue;
    GtkWidget *hcheck;
    GtkWidget *sscale;
    GtkWidget *svalue;
    GtkWidget *scheck;
    bool syncing;
} GlassDialog;

static void glass_sync(GlassDialog *g) {
    g->syncing = true;
    int ht = clamp_transparency(g->app->cfg.header_transparency);
    int st = clamp_transparency(g->app->cfg.sidebar_transparency);
    gtk_range_set_value(GTK_RANGE(g->hscale), ht);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->hcheck),
                                 g->app->cfg.header_blur);
    gtk_range_set_value(GTK_RANGE(g->sscale), st);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->scheck),
                                 g->app->cfg.sidebar_blur);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->lncheck),
                                 g->app->cfg.line_numbers);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->relcheck),
                                 g->app->cfg.relative_line_numbers);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->guidecheck),
                                 g->app->cfg.indent_guides);
    char buf[32];
    snprintf(buf, sizeof buf, "%d%%", ht);
    gtk_label_set_text(GTK_LABEL(g->hvalue), buf);
    snprintf(buf, sizeof buf, "%d%%", st);
    gtk_label_set_text(GTK_LABEL(g->svalue), buf);
    g->syncing = false;
}

static void glass_apply(GlassDialog *g) {
    if (g->syncing) return;
    App *app = g->app;
    app->cfg.header_transparency = clamp_transparency(
        (int)(gtk_range_get_value(GTK_RANGE(g->hscale)) + 0.5));
    app->cfg.header_blur =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->hcheck));
    app->cfg.sidebar_transparency = clamp_transparency(
        (int)(gtk_range_get_value(GTK_RANGE(g->sscale)) + 0.5));
    app->cfg.sidebar_blur =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->scheck));
    app->cfg.line_numbers =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->lncheck));
    app->cfg.relative_line_numbers =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->relcheck));
    app->cfg.indent_guides =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->guidecheck));
    char buf[32];
    snprintf(buf, sizeof buf, "%d%%", app->cfg.header_transparency);
    gtk_label_set_text(GTK_LABEL(g->hvalue), buf);
    snprintf(buf, sizeof buf, "%d%%", app->cfg.sidebar_transparency);
    gtk_label_set_text(GTK_LABEL(g->svalue), buf);
    apply_editor_config(app);
    apply_theme(app, app->theme);
}

static void glass_range_changed(GtkRange *range, gpointer data) {
    (void)range;
    glass_apply(data);
}

static void glass_toggle_changed(GtkToggleButton *btn, gpointer data) {
    (void)btn;
    glass_apply(data);
}

static GtkWidget *glass_scale_row(GlassDialog *g, GtkWidget **scale_out,
                                  GtkWidget **value_out, int initial) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *scale =
        gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 80, 5);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_range_set_value(GTK_RANGE(scale), clamp_transparency(initial));
    gtk_widget_set_hexpand(scale, TRUE);
    GtkWidget *val = gtk_label_new(NULL);
    char buf[32];
    snprintf(buf, sizeof buf, "%d%%", clamp_transparency(initial));
    gtk_label_set_text(GTK_LABEL(val), buf);
    gtk_label_set_width_chars(GTK_LABEL(val), 5);
    gtk_widget_set_halign(val, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(row), scale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), val, FALSE, FALSE, 0);
    g_signal_connect(scale, "value-changed", G_CALLBACK(glass_range_changed), g);
    *scale_out = scale;
    *value_out = val;
    return row;
}

static void panel_glass_dialog(App *app) {
    if (!app) return;
    GlassDialog g;
    memset(&g, 0, sizeof g);
    g.app = app;
    g.syncing = true;
    GtkWidget *d = gtk_dialog_new_with_buttons(
        "Settings", GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Reset glass", 1, "_Close", GTK_RESPONSE_CLOSE, NULL);
    style_dialog(d);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_widget_set_size_request(box, 430, -1);

    GtkWidget *ehead = gtk_label_new("Editor");
    gtk_widget_set_halign(ehead, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), ehead, FALSE, FALSE, 0);
    g.lncheck = gtk_check_button_new_with_label("Line numbers");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.lncheck),
                                 app->cfg.line_numbers);
    gtk_widget_set_halign(g.lncheck, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), g.lncheck, FALSE, FALSE, 0);
    g.relcheck = gtk_check_button_new_with_label(
        "Relative line numbers (current line absolute, like Neovim)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.relcheck),
                                 app->cfg.relative_line_numbers);
    gtk_widget_set_halign(g.relcheck, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), g.relcheck, FALSE, FALSE, 0);
    g.guidecheck = gtk_check_button_new_with_label(
        "Indent guide blocks (spaces and tabs; language extensions can style)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.guidecheck),
                                 app->cfg.indent_guides);
    gtk_widget_set_halign(g.guidecheck, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), g.guidecheck, FALSE, FALSE, 0);
    GtkWidget *esep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(box), esep, FALSE, FALSE, 2);

    GtkWidget *hint = gtk_label_new(
        "Transparency and blur apply only to the title bar, the tab strip and "
        "the project and search side panels. The editor, home page, status "
        "bar, find bar, menus and dialogs stay solid. Blur is provided by "
        "the compositor when it supports the blur hint; without one, panels "
        "stay opaque.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 52);
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(hint), "ate-dim");
    gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 0);

    GtkWidget *hhead = gtk_label_new("Header bars");
    gtk_widget_set_halign(hhead, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), hhead, FALSE, FALSE, 0);
    GtkWidget *hrow = glass_scale_row(
        &g, &g.hscale, &g.hvalue,
        clamp_transparency(app->cfg.header_transparency));
    GtkWidget *hlabel = gtk_label_new("Transparency");
    gtk_label_set_width_chars(GTK_LABEL(hlabel), 14);
    gtk_widget_set_halign(hlabel, GTK_ALIGN_START);
    GtkWidget *hline = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(hline), hlabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hline), hrow, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), hline, FALSE, FALSE, 0);
    g.hcheck = gtk_check_button_new_with_label(
        "Blur behind header bars (compositor)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.hcheck),
                                 app->cfg.header_blur);
    gtk_widget_set_halign(g.hcheck, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), g.hcheck, FALSE, FALSE, 0);

    GtkWidget *shead = gtk_label_new("Side panels");
    gtk_widget_set_halign(shead, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), shead, FALSE, FALSE, 0);
    GtkWidget *srow = glass_scale_row(
        &g, &g.sscale, &g.svalue,
        clamp_transparency(app->cfg.sidebar_transparency));
    GtkWidget *slabel = gtk_label_new("Transparency");
    gtk_label_set_width_chars(GTK_LABEL(slabel), 14);
    gtk_widget_set_halign(slabel, GTK_ALIGN_START);
    GtkWidget *sline = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(sline), slabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sline), srow, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), sline, FALSE, FALSE, 0);
    g.scheck = gtk_check_button_new_with_label(
        "Blur behind side panels (compositor)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.scheck),
                                 app->cfg.sidebar_blur);
    gtk_widget_set_halign(g.scheck, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), g.scheck, FALSE, FALSE, 0);

    if (!app->glass) {
        GtkWidget *note = gtk_label_new(
            "No compositing window manager was detected, so the panels stay "
            "opaque until one is available.");
        gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(note), 52);
        gtk_label_set_xalign(GTK_LABEL(note), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(note),
                                    "ate-dim");
        gtk_box_pack_start(GTK_BOX(box), note, FALSE, FALSE, 0);
    }

    g_signal_connect(g.hcheck, "toggled", G_CALLBACK(glass_toggle_changed), &g);
    g_signal_connect(g.scheck, "toggled", G_CALLBACK(glass_toggle_changed), &g);
    g_signal_connect(g.lncheck, "toggled", G_CALLBACK(glass_toggle_changed), &g);
    g_signal_connect(g.relcheck, "toggled", G_CALLBACK(glass_toggle_changed), &g);
    g_signal_connect(g.guidecheck, "toggled", G_CALLBACK(glass_toggle_changed), &g);

    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))),
                      box);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CLOSE);
    gtk_widget_show_all(d);
    g.syncing = false;
    for (;;) {
        int resp = gtk_dialog_run(GTK_DIALOG(d));
        if (resp != 1) break;
        app->cfg.header_transparency = 0;
        app->cfg.header_blur = false;
        app->cfg.sidebar_transparency = 0;
        app->cfg.sidebar_blur = false;
        glass_sync(&g);
        apply_theme(app, app->theme);
    }
    gtk_widget_destroy(d);
    config_save(&app->cfg);
    if (app->ed) ate_editor_focus_text(app->ed);
}

static void popover_action(GtkButton *b, gpointer data);

static void menu_action(App *app, const char *id) {
    if (!id) return;
    if (!strcmp(id, "home")) {
        show_home(app);
    } else if (!strcmp(id, "openfile")) {
        open_dialog(app);
    } else if (!strcmp(id, "newtab")) {
        new_tab(app);
    } else if (!strcmp(id, "openfolder")) {
        if (app->pui) ate_project_ui_choose_folder(app->pui);
    } else if (!strcmp(id, "quickopen")) {
        show_quick_open(app);
    } else if (!strcmp(id, "projectsearch")) {
        show_project_search(app);
    } else if (!strcmp(id, "sidebar")) {
        toggle_sidebar(app);
    } else if (!strcmp(id, "glass")) {
        panel_glass_dialog(app);
    } else if (!strcmp(id, "closetab")) {
        close_tab(app, app->tab);
    } else if (!strcmp(id, "find")) {
        show_find(app);
    } else if (!strcmp(id, "replace")) {
        show_replace(app);
    } else if (!strcmp(id, "goto")) {
        goto_line_dialog(app);
    } else if (!strcmp(id, "terminal")) {
        open_terminal_here(app);
    } else if (!strcmp(id, "openhostfile")) {
        open_on_host(app, false);
    } else if (!strcmp(id, "openhostrepo")) {
        open_on_host(app, true);
    } else if (!strcmp(id, "comment")) {
        if (app->ed) ate_editor_toggle_comment(app->ed);
    } else if (!strcmp(id, "duplicate")) {
        if (app->ed) ate_editor_duplicate_line(app->ed);
    } else if (!strcmp(id, "saveas")) {
        save_as_dialog(app, app->tab);
    } else if (!strcmp(id, "about")) {
        GtkWidget *d = gtk_about_dialog_new();
        style_dialog(d);
        gtk_window_set_transient_for(GTK_WINDOW(d), GTK_WINDOW(app->window));
        gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(d), "Lyra");
        gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(d), ATE_VERSION);
        gtk_about_dialog_set_comments(
            GTK_ABOUT_DIALOG(d),
            "A tabbed ATLAS text editor with its own buffer, highlighter and Cairo renderer.");
        gtk_about_dialog_set_license_type(GTK_ABOUT_DIALOG(d), GTK_LICENSE_MIT_X11);
        gtk_about_dialog_set_logo_icon_name(GTK_ABOUT_DIALOG(d),
                                            "accessories-text-editor");
        gtk_dialog_run(GTK_DIALOG(d));
        gtk_widget_destroy(d);
    }
}

static void popover_action(GtkButton *b, gpointer data) {
    App *app = data;
    const char *id = g_object_get_data(G_OBJECT(b), "ate-action");
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    if (id) menu_action(app, id);
    if (app->ed) ate_editor_focus_text(app->ed);
}

static GtkWidget *menu_button(App *app, GtkWidget *box, const char *label,
                              const char *action) {
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_widget_set_halign(b, GTK_ALIGN_FILL);
    if (action) {
        g_object_set_data_full(G_OBJECT(b), "ate-action", g_strdup(action), g_free);
        g_signal_connect(b, "clicked", G_CALLBACK(popover_action), app);
    } else {
        g_signal_connect(b, "clicked", G_CALLBACK(on_theme_clicked), app);
    }
    gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
    return b;
}

static GtkWidget *build_popover(App *app) {
    GtkWidget *pop = gtk_popover_new(NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(pop), "ate-menu");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_container_set_border_width(GTK_CONTAINER(box), 6);
    GtkWidget *th = gtk_label_new("Theme");
    gtk_style_context_add_class(gtk_widget_get_style_context(th), "ate-menu-title");
    gtk_widget_set_halign(th, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), th, FALSE, FALSE, 0);
    for (size_t i = 0; i < ate_theme_count() && i < 16; i++) {
        GtkWidget *b = menu_button(app, box, "", NULL);
        g_object_set_data(G_OBJECT(b), "ate-theme-idx", GSIZE_TO_POINTER(i));
        app->theme_btns[i] = b;
    }
    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep), "ate-menu-sep");
    gtk_box_pack_start(GTK_BOX(box), sep, FALSE, FALSE, 2);
    menu_button(app, box, "Home", "home");
    menu_button(app, box, "New Tab", "newtab");
    menu_button(app, box, "Open File…  (Ctrl+O)", "openfile");
    menu_button(app, box, "Open Folder…", "openfolder");
    menu_button(app, box, "Quick Open…  (Ctrl+P)", "quickopen");
    menu_button(app, box, "Search in Project…  (Ctrl+Shift+F)", "projectsearch");
    menu_button(app, box, "Toggle Sidebar  (Ctrl+B)", "sidebar");
    menu_button(app, box, "Close Tab  (Ctrl+W)", "closetab");
    GtkWidget *sep2 = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep2), "ate-menu-sep");
    gtk_box_pack_start(GTK_BOX(box), sep2, FALSE, FALSE, 2);
    menu_button(app, box, "Save As…", "saveas");
    menu_button(app, box, "Find in File…  (Ctrl+F)", "find");
    menu_button(app, box, "Replace…  (Ctrl+H)", "replace");
    menu_button(app, box, "Go to Line…  (Ctrl+G)", "goto");
    menu_button(app, box, "Toggle Comment", "comment");
    menu_button(app, box, "Duplicate Line", "duplicate");
    menu_button(app, box, "Open Terminal Here", "terminal");
    app->menu_host_file =
        menu_button(app, box, "Open File on Host", "openhostfile");
    app->menu_host_repo =
        menu_button(app, box, "Open Repository on Host", "openhostrepo");
    menu_button(app, box, "Settings…  (Ctrl+,)", "glass");
    menu_button(app, box, "About Lyra", "about");
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),
                                                     TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 600);
    gtk_container_add(GTK_CONTAINER(scroll), box);
    gtk_widget_show_all(scroll);
    gtk_container_add(GTK_CONTAINER(pop), scroll);
    update_theme_buttons(app);
    return pop;
}

static gboolean on_window_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    App *app = data;
    bool ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
    bool shift = (ev->state & GDK_SHIFT_MASK) != 0;
    bool alt = (ev->state & GDK_MOD1_MASK) != 0;

    if (alt && !ctrl && !shift && !(ev->state & GDK_SUPER_MASK)) {
        guint kv = ev->keyval;
        if (kv >= GDK_KEY_1 && kv <= GDK_KEY_9) {
            select_tab_index(app, (size_t)(kv - GDK_KEY_1));
            return TRUE;
        }
        if (kv >= GDK_KEY_KP_1 && kv <= GDK_KEY_KP_9) {
            select_tab_index(app, (size_t)(kv - GDK_KEY_KP_1));
            return TRUE;
        }
    }
    if (ctrl) {
        switch (ev->keyval) {
        case GDK_KEY_n:
        case GDK_KEY_N:
        case GDK_KEY_t:
        case GDK_KEY_T:
            new_tab(app);
            return TRUE;
        case GDK_KEY_o:
        case GDK_KEY_O:
            open_dialog(app);
            return TRUE;
        case GDK_KEY_s:
        case GDK_KEY_S:
            if (shift) {
                save_as_dialog(app, app->tab);
            } else if (app->tab) {
                save_current_tab(app, app->tab);
            }
            return TRUE;
        case GDK_KEY_w:
        case GDK_KEY_W:
            if (app->tab) close_tab(app, app->tab);
            return TRUE;
        case GDK_KEY_f:
        case GDK_KEY_F:
            if (shift)
                show_project_search(app);
            else
                show_find(app);
            return TRUE;
        case GDK_KEY_h:
        case GDK_KEY_H:
            show_replace(app);
            return TRUE;
        case GDK_KEY_g:
        case GDK_KEY_G:
            goto_line_dialog(app);
            return TRUE;
        case GDK_KEY_p:
        case GDK_KEY_P:
            show_quick_open(app);
            return TRUE;
        case GDK_KEY_b:
        case GDK_KEY_B:
            toggle_sidebar(app);
            return TRUE;
        case GDK_KEY_comma:
            panel_glass_dialog(app);
            return TRUE;
        case GDK_KEY_q:
        case GDK_KEY_Q:
            if (confirm_discard_all(app)) gtk_widget_destroy(app->window);
            return TRUE;
        case GDK_KEY_Tab:
        case GDK_KEY_KP_Tab:
            switch_tab(app, shift ? -1 : 1);
            return TRUE;
        case GDK_KEY_ISO_Left_Tab:
            switch_tab(app, -1);
            return TRUE;
        case GDK_KEY_Page_Down:
        case GDK_KEY_KP_Page_Down:
            switch_tab(app, 1);
            return TRUE;
        case GDK_KEY_Page_Up:
        case GDK_KEY_KP_Page_Up:
            switch_tab(app, -1);
            return TRUE;
        default:
            break;
        }
    }
    if (ev->keyval == GDK_KEY_Escape) {
        if (app->pui && ate_project_ui_quick_open_visible(app->pui)) {
            ate_project_ui_hide_quick_open(app->pui);
            if (app->ed) ate_editor_focus_text(app->ed);
            return TRUE;
        }
        if (app->pui && ate_project_ui_search_visible(app->pui)) {
            ate_project_ui_hide_search(app->pui);
            if (app->ed) ate_editor_focus_text(app->ed);
            return TRUE;
        }
        if (app->find_revealer &&
            gtk_revealer_get_reveal_child(GTK_REVEALER(app->find_revealer))) {
            gtk_revealer_set_reveal_child(GTK_REVEALER(app->find_revealer), FALSE);
            if (app->ed) ate_editor_focus_text(app->ed);
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean on_delete_event(GtkWidget *w, GdkEvent *ev, gpointer data) {
    (void)w;
    (void)ev;
    App *app = data;
    return confirm_discard_all(app) ? FALSE : TRUE;
}

static void on_destroy(GtkWidget *w, gpointer data) {
    (void)w;
    App *app = data;
    app->destroying = true;
    if (app->status_timer) {
        g_source_remove(app->status_timer);
        app->status_timer = 0;
    }
    session_sync(app);
    ate_status_remove();
    for (size_t i = 0; i < app->tab_count; i++) {
        Tab *t = app->tabs[i];
        if (!t) continue;
        watch_disarm(t);
        if (t->ed) {
            ate_editor_set_change_cb(t->ed, NULL, NULL);
            ate_editor_free(t->ed);
            t->ed = NULL;
        }
        g_free(t);
        app->tabs[i] = NULL;
    }
    app->tab_count = 0;
    app->active = 0;
    app->tab = NULL;
    app->ed = NULL;
    for (size_t i = 0; i < app->nrecent; i++) {
        g_free(app->recent[i]);
        app->recent[i] = NULL;
    }
    app->nrecent = 0;
    if (app->pui) {
        ate_project_ui_free(app->pui);
        app->pui = NULL;
    }
    gtk_main_quit();
}

static void on_drag_received(GtkWidget *w, GdkDragContext *ctx, gint x, gint y,
                             GtkSelectionData *data, guint info, guint time,
                             gpointer user) {
    (void)w;
    (void)ctx;
    (void)x;
    (void)y;
    (void)info;
    (void)time;
    App *app = user;
    if (!app || app->destroying) return;
    gchar **uris = gtk_selection_data_get_uris(data);
    if (!uris) return;
    for (int i = 0; uris[i]; i++) {
        char *path = g_filename_from_uri(uris[i], NULL, NULL);
        if (path) {
            open_path(app, path, 0, 0);
            g_free(path);
        }
    }
    g_strfreev(uris);
}

static void refresh_mesh(App *app) {
    if (!app || !app->status_mesh) return;
    AteMesh mesh;
    ate_mesh_load(&mesh);
    char *summary = ate_mesh_summary(&mesh);
    char *details = ate_mesh_details(&mesh);
    if (summary && summary[0]) {
        gtk_label_set_text(GTK_LABEL(app->status_mesh), summary);
        gtk_widget_set_tooltip_text(app->status_mesh,
                                    details ? details : "ATLAS constellation");
        gtk_widget_set_visible(app->status_mesh, TRUE);
    } else {
        gtk_label_set_text(GTK_LABEL(app->status_mesh), "");
        gtk_widget_set_tooltip_text(app->status_mesh, NULL);
        gtk_widget_set_visible(app->status_mesh, FALSE);
    }
    free(summary);
    free(details);
}

static gboolean on_window_focus(GtkWidget *w, GdkEvent *ev, gpointer data) {
    (void)w;
    (void)ev;
    refresh_mesh(data);
    return FALSE;
}



static void build_window(App *app) {
    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->window),
                                "ate-window");
    {
        GdkScreen *scr = gtk_widget_get_screen(app->window);
        GdkVisual *rgba = scr ? gdk_screen_get_rgba_visual(scr) : NULL;
        const char *force = getenv("ATLAS_EDIT_GLASS");
        bool force_glass = force && force[0] == '1';
        bool composited = scr && rgba && gdk_screen_is_composited(scr);
        app->glass = (composited != 0) || force_glass;
        if (app->glass && rgba) {
            gtk_widget_set_visual(app->window, rgba);
            gtk_widget_set_app_paintable(app->window, TRUE);
        }
    }
    g_signal_connect(app->window, "size-allocate",
                     G_CALLBACK(on_window_size_allocate), app);
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1120, 740);
    gtk_window_set_title(GTK_WINDOW(app->window), "Lyra");
    gtk_window_set_icon_name(GTK_WINDOW(app->window), "atlas-edit");
    g_signal_connect(app->window, "delete-event", G_CALLBACK(on_delete_event),
                     app);
    g_signal_connect(app->window, "destroy", G_CALLBACK(on_destroy), app);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(on_window_key),
                     app);
    g_signal_connect(app->window, "focus-in-event", G_CALLBACK(on_window_focus),
                     app);

    GtkWidget *hb = gtk_header_bar_new();
    app->headerbar = hb;
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(hb), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(hb), "ate-header");
    gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(hb), ":minimize,maximize,close");

    GtkWidget *sidebar_btn = gtk_button_new_from_icon_name(
        "sidebar-show-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(sidebar_btn, "Toggle sidebar (Ctrl+B)");
    g_signal_connect(sidebar_btn, "clicked", G_CALLBACK(on_sidebar_clicked),
                     app);
    GtkWidget *new_btn = gtk_button_new_from_icon_name(
        "document-new-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(new_btn, "New (Ctrl+N)");
    g_signal_connect(new_btn, "clicked", G_CALLBACK(on_new_clicked), app);
    GtkWidget *open_btn = gtk_button_new_from_icon_name(
        "document-open-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(open_btn, "Open (Ctrl+O)");
    g_signal_connect(open_btn, "clicked", G_CALLBACK(on_open_clicked), app);
    GtkWidget *save_btn = gtk_button_new_from_icon_name(
        "document-save-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(save_btn, "Save (Ctrl+S)");
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_clicked), app);
    GtkWidget *quick_btn = gtk_button_new_from_icon_name(
        "system-search-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(quick_btn, "Quick open (Ctrl+P)");
    g_signal_connect(quick_btn, "clicked", G_CALLBACK(on_quickopen_clicked),
                     app);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), sidebar_btn);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), new_btn);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), open_btn);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), save_btn);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), quick_btn);

    GtkWidget *title_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_valign(title_box, GTK_ALIGN_CENTER);
    app->title_label = gtk_label_new("Untitled");
    gtk_style_context_add_class(gtk_widget_get_style_context(app->title_label),
                                "ate-title");
    app->subtitle_label = gtk_label_new("New file");
    gtk_style_context_add_class(
        gtk_widget_get_style_context(app->subtitle_label), "ate-subtitle");
    gtk_box_pack_start(GTK_BOX(title_box), app->title_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(title_box), app->subtitle_label, FALSE, FALSE, 0);
    gtk_header_bar_set_custom_title(GTK_HEADER_BAR(hb), title_box);

    GtkWidget *pop = build_popover(app);
    GtkWidget *menu_btn = gtk_menu_button_new();
    gtk_button_set_image(GTK_BUTTON(menu_btn),
                         gtk_image_new_from_icon_name("open-menu-symbolic",
                                                      GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(menu_btn, "Menu");
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu_btn), pop);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(hb), menu_btn);
    gtk_window_set_titlebar(GTK_WINDOW(app->window), hb);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app->window), vbox);

    /* Tab strip */
    app->tabbar_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app->tabbar_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(app->tabbar_scroll),
                                        GTK_SHADOW_NONE);
    gtk_scrolled_window_set_overlay_scrolling(
        GTK_SCROLLED_WINDOW(app->tabbar_scroll), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->tabbar_scroll),
                                "ate-tabbar");
    gtk_widget_set_size_request(app->tabbar_scroll, -1, 34);
    app->tabbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_container_add(GTK_CONTAINER(app->tabbar_scroll), app->tabbox);
    gtk_box_pack_start(GTK_BOX(vbox), app->tabbar_scroll, FALSE, FALSE, 0);

    /* Project tools (sidebar, search panel, quick open overlay) */
    app->pui = ate_project_ui_new(GTK_WINDOW(app->window), pui_open_cb,
                                  pui_project_changed_cb, pui_active_path_cb,
                                  pui_focus_cb, app);
    app->sidebar_rev = ate_project_ui_sidebar(app->pui);
    app->search_rev = ate_project_ui_search_panel(app->pui);
    if (app->sidebar_rev) {
        g_signal_connect(app->sidebar_rev, "notify::reveal-child",
                         G_CALLBACK(on_panel_reveal_notify), app);
        g_signal_connect(app->sidebar_rev, "notify::child-revealed",
                         G_CALLBACK(on_panel_reveal_notify), app);
    }
    if (app->search_rev) {
        g_signal_connect(app->search_rev, "notify::reveal-child",
                         G_CALLBACK(on_panel_reveal_notify), app);
        g_signal_connect(app->search_rev, "notify::child-revealed",
                         G_CALLBACK(on_panel_reveal_notify), app);
    }
    app->quick_rev = ate_project_ui_quick_open(app->pui);
    GtkWidget *quick_scrim = ate_project_ui_quick_scrim(app->pui);

    GtkWidget *overlay = gtk_overlay_new();
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    /* Pin expand explicitly: otherwise hexpand on descendants (labels, search
     * entries) makes the revealers report themselves as expanding and the box
     * spreads extra space around each child. */
    if (app->sidebar_rev) {
        gtk_widget_set_hexpand(app->sidebar_rev, FALSE);
        gtk_widget_set_vexpand(app->sidebar_rev, TRUE);
    }
    if (app->search_rev) {
        gtk_widget_set_hexpand(app->search_rev, FALSE);
        gtk_widget_set_vexpand(app->search_rev, TRUE);
    }
    gtk_box_pack_start(GTK_BOX(hbox), app->sidebar_rev, FALSE, FALSE, 0);

    GtkWidget *mainv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(mainv, TRUE);
    app->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(app->stack),
                                  GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_homogeneous(GTK_STACK(app->stack), FALSE);
    gtk_widget_set_vexpand(app->stack, TRUE);
    gtk_widget_set_hexpand(app->stack, TRUE);
    gtk_box_pack_start(GTK_BOX(mainv), app->stack, TRUE, TRUE, 0);
    app->home_page = build_home_page(app);
    gtk_stack_add_named(GTK_STACK(app->stack), app->home_page, "home");

    app->find_revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(app->find_revealer),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(app->find_revealer), 120);
    gtk_revealer_set_reveal_child(GTK_REVEALER(app->find_revealer), FALSE);
    GtkWidget *fbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(fbox),
                                "ate-find-bar");
    GtkWidget *frow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *rrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    app->find_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->find_entry), "Find in file");
    gtk_entry_set_width_chars(GTK_ENTRY(app->find_entry), 16);
    gtk_widget_set_hexpand(app->find_entry, TRUE);
    g_signal_connect(app->find_entry, "activate", G_CALLBACK(on_find_next), app);
    g_signal_connect(app->find_entry, "key-press-event", G_CALLBACK(on_find_key), app);
    g_signal_connect(app->find_entry, "changed", G_CALLBACK(on_find_changed), app);
    app->find_count = gtk_label_new("");
    gtk_widget_set_size_request(app->find_count, 72, -1);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->find_count),
                                "ate-dim");
    app->find_case = gtk_toggle_button_new_with_label("Aa");
    gtk_widget_set_tooltip_text(app->find_case, "Match case");
    g_signal_connect(app->find_case, "toggled",
                     G_CALLBACK(on_find_case_toggled), app);
    GtkWidget *prev_btn = gtk_button_new_from_icon_name(
        "go-up-symbolic", GTK_ICON_SIZE_BUTTON);
    GtkWidget *next_btn = gtk_button_new_from_icon_name(
        "go-down-symbolic", GTK_ICON_SIZE_BUTTON);
    GtkWidget *close_btn = gtk_button_new_from_icon_name(
        "window-close-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(prev_btn, "Previous match (Shift+Enter)");
    gtk_widget_set_tooltip_text(next_btn, "Next match (Enter)");
    gtk_widget_set_tooltip_text(close_btn, "Close (Esc)");
    g_signal_connect(prev_btn, "clicked", G_CALLBACK(on_find_prev), app);
    g_signal_connect(next_btn, "clicked", G_CALLBACK(on_find_next), app);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_find_close), app);
    gtk_box_pack_start(GTK_BOX(frow), app->find_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(frow), app->find_count, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(frow), app->find_case, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(frow), prev_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(frow), next_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(frow), close_btn, FALSE, FALSE, 0);
    app->replace_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->replace_entry),
                                   "Replace with");
    gtk_entry_set_width_chars(GTK_ENTRY(app->replace_entry), 16);
    gtk_widget_set_hexpand(app->replace_entry, TRUE);
    g_signal_connect(app->replace_entry, "activate",
                     G_CALLBACK(on_replace_entry_activate), app);
    g_signal_connect(app->replace_entry, "changed",
                     G_CALLBACK(on_replace_changed), app);
    g_signal_connect(app->replace_entry, "key-press-event",
                     G_CALLBACK(on_replace_key), app);
    app->replace_all_btn = gtk_button_new_with_label("Replace All");
    gtk_widget_set_tooltip_text(app->replace_all_btn,
                                "Replace every literal match (one undo step)");
    g_signal_connect(app->replace_all_btn, "clicked",
                     G_CALLBACK(on_replace_all), app);
    gtk_box_pack_start(GTK_BOX(rrow), app->replace_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(rrow), app->replace_all_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fbox), frow, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fbox), rrow, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(app->find_revealer), fbox);
    gtk_box_pack_start(GTK_BOX(mainv), app->find_revealer, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(hbox), mainv, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), app->search_rev, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(overlay), hbox);
    if (quick_scrim) gtk_overlay_add_overlay(GTK_OVERLAY(overlay), quick_scrim);
    if (app->quick_rev)
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), app->quick_rev);
    gtk_box_pack_start(GTK_BOX(vbox), overlay, TRUE, TRUE, 0);

    GtkWidget *status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(status), "ate-status");
    app->status_lang = gtk_label_new("Plain");
    app->status_theme = gtk_label_new(app->theme->name);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->status_theme),
                                "ate-dim");
    app->status_repo = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(app->status_repo), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(app->status_repo), 48);
    gtk_widget_set_halign(app->status_repo, GTK_ALIGN_START);
    gtk_widget_set_no_show_all(app->status_repo, TRUE);
    gtk_widget_show(app->status_repo);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->status_repo),
                                "ate-dim");
    app->status_mesh = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(app->status_mesh), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(app->status_mesh), 72);
    gtk_widget_set_halign(app->status_mesh, GTK_ALIGN_START);
    gtk_widget_set_no_show_all(app->status_mesh, TRUE);
    gtk_widget_show(app->status_mesh);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->status_mesh),
                                "ate-dim");
    app->status_pos = gtk_label_new("Ln 1, Col 1");
    app->status_dirty = gtk_label_new("Saved");
    GtkWidget *enc = gtk_label_new("UTF-8");
    gtk_style_context_add_class(gtk_widget_get_style_context(enc), "ate-dim");
    gtk_box_pack_start(GTK_BOX(status), app->status_lang, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status), app->status_theme, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status), app->status_repo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status), app->status_mesh, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(status), app->status_dirty, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(status), enc, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(status), app->status_pos, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), status, FALSE, FALSE, 0);

    static gchar uri_target[] = "text/uri-list";
    static GtkTargetEntry targets[] = {{uri_target, 0, 0}};
    gtk_drag_dest_set(app->window, GTK_DEST_DEFAULT_ALL, targets, 1, GDK_ACTION_COPY);
    g_signal_connect(app->window, "drag-data-received",
                     G_CALLBACK(on_drag_received), app);

    apply_theme(app, app->theme);
}

static void print_usage(const char *prog) {
    printf("Lyra (atlas-edit) %s — tabbed text editor for the ATLAS desktop\n"
           "Usage: %s [options] [file...]\n\n"
           "Options:\n"
           "  --project DIR      open DIR as the project (sidebar, quick open,\n"
           "                     project search)\n"
           "  --theme NAME       use a dark theme (black-blue, black, black-gold,\n"
           "                     black-rose, midnight, nord)\n"
           "  --line N           jump to line N after opening\n"
           "  --no-restore       start with a blank tab, skipping session restore\n"
           "  --status [--json]  print the published ATLAS status JSON\n"
           "  --mesh [--json]    print sibling ATLAS constellation nodes\n"
           "  --version          print version\n"
           "  --help             show this help\n\n"
           "Starting with no file shows the Lyra home page (New File, Open File,\n"
           "Open Folder, recent files). Tabs: Ctrl+T / Ctrl+W new/close,\n"
           "Ctrl+Tab / Ctrl+Shift+Tab switch, Alt+1..9 select a tab, Ctrl+P quick\n"
           "open, Ctrl+Shift+F project search, Ctrl+B toggle sidebar.\n",
           ATE_VERSION, prog);
}

int main(int argc, char **argv) {
    const char *theme_override = NULL;
    const char *project_override = NULL;
    const char *files[ATE_MAX_TABS];
    int nfiles = 0;
    long goto_line = 0;
    bool status_mode = false;
    bool mesh_mode = false;
    bool json_mode = false;
    bool no_restore = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--version")) {
            printf("Lyra %s (atlas-edit)\n", ATE_VERSION);
            return 0;
        }
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            print_usage(argv[0]);
            return 0;
        }
        if (!strcmp(a, "--status")) {
            status_mode = true;
            continue;
        }
        if (!strcmp(a, "--mesh")) {
            mesh_mode = true;
            continue;
        }
        if (!strcmp(a, "--json")) {
            json_mode = true;
            continue;
        }
        if (!strcmp(a, "--no-restore")) {
            no_restore = true;
            continue;
        }
        if (!strcmp(a, "--theme") && i + 1 < argc) {
            theme_override = argv[++i];
            continue;
        }
        if (!strcmp(a, "--line") && i + 1 < argc) {
            goto_line = strtol(argv[++i], NULL, 10);
            continue;
        }
        if (!strcmp(a, "--project")) {
            if (i + 1 >= argc) {
                fprintf(stderr, "atlas-edit: --project needs a directory\n");
                return 2;
            }
            project_override = argv[++i];
            continue;
        }
        if (!strcmp(a, "--")) {
            for (int j = i + 1; j < argc; j++) {
                if (nfiles >= ATE_MAX_TABS) {
                    fprintf(stderr, "atlas-edit: too many files; ignoring '%s'\n",
                            argv[j]);
                    continue;
                }
                files[nfiles++] = argv[j];
            }
            break;
        }
        if (a[0] == '-' && a[1]) {
            fprintf(stderr, "atlas-edit: unknown option %s\n", a);
            print_usage(argv[0]);
            return 2;
        }
        if (nfiles >= ATE_MAX_TABS) {
            fprintf(stderr, "atlas-edit: too many files; ignoring '%s'\n", a);
            continue;
        }
        files[nfiles++] = a;
    }
    if (status_mode) return ate_status_print_json();
    if (mesh_mode) return ate_mesh_print(json_mode);
    if (!gtk_init_check(NULL, NULL)) {
        fprintf(stderr, "atlas-edit: cannot open display\n");
        return 1;
    }

    App app;
    memset(&app, 0, sizeof app);
    config_load(&app.cfg);
    if (theme_override) snprintf(app.cfg.theme, sizeof app.cfg.theme, "%s", theme_override);
    app.theme = ate_theme_get(app.cfg.theme);
    recent_load(&app);

    app.css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(app.css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    build_window(&app);
    gtk_widget_show_all(app.window);
    gtk_revealer_set_reveal_child(GTK_REVEALER(app.find_revealer), FALSE);
    if (app.sidebar_rev)
        gtk_revealer_set_reveal_child(GTK_REVEALER(app.sidebar_rev), FALSE);
    if (app.search_rev)
        gtk_revealer_set_reveal_child(GTK_REVEALER(app.search_rev), FALSE);
    if (app.quick_rev)
        gtk_revealer_set_reveal_child(GTK_REVEALER(app.quick_rev), FALSE);
    for (size_t i = 0; i < app.tab_count; i++) {
        if (app.tabs[i] && app.tabs[i]->change_revealer)
            gtk_revealer_set_reveal_child(
                GTK_REVEALER(app.tabs[i]->change_revealer), FALSE);
    }
    refresh_mesh(&app);

    /* Restore a previous session only when no files were given. */
    if (nfiles == 0 && !no_restore && app.cfg.restore_session) {
        AteSession sess;
        if (ate_session_load(&sess)) {
            Tab *restored[ATE_MAX_TABS];
            size_t orig[ATE_MAX_TABS];
            size_t rn = 0;
            for (size_t i = 0; i < sess.tab_count && rn < ATE_MAX_TABS; i++) {
                if (!g_file_test(sess.tabs[i].path, G_FILE_TEST_IS_REGULAR))
                    continue;
                size_t line = sess.tabs[i].line;
                size_t col = sess.tabs[i].col ? sess.tabs[i].col : 1;
                if (open_path(&app, sess.tabs[i].path, line, col) && app.tab) {
                    restored[rn] = app.tab;
                    orig[rn] = i;
                    rn++;
                }
            }
            if (sess.project[0] && g_file_test(sess.project, G_FILE_TEST_IS_DIR))
                ate_project_ui_set_project(app.pui, sess.project);
            if (sess.sidebar) ate_project_ui_set_sidebar_visible(app.pui, TRUE);
            if (rn > 0) {
                size_t want = sess.active < sess.tab_count ? sess.active : 0;
                size_t best = 0;
                for (size_t k = 0; k < rn; k++) {
                    if (orig[k] == want) {
                        best = k;
                        break;
                    }
                    if (orig[k] < want) best = k;
                }
                size_t idx = tab_index(&app, restored[best]);
                if (idx != (size_t)-1) tab_set_active(&app, idx);
            }
        }
    }

    if (project_override && project_override[0]) {
        char *canon = g_canonicalize_filename(project_override, NULL);
        if (canon && g_file_test(canon, G_FILE_TEST_IS_DIR)) {
            ate_project_ui_set_project(app.pui, canon);
            ate_project_ui_set_sidebar_visible(app.pui, TRUE);
        } else {
            char *msg = g_strdup_printf("Project folder not found:\n%s",
                                         project_override);
            show_error(&app, msg);
            g_free(msg);
        }
        g_free(canon);
    }

    if (nfiles > 0) {
        Tab *first_tab = NULL;
        for (int i = 0; i < nfiles; i++) {
            const char *path = files[i];
            if (g_file_test(path, G_FILE_TEST_EXISTS)) {
                if (open_path(&app, path, 0, 0) && !first_tab)
                    first_tab = app.tab;
            } else {
                Tab *t = NULL;
                if (app.tab && is_pristine_tab(app.tab)) {
                    t = app.tab;
                } else if (app.tab_count < ATE_MAX_TABS) {
                    t = tab_create(&app);
                }
                if (t) {
                    watch_disarm(t);
                    ate_editor_new_document_path(t->ed, path);
                    update_tab_label(&app, t);
                    update_ui(&app);
                    schedule_status(&app);
                    if (!first_tab) first_tab = t;
                }
            }
        }
        if (first_tab) {
            size_t idx = tab_index(&app, first_tab);
            if (idx != (size_t)-1) tab_set_active(&app, idx);
        }
        if (!project_override) {
            char *first = g_canonicalize_filename(files[0], NULL);
            if (first) {
                char *dir = g_path_get_dirname(first);
                if (dir && g_file_test(dir, G_FILE_TEST_IS_DIR))
                    ate_project_ui_set_project(app.pui, dir);
                g_free(dir);
                g_free(first);
            }
        }
    }

    if (app.tab_count == 0)
        show_home(&app);
    else if (app.ed)
        ate_editor_focus_text(app.ed);
    if (goto_line > 0 && app.ed)
        ate_editor_goto_line(app.ed, (size_t)goto_line);

    gtk_main();
    if (app.css) g_object_unref(app.css);
    return 0;
}
