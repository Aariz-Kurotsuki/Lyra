#include "core/status.h"

#include "core/fileio.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef ATE_VERSION
#define ATE_VERSION "0.1.0"
#endif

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

static int mkdir_p(const char *path) {
    if (!path || !path[0]) return -1;
    char *tmp = dup_str(path);
    if (!tmp) return -1;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
            int e = errno;
            free(tmp);
            errno = e;
            return -1;
        }
        *p = '/';
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
        int e = errno;
        free(tmp);
        errno = e;
        return -1;
    }
    free(tmp);
    return 0;
}

static char *cache_root(void) {
    const char *v = getenv("ATLAS_CACHE_DIR");
    if (v && v[0]) return dup_str(v);
    v = getenv("XDG_CACHE_HOME");
    if (v && v[0]) return dup_str(v);
    const char *home = getenv("HOME");
    if (!home || !home[0]) return NULL;
    return join_path(home, ".cache");
}

char *ate_status_path(void) {
    char *root = cache_root();
    if (!root) return NULL;
    char *dir = join_path(root, "atlas-edit");
    free(root);
    if (!dir) return NULL;
    char *path = join_path(dir, "status.json");
    free(dir);
    return path;
}

static void json_escape(FILE *f, const char *s) {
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

int ate_status_write(const AteStatus *st) {
    if (!st) return -1;
    char *path = ate_status_path();
    if (!path) return -1;
    char *dir = dup_str(path);
    if (!dir) {
        free(path);
        return -1;
    }
    char *slash = strrchr(dir, '/');
    if (slash) *slash = '\0';
    if (slash && mkdir_p(dir) != 0) {
        free(dir);
        free(path);
        return -1;
    }
    free(dir);
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) {
        free(path);
        return -1;
    }
    fputs("{\"node\":\"atlas-edit\",\"contract\":1,\"version\":\"", f);
    fputs(ATE_VERSION, f);
    fputs("\",\"present\":true,\"pid\":", f);
    fprintf(f, "%ld", (long)getpid());
    fputs(",\"updated\":", f);
    fprintf(f, "%ld", (long)time(NULL));
    fputs(",\"path\":", f);
    json_escape(f, st->path ? st->path : "");
    fputs(",\"modified\":", f);
    fputs(st->modified ? "true" : "false", f);
    fputs(",\"line\":", f);
    fprintf(f, "%zu", st->line);
    fputs(",\"col\":", f);
    fprintf(f, "%zu", st->col);
    fputs(",\"lines\":", f);
    fprintf(f, "%zu", st->lines);
    fputs(",\"lang\":", f);
    json_escape(f, st->lang ? st->lang : "Plain");
    fputs(",\"theme\":", f);
    json_escape(f, st->theme ? st->theme : "");
    fputs("}\n", f);
    if (fclose(f) != 0) {
        free(buf);
        free(path);
        return -1;
    }
    int rc = ate_file_write_atomic(path, buf, len, NULL, 0);
    free(buf);
    free(path);
    return rc;
}

void ate_status_remove(void) {
    char *path = ate_status_path();
    if (!path) return;
    unlink(path);
    free(path);
}

int ate_status_print_json(void) {
    char *path = ate_status_path();
    if (!path) {
        fputs("{\"node\":\"atlas-edit\",\"contract\":1,\"version\":\""
              ATE_VERSION "\",\"present\":false}\n",
              stdout);
        return 0;
    }
    char *data = NULL;
    size_t len = 0;
    if (ate_file_read(path, &data, &len, NULL, 0) == 0) {
        fwrite(data, 1, len, stdout);
        if (len == 0 || data[len - 1] != '\n') fputc('\n', stdout);
        free(data);
        free(path);
        return 0;
    }
    free(path);
    fputs("{\"node\":\"atlas-edit\",\"contract\":1,\"version\":\""
          ATE_VERSION "\",\"present\":false}\n",
          stdout);
    return 0;
}
