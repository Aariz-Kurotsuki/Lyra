#include "ui/project_ui.h"

#include "core/project.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ATE_SIDEBAR_WIDTH 242
#define ATE_SEARCH_WIDTH 344
#define ATE_QUICK_LIMIT 100
#define ATE_SEARCH_ROWS 300
#define ATE_SIDEBAR_LIST_MAX 2000

enum {
    SB_COL_ICON = 0,
    SB_COL_NAME,
    SB_COL_REL,
    SB_COL_DIR,
    SB_COL_LOADED,
    SB_COL_DUMMY,
    SB_N_COLS
};

typedef struct {
    char *rel;
    size_t line;
    size_t col;
} HitRef;

typedef struct {
    const char *rel;
    int score;
} QuickMatch;

struct AteProjectUi {
    GtkWindow *window;
    AteProjectOpenFn open_fn;
    AteProjectChangedFn changed_fn;
    AteProjectActivePathFn active_path_fn;
    AteProjectFocusFn focus_fn;
    void *user;
    char *project;
    bool destroying;

    GtkWidget *sidebar_revealer;
    GtkWidget *sb_placeholder;
    GtkWidget *sb_content;
    GtkWidget *sb_name_label;
    GtkWidget *sb_path_label;
    GtkWidget *sb_tree;
    GtkTreeStore *sb_store;
    GtkTreeIter sb_root_iter;
    bool sb_root_valid;

    GtkWidget *search_revealer;
    GtkWidget *search_entry;
    GtkWidget *search_case;
    GtkWidget *search_status;
    GtkWidget *search_list;
    AteProjectSearch *search;
    guint search_idle;
    guint search_timeout;
    guint search_gen;
    size_t search_appended;

    GtkWidget *quick_revealer;
    GtkWidget *quick_scrim;
    GtkWidget *quick_entry;
    GtkWidget *quick_list;
    GtkWidget *quick_scroll;
    GtkWidget *quick_status;
    AteProjectScan *quick_scan;
    guint quick_idle;
    guint quick_gen;
    bool quick_scan_done;
    bool quick_visible;
    gint64 quick_last_refresh;
    char *quick_selected;
};

static void quick_scan_cancel(AteProjectUi *p);
static void quick_refresh(AteProjectUi *p);
static void quick_schedule_scan(AteProjectUi *p);
static void search_cancel(AteProjectUi *p, bool clear_ui);
static void search_clear_results(AteProjectUi *p);
static void search_schedule(AteProjectUi *p, guint delay_ms);
static void search_begin(AteProjectUi *p);
static void search_restart_later(AteProjectUi *p);
static void search_update_status(AteProjectUi *p);
static void sidebar_show_project(AteProjectUi *p);
static void quick_hide_internal(AteProjectUi *p, bool refocus);
static void search_abort_pending(AteProjectUi *p);

static void focus_editor(AteProjectUi *p) {
    if (p && p->focus_fn && !p->destroying) p->focus_fn(p->user);
}

static const char *ext_of(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || !dot[1]) return "";
    return dot + 1;
}

static bool ext_is(const char *name, const char *const *list) {
    const char *e = ext_of(name);
    if (!e[0]) return false;
    for (size_t i = 0; list[i]; i++) {
        const char *x = list[i];
        size_t k = 0;
        while (e[k] && x[k]) {
            unsigned char a = (unsigned char)e[k];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (a != (unsigned char)x[k]) break;
            k++;
        }
        if (!e[k] && !x[k]) return true;
    }
    return false;
}

static const char *icon_for_name(const char *name, bool is_dir) {
    if (is_dir) return "folder-symbolic";
    static const char *const images[] = {"png", "jpg", "jpeg", "gif", "svg",
                                         "webp", "bmp", "ico", NULL};
    static const char *const audio[] = {"mp3", "wav", "ogg", "flac", "m4a",
                                        NULL};
    static const char *const video[] = {"mp4", "mkv", "avi", "mov", "webm",
                                        NULL};
    static const char *const archive[] = {"zip", "tar", "gz", "xz", "bz2",
                                          "7z", "rar", NULL};
    static const char *const docs[] = {"pdf", NULL};
    if (ext_is(name, images)) return "image-x-generic-symbolic";
    if (ext_is(name, audio)) return "audio-x-generic-symbolic";
    if (ext_is(name, video)) return "video-x-generic-symbolic";
    if (ext_is(name, archive) || ext_is(name, docs))
        return "package-x-generic-symbolic";
    return "text-x-generic-symbolic";
}

static GtkWidget *icon_button(const char *icon, const char *tooltip) {
    GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(b, tooltip);
    gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(b, FALSE);
    return b;
}

static GtkWidget *styled_label(const char *text, const char *css_class,
                               float xalign) {
    GtkWidget *l = gtk_label_new(text ? text : "");
    if (css_class) gtk_style_context_add_class(gtk_widget_get_style_context(l), css_class);
    gtk_label_set_xalign(GTK_LABEL(l), xalign);
    return l;
}

/* ---------- Sidebar ---------- */

static char *abs_rel(const char *root, const char *rel) {
    if (!root || !rel) return NULL;
    if (!rel[0]) return g_strdup(root);
    if (root[strlen(root) - 1] == '/') return g_strdup_printf("%s%s", root, rel);
    return g_strdup_printf("%s/%s", root, rel);
}

static const char *rel_basename(const char *rel) {
    const char *slash = strrchr(rel, '/');
    return slash ? slash + 1 : rel;
}

static void sb_ensure_loaded(AteProjectUi *p, GtkTreeIter *iter) {
    if (!p || !p->sb_store || !p->project || !iter) return;
    GtkTreeModel *model = GTK_TREE_MODEL(p->sb_store);
    gboolean is_dir = FALSE, loaded = FALSE, dummy = FALSE;
    char *rel = NULL;
    gtk_tree_model_get(model, iter, SB_COL_DIR, &is_dir, SB_COL_LOADED,
                       &loaded, SB_COL_DUMMY, &dummy, SB_COL_REL, &rel, -1);
    if (!is_dir || loaded || dummy || !rel) {
        g_free(rel);
        return;
    }
    AteProjectDirList dl;
    if (ate_project_list_dir(p->project, rel, ATE_SIDEBAR_LIST_MAX, &dl, NULL,
                             0) != 0) {
        memset(&dl, 0, sizeof dl);
    }
    GtkTreeIter child;
    while (gtk_tree_model_iter_children(model, &child, iter))
        gtk_tree_store_remove(p->sb_store, &child);
    for (size_t i = 0; i < dl.count; i++) {
        const char *name = dl.names[i];
        bool dir = dl.is_dir[i];
        char *child_rel = rel[0] ? g_strdup_printf("%s/%s", rel, name)
                                 : g_strdup(name);
        GtkTreeIter it;
        gtk_tree_store_append(p->sb_store, &it, iter);
        gtk_tree_store_set(p->sb_store, &it, SB_COL_ICON,
                           icon_for_name(name, dir), SB_COL_NAME, name,
                           SB_COL_REL, child_rel, SB_COL_DIR, dir,
                           SB_COL_LOADED, !dir, SB_COL_DUMMY, FALSE, -1);
        if (dir) {
            GtkTreeIter dum;
            gtk_tree_store_append(p->sb_store, &dum, &it);
            gtk_tree_store_set(p->sb_store, &dum, SB_COL_ICON, NULL,
                               SB_COL_NAME, "", SB_COL_REL, "", SB_COL_DIR,
                               FALSE, SB_COL_LOADED, TRUE, SB_COL_DUMMY, TRUE,
                               -1);
        }
        g_free(child_rel);
    }
    ate_project_dir_free(&dl);
    gtk_tree_store_set(p->sb_store, iter, SB_COL_LOADED, TRUE, -1);
    g_free(rel);
}

static void sb_clear(AteProjectUi *p) {
    if (p->sb_store) gtk_tree_store_clear(p->sb_store);
    p->sb_root_valid = false;
}

static void sb_open_chooser(AteProjectUi *p) {
    if (!p || !p->window || p->destroying) return;
    GtkWidget *d = gtk_file_chooser_dialog_new(
        "Open Folder", p->window, GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    gtk_window_set_modal(GTK_WINDOW(d), TRUE);
    if (p->project)
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), p->project);
    char *chosen = NULL;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
        chosen = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    gtk_widget_destroy(d);
    if (!chosen) return;
    char *canon = g_canonicalize_filename(chosen, NULL);
    g_free(chosen);
    if (canon && g_file_test(canon, G_FILE_TEST_IS_DIR) && p->changed_fn)
        p->changed_fn(p->user, canon);
    g_free(canon);
}

static void on_sb_choose_clicked(GtkButton *b, gpointer data) {
    (void)b;
    AteProjectUi *p = data;
    if (!p || p->destroying) return;
    sb_open_chooser(p);
}

static void on_sb_reveal_clicked(GtkButton *b, gpointer data) {
    (void)b;
    ate_project_ui_reveal_active(data);
}

static void on_sb_row_expanded(GtkTreeView *view, GtkTreeIter *iter,
                               GtkTreePath *path, gpointer data) {
    (void)view;
    (void)path;
    AteProjectUi *p = data;
    if (!p || p->destroying) return;
    sb_ensure_loaded(p, iter);
}

static void on_sb_row_activated(GtkTreeView *view, GtkTreePath *path,
                                GtkTreeViewColumn *col, gpointer data) {
    (void)col;
    AteProjectUi *p = data;
    if (!p || p->destroying || !p->sb_store || !p->project) return;
    GtkTreeModel *model = GTK_TREE_MODEL(p->sb_store);
    GtkTreeIter it;
    if (!gtk_tree_model_get_iter(model, &it, path)) return;
    gboolean is_dir = FALSE, dummy = FALSE;
    char *rel = NULL;
    gtk_tree_model_get(model, &it, SB_COL_DIR, &is_dir, SB_COL_DUMMY, &dummy,
                       SB_COL_REL, &rel, -1);
    if (dummy || !rel) {
        g_free(rel);
        return;
    }
    if (is_dir) {
        if (gtk_tree_view_row_expanded(view, path))
            gtk_tree_view_collapse_row(view, path);
        else
            gtk_tree_view_expand_row(view, path, FALSE);
    } else if (p->open_fn) {
        char *full = abs_rel(p->project, rel);
        if (full) p->open_fn(p->user, full, 0, 0);
        g_free(full);
    }
    g_free(rel);
}

static void sidebar_show_project(AteProjectUi *p) {
    bool have = p->project && p->project[0];
    if (have) {
        gtk_widget_hide(p->sb_placeholder);
        gtk_widget_show(p->sb_content);
        sb_clear(p);
        char *base = g_path_get_basename(p->project);
        gtk_label_set_text(GTK_LABEL(p->sb_name_label), base ? base : p->project);
        g_free(base);
        gtk_label_set_text(GTK_LABEL(p->sb_path_label), p->project);
        gtk_widget_set_tooltip_text(p->sb_path_label, p->project);
        GtkTreeIter root;
        gtk_tree_store_append(p->sb_store, &root, NULL);
        char *rbase = g_path_get_basename(p->project);
        gtk_tree_store_set(p->sb_store, &root, SB_COL_ICON, "folder-symbolic",
                           SB_COL_NAME, rbase ? rbase : p->project, SB_COL_REL,
                           "", SB_COL_DIR, TRUE, SB_COL_LOADED, FALSE,
                           SB_COL_DUMMY, FALSE, -1);
        g_free(rbase);
        GtkTreeIter dum;
        gtk_tree_store_append(p->sb_store, &dum, &root);
        gtk_tree_store_set(p->sb_store, &dum, SB_COL_ICON, NULL, SB_COL_NAME,
                           "", SB_COL_REL, "", SB_COL_DIR, FALSE, SB_COL_LOADED,
                           TRUE, SB_COL_DUMMY, TRUE, -1);
        p->sb_root_iter = root;
        p->sb_root_valid = true;
        sb_ensure_loaded(p, &p->sb_root_iter);
        GtkTreeModel *model = GTK_TREE_MODEL(p->sb_store);
        GtkTreePath *rpath = gtk_tree_model_get_path(model, &p->sb_root_iter);
        if (rpath) {
            gtk_tree_view_expand_row(GTK_TREE_VIEW(p->sb_tree), rpath, FALSE);
            gtk_tree_path_free(rpath);
        }
    } else {
        sb_clear(p);
        gtk_widget_hide(p->sb_content);
        gtk_widget_show(p->sb_placeholder);
        gtk_label_set_text(GTK_LABEL(p->sb_name_label), "Project");
        gtk_label_set_text(GTK_LABEL(p->sb_path_label), "");
    }
}

static GtkWidget *build_sidebar(AteProjectUi *p) {
    GtkWidget *rev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(rev),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_RIGHT);
    gtk_revealer_set_transition_duration(GTK_REVEALER(rev), 150);
    gtk_revealer_set_reveal_child(GTK_REVEALER(rev), FALSE);
    p->sidebar_revealer = rev;

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(outer),
                                "ate-sidebar");
    gtk_widget_set_size_request(outer, ATE_SIDEBAR_WIDTH, -1);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    p->sb_content = box;

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(head),
                                "ate-panel-head");
    p->sb_name_label = styled_label("Project", "ate-panel-title", 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(p->sb_name_label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(p->sb_name_label, TRUE);
    GtkWidget *choose = icon_button("folder-open-symbolic", "Open Folder…");
    g_signal_connect(choose, "clicked", G_CALLBACK(on_sb_choose_clicked), p);
    GtkWidget *reveal = icon_button("go-jump-symbolic",
                                    "Reveal active file");
    g_signal_connect(reveal, "clicked", G_CALLBACK(on_sb_reveal_clicked), p);
    gtk_box_pack_start(GTK_BOX(head), p->sb_name_label, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(head), reveal, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(head), choose, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);

    p->sb_store = gtk_tree_store_new(SB_N_COLS, G_TYPE_STRING, G_TYPE_STRING,
                                     G_TYPE_STRING, G_TYPE_BOOLEAN,
                                     G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
    GtkWidget *tree = gtk_tree_view_new_with_model(
        GTK_TREE_MODEL(p->sb_store));
    p->sb_tree = tree;
    gtk_style_context_add_class(gtk_widget_get_style_context(tree),
                                "ate-tree");
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(tree), FALSE);
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(tree), FALSE);
    gtk_tree_view_set_tooltip_column(GTK_TREE_VIEW(tree), SB_COL_REL);
    GtkCellRenderer *pix = gtk_cell_renderer_pixbuf_new();
    GtkTreeViewColumn *c1 = gtk_tree_view_column_new_with_attributes(
        "", pix, "icon-name", SB_COL_ICON, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), c1);
    GtkCellRenderer *txt = gtk_cell_renderer_text_new();
    g_object_set(txt, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    GtkTreeViewColumn *c2 = gtk_tree_view_column_new_with_attributes(
        "", txt, "text", SB_COL_NAME, NULL);
    gtk_tree_view_column_set_expand(c2, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), c2);
    g_signal_connect(tree, "row-expanded", G_CALLBACK(on_sb_row_expanded), p);
    g_signal_connect(tree, "row-activated", G_CALLBACK(on_sb_row_activated), p);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll),
                                        GTK_SHADOW_NONE);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), tree);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);

    p->sb_path_label = styled_label("", "ate-panel-path", 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(p->sb_path_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(p->sb_path_label), "ate-panel-foot");
    gtk_box_pack_end(GTK_BOX(box), p->sb_path_label, FALSE, FALSE, 0);

    /* Placeholder shown when no folder is chosen yet. */
    GtkWidget *ph = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(ph),
                                "ate-sidebar-empty");
    gtk_widget_set_size_request(ph, ATE_SIDEBAR_WIDTH, -1);
    gtk_widget_set_valign(ph, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(ph, GTK_ALIGN_CENTER);
    GtkWidget *ph_icon = gtk_image_new_from_icon_name("folder-symbolic",
                                                      GTK_ICON_SIZE_DIALOG);
    GtkWidget *ph_label = styled_label("No folder open", "ate-panel-title", 0.5f);
    GtkWidget *ph_btn = gtk_button_new_with_label("Open Folder…");
    gtk_button_set_image(GTK_BUTTON(ph_btn),
                         gtk_image_new_from_icon_name("folder-open-symbolic",
                                                      GTK_ICON_SIZE_BUTTON));
    g_signal_connect(ph_btn, "clicked", G_CALLBACK(on_sb_choose_clicked), p);
    gtk_box_pack_start(GTK_BOX(ph), ph_icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(ph), ph_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(ph), ph_btn, FALSE, FALSE, 0);
    p->sb_placeholder = ph;
    gtk_widget_set_no_show_all(ph, TRUE);
    gtk_box_pack_start(GTK_BOX(outer), box, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(outer), ph, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(rev), outer);
    return rev;
}

/* ---------- Project search ---------- */

static void hit_ref_free(gpointer data) {
    HitRef *r = data;
    if (!r) return;
    g_free(r->rel);
    g_free(r);
}

static GtkWidget *make_result_row(const char *icon, const char *title,
                                  const char *sub, const char *tooltip) {
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 2);
    GtkWidget *img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    GtkWidget *text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(text, TRUE);
    GtkWidget *t = styled_label(title, "ate-row-title", 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_MIDDLE);
    gtk_box_pack_start(GTK_BOX(text), t, FALSE, FALSE, 0);
    GtkWidget *s = styled_label(sub ? sub : "", "ate-row-sub", 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(s), PANGO_ELLIPSIZE_END);
    if (sub && sub[0])
        gtk_box_pack_start(GTK_BOX(text), s, FALSE, FALSE, 0);
    else
        gtk_widget_destroy(s);
    gtk_box_pack_start(GTK_BOX(box), img, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), text, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(row), box);
    if (tooltip) gtk_widget_set_tooltip_text(row, tooltip);
    return row;
}

static void search_clear_results(AteProjectUi *p) {
    if (!p || !p->search_list) return;
    GList *kids = gtk_container_get_children(GTK_CONTAINER(p->search_list));
    for (GList *l = kids; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(kids);
    p->search_appended = 0;
}

static void search_cancel(AteProjectUi *p, bool clear_ui) {
    if (!p) return;
    if (p->search_timeout) {
        g_source_remove(p->search_timeout);
        p->search_timeout = 0;
    }
    if (p->search_idle) {
        g_source_remove(p->search_idle);
        p->search_idle = 0;
    }
    p->search_gen++;
    if (p->search) {
        ate_project_search_free(p->search);
        p->search = NULL;
    }
    p->search_appended = 0;
    if (clear_ui) {
        search_clear_results(p);
        if (p->search_status)
            gtk_label_set_text(GTK_LABEL(p->search_status), "");
    }
}

static void search_abort_pending(AteProjectUi *p) {
    if (!p) return;
    if (p->search_timeout) {
        g_source_remove(p->search_timeout);
        p->search_timeout = 0;
    }
    if (p->search_idle) {
        g_source_remove(p->search_idle);
        p->search_idle = 0;
    }
    p->search_gen++;
    if (p->search) {
        ate_project_search_free(p->search);
        p->search = NULL;
    }
    search_clear_results(p);
}

static void search_update_status(AteProjectUi *p) {
    if (!p || !p->search || !p->search_status) return;
    size_t n = ate_project_search_count(p->search);
    bool done = ate_project_search_done(p->search);
    bool trunc = ate_project_search_truncated(p->search);
    char buf[192];
    if (!done) {
        if (n == 1)
            snprintf(buf, sizeof buf, "Searching… 1 match");
        else
            snprintf(buf, sizeof buf, "Searching… %zu matches", n);
    } else if (n == 0) {
        snprintf(buf, sizeof buf, "%s",
                 trunc ? "No matches (scan limit reached)" : "No matches");
    } else if (trunc) {
        size_t shown = n > ATE_SEARCH_ROWS ? ATE_SEARCH_ROWS : n;
        snprintf(buf, sizeof buf, "Showing %zu matches (limit reached)",
                 shown);
    } else if (n == 1) {
        snprintf(buf, sizeof buf, "1 match");
    } else {
        snprintf(buf, sizeof buf, "%zu matches", n);
    }
    gtk_label_set_text(GTK_LABEL(p->search_status), buf);
}

static void search_append_hits(AteProjectUi *p) {
    if (!p || !p->search || !p->search_list) return;
    size_t total = ate_project_search_count(p->search);
    for (size_t i = p->search_appended; i < total && i < ATE_SEARCH_ROWS; i++) {
        const AteProjectHit *h = ate_project_search_hit(p->search, i);
        if (!h) continue;
        const char *base = rel_basename(h->rel);
        char *title = g_strdup_printf("%s:%zu", base, h->line);
        HitRef *ref = g_new0(HitRef, 1);
        ref->rel = g_strdup(h->rel);
        ref->line = h->line;
        ref->col = h->col;
        char *tip = g_strdup_printf("%s:%zu:%zu", h->rel, h->line, h->col);
        GtkWidget *row = make_result_row(icon_for_name(base, false), title,
                                         h->preview ? h->preview : "", tip);
        g_object_set_data_full(G_OBJECT(row), "ate-hit", ref, hit_ref_free);
        g_free(title);
        g_free(tip);
        gtk_container_add(GTK_CONTAINER(p->search_list), row);
        gtk_widget_show_all(row);
    }
    p->search_appended = total;
}

static gboolean search_step_cb(gpointer data) {
    AteProjectUi *p = data;
    if (!p || p->destroying || !p->search) {
        if (p) p->search_idle = 0;
        return G_SOURCE_REMOVE;
    }
    unsigned gen = p->search_gen;
    bool more = ate_project_search_step(p->search, 4);
    if (p->destroying || gen != p->search_gen || !p->search) {
        p->search_idle = 0;
        return G_SOURCE_REMOVE;
    }
    search_append_hits(p);
    search_update_status(p);
    if (!more) {
        p->search_idle = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void search_begin(AteProjectUi *p) {
    if (!p || p->destroying || !p->search_entry) return;
    search_cancel(p, false);
    search_clear_results(p);
    const char *query = gtk_entry_get_text(GTK_ENTRY(p->search_entry));
    if (!query || !query[0]) {
        gtk_label_set_text(GTK_LABEL(p->search_status), "Type to search");
        return;
    }
    if (!p->project) {
        gtk_label_set_text(GTK_LABEL(p->search_status), "No project folder");
        return;
    }
    bool cs = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->search_case));
    p->search = ate_project_search_new(p->project, query, cs);
    if (!p->search) {
        gtk_label_set_text(GTK_LABEL(p->search_status), "Search failed");
        return;
    }
    gtk_label_set_text(GTK_LABEL(p->search_status), "Searching…");
    p->search_idle = g_idle_add(search_step_cb, p);
}

static gboolean search_timeout_cb(gpointer data) {
    AteProjectUi *p = data;
    if (!p) return G_SOURCE_REMOVE;
    p->search_timeout = 0;
    if (p->destroying) return G_SOURCE_REMOVE;
    search_begin(p);
    return G_SOURCE_REMOVE;
}

static void search_schedule(AteProjectUi *p, guint delay_ms) {
    if (!p) return;
    if (p->search_timeout) g_source_remove(p->search_timeout);
    p->search_timeout = g_timeout_add(delay_ms, search_timeout_cb, p);
}

static void search_restart_later(AteProjectUi *p) {
    if (!p || p->destroying || !p->search_entry) return;
    search_abort_pending(p);
    const char *query = gtk_entry_get_text(GTK_ENTRY(p->search_entry));
    if (!query || !query[0]) {
        gtk_label_set_text(GTK_LABEL(p->search_status), "Type to search");
        return;
    }
    gtk_label_set_text(GTK_LABEL(p->search_status), "Searching…");
    search_schedule(p, 180);
}

static void on_search_changed(GtkEditable *e, gpointer data) {
    (void)e;
    AteProjectUi *p = data;
    if (!p || p->destroying) return;
    search_restart_later(p);
}

static void on_search_activate(GtkEntry *e, gpointer data) {
    (void)e;
    AteProjectUi *p = data;
    if (!p || p->destroying) return;
    if (p->search_timeout) {
        g_source_remove(p->search_timeout);
        p->search_timeout = 0;
    }
    search_begin(p);
}

static gboolean on_search_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    AteProjectUi *p = data;
    if (!p || p->destroying) return FALSE;
    if (ev->keyval == GDK_KEY_Escape) {
        ate_project_ui_hide_search(p);
        focus_editor(p);
        return TRUE;
    }
    if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
        if (p->search_timeout) {
            g_source_remove(p->search_timeout);
            p->search_timeout = 0;
        }
        search_begin(p);
        return TRUE;
    }
    return FALSE;
}

static void on_search_case_toggled(GtkToggleButton *b, gpointer data) {
    (void)b;
    AteProjectUi *p = data;
    if (!p || p->destroying || !p->search_entry) return;
    const char *q = gtk_entry_get_text(GTK_ENTRY(p->search_entry));
    if (!q || !q[0]) return;
    if (p->search_timeout) {
        g_source_remove(p->search_timeout);
        p->search_timeout = 0;
    }
    search_begin(p);
}

static void on_search_row_activated(GtkListBox *box, GtkListBoxRow *row,
                                    gpointer data) {
    (void)box;
    AteProjectUi *p = data;
    if (!p || p->destroying || !row || !p->project) return;
    HitRef *ref = g_object_get_data(G_OBJECT(row), "ate-hit");
    if (!ref) return;
    char *full = abs_rel(p->project, ref->rel);
    if (full && p->open_fn) p->open_fn(p->user, full, ref->line, ref->col);
    g_free(full);
}

static void on_search_close(GtkButton *b, gpointer data) {
    (void)b;
    AteProjectUi *p = data;
    if (!p || p->destroying) return;
    ate_project_ui_hide_search(p);
    focus_editor(p);
}

static GtkWidget *build_search(AteProjectUi *p) {
    GtkWidget *rev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(rev),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_LEFT);
    gtk_revealer_set_transition_duration(GTK_REVEALER(rev), 150);
    gtk_revealer_set_reveal_child(GTK_REVEALER(rev), FALSE);
    p->search_revealer = rev;

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(box),
                                "ate-search-panel");
    gtk_widget_set_size_request(box, ATE_SEARCH_WIDTH, -1);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *title = styled_label("Project Search", "ate-panel-title", 0.0f);
    gtk_widget_set_hexpand(title, TRUE);
    GtkWidget *close = icon_button("window-close-symbolic", "Close search (Esc)");
    g_signal_connect(close, "clicked", G_CALLBACK(on_search_close), p);
    gtk_box_pack_start(GTK_BOX(head), title, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(head), close, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);

    GtkWidget *qrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *qicon = gtk_image_new_from_icon_name("edit-find-symbolic",
                                                    GTK_ICON_SIZE_MENU);
    p->search_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->search_entry),
                                   "Search in project");
    gtk_widget_set_hexpand(p->search_entry, TRUE);
    g_signal_connect(p->search_entry, "changed", G_CALLBACK(on_search_changed),
                     p);
    g_signal_connect(p->search_entry, "activate", G_CALLBACK(on_search_activate),
                     p);
    g_signal_connect(p->search_entry, "key-press-event",
                     G_CALLBACK(on_search_key), p);
    p->search_case = gtk_toggle_button_new_with_label("Aa");
    gtk_widget_set_tooltip_text(p->search_case, "Match case");
    g_signal_connect(p->search_case, "toggled",
                     G_CALLBACK(on_search_case_toggled), p);
    gtk_box_pack_start(GTK_BOX(qrow), qicon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(qrow), p->search_entry, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(qrow), p->search_case, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), qrow, FALSE, FALSE, 0);

    p->search_status = styled_label("Type to search", "ate-dim", 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(p->search_status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(box), p->search_status, FALSE, FALSE, 0);

    p->search_list = gtk_list_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(p->search_list),
                                "ate-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(p->search_list),
                                    GTK_SELECTION_BROWSE);
    g_signal_connect(p->search_list, "row-activated",
                     G_CALLBACK(on_search_row_activated), p);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), p->search_list);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);

    gtk_widget_show_all(box);
    gtk_container_add(GTK_CONTAINER(rev), box);
    return rev;
}

/* ---------- Quick open ---------- */

static bool ci_ci_starts(const char *s, const char *q) {
    for (; *q; s++, q++) {
        unsigned char a = (unsigned char)*s, b = (unsigned char)*q;
        if (!a) return false;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static bool ci_ci_contains(const char *s, const char *q, int *pos) {
    size_t qn = strlen(q);
    if (qn == 0) {
        if (pos) *pos = 0;
        return true;
    }
    for (int i = 0; s[i]; i++) {
        size_t k = 0;
        for (; k < qn; k++) {
            unsigned char a = (unsigned char)s[i + (int)k];
            unsigned char b = (unsigned char)q[k];
            if (!a) return false;
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
            if (a != b) break;
        }
        if (k == qn) {
            if (pos) *pos = i;
            return true;
        }
    }
    return false;
}

static bool ci_ci_subseq(const char *s, const char *q) {
    for (; *q; q++) {
        unsigned char qb = (unsigned char)*q;
        if (qb >= 'A' && qb <= 'Z') qb = (unsigned char)(qb - 'A' + 'a');
        for (;;) {
            unsigned char a = (unsigned char)*s;
            if (!a) return false;
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (a == qb) {
                s++;
                break;
            }
            s++;
        }
    }
    return true;
}

static int quick_score(const char *rel, const char *query) {
    if (!query || !query[0]) return 1;
    const char *base = rel_basename(rel);
    int pos = 0;
    if (ci_ci_starts(base, query)) {
        int sc = 1000 - (int)strlen(base);
        return sc > 100 ? sc : 100;
    }
    if (ci_ci_contains(base, query, &pos)) {
        int sc = 700 - pos;
        return sc > 80 ? sc : 80;
    }
    if (ci_ci_contains(rel, query, &pos)) {
        int sc = 400 - pos;
        return sc > 60 ? sc : 60;
    }
    if (ci_ci_subseq(base, query)) return 200;
    if (ci_ci_subseq(rel, query)) return 100;
    return 0;
}

static int cmp_quick_match(const void *a, const void *b) {
    const QuickMatch *ma = a, *mb = b;
    if (ma->score != mb->score) return mb->score - ma->score;
    return strcmp(ma->rel, mb->rel);
}

static void quick_scan_cancel(AteProjectUi *p) {
    if (!p) return;
    if (p->quick_idle) {
        g_source_remove(p->quick_idle);
        p->quick_idle = 0;
    }
    if (p->quick_scan) {
        ate_project_scan_free(p->quick_scan);
        p->quick_scan = NULL;
    }
    p->quick_scan_done = false;
    p->quick_gen++;
}

static gboolean quick_scan_idle_cb(gpointer data) {
    AteProjectUi *p = data;
    if (!p || p->destroying || !p->quick_scan || !p->quick_visible) {
        if (p) p->quick_idle = 0;
        return G_SOURCE_REMOVE;
    }
    unsigned gen = p->quick_gen;
    ate_project_scan_step(p->quick_scan, 400);
    if (p->destroying || gen != p->quick_gen || !p->quick_scan) {
        p->quick_idle = 0;
        return G_SOURCE_REMOVE;
    }
    if (ate_project_scan_done(p->quick_scan)) p->quick_scan_done = true;
    gint64 now = g_get_monotonic_time();
    if (p->quick_scan_done || now - p->quick_last_refresh > 80000) {
        p->quick_last_refresh = now;
        quick_refresh(p);
    }
    if (p->quick_scan_done) {
        p->quick_idle = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void quick_schedule_scan(AteProjectUi *p) {
    if (!p || p->destroying || !p->quick_visible || !p->quick_scan ||
        p->quick_scan_done || p->quick_idle)
        return;
    p->quick_idle = g_idle_add(quick_scan_idle_cb, p);
}

static void quick_refresh(AteProjectUi *p) {
    if (!p || p->destroying || !p->quick_list) return;
    GtkListBoxRow *sel =
        gtk_list_box_get_selected_row(GTK_LIST_BOX(p->quick_list));
    if (sel) {
        const char *r = g_object_get_data(G_OBJECT(sel), "ate-rel");
        if (r) {
            g_free(p->quick_selected);
            p->quick_selected = g_strdup(r);
        }
    }
    GList *kids = gtk_container_get_children(GTK_CONTAINER(p->quick_list));
    for (GList *l = kids; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(kids);
    if (!p->project) {
        gtk_label_set_text(GTK_LABEL(p->quick_status),
                           "No project folder — open one in the sidebar");
        return;
    }
    if (!p->quick_scan) {
        gtk_label_set_text(GTK_LABEL(p->quick_status), "Scanning…");
        return;
    }
    const char *query = gtk_entry_get_text(GTK_ENTRY(p->quick_entry));
    if (!query) query = "";
    size_t total = ate_project_scan_count(p->quick_scan);
    bool done = ate_project_scan_done(p->quick_scan);
    QuickMatch *matches = NULL;
    size_t mcount = 0;
    if (total > 0) matches = g_new(QuickMatch, total);
    if (matches) {
        for (size_t i = 0; i < total; i++) {
            const char *rel = ate_project_scan_file(p->quick_scan, i);
            if (!rel) continue;
            int sc = quick_score(rel, query);
            if (sc > 0) {
                matches[mcount].rel = rel;
                matches[mcount].score = sc;
                mcount++;
            }
        }
        if (mcount > 1)
            qsort(matches, mcount, sizeof *matches, cmp_quick_match);
    }
    size_t limit = mcount < ATE_QUICK_LIMIT ? mcount : ATE_QUICK_LIMIT;
    GtkListBoxRow *select_row = NULL;
    for (size_t i = 0; i < limit; i++) {
        const char *rel = matches[i].rel;
        const char *base = rel_basename(rel);
        char *dir = NULL;
        if (base != rel) {
            size_t dl = (size_t)(base - rel - 1);
            dir = g_strndup(rel, dl);
        }
        GtkWidget *row = make_result_row(icon_for_name(base, false), base,
                                         dir ? dir : "", rel);
        g_object_set_data_full(G_OBJECT(row), "ate-rel", g_strdup(rel),
                               g_free);
        g_free(dir);
        gtk_container_add(GTK_CONTAINER(p->quick_list), row);
        gtk_widget_show_all(row);
        if (p->quick_selected && !strcmp(p->quick_selected, rel))
            select_row = GTK_LIST_BOX_ROW(row);
    }
    char buf[192];
    if (!done) {
        if (query[0])
            snprintf(buf, sizeof buf, "Scanning… %zu matches", mcount);
        else
            snprintf(buf, sizeof buf, "Scanning… %zu files", total);
    } else if (ate_project_scan_truncated(p->quick_scan)) {
        snprintf(buf, sizeof buf, "%zu files (limit reached)", total);
    } else if (query[0]) {
        snprintf(buf, sizeof buf, "%zu of %zu files", mcount, total);
    } else {
        snprintf(buf, sizeof buf, "%zu files", total);
    }
    gtk_label_set_text(GTK_LABEL(p->quick_status), buf);
    g_free(matches);
    if (!select_row)
        select_row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(p->quick_list),
                                                   0);
    if (select_row)
        gtk_list_box_select_row(GTK_LIST_BOX(p->quick_list), select_row);
    if (!p->quick_selected) {
        GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(
            GTK_SCROLLED_WINDOW(p->quick_scroll));
        gtk_adjustment_set_value(vadj, 0);
    }
}

static void quick_hide_internal(AteProjectUi *p, bool refocus) {
    if (!p || p->destroying) return;
    if (p->quick_idle) {
        g_source_remove(p->quick_idle);
        p->quick_idle = 0;
    }
    p->quick_visible = false;
    if (p->quick_revealer)
        gtk_revealer_set_reveal_child(GTK_REVEALER(p->quick_revealer), FALSE);
    if (p->quick_scrim) gtk_widget_set_visible(p->quick_scrim, FALSE);
    if (refocus) focus_editor(p);
}

static void quick_move_selection(AteProjectUi *p, int dir) {
    if (!p || !p->quick_list) return;
    GtkListBox *lb = GTK_LIST_BOX(p->quick_list);
    GtkListBoxRow *row = gtk_list_box_get_selected_row(lb);
    int idx = row ? gtk_list_box_row_get_index(row) : -1;
    int next = idx < 0 ? (dir > 0 ? 0 : -1) : idx + dir;
    if (next < 0) next = 0;
    GtkListBoxRow *nr = gtk_list_box_get_row_at_index(lb, next);
    if (!nr) return;
    gtk_list_box_select_row(lb, nr);
    GtkAllocation ra;
    gtk_widget_get_allocation(GTK_WIDGET(nr), &ra);
    GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(
        GTK_SCROLLED_WINDOW(p->quick_scroll));
    double v = gtk_adjustment_get_value(vadj);
    double page = gtk_adjustment_get_page_size(vadj);
    if ((double)ra.y < v)
        gtk_adjustment_set_value(vadj, ra.y);
    else if ((double)(ra.y + ra.height) > v + page)
        gtk_adjustment_set_value(vadj, ra.y + ra.height - page);
}

static void quick_activate_row(AteProjectUi *p, GtkListBoxRow *row) {
    if (!p || p->destroying || !row || !p->project) return;
    const char *rel = g_object_get_data(G_OBJECT(row), "ate-rel");
    if (!rel) return;
    char *full = abs_rel(p->project, rel);
    if (full && p->open_fn) p->open_fn(p->user, full, 0, 0);
    g_free(full);
    quick_hide_internal(p, true);
}

static void on_quick_row_activated(GtkListBox *box, GtkListBoxRow *row,
                                   gpointer data) {
    (void)box;
    AteProjectUi *p = data;
    quick_activate_row(p, row);
}

static void on_quick_activate(GtkEntry *e, gpointer data) {
    (void)e;
    AteProjectUi *p = data;
    if (!p || p->destroying) return;
    GtkListBoxRow *row =
        gtk_list_box_get_selected_row(GTK_LIST_BOX(p->quick_list));
    if (!row)
        row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(p->quick_list), 0);
    quick_activate_row(p, row);
}

static gboolean on_quick_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    AteProjectUi *p = data;
    if (!p || p->destroying) return FALSE;
    switch (ev->keyval) {
    case GDK_KEY_Escape:
        quick_hide_internal(p, true);
        return TRUE;
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up:
        quick_move_selection(p, -1);
        return TRUE;
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down:
        quick_move_selection(p, 1);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: {
        GtkListBoxRow *row =
            gtk_list_box_get_selected_row(GTK_LIST_BOX(p->quick_list));
        if (!row)
            row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(p->quick_list), 0);
        quick_activate_row(p, row);
        return TRUE;
    }
    default:
        break;
    }
    return FALSE;
}

static void on_quick_changed(GtkEditable *e, gpointer data) {
    (void)e;
    AteProjectUi *p = data;
    if (!p || p->destroying) return;
    g_free(p->quick_selected);
    p->quick_selected = NULL;
    quick_refresh(p);
}

static gboolean on_scrim_pressed(GtkWidget *w, GdkEventButton *ev,
                                 gpointer data) {
    (void)w;
    (void)ev;
    AteProjectUi *p = data;
    if (!p || p->destroying) return TRUE;
    quick_hide_internal(p, true);
    return TRUE;
}

static GtkWidget *build_quick_scrim(AteProjectUi *p) {
    GtkWidget *eb = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(eb), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(eb), "ate-scrim");
    gtk_widget_set_hexpand(eb, TRUE);
    gtk_widget_set_vexpand(eb, TRUE);
    gtk_widget_set_halign(eb, GTK_ALIGN_FILL);
    gtk_widget_set_valign(eb, GTK_ALIGN_FILL);
    gtk_widget_add_events(eb, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(eb, "button-press-event", G_CALLBACK(on_scrim_pressed), p);
    gtk_widget_set_no_show_all(eb, TRUE);
    gtk_widget_show(eb);
    gtk_widget_set_visible(eb, FALSE);
    p->quick_scrim = eb;
    return eb;
}

static GtkWidget *build_quick_open(AteProjectUi *p) {
    GtkWidget *rev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(rev),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(rev), 130);
    gtk_revealer_set_reveal_child(GTK_REVEALER(rev), FALSE);
    gtk_widget_set_halign(rev, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(rev, GTK_ALIGN_START);
    gtk_widget_set_margin_top(rev, 46);
    gtk_widget_set_size_request(rev, 568, -1);
    p->quick_revealer = rev;

    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(panel),
                                "ate-quickopen");

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *icon = gtk_image_new_from_icon_name("edit-find-symbolic",
                                                   GTK_ICON_SIZE_BUTTON);
    p->quick_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->quick_entry),
                                   "Go to file…");
    gtk_widget_set_hexpand(p->quick_entry, TRUE);
    g_signal_connect(p->quick_entry, "changed", G_CALLBACK(on_quick_changed),
                     p);
    g_signal_connect(p->quick_entry, "activate", G_CALLBACK(on_quick_activate),
                     p);
    g_signal_connect(p->quick_entry, "key-press-event",
                     G_CALLBACK(on_quick_key), p);
    gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), p->quick_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(panel), row, FALSE, FALSE, 0);

    p->quick_list = gtk_list_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(p->quick_list),
                                "ate-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(p->quick_list),
                                    GTK_SELECTION_BROWSE);
    g_signal_connect(p->quick_list, "row-activated",
                     G_CALLBACK(on_quick_row_activated), p);
    p->quick_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(p->quick_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(p->quick_scroll),
                                        GTK_SHADOW_NONE);
    gtk_widget_set_size_request(p->quick_scroll, -1, 320);
    gtk_container_add(GTK_CONTAINER(p->quick_scroll), p->quick_list);
    gtk_box_pack_start(GTK_BOX(panel), p->quick_scroll, TRUE, TRUE, 0);

    p->quick_status = styled_label("", "ate-dim", 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(p->quick_status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(panel), p->quick_status, FALSE, FALSE, 0);

    gtk_widget_show_all(panel);
    gtk_container_add(GTK_CONTAINER(rev), panel);
    return rev;
}

/* ---------- Public API ---------- */

AteProjectUi *ate_project_ui_new(GtkWindow *window, AteProjectOpenFn open_fn,
                                 AteProjectChangedFn changed_fn,
                                 AteProjectActivePathFn active_path_fn,
                                 AteProjectFocusFn focus_fn, void *user) {
    AteProjectUi *p = g_new0(AteProjectUi, 1);
    p->window = window;
    p->open_fn = open_fn;
    p->changed_fn = changed_fn;
    p->active_path_fn = active_path_fn;
    p->focus_fn = focus_fn;
    p->user = user;
    build_sidebar(p);
    build_search(p);
    build_quick_scrim(p);
    build_quick_open(p);
    sidebar_show_project(p);
    return p;
}

void ate_project_ui_free(AteProjectUi *p) {
    if (!p) return;
    p->destroying = true;
    quick_scan_cancel(p);
    search_cancel(p, false);
    if (p->sb_store) {
        g_object_unref(p->sb_store);
        p->sb_store = NULL;
    }
    g_free(p->project);
    g_free(p->quick_selected);
    g_free(p);
}

GtkWidget *ate_project_ui_sidebar(AteProjectUi *p) {
    return p ? p->sidebar_revealer : NULL;
}

GtkWidget *ate_project_ui_search_panel(AteProjectUi *p) {
    return p ? p->search_revealer : NULL;
}

GtkWidget *ate_project_ui_quick_scrim(AteProjectUi *p) {
    return p ? p->quick_scrim : NULL;
}

GtkWidget *ate_project_ui_quick_open(AteProjectUi *p) {
    return p ? p->quick_revealer : NULL;
}

const char *ate_project_ui_project(const AteProjectUi *p) {
    return p ? p->project : NULL;
}

void ate_project_ui_set_project(AteProjectUi *p, const char *root) {
    if (!p || p->destroying) return;
    g_free(p->project);
    p->project = NULL;
    if (root && root[0]) {
        char *canon = g_canonicalize_filename(root, NULL);
        if (canon && g_file_test(canon, G_FILE_TEST_IS_DIR))
            p->project = g_strdup(canon);
        g_free(canon);
    }
    sidebar_show_project(p);
    quick_scan_cancel(p);
    if (p->quick_visible) {
        if (p->project) {
            p->quick_scan =
                ate_project_scan_new(p->project, ATE_PROJECT_MAX_FILES);
            p->quick_scan_done = p->quick_scan ? false : true;
        }
        quick_refresh(p);
        quick_schedule_scan(p);
    }
    if (p->search_revealer &&
        gtk_revealer_get_reveal_child(GTK_REVEALER(p->search_revealer))) {
        if (p->search_entry) {
            const char *q = gtk_entry_get_text(GTK_ENTRY(p->search_entry));
            if (q && q[0])
                search_restart_later(p);
            else
                search_abort_pending(p);
        }
    } else {
        search_abort_pending(p);
        if (p->search_entry)
            gtk_entry_set_text(GTK_ENTRY(p->search_entry), "");
        if (p->search_status)
            gtk_label_set_text(GTK_LABEL(p->search_status), "Type to search");
    }
}

bool ate_project_ui_sidebar_visible(const AteProjectUi *p) {
    return p && p->sidebar_revealer &&
           gtk_revealer_get_reveal_child(GTK_REVEALER(p->sidebar_revealer));
}

void ate_project_ui_set_sidebar_visible(AteProjectUi *p, bool visible) {
    if (!p || p->destroying || !p->sidebar_revealer) return;
    gtk_revealer_set_reveal_child(GTK_REVEALER(p->sidebar_revealer), visible);
}

bool ate_project_ui_quick_open_visible(const AteProjectUi *p) {
    return p && p->quick_visible;
}

void ate_project_ui_show_quick_open(AteProjectUi *p) {
    if (!p || p->destroying || !p->quick_revealer) return;
    p->quick_visible = true;
    gtk_widget_show(p->quick_scrim);
    gtk_widget_set_visible(p->quick_scrim, TRUE);
    gtk_revealer_set_reveal_child(GTK_REVEALER(p->quick_revealer), TRUE);
    if (p->project && !p->quick_scan) {
        p->quick_scan =
            ate_project_scan_new(p->project, ATE_PROJECT_MAX_FILES);
        p->quick_scan_done = p->quick_scan ? false : true;
    }
    quick_refresh(p);
    quick_schedule_scan(p);
    gtk_widget_grab_focus(p->quick_entry);
    gtk_editable_select_region(GTK_EDITABLE(p->quick_entry), 0, -1);
}

void ate_project_ui_hide_quick_open(AteProjectUi *p) {
    quick_hide_internal(p, true);
}

bool ate_project_ui_search_visible(const AteProjectUi *p) {
    return p && p->search_revealer &&
           gtk_revealer_get_reveal_child(GTK_REVEALER(p->search_revealer));
}

void ate_project_ui_show_search(AteProjectUi *p) {
    if (!p || p->destroying || !p->search_revealer) return;
    gtk_revealer_set_reveal_child(GTK_REVEALER(p->search_revealer), TRUE);
    if (p->search_entry) {
        const char *q = gtk_entry_get_text(GTK_ENTRY(p->search_entry));
        if (q && q[0]) {
            if (p->search && !ate_project_search_done(p->search) &&
                !p->search_idle) {
                p->search_idle = g_idle_add(search_step_cb, p);
            } else if (!p->search && !p->search_timeout) {
                search_restart_later(p);
            }
        }
    }
    if (!p->project && p->search_entry && p->search_status) {
        const char *q = gtk_entry_get_text(GTK_ENTRY(p->search_entry));
        if (!q || !q[0])
            gtk_label_set_text(GTK_LABEL(p->search_status), "No project folder");
    }
    gtk_widget_grab_focus(p->search_entry);
    gtk_editable_select_region(GTK_EDITABLE(p->search_entry), 0, -1);
}

void ate_project_ui_hide_search(AteProjectUi *p) {
    if (!p || p->destroying || !p->search_revealer) return;
    if (p->search_timeout) {
        g_source_remove(p->search_timeout);
        p->search_timeout = 0;
    }
    if (p->search_idle) {
        g_source_remove(p->search_idle);
        p->search_idle = 0;
    }
    gtk_revealer_set_reveal_child(GTK_REVEALER(p->search_revealer), FALSE);
}

void ate_project_ui_focus_search(AteProjectUi *p) {
    if (!p || p->destroying || !p->search_entry) return;
    gtk_widget_grab_focus(p->search_entry);
    gtk_editable_select_region(GTK_EDITABLE(p->search_entry), 0, -1);
}

void ate_project_ui_choose_folder(AteProjectUi *p) {
    if (!p || p->destroying) return;
    sb_open_chooser(p);
}

void ate_project_ui_reveal_active(AteProjectUi *p) {
    if (!p || p->destroying || !p->project || !p->sb_tree || !p->sb_store ||
        !p->active_path_fn)
        return;
    const char *ap = p->active_path_fn(p->user);
    if (!ap || !ap[0]) return;
    char *canon = g_canonicalize_filename(ap, NULL);
    if (!canon) return;
    size_t plen = strlen(p->project);
    bool inside = strncmp(canon, p->project, plen) == 0 &&
                  (p->project[plen - 1] == '/' || canon[plen] == '/');
    if (!inside) {
        g_free(canon);
        return;
    }
    const char *rest = canon + plen;
    while (*rest == '/') rest++;
    if (!*rest) {
        g_free(canon);
        return;
    }
    if (!p->sb_root_valid) sidebar_show_project(p);
    if (!p->sb_root_valid) {
        g_free(canon);
        return;
    }
    GtkTreeModel *model = GTK_TREE_MODEL(p->sb_store);
    GtkTreeIter cur = p->sb_root_iter;
    char *copy = g_strdup(rest);
    char *save = NULL;
    char *comp = strtok_r(copy, "/", &save);
    GtkTreePath *last = NULL;
    bool ok = comp != NULL;
    while (comp && *comp) {
        if (!ok) break;
        sb_ensure_loaded(p, &cur);
        GtkTreeIter child;
        bool found = false;
        if (gtk_tree_model_iter_children(model, &child, &cur)) {
            do {
                char *name = NULL;
                gtk_tree_model_get(model, &child, SB_COL_NAME, &name, -1);
                bool match = name && strcmp(name, comp) == 0;
                g_free(name);
                if (match) {
                    cur = child;
                    found = true;
                    break;
                }
            } while (gtk_tree_model_iter_next(model, &child));
        }
        if (!found) {
            ok = false;
            break;
        }
        GtkTreePath *tp = gtk_tree_model_get_path(model, &cur);
        if (tp) {
            gtk_tree_view_expand_to_path(GTK_TREE_VIEW(p->sb_tree), tp);
            if (last) gtk_tree_path_free(last);
            last = tp;
        }
        comp = strtok_r(NULL, "/", &save);
    }
    if (ok && last) {
        gtk_tree_view_expand_to_path(GTK_TREE_VIEW(p->sb_tree), last);
        gtk_tree_view_set_cursor(GTK_TREE_VIEW(p->sb_tree), last, NULL, FALSE);
        gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(p->sb_tree), last, NULL,
                                     FALSE, 0, 0);
    }
    if (last) gtk_tree_path_free(last);
    g_free(copy);
    g_free(canon);
}
