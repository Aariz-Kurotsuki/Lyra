#include "core/status.h"

#include "core/fileio.h"
#include "core/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef ATE_VERSION
#define ATE_VERSION "0.6.0"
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
    if (slash && ate_mkdir_p(dir, 0700) != 0) {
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
    ate_json_write_string(f, st->path ? st->path : "");
    fputs(",\"modified\":", f);
    fputs(st->modified ? "true" : "false", f);
    fputs(",\"line\":", f);
    fprintf(f, "%zu", st->line);
    fputs(",\"col\":", f);
    fprintf(f, "%zu", st->col);
    fputs(",\"lines\":", f);
    fprintf(f, "%zu", st->lines);
    fputs(",\"lang\":", f);
    ate_json_write_string(f, st->lang ? st->lang : "Plain");
    fputs(",\"theme\":", f);
    ate_json_write_string(f, st->theme ? st->theme : "");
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
