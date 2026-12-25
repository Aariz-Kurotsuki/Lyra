#include "core/mesh.h"

#include "core/fileio.h"
#include "core/json.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef ATE_VERSION
#define ATE_VERSION "0.4.0"
#endif

#define ATE_MESH_STATUS_MAX (64 * 1024)
#define ATE_MESH_PATH_MAX 1024

static const char *const node_ids[ATE_MESH_COUNT] = {
    "atlas-terminal", "atex", "atfind", "atlas-disk", "atlas-monitor"};
static const char *const node_labels[ATE_MESH_COUNT] = {
    "Terminal", "ATEX", "AT-Find", "Disk", "Monitor"};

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

static bool parse_json_pct(const char *tok, double *out) {
    if (!tok || !tok[0]) return false;
    char *end = NULL;
    errno = 0;
    double v = strtod(tok, &end);
    if (errno || !end || *end || !(v >= 0.0) || v > 100.0) return false;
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
    if (ate_file_read_bounded(path, ATE_MESH_STATUS_MAX, &data, NULL, NULL, 0) != 0) return;

    char node_id[40] = "";
    char present[16] = "";
    if (!ate_json_get_field(data, "node", node_id, sizeof node_id) ||
        strcmp(node_id, ate_mesh_node_id(kind)) != 0 ||
        !ate_json_get_field(data, "present", present, sizeof present) ||
        strcmp(present, "true") != 0) {
        free(data);
        return;
    }

    char tok[64] = "";
    long pid = 0;
    bool has_pid = ate_json_get_field(data, "pid", tok, sizeof tok) &&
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
    ate_json_get_field(data, "version", n->version, sizeof n->version);
    if (ate_json_get_field(data, "updated", tok, sizeof tok)) {
        long u = 0;
        if (parse_json_long(tok, &u)) n->updated = u;
    }
    if (kind == ATE_MESH_TERMINAL) {
        ate_json_get_field(data, "cwd", n->cwd, sizeof n->cwd);
        ate_json_get_field(data, "theme", n->theme, sizeof n->theme);
        ate_json_get_field(data, "branch", n->branch, sizeof n->branch);
    } else if (kind == ATE_MESH_ATEX) {
        ate_json_get_field(data, "cwd", n->cwd, sizeof n->cwd);
    } else if (kind == ATE_MESH_ATFIND) {
        ate_json_get_field(data, "root", n->root, sizeof n->root);
        if (ate_json_get_field(data, "entries", tok, sizeof tok)) {
            unsigned long long entries = 0;
            if (parse_json_ull(tok, &entries)) n->entries = entries;
        }
    } else if (kind == ATE_MESH_DISK) {
        ate_json_get_field(data, "root", n->root, sizeof n->root);
        snprintf(n->state, sizeof n->state, "idle");
        if (ate_json_get_field(data, "state", tok, sizeof tok)) {
            if (strcmp(tok, "scanning") == 0)
                snprintf(n->state, sizeof n->state, "scanning");
            else if (strcmp(tok, "idle") == 0)
                snprintf(n->state, sizeof n->state, "idle");
        }
        if (ate_json_get_field(data, "disk", tok, sizeof tok)) {
            unsigned long long disk = 0;
            if (parse_json_ull(tok, &disk)) n->disk = disk;
        }
    } else if (kind == ATE_MESH_MONITOR) {
        snprintf(n->state, sizeof n->state, "live");
        if (ate_json_get_field(data, "state", tok, sizeof tok)) {
            if (strcmp(tok, "paused") == 0)
                snprintf(n->state, sizeof n->state, "paused");
            else if (strcmp(tok, "live") == 0)
                snprintf(n->state, sizeof n->state, "live");
        }
        if (ate_json_get_field(data, "cpu", tok, sizeof tok))
            parse_json_pct(tok, &n->cpu);
        if (ate_json_get_field(data, "mem_pct", tok, sizeof tok))
            parse_json_pct(tok, &n->mem_pct);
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
        } else if (k == ATE_MESH_DISK) {
            char p[64];
            short_path(p, sizeof p, n->root);
            fputs("Disk ", f);
            if (p[0])
                fputs(p, f);
            else
                fputs("idle", f);
            if (n->state[0]) fprintf(f, " (%s)", n->state);
        } else if (k == ATE_MESH_MONITOR) {
            if (strcmp(n->state, "paused") == 0)
                fputs("Monitor paused", f);
            else
                fprintf(f, "Monitor %.0f%% CPU", n->cpu);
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
        } else if (k == ATE_MESH_DISK) {
            fprintf(f, "ATLAS Disk — %s", n->root[0] ? n->root : "?");
            if (n->state[0]) fprintf(f, " (%s)", n->state);
            if (n->version[0]) fprintf(f, " v%s", n->version);
        } else if (k == ATE_MESH_MONITOR) {
            fprintf(f, "ATLAS Monitor — %.1f%% CPU, %.1f%% memory, %s", n->cpu,
                    n->mem_pct, n->state[0] ? n->state : "live");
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
        ate_json_write_string(f, ate_mesh_node_id((AteMeshKind)k));
        fputc(':', f);
        if (!n->present) {
            fputs("{\"present\":false}", f);
            continue;
        }
        fputs("{\"present\":true", f);
        if (n->pid) fprintf(f, ",\"pid\":%ld", n->pid);
        if (n->updated) fprintf(f, ",\"updated\":%ld", n->updated);
        fputs(",\"version\":", f);
        ate_json_write_string(f, n->version);
        if (k == ATE_MESH_TERMINAL) {
            fputs(",\"cwd\":", f);
            ate_json_write_string(f, n->cwd);
            fputs(",\"theme\":", f);
            ate_json_write_string(f, n->theme);
            fputs(",\"branch\":", f);
            ate_json_write_string(f, n->branch);
        } else if (k == ATE_MESH_ATEX) {
            fputs(",\"cwd\":", f);
            ate_json_write_string(f, n->cwd);
        } else if (k == ATE_MESH_ATFIND) {
            fprintf(f, ",\"entries\":%llu", n->entries);
            fputs(",\"root\":", f);
            ate_json_write_string(f, n->root);
        } else if (k == ATE_MESH_DISK) {
            fputs(",\"root\":", f);
            ate_json_write_string(f, n->root);
            fputs(",\"state\":", f);
            ate_json_write_string(f, n->state);
            fprintf(f, ",\"disk\":%llu", n->disk);
        } else if (k == ATE_MESH_MONITOR) {
            fprintf(f, ",\"cpu\":%.2f,\"mem_pct\":%.2f,\"state\":", n->cpu,
                    n->mem_pct);
            ate_json_write_string(f, n->state);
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
            } else if (k == ATE_MESH_DISK) {
                if (n->root[0]) printf("\troot=%s", n->root);
                if (n->state[0]) printf("\tstate=%s", n->state);
                printf("\tdisk=%llu", n->disk);
            } else if (k == ATE_MESH_MONITOR) {
                printf("\tcpu=%.2f\tmem_pct=%.2f", n->cpu, n->mem_pct);
                if (n->state[0]) printf("\tstate=%s", n->state);
            }
        }
        putchar('\n');
    }
    return 0;
}
