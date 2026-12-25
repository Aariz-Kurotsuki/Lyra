#include "core/session.h"

#include "core/buffer.h"
#include "core/fileio.h"
#include "core/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ATE_SESSION_READ_MAX (64 * 1024)
#define ATE_SESSION_POS_MAX 100000000ULL

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

static char *join_path(const char *a, const char *b) {
    if (!a || !b) return NULL;
    size_t la = strlen(a), lb = strlen(b);
    bool slash = la > 0 && a[la - 1] != '/';
    char *p = malloc(la + (slash ? 1 : 0) + lb + 1);
    if (!p) return NULL;
    memcpy(p, a, la);
    size_t pos = la;
    if (slash) p[pos++] = '/';
    memcpy(p + pos, b, lb);
    p[pos + lb] = '\0';
    return p;
}

static char *state_root(void) {
    const char *v = getenv("ATLAS_STATE_DIR");
    if (v && v[0]) return dup_str(v);
    v = getenv("XDG_STATE_HOME");
    if (v && v[0]) return dup_str(v);
    const char *home = getenv("HOME");
    if (!home || !home[0]) return NULL;
    char *base = join_path(home, ".local");
    if (!base) return NULL;
    char *state = join_path(base, "state");
    free(base);
    return state;
}

static char *session_dir_for_root(const char *root) {
    if (!root || !root[0]) return NULL;
    return join_path(root, "atlas-edit");
}

static char *session_path_for_root(const char *root) {
    char *dir = session_dir_for_root(root);
    if (!dir) return NULL;
    char *path = join_path(dir, "session.json");
    free(dir);
    return path;
}

char *ate_session_path(void) {
    char *root = state_root();
    if (!root) return NULL;
    char *path = session_path_for_root(root);
    free(root);
    return path;
}

static bool parse_pos(const char *tok, size_t *out) {
    if (!tok || !tok[0] || tok[0] == '-' || tok[0] == '+') return false;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(tok, &end, 10);
    if (errno || !end || *end || v == 0 || v > ATE_SESSION_POS_MAX)
        return false;
    *out = (size_t)v;
    return true;
}

static bool parse_index(const char *tok, size_t *out) {
    if (!tok || !tok[0] || tok[0] == '-' || tok[0] == '+') return false;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(tok, &end, 10);
    if (errno || !end || *end || v > ATE_SESSION_MAX_TABS) return false;
    *out = (size_t)v;
    return true;
}

static bool valid_abs_path(const char *path) {
    if (!path || path[0] != '/') return false;
    size_t n = strlen(path);
    if (n == 0 || n >= 1024) return false;
    if (!ate_utf8_valid(path, n)) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

/* Parses a JSON array of {"path","line","col"} tab objects from a raw value
 * token already extracted by the flat-object helper. */
static bool parse_tabs(const char *raw, AteSession *out) {
    if (!raw) return false;
    const char *p = skip_ws(raw);
    if (*p != '[') return false;
    p = skip_ws(p + 1);
    if (*p == ']') {
        p = skip_ws(p + 1);
        return *p == '\0';
    }
    for (;;) {
        p = skip_ws(p);
        if (*p != '{') return false;
        const char *start = p;
        const char *q = p;
        int depth = 0;
        bool in_str = false;
        bool ended = false;
        for (; *q; q++) {
            char c = *q;
            if (in_str) {
                if (c == '\\') {
                    if (!q[1]) return false;
                    q++;
                } else if (c == '"') {
                    in_str = false;
                }
                continue;
            }
            if (c == '"') {
                in_str = true;
            } else if (c == '{') {
                depth++;
                if (depth > 8) return false;
            } else if (c == '}') {
                depth--;
                if (depth == 0) {
                    q++;
                    ended = true;
                    break;
                }
                if (depth < 0) return false;
            }
        }
        if (!ended) return false;
        size_t objlen = (size_t)(q - start);
        if (objlen >= ATE_SESSION_READ_MAX) return false;
        char *obj = malloc(objlen + 1);
        if (!obj) return false;
        memcpy(obj, start, objlen);
        obj[objlen] = '\0';
        bool ok = false;
        size_t line = 0, col = 0;
        char pbuf[1024] = "";
        char ltok[32] = "";
        char ctok[32] = "";
        if (ate_json_get_field_exact(obj, "path", pbuf, sizeof pbuf) &&
            valid_abs_path(pbuf) &&
            ate_json_get_field_exact(obj, "line", ltok, sizeof ltok) &&
            ate_json_get_field_exact(obj, "col", ctok, sizeof ctok) &&
            parse_pos(ltok, &line) && parse_pos(ctok, &col))
            ok = true;
        free(obj);
        if (!ok || out->tab_count >= ATE_SESSION_MAX_TABS) return false;
        AteSessionTab *t = &out->tabs[out->tab_count++];
        memcpy(t->path, pbuf, strlen(pbuf) + 1);
        t->line = line;
        t->col = col;
        p = skip_ws(q);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == ']') {
            p = skip_ws(p + 1);
            return *p == '\0';
        }
        return false;
    }
}

static bool parse_version1(const char *data, AteSession *out) {
    char pbuf[1024] = "";
    char line_tok[32] = "";
    char col_tok[32] = "";
    size_t line = 0, col = 0;
    if (!ate_json_get_field_exact(data, "path", pbuf, sizeof pbuf) ||
        !valid_abs_path(pbuf) ||
        !ate_json_get_field_exact(data, "line", line_tok, sizeof line_tok) ||
        !ate_json_get_field_exact(data, "col", col_tok, sizeof col_tok) ||
        !parse_pos(line_tok, &line) || !parse_pos(col_tok, &col))
        return false;
    out->tabs[0].line = line;
    out->tabs[0].col = col;
    memcpy(out->tabs[0].path, pbuf, strlen(pbuf) + 1);
    out->tab_count = 1;
    out->active = 0;
    return true;
}

static bool parse_version2(const char *data, AteSession *out, char *big,
                           size_t bigsz) {
    if (!ate_json_get_field(data, "tabs", big, bigsz) ||
        !parse_tabs(big, out))
        return false;
    if (out->tab_count > ATE_SESSION_MAX_TABS) return false;
    char active_tok[32] = "";
    if (!ate_json_get_field_exact(data, "active", active_tok,
                                  sizeof active_tok))
        return false;
    size_t active = 0;
    if (!parse_index(active_tok, &active)) return false;
    if (out->tab_count == 0) {
        if (active != 0) return false;
    } else if (active >= out->tab_count) {
        return false;
    }
    out->active = active;
    {
        char proj[2048] = "";
        if (ate_json_get_field(data, "project", proj, sizeof proj)) {
            size_t plen = strlen(proj);
            if (plen > 0) {
                if (plen >= sizeof out->project || !valid_abs_path(proj))
                    return false;
                memcpy(out->project, proj, plen + 1);
            }
        }
    }
    {
        char sb[16] = "";
        if (ate_json_get_field(data, "sidebar", sb, sizeof sb)) {
            if (strcmp(sb, "true") == 0)
                out->sidebar = true;
            else if (strcmp(sb, "false") == 0)
                out->sidebar = false;
            else
                return false;
        }
    }
    return true;
}

bool ate_session_load_root(AteSession *out, const char *state_root_dir) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    char *path = session_path_for_root(state_root_dir);
    if (!path) return false;
    char *data = NULL;
    size_t len = 0;
    int rc = ate_file_read_bounded(path, ATE_SESSION_READ_MAX, &data, &len,
                                   NULL, 0);
    free(path);
    if (rc != 0 || !data) return false;

    char *big = malloc(ATE_SESSION_READ_MAX + 2);
    bool ok = false;
    if (big) {
        char ver[16] = "";
        if (ate_json_get_field_exact(data, "version", ver, sizeof ver)) {
            if (strcmp(ver, "1") == 0)
                ok = parse_version1(data, out);
            else if (strcmp(ver, "2") == 0)
                ok = parse_version2(data, out, big, ATE_SESSION_READ_MAX + 2);
        }
        free(big);
    }
    free(data);
    if (!ok) memset(out, 0, sizeof *out);
    return ok;
}

bool ate_session_load(AteSession *out) {
    char *root = state_root();
    bool ok = ate_session_load_root(out, root);
    free(root);
    return ok;
}

bool ate_session_save_root(const AteSession *s, const char *state_root_dir,
                           char *err, size_t errsz) {
    if (err && errsz) err[0] = '\0';
    if (!s || s->tab_count > ATE_SESSION_MAX_TABS) {
        if (err && errsz) snprintf(err, errsz, "invalid session state");
        return false;
    }
    if (s->tab_count == 0 && s->project[0] == '\0') {
        if (err && errsz) snprintf(err, errsz, "invalid session state");
        return false;
    }
    if (s->tab_count == 0) {
        if (s->active != 0) {
            if (err && errsz) snprintf(err, errsz, "invalid session state");
            return false;
        }
    } else if (s->active >= s->tab_count) {
        if (err && errsz) snprintf(err, errsz, "invalid session state");
        return false;
    }
    for (size_t i = 0; i < s->tab_count; i++) {
        const AteSessionTab *t = &s->tabs[i];
        if (!valid_abs_path(t->path) || t->line == 0 || t->col == 0 ||
            t->line > ATE_SESSION_POS_MAX || t->col > ATE_SESSION_POS_MAX) {
            if (err && errsz) snprintf(err, errsz, "invalid session state");
            return false;
        }
    }
    if (s->project[0] && !valid_abs_path(s->project)) {
        if (err && errsz) snprintf(err, errsz, "invalid session state");
        return false;
    }
    char *dir = session_dir_for_root(state_root_dir);
    if (!dir) {
        if (err && errsz) snprintf(err, errsz, "no state directory");
        return false;
    }
    if (ate_mkdir_p(dir, 0700) != 0) {
        int e = errno;
        if (err && errsz) snprintf(err, errsz, "%s: %s", dir, strerror(e));
        free(dir);
        return false;
    }
    char *path = join_path(dir, "session.json");
    free(dir);
    if (!path) {
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return false;
    }
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) {
        free(path);
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return false;
    }
    fputs("{\"version\":2,\"tabs\":[", f);
    for (size_t i = 0; i < s->tab_count; i++) {
        const AteSessionTab *t = &s->tabs[i];
        if (i) fputc(',', f);
        fputs("{\"path\":", f);
        ate_json_write_string(f, t->path);
        fputs(",\"line\":", f);
        fprintf(f, "%zu", t->line);
        fputs(",\"col\":", f);
        fprintf(f, "%zu", t->col);
        fputc('}', f);
    }
    fprintf(f, "],\"active\":%zu,\"project\":", s->active);
    ate_json_write_string(f, s->project);
    fprintf(f, ",\"sidebar\":%s}\n", s->sidebar ? "true" : "false");
    if (fclose(f) != 0) {
        free(buf);
        free(path);
        if (err && errsz) snprintf(err, errsz, "could not build session");
        return false;
    }
    int rc = ate_file_write_atomic(path, buf, len, err, errsz);
    free(buf);
    free(path);
    return rc == 0;
}

bool ate_session_save(const AteSession *s) {
    char *root = state_root();
    bool ok = root ? ate_session_save_root(s, root, NULL, 0) : false;
    free(root);
    return ok;
}

void ate_session_remove_root(const char *state_root_dir) {
    char *path = session_path_for_root(state_root_dir);
    if (!path) return;
    unlink(path);
    free(path);
}

void ate_session_remove(void) {
    char *root = state_root();
    if (!root) return;
    ate_session_remove_root(root);
    free(root);
}
