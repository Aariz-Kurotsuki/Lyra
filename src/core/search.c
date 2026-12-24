#include "core/search.h"

#include <stdlib.h>
#include <string.h>

static unsigned char fold_ascii(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return (unsigned char)(c - 'A' + 'a');
    return c;
}

static bool bytes_match(const char *a, const char *b, size_t n,
                        bool case_sensitive) {
    if (case_sensitive) return memcmp(a, b, n) == 0;
    for (size_t i = 0; i < n; i++) {
        if (fold_ascii((unsigned char)a[i]) !=
            fold_ascii((unsigned char)b[i]))
            return false;
    }
    return true;
}

static long find_in_text(const char *hay, size_t hlen, const char *needle,
                         size_t nlen, size_t from, bool case_sensitive) {
    if (!hay || !needle || nlen == 0 || from > hlen || hlen - from < nlen)
        return -1;
    for (size_t i = from; i + nlen <= hlen; i++) {
        if (bytes_match(hay + i, needle, nlen, case_sensitive))
            return (long)i;
    }
    return -1;
}

size_t ate_search_count(const AteBuffer *b, const char *needle,
                        bool case_sensitive) {
    if (!b || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    size_t matches = 0;
    for (size_t i = 0; i < b->count; i++) {
        const AteLine *l = &b->lines[i];
        const char *data = l->data ? l->data : "";
        size_t from = 0;
        while (from <= l->len) {
            long idx = find_in_text(data, l->len, needle, nlen, from,
                                    case_sensitive);
            if (idx < 0) break;
            matches++;
            from = (size_t)idx + nlen;
        }
    }
    return matches;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    bool failed;
} OutBuf;

static bool out_reserve(OutBuf *o, size_t extra) {
    if (o->failed) return false;
    if (extra > ((size_t)-1) - o->len - 1) {
        o->failed = true;
        return false;
    }
    size_t need = o->len + extra + 1;
    if (need <= o->cap) return true;
    size_t ncap = o->cap ? o->cap : 64;
    while (ncap < need) {
        if (ncap > ((size_t)-1) / 2) {
            ncap = need;
            break;
        }
        ncap *= 2;
    }
    char *p = realloc(o->data, ncap);
    if (!p) {
        o->failed = true;
        return false;
    }
    o->data = p;
    o->cap = ncap;
    return true;
}

static bool out_append(OutBuf *o, const char *s, size_t n) {
    if (o->failed) return false;
    if (n == 0) return true;
    if (!out_reserve(o, n)) return false;
    memcpy(o->data + o->len, s, n);
    o->len += n;
    o->data[o->len] = '\0';
    return true;
}

long ate_search_replace_all(AteBuffer *b, const char *needle,
                            const char *replacement, bool case_sensitive) {
    if (!b || b->count == 0 || !needle || !needle[0]) return 0;
    if (!replacement) replacement = "";
    size_t nlen = strlen(needle);
    size_t rlen = strlen(replacement);
    if (!ate_utf8_valid(replacement, rlen)) return -1;

    OutBuf out = {0};
    if (!out_reserve(&out, 16)) return -1;
    out.data[0] = '\0';
    long count = 0;
    for (size_t i = 0; i < b->count && !out.failed; i++) {
        const AteLine *l = &b->lines[i];
        const char *data = l->data ? l->data : "";
        size_t from = 0;
        while (from <= l->len) {
            long idx = find_in_text(data, l->len, needle, nlen, from,
                                    case_sensitive);
            if (idx < 0) break;
            if (!out_append(&out, data + from, (size_t)idx - from)) break;
            if (!out_append(&out, replacement, rlen)) break;
            count++;
            from = (size_t)idx + nlen;
        }
        if (!out.failed && !out_append(&out, data + from, l->len - from))
            break;
        if (i + 1 < b->count && !out_append(&out, "\n", 1)) break;
    }
    if (out.failed) {
        free(out.data);
        return -1;
    }
    if (count == 0) {
        free(out.data);
        return 0;
    }
    size_t last = b->count - 1;
    size_t last_len = b->lines[last].len;
    size_t undo_before = b->undo_count;
    ate_buffer_replace(b, 0, 0, last, last_len, out.data, out.len);
    if (b->undo_count > undo_before)
        b->undo[b->undo_count - 1].mergeable = false;
    free(out.data);
    return count;
}
