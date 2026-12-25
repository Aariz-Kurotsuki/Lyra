#define _XOPEN_SOURCE 700

#include "core/gitrepo.h"

#include "core/fileio.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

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

static bool copy_str(char *dst, size_t dstsz, const char *src) {
    if (!dst || dstsz == 0) return false;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dstsz) return false;
    memcpy(dst, src, n + 1);
    return true;
}

static char *read_small(const char *path, size_t max) {
    char *data = NULL;
    size_t len = 0;
    if (ate_file_read_bounded(path, max, &data, &len, NULL, 0) != 0) return NULL;
    if (memchr(data, '\0', len)) {
        free(data);
        return NULL;
    }
    return data;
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

static void trim_inplace(char *s) {
    if (!s) return;
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

/* Resolves path to an absolute canonical form; missing leaf names are kept
 * after resolving their parent directory. */
static bool resolve_path(const char *path, char *out, size_t outsz) {
    if (!path || !path[0]) return false;
    char buf[PATH_MAX];
    if (realpath(path, buf)) return copy_str(out, outsz, buf);
    char *copy = strdup(path);
    if (!copy) return false;
    char *slash = strrchr(copy, '/');
    char *dir = NULL;
    const char *base = NULL;
    if (slash) {
        base = slash + 1;
        if (slash == copy) {
            dir = strdup("/");
        } else {
            *slash = '\0';
            dir = strdup(copy);
        }
    } else {
        base = copy;
        dir = strdup(".");
    }
    if (!dir || !base || !base[0]) {
        free(dir);
        free(copy);
        return false;
    }
    char dbuf[PATH_MAX];
    bool ok = false;
    if (realpath(dir, dbuf)) {
        int n;
        if (!strcmp(dbuf, "/"))
            n = snprintf(out, outsz, "/%s", base);
        else
            n = snprintf(out, outsz, "%s/%s", dbuf, base);
        ok = n > 0 && (size_t)n < outsz;
    }
    free(dir);
    free(copy);
    return ok;
}

static bool resolve_dir(const char *path, char *out, size_t outsz) {
    char resolved[PATH_MAX];
    if (!resolve_path(path, resolved, sizeof resolved)) return false;
    struct stat st;
    if (stat(resolved, &st) != 0) return false;
    if (S_ISDIR(st.st_mode)) return copy_str(out, outsz, resolved);
    char *slash = strrchr(resolved, '/');
    if (!slash) return false;
    if (slash == resolved) slash[1] = '\0';
    else *slash = '\0';
    return copy_str(out, outsz, resolved);
}

static bool find_gitdir(const char *dir, char *out, size_t outsz) {
    char *gitpath = join2(dir, ".git");
    if (!gitpath) return false;
    struct stat st;
    bool found = false;
    if (lstat(gitpath, &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            found = copy_str(out, outsz, gitpath);
        } else if (S_ISREG(st.st_mode)) {
            char *data = read_small(gitpath, 4096);
            if (data) {
                trim_inplace(data);
                if (!strncmp(data, "gitdir:", 7)) {
                    char *g = data + 7;
                    while (*g && isspace((unsigned char)*g)) g++;
                    char *resolved = NULL;
                    if (g[0] == '/') {
                        resolved = strdup(g);
                    } else {
                        resolved = join2(dir, g);
                    }
                    if (resolved) {
                        char rbuf[PATH_MAX];
                        const char *use = resolved;
                        if (realpath(resolved, rbuf)) use = rbuf;
                        found = copy_str(out, outsz, use);
                        free(resolved);
                    }
                }
                free(data);
            }
        }
    }
    free(gitpath);
    return found;
}

static bool read_remote_url(const char *gitdir, char *url, size_t urlsz) {
    char *cfgpath = join2(gitdir, "config");
    char *data = cfgpath ? read_small(cfgpath, 64 * 1024) : NULL;
    if (!data) {
        /* Linked worktrees keep config in the common dir named by "commondir". */
        char *cdpath = join2(gitdir, "commondir");
        char *cd = cdpath ? read_small(cdpath, 1024) : NULL;
        if (cd) {
            trim_inplace(cd);
            char *common = NULL;
            if (cd[0] == '/') {
                common = strdup(cd);
            } else {
                common = join2(gitdir, cd);
            }
            if (common) {
                char *cpath = join2(common, "config");
                if (cpath) {
                    free(data);
                    data = read_small(cpath, 64 * 1024);
                    free(cpath);
                }
                free(common);
            }
            free(cd);
        }
        free(cdpath);
    }
    free(cfgpath);
    if (!data) return false;

    int best = 0;
    bool in_remote = false;
    int prio = 0;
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
        trim_inplace(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            in_remote = false;
            prio = 0;
            if (!strncmp(line, "[remote \"", 9)) {
                char *name = line + 9;
                char *end = strchr(name, '"');
                if (end) {
                    *end = '\0';
                    in_remote = true;
                    prio = !strcmp(name, "origin") ? 2 : 1;
                }
            }
            continue;
        }
        if (!in_remote) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        trim_inplace(key);
        if (!eq_nocase(key, "url")) continue;
        char *val = eq + 1;
        trim_inplace(val);
        if (prio <= best || !val[0]) continue;
        if (copy_str(url, urlsz, val)) {
            best = prio;
            if (best >= 2) break;
        }
    }
    free(data);
    return best > 0;
}

static void read_head(const char *gitdir, char *branch, size_t branchsz) {
    branch[0] = '\0';
    char *head = join2(gitdir, "HEAD");
    char *data = head ? read_small(head, 4096) : NULL;
    free(head);
    if (!data) return;
    trim_inplace(data);
    const char *src = data;
    if (!strncmp(src, "ref:", 4)) {
        src += 4;
        while (*src && isspace((unsigned char)*src)) src++;
        const char *heads = "refs/heads/";
        if (!strncmp(src, heads, strlen(heads)))
            src += strlen(heads);
        else {
            const char *slash = strrchr(src, '/');
            if (slash) src = slash + 1;
        }
    }
    copy_str(branch, branchsz, src);
    free(data);
}

bool ate_git_parse_remote(const char *url, char *host, size_t hostsz,
                          char *owner, size_t ownersz, char *repo,
                          size_t reposz) {
    if (host && hostsz) host[0] = '\0';
    if (owner && ownersz) owner[0] = '\0';
    if (repo && reposz) repo[0] = '\0';
    if (!url) return false;
    while (*url && isspace((unsigned char)*url)) url++;
    size_t n = strlen(url);
    while (n > 0 && isspace((unsigned char)url[n - 1])) n--;
    if (n == 0 || n >= 1024) return false;
    char tmp[1024];
    memcpy(tmp, url, n);
    tmp[n] = '\0';

    const char *hstart = NULL;
    const char *path = NULL;
    char *scheme = strstr(tmp, "://");
    if (scheme) {
        const char *auth = scheme + 3;
        const char *slash = strchr(auth, '/');
        if (!slash) return false;
        const char *at = NULL;
        for (const char *p = auth; p < slash; p++)
            if (*p == '@') at = p;
        hstart = at ? at + 1 : auth;
        const char *hend = hstart;
        while (hend < slash && *hend != ':') hend++;
        size_t hl = (size_t)(hend - hstart);
        if (hl == 0 || hl >= hostsz) return false;
        for (size_t i = 0; i < hl; i++)
            host[i] = (char)ascii_lower((unsigned char)hstart[i]);
        host[hl] = '\0';
        path = slash + 1;
    } else {
        char *colon = strchr(tmp, ':');
        if (!colon) return false;
        char *slash_before = strchr(tmp, '/');
        if (slash_before && slash_before < colon) return false;
        *colon = '\0';
        char *at = strrchr(tmp, '@');
        const char *h = at ? at + 1 : tmp;
        size_t hl = strlen(h);
        if (hl == 0 || hl >= hostsz) return false;
        for (size_t i = 0; i < hl; i++)
            host[i] = (char)ascii_lower((unsigned char)h[i]);
        host[hl] = '\0';
        path = colon + 1;
    }
    while (*path == '/') path++;
    size_t pl = strlen(path);
    while (pl > 0 && path[pl - 1] == '/') pl--;
    if (pl >= 4 && !strncmp(path + pl - 4, ".git", 4)) pl -= 4;
    if (pl == 0) return false;
    const char *last = NULL;
    for (size_t i = 0; i < pl; i++)
        if (path[i] == '/') last = path + i;
    if (!last) return false;
    size_t rl = (size_t)((path + pl) - (last + 1));
    size_t ol = (size_t)(last - path);
    if (rl == 0 || rl >= reposz || ol == 0 || ol >= ownersz) return false;
    memcpy(owner, path, ol);
    owner[ol] = '\0';
    memcpy(repo, last + 1, rl);
    repo[rl] = '\0';
    return true;
}

bool ate_git_repo_lookup(const char *path, AteGitRepo *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    char dir[PATH_MAX];
    if (!resolve_dir(path, dir, sizeof dir)) return false;
    char gitdir[PATH_MAX];
    bool found = false;
    for (int depth = 0; depth < 64; depth++) {
        if (find_gitdir(dir, gitdir, sizeof gitdir)) {
            found = true;
            break;
        }
        if (!strcmp(dir, "/")) break;
        char *slash = strrchr(dir, '/');
        if (!slash) break;
        if (slash == dir) dir[1] = '\0';
        else *slash = '\0';
    }
    if (!found) return false;
    copy_str(out->root, sizeof out->root, dir);
    read_remote_url(gitdir, out->remote_url, sizeof out->remote_url);
    read_head(gitdir, out->branch, sizeof out->branch);
    if (out->remote_url[0]) {
        char h[128], o[256], r[128];
        if (ate_git_parse_remote(out->remote_url, h, sizeof h, o, sizeof o, r,
                                 sizeof r)) {
            copy_str(out->host, sizeof out->host, h);
            copy_str(out->owner, sizeof out->owner, o);
            copy_str(out->repo, sizeof out->repo, r);
        }
    }
    return true;
}

bool ate_git_file_rel(const AteGitRepo *repo, const char *file, char *out,
                      size_t outsz) {
    if (!repo || !file || !out || outsz == 0) return false;
    out[0] = '\0';
    if (!repo->root[0]) return false;
    char resolved[PATH_MAX];
    if (!resolve_path(file, resolved, sizeof resolved)) return false;
    size_t rl = strlen(repo->root);
    if (strncmp(resolved, repo->root, rl) != 0) return false;
    if (rl > 0 && repo->root[rl - 1] == '/') {
        if (resolved[rl] == '\0') return false;
        return copy_str(out, outsz, resolved + rl);
    }
    if (resolved[rl] != '/') return false;
    const char *rel = resolved + rl + 1;
    if (!rel[0]) return false;
    return copy_str(out, outsz, rel);
}
