#include "core/buffer.h"

#include "core/fileio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *dup_bytes(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) return NULL;
    if (n && s) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static void free_line(AteLine *l) {
    if (!l) return;
    free(l->data);
    l->data = NULL;
    l->len = 0;
}

static void free_block(AteLine *lines, size_t n) {
    if (!lines) return;
    for (size_t i = 0; i < n; i++) free_line(&lines[i]);
    free(lines);
}

static void free_record(AteUndo *rec) {
    if (!rec) return;
    free_block(rec->old_lines, rec->old_count);
    free_block(rec->new_lines, rec->new_count);
    memset(rec, 0, sizeof *rec);
}

static bool line_append(AteLine *l, const char *s, size_t n) {
    if (n == 0) {
        if (!l->data) {
            l->data = malloc(1);
            if (!l->data) return false;
            l->data[0] = '\0';
        }
        return true;
    }
    char *p = realloc(l->data, l->len + n + 1);
    if (!p) return false;
    memcpy(p + l->len, s, n);
    l->len += n;
    p[l->len] = '\0';
    l->data = p;
    return true;
}

static bool lines_reserve(AteBuffer *b, size_t need) {
    if (need <= b->cap) return true;
    size_t ncap = b->cap ? b->cap : 8;
    while (ncap < need) {
        if (ncap > ((size_t)-1) / 2) return false;
        ncap *= 2;
    }
    AteLine *p = realloc(b->lines, ncap * sizeof *p);
    if (!p) return false;
    b->lines = p;
    b->cap = ncap;
    return true;
}

static void clear_history(AteBuffer *b) {
    for (size_t i = 0; i < b->undo_count; i++)
        free_record(&b->undo[i]);
    for (size_t i = 0; i < b->redo_count; i++)
        free_record(&b->redo[i]);
    free(b->undo);
    free(b->redo);
    b->undo = NULL;
    b->undo_count = b->undo_cap = 0;
    b->redo = NULL;
    b->redo_count = b->redo_cap = 0;
}

static void init_empty_line(AteBuffer *b) {
    b->lines = malloc(sizeof *b->lines);
    b->count = b->cap = 0;
    if (!b->lines) return;
    b->count = b->cap = 1;
    b->lines[0].data = dup_bytes("", 0);
    b->lines[0].len = 0;
    if (!b->lines[0].data) b->count = 0;
}

void ate_buffer_init(AteBuffer *b) {
    if (!b) return;
    memset(b, 0, sizeof *b);
    init_empty_line(b);
}

void ate_buffer_free(AteBuffer *b) {
    if (!b) return;
    clear_history(b);
    free_block(b->lines, b->count);
    free(b->path);
    memset(b, 0, sizeof *b);
}

void ate_buffer_reset(AteBuffer *b, const char *path) {
    if (!b) return;
    clear_history(b);
    free_block(b->lines, b->count);
    free(b->path);
    memset(b, 0, sizeof *b);
    init_empty_line(b);
    if (path) b->path = dup_bytes(path, strlen(path));
}

bool ate_utf8_valid(const char *s, size_t len) {
    if (!s) return len == 0;
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            if (c == 0) return false;
            i++;
            continue;
        }
        size_t extra;
        unsigned cp;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + extra >= len) return false;
        for (size_t k = 1; k <= extra; k++) {
            unsigned char cc = (unsigned char)s[i + k];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (extra == 1 && cp < 0x80) return false;
        if (extra == 2 && cp < 0x800) return false;
        if (extra == 3 && cp < 0x10000) return false;
        if (cp > 0x10FFFF) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        i += extra + 1;
    }
    return true;
}

size_t ate_utf8_prev(const char *s, size_t i) {
    if (!s || i == 0) return 0;
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

size_t ate_utf8_next(const char *s, size_t len, size_t i) {
    if (!s || i >= len) return len;
    i++;
    while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

static bool set_content_from_bytes(AteBuffer *b, const char *data,
                                   size_t len, bool detect_crlf) {
    AteLine *lines = NULL;
    size_t count = 0, cap = 0;
    size_t start = 0;
    bool saw_crlf = false, saw_lf = false;
    for (size_t i = 0; i <= len; i++) {
        if (i < len && data[i] != '\n') continue;
        bool had_nl = i < len;
        size_t end = i;
        if (had_nl) {
            if (detect_crlf && end > start && data[end - 1] == '\r') {
                saw_crlf = true;
                end--;
            } else {
                saw_lf = true;
            }
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 16;
            AteLine *p = realloc(lines, ncap * sizeof *p);
            if (!p) {
                free_block(lines, count);
                return false;
            }
            lines = p;
            cap = ncap;
        }
        lines[count].len = end - start;
        lines[count].data = dup_bytes(data + start, end - start);
        if (!lines[count].data) {
            free_block(lines, count);
            return false;
        }
        count++;
        if (!had_nl) break;
        start = i + 1;
        if (start > len) break;
    }
    if (count == 0) {
        lines = malloc(sizeof *lines);
        if (!lines) return false;
        lines[0].data = dup_bytes("", 0);
        lines[0].len = 0;
        if (!lines[0].data) {
            free(lines);
            return false;
        }
        count = 1;
    }
    clear_history(b);
    free_block(b->lines, b->count);
    b->lines = lines;
    b->count = count;
    b->cap = cap;
    b->crlf = saw_crlf && !saw_lf;
    b->modified = false;
    return true;
}

void ate_buffer_set_text(AteBuffer *b, const char *data, size_t len) {
    if (!b || (!data && len > 0)) return;
    if (!set_content_from_bytes(b, data ? data : "", len, false)) {
        /* Keep the old content on allocation failure. */
        return;
    }
}

int ate_buffer_load(AteBuffer *b, const char *path, char *err, size_t errsz) {
    if (!b || !path) return -1;
    char *data = NULL;
    size_t len = 0;
    if (ate_file_read(path, &data, &len, err, errsz) != 0) return -1;
    if (!ate_utf8_valid(data, len)) {
        free(data);
        if (err && errsz) snprintf(err, errsz, "%s: not UTF-8 text", path);
        return -1;
    }
    if (!set_content_from_bytes(b, data, len, true)) {
        free(data);
        if (err && errsz) snprintf(err, errsz, "%s: out of memory", path);
        return -1;
    }
    free(data);
    char *dup = dup_bytes(path, strlen(path));
    if (dup) {
        free(b->path);
        b->path = dup;
    }
    b->modified = false;
    return 0;
}

char *ate_buffer_to_string(const AteBuffer *b, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!b) return NULL;
    const char *sep = b->crlf ? "\r\n" : "\n";
    size_t seplen = b->crlf ? 2 : 1;
    size_t total = 0;
    for (size_t i = 0; i < b->count; i++) {
        if (i > 0) total += seplen;
        total += b->lines[i].len;
    }
    char *out = malloc(total + 1);
    if (!out) return NULL;
    size_t pos = 0;
    for (size_t i = 0; i < b->count; i++) {
        if (i > 0) {
            memcpy(out + pos, sep, seplen);
            pos += seplen;
        }
        if (b->lines[i].len) {
            memcpy(out + pos, b->lines[i].data, b->lines[i].len);
            pos += b->lines[i].len;
        }
    }
    out[pos] = '\0';
    if (out_len) *out_len = pos;
    return out;
}

int ate_buffer_save(AteBuffer *b, const char *path, char *err, size_t errsz) {
    if (!b || !path) return -1;
    size_t len = 0;
    char *data = ate_buffer_to_string(b, &len);
    if (!data) {
        if (err && errsz) snprintf(err, errsz, "%s: out of memory", path);
        return -1;
    }
    if (ate_file_write_atomic(path, data, len, err, errsz) != 0) {
        free(data);
        return -1;
    }
    free(data);
    char *dup = dup_bytes(path, strlen(path));
    if (dup) {
        free(b->path);
        b->path = dup;
    }
    b->modified = false;
    return 0;
}

size_t ate_buffer_line_len(const AteBuffer *b, size_t line) {
    if (!b || line >= b->count) return 0;
    return b->lines[line].len;
}

static bool duplicate_block(const AteLine *src, size_t n, AteLine **out) {
    *out = NULL;
    if (n == 0) return true;
    AteLine *dst = calloc(n, sizeof *dst);
    if (!dst) return false;
    for (size_t i = 0; i < n; i++) {
        dst[i].len = src[i].len;
        dst[i].data = dup_bytes(src[i].data ? src[i].data : "", src[i].len);
        if (!dst[i].data) {
            free_block(dst, i);
            return false;
        }
    }
    *out = dst;
    return true;
}

static bool build_block(const char *prefix, size_t prefix_len,
                        const char *text, size_t text_len,
                        const char *suffix, size_t suffix_len,
                        AteLine **out_lines, size_t *out_count,
                        size_t *out_after_line, size_t *out_after_col) {
    size_t cap = 1;
    for (size_t i = 0; i < text_len; i++)
        if (text[i] == '\n') cap++;
    AteLine *lines = calloc(cap, sizeof *lines);
    if (!lines) return false;
    size_t cur = 0;
    bool ok = line_append(&lines[cur], prefix, prefix_len);
    for (size_t i = 0; ok && i < text_len; i++) {
        char c = text[i];
        if (c == '\r' && i + 1 < text_len && text[i + 1] == '\n') continue;
        if (c == '\n') {
            cur++;
            if (cur >= cap) {
                ok = false;
                break;
            }
            continue;
        }
        ok = line_append(&lines[cur], &c, 1);
    }
    if (!ok) {
        free_block(lines, cur + 1);
        return false;
    }
    size_t after_line = cur;
    size_t after_col = lines[cur].len;
    if (!line_append(&lines[cur], suffix, suffix_len)) {
        free_block(lines, cur + 1);
        return false;
    }
    *out_lines = lines;
    *out_count = cur + 1;
    *out_after_line = after_line;
    *out_after_col = after_col;
    return true;
}

static bool ensure_undo_slot(AteUndo **arr, size_t *count, size_t *cap) {
    if (*count >= 512) {
        free_record(&(*arr)[0]);
        memmove(*arr, *arr + 1, (*count - 1) * sizeof **arr);
        (*count)--;
    }
    if (*count < *cap) return true;
    size_t ncap = *cap ? *cap * 2 : 32;
    AteUndo *p = realloc(*arr, ncap * sizeof *p);
    if (!p) return false;
    *arr = p;
    *cap = ncap;
    return true;
}

static bool apply_block_dup(AteBuffer *b, size_t line, size_t remove_count,
                            const AteLine *add, size_t add_count) {
    if (!b || b->count == 0) return false;
    if (add_count == 0) return false;
    if (line > b->count || remove_count > b->count - line) return false;
    AteLine *copy = NULL;
    if (!duplicate_block(add, add_count, &copy)) return false;
    size_t new_count = b->count - remove_count + add_count;
    if (!lines_reserve(b, new_count)) {
        free_block(copy, add_count);
        return false;
    }
    /* Free the removed lines before moving the tail: when add_count is
     * smaller, the moved tail lands inside the removed range. */
    for (size_t i = 0; i < remove_count; i++) free_line(&b->lines[line + i]);
    size_t tail = b->count - (line + remove_count);
    if (tail > 0)
        memmove(&b->lines[line + add_count], &b->lines[line + remove_count],
                tail * sizeof *b->lines);
    for (size_t i = 0; i < add_count; i++) b->lines[line + i] = copy[i];
    free(copy);
    b->count = new_count;
    b->modified = true;
    return true;
}

void ate_buffer_replace(AteBuffer *b, size_t sline, size_t scol,
                        size_t eline, size_t ecol, const char *text,
                        size_t len) {
    if (!b || b->count == 0 || (!text && len > 0)) return;
    if (sline > eline || (sline == eline && scol > ecol)) {
        size_t tl = eline, tc = ecol;
        eline = sline;
        ecol = scol;
        sline = tl;
        scol = tc;
    }
    if (sline >= b->count) sline = b->count - 1;
    if (eline >= b->count) eline = b->count - 1;
    if (scol > b->lines[sline].len) scol = b->lines[sline].len;
    if (ecol > b->lines[eline].len) ecol = b->lines[eline].len;
    if (text && !ate_utf8_valid(text, len)) return;

    /* Coalesce a plain single-line insertion that continues the previous
     * typing run, so Undo removes a typed word rather than one character. */
    if (b->undo_count > 0 && sline == eline && scol == ecol && len > 0 &&
        !memchr(text, '\n', len)) {
        AteUndo *prev = &b->undo[b->undo_count - 1];
        if (prev->mergeable && prev->line == sline &&
            prev->after_line == sline && prev->after_col == scol &&
            prev->new_count == 1 && prev->new_lines) {
            AteLine *pl = &prev->new_lines[0];
            size_t old_len = pl->len;
            if (line_append(pl, text, len)) {
                if (apply_block_dup(b, sline, 1, prev->new_lines, 1)) {
                    for (size_t i = 0; i < b->redo_count; i++)
                        free_record(&b->redo[i]);
                    b->redo_count = 0;
                    prev->after_col = scol + len;
                    return;
                }
                pl->len = old_len;
                if (pl->data) pl->data[old_len] = '\0';
            }
        }
    }

    const char *prefix = b->lines[sline].data ? b->lines[sline].data : "";
    const char *suffix = b->lines[eline].data ? b->lines[eline].data : "";
    size_t suffix_len = b->lines[eline].len - ecol;
    AteLine *new_lines = NULL;
    size_t new_count = 0, after_line = 0, after_col = 0;
    if (!build_block(prefix, scol, text ? text : "", len, suffix + ecol,
                     suffix_len, &new_lines, &new_count, &after_line,
                     &after_col))
        return;

    size_t old_count = eline - sline + 1;
    AteLine *old_lines = NULL;
    if (!duplicate_block(&b->lines[sline], old_count, &old_lines)) {
        free_block(new_lines, new_count);
        return;
    }
    AteUndo rec;
    memset(&rec, 0, sizeof rec);
    rec.line = sline;
    rec.before_line = sline;
    rec.before_col = scol;
    rec.after_line = sline + after_line;
    rec.after_col = after_col;
    rec.old_lines = old_lines;
    rec.old_count = old_count;
    rec.new_lines = new_lines;
    rec.new_count = new_count;
    rec.mergeable = true;

    if (!ensure_undo_slot(&b->undo, &b->undo_count, &b->undo_cap)) {
        free_record(&rec);
        return;
    }
    for (size_t i = 0; i < b->redo_count; i++) free_record(&b->redo[i]);
    b->redo_count = 0;
    if (!apply_block_dup(b, sline, old_count, new_lines, new_count)) {
        free_record(&rec);
        return;
    }
    b->undo[b->undo_count++] = rec;
}

char *ate_buffer_get_text(const AteBuffer *b, size_t sline, size_t scol,
                          size_t eline, size_t ecol, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!b || b->count == 0) return dup_bytes("", 0);
    if (sline > eline || (sline == eline && scol > ecol)) {
        size_t tl = eline, tc = ecol;
        eline = sline;
        ecol = scol;
        sline = tl;
        scol = tc;
    }
    if (sline >= b->count) sline = b->count - 1;
    if (eline >= b->count) eline = b->count - 1;
    if (scol > b->lines[sline].len) scol = b->lines[sline].len;
    if (ecol > b->lines[eline].len) ecol = b->lines[eline].len;

    size_t cap = 64, pos = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    for (size_t line = sline; line <= eline; line++) {
        size_t start = line == sline ? scol : 0;
        size_t end = line == eline ? ecol : b->lines[line].len;
        size_t n = end > start ? end - start : 0;
        size_t need = pos + n + (line < eline ? 1 : 0) + 1;
        if (need > cap) {
            size_t ncap = cap;
            while (ncap < need) ncap *= 2;
            char *p = realloc(out, ncap);
            if (!p) {
                free(out);
                return NULL;
            }
            out = p;
            cap = ncap;
        }
        if (n) {
            memcpy(out + pos, b->lines[line].data + start, n);
            pos += n;
        }
        if (line < eline) out[pos++] = '\n';
    }
    out[pos] = '\0';
    if (out_len) *out_len = pos;
    return out;
}

bool ate_buffer_undo(AteBuffer *b, size_t *line, size_t *col) {
    if (!b || b->undo_count == 0) return false;
    AteUndo *rec = &b->undo[b->undo_count - 1];
    if (!ensure_undo_slot(&b->redo, &b->redo_count, &b->redo_cap))
        return false;
    if (!apply_block_dup(b, rec->line, rec->new_count, rec->old_lines,
                         rec->old_count))
        return false;
    AteUndo moved = *rec;
    moved.mergeable = false;
    b->undo_count--;
    b->redo[b->redo_count++] = moved;
    if (line) *line = moved.before_line;
    if (col) *col = moved.before_col;
    return true;
}

bool ate_buffer_redo(AteBuffer *b, size_t *line, size_t *col) {
    if (!b || b->redo_count == 0) return false;
    AteUndo *rec = &b->redo[b->redo_count - 1];
    if (!ensure_undo_slot(&b->undo, &b->undo_count, &b->undo_cap))
        return false;
    if (!apply_block_dup(b, rec->line, rec->old_count, rec->new_lines,
                         rec->new_count))
        return false;
    AteUndo moved = *rec;
    moved.mergeable = false;
    b->redo_count--;
    b->undo[b->undo_count++] = moved;
    if (line) *line = moved.after_line;
    if (col) *col = moved.after_col;
    return true;
}
