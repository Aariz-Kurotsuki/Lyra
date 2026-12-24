#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "core/fileio.h"
#include "core/mesh.h"
#include "core/session.h"
#include "core/status.h"
#include "ui/editor.h"
#include "ui/theme.h"

#ifndef ATE_VERSION
#define ATE_VERSION "0.4.0"
#endif

typedef struct {
    char theme[32];
    char font[64];
    int font_size;
    int tab_width;
    bool auto_indent;
    bool line_numbers;
    bool restore_session;
} Config;

typedef struct {
    GtkWidget *window;
    GtkWidget *editor_widget;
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
    GtkWidget *find_revealer;
    GtkWidget *find_entry;
    GtkWidget *find_count;
    GtkWidget *find_case;
    GtkWidget *replace_entry;
    GtkWidget *replace_all_btn;
    GtkWidget *theme_btns[16];
    guint status_timer;
    bool suppress_find_ui;
    bool find_note;
} App;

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
    c->restore_session = true;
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
        } else if (!strcmp(key, "restore_session")) {
            bool b;
            if (parse_bool(val, &b)) c->restore_session = b;
        }
    }
    fclose(f);
    const char *env_theme = getenv("ATLAS_EDIT_THEME");
    if (env_theme && env_theme[0])
        snprintf(c->theme, sizeof c->theme, "%s", env_theme);
}

static char *build_css(const AteTheme *t) {
    return g_strdup_printf(
        "window.ate-window { background-color: %s; color: %s; }\n"
        "headerbar.ate-header { background-image: none; background-color: %s;"
        " color: %s; border-bottom: 1px solid %s; box-shadow: none;"
        " min-height: 44px; padding: 0 6px; }\n"
        "headerbar.ate-header button { background-image: none;"
        " background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; box-shadow: none; padding: 4px 7px;"
        " min-height: 0; min-width: 0; }\n"
        "headerbar.ate-header button:hover { background-color: %s; }\n"
        ".ate-title { color: %s; font-weight: 600; }\n"
        ".ate-subtitle { color: %s; font-size: 11px; }\n"
        ".ate-editor-wrap { background-color: %s; }\n"
        ".ate-find-bar { background-color: %s; border-top: 1px solid %s;"
        " padding: 5px 8px; }\n"
        ".ate-find-bar entry { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 6px;"
        " padding: 4px 8px; box-shadow: none; }\n"
        ".ate-find-bar button { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 6px;"
        " box-shadow: none; padding: 4px 7px; }\n"
        ".ate-find-bar button:hover { background-color: %s; }\n"
        ".ate-status { background-color: %s; color: %s;"
        " border-top: 1px solid %s; padding: 3px 10px; font-size: 11px; }\n"
        ".ate-status label { color: %s; }\n"
        ".ate-status .ate-dim { color: %s; }\n"
        ".ate-status .ate-accent { color: %s; font-weight: 600; }\n"
        "scrollbar.vertical { background-color: %s; border-left: 1px solid %s; }\n"
        "scrollbar.vertical slider { background-color: %s; border-radius: 4px;"
        " min-width: 4px; margin: 2px; }\n"
        "popover.ate-menu { background-color: %s; color: %s;"
        " border: 1px solid %s; }\n"
        "popover.ate-menu button { background-image: none;"
        " background-color: transparent; color: %s; border: none;"
        " box-shadow: none; padding: 5px 10px; }\n"
        "popover.ate-menu button:hover { background-color: %s; }\n"
        ".ate-menu-title { color: %s; font-size: 11px; font-weight: 600;"
        " padding: 4px 10px 2px; }\n"
        ".ate-menu-sep { background-color: %s; min-height: 1px;"
        " margin: 4px 6px; }\n"
        ".ate-change-bar { background-color: %s; color: %s;"
        " border-bottom: 1px solid %s; padding: 5px 8px; font-size: 11px; }\n"
        ".ate-change-bar label { color: %s; }\n"
        ".ate-change-bar button { background-image: none;"
        " background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; box-shadow: none; padding: 4px 8px; }\n"
        ".ate-change-bar button:hover { background-color: %s; }\n"
        ".ate-change-bar button:disabled { opacity: 0.45; }\n",
        t->bg, t->fg, t->header_bg, t->fg, t->border, t->button_bg, t->fg,
        t->border, t->button_hover, t->fg, t->dim, t->bg, t->header_bg,
        t->border, t->bg, t->fg, t->border, t->button_bg, t->fg, t->border,
        t->button_hover, t->status_bg, t->status_fg, t->border, t->status_fg,
        t->dim, t->cursor, t->bg, t->border, t->dim, t->menu_bg, t->fg,
        t->border, t->fg, t->button_hover, t->dim, t->border, t->header_bg,
        t->fg, t->border, t->fg, t->button_bg, t->fg, t->border,
        t->button_hover);
}

static void show_error(App *app, const char *msg) {
    GtkWidget *d = gtk_message_dialog_new(
        GTK_WINDOW(app->window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", msg ? msg : "Error");
    gtk_window_set_title(GTK_WINDOW(d), "ATLAS Edit");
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

static void schedule_status(App *app);

static void update_ui(App *app) {
    if (!app || !app->ed) return;
    const char *title = ate_editor_title(app->ed);
    bool mod = ate_editor_modified(app->ed);
    char *wtitle = g_strdup_printf("%s%s — ATLAS Edit", title, mod ? "*" : "");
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
    const char *path = app->ed ? ate_editor_path(app->ed) : NULL;
    if (!path || !path[0]) {
        ate_session_remove();
        return;
    }
    char *abs = g_canonicalize_filename(path, NULL);
    if (!abs) return;
    AteSession s;
    memset(&s, 0, sizeof s);
    size_t n = strlen(abs);
    if (n < sizeof s.path) {
        memcpy(s.path, abs, n + 1);
        s.line = ate_editor_line(app->ed) + 1;
        s.col = ate_editor_col(app->ed) + 1;
        ate_session_save(&s);
    }
    g_free(abs);
}

static gboolean status_timer_cb(gpointer data) {
    App *app = data;
    app->status_timer = 0;
    if (!app->ed) return G_SOURCE_REMOVE;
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
    session_sync(app);
    return G_SOURCE_REMOVE;
}

static void schedule_status(App *app) {
    if (!app) return;
    if (app->status_timer) g_source_remove(app->status_timer);
    app->status_timer = g_timeout_add(180, status_timer_cb, app);
}

static void update_find_count(App *app);

static void on_editor_changed(void *data) {
    App *app = data;
    update_ui(app);
    schedule_status(app);
    if (!app->suppress_find_ui) {
        app->find_note = false;
        update_find_count(app);
    }
}

static void apply_theme(App *app, const AteTheme *theme) {
    if (!app || !theme) return;
    app->theme = theme;
    char *css = build_css(theme);
    gtk_css_provider_load_from_data(app->css, css, -1, NULL);
    g_free(css);
    if (app->ed) ate_editor_set_theme(app->ed, theme);
    update_theme_buttons(app);
    update_ui(app);
    schedule_status(app);
}

static void hide_change_bar(App *app) {
    if (app && app->change_revealer)
        gtk_revealer_set_reveal_child(GTK_REVEALER(app->change_revealer), FALSE);
}

static void show_change_bar(App *app, const char *msg, bool can_reload) {
    if (!app || !app->change_revealer) return;
    gtk_label_set_text(GTK_LABEL(app->change_label), msg ? msg : "");
    if (app->change_reload_btn)
        gtk_widget_set_sensitive(app->change_reload_btn, can_reload);
    gtk_revealer_set_reveal_child(GTK_REVEALER(app->change_revealer), TRUE);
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

static void watch_update_stamp(App *app) {
    if (!app) return;
    const char *path = app->ed ? ate_editor_path(app->ed) : NULL;
    gint64 sec = 0, nsec = 0;
    goffset size = 0;
    bool exists = stat_disk(path, &sec, &nsec, &size);
    app->disk_exists = exists;
    app->disk_mtime_sec = exists ? sec : 0;
    app->disk_mtime_nsec = exists ? nsec : 0;
    app->disk_size = exists ? size : 0;
}

static void watch_disarm(App *app) {
    if (!app) return;
    if (app->change_timer) {
        g_source_remove(app->change_timer);
        app->change_timer = 0;
    }
    if (app->monitor) {
        g_signal_handlers_disconnect_by_data(app->monitor, app);
        g_file_monitor_cancel(app->monitor);
        g_object_unref(app->monitor);
        app->monitor = NULL;
    }
    app->disk_exists = false;
    app->disk_mtime_sec = 0;
    app->disk_mtime_nsec = 0;
    app->disk_size = 0;
    hide_change_bar(app);
}

static gboolean check_external_change(gpointer data) {
    App *app = data;
    app->change_timer = 0;
    if (!app->ed) return G_SOURCE_REMOVE;
    const char *path = ate_editor_path(app->ed);
    if (!path || !path[0]) return G_SOURCE_REMOVE;
    gint64 sec = 0, nsec = 0;
    goffset size = 0;
    bool exists = stat_disk(path, &sec, &nsec, &size);
    if (!exists) {
        if (!app->disk_exists) return G_SOURCE_REMOVE;
        app->disk_exists = false;
        app->disk_mtime_sec = 0;
        app->disk_mtime_nsec = 0;
        app->disk_size = 0;
        show_change_bar(app,
                        "File was removed on disk. Save to recreate it.", false);
        return G_SOURCE_REMOVE;
    }
    if (app->disk_exists && sec == app->disk_mtime_sec &&
        nsec == app->disk_mtime_nsec && size == app->disk_size)
        return G_SOURCE_REMOVE;

    char *disk_data = NULL;
    size_t len = 0;
    char err[256] = "";
    if (ate_file_read(path, &disk_data, &len, err, sizeof err) != 0) {
        app->disk_exists = true;
        app->disk_mtime_sec = sec;
        app->disk_mtime_nsec = nsec;
        app->disk_size = size;
        char *msg =
            g_strdup_printf("File changed on disk, but could not be read: %s",
                            err);
        show_change_bar(app, msg, false);
        g_free(msg);
        return G_SOURCE_REMOVE;
    }
    bool utf8 = ate_utf8_valid(disk_data, len);
    bool same = utf8 && ate_editor_matches_data(app->ed, disk_data, len);
    free(disk_data);
    app->disk_exists = true;
    app->disk_mtime_sec = sec;
    app->disk_mtime_nsec = nsec;
    app->disk_size = size;
    if (!utf8) {
        show_change_bar(app,
                        "File changed on disk (not UTF-8 text); reload skipped.",
                        false);
        return G_SOURCE_REMOVE;
    }
    if (same) {
        hide_change_bar(app);
        return G_SOURCE_REMOVE;
    }
    if (!ate_editor_modified(app->ed)) {
        char rerr[512] = "";
        if (ate_editor_reload(app->ed, rerr, sizeof rerr) == 0) {
            hide_change_bar(app);
        } else {
            char *msg =
                g_strdup_printf("Could not reload changed file:\n%s", rerr);
            show_change_bar(app, msg, true);
            g_free(msg);
        }
    } else {
        show_change_bar(app,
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
    App *app = data;
    if (!app) return;
    if (ev == G_FILE_MONITOR_EVENT_PRE_UNMOUNT ||
        ev == G_FILE_MONITOR_EVENT_UNMOUNTED)
        return;
    if (app->change_timer) g_source_remove(app->change_timer);
    app->change_timer = g_timeout_add(220, check_external_change, app);
}

static void watch_arm(App *app, const char *path) {
    if (!app) return;
    watch_disarm(app);
    if (!path || !path[0]) return;
    watch_update_stamp(app);
    GError *err = NULL;
    GFile *file = g_file_new_for_path(path);
    if (!file) return;
    app->monitor = g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, &err);
    if (app->monitor)
        g_signal_connect(app->monitor, "changed",
                         G_CALLBACK(on_file_monitor_changed), app);
    if (err) g_error_free(err);
    g_object_unref(file);
}

static void on_change_reload_clicked(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    if (!app || !app->ed) return;
    const char *path = ate_editor_path(app->ed);
    if (!path || !path[0]) return;
    if (ate_editor_modified(app->ed)) {
        GtkWidget *d = gtk_message_dialog_new(
            GTK_WINDOW(app->window),
            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s",
            "Reload from disk and discard your unsaved changes?");
        gtk_window_set_title(GTK_WINDOW(d), "ATLAS Edit");
        gtk_dialog_add_button(GTK_DIALOG(d), "_Cancel", GTK_RESPONSE_CANCEL);
        gtk_dialog_add_button(GTK_DIALOG(d), "_Reload", GTK_RESPONSE_ACCEPT);
        gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
        int resp = gtk_dialog_run(GTK_DIALOG(d));
        gtk_widget_destroy(d);
        if (resp != GTK_RESPONSE_ACCEPT) return;
    }
    char err[512] = "";
    if (ate_editor_reload(app->ed, err, sizeof err) != 0) {
        char *msg = g_strdup_printf("Could not reload file:\n%s", err);
        show_change_bar(app, msg, false);
        g_free(msg);
        return;
    }
    watch_update_stamp(app);
    hide_change_bar(app);
    update_ui(app);
    schedule_status(app);
    ate_editor_focus_text(app->ed);
}

static void on_change_dismiss_clicked(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    if (!app) return;
    watch_update_stamp(app);
    hide_change_bar(app);
    if (app->ed) ate_editor_focus_text(app->ed);
}

static bool confirm_discard(App *app);

static bool save_as_dialog(App *app) {
    if (!app || !app->ed) return false;
    GtkWidget *d = gtk_file_chooser_dialog_new(
        "Save As", GTK_WINDOW(app->window), GTK_FILE_CHOOSER_ACTION_SAVE,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
    const char *cur = ate_editor_path(app->ed);
    if (cur && cur[0]) {
        char *dir = g_path_get_dirname(cur);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), dir);
        g_free(dir);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d),
                                          ate_editor_title(app->ed));
    } else {
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), "untitled.txt");
    }
    bool ok = false;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        if (path) {
            char err[512] = "";
            ok = ate_editor_save(app->ed, path, err, sizeof err);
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
        watch_arm(app, ate_editor_path(app->ed));
        update_ui(app);
        schedule_status(app);
    }
    return ok;
}

static bool save_current(App *app) {
    if (!app || !app->ed) return false;
    const char *path = ate_editor_path(app->ed);
    if (!path || !path[0]) return save_as_dialog(app);
    char err[512] = "";
    if (!ate_editor_save_current(app->ed, err, sizeof err)) {
        char *msg = g_strdup_printf("Could not save file:\n%s", err);
        show_error(app, msg);
        g_free(msg);
        return false;
    }
    watch_arm(app, ate_editor_path(app->ed));
    update_ui(app);
    schedule_status(app);
    return true;
}

static bool confirm_discard(App *app) {
    if (!app || !app->ed || !ate_editor_modified(app->ed)) return true;
    char *msg =
        g_strdup_printf("Save changes to \"%s\" before closing?", ate_editor_title(app->ed));
    GtkWidget *d = gtk_message_dialog_new(
        GTK_WINDOW(app->window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", msg);
    g_free(msg);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
                                             "Your changes will be lost if you don't save them.");
    gtk_dialog_add_button(GTK_DIALOG(d), "_Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(d), "_Discard", GTK_RESPONSE_NO);
    gtk_dialog_add_button(GTK_DIALOG(d), "_Save", GTK_RESPONSE_YES);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_YES);
    int resp = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    if (resp == GTK_RESPONSE_YES) return save_current(app);
    if (resp == GTK_RESPONSE_NO) return true;
    return false;
}

static bool open_path(App *app, const char *path) {
    if (!app || !app->ed || !path) return false;
    char err[512] = "";
    if (ate_editor_open(app->ed, path, err, sizeof err) != 0) {
        char *msg = g_strdup_printf("Could not open file:\n%s", err);
        show_error(app, msg);
        g_free(msg);
        return false;
    }
    watch_arm(app, ate_editor_path(app->ed));
    update_ui(app);
    schedule_status(app);
    return true;
}

static void on_open_response(GtkWidget *d, int resp, gpointer data) {
    App *app = data;
    if (resp == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        if (path) {
            if (confirm_discard(app)) open_path(app, path);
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
    App *app = data;
    if (confirm_discard(app)) {
        ate_editor_new_document(app->ed);
        watch_disarm(app);
        update_ui(app);
        schedule_status(app);
        ate_editor_focus_text(app->ed);
    }
}

static void on_open_clicked(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    open_dialog(app);
}

static void on_save_clicked(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    save_current(app);
    ate_editor_focus_text(app->ed);
}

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
    if ((ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) &&
        (ev->state & GDK_SHIFT_MASK)) {
        find_do(data, false);
        return TRUE;
    }
    return FALSE;
}

static void on_find_changed(GtkEditable *e, gpointer data) {
    (void)e;
    App *app = data;
    app->find_note = false;
    update_find_count(app);
    if (!app->find_revealer ||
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
static void on_find_close(GtkButton *b, gpointer data) {
    (void)b;
    App *app = data;
    app->find_note = false;
    gtk_revealer_set_reveal_child(GTK_REVEALER(app->find_revealer), FALSE);
    ate_editor_focus_text(app->ed);
}
static void show_find(App *app) {
    if (!app) return;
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
    if (!app) return;
    show_find(app);
    if (app->replace_entry) {
        gtk_widget_grab_focus(app->replace_entry);
        gtk_editable_select_region(GTK_EDITABLE(app->replace_entry), 0, -1);
    }
}

static void goto_line_dialog(App *app) {
    GtkWidget *d = gtk_dialog_new_with_buttons(
        "Go to Line", GTK_WINDOW(app->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
        GTK_RESPONSE_CANCEL, "_Go", GTK_RESPONSE_ACCEPT, NULL);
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
                   "Install ATLAS-Terminal to open folders from ATLAS Edit.");
        return;
    }
    const char *path = ate_editor_path(app->ed);
    char *dir = path && path[0] ? g_path_get_dirname(path)
                                : g_strdup(g_get_home_dir());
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

static void on_theme_clicked(GtkButton *b, gpointer data) {
    App *app = data;
    size_t idx = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(b), "ate-theme-idx"));
    const AteTheme *t = ate_theme_at(idx);
    if (t) apply_theme(app, t);
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    ate_editor_focus_text(app->ed);
}

static void popover_action(GtkButton *b, gpointer data);

static void menu_action(App *app, const char *id) {
    if (!strcmp(id, "find"))
        show_find(app);
    else if (!strcmp(id, "replace"))
        show_replace(app);
    else if (!strcmp(id, "goto"))
        goto_line_dialog(app);
    else if (!strcmp(id, "terminal"))
        open_terminal_here(app);
    else if (!strcmp(id, "comment"))
        ate_editor_toggle_comment(app->ed);
    else if (!strcmp(id, "duplicate"))
        ate_editor_duplicate_line(app->ed);
    else if (!strcmp(id, "saveas"))
        save_as_dialog(app);
    else if (!strcmp(id, "about")) {
        GtkWidget *d = gtk_about_dialog_new();
        gtk_window_set_transient_for(GTK_WINDOW(d), GTK_WINDOW(app->window));
        gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(d), "ATLAS Edit");
        gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(d), ATE_VERSION);
        gtk_about_dialog_set_comments(
            GTK_ABOUT_DIALOG(d),
            "A fast, lightweight text editor with its own buffer and Cairo renderer.");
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
    if (id) menu_action(app, id);
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    ate_editor_focus_text(app->ed);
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
    menu_button(app, box, "Save As…", "saveas");
    menu_button(app, box, "Find…", "find");
    menu_button(app, box, "Replace…", "replace");
    menu_button(app, box, "Go to Line…", "goto");
    menu_button(app, box, "Toggle Comment", "comment");
    menu_button(app, box, "Duplicate Line", "duplicate");
    menu_button(app, box, "Open Terminal Here", "terminal");
    menu_button(app, box, "About ATLAS Edit", "about");
    gtk_widget_show_all(box);
    gtk_container_add(GTK_CONTAINER(pop), box);
    update_theme_buttons(app);
    return pop;
}

static gboolean on_window_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    App *app = data;
    bool ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
    bool shift = (ev->state & GDK_SHIFT_MASK) != 0;
    if (ctrl) {
        switch (ev->keyval) {
        case GDK_KEY_n:
        case GDK_KEY_N:
            on_new_clicked(NULL, app);
            return TRUE;
        case GDK_KEY_o:
        case GDK_KEY_O:
            open_dialog(app);
            return TRUE;
        case GDK_KEY_s:
        case GDK_KEY_S:
            if (shift)
                save_as_dialog(app);
            else
                save_current(app);
            return TRUE;
        case GDK_KEY_f:
        case GDK_KEY_F:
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
        case GDK_KEY_q:
        case GDK_KEY_Q:
            if (confirm_discard(app)) gtk_widget_destroy(app->window);
            return TRUE;
        default:
            break;
        }
    }
    if (ev->keyval == GDK_KEY_Escape && app->find_revealer &&
        gtk_revealer_get_reveal_child(GTK_REVEALER(app->find_revealer))) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(app->find_revealer), FALSE);
        ate_editor_focus_text(app->ed);
        return TRUE;
    }
    return FALSE;
}

static gboolean on_delete_event(GtkWidget *w, GdkEvent *ev, gpointer data) {
    (void)w;
    (void)ev;
    App *app = data;
    return confirm_discard(app) ? FALSE : TRUE;
}

static void on_destroy(GtkWidget *w, gpointer data) {
    (void)w;
    App *app = data;
    if (app->status_timer) {
        g_source_remove(app->status_timer);
        app->status_timer = 0;
    }
    watch_disarm(app);
    session_sync(app);
    ate_status_remove();
    if (app->ed) {
        ate_editor_free(app->ed);
        app->ed = NULL;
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
    gchar **uris = gtk_selection_data_get_uris(data);
    if (!uris) return;
    for (int i = 0; uris[i]; i++) {
        char *path = g_filename_from_uri(uris[i], NULL, NULL);
        if (path) {
            if (confirm_discard(app)) open_path(app, path);
            g_free(path);
            break;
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
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1040, 720);
    gtk_window_set_title(GTK_WINDOW(app->window), "ATLAS Edit");
    gtk_window_set_icon_name(GTK_WINDOW(app->window),
                             "accessories-text-editor");
    g_signal_connect(app->window, "delete-event", G_CALLBACK(on_delete_event),
                     app);
    g_signal_connect(app->window, "destroy", G_CALLBACK(on_destroy), app);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(on_window_key),
                     app);
    g_signal_connect(app->window, "focus-in-event", G_CALLBACK(on_window_focus),
                     app);

    GtkWidget *hb = gtk_header_bar_new();
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(hb), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(hb), "ate-header");
    gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(hb), ":minimize,maximize,close");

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
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), new_btn);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), open_btn);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(hb), save_btn);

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

    app->change_revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(app->change_revealer),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(app->change_revealer), 120);
    gtk_revealer_set_reveal_child(GTK_REVEALER(app->change_revealer), FALSE);
    GtkWidget *cbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(cbar),
                                "ate-change-bar");
    app->change_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(app->change_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(app->change_label), 0.0f);
    gtk_widget_set_hexpand(app->change_label, TRUE);
    app->change_reload_btn = gtk_button_new_with_label("Reload");
    gtk_widget_set_tooltip_text(app->change_reload_btn,
                                "Reload the file from disk");
    app->change_dismiss_btn = gtk_button_new_with_label("Dismiss");
    gtk_widget_set_tooltip_text(app->change_dismiss_btn,
                                "Keep the editor buffer and ignore this change");
    g_signal_connect(app->change_reload_btn, "clicked",
                     G_CALLBACK(on_change_reload_clicked), app);
    g_signal_connect(app->change_dismiss_btn, "clicked",
                     G_CALLBACK(on_change_dismiss_clicked), app);
    gtk_box_pack_start(GTK_BOX(cbar), app->change_label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(cbar), app->change_reload_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cbar), app->change_dismiss_btn, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(app->change_revealer), cbar);
    gtk_box_pack_start(GTK_BOX(vbox), app->change_revealer, FALSE, FALSE, 0);

    app->editor_widget = ate_editor_new(&app->ed, app->theme);
    gtk_widget_set_vexpand(app->editor_widget, TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), app->editor_widget, TRUE, TRUE, 0);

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
    gtk_entry_set_width_chars(GTK_ENTRY(app->find_entry), 28);
    g_signal_connect(app->find_entry, "activate", G_CALLBACK(on_find_next), app);
    g_signal_connect(app->find_entry, "key-press-event", G_CALLBACK(on_find_key), app);
    g_signal_connect(app->find_entry, "changed", G_CALLBACK(on_find_changed), app);
    app->find_count = gtk_label_new("");
    gtk_widget_set_size_request(app->find_count, 92, -1);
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
    gtk_entry_set_width_chars(GTK_ENTRY(app->replace_entry), 28);
    g_signal_connect(app->replace_entry, "activate",
                     G_CALLBACK(on_replace_entry_activate), app);
    g_signal_connect(app->replace_entry, "changed",
                     G_CALLBACK(on_replace_changed), app);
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
    gtk_box_pack_start(GTK_BOX(vbox), app->find_revealer, FALSE, FALSE, 0);

    GtkWidget *status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(status), "ate-status");
    app->status_lang = gtk_label_new("Plain");
    app->status_theme = gtk_label_new(app->theme->name);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->status_theme),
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

    ate_editor_configure(app->ed, app->cfg.font, app->cfg.font_size,
                         app->cfg.tab_width, app->cfg.auto_indent,
                         app->cfg.line_numbers);
    ate_editor_set_change_cb(app->ed, on_editor_changed, app);
    apply_theme(app, app->theme);
}

static void print_usage(const char *prog) {
    printf("ATLAS Edit %s — lightweight text editor\n"
           "Usage: %s [options] [file]\n\n"
           "Options:\n"
           "  --theme NAME       use a theme (blue-rose, rose, midnight, nord, paper)\n"
           "  --line N           jump to line N after opening\n"
           "  --no-restore       start with a blank buffer, skipping session restore\n"
           "  --status [--json]  print the published ATLAS status JSON\n"
           "  --mesh [--json]    print sibling ATLAS constellation nodes\n"
           "  --version          print version\n"
           "  --help             show this help\n",
           ATE_VERSION, prog);
}

int main(int argc, char **argv) {
    const char *theme_override = NULL;
    const char *open_file = NULL;
    long goto_line = 0;
    bool status_mode = false;
    bool mesh_mode = false;
    bool json_mode = false;
    bool no_restore = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--version")) {
            printf("atlas-edit %s\n", ATE_VERSION);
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
        if (!strcmp(a, "--")) {
            if (i + 1 < argc) open_file = argv[i + 1];
            break;
        }
        if (a[0] == '-' && a[1]) {
            fprintf(stderr, "atlas-edit: unknown option %s\n", a);
            print_usage(argv[0]);
            return 2;
        }
        open_file = a;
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

    app.css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(app.css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    build_window(&app);
    gtk_widget_show_all(app.window);
    gtk_revealer_set_reveal_child(GTK_REVEALER(app.find_revealer), FALSE);
    gtk_revealer_set_reveal_child(GTK_REVEALER(app.change_revealer), FALSE);
    refresh_mesh(&app);
    if (app.find_entry) {
        GtkWidget *parent = gtk_widget_get_parent(app.find_entry);
        (void)parent;
    }

    if (open_file) {
        if (g_file_test(open_file, G_FILE_TEST_EXISTS)) {
            open_path(&app, open_file);
        } else {
            ate_editor_new_document_path(app.ed, open_file);
            watch_arm(&app, ate_editor_path(app.ed));
            update_ui(&app);
            schedule_status(&app);
        }
    } else {
        bool restored = false;
        AteSession sess;
        if (!no_restore && app.cfg.restore_session &&
            ate_session_load(&sess) &&
            g_file_test(sess.path, G_FILE_TEST_IS_REGULAR)) {
            char err[512] = "";
            if (ate_editor_open(app.ed, sess.path, err, sizeof err) == 0) {
                watch_arm(&app, ate_editor_path(app.ed));
                update_ui(&app);
                schedule_status(&app);
                if (goto_line <= 0)
                    ate_editor_goto_position(app.ed, sess.line, sess.col);
                restored = true;
            }
        }
        if (!restored) {
            ate_editor_new_document(app.ed);
            update_ui(&app);
            schedule_status(&app);
        }
    }
    if (goto_line > 0) ate_editor_goto_line(app.ed, (size_t)goto_line);
    ate_editor_focus_text(app.ed);

    gtk_main();
    if (app.css) g_object_unref(app.css);
    return 0;
}
