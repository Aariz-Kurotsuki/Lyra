#ifndef ATE_UI_EDITOR_H
#define ATE_UI_EDITOR_H

#include <gtk/gtk.h>

#include "core/buffer.h"
#include "ui/theme.h"

typedef struct AteEditor AteEditor;

/* Creates the editor widget (GtkScrolledWindow wrapper). */
GtkWidget *ate_editor_new(AteEditor **out, const AteTheme *theme);

/* Document lifecycle. */
int ate_editor_open(AteEditor *ed, const char *path, char *err, size_t errsz);
void ate_editor_new_document(AteEditor *ed);
bool ate_editor_save(AteEditor *ed, const char *path, char *err, size_t errsz);
bool ate_editor_save_current(AteEditor *ed, char *err, size_t errsz);
void ate_editor_close_document(AteEditor *ed);
int ate_editor_reload(AteEditor *ed, char *err, size_t errsz);
bool ate_editor_matches_data(const AteEditor *ed, const char *data, size_t len);

/* State. */
bool ate_editor_modified(const AteEditor *ed);
const char *ate_editor_path(const AteEditor *ed);
const char *ate_editor_title(const AteEditor *ed);
size_t ate_editor_line(const AteEditor *ed);
size_t ate_editor_col(const AteEditor *ed);
size_t ate_editor_lines(const AteEditor *ed);
const char *ate_editor_lang_name(const AteEditor *ed);
void ate_editor_set_theme(AteEditor *ed, const AteTheme *theme);
void ate_editor_configure(AteEditor *ed, const char *font_family, int font_size,
                          int tab_width, bool auto_indent,
                          bool show_line_numbers, bool relative_line_numbers,
                          bool show_indent_guides);
void ate_editor_focus_text(AteEditor *ed);
void ate_editor_grab_focus(AteEditor *ed);
void ate_editor_free(AteEditor *ed);
void ate_editor_new_document_path(AteEditor *ed, const char *path);
size_t ate_editor_display_col(const AteEditor *ed);

/* Called after any state change the window should reflect. */
void ate_editor_set_change_cb(AteEditor *ed, void (*cb)(void *), void *data);

/* Actions. */
void ate_editor_undo(AteEditor *ed);
void ate_editor_redo(AteEditor *ed);
void ate_editor_select_all(AteEditor *ed);
void ate_editor_goto_line(AteEditor *ed, size_t line1);
void ate_editor_goto_position(AteEditor *ed, size_t line1, size_t col1);
void ate_editor_find(AteEditor *ed, const char *needle, bool forward,
                     bool case_sensitive);
size_t ate_editor_count_matches(const AteEditor *ed, const char *needle,
                                bool case_sensitive);
long ate_editor_replace_all(AteEditor *ed, const char *needle,
                            const char *replacement, bool case_sensitive);
void ate_editor_toggle_comment(AteEditor *ed);
void ate_editor_duplicate_line(AteEditor *ed);
void ate_editor_delete_line(AteEditor *ed);
void ate_editor_indent(AteEditor *ed, bool outdent);
bool ate_editor_selection_text(AteEditor *ed, char **out, size_t *len);
bool ate_editor_insert_text(AteEditor *ed, const char *text, size_t len);
void ate_editor_copy(AteEditor *ed);
void ate_editor_cut(AteEditor *ed);
void ate_editor_paste(AteEditor *ed);

#endif
