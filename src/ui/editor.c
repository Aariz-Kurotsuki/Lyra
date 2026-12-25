#include "ui/editor.h"

#include "core/extension.h"
#include "core/highlight.h"
#include "core/search.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ATE_SEL_SPANS 256

struct AteEditor {
    GtkWidget *scroll;
    GtkWidget *area;
    GtkWidget *vbar;
    GtkAdjustment *vadj;
    AteBuffer buf;
    const AteTheme *theme;
    PangoFontDescription *font_desc;
    PangoLayout *layout;
    char font_family[64];
    int font_size;
    int tab_width;
    bool auto_indent;
    bool show_line_numbers;
    bool relative_line_numbers;
    bool show_indent_guides;
    double char_w;
    double line_h;
    double top_pad;
    double scroll_x;
    size_t cur_line, cur_col;
    size_t anchor_line, anchor_col;
    bool has_sel;
    bool dragging;
    bool cursor_visible;
    guint blink_id;
    AteLang lang;
    int *hl_states;
    size_t hl_cap;
    size_t hl_valid_upto;
    void (*change_cb)(void *);
    void *change_data;
};

static void editor_redraw(AteEditor *ed) {
    if (ed && ed->area) gtk_widget_queue_draw(ed->area);
}

static void editor_notify(AteEditor *ed) {
    if (ed && ed->change_cb) ed->change_cb(ed->change_data);
}

static void editor_invalidate_hl(AteEditor *ed) {
    ed->hl_valid_upto = 0;
}

static bool parse_hex(const char *hex, double *r, double *g, double *b) {
    if (!hex || hex[0] != '#' || strlen(hex) < 7) return false;
    unsigned v = 0;
    for (int i = 1; i <= 6; i++) {
        char c = hex[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else return false;
        v = (v << 4) | d;
    }
    *r = ((v >> 16) & 0xFF) / 255.0;
    *g = ((v >> 8) & 0xFF) / 255.0;
    *b = (v & 0xFF) / 255.0;
    return true;
}

static void set_color(cairo_t *cr, const char *hex) {
    double r = 0.8, g = 0.8, b = 0.8;
    parse_hex(hex, &r, &g, &b);
    cairo_set_source_rgb(cr, r, g, b);
}

static void set_color_alpha(cairo_t *cr, const char *hex, double alpha) {
    double r = 0.8, g = 0.8, b = 0.8;
    parse_hex(hex, &r, &g, &b);
    cairo_set_source_rgba(cr, r, g, b, alpha);
}

/* Leading whitespace width in display columns; tabs advance to the next
 * indent stop. */
static size_t leading_indent_cols(const char *s, size_t len, int tab_width) {
    size_t col = 0;
    int tw = tab_width > 0 ? tab_width : 4;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == ' ') {
            col++;
        } else if (s[i] == '\t') {
            col = (col / (size_t)tw + 1) * (size_t)tw;
        } else {
            break;
        }
    }
    return col;
}

static void update_scroll(AteEditor *ed) {
    if (!ed || !ed->area || !ed->vadj) return;
    int h = gtk_widget_get_allocated_height(ed->area);
    if (h <= 1) h = 300;
    double content_h = ed->top_pad * 2.0 + (double)ed->buf.count * ed->line_h;
    double val = gtk_adjustment_get_value(ed->vadj);
    double max = content_h > (double)h ? content_h - (double)h : 0.0;
    if (val > max) val = max;
    if (val < 0) val = 0;
    gtk_adjustment_configure(ed->vadj, val, 0, content_h, ed->line_h,
                             ed->line_h * 3.0 > (double)h - ed->line_h
                                 ? (double)h - ed->line_h
                                 : ed->line_h * 3.0,
                             (double)h);
    /* configure() clamps and preserves value when within range */
    if (fabs(gtk_adjustment_get_value(ed->vadj) - val) > 0.5)
        gtk_adjustment_set_value(ed->vadj, val);
    if (ed->vbar)
        gtk_widget_set_visible(ed->vbar, content_h > (double)h + 0.5);
}

static void update_font(AteEditor *ed) {
    if (!ed || !ed->layout || !ed->area) return;
    if (!ed->font_desc) ed->font_desc = pango_font_description_new();
    pango_font_description_set_family(ed->font_desc, ed->font_family);
    pango_font_description_set_size(ed->font_desc, ed->font_size * PANGO_SCALE);
    pango_layout_set_font_description(ed->layout, ed->font_desc);
    PangoContext *ctx = gtk_widget_get_pango_context(ed->area);
    PangoFontMetrics *metrics =
        pango_context_get_metrics(ctx, ed->font_desc, NULL);
    if (metrics) {
        double w = (double)pango_font_metrics_get_approximate_digit_width(metrics) /
                   PANGO_SCALE;
        ed->char_w = w > 1.0 ? w : 8.0;
        pango_font_metrics_unref(metrics);
    } else {
        ed->char_w = 8.0;
    }
    pango_layout_set_text(ed->layout, "Ag", -1);
    PangoRectangle ext;
    pango_layout_get_pixel_extents(ed->layout, NULL, &ext);
    ed->line_h = (double)ext.height + 6.0;
    if (ed->line_h < 14.0) ed->line_h = 18.0;
    ed->top_pad = 6.0;
    update_scroll(ed);
    editor_redraw(ed);
}

static void set_layout_line(AteEditor *ed, size_t line) {
    if (!ed || ed->buf.count == 0) return;
    if (line >= ed->buf.count) line = ed->buf.count - 1;
    const AteLine *l = &ed->buf.lines[line];
    pango_layout_set_text(ed->layout, l->data ? l->data : "", (int)l->len);
}

static double line_width(AteEditor *ed, size_t line) {
    set_layout_line(ed, line);
    PangoRectangle ext;
    pango_layout_get_pixel_extents(ed->layout, NULL, &ext);
    return (double)ext.width;
}

static void col_x(AteEditor *ed, size_t line, size_t col, double *x,
                  double *w) {
    set_layout_line(ed, line);
    if (ed->buf.count == 0) {
        *x = 0;
        *w = 0;
        return;
    }
    const AteLine *l = &ed->buf.lines[line];
    if (col > l->len) col = l->len;
    PangoRectangle rect;
    pango_layout_index_to_pos(ed->layout, (int)col, &rect);
    *x = (double)rect.x / PANGO_SCALE;
    *w = (double)rect.width / PANGO_SCALE;
}

static double gutter_width(const AteEditor *ed) {
    if (!ed->show_line_numbers) return 0.0;
    size_t digits = 1;
    size_t n = ed->buf.count > 0 ? ed->buf.count : 1;
    while (n >= 10) {
        digits++;
        n /= 10;
    }
    return (double)digits * ed->char_w + 22.0;
}

static void ensure_hl_states(AteEditor *ed, size_t upto) {
    if (!ed || ed->buf.count == 0) return;
    if (upto >= ed->buf.count) upto = ed->buf.count - 1;
    if (upto < ed->hl_valid_upto) return;
    if (upto >= ed->hl_cap) {
        size_t ncap = ed->hl_cap ? ed->hl_cap : 64;
        while (ncap <= upto) ncap *= 2;
        int *p = realloc(ed->hl_states, ncap * sizeof *p);
        if (!p) return;
        ed->hl_states = p;
        ed->hl_cap = ncap;
    }
    for (size_t i = ed->hl_valid_upto; i <= upto && i < ed->buf.count; i++) {
        int state = i > 0 ? ed->hl_states[i - 1] : 0;
        const AteLine *l = &ed->buf.lines[i];
        ate_highlight_line(ed->lang, l->data ? l->data : "", l->len, NULL, 0,
                           &state);
        ed->hl_states[i] = state;
    }
    ed->hl_valid_upto = upto + 1;
}

static PangoAttrList *line_attrs(AteEditor *ed, size_t line) {
    if (!ed || ed->lang == ATE_LANG_PLAIN || line >= ed->buf.count) return NULL;
    ensure_hl_states(ed, line);
    if (line >= ed->hl_valid_upto) return NULL;
    int state = line > 0 ? ed->hl_states[line - 1] : 0;
    const AteLine *l = &ed->buf.lines[line];
    AteSpan spans[ATE_SEL_SPANS];
    size_t n = ate_highlight_line(ed->lang, l->data ? l->data : "", l->len,
                                  spans, ATE_SEL_SPANS, &state);
    if (n == 0) return NULL;
    PangoAttrList *attrs = pango_attr_list_new();
    for (size_t i = 0; i < n; i++) {
        const char *hex = ed->theme->tok[spans[i].kind];
        double r, g, b;
        if (!hex || !parse_hex(hex, &r, &g, &b)) continue;
        PangoAttribute *a = pango_attr_foreground_new(
            (guint16)(r * 65535.0), (guint16)(g * 65535.0),
            (guint16)(b * 65535.0));
        a->start_index = (guint)spans[i].start;
        a->end_index = (guint)spans[i].end;
        pango_attr_list_insert(attrs, a);
    }
    return attrs;
}

static bool selection_range(const AteEditor *ed, size_t *sl, size_t *sc,
                            size_t *el, size_t *ec) {
    if (!ed->has_sel) return false;
    if (ed->cur_line < ed->anchor_line ||
        (ed->cur_line == ed->anchor_line && ed->cur_col < ed->anchor_col)) {
        *sl = ed->cur_line;
        *sc = ed->cur_col;
        *el = ed->anchor_line;
        *ec = ed->anchor_col;
    } else {
        *sl = ed->anchor_line;
        *sc = ed->anchor_col;
        *el = ed->cur_line;
        *ec = ed->cur_col;
    }
    return true;
}

static void clamp_pos(const AteEditor *ed, size_t *line, size_t *col) {
    if (ed->buf.count == 0) {
        *line = 0;
        *col = 0;
        return;
    }
    if (*line >= ed->buf.count) *line = ed->buf.count - 1;
    size_t len = ed->buf.lines[*line].len;
    if (*col > len) *col = len;
    if (*col > 0 && *col < len) {
        const char *s = ed->buf.lines[*line].data;
        while (*col > 0 && ((unsigned char)s[*col] & 0xC0) == 0x80) (*col)--;
    }
}

static void cursor_reset_blink(AteEditor *ed) {
    ed->cursor_visible = true;
    if (ed->blink_id) {
        g_source_remove(ed->blink_id);
        ed->blink_id = 0;
    }
    /* timer installed lazily in new() */
}

static gboolean blink_cb(gpointer data) {
    AteEditor *ed = data;
    if (gtk_widget_has_focus(ed->area)) {
        ed->cursor_visible = !ed->cursor_visible;
        editor_redraw(ed);
    } else {
        ed->cursor_visible = true;
    }
    return G_SOURCE_CONTINUE;
}

static void ensure_cursor_visible(AteEditor *ed) {
    if (!ed || !ed->area) return;
    int w = gtk_widget_get_allocated_width(ed->area);
    int h = gtk_widget_get_allocated_height(ed->area);
    if (w <= 1 || h <= 1) return;
    double gw = gutter_width(ed);
    double x, cw;
    col_x(ed, ed->cur_line, ed->cur_col, &x, &cw);
    double pad = 8.0;
    double vis_x = x - ed->scroll_x;
    double avail = (double)w - gw - pad * 2.0;
    if (avail < 40.0) avail = 40.0;
    if (vis_x > avail) ed->scroll_x = x - avail;
    if (vis_x < 0) ed->scroll_x = x;
    if (ed->scroll_x < 0) ed->scroll_x = 0;
    double scroll_y = gtk_adjustment_get_value(ed->vadj);
    double line_y = (double)ed->cur_line * ed->line_h + ed->top_pad;
    if (line_y < scroll_y) scroll_y = line_y;
    if (line_y + ed->line_h > scroll_y + (double)h)
        scroll_y = line_y + ed->line_h - (double)h;
    if (scroll_y < 0) scroll_y = 0;
    gtk_adjustment_set_value(ed->vadj, scroll_y);
}

static void set_cursor_internal(AteEditor *ed, size_t line, size_t col,
                                bool keep_selection) {
    clamp_pos(ed, &line, &col);
    ed->cur_line = line;
    ed->cur_col = col;
    if (!keep_selection) ed->has_sel = false;
    cursor_reset_blink(ed);
    ensure_cursor_visible(ed);
    update_scroll(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

static void editor_set_cursor(AteEditor *ed, size_t line, size_t col,
                              bool extend_selection) {
    if (extend_selection) {
        if (!ed->has_sel) {
            ed->anchor_line = ed->cur_line;
            ed->anchor_col = ed->cur_col;
            ed->has_sel = true;
        }
    } else {
        ed->has_sel = false;
    }
    set_cursor_internal(ed, line, col, true);
    if (!extend_selection) ed->has_sel = false;
    else if (ed->anchor_line == ed->cur_line && ed->anchor_col == ed->cur_col)
        ed->has_sel = false;
}

static char *normalize_text(const char *text, size_t len, size_t *out_len) {
    *out_len = 0;
    if (!text) return strdup("");
    bool has_cr = memchr(text, '\r', len) != NULL;
    if (!has_cr) {
        char *p = malloc(len + 1);
        if (!p) return NULL;
        memcpy(p, text, len);
        p[len] = '\0';
        *out_len = len;
        return p;
    }
    char *p = malloc(len + 1);
    if (!p) return NULL;
    size_t pos = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\r' && i + 1 < len && text[i + 1] == '\n') continue;
        p[pos++] = text[i];
    }
    p[pos] = '\0';
    *out_len = pos;
    return p;
}

static void replace_range_cursor(AteEditor *ed, size_t sl, size_t sc,
                                 size_t el, size_t ec, const char *text,
                                 size_t len, size_t after_line,
                                 size_t after_col) {
    if (!ed) return;
    size_t nlen = 0;
    char *norm = normalize_text(text, len, &nlen);
    if (!norm) return;
    if (ed->buf.count == 0) {
        free(norm);
        return;
    }
    if (ate_utf8_valid(norm, nlen) == false) {
        free(norm);
        return;
    }
    if (after_line == (size_t)-1) {
        /* Compute cursor after inserted text automatically. */
        after_line = sl;
        after_col = sc;
        for (size_t i = 0; i < nlen; i++) {
            if (norm[i] == '\n') {
                after_line++;
                after_col = 0;
            } else {
                after_col++;
            }
        }
    }
    ate_buffer_replace(&ed->buf, sl, sc, el, ec, norm, nlen);
    free(norm);
    ed->has_sel = false;
    editor_invalidate_hl(ed);
    set_cursor_internal(ed, after_line, after_col, false);
    update_scroll(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

static void delete_selection_or(AteEditor *ed) {
    size_t sl, sc, el, ec;
    if (selection_range(ed, &sl, &sc, &el, &ec)) {
        replace_range_cursor(ed, sl, sc, el, ec, "", 0, sl, sc);
        return;
    }
}

bool ate_editor_insert_text(AteEditor *ed, const char *text, size_t len) {
    if (!ed || (!text && len > 0)) return false;
    size_t sl = ed->cur_line, sc = ed->cur_col, el = sl, ec = sc;
    if (ed->has_sel) selection_range(ed, &sl, &sc, &el, &ec);
    replace_range_cursor(ed, sl, sc, el, ec, text, len, (size_t)-1, 0);
    return true;
}

static void collapse_selection(AteEditor *ed, bool to_start) {
    size_t sl, sc, el, ec;
    if (!selection_range(ed, &sl, &sc, &el, &ec)) return;
    ed->has_sel = false;
    set_cursor_internal(ed, to_start ? sl : el, to_start ? sc : ec, false);
}

static void move_vertical(AteEditor *ed, long delta, bool extend) {
    size_t target = ed->cur_line;
    if (delta < 0) {
        size_t d = (size_t)(-delta);
        target = target > d ? target - d : 0;
    } else {
        target += (size_t)delta;
        if (ed->buf.count && target >= ed->buf.count)
            target = ed->buf.count - 1;
    }
    size_t col = ed->cur_col;
    if (target < ed->buf.count && col > ed->buf.lines[target].len)
        col = ed->buf.lines[target].len;
    clamp_pos(ed, &target, &col);
    editor_set_cursor(ed, target, col, extend);
}

static void handle_enter(AteEditor *ed) {
    size_t sl = ed->cur_line, sc = ed->cur_col, el = sl, ec = sc;
    if (ed->has_sel) selection_range(ed, &sl, &sc, &el, &ec);
    char *ins = NULL;
    size_t inslen = 0;
    if (ed->auto_indent && sl < ed->buf.count) {
        const AteLine *l = &ed->buf.lines[sl];
        size_t indent = 0;
        while (indent < sc && indent < l->len &&
               (l->data[indent] == ' ' || l->data[indent] == '\t'))
            indent++;
        size_t extra = 0;
        size_t k = sc;
        while (k > 0 && (l->data[k - 1] == ' ' || l->data[k - 1] == '\t')) k--;
        if (k > 0 && (l->data[k - 1] == '{' || l->data[k - 1] == '[' ||
                      l->data[k - 1] == ':') &&
            !(sl == el && sc >= k && sl != el))
            extra = (size_t)ed->tab_width;
        inslen = 1 + indent + extra;
        ins = malloc(inslen + 1);
        if (ins) {
            ins[0] = '\n';
            memset(ins + 1, ' ', indent + extra);
            ins[inslen] = '\0';
        }
    }
    if (!ins) {
        ins = strdup("\n");
        inslen = 1;
    }
    replace_range_cursor(ed, sl, sc, el, ec, ins ? ins : "\n",
                         ins ? inslen : 1, (size_t)-1, 0);
    free(ins);
}

static void handle_backspace(AteEditor *ed) {
    size_t sl, sc, el, ec;
    if (selection_range(ed, &sl, &sc, &el, &ec)) {
        replace_range_cursor(ed, sl, sc, el, ec, "", 0, sl, sc);
        return;
    }
    if (ed->cur_line >= ed->buf.count) return;
    size_t line = ed->cur_line, col = ed->cur_col;
    if (col > 0) {
        const char *s = ed->buf.lines[line].data;
        size_t prev = ate_utf8_prev(s, col);
        replace_range_cursor(ed, line, prev, line, col, "", 0, line, prev);
    } else if (line > 0) {
        size_t plen = ed->buf.lines[line - 1].len;
        replace_range_cursor(ed, line - 1, plen, line, 0, "", 0, line - 1, plen);
    }
}

static void handle_delete(AteEditor *ed) {
    size_t sl, sc, el, ec;
    if (selection_range(ed, &sl, &sc, &el, &ec)) {
        replace_range_cursor(ed, sl, sc, el, ec, "", 0, sl, sc);
        return;
    }
    if (ed->cur_line >= ed->buf.count) return;
    size_t line = ed->cur_line, col = ed->cur_col;
    size_t len = ed->buf.lines[line].len;
    if (col < len) {
        size_t next = ate_utf8_next(ed->buf.lines[line].data, len, col);
        replace_range_cursor(ed, line, col, line, next, "", 0, line, col);
    } else if (line + 1 < ed->buf.count) {
        replace_range_cursor(ed, line, col, line + 1, 0, "", 0, line, col);
    }
}

static void insert_tab_spaces(AteEditor *ed) {
    int tw = ed->tab_width > 0 ? ed->tab_width : 4;
    size_t spaces = (size_t)(tw - (int)(ed->cur_col % (size_t)tw));
    if (spaces == 0) spaces = (size_t)tw;
    char buf[16];
    if (spaces > sizeof buf) spaces = sizeof buf;
    memset(buf, ' ', spaces);
    ate_editor_insert_text(ed, buf, spaces);
}

static void indent_lines(AteEditor *ed, bool outdent) {
    if (!ed) return;
    size_t start = ed->cur_line, end = ed->cur_line;
    size_t sl, sc, el, ec;
    if (selection_range(ed, &sl, &sc, &el, &ec)) {
        start = sl;
        end = el;
    }
    if (start >= ed->buf.count) return;
    if (end >= ed->buf.count) end = ed->buf.count - 1;
    int tw = ed->tab_width > 0 ? ed->tab_width : 4;
    char spaces[16];
    if (tw > (int)sizeof spaces) tw = (int)sizeof spaces;
    memset(spaces, ' ', (size_t)tw);
    if (!outdent) {
        for (size_t line = end + 1; line-- > start;) {
            ate_buffer_replace(&ed->buf, line, 0, line, 0, spaces, (size_t)tw);
        }
    } else {
        for (size_t line = end + 1; line-- > start;) {
            const AteLine *l = &ed->buf.lines[line];
            size_t n = 0;
            while (n < l->len && n < (size_t)tw && l->data[n] == ' ') n++;
            if (n == 0 && l->len > 0 && l->data[0] == '\t') n = 1;
            if (n > 0)
                ate_buffer_replace(&ed->buf, line, 0, line, n, "", 0);
        }
    }
    ed->has_sel = false;
    editor_invalidate_hl(ed);
    if (ed->cur_line < start) ed->cur_line = start;
    if (ed->cur_line > end) ed->cur_line = end;
    clamp_pos(ed, &ed->cur_line, &ed->cur_col);
    ensure_cursor_visible(ed);
    update_scroll(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

void ate_editor_indent(AteEditor *ed, bool outdent) {
    indent_lines(ed, outdent);
}

static bool editor_pos_to_index(AteEditor *ed, double x, double y,
                                size_t *line, size_t *col) {
    if (!ed || ed->buf.count == 0) return false;
    double gw = gutter_width(ed);
    double scroll_y = gtk_adjustment_get_value(ed->vadj);
    double cy = y + scroll_y - ed->top_pad;
    long l = (long)floor(cy / ed->line_h);
    if (l < 0) l = 0;
    if ((size_t)l >= ed->buf.count) l = (long)ed->buf.count - 1;
    *line = (size_t)l;
    set_layout_line(ed, *line);
    double cx = x + ed->scroll_x - gw - 8.0;
    double w = line_width(ed, *line);
    const AteLine *ln = &ed->buf.lines[*line];
    if (cx <= 0 || w <= 0) {
        *col = 0;
        return true;
    }
    if (cx >= w) {
        *col = ln->len;
        return true;
    }
    int idx = 0, trailing = 0;
    pango_layout_xy_to_index(ed->layout, (int)(cx * PANGO_SCALE),
                             (int)(ed->line_h * 0.5 * PANGO_SCALE), &idx,
                             &trailing);
    if (idx < 0) idx = 0;
    if ((size_t)idx > ln->len) idx = (int)ln->len;
    size_t c = (size_t)idx;
    if (trailing && c < ln->len) c = ate_utf8_next(ln->data, ln->len, c);
    *col = c;
    return true;
}

static void select_word_at(AteEditor *ed, size_t line, size_t col) {
    if (line >= ed->buf.count) return;
    const AteLine *l = &ed->buf.lines[line];
    if (l->len == 0) return;
    if (col >= l->len) col = ate_utf8_prev(l->data, l->len);
    const char *s = l->data;
    size_t start = col, end = col;
    if (s[col] == ' ' || s[col] == '\t') {
        while (start > 0 && (s[start - 1] == ' ' || s[start - 1] == '\t'))
            start--;
        while (end < l->len && (s[end] == ' ' || s[end] == '\t')) end++;
    } else {
        while (start > 0) {
            size_t p = ate_utf8_prev(s, start);
            unsigned char c = (unsigned char)s[p];
            if (c == ' ' || c == '\t' || c == '\n') break;
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_')) {
                start = p;
                break;
            }
            start = p;
        }
        while (end < l->len) {
            unsigned char c = (unsigned char)s[end];
            bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
            if (!word) break;
            end = ate_utf8_next(s, l->len, end);
        }
        /* Include punctuation symbol under the cursor. */
        if (start == end) {
            end = ate_utf8_next(s, l->len, end);
        }
    }
    ed->anchor_line = line;
    ed->anchor_col = start;
    ed->cur_line = line;
    ed->cur_col = end;
    ed->has_sel = end > start;
    cursor_reset_blink(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

static gboolean on_button_press(GtkWidget *w, GdkEventButton *ev,
                                gpointer data) {
    (void)w;
    AteEditor *ed = data;
    gtk_widget_grab_focus(ed->area);
    if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1) {
        size_t line, col;
        if (editor_pos_to_index(ed, ev->x, ev->y, &line, &col))
            select_word_at(ed, line, col);
        return TRUE;
    }
    if (ev->type == GDK_3BUTTON_PRESS && ev->button == 1) {
        size_t line, col;
        if (editor_pos_to_index(ed, ev->x, ev->y, &line, &col)) {
            ed->anchor_line = line;
            ed->anchor_col = 0;
            ed->cur_line = line;
            ed->cur_col = ed->buf.lines[line].len;
            ed->has_sel = ed->cur_col > 0;
            editor_redraw(ed);
            editor_notify(ed);
        }
        return TRUE;
    }
    if (ev->button == 1) {
        size_t line, col;
        if (editor_pos_to_index(ed, ev->x, ev->y, &line, &col)) {
            set_cursor_internal(ed, line, col, false);
            ed->anchor_line = ed->cur_line;
            ed->anchor_col = ed->cur_col;
            ed->dragging = true;
        }
        return TRUE;
    }
    if (ev->button == 2) {
        GtkClipboard *clip =
            gtk_clipboard_get_for_display(gdk_display_get_default(),
                                          GDK_SELECTION_PRIMARY);
        if (clip) {
            char *text = gtk_clipboard_wait_for_text(clip);
            if (text) {
                size_t line, col;
                if (editor_pos_to_index(ed, ev->x, ev->y, &line, &col))
                    set_cursor_internal(ed, line, col, false);
                ate_editor_insert_text(ed, text, strlen(text));
                g_free(text);
            }
        }
        return TRUE;
    }
    return FALSE;
}

static gboolean on_button_release(GtkWidget *w, GdkEventButton *ev,
                                  gpointer data) {
    (void)w;
    (void)ev;
    AteEditor *ed = data;
    ed->dragging = false;
    return FALSE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *ev, gpointer data) {
    (void)w;
    AteEditor *ed = data;
    if (!ed->dragging) return FALSE;
    size_t line, col;
    if (editor_pos_to_index(ed, ev->x, ev->y, &line, &col)) {
        ed->cur_line = line;
        ed->cur_col = col;
        clamp_pos(ed, &ed->cur_line, &ed->cur_col);
        ed->has_sel = !(ed->cur_line == ed->anchor_line &&
                        ed->cur_col == ed->anchor_col);
        ed->cursor_visible = true;
        editor_redraw(ed);
        editor_notify(ed);
    }
    return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *ev, gpointer data) {
    (void)w;
    AteEditor *ed = data;
    double dx = 0, dy = 0;
    if (ev->direction == GDK_SCROLL_UP) dy = -3;
    else if (ev->direction == GDK_SCROLL_DOWN) dy = 3;
    else if (ev->direction == GDK_SCROLL_LEFT) dx = -3;
    else if (ev->direction == GDK_SCROLL_RIGHT) dx = 3;
    else if (ev->direction == GDK_SCROLL_SMOOTH) {
        gdk_event_get_scroll_deltas((GdkEvent *)ev, &dx, &dy);
    }
    bool shift = (ev->state & GDK_SHIFT_MASK) != 0;
    if (shift && dx == 0) {
        dx = dy;
        dy = 0;
    }
    if (dy != 0) {
        double val = gtk_adjustment_get_value(ed->vadj) + dy * ed->line_h;
        double max = gtk_adjustment_get_upper(ed->vadj) -
                     gtk_adjustment_get_page_size(ed->vadj);
        if (val < 0) val = 0;
        if (val > max) val = max;
        gtk_adjustment_set_value(ed->vadj, val);
    }
    if (dx != 0) {
        ed->scroll_x += dx * ed->char_w * 3.0;
        if (ed->scroll_x < 0) ed->scroll_x = 0;
        editor_redraw(ed);
    }
    return TRUE;
}

static gboolean on_vadj_changed(GtkAdjustment *adj, gpointer data) {
    (void)adj;
    AteEditor *ed = data;
    editor_redraw(ed);
    return FALSE;
}

static void on_size_allocate(GtkWidget *w, GdkRectangle *alloc, gpointer data) {
    (void)w;
    (void)alloc;
    AteEditor *ed = data;
    update_scroll(ed);
}

static void draw_indent_guides(AteEditor *ed, cairo_t *cr, int width,
                                int height, double gw, double gap,
                                double scroll_y, double scroll_x, size_t first,
                                size_t last) {
    if (!ed->show_indent_guides) return;
    const AteExtension *ext = ate_lang_extension(ed->lang);
    if (ext && !ext->indent_guides) return;
    int iw = (ext && ext->indent_width > 0) ? ext->indent_width
                                            : ed->tab_width;
    if (iw < 1) iw = 4;
    if (iw > 12) iw = 12;
    double bw = ed->char_w * 0.32;
    if (bw < 2.0) bw = 2.0;
    if (bw > 4.0) bw = 4.0;
    const char *color = (ext && ext->indent_guide_color)
                            ? ext->indent_guide_color
                            : NULL;
    cairo_save(cr);
    cairo_rectangle(cr, gw, 0, width - gw, height);
    cairo_clip(cr);
    if (color)
        set_color_alpha(cr, color, 0.9);
    else
        set_color_alpha(cr, ed->theme->dim, 0.30);
    double origin = gw + gap - scroll_x;
    for (size_t i = first; i <= last && i < ed->buf.count; i++) {
        const AteLine *l = &ed->buf.lines[i];
        if (!l->data || l->len == 0) continue;
        size_t cols = leading_indent_cols(l->data, l->len, ed->tab_width);
        if (cols == 0) continue;
        double y = ed->top_pad + (double)i * ed->line_h - scroll_y;
        if (y + ed->line_h < 0 || y > height) continue;
        cairo_new_path(cr);
        for (size_t k = 0; k < cols; k += (size_t)iw) {
            double x = origin + (double)k * ed->char_w;
            if (x + bw < gw) continue;
            if (x > width) break;
            cairo_rectangle(cr, x, y + 3.0, bw, ed->line_h - 6.0);
        }
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer data) {
    AteEditor *ed = data;
    int width = gtk_widget_get_allocated_width(w);
    int height = gtk_widget_get_allocated_height(w);
    if (width <= 0 || height <= 0) return FALSE;
    const AteTheme *th = ed->theme;
    set_color(cr, th->bg);
    cairo_paint(cr);

    double gw = gutter_width(ed);
    double gap = 8.0;
    double scroll_y = gtk_adjustment_get_value(ed->vadj);
    double scroll_x = ed->scroll_x;

    /* Current line tint. */
    if (ed->cur_line < ed->buf.count) {
        double y = ed->top_pad + (double)ed->cur_line * ed->line_h - scroll_y;
        if (y + ed->line_h > 0 && y < height) {
            set_color(cr, th->cur_line);
            cairo_rectangle(cr, 0, y, width, ed->line_h);
            cairo_fill(cr);
        }
    }
    if (gw > 0) {
        set_color(cr, th->gutter_bg);
        cairo_rectangle(cr, 0, 0, gw, height);
        cairo_fill(cr);
        set_color(cr, th->border);
        cairo_rectangle(cr, gw - 1, 0, 1, height);
        cairo_fill(cr);
    }

    size_t sl = 0, sc = 0, el = 0, ec = 0;
    bool has_sel = selection_range(ed, &sl, &sc, &el, &ec);

    size_t first = scroll_y > 0 ? (size_t)(scroll_y / ed->line_h) : 0;
    if (first >= ed->buf.count) first = ed->buf.count ? ed->buf.count - 1 : 0;
    size_t visible = (size_t)(height / ed->line_h) + 2;
    size_t last = first + visible;
    if (last >= ed->buf.count) last = ed->buf.count ? ed->buf.count - 1 : 0;
    if (ed->buf.count == 0) return TRUE;
    ensure_hl_states(ed, last);

    draw_indent_guides(ed, cr, width, height, gw, gap, scroll_y, scroll_x,
                       first, last);

    /* Selection backgrounds. */
    if (has_sel) {
        cairo_save(cr);
        cairo_rectangle(cr, gw, 0, width - gw, height);
        cairo_clip(cr);
        for (size_t i = first; i <= last && i <= el; i++) {
            if (i < sl) continue;
            size_t line_len = ed->buf.lines[i].len;
            size_t a = i == sl ? sc : 0;
            size_t b = i == el ? ec : line_len;
            if (i < el && b < line_len) b = line_len;
            if (i < el && line_len == 0 && a == 0) {
                /* show selected empty line */
            }
            double y = ed->top_pad + (double)i * ed->line_h - scroll_y;
            double x1 = 0, x2 = 0;
            double w1 = 0, w2 = 0;
            col_x(ed, i, a, &x1, &w1);
            col_x(ed, i, b, &x2, &w2);
            double origin = gw + gap - scroll_x;
            double rx1 = origin + x1;
            double rx2 = origin + x2;
            bool full_tail = (i < el && b == line_len);
            if (full_tail) rx2 = (double)width - 6.0;
            if (rx2 < rx1) rx2 = rx1;
            if (rx2 - rx1 < 2.0 && b > a)
                rx2 = rx1 + ed->char_w;
            if (rx2 - rx1 < 2.0 && i < el)
                rx2 = (double)width - 6.0;
            if (rx2 > rx1) {
                set_color(cr, th->sel);
                cairo_rectangle(cr, rx1, y, rx2 - rx1, ed->line_h);
                cairo_fill(cr);
            }
        }
        cairo_restore(cr);
    }

    for (size_t i = first; i <= last; i++) {
        double y = ed->top_pad + (double)i * ed->line_h - scroll_y;
        const AteLine *l = &ed->buf.lines[i];
        set_layout_line(ed, i);
        PangoAttrList *attrs = line_attrs(ed, i);
        if (attrs) pango_layout_set_attributes(ed->layout, attrs);
        else pango_layout_set_attributes(ed->layout, NULL);
        if (l->len == 0) {
            set_color(cr, th->fg);
        } else {
            /* Pango uses the current source color for un-attributed text. */
            set_color(cr, th->fg);
        }
        cairo_save(cr);
        cairo_rectangle(cr, gw, 0, width - gw, height);
        cairo_clip(cr);
        cairo_move_to(cr, gw + gap - scroll_x, y);
        pango_cairo_show_layout(cr, ed->layout);
        cairo_restore(cr);
        if (attrs) {
            pango_attr_list_unref(attrs);
            pango_layout_set_attributes(ed->layout, NULL);
        }

        if (gw > 0) {
            char num[32];
            if (ed->relative_line_numbers && i != ed->cur_line) {
                size_t dist = i > ed->cur_line ? i - ed->cur_line
                                               : ed->cur_line - i;
                snprintf(num, sizeof num, "%zu", dist);
            } else {
                snprintf(num, sizeof num, "%zu", i + 1);
            }
            pango_layout_set_text(ed->layout, num, -1);
            pango_layout_set_attributes(ed->layout, NULL);
            PangoRectangle ext;
            pango_layout_get_pixel_extents(ed->layout, NULL, &ext);
            double nx = gw - 10.0 - (double)ext.width;
            if (i == ed->cur_line)
                set_color(cr, th->cursor);
            else
                set_color(cr, th->dim);
            cairo_move_to(cr, nx, y);
            pango_cairo_show_layout(cr, ed->layout);
        }
    }

    /* Cursor. */
    if (ed->cursor_visible && gtk_widget_has_focus(ed->area) &&
        ed->cur_line < ed->buf.count) {
        double y = ed->top_pad + (double)ed->cur_line * ed->line_h - scroll_y;
        double x, cw;
        col_x(ed, ed->cur_line, ed->cur_col, &x, &cw);
        double cx = gw + gap + x - scroll_x;
        if (cx < gw) cx = gw;
        set_color(cr, th->cursor);
        cairo_rectangle(cr, cx, y + 2.0, 2.0, ed->line_h - 4.0);
        cairo_fill(cr);
    }
    return TRUE;
}

static void clipboard_paste_cb(GtkClipboard *clip, const gchar *text,
                               gpointer data) {
    (void)clip;
    AteEditor *ed = data;
    if (text && ed) ate_editor_insert_text(ed, text, strlen(text));
}

void ate_editor_copy(AteEditor *ed) {
    if (!ed) return;
    size_t sl, sc, el, ec;
    if (!selection_range(ed, &sl, &sc, &el, &ec)) return;
    size_t len = 0;
    char *txt = ate_buffer_get_text(&ed->buf, sl, sc, el, ec, &len);
    if (!txt) return;
    GtkClipboard *clip =
        gtk_clipboard_get_for_display(gdk_display_get_default(),
                                      GDK_SELECTION_CLIPBOARD);
    if (clip) gtk_clipboard_set_text(clip, txt, (int)len);
    free(txt);
}

void ate_editor_cut(AteEditor *ed) {
    if (!ed) return;
    ate_editor_copy(ed);
    delete_selection_or(ed);
}

void ate_editor_paste(AteEditor *ed) {
    if (!ed) return;
    GtkClipboard *clip =
        gtk_clipboard_get_for_display(gdk_display_get_default(),
                                      GDK_SELECTION_CLIPBOARD);
    if (clip)
        gtk_clipboard_request_text(clip, clipboard_paste_cb, ed);
}

bool ate_editor_selection_text(AteEditor *ed, char **out, size_t *len) {
    if (!ed || !out) return false;
    size_t sl, sc, el, ec;
    if (!selection_range(ed, &sl, &sc, &el, &ec)) return false;
    size_t n = 0;
    char *txt = ate_buffer_get_text(&ed->buf, sl, sc, el, ec, &n);
    if (!txt) return false;
    *out = txt;
    if (len) *len = n;
    return true;
}

void ate_editor_select_all(AteEditor *ed) {
    if (!ed || ed->buf.count == 0) return;
    ed->anchor_line = 0;
    ed->anchor_col = 0;
    ed->cur_line = ed->buf.count - 1;
    ed->cur_col = ed->buf.lines[ed->cur_line].len;
    ed->has_sel = true;
    editor_redraw(ed);
    editor_notify(ed);
}

void ate_editor_undo(AteEditor *ed) {
    if (!ed) return;
    size_t line = 0, col = 0;
    if (ate_buffer_undo(&ed->buf, &line, &col)) {
        ed->has_sel = false;
        editor_invalidate_hl(ed);
        set_cursor_internal(ed, line, col, false);
        update_scroll(ed);
        editor_redraw(ed);
        editor_notify(ed);
    }
}

void ate_editor_redo(AteEditor *ed) {
    if (!ed) return;
    size_t line = 0, col = 0;
    if (ate_buffer_redo(&ed->buf, &line, &col)) {
        ed->has_sel = false;
        editor_invalidate_hl(ed);
        set_cursor_internal(ed, line, col, false);
        update_scroll(ed);
        editor_redraw(ed);
        editor_notify(ed);
    }
}

void ate_editor_goto_line(AteEditor *ed, size_t line1) {
    if (!ed || ed->buf.count == 0) return;
    size_t line = line1 > 0 ? line1 - 1 : 0;
    if (line >= ed->buf.count) line = ed->buf.count - 1;
    ed->has_sel = false;
    set_cursor_internal(ed, line, 0, false);
}

void ate_editor_goto_position(AteEditor *ed, size_t line1, size_t col1) {
    if (!ed || ed->buf.count == 0) return;
    size_t line = line1 > 0 ? line1 - 1 : 0;
    size_t col = col1 > 0 ? col1 - 1 : 0;
    ed->has_sel = false;
    set_cursor_internal(ed, line, col, false);
}

static const char *line_ptr(const AteLine *l) {
    return l->data ? l->data : "";
}

static long find_in_line(const AteLine *l, const char *needle, size_t nlen,
                         size_t start, bool forward, bool ci) {
    if (!l || !needle || nlen == 0 || l->len < nlen) return -1;
    if (forward) {
        for (size_t i = start; i + nlen <= l->len; i++) {
            size_t k = 0;
            for (; k < nlen; k++) {
                unsigned char a = (unsigned char)l->data[i + k];
                unsigned char b = (unsigned char)needle[k];
                if (ci) {
                    if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
                    if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
                }
                if (a != b) break;
            }
            if (k == nlen) return (long)i;
        }
    } else {
        if (start > l->len) start = l->len;
        size_t i = start;
        while (i + 1 > 0) {
            if (i + nlen <= l->len) {
                size_t k = 0;
                for (; k < nlen; k++) {
                    unsigned char a = (unsigned char)l->data[i + k];
                    unsigned char b = (unsigned char)needle[k];
                    if (ci) {
                        if (a >= 'A' && a <= 'Z')
                            a = (unsigned char)(a - 'A' + 'a');
                        if (b >= 'A' && b <= 'Z')
                            b = (unsigned char)(b - 'A' + 'a');
                    }
                    if (a != b) break;
                }
                if (k == nlen) return (long)i;
            }
            if (i == 0) break;
            i--;
        }
    }
    return -1;
}

static void select_found(AteEditor *ed, size_t line, size_t idx, size_t nlen) {
    ed->anchor_line = line;
    ed->anchor_col = idx;
    ed->cur_line = line;
    ed->cur_col = idx + nlen;
    ed->has_sel = true;
    ensure_cursor_visible(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

void ate_editor_find(AteEditor *ed, const char *needle, bool forward,
                     bool case_sensitive) {
    if (!ed || !needle || !needle[0] || ed->buf.count == 0) return;
    size_t nlen = strlen(needle);
    size_t count = ed->buf.count;
    size_t start_line = ed->cur_line;
    size_t start_col = ed->cur_col;
    if (forward) {
        for (size_t step = 0; step <= count; step++) {
            size_t line = (start_line + step) % count;
            size_t from = (step == 0) ? start_col : 0;
            if (step == count) from = 0;
            long idx = find_in_line(&ed->buf.lines[line], needle, nlen, from,
                                    true, !case_sensitive);
            if (idx >= 0) {
                select_found(ed, line, (size_t)idx, nlen);
                return;
            }
        }
        return;
    }

    size_t sel_start = start_col;
    size_t sl, sc, el, ec;
    if (ed->has_sel &&
        selection_range(ed, &sl, &sc, &el, &ec) && sl == start_line)
        sel_start = sc;
    for (size_t step = 0; step <= count; step++) {
        if (step == 0 && ed->has_sel && sel_start == 0) continue;
        size_t line = (start_line + count - (step % count)) % count;
        size_t limit = ed->buf.lines[line].len;
        if (step == 0)
            limit = ed->has_sel ? (sel_start > 0 ? sel_start - 1 : 0)
                                : start_col;
        long idx = find_in_line(&ed->buf.lines[line], needle, nlen, limit,
                                false, !case_sensitive);
        if (idx >= 0) {
            select_found(ed, line, (size_t)idx, nlen);
            return;
        }
    }
}

size_t ate_editor_count_matches(const AteEditor *ed, const char *needle,
                                bool case_sensitive) {
    if (!ed) return 0;
    return ate_search_count(&ed->buf, needle, case_sensitive);
}

long ate_editor_replace_all(AteEditor *ed, const char *needle,
                            const char *replacement, bool case_sensitive) {
    if (!ed) return -1;
    long replaced = ate_search_replace_all(&ed->buf, needle, replacement,
                                           case_sensitive);
    if (replaced <= 0) return replaced;
    ed->has_sel = false;
    editor_invalidate_hl(ed);
    if (ed->cur_line >= ed->buf.count && ed->buf.count > 0)
        ed->cur_line = ed->buf.count - 1;
    clamp_pos(ed, &ed->cur_line, &ed->cur_col);
    ensure_cursor_visible(ed);
    update_scroll(ed);
    editor_redraw(ed);
    editor_notify(ed);
    return replaced;
}

void ate_editor_toggle_comment(AteEditor *ed) {
    if (!ed || ed->buf.count == 0) return;
    const char *prefix = ate_lang_line_comment(ed->lang);
    if (!prefix) prefix = "#";
    size_t plen = strlen(prefix);
    size_t start = ed->cur_line, end = ed->cur_line;
    size_t sl, sc, el, ec;
    if (selection_range(ed, &sl, &sc, &el, &ec)) {
        start = sl;
        end = el;
    }
    if (end >= ed->buf.count) end = ed->buf.count - 1;
    bool all_commented = true;
    bool any = false;
    for (size_t i = start; i <= end; i++) {
        const AteLine *l = &ed->buf.lines[i];
        if (l->len == 0) continue;
        any = true;
        size_t ws = 0;
        while (ws < l->len && (l->data[ws] == ' ' || l->data[ws] == '\t')) ws++;
        if (l->len - ws < plen || memcmp(l->data + ws, prefix, plen) != 0) {
            all_commented = false;
            break;
        }
    }
    if (!any) return;
    if (all_commented) {
        for (size_t i = end + 1; i-- > start;) {
            const AteLine *l = &ed->buf.lines[i];
            size_t ws = 0;
            while (ws < l->len && (l->data[ws] == ' ' || l->data[ws] == '\t'))
                ws++;
            if (l->len >= ws + plen && memcmp(l->data + ws, prefix, plen) == 0)
                ate_buffer_replace(&ed->buf, i, ws, i, ws + plen, "", 0);
        }
    } else {
        size_t min_ws = (size_t)-1;
        for (size_t i = start; i <= end; i++) {
            const AteLine *l = &ed->buf.lines[i];
            if (l->len == 0) continue;
            size_t ws = 0;
            while (ws < l->len && (l->data[ws] == ' ' || l->data[ws] == '\t'))
                ws++;
            if (ws < min_ws) min_ws = ws;
        }
        if (min_ws == (size_t)-1) min_ws = 0;
        for (size_t i = end + 1; i-- > start;) {
            const AteLine *l = &ed->buf.lines[i];
            size_t at = min_ws < l->len ? min_ws : l->len;
            ate_buffer_replace(&ed->buf, i, at, i, at, prefix, plen);
        }
    }
    ed->has_sel = false;
    if (ed->cur_line < start) ed->cur_line = start;
    if (ed->cur_line > end) ed->cur_line = end;
    clamp_pos(ed, &ed->cur_line, &ed->cur_col);
    editor_invalidate_hl(ed);
    update_scroll(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

void ate_editor_duplicate_line(AteEditor *ed) {
    if (!ed || ed->buf.count == 0 || ed->cur_line >= ed->buf.count) return;
    size_t line = ed->cur_line;
    size_t len = ed->buf.lines[line].len;
    char *content = malloc(len + 2);
    if (!content) return;
    content[0] = '\n';
    if (len) memcpy(content + 1, line_ptr(&ed->buf.lines[line]), len);
    replace_range_cursor(ed, line, len, line, len, content, len + 1, line + 1,
                         ed->cur_col);
    free(content);
}

void ate_editor_delete_line(AteEditor *ed) {
    if (!ed || ed->buf.count == 0) return;
    size_t start = ed->cur_line, end = ed->cur_line;
    size_t sl, sc, el, ec;
    if (selection_range(ed, &sl, &sc, &el, &ec)) {
        start = sl;
        end = el;
    }
    if (end >= ed->buf.count) end = ed->buf.count - 1;
    if (end + 1 < ed->buf.count) {
        replace_range_cursor(ed, start, 0, end + 1, 0, "", 0, start, 0);
    } else if (start > 0) {
        size_t plen = ed->buf.lines[start - 1].len;
        replace_range_cursor(ed, start - 1, plen, end,
                             ed->buf.lines[end].len, "", 0, start - 1, plen);
    } else {
        replace_range_cursor(ed, 0, 0, 0, ed->buf.lines[0].len, "", 0, 0, 0);
    }
}

static void handle_key_text(AteEditor *ed, GdkEventKey *ev) {
    const char *text = NULL;
    gunichar ch = gdk_keyval_to_unicode(ev->keyval);
    char utf[8];
    if (ch >= 0x20 && ch != 0x7F) {
        gint n = g_unichar_to_utf8(ch, utf);
        utf[n] = '\0';
        text = utf;
        ate_editor_insert_text(ed, text, (size_t)n);
        return;
    }
    (void)text;
}

static gboolean handle_key(AteEditor *ed, GdkEventKey *ev) {
    bool ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
    bool shift = (ev->state & GDK_SHIFT_MASK) != 0;
    bool alt = (ev->state & GDK_MOD1_MASK) != 0;
    size_t len = ed->buf.count ? ed->buf.lines[ed->cur_line].len : 0;
    switch (ev->keyval) {
    case GDK_KEY_BackSpace:
        cursor_reset_blink(ed);
        handle_backspace(ed);
        return TRUE;
    case GDK_KEY_Delete:
        cursor_reset_blink(ed);
        handle_delete(ed);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        cursor_reset_blink(ed);
        handle_enter(ed);
        return TRUE;
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab:
        if (ctrl || alt) return FALSE;
        cursor_reset_blink(ed);
        if (shift || ev->keyval == GDK_KEY_ISO_Left_Tab) {
            indent_lines(ed, true);
        } else {
            size_t sl, sc, el, ec;
            if (selection_range(ed, &sl, &sc, &el, &ec) && sl != el)
                indent_lines(ed, false);
            else if (ed->has_sel)
                ate_editor_insert_text(ed, "    ", 4);
            else
                insert_tab_spaces(ed);
        }
        return TRUE;
    case GDK_KEY_Left:
    case GDK_KEY_KP_Left:
        cursor_reset_blink(ed);
        if (ed->has_sel && !shift) {
            collapse_selection(ed, true);
            return TRUE;
        }
        if (ctrl) {
            size_t c = ed->cur_col;
            const char *s = line_ptr(&ed->buf.lines[ed->cur_line]);
            while (c > 0) {
                size_t p = ate_utf8_prev(s, c);
                unsigned char ch = (unsigned char)s[p];
                if (ch != ' ' && ch != '\t') break;
                c = p;
            }
            if (c > 0) {
                size_t p = ate_utf8_prev(s, c);
                unsigned char ch = (unsigned char)s[p];
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_') {
                    while (p > 0) {
                        size_t q = ate_utf8_prev(s, p);
                        unsigned char cq = (unsigned char)s[q];
                        if (!((cq >= 'a' && cq <= 'z') ||
                              (cq >= 'A' && cq <= 'Z') ||
                              (cq >= '0' && cq <= '9') || cq == '_'))
                            break;
                        p = q;
                    }
                    c = p;
                } else {
                    c = p;
                }
            }
            editor_set_cursor(ed, ed->cur_line, c, shift);
            return TRUE;
        }
        if (ed->cur_col > 0) {
            editor_set_cursor(ed, ed->cur_line,
                              ate_utf8_prev(line_ptr(&ed->buf.lines[ed->cur_line]),
                                            ed->cur_col),
                              shift);
        } else if (ed->cur_line > 0) {
            size_t pl = ed->cur_line - 1;
            editor_set_cursor(ed, pl, ed->buf.lines[pl].len, shift);
        }
        return TRUE;
    case GDK_KEY_Right:
    case GDK_KEY_KP_Right:
        cursor_reset_blink(ed);
        if (ed->has_sel && !shift) {
            collapse_selection(ed, false);
            return TRUE;
        }
        if (ctrl) {
            const char *s = line_ptr(&ed->buf.lines[ed->cur_line]);
            size_t c = ed->cur_col;
            while (c < len) {
                unsigned char ch = (unsigned char)s[c];
                if (ch != ' ' && ch != '\t') break;
                c = ate_utf8_next(s, len, c);
            }
            if (c < len) {
                unsigned char ch = (unsigned char)s[c];
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_') {
                    while (c < len) {
                        unsigned char cq = (unsigned char)s[c];
                        if (!((cq >= 'a' && cq <= 'z') ||
                              (cq >= 'A' && cq <= 'Z') ||
                              (cq >= '0' && cq <= '9') || cq == '_'))
                            break;
                        c = ate_utf8_next(s, len, c);
                    }
                } else {
                    c = ate_utf8_next(s, len, c);
                }
            }
            editor_set_cursor(ed, ed->cur_line, c, shift);
            return TRUE;
        }
        if (ed->cur_col < len) {
            editor_set_cursor(ed, ed->cur_line,
                              ate_utf8_next(line_ptr(&ed->buf.lines[ed->cur_line]),
                                            len, ed->cur_col),
                              shift);
        } else if (ed->cur_line + 1 < ed->buf.count) {
            editor_set_cursor(ed, ed->cur_line + 1, 0, shift);
        }
        return TRUE;
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up:
        cursor_reset_blink(ed);
        if (ctrl)
            move_vertical(ed, -(long)ed->buf.count - 1, shift);
        else
            move_vertical(ed, -1, shift);
        return TRUE;
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down:
        cursor_reset_blink(ed);
        if (ctrl)
            move_vertical(ed, (long)ed->buf.count, shift);
        else
            move_vertical(ed, 1, shift);
        return TRUE;
    case GDK_KEY_Page_Up:
    case GDK_KEY_Page_Down: {
        if (ctrl) return FALSE;
        cursor_reset_blink(ed);
        int h = gtk_widget_get_allocated_height(ed->area);
        long rows = h > 1 ? (long)((double)h / ed->line_h) - 1 : 10;
        if (rows < 1) rows = 1;
        move_vertical(ed, ev->keyval == GDK_KEY_Page_Up ? -rows : rows, shift);
        return TRUE;
    }
    case GDK_KEY_Home:
    case GDK_KEY_KP_Home: {
        cursor_reset_blink(ed);
        if (ctrl) {
            editor_set_cursor(ed, 0, 0, shift);
            return TRUE;
        }
        const char *s = line_ptr(&ed->buf.lines[ed->cur_line]);
        size_t ws = 0;
        while (ws < len && (s[ws] == ' ' || s[ws] == '\t')) ws++;
        size_t target = ed->cur_col == ws ? 0 : ws;
        editor_set_cursor(ed, ed->cur_line, target, shift);
        return TRUE;
    }
    case GDK_KEY_End:
    case GDK_KEY_KP_End:
        cursor_reset_blink(ed);
        if (ctrl) {
            size_t last = ed->buf.count ? ed->buf.count - 1 : 0;
            editor_set_cursor(ed, last, ed->buf.lines[last].len, shift);
        } else {
            editor_set_cursor(ed, ed->cur_line, len, shift);
        }
        return TRUE;
    case GDK_KEY_Escape:
        if (ed->has_sel) {
            ed->has_sel = false;
            editor_redraw(ed);
            editor_notify(ed);
            return TRUE;
        }
        return FALSE;
    case GDK_KEY_a:
    case GDK_KEY_A:
        if (ctrl) {
            ate_editor_select_all(ed);
            return TRUE;
        }
        break;
    case GDK_KEY_c:
    case GDK_KEY_C:
        if (ctrl) {
            if (shift)
                ate_editor_duplicate_line(ed);
            else
                ate_editor_copy(ed);
            return TRUE;
        }
        break;
    case GDK_KEY_x:
    case GDK_KEY_X:
        if (ctrl) {
            ate_editor_cut(ed);
            return TRUE;
        }
        break;
    case GDK_KEY_v:
    case GDK_KEY_V:
        if (ctrl) {
            ate_editor_paste(ed);
            return TRUE;
        }
        break;
    case GDK_KEY_z:
    case GDK_KEY_Z:
        if (ctrl) {
            if (shift)
                ate_editor_redo(ed);
            else
                ate_editor_undo(ed);
            return TRUE;
        }
        break;
    case GDK_KEY_y:
    case GDK_KEY_Y:
        if (ctrl) {
            ate_editor_redo(ed);
            return TRUE;
        }
        break;
    case GDK_KEY_d:
    case GDK_KEY_D:
        if (ctrl) {
            if (shift || alt) {
                ate_editor_delete_line(ed);
                return TRUE;
            }
        }
        break;
    case GDK_KEY_slash:
    case GDK_KEY_question:
        if (ctrl) {
            ate_editor_toggle_comment(ed);
            return TRUE;
        }
        break;
    default:
        break;
    }
    if (ctrl || alt) return FALSE;
    gunichar ch = gdk_keyval_to_unicode(ev->keyval);
    if (ch >= 0x20 && ch != 0x7F && ev->keyval != GDK_KEY_Tab) {
        cursor_reset_blink(ed);
        handle_key_text(ed, ev);
        return TRUE;
    }
    return FALSE;
}

static gboolean on_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    return handle_key(data, ev);
}

static gboolean on_focus_change(GtkWidget *w, GdkEventFocus *ev, gpointer data) {
    (void)w;
    (void)ev;
    AteEditor *ed = data;
    ed->cursor_visible = true;
    editor_redraw(ed);
    return FALSE;
}

void ate_editor_configure(AteEditor *ed, const char *font_family, int font_size,
                          int tab_width, bool auto_indent,
                          bool show_line_numbers, bool relative_line_numbers,
                          bool show_indent_guides) {
    if (!ed) return;
    if (font_family && font_family[0]) {
        snprintf(ed->font_family, sizeof ed->font_family, "%s", font_family);
    }
    if (font_size >= 6 && font_size <= 40) ed->font_size = font_size;
    if (tab_width >= 1 && tab_width <= 12) ed->tab_width = tab_width;
    ed->auto_indent = auto_indent;
    ed->show_line_numbers = show_line_numbers;
    ed->relative_line_numbers = relative_line_numbers;
    ed->show_indent_guides = show_indent_guides;
    update_font(ed);
}

GtkWidget *ate_editor_new(AteEditor **out, const AteTheme *theme) {
    AteEditor *ed = calloc(1, sizeof *ed);
    if (!ed) return NULL;
    ate_buffer_init(&ed->buf);
    ed->theme = theme ? theme : ate_theme_get(NULL);
    snprintf(ed->font_family, sizeof ed->font_family, "Monospace");
    ed->font_size = 11;
    ed->tab_width = 4;
    ed->auto_indent = true;
    ed->show_line_numbers = true;
    ed->relative_line_numbers = false;
    ed->show_indent_guides = true;
    ed->cursor_visible = true;
    ed->lang = ATE_LANG_PLAIN;

    ed->scroll = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(ed->scroll),
                                "ate-editor-wrap");
    ed->area = gtk_drawing_area_new();
    gtk_widget_set_can_focus(ed->area, TRUE);
    gtk_widget_set_hexpand(ed->area, TRUE);
    gtk_widget_set_vexpand(ed->area, TRUE);
    gtk_widget_set_size_request(ed->area, 400, 260);
    gtk_widget_add_events(ed->area,
                          GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK |
                              GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                              GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
                              GDK_SMOOTH_SCROLL_MASK | GDK_FOCUS_CHANGE_MASK |
                              GDK_STRUCTURE_MASK);
    ed->vadj = gtk_adjustment_new(0, 0, 0, 1, 1, 1);
    ed->vbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, ed->vadj);
    gtk_widget_set_can_focus(ed->vbar, FALSE);
    gtk_widget_set_size_request(ed->vbar, 10, -1);
    gtk_widget_set_no_show_all(ed->vbar, TRUE);
    gtk_widget_show(ed->vbar);
    gtk_box_pack_start(GTK_BOX(ed->scroll), ed->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(ed->scroll), ed->vbar, FALSE, FALSE, 0);

    ed->layout = gtk_widget_create_pango_layout(ed->area, NULL);
    pango_layout_set_wrap(ed->layout, PANGO_WRAP_NONE);
    update_font(ed);

    g_signal_connect(ed->area, "draw", G_CALLBACK(on_draw), ed);
    g_signal_connect(ed->area, "button-press-event",
                     G_CALLBACK(on_button_press), ed);
    g_signal_connect(ed->area, "button-release-event",
                     G_CALLBACK(on_button_release), ed);
    g_signal_connect(ed->area, "motion-notify-event", G_CALLBACK(on_motion), ed);
    g_signal_connect(ed->area, "scroll-event", G_CALLBACK(on_scroll), ed);
    g_signal_connect(ed->area, "key-press-event", G_CALLBACK(on_key_press), ed);
    g_signal_connect(ed->area, "focus-in-event", G_CALLBACK(on_focus_change),
                     ed);
    g_signal_connect(ed->area, "focus-out-event", G_CALLBACK(on_focus_change),
                     ed);
    g_signal_connect(ed->area, "size-allocate", G_CALLBACK(on_size_allocate),
                     ed);
    g_signal_connect(ed->vadj, "value-changed",
                     G_CALLBACK(on_vadj_changed), ed);
    ed->blink_id = g_timeout_add(530, blink_cb, ed);
    if (out) *out = ed;
    return ed->scroll;
}

void ate_editor_set_theme(AteEditor *ed, const AteTheme *theme) {
    if (!ed || !theme) return;
    ed->theme = theme;
    editor_redraw(ed);
    editor_notify(ed);
}

bool ate_editor_modified(const AteEditor *ed) {
    return ed ? ed->buf.modified : false;
}
const char *ate_editor_path(const AteEditor *ed) {
    return ed ? ed->buf.path : NULL;
}
const char *ate_editor_title(const AteEditor *ed) {
    if (!ed) return "Untitled";
    if (ed->buf.path && ed->buf.path[0]) {
        const char *slash = strrchr(ed->buf.path, '/');
        return slash ? slash + 1 : ed->buf.path;
    }
    return "Untitled";
}
size_t ate_editor_line(const AteEditor *ed) { return ed ? ed->cur_line : 0; }
size_t ate_editor_col(const AteEditor *ed) { return ed ? ed->cur_col : 0; }
size_t ate_editor_lines(const AteEditor *ed) {
    return ed ? ed->buf.count : 0;
}
const char *ate_editor_lang_name(const AteEditor *ed) {
    return ed ? ate_lang_name(ed->lang) : "Plain";
}

size_t ate_editor_display_col(const AteEditor *ed) {
    if (!ed || ed->buf.count == 0) return 1;
    if (ed->cur_line >= ed->buf.count) return 1;
    const AteLine *l = &ed->buf.lines[ed->cur_line];
    size_t limit = ed->cur_col < l->len ? ed->cur_col : l->len;
    size_t col = 1;
    for (size_t i = 0; i < limit;) {
        i = ate_utf8_next(l->data, l->len, i);
        col++;
    }
    return col;
}

void ate_editor_set_change_cb(AteEditor *ed, void (*cb)(void *), void *data) {
    if (!ed) return;
    ed->change_cb = cb;
    ed->change_data = data;
}

int ate_editor_open(AteEditor *ed, const char *path, char *err, size_t errsz) {
    if (!ed) return -1;
    if (ate_buffer_load(&ed->buf, path, err, errsz) != 0) return -1;
    ed->lang = ate_lang_from_path(path);
    ed->cur_line = ed->cur_col = 0;
    ed->anchor_line = ed->anchor_col = 0;
    ed->has_sel = false;
    ed->scroll_x = 0;
    gtk_adjustment_set_value(ed->vadj, 0);
    editor_invalidate_hl(ed);
    update_scroll(ed);
    ensure_cursor_visible(ed);
    editor_redraw(ed);
    editor_notify(ed);
    return 0;
}

void ate_editor_new_document_path(AteEditor *ed, const char *path) {
    if (!ed) return;
    ate_buffer_reset(&ed->buf, path && path[0] ? path : NULL);
    ed->lang = ate_lang_from_path(ed->buf.path);
    ed->cur_line = ed->cur_col = 0;
    ed->anchor_line = ed->anchor_col = 0;
    ed->has_sel = false;
    ed->scroll_x = 0;
    gtk_adjustment_set_value(ed->vadj, 0);
    editor_invalidate_hl(ed);
    update_scroll(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

void ate_editor_new_document(AteEditor *ed) {
    if (!ed) return;
    ate_buffer_reset(&ed->buf, NULL);
    ed->lang = ATE_LANG_PLAIN;
    ed->cur_line = ed->cur_col = 0;
    ed->anchor_line = ed->anchor_col = 0;
    ed->has_sel = false;
    ed->scroll_x = 0;
    gtk_adjustment_set_value(ed->vadj, 0);
    editor_invalidate_hl(ed);
    update_scroll(ed);
    editor_redraw(ed);
    editor_notify(ed);
}

bool ate_editor_save(AteEditor *ed, const char *path, char *err, size_t errsz) {
    if (!ed || !path) return false;
    /* Resolve the language before saving: path may alias ed->buf.path, which
     * ate_buffer_save replaces before returning. */
    AteLang lang = ate_lang_from_path(path);
    if (ate_buffer_save(&ed->buf, path, err, errsz) != 0) return false;
    ed->lang = lang;
    editor_invalidate_hl(ed);
    editor_redraw(ed);
    editor_notify(ed);
    return true;
}

bool ate_editor_save_current(AteEditor *ed, char *err, size_t errsz) {
    if (!ed) return false;
    const char *path = ed->buf.path;
    if (!path || !path[0]) {
        if (err && errsz) snprintf(err, errsz, "No file name selected");
        return false;
    }
    return ate_editor_save(ed, path, err, errsz);
}

void ate_editor_close_document(AteEditor *ed) {
    if (!ed) return;
    ate_editor_new_document(ed);
}

bool ate_editor_matches_data(const AteEditor *ed, const char *data, size_t len) {
    if (!ed) return false;
    if (!data) data = "";
    size_t pos = 0;
    for (size_t i = 0; i < ed->buf.count; i++) {
        const AteLine *l = &ed->buf.lines[i];
        if (pos > len || l->len > len - pos) return false;
        if (l->len && memcmp(data + pos, l->data, l->len) != 0) return false;
        pos += l->len;
        if (i + 1 < ed->buf.count) {
            if (pos >= len) return false;
            if (data[pos] == '\r' && pos + 1 < len && data[pos + 1] == '\n')
                pos += 2;
            else if (data[pos] == '\n')
                pos++;
            else
                return false;
        }
    }
    return pos == len;
}

int ate_editor_reload(AteEditor *ed, char *err, size_t errsz) {
    if (!ed) return -1;
    const char *path = ed->buf.path;
    if (!path || !path[0]) {
        if (err && errsz) snprintf(err, errsz, "No file to reload");
        return -1;
    }
    size_t line = ed->cur_line, col = ed->cur_col;
    if (ate_buffer_load(&ed->buf, path, err, errsz) != 0) return -1;
    ed->lang = ate_lang_from_path(ed->buf.path);
    ed->has_sel = false;
    ed->anchor_line = ed->anchor_col = 0;
    ed->cur_line = line;
    ed->cur_col = col;
    if (ed->cur_line >= ed->buf.count)
        ed->cur_line = ed->buf.count ? ed->buf.count - 1 : 0;
    clamp_pos(ed, &ed->cur_line, &ed->cur_col);
    editor_invalidate_hl(ed);
    update_scroll(ed);
    ensure_cursor_visible(ed);
    editor_redraw(ed);
    editor_notify(ed);
    return 0;
}

void ate_editor_focus_text(AteEditor *ed) {
    if (ed && ed->area) gtk_widget_grab_focus(ed->area);
}

void ate_editor_grab_focus(AteEditor *ed) { ate_editor_focus_text(ed); }

void ate_editor_free(AteEditor *ed) {
    if (!ed) return;
    if (ed->blink_id) g_source_remove(ed->blink_id);
    if (ed->layout) g_object_unref(ed->layout);
    if (ed->font_desc) pango_font_description_free(ed->font_desc);
    free(ed->hl_states);
    ate_buffer_free(&ed->buf);
    free(ed);
}
