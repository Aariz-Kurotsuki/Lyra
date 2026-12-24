#ifndef ATE_FILEIO_H
#define ATE_FILEIO_H

#include <stddef.h>

/* Reads a regular file into a malloc'd NUL-terminated buffer. */
int ate_file_read(const char *path, char **out, size_t *out_len, char *err,
                  size_t errsz);

/* Writes atomically through a temp file in the same directory. Resolves
 * symlinks so an existing link keeps pointing at its target. */
int ate_file_write_atomic(const char *path, const char *data, size_t len,
                          char *err, size_t errsz);

#endif
