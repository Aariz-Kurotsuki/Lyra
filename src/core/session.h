#ifndef ATE_SESSION_H
#define ATE_SESSION_H

#include <stdbool.h>
#include <stddef.h>

/* Last-session record: open file tabs with cursor positions, the active tab
 * and the project folder/sidebar state. Stored as JSON under the XDG state
 * directory (or ATLAS_STATE_DIR override). It never stores file contents or
 * unsaved edits. Version 1 single-file sessions are still readable. */

#define ATE_SESSION_MAX_TABS 32

typedef struct {
    char path[1024];
    size_t line; /* 1-based line */
    size_t col;  /* 1-based byte column */
} AteSessionTab;

typedef struct {
    AteSessionTab tabs[ATE_SESSION_MAX_TABS];
    size_t tab_count;
    size_t active;     /* 0-based; 0 when there are no tabs */
    char project[1024]; /* absolute folder path, or "" */
    bool sidebar;
} AteSession;

/* Reads/writes <state_root>/atlas-edit/session.json. Missing, malformed or
 * oversized files fail closed and leave out zeroed. */
bool ate_session_load(AteSession *out);
bool ate_session_load_root(AteSession *out, const char *state_root);
bool ate_session_save(const AteSession *s);
bool ate_session_save_root(const AteSession *s, const char *state_root,
                           char *err, size_t errsz);
void ate_session_remove(void);
void ate_session_remove_root(const char *state_root);

/* Full path to the session file (malloc'd), or NULL when no state root. */
char *ate_session_path(void);

#endif
