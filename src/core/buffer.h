#ifndef ATE_BUFFER_H
#define ATE_BUFFER_H

#include <stdbool.h>
#include <stddef.h>

/* Line-oriented UTF-8 text buffer with byte columns and snapshot undo. */
typedef struct {
    char *data;
    size_t len;
} AteLine;

typedef struct {
    size_t line;
    size_t before_line, before_col;
    size_t after_line, after_col;
    AteLine *old_lines;
    size_t old_count;
    AteLine *new_lines;
    size_t new_count;
    bool mergeable;
} AteUndo;

typedef struct {
    AteLine *lines;
    size_t count;
    size_t cap;
    char *path;
    bool crlf;
    bool modified;
    AteUndo *undo;
    size_t undo_count, undo_cap;
    AteUndo *redo;
    size_t redo_count, redo_cap;
} AteBuffer;

void ate_buffer_init(AteBuffer *b);
void ate_buffer_free(AteBuffer *b);
void ate_buffer_reset(AteBuffer *b, const char *path);
int ate_buffer_load(AteBuffer *b, const char *path, char *err, size_t errsz);
int ate_buffer_save(AteBuffer *b, const char *path, char *err, size_t errsz);
void ate_buffer_set_text(AteBuffer *b, const char *data, size_t len);

size_t ate_buffer_line_len(const AteBuffer *b, size_t line);

/* Replace [sline:scol, eline:ecol) with bytes in text. Positions are byte
 * offsets and may be within UTF-8 code points only at valid boundaries.
 * Inserted CRLF is normalized to LF. Records one undo step. */
void ate_buffer_replace(AteBuffer *b, size_t sline, size_t scol,
                        size_t eline, size_t ecol, const char *text,
                        size_t len);

/* Allocate UTF-8 text for the given range (free with free()). out_len may be
 * NULL. Returns NULL on allocation failure. */
char *ate_buffer_get_text(const AteBuffer *b, size_t sline, size_t scol,
                          size_t eline, size_t ecol, size_t *out_len);
char *ate_buffer_to_string(const AteBuffer *b, size_t *out_len);

bool ate_buffer_undo(AteBuffer *b, size_t *line, size_t *col);
bool ate_buffer_redo(AteBuffer *b, size_t *line, size_t *col);

size_t ate_utf8_prev(const char *s, size_t i);
size_t ate_utf8_next(const char *s, size_t len, size_t i);
bool ate_utf8_valid(const char *s, size_t len);

#endif
