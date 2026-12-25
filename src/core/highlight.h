#ifndef ATE_HIGHLIGHT_H
#define ATE_HIGHLIGHT_H

#include <stdbool.h>
#include <stddef.h>

struct AteExtension;

typedef enum {
    ATE_TOK_KEYWORD = 0,
    ATE_TOK_TYPE,
    ATE_TOK_STRING,
    ATE_TOK_COMMENT,
    ATE_TOK_NUMBER,
    ATE_TOK_PREPROC,
    ATE_TOK_HEADER,
    ATE_TOK_LINK,
    ATE_TOK_PUNCT,
    ATE_TOK_COUNT
} AteTokKind;

typedef enum {
    ATE_LANG_PLAIN = 0,
    ATE_LANG_C,
    ATE_LANG_PYTHON,
    ATE_LANG_JS,
    ATE_LANG_JSON,
    ATE_LANG_MARKDOWN,
    ATE_LANG_SH,
    /* Extension languages use ATE_LANG_CUSTOM_BASE + registry index. */
    ATE_LANG_CUSTOM_BASE = 100
} AteLang;

typedef struct {
    size_t start;
    size_t end;
    AteTokKind kind;
} AteSpan;

AteLang ate_lang_from_path(const char *path);
const char *ate_lang_name(AteLang lang);
/* Single-line comment prefix for the language, or NULL when unknown. */
const char *ate_lang_line_comment(AteLang lang);
/* Manifest for a custom extension language, or NULL for built-ins/plain. */
const struct AteExtension *ate_lang_extension(AteLang lang);

/* Tokenizes one line. in_state holds cross-line block comment state and is
 * updated in place. Returns the number of spans written (at most cap). */
size_t ate_highlight_line(AteLang lang, const char *line, size_t len,
                          AteSpan *out, size_t cap, int *in_state);

#endif
