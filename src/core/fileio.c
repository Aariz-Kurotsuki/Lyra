#define _XOPEN_SOURCE 700

#include "core/fileio.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_error(char *err, size_t errsz, const char *path,
                      const char *what, int code) {
    if (!err || errsz == 0) return;
    if (code)
        snprintf(err, errsz, "%s: %s", path ? path : "", strerror(code));
    else
        snprintf(err, errsz, "%s: %s", path ? path : "", what);
}

int ate_file_read(const char *path, char **out, size_t *out_len, char *err,
                  size_t errsz) {
    if (!path || !out || !out_len) {
        set_error(err, errsz, path, "invalid arguments", 0);
        return -1;
    }
    *out = NULL;
    *out_len = 0;
    int fd = -1;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int e = errno;
        set_error(err, errsz, path, "open failed", e);
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        set_error(err, errsz, path, "stat failed", e);
        return -1;
    }
    if (S_ISDIR(st.st_mode)) {
        close(fd);
        set_error(err, errsz, path, "is a directory", 0);
        return -1;
    }
    size_t cap = 4096;
    if (S_ISREG(st.st_mode) && st.st_size > 0)
        cap = (size_t)st.st_size + 1;
    char *buf = malloc(cap);
    if (!buf) {
        close(fd);
        set_error(err, errsz, path, "out of memory", 0);
        return -1;
    }
    size_t len = 0;
    for (;;) {
        if (len + 1 >= cap) {
            size_t ncap = cap * 2;
            char *nbuf = realloc(buf, ncap);
            if (!nbuf) {
                free(buf);
                close(fd);
                set_error(err, errsz, path, "out of memory", 0);
                return -1;
            }
            buf = nbuf;
            cap = ncap;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            free(buf);
            close(fd);
            set_error(err, errsz, path, "read failed", e);
            return -1;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    if (close(fd) != 0 && errno != EINTR) {
        int e = errno;
        free(buf);
        set_error(err, errsz, path, "close failed", e);
        return -1;
    }
    buf[len] = '\0';
    *out = buf;
    *out_len = len;
    return 0;
}

int ate_file_read_bounded(const char *path, size_t max, char **out,
                          size_t *out_len, char *err, size_t errsz) {
    if (out_len) *out_len = 0;
    if (!path || !out) {
        set_error(err, errsz, path, "invalid arguments", 0);
        return -1;
    }
    *out = NULL;
    int fd = -1;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int e = errno;
        set_error(err, errsz, path, "open failed", e);
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        int e = errno;
        close(fd);
        set_error(err, errsz, path, "not a regular file", e);
        return -1;
    }
    if (st.st_size > 0 && (unsigned long long)st.st_size > max) {
        close(fd);
        set_error(err, errsz, path, "file too large", 0);
        return -1;
    }
    char *buf = malloc(max + 1);
    if (!buf) {
        close(fd);
        set_error(err, errsz, path, "out of memory", 0);
        return -1;
    }
    size_t len = 0;
    for (;;) {
        if (len >= max) {
            char extra;
            ssize_t n = read(fd, &extra, 1);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) {
                int e = errno;
                free(buf);
                close(fd);
                set_error(err, errsz, path, "read failed", e);
                return -1;
            }
            if (n > 0) {
                free(buf);
                close(fd);
                set_error(err, errsz, path, "file too large", 0);
                return -1;
            }
            break;
        }
        ssize_t n = read(fd, buf + len, max - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            free(buf);
            close(fd);
            set_error(err, errsz, path, "read failed", e);
            return -1;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';
    if (len > 0 && memchr(buf, '\0', len)) {
        free(buf);
        set_error(err, errsz, path, "contains NUL bytes", 0);
        return -1;
    }
    *out = buf;
    if (out_len) *out_len = len;
    return 0;
}

int ate_mkdir_p(const char *path, int mode) {
    if (!path || !path[0]) return -1;
    char *tmp = malloc(strlen(path) + 1);
    if (!tmp) return -1;
    strcpy(tmp, path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST) {
            int e = errno;
            free(tmp);
            errno = e;
            return -1;
        }
        *p = '/';
    }
    if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST) {
        int e = errno;
        free(tmp);
        errno = e;
        return -1;
    }
    free(tmp);
    return 0;
}

static int write_all(int fd, const char *data, size_t len, int *out_err) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            *out_err = errno;
            return -1;
        }
        if (n == 0) {
            *out_err = EIO;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

int ate_file_write_atomic(const char *path, const char *data, size_t len,
                          char *err, size_t errsz) {
    if (!path || !path[0] || (!data && len > 0)) {
        set_error(err, errsz, path, "invalid arguments", 0);
        return -1;
    }

    char resolved[PATH_MAX];
    const char *target = path;
    struct stat st;
    if (lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) {
        if (realpath(path, resolved))
            target = resolved;
        else {
            int e = errno;
            set_error(err, errsz, path, "cannot resolve symlink", e);
            return -1;
        }
    }
    mode_t mode = 0644;
    if (stat(target, &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            set_error(err, errsz, path, "is a directory", 0);
            return -1;
        }
        mode = st.st_mode & 07777;
    } else if (errno != ENOENT) {
        int e = errno;
        set_error(err, errsz, path, "stat failed", e);
        return -1;
    }

    const char *slash = strrchr(target, '/');
    char *dir = NULL;
    if (!slash) {
        dir = strdup(".");
    } else if (slash == target) {
        dir = strdup("/");
    } else {
        size_t n = (size_t)(slash - target);
        dir = malloc(n + 1);
        if (dir) {
            memcpy(dir, target, n);
            dir[n] = '\0';
        }
    }
    if (!dir) {
        set_error(err, errsz, path, "out of memory", 0);
        return -1;
    }
    size_t dlen = strlen(dir);
    size_t tlen = strlen(".atlas-edit.tmp.XXXXXX");
    char *tmp = malloc(dlen + 1 + tlen + 1);
    if (!tmp) {
        free(dir);
        set_error(err, errsz, path, "out of memory", 0);
        return -1;
    }
    if (strcmp(dir, "/") == 0)
        snprintf(tmp, dlen + 1 + tlen + 1, "/%s", ".atlas-edit.tmp.XXXXXX");
    else
        snprintf(tmp, dlen + 1 + tlen + 1, "%s/%s", dir,
                 ".atlas-edit.tmp.XXXXXX");
    free(dir);

    int fd = mkstemp(tmp);
    if (fd < 0) {
        int e = errno;
        free(tmp);
        set_error(err, errsz, path, "cannot create temp file", e);
        return -1;
    }
    if (fchmod(fd, mode) != 0) {
        int e = errno;
        close(fd);
        unlink(tmp);
        free(tmp);
        set_error(err, errsz, path, "fchmod failed", e);
        return -1;
    }
    int werr = 0;
    if (write_all(fd, data ? data : "", len, &werr) != 0) {
        close(fd);
        unlink(tmp);
        free(tmp);
        set_error(err, errsz, path, "write failed", werr);
        return -1;
    }
    if (fsync(fd) != 0) {
        int e = errno;
        close(fd);
        unlink(tmp);
        free(tmp);
        set_error(err, errsz, path, "fsync failed", e);
        return -1;
    }
    if (close(fd) != 0) {
        int e = errno;
        unlink(tmp);
        free(tmp);
        set_error(err, errsz, path, "close failed", e);
        return -1;
    }
    if (rename(tmp, target) != 0) {
        int e = errno;
        unlink(tmp);
        free(tmp);
        set_error(err, errsz, path, "rename failed", e);
        return -1;
    }
    free(tmp);
    return 0;
}
