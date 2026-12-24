#ifndef ATE_SEARCH_H
#define ATE_SEARCH_H

#include <stdbool.h>
#include <stddef.h>

#include "core/buffer.h"

/* Literal, line-aware search helpers. Matching is byte-wise; when
 * case_sensitive is false only ASCII letters are folded, matching the
 * editor's find behavior. */

/* Count non-overlapping matches of needle across all lines. */
size_t ate_search_count(const AteBuffer *b, const char *needle,
                        bool case_sensitive);

/* Replace every non-overlapping literal match as one undoable buffer edit
 * (the whole file is one undo record). Returns the number of replacements,
 * or -1 on invalid UTF-8 replacement or allocation failure; on failure the
 * buffer is left unchanged. */
long ate_search_replace_all(AteBuffer *b, const char *needle,
                            const char *replacement, bool case_sensitive);

#endif
