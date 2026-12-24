#include "core/mesh.h"

#include "core/buffer.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef ATE_VERSION
#define ATE_VERSION "0.2.0"
#endif

#define ATE_MESH_STATUS_MAX (64 * 1024)
#define ATE_MESH_PATH_MAX 1024

static const char *const node_ids[ATE_MESH_COUNT] = {
    "atlas-terminal", "atex", "atfind"};
static const char *const node_labels[ATE_MESH_COUNT] = {
    "Terminal", "ATEX", "AT-Find"};

const char *ate_mesh_node_id(AteMeshKind kind) {
    if (kind < 0 || kind >= ATE_MESH_COUNT) return "";
    return node_ids[kind];
}

const char *ate_mesh_node_label(AteMeshKind kind) {
    if (kind < 0 || kind >= ATE_MESH_COUNT) return "";
    return node_labels[kind];
}

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

static char *cache_root(void) {
    const char *v = getenv("ATLAS_CACHE_DIR");
    if (v && v[0]) return dup_str(v);
    v = getenv("XDG_CACHE_HOME");
    if (v && v[0]) return dup_str(v);
    const char *home = getenv("HOME");
    if (!home || !home[0]) return NULL;
    size_t n = strlen(home);
    char *p = malloc(n + 8);
    if (!p) return NULL;
    memcpy(p, home, n);
    memcpy(p + n, "/.cache", 8);
    return p;
}

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

/* Parses a JSON string starting at the opening quote. Copies decoded bytes
 * into out when provided, trimming trailing bytes until valid UTF-8. Returns
 * the position after the closing quote, or NULL when malformed. */
static const char *parse_json_string(const char *p, char *out, size_t outsz) {
    if (!p || *p != '"') return NULL;
    p++;
    size_t o = 0;
    if (out && outsz) out[0] = '\0';
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c < 0x20) return NULL;
        if (c == '\\') {
            char e = *p++;
            if (!e) return NULL;
            switch (e) {
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u': {
                unsigned v = 0;
                for (int i = 0; i < 4; i++) {
                    char h = p[i];
                    if (!h) return NULL;
                    unsigned d;
                    if (h >= '0' && h <= '9')
                        d = (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f')
                        d = (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F')
                        d = (unsigned)(h - 'A' + 10);
                    else
                        return NULL;
                    v = (v << 4) | d;
                }
                p += 4;
                c = v < 0x80 ? (unsigned char)v : '?';
                break;
            }
            default:
                return NULL;
            }
        }
        if (out && o + 1 < outsz) out[o++] = (char)c;
    }
    if (*p != '"') return NULL;
    if (out && outsz) {
        out[o] = '\0';
        while (o > 0 && !ate_utf8_valid(out, o)) out[--o] = '\0';
    }
    return p + 1;
}

static const char *skip_json_value(const char *p, int depth) {
    if (depth > 32) return NULL;
    p = skip_ws(p);
    if (*p == '"') return parse_json_string(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = open == '{' ? '}' : ']';
        p++;
        for (;;) {
            p = skip_ws(p);
            if (*p == close) return p + 1;
            if (!*p) return NULL;
            if (open == '{') {
                p = parse_json_string(p, NULL, 0);
                if (!p) return NULL;
                p = skip_ws(p);
                if (*p != ':') return NULL;
                p++;
            }
            p = skip_json_value(p, depth + 1);
            if (!p) return NULL;
            p = skip_ws(p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == close) return p + 1;
            return NULL;
        }
    }
    const char *start = p;
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' &&
           *p != '\t' && *p != '\n' && *p != '\r')
        p++;
    if (p == start) return NULL;
    return p;
}

/* Extracts one top-level field from a flat JSON object as an undecoded token
 * (string contents are decoded when the value is a string). Returns false
 * when the object is malformed or the key is absent. */
static bool json_top_field(const char *json, const char *want, char *out,
                           size_t outsz) {
    if (!json || !want) return false;
    if (out && outsz) out[0] = '\0';
    const char *p = skip_ws(json);
    if (*p != '{') return false;
    p++;
    for (;;) {
        p = skip_ws(p);
        if (*p == '}') return false;
        char key[64];
        p = parse_json_string(p, key, sizeof key);
        if (!p) return false;
        p = skip_ws(p);
        if (*p != ':') return false;
        p = skip_ws(p + 1);
        if (!*p) return false;
        bool match = strcmp(key, want) == 0;
        if (*p == '"') {
            if (match)
                return parse_json_string(p, out, outsz) != NULL;
            p = parse_json_string(p, NULL, 0);
            if (!p) return false;
        } else {
            const char *val = p;
            p = skip_json_value(p, 0);
            if (!p) return false;
            if (match) {
                if (!out || outsz == 0) return true;
                size_t n = (size_t)(p - val);
                if (n >= outsz) n = outsz - 1;
                memcpy(out, val, n);
                out[n] = '\0';
                return true;
            }
        }
        p = skip_ws(p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') return false;
        return false;
    }
}

static int read_status_file(const char *path, char **out, size_t *out_len) {
    if (!path || !out) return -1;
    *out = NULL;
    if (out_len) *out_len = 0;
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        (st.st_size > 0 &&
         (unsigned long long)st.st_size > ATE_MESH_STATUS_MAX)) {
        close(fd);
        return -1;
    }
    char *buf = malloc(ATE_MESH_STATUS_MAX + 1);
    if (!buf) {
        close(fd);
        return -1;
    }
    size_t len = 0;
    for (;;) {
        if (len >= ATE_MESH_STATUS_MAX) {
            free(buf);
            close(fd);
            return -1;
        }
        ssize_t n = read(fd, buf + len, ATE_MESH_STATUS_MAX - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return -1;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';
    if (len > 0 && memchr(buf, '\0', len)) {
        free(buf);
        return -1;
    }
    *out = buf;
    if (out_len) *out_len = len;
    return 0;
}

static bool parse_json_long(const char *tok, long *out) {
    if (!tok || !tok[0]) return false;
    char *end = NULL;
    errno = 0;
    long v = strtol(tok, &end, 10);
    if (errno || !end || *end) return false;
    *out = v;
    return true;
}

static bool parse_json_ull(const char *tok, unsigned long long *out) {
    if (!tok || !tok[0] || tok[0] == '-') return false;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(tok, &end, 10);
    if (errno || !end || *end) return false;
    *out = v;
    return true;
}

static bool pid_alive(long pid) {
    if (pid <= 0 || pid > 2147483647L) return false;
    if (kill((pid_t)pid, 0) == 0) return true;
    return errno == EPERM;
}

static void mesh_load_node(AteMeshNode *n, const char *cache_root,
                           AteMeshKind kind) {
    memset(n, 0, sizeof *n);
    if (!cache_root || !cache_root[0]) return;
    char path[ATE_MESH_PATH_MAX];
    int written = snprintf(path, sizeof path, "%s/%s/status.json", cache_root,
                           ate_mesh_node_id(kind));
    if (written < 0 || (size_t)written >= sizeof path) return;
    char *data = NULL;
    if (read_status_file(path, &data, NULL) != 0) return;

    char node_id[40] = "";
    char present[16] = "";
    if (!json_top_field(data, "node", node_id, sizeof node_id) ||
        strcmp(node_id, ate_mesh_node_id(kind)) != 0 ||
        !json_top_field(data, "present", present, sizeof present) ||
        strcmp(present, "true") != 0) {
        free(data);
        return;
    }

    char tok[64] = "";
    long pid = 0;
    bool has_pid = json_top_field(data, "pid", tok, sizeof tok) &&
                   parse_json_long(tok, &pid);
    if (has_pid && !pid_alive(pid)) {
        free(data);
        return;
    }
    /* Interactive nodes hold a live pid; AT-Find publishes index state and
     * normally has no pid field at all. */
    if (kind != ATE_MESH_ATFIND && !has_pid) {
        free(data);
        return;
    }

    n->present = true;
    n->pid = pid;
    json_top_field(data, "version", n->version, sizeof n->version);
    if (json_top_field(data, "updated", tok, sizeof tok)) {
        long u = 0;
        if (parse_json_long(tok, &u)) n->updated = u;
    }
    if (kind == ATE_MESH_TERMINAL) {
        json_top_field(data, "cwd", n->cwd, sizeof n->cwd);
        json_top_field(data, "theme", n->theme, sizeof n->theme);
        json_top_field(data, "branch", n->branch, sizeof n->branch);
    } else if (kind == ATE_MESH_ATEX) {
        json_top_field(data, "cwd", n->cwd, sizeof n->cwd);
    } else if (kind == ATE_MESH_ATFIND) {
        json_top_field(data, "root", n->root, sizeof n->root);
        if (json_top_field(data, "entries", tok, sizeof tok)) {
            unsigned long long entries = 0;
            if (parse_json_ull(tok, &entries)) n->entries = entries;
        }
    }
    free(data);
}

void ate_mesh_load_root(AteMesh *mesh, const char *cache_root) {
    if (!mesh) return;
    memset(mesh, 0, sizeof *mesh);
    for (int k = 0; k < ATE_MESH_COUNT; k++)
        mesh_load_node(&mesh->node[k], cache_root, (AteMeshKind)k);
}

void ate_mesh_load(AteMesh *mesh) {
    if (!mesh) return;
    char *root = cache_root();
    ate_mesh_load_root(mesh, root);
    free(root);
}

static void json_write_str(FILE *f, const char *s) {
    if (!f) return;
    fputc('"', f);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
            case '"': fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            default:
                if (*p < 0x20)
                    fprintf(f, "\\u%04x", *p);
                else
                    fputc(*p, f);
                break;
            }
        }
    }
    fputc('"', f);
}

static void format_count(char *out, size_t outsz, unsigned long long v) {
    if (v < 1000ULL)
        snprintf(out, outsz, "%llu", v);
    else if (v < 1000000ULL)
        snprintf(out, outsz, "%.1fK", (double)v / 1000.0);
    else if (v < 1000000000ULL)
        snprintf(out, outsz, "%.1fM", (double)v / 1000000.0);
    else
        snprintf(out, outsz, "%.1fB", (double)v / 1000000000.0);
}

/* Shorten the home prefix to ~ and, when still long, keep the tail so the
 * status bar stays compact. */
static void short_path(char *out, size_t outsz, const char *path) {
    if (!out || outsz == 0) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    char tmp[ATE_MESH_PATH_MAX];
    const char *home = getenv("HOME");
    if (home && home[0]) {
        size_t hl = strlen(home);
        if (strncmp(path, home, hl) == 0 &&
            (path[hl] == '/' || path[hl] == '\0')) {
            snprintf(tmp, sizeof tmp, "~%s", path + hl);
        } else {
            snprintf(tmp, sizeof tmp, "%s", path);
        }
    } else {
        snprintf(tmp, sizeof tmp, "%s", path);
    }
    if (strlen(tmp) > 26) {
        const char *slash = strrchr(tmp, '/');
        if (slash && slash[1])
            snprintf(out, outsz, "…/%s", slash + 1);
        else
            snprintf(out, outsz, "%.25s…", tmp);
        return;
    }
    snprintf(out, outsz, "%s", tmp);
}

char *ate_mesh_summary(const AteMesh *mesh) {
    if (!mesh) return NULL;
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    int shown = 0;
    for (int k = 0; k < ATE_MESH_COUNT; k++) {
        const AteMeshNode *n = &mesh->node[k];
        if (!n->present) continue;
        if (shown++) fputs("   ", f);
        fputs("● ", f);
        if (k == ATE_MESH_TERMINAL) {
            char p[64];
            short_path(p, sizeof p, n->cwd);
            fputs("Terminal ", f);
            if (p[0]) fputs(p, f);
            if (n->theme[0]) fprintf(f, " (%s)", n->theme);
        } else if (k == ATE_MESH_ATEX) {
            char p[64];
            short_path(p, sizeof p, n->cwd);
            fputs("ATEX ", f);
            if (p[0])
                fputs(p, f);
            else
                fputs("running", f);
        } else if (k == ATE_MESH_ATFIND) {
            char cnt[32];
            format_count(cnt, sizeof cnt, n->entries);
            fprintf(f, "AT-Find %s files", cnt);
        }
    }
    if (fclose(f) != 0) {
        free(buf);
        return NULL;
    }
    if (!shown) {
        free(buf);
        return NULL;
    }
    return buf;
}

char *ate_mesh_details(const AteMesh *mesh) {
    if (!mesh) return NULL;
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    int shown = 0;
    for (int k = 0; k < ATE_MESH_COUNT; k++) {
        const AteMeshNode *n = &mesh->node[k];
        if (!n->present) continue;
        shown++;
        if (k == ATE_MESH_TERMINAL) {
            fprintf(f, "ATLAS Terminal — %s", n->cwd[0] ? n->cwd : "?");
            if (n->theme[0]) fprintf(f, " (theme %s", n->theme);
            if (n->branch[0])
                fprintf(f, "%sbranch %s", n->theme[0] ? ", " : " (",
                        n->branch);
            if (n->theme[0] || n->branch[0]) fputs(")", f);
            if (n->version[0]) fprintf(f, " v%s", n->version);
        } else if (k == ATE_MESH_ATEX) {
            fprintf(f, "ATEX — %s", n->cwd[0] ? n->cwd : "?");
            if (n->version[0]) fprintf(f, " (v%s)", n->version);
        } else if (k == ATE_MESH_ATFIND) {
            fprintf(f, "AT-Find — %llu files indexed", n->entries);
            if (n->root[0]) fprintf(f, " at %s", n->root);
            if (n->version[0]) fprintf(f, " (v%s)", n->version);
        }
        fputc('\n', f);
    }
    if (fclose(f) != 0) {
        free(buf);
        return NULL;
    }
    if (!shown) {
        free(buf);
        return NULL;
    }
    return buf;
}

char *ate_mesh_json(const AteMesh *mesh) {
    if (!mesh) return NULL;
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    fputs("{\"node\":\"atlas-edit\",\"contract\":1,\"version\":\"", f);
    fputs(ATE_VERSION, f);
    fputs("\",\"mesh\":{", f);
    for (int k = 0; k < ATE_MESH_COUNT; k++) {
        const AteMeshNode *n = &mesh->node[k];
        if (k) fputc(',', f);
        json_write_str(f, ate_mesh_node_id((AteMeshKind)k));
        fputc(':', f);
        if (!n->present) {
            fputs("{\"present\":false}", f);
            continue;
        }
        fputs("{\"present\":true", f);
        if (n->pid) fprintf(f, ",\"pid\":%ld", n->pid);
        if (n->updated) fprintf(f, ",\"updated\":%ld", n->updated);
        fputs(",\"version\":", f);
        json_write_str(f, n->version);
        if (k == ATE_MESH_TERMINAL) {
            fputs(",\"cwd\":", f);
            json_write_str(f, n->cwd);
            fputs(",\"theme\":", f);
            json_write_str(f, n->theme);
            fputs(",\"branch\":", f);
            json_write_str(f, n->branch);
        } else if (k == ATE_MESH_ATEX) {
            fputs(",\"cwd\":", f);
            json_write_str(f, n->cwd);
        } else if (k == ATE_MESH_ATFIND) {
            fprintf(f, ",\"entries\":%llu", n->entries);
            fputs(",\"root\":", f);
            json_write_str(f, n->root);
        }
        fputc('}', f);
    }
    fputs("}}\n", f);
    if (fclose(f) != 0) {
        free(buf);
        return NULL;
    }
    return buf;
}

int ate_mesh_print(bool json) {
    AteMesh mesh;
    ate_mesh_load(&mesh);
    if (json) {
        char *out = ate_mesh_json(&mesh);
        if (!out) return 1;
        fputs(out, stdout);
        free(out);
        return 0;
    }
    for (int k = 0; k < ATE_MESH_COUNT; k++) {
        const AteMeshNode *n = &mesh.node[k];
        printf("%s\t%s", ate_mesh_node_id((AteMeshKind)k),
               n->present ? "present" : "absent");
        if (n->present) {
            if (n->version[0]) printf("\tversion=%s", n->version);
            if (k == ATE_MESH_TERMINAL) {
                if (n->cwd[0]) printf("\tcwd=%s", n->cwd);
                if (n->theme[0]) printf("\ttheme=%s", n->theme);
                if (n->branch[0]) printf("\tbranch=%s", n->branch);
            } else if (k == ATE_MESH_ATEX) {
                if (n->cwd[0]) printf("\tcwd=%s", n->cwd);
            } else if (k == ATE_MESH_ATFIND) {
                printf("\tentries=%llu", n->entries);
                if (n->root[0]) printf("\troot=%s", n->root);
            }
        }
        putchar('\n');
    }
    return 0;
}
