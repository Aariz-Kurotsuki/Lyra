#include "core/extension.h"

#include "core/fileio.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define ATE_EXT_DIR_FILES 256

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static int ascii_lower(int c) {
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

static bool eq_nocase(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (ascii_lower((unsigned char)*a) != ascii_lower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool is_sep(char c) {
    return c == ' ' || c == '\t' || c == ',' || c == '\r' || c == '\n';
}

bool ate_ext_has_token(const char *list, const char *token) {
    if (!list || !token || !token[0]) return false;
    const char *p = list;
    size_t tl = strlen(token);
    while (*p) {
        while (*p && is_sep(*p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_sep(*p)) p++;
        size_t n = (size_t)(p - start);
        if (n == tl) {
            size_t i = 0;
            while (i < n &&
                   ascii_lower((unsigned char)start[i]) ==
                       ascii_lower((unsigned char)token[i]))
                i++;
            if (i == n) return true;
        }
    }
    return false;
}

static char *trim_copy(const char *s, size_t len) {
    while (len > 0 && isspace((unsigned char)*s)) {
        s++;
        len--;
    }
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;
    char *out = malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

static bool set_field(char **dst, const char *s, size_t len, bool *oom) {
    char *v = trim_copy(s, len);
    if (!v) {
        *oom = true;
        return false;
    }
    /* Strip one matching pair of surrounding quotes, if present. */
    size_t n = strlen(v);
    if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) {
        memmove(v, v + 1, n - 2);
        v[n - 2] = '\0';
    }
    free(*dst);
    *dst = v;
    return true;
}

static void ext_free(AteExtension *e) {
    if (!e) return;
    free(e->id);
    free(e->name);
    free(e->extensions);
    free(e->filenames);
    free(e->line_comment);
    free(e->block_start);
    free(e->block_end);
    free(e->quotes);
    free(e->keywords);
    free(e->types);
    free(e->indent_guide_color);
    free(e->hosts);
    free(e->repo_url);
    free(e->file_url);
    memset(e, 0, sizeof *e);
}

void ate_ext_registry_init(AteExtensionRegistry *reg) {
    if (reg) memset(reg, 0, sizeof *reg);
}

void ate_ext_registry_free(AteExtensionRegistry *reg) {
    if (!reg) return;
    for (size_t i = 0; i < reg->count; i++) ext_free(&reg->items[i]);
    memset(reg, 0, sizeof *reg);
}

static bool valid_id(const char *id) {
    size_t n = id ? strlen(id) : 0;
    if (n == 0 || n >= ATE_EXT_ID_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!(isalnum(c) || c == '-' || c == '_')) return false;
    }
    return true;
}

static void lowercase(char *s) {
    for (; s && *s; s++) *s = (char)ascii_lower((unsigned char)*s);
}

static char *normalize_ext_list(const char *list) {
    if (!list) return NULL;
    size_t cap = strlen(list) + 2;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t pos = 0;
    const char *p = list;
    while (*p) {
        while (*p && is_sep(*p)) p++;
        if (!*p) break;
        while (*p == '.') p++;
        const char *start = p;
        while (*p && !is_sep(*p)) p++;
        size_t n = (size_t)(p - start);
        if (n == 0) continue;
        if (pos) out[pos++] = ' ';
        for (size_t i = 0; i < n; i++)
            out[pos++] = (char)ascii_lower((unsigned char)start[i]);
    }
    out[pos] = '\0';
    return out;
}

static bool parse_bool_value(const char *v, bool *out) {
    if (!v || !out) return false;
    if (eq_nocase(v, "true") || eq_nocase(v, "1") || eq_nocase(v, "yes") ||
        eq_nocase(v, "on")) {
        *out = true;
        return true;
    }
    if (eq_nocase(v, "false") || eq_nocase(v, "0") || eq_nocase(v, "no") ||
        eq_nocase(v, "off")) {
        *out = false;
        return true;
    }
    return false;
}

static bool valid_hex_color(const char *s) {
    if (!s || s[0] != '#' || strlen(s) != 7) return false;
    for (int i = 1; i < 7; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F')))
            return false;
    }
    return true;
}

static bool parse_manifest(char *data, AteExtension *e, char *err, size_t errsz) {
    int kind = -1;
    int format = 0;
    bool oom = false;
    e->indent_guides = true;
    char *p = data;
    while (p && *p) {
        char *line = p;
        char *nl = strchr(p, '\n');
        if (nl) {
            *nl = '\0';
            p = nl + 1;
        } else {
            p = NULL;
        }
        char *s = line;
        while (*s && isspace((unsigned char)*s)) s++;
        if (*s == '\0' || *s == '#' || *s == ';') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        char *k = s;
        char *kend = eq;
        while (kend > k && isspace((unsigned char)kend[-1])) kend--;
        size_t klen = (size_t)(kend - k);
        char *v = eq + 1;
        size_t vlen = strlen(v);
        while (vlen > 0 && (v[vlen - 1] == '\r' || v[vlen - 1] == '\n')) vlen--;
        char key[24];
        if (klen >= sizeof key) continue;
        for (size_t i = 0; i < klen; i++)
            key[i] = (char)ascii_lower((unsigned char)k[i]);
        key[klen] = '\0';
        if (!strcmp(key, "format")) {
            char *val = trim_copy(v, vlen);
            if (!val) return false;
            char *end = NULL;
            long fv = strtol(val, &end, 10);
            if (end == val || *end || fv != 1) {
                free(val);
                snprintf(err, errsz, "unsupported format version");
                return false;
            }
            format = 1;
            free(val);
        } else if (!strcmp(key, "kind")) {
            char *val = trim_copy(v, vlen);
            if (!val) return false;
            if (eq_nocase(val, "language"))
                kind = ATE_EXT_LANGUAGE;
            else if (eq_nocase(val, "host"))
                kind = ATE_EXT_HOST;
            free(val);
        } else if (!strcmp(key, "id")) {
            set_field(&e->id, v, vlen, &oom);
        } else if (!strcmp(key, "name")) {
            set_field(&e->name, v, vlen, &oom);
        } else if (!strcmp(key, "extensions")) {
            char *raw = trim_copy(v, vlen);
            if (!raw) {
                oom = true;
            } else {
                char *norm = normalize_ext_list(raw);
                free(raw);
                if (!norm) {
                    oom = true;
                } else {
                    free(e->extensions);
                    e->extensions = norm;
                }
            }
        } else if (!strcmp(key, "filenames")) {
            set_field(&e->filenames, v, vlen, &oom);
        } else if (!strcmp(key, "line_comment")) {
            set_field(&e->line_comment, v, vlen, &oom);
        } else if (!strcmp(key, "block_start")) {
            set_field(&e->block_start, v, vlen, &oom);
        } else if (!strcmp(key, "block_end")) {
            set_field(&e->block_end, v, vlen, &oom);
        } else if (!strcmp(key, "quotes")) {
            set_field(&e->quotes, v, vlen, &oom);
        } else if (!strcmp(key, "keywords")) {
            set_field(&e->keywords, v, vlen, &oom);
        } else if (!strcmp(key, "types")) {
            set_field(&e->types, v, vlen, &oom);
        } else if (!strcmp(key, "indent_guides")) {
            char *val = trim_copy(v, vlen);
            if (!val) {
                oom = true;
            } else {
                bool b;
                if (parse_bool_value(val, &b)) e->indent_guides = b;
                free(val);
            }
        } else if (!strcmp(key, "indent_width")) {
            char *val = trim_copy(v, vlen);
            if (!val) {
                oom = true;
            } else {
                char *end = NULL;
                long n = strtol(val, &end, 10);
                if (end != val && *end == '\0' && n >= 1 && n <= 12)
                    e->indent_width = (int)n;
                free(val);
            }
        } else if (!strcmp(key, "indent_guide_color")) {
            char *val = trim_copy(v, vlen);
            if (!val) {
                oom = true;
            } else {
                size_t n = strlen(val);
                if (n >= 2 &&
                    (val[0] == '"' || val[0] == '\'') && val[n - 1] == val[0]) {
                    memmove(val, val + 1, n - 2);
                    val[n - 2] = '\0';
                }
                if (valid_hex_color(val)) {
                    free(e->indent_guide_color);
                    e->indent_guide_color = dup_str(val);
                    if (!e->indent_guide_color) oom = true;
                }
                free(val);
            }
        } else if (!strcmp(key, "hosts")) {
            set_field(&e->hosts, v, vlen, &oom);
        } else if (!strcmp(key, "repo_url")) {
            set_field(&e->repo_url, v, vlen, &oom);
        } else if (!strcmp(key, "file_url")) {
            set_field(&e->file_url, v, vlen, &oom);
        }
        if (oom) break;
    }
    if (oom) {
        snprintf(err, errsz, "out of memory");
        return false;
    }
    if (kind < 0) {
        snprintf(err, errsz, "missing or unknown kind");
        return false;
    }
    (void)format;
    e->kind = (AteExtKind)kind;
    if (!valid_id(e->id)) {
        snprintf(err, errsz, "missing or invalid id");
        return false;
    }
    lowercase(e->id);
    if (!e->name || !e->name[0]) {
        free(e->name);
        e->name = dup_str(e->id);
        if (!e->name) {
            snprintf(err, errsz, "out of memory");
            return false;
        }
    }
    if (!e->quotes || !e->quotes[0]) {
        free(e->quotes);
        e->quotes = dup_str("\"'");
        if (!e->quotes) {
            snprintf(err, errsz, "out of memory");
            return false;
        }
    }
    if (e->kind == ATE_EXT_LANGUAGE) {
        bool has_files = (e->extensions && e->extensions[0]) ||
                         (e->filenames && e->filenames[0]);
        if (!has_files) {
            snprintf(err, errsz, "language needs extensions or filenames");
            return false;
        }
        /* Block comments only apply as a pair. */
        if ((e->block_start && e->block_start[0]) !=
            (e->block_end && e->block_end[0])) {
            snprintf(err, errsz, "block_start and block_end must be paired");
            return false;
        }
    } else {
        if (!e->hosts || !e->hosts[0] || !e->repo_url || !e->repo_url[0] ||
            !e->file_url || !e->file_url[0]) {
            snprintf(err, errsz, "host needs hosts, repo_url and file_url");
            return false;
        }
    }
    return true;
}

static bool registry_put(AteExtensionRegistry *reg, AteExtension *e, char *err,
                         size_t errsz) {
    for (size_t i = 0; i < reg->count; i++) {
        if (!strcmp(reg->items[i].id, e->id)) {
            ext_free(&reg->items[i]);
            reg->items[i] = *e;
            memset(e, 0, sizeof *e);
            return true;
        }
    }
    if (reg->count >= ATE_EXT_MAX) {
        snprintf(err, errsz, "too many extensions");
        return false;
    }
    reg->items[reg->count++] = *e;
    memset(e, 0, sizeof *e);
    return true;
}

bool ate_ext_load_file(AteExtensionRegistry *reg, const char *path, char *err,
                       size_t errsz) {
    if (!reg || !path) {
        snprintf(err, errsz, "invalid arguments");
        return false;
    }
    char *data = NULL;
    size_t len = 0;
    char rerr[160] = "";
    if (ate_file_read_bounded(path, ATE_EXT_FILE_MAX, &data, &len, rerr,
                              sizeof rerr) != 0) {
        snprintf(err, errsz, "%s", rerr[0] ? rerr : "read failed");
        return false;
    }
    if (memchr(data, '\0', len)) {
        free(data);
        snprintf(err, errsz, "contains NUL bytes");
        return false;
    }
    AteExtension e;
    memset(&e, 0, sizeof e);
    char perr[128] = "";
    if (!parse_manifest(data, &e, perr, sizeof perr)) {
        free(data);
        ext_free(&e);
        snprintf(err, errsz, "%s", perr);
        return false;
    }
    free(data);
    if (!registry_put(reg, &e, err, errsz)) {
        ext_free(&e);
        return false;
    }
    return true;
}

static int name_cmp(const void *a, const void *b) {
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

size_t ate_ext_load_dir(AteExtensionRegistry *reg, const char *dir) {
    if (!reg || !dir || !dir[0]) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    char *names[ATE_EXT_DIR_FILES];
    size_t n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        size_t l = strlen(de->d_name);
        if (l < 3 || strcmp(de->d_name + l - 3, ".ly")) continue;
        if (n >= ATE_EXT_DIR_FILES) break;
        names[n] = dup_str(de->d_name);
        if (!names[n]) break;
        n++;
    }
    closedir(d);
    qsort(names, n, sizeof names[0], name_cmp);
    size_t loaded = 0;
    for (size_t i = 0; i < n; i++) {
        size_t dl = strlen(dir), nl = strlen(names[i]);
        char *path = malloc(dl + 1 + nl + 1);
        if (path) {
            memcpy(path, dir, dl);
            path[dl] = '/';
            memcpy(path + dl + 1, names[i], nl + 1);
            char err[160];
            if (ate_ext_load_file(reg, path, err, sizeof err)) loaded++;
            free(path);
        }
        free(names[i]);
    }
    return loaded;
}

static size_t load_colon_dirs(AteExtensionRegistry *reg, const char *dirs) {
    if (!dirs || !dirs[0]) return 0;
    size_t total = 0;
    const char *p = dirs;
    while (*p) {
        const char *sep = strchr(p, ':');
        size_t n = sep ? (size_t)(sep - p) : strlen(p);
        if (n > 0) {
            char *one = malloc(n + 1);
            if (one) {
                memcpy(one, p, n);
                one[n] = '\0';
                total += ate_ext_load_dir(reg, one);
                free(one);
            }
        }
        if (!sep) break;
        p = sep + 1;
    }
    return total;
}

static char *join2(const char *a, const char *b) {
    if (!a || !b) return NULL;
    size_t la = strlen(a), lb = strlen(b);
    bool slash = la > 0 && a[la - 1] != '/';
    char *p = malloc(la + (slash ? 1 : 0) + lb + 1);
    if (!p) return NULL;
    memcpy(p, a, la);
    size_t pos = la;
    if (slash) p[pos++] = '/';
    memcpy(p + pos, b, lb + 1);
    return p;
}

size_t ate_ext_load_default(AteExtensionRegistry *reg) {
    if (!reg) return 0;
    const char *env = getenv("ATLAS_EDIT_EXTENSIONS");
    if (env) return load_colon_dirs(reg, env);
    size_t total = 0;
    const char *data_dirs = getenv("XDG_DATA_DIRS");
    if (!data_dirs || !data_dirs[0]) data_dirs = "/usr/local/share:/usr/share";
    /* System data dirs first, then user data and finally user config so user
     * files override installed ones with the same id. */
    const char *p = data_dirs;
    while (*p) {
        const char *sep = strchr(p, ':');
        size_t n = sep ? (size_t)(sep - p) : strlen(p);
        if (n > 0) {
            char *one = malloc(n + 1);
            if (one) {
                memcpy(one, p, n);
                one[n] = '\0';
                char *dir = join2(one, "atlas-edit/extensions");
                if (dir) total += ate_ext_load_dir(reg, dir);
                free(dir);
                free(one);
            }
        }
        if (!sep) break;
        p = sep + 1;
    }
    const char *home = getenv("HOME");
    const char *xdg_data = getenv("XDG_DATA_HOME");
    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    if (xdg_data && xdg_data[0]) {
        char *dir = join2(xdg_data, "atlas-edit/extensions");
        if (dir) total += ate_ext_load_dir(reg, dir);
        free(dir);
    } else if (home && home[0]) {
        char *base = join2(home, ".local/share");
        if (base) {
            char *dir = join2(base, "atlas-edit/extensions");
            if (dir) total += ate_ext_load_dir(reg, dir);
            free(dir);
        }
        free(base);
    }
    if (xdg_cfg && xdg_cfg[0]) {
        char *dir = join2(xdg_cfg, "atlas-edit/extensions");
        if (dir) total += ate_ext_load_dir(reg, dir);
        free(dir);
    } else if (home && home[0]) {
        char *base = join2(home, ".config");
        if (base) {
            char *dir = join2(base, "atlas-edit/extensions");
            if (dir) total += ate_ext_load_dir(reg, dir);
            free(dir);
        }
        free(base);
    }
    return total;
}

const AteExtension *ate_ext_at(const AteExtensionRegistry *reg, size_t idx) {
    if (!reg || idx >= reg->count) return NULL;
    return &reg->items[idx];
}

const AteExtension *ate_ext_find_id(const AteExtensionRegistry *reg,
                                    const char *id) {
    if (!reg || !id) return NULL;
    for (size_t i = 0; i < reg->count; i++) {
        if (eq_nocase(reg->items[i].id, id)) return &reg->items[i];
    }
    return NULL;
}

const AteExtension *ate_ext_find_host(const AteExtensionRegistry *reg,
                                      const char *host) {
    if (!reg || !host || !host[0]) return NULL;
    for (size_t i = 0; i < reg->count; i++) {
        const AteExtension *e = &reg->items[i];
        if (e->kind == ATE_EXT_HOST && ate_ext_has_token(e->hosts, host))
            return e;
    }
    return NULL;
}

static void append_encoded(char *out, size_t outsz, size_t *pos, const char *s,
                           bool keep_slash) {
    static const char hex[] = "0123456789ABCDEF";
    if (!s) s = "";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '.' ||
                    c == '_' || c == '~' || (keep_slash && c == '/');
        if (safe) {
            if (*pos + 1 < outsz) out[(*pos)++] = (char)c;
        } else {
            if (*pos + 3 < outsz) {
                out[(*pos)++] = '%';
                out[(*pos)++] = hex[c >> 4];
                out[(*pos)++] = hex[c & 15];
            }
        }
    }
}

char *ate_ext_expand_url(const char *tmpl, const char *host, const char *owner,
                         const char *repo, const char *branch,
                         const char *path, size_t line) {
    if (!tmpl) return NULL;
    size_t cap = strlen(tmpl) * 3 + 256;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t pos = 0;
    char num[32];
    snprintf(num, sizeof num, "%zu", line);
    for (const char *p = tmpl; *p;) {
        if (*p != '{') {
            if (pos + 1 < cap) out[pos++] = *p;
            p++;
            continue;
        }
        const char *close = strchr(p + 1, '}');
        if (!close) {
            if (pos + 1 < cap) out[pos++] = *p;
            p++;
            continue;
        }
        size_t n = (size_t)(close - (p + 1));
        const char *name = p + 1;
        if (n == 4 && !memcmp(name, "host", 4)) {
            append_encoded(out, cap, &pos, host, false);
        } else if (n == 5 && !memcmp(name, "owner", 5)) {
            append_encoded(out, cap, &pos, owner, true);
        } else if (n == 4 && !memcmp(name, "repo", 4)) {
            append_encoded(out, cap, &pos, repo, false);
        } else if (n == 6 && !memcmp(name, "branch", 6)) {
            append_encoded(out, cap, &pos, branch, true);
        } else if (n == 4 && !memcmp(name, "path", 4)) {
            append_encoded(out, cap, &pos, path, true);
        } else if (n == 4 && !memcmp(name, "line", 4)) {
            append_encoded(out, cap, &pos, num, false);
        } else {
            free(out);
            return NULL;
        }
        p = close + 1;
    }
    out[pos] = '\0';
    return out;
}

static AteExtensionRegistry g_reg;
static bool g_reg_loaded = false;

const AteExtensionRegistry *ate_ext_global(void) {
    if (!g_reg_loaded) {
        ate_ext_registry_init(&g_reg);
        ate_ext_load_default(&g_reg);
        g_reg_loaded = true;
    }
    return &g_reg;
}

void ate_ext_reset_global(void) {
    if (g_reg_loaded) ate_ext_registry_free(&g_reg);
    ate_ext_registry_init(&g_reg);
    g_reg_loaded = false;
}
