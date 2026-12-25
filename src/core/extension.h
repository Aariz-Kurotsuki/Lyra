#ifndef ATE_EXTENSION_H
#define ATE_EXTENSION_H

#include <stdbool.h>
#include <stddef.h>

/* Declarative Lyra extensions (*.ly): small key=value manifests loaded from
 * extension directories. Two kinds exist:
 *
 *   kind=language   file suffixes/filenames, comments, keyword and type lists
 *   kind=host       git host match list plus repository/file URL templates
 *
 * Extensions never run code, spawn processes or touch the network. Unknown
 * keys are ignored; malformed files are skipped and never crash the editor. */

#define ATE_EXT_MAX 64
#define ATE_EXT_ID_LEN 32
#define ATE_EXT_FILE_MAX (32 * 1024)

typedef enum {
    ATE_EXT_LANGUAGE = 0,
    ATE_EXT_HOST
} AteExtKind;

typedef struct AteExtension {
    char *id;
    char *name;
    AteExtKind kind;
    /* language */
    char *extensions;   /* comma/space separated suffixes, e.g. "rs" */
    char *filenames;    /* comma/space separated exact basenames */
    char *line_comment; /* e.g. "//" or "#" */
    char *block_start;  /* block comment opener, e.g. C-style slash-star */
    char *block_end;    /* block comment closer, e.g. star-slash */
    char *quotes;       /* string delimiter characters, default "'" + """ */
    char *keywords;
    char *types;
    /* indentation guide blocks (language extensions) */
    bool indent_guides;      /* true by default; manifest may disable */
    int indent_width;        /* 0 = use editor tab width, else 1..12 */
    char *indent_guide_color; /* optional #rrggbb block color */
    /* host */
    char *hosts;     /* comma/space separated host names */
    char *repo_url;  /* template; {host} {owner} {repo} */
    char *file_url;  /* template; adds {branch} {path} {line} */
} AteExtension;

typedef struct {
    AteExtension items[ATE_EXT_MAX];
    size_t count;
} AteExtensionRegistry;

void ate_ext_registry_init(AteExtensionRegistry *reg);
void ate_ext_registry_free(AteExtensionRegistry *reg);

/* Parses one manifest into reg. Fails closed with err on malformed input. */
bool ate_ext_load_file(AteExtensionRegistry *reg, const char *path, char *err,
                       size_t errsz);

/* Loads every *.ly file in dir (sorted, bounded). Returns files loaded. */
size_t ate_ext_load_dir(AteExtensionRegistry *reg, const char *dir);

/* Loads the standard extension directories. ATLAS_EDIT_EXTENSIONS, when set,
 * replaces them with a colon-separated directory list. */
size_t ate_ext_load_default(AteExtensionRegistry *reg);

const AteExtension *ate_ext_at(const AteExtensionRegistry *reg, size_t idx);
const AteExtension *ate_ext_find_id(const AteExtensionRegistry *reg,
                                    const char *id);
const AteExtension *ate_ext_find_host(const AteExtensionRegistry *reg,
                                      const char *host);

/* Process-wide registry used by the highlighter and host actions. Loaded
 * lazily from the default directories; ate_ext_reset_global is for tests. */
const AteExtensionRegistry *ate_ext_global(void);
void ate_ext_reset_global(void);

/* Expands {host} {owner} {repo} {branch} {path} {line} in tmpl. Values are
 * percent-encoded (path, owner and branch keep '/'). Returns malloc'd string
 * or NULL on unknown placeholder / allocation failure. */
char *ate_ext_expand_url(const char *tmpl, const char *host, const char *owner,
                         const char *repo, const char *branch,
                         const char *path, size_t line);

/* True when value contains token (comma/space separated), ASCII
 * case-insensitive. Used for suffix/filename/host lists. */
bool ate_ext_has_token(const char *list, const char *token);

#endif
