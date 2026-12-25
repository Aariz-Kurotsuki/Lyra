#include "core/project.h"

#include "core/buffer.h"
#include "core/fileio.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define ATE_PROJECT_PATH_MAX 4096
#define ATE_PROJECT_LIST_MAX 5000
#define ATE_PROJECT_FILE_MAX (256 * 1024)
#define ATE_PROJECT_PREVIEW_MAX 160
#define ATE_PROJECT_HITS_PER_FILE 8
#define ATE_SCAN_DIR_BUDGET 256

static char *dup_n(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char *dup_str(const char *s) {
    return s ? dup_n(s, strlen(s)) : NULL;
}

static unsigned char ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c - 'A' + 'a') : c;
}

static int ci_cmp(const char *a, const char *b) {
    for (;;) {
        unsigned char ca = ascii_lower((unsigned char)*a);
        unsigned char cb = ascii_lower((unsigned char)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        if (!ca) break;
        a++;
        b++;
    }
    return strcmp(a, b);
}

static bool valid_root(const char *root) {
    if (!root || root[0] != '/') return false;
    size_t n = strlen(root);
    if (n >= ATE_PROJECT_PATH_MAX) return false;
    if (!ate_utf8_valid(root, n)) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)root[i];
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

static bool valid_rel(const char *rel) {
    if (!rel) return false;
    if (!rel[0]) return true;
    if (rel[0] == '/') return false;
    size_t n = strlen(rel);
    if (n >= ATE_PROJECT_PATH_MAX) return false;
    size_t start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && rel[i] != '/') continue;
        size_t len = i - start;
        if (len == 0 || len > 255) return false;
        if (len == 1 && rel[start] == '.') return false;
        if (len == 2 && rel[start] == '.' && rel[start + 1] == '.') return false;
        for (size_t k = start; k < i; k++) {
            unsigned char c = (unsigned char)rel[k];
            if (c < 0x20 || c == 0x7f) return false;
        }
        start = i + 1;
    }
    return true;
}

static char *join_rel(const char *root, const char *rel) {
    if (!root || !rel) return NULL;
    size_t lr = strlen(root), ll = strlen(rel);
    if (lr + ll + 2 >= ATE_PROJECT_PATH_MAX) return NULL;
    if (!rel[0]) return dup_str(root);
    bool slash = root[lr - 1] != '/';
    size_t total = lr + (slash ? 1 : 0) + ll;
    char *p = malloc(total + 1);
    if (!p) return NULL;
    memcpy(p, root, lr);
    size_t pos = lr;
    if (slash) p[pos++] = '/';
    memcpy(p + pos, rel, ll + 1);
    return p;
}

static bool dir_ignored(const char *name) {
    static const char *const ignored[] = {
        "node_modules", "build",      "dist",     "target", "__pycache__",
        "CMakeFiles",   "out",        "vendor",   ".git",   NULL};
    for (size_t i = 0; ignored[i]; i++)
        if (strcmp(name, ignored[i]) == 0) return true;
    return false;
}

static bool name_ignored(const char *name, bool is_dir) {
    if (!name || !name[0]) return true;
    if (name[0] == '.') return true;
    if (is_dir && dir_ignored(name)) return true;
    return false;
}

static bool ext_ignored(const char *name) {
    static const char *const exts[] = {
        "o",    "a",    "so",   "lo",   "la",   "obj",  "class", "pyc",
        "exe",  "dll",  "dylib", "png", "jpg",  "jpeg", "gif",   "bmp",
        "ico",  "pdf",  "zip",  "tar",  "gz",   "xz",   "bz2",   "7z",
        "rar",  "mp3",  "mp4",  "wav",  "ogg",  "webm", "mkv",   "avi",
        "mov",  "wasm", "bin",  "dat",  "db",   "sqlite", "ttf",  "otf",
        "woff", "woff2", NULL};
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || !dot[1]) return false;
    const char *e = dot + 1;
    for (size_t i = 0; exts[i]; i++) {
        const char *x = exts[i];
        size_t k = 0;
        while (e[k] && x[k] &&
               ascii_lower((unsigned char)e[k]) == (unsigned char)x[k])
            k++;
        if (!e[k] && !x[k]) return true;
    }
    return false;
}

static bool is_binary_text(const char *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)data[i];
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') return true;
    }
    return false;
}

int ate_project_list_dir(const char *project_root, const char *rel_dir,
                         size_t max_entries, AteProjectDirList *out, char *err,
                         size_t errsz) {
    if (err && errsz) err[0] = '\0';
    if (out) memset(out, 0, sizeof *out);
    if (!out || !valid_root(project_root) || !valid_rel(rel_dir)) {
        if (err && errsz) snprintf(err, errsz, "invalid folder");
        return -1;
    }
    if (max_entries == 0) max_entries = 1000;
    if (max_entries > ATE_PROJECT_LIST_MAX) max_entries = ATE_PROJECT_LIST_MAX;
    char *path = join_rel(project_root, rel_dir);
    if (!path) {
        if (err && errsz) snprintf(err, errsz, "path too long");
        return -1;
    }
    DIR *d = opendir(path);
    if (!d) {
        int e = errno;
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(e));
        free(path);
        return -1;
    }
    typedef struct {
        char *name;
        bool is_dir;
    } Item;
    Item *items = NULL;
    size_t count = 0, cap = 0;
    bool truncated = false;
    int dfd = dirfd(d);
    struct dirent *de;
    while ((de = readdir(d))) {
        const char *name = de->d_name;
        if (!name || !name[0] || (name[0] == '.' &&
                                  (name[1] == '\0' ||
                                   (name[1] == '.' && name[2] == '\0'))))
            continue;
        struct stat st;
        if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if (!is_dir && !S_ISREG(st.st_mode)) continue;
        if (name_ignored(name, is_dir)) continue;
        if (count >= max_entries) {
            truncated = true;
            break;
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 32;
            Item *ni = realloc(items, ncap * sizeof *ni);
            if (!ni) break;
            items = ni;
            cap = ncap;
        }
        items[count].name = dup_str(name);
        if (!items[count].name) break;
        items[count].is_dir = is_dir;
        count++;
    }
    closedir(d);
    free(path);
    if (count > 1) {
        for (size_t i = 1; i < count; i++) {
            Item key = items[i];
            size_t j = i;
            while (j > 0) {
                Item *prev = &items[j - 1];
                int c;
                if (prev->is_dir != key.is_dir)
                    c = prev->is_dir ? -1 : 1;
                else
                    c = ci_cmp(prev->name, key.name);
                if (c <= 0) break;
                items[j] = *prev;
                j--;
            }
            items[j] = key;
        }
    }
    out->names = calloc(count ? count : 1, sizeof *out->names);
    out->is_dir = calloc(count ? count : 1, sizeof *out->is_dir);
    if (!out->names || !out->is_dir) {
        free(out->names);
        free(out->is_dir);
        for (size_t i = 0; i < count; i++) free(items[i].name);
        free(items);
        memset(out, 0, sizeof *out);
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        out->names[i] = items[i].name;
        out->is_dir[i] = items[i].is_dir;
    }
    out->count = count;
    out->truncated = truncated;
    free(items);
    return 0;
}

void ate_project_dir_free(AteProjectDirList *list) {
    if (!list) return;
    if (list->names) {
        for (size_t i = 0; i < list->count; i++) free(list->names[i]);
        free(list->names);
    }
    free(list->is_dir);
    memset(list, 0, sizeof *list);
}

struct AteProjectScan {
    char *root;
    char **dirs;
    size_t dir_head, dir_count, dir_cap;
    char **files;
    size_t file_count, file_cap;
    size_t max_files;
    bool truncated;
    bool done;
};

static bool scan_push_dir(AteProjectScan *s, const char *rel) {
    if (s->dir_count == s->dir_cap) {
        size_t ncap = s->dir_cap ? s->dir_cap * 2 : 16;
        char **nd = realloc(s->dirs, ncap * sizeof *nd);
        if (!nd) return false;
        s->dirs = nd;
        s->dir_cap = ncap;
    }
    char *copy = dup_str(rel);
    if (!copy) return false;
    s->dirs[s->dir_count++] = copy;
    return true;
}

static bool scan_push_file(AteProjectScan *s, const char *rel) {
    if (s->file_count >= s->max_files) return false;
    if (s->file_count == s->file_cap) {
        size_t ncap = s->file_cap ? s->file_cap * 2 : 64;
        char **nf = realloc(s->files, ncap * sizeof *nf);
        if (!nf) return false;
        s->files = nf;
        s->file_cap = ncap;
    }
    char *copy = dup_str(rel);
    if (!copy) return false;
    s->files[s->file_count++] = copy;
    return true;
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static void scan_finish(AteProjectScan *s) {
    if (s->done) return;
    s->done = true;
    if (s->file_count > 1)
        qsort(s->files, s->file_count, sizeof *s->files, cmp_str_ptr);
}

AteProjectScan *ate_project_scan_new(const char *project_root,
                                     size_t max_files) {
    if (!valid_root(project_root)) return NULL;
    if (max_files == 0) max_files = ATE_PROJECT_MAX_FILES;
    if (max_files > ATE_PROJECT_MAX_FILES) max_files = ATE_PROJECT_MAX_FILES;
    AteProjectScan *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->root = dup_str(project_root);
    s->max_files = max_files;
    if (!s->root || !scan_push_dir(s, "")) {
        ate_project_scan_free(s);
        return NULL;
    }
    return s;
}

void ate_project_scan_free(AteProjectScan *s) {
    if (!s) return;
    free(s->root);
    if (s->dirs) {
        for (size_t i = s->dir_head; i < s->dir_count; i++) free(s->dirs[i]);
        free(s->dirs);
    }
    if (s->files) {
        for (size_t i = 0; i < s->file_count; i++) free(s->files[i]);
        free(s->files);
    }
    free(s);
}

bool ate_project_scan_step(AteProjectScan *s, size_t work_budget) {
    if (!s || s->done) return false;
    if (work_budget == 0) work_budget = ATE_SCAN_DIR_BUDGET;
    size_t did = 0;
    while (s->dir_head < s->dir_count && did < work_budget) {
        char *rel = s->dirs[s->dir_head++];
        did++;
        char *path = join_rel(s->root, rel);
        DIR *d = path ? opendir(path) : NULL;
        free(path);
        if (!d) {
            free(rel);
            continue;
        }
        int dfd = dirfd(d);
        struct dirent *de;
        bool stop = false;
        while (!stop && (de = readdir(d))) {
            const char *name = de->d_name;
            if (!name || !name[0] ||
                (name[0] == '.' && (name[1] == '\0' ||
                                    (name[1] == '.' && name[2] == '\0'))))
                continue;
            struct stat st;
            if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            size_t lr = strlen(rel), ln = strlen(name);
            if (lr + ln + 2 >= ATE_PROJECT_PATH_MAX) continue;
            char *child = malloc(lr + ln + 2);
            if (!child) {
                stop = true;
                break;
            }
            if (lr) {
                memcpy(child, rel, lr);
                child[lr] = '/';
                memcpy(child + lr + 1, name, ln + 1);
            } else {
                memcpy(child, name, ln + 1);
            }
            if (S_ISDIR(st.st_mode)) {
                if (!name_ignored(name, true)) {
                    if (!scan_push_dir(s, child)) stop = true;
                }
            } else if (S_ISREG(st.st_mode)) {
                if (!name_ignored(name, false) && !ext_ignored(name)) {
                    if (s->file_count >= s->max_files) {
                        s->truncated = true;
                        stop = true;
                    } else if (!scan_push_file(s, child)) {
                        stop = true;
                    }
                }
            }
            free(child);
        }
        closedir(d);
        free(rel);
        if (s->truncated) break;
    }
    if (s->truncated || s->dir_head >= s->dir_count) scan_finish(s);
    return !s->done;
}

bool ate_project_scan_done(const AteProjectScan *s) {
    return s ? s->done : true;
}
size_t ate_project_scan_count(const AteProjectScan *s) {
    return s ? s->file_count : 0;
}
const char *ate_project_scan_file(const AteProjectScan *s, size_t index) {
    if (!s || index >= s->file_count) return NULL;
    return s->files[index];
}
bool ate_project_scan_truncated(const AteProjectScan *s) {
    return s ? s->truncated : false;
}

struct AteProjectSearch {
    char *root;
    char *needle;
    size_t nlen;
    bool cs;
    AteProjectScan *scan;
    size_t next_file;
    AteProjectHit *hits;
    size_t hit_count, hit_cap;
    size_t files_read;
    bool done;
    bool truncated;
};

static long find_in_line(const char *data, size_t len, const char *needle,
                         size_t nlen, bool cs) {
    if (!data || !needle || nlen == 0 || len < nlen) return -1;
    for (size_t i = 0; i + nlen <= len; i++) {
        size_t k = 0;
        for (; k < nlen; k++) {
            unsigned char a = (unsigned char)data[i + k];
            unsigned char b = (unsigned char)needle[k];
            if (!cs) {
                a = ascii_lower(a);
                b = ascii_lower(b);
            }
            if (a != b) break;
        }
        if (k == nlen) return (long)i;
    }
    return -1;
}

static char *make_preview(const char *line, size_t len) {
    while (len > 0 && (*line == ' ' || *line == '\t')) {
        line++;
        len--;
    }
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t'))
        len--;
    bool cut = false;
    if (len > ATE_PROJECT_PREVIEW_MAX) {
        len = ATE_PROJECT_PREVIEW_MAX;
        cut = true;
    }
    while (len > 0 && !ate_utf8_valid(line, len)) len--;
    char *out = malloc(len + 4);
    if (!out) return NULL;
    memcpy(out, line, len);
    if (cut) {
        memcpy(out + len, "\xE2\x80\xA6", 3);
        len += 3;
    }
    out[len] = '\0';
    return out;
}

static bool search_add_hit(AteProjectSearch *s, const char *rel, size_t line,
                           size_t col, const char *text, size_t len) {
    if (s->hit_count >= ATE_PROJECT_MAX_HITS) {
        s->truncated = true;
        return false;
    }
    if (s->hit_count == s->hit_cap) {
        size_t ncap = s->hit_cap ? s->hit_cap * 2 : 32;
        if (ncap > ATE_PROJECT_MAX_HITS) ncap = ATE_PROJECT_MAX_HITS;
        AteProjectHit *nh = realloc(s->hits, ncap * sizeof *nh);
        if (!nh) return false;
        s->hits = nh;
        s->hit_cap = ncap;
    }
    char *r = dup_str(rel);
    char *pv = make_preview(text, len);
    if (!r || !pv) {
        free(r);
        free(pv);
        return false;
    }
    s->hits[s->hit_count].rel = r;
    s->hits[s->hit_count].line = line;
    s->hits[s->hit_count].col = col;
    s->hits[s->hit_count].preview = pv;
    s->hit_count++;
    return true;
}

static void search_file(AteProjectSearch *s, const char *rel) {
    char *path = join_rel(s->root, rel);
    if (!path) return;
    char *data = NULL;
    size_t len = 0;
    if (ate_file_read_bounded(path, ATE_PROJECT_FILE_MAX, &data, &len, NULL,
                              0) != 0 ||
        !data) {
        free(path);
        return;
    }
    free(path);
    s->files_read++;
    if (len == 0 || !ate_utf8_valid(data, len) ||
        is_binary_text(data, len)) {
        free(data);
        return;
    }
    size_t per_file = 0;
    size_t start = 0, line_no = 1;
    while (start <= len) {
        size_t end = start;
        while (end < len && data[end] != '\n') end++;
        size_t line_len = end - start;
        if (line_len > 0 && data[start + line_len - 1] == '\r') line_len--;
        long off = find_in_line(data + start, line_len, s->needle, s->nlen,
                                s->cs);
        if (off >= 0) {
            if (!search_add_hit(s, rel, line_no, (size_t)off + 1,
                                data + start, line_len))
                break;
            per_file++;
            if (per_file >= ATE_PROJECT_HITS_PER_FILE) break;
            if (s->truncated) break;
        }
        if (end >= len) break;
        start = end + 1;
        line_no++;
    }
    free(data);
}

AteProjectSearch *ate_project_search_new(const char *project_root,
                                         const char *needle,
                                         bool case_sensitive) {
    if (!valid_root(project_root) || !needle || !needle[0]) return NULL;
    size_t nl = strlen(needle);
    if (nl > 256) return NULL;
    for (size_t i = 0; i < nl; i++)
        if (needle[i] == '\n' || needle[i] == '\r') return NULL;
    AteProjectSearch *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->root = dup_str(project_root);
    s->needle = dup_str(needle);
    s->nlen = nl;
    s->cs = case_sensitive;
    s->scan = ate_project_scan_new(project_root, ATE_PROJECT_MAX_FILES);
    if (!s->root || !s->needle || !s->scan) {
        ate_project_search_free(s);
        return NULL;
    }
    return s;
}

void ate_project_search_free(AteProjectSearch *s) {
    if (!s) return;
    free(s->root);
    free(s->needle);
    ate_project_scan_free(s->scan);
    if (s->hits) {
        for (size_t i = 0; i < s->hit_count; i++) {
            free(s->hits[i].rel);
            free(s->hits[i].preview);
        }
        free(s->hits);
    }
    free(s);
}

static void search_finish(AteProjectSearch *s) {
    if (s->scan && ate_project_scan_truncated(s->scan)) s->truncated = true;
    s->done = true;
}

bool ate_project_search_step(AteProjectSearch *s, size_t file_budget) {
    if (!s || s->done) return false;
    if (file_budget == 0) file_budget = 4;
    size_t processed = 0;
    size_t discovery_rounds = 0;
    for (;;) {
        if (s->hit_count >= ATE_PROJECT_MAX_HITS) {
            s->truncated = true;
            search_finish(s);
            break;
        }
        size_t count = ate_project_scan_count(s->scan);
        if (s->next_file < count) {
            if (processed >= file_budget) break;
            const char *rel = ate_project_scan_file(s->scan, s->next_file++);
            if (rel) search_file(s, rel);
            processed++;
            continue;
        }
        if (ate_project_scan_done(s->scan)) {
            search_finish(s);
            break;
        }
        if (discovery_rounds >= 8) break;
        ate_project_scan_step(s->scan, ATE_SCAN_DIR_BUDGET);
        discovery_rounds++;
    }
    return !s->done;
}

bool ate_project_search_done(const AteProjectSearch *s) {
    return s ? s->done : true;
}
size_t ate_project_search_count(const AteProjectSearch *s) {
    return s ? s->hit_count : 0;
}
const AteProjectHit *ate_project_search_hit(const AteProjectSearch *s,
                                            size_t index) {
    if (!s || index >= s->hit_count) return NULL;
    return &s->hits[index];
}
bool ate_project_search_truncated(const AteProjectSearch *s) {
    return s ? s->truncated : false;
}
size_t ate_project_search_files_read(const AteProjectSearch *s) {
    return s ? s->files_read : 0;
}
