#ifndef ATE_UI_PROJECT_UI_H
#define ATE_UI_PROJECT_UI_H

#include <gtk/gtk.h>
#include <stdbool.h>
#include <stddef.h>

/* Project tools shared by the window: lazy folder sidebar, quick open and
 * project-wide search. All work is incremental and cancellable. The widgets
 * are owned by this module and destroyed with the parent window. */

typedef struct AteProjectUi AteProjectUi;

typedef void (*AteProjectOpenFn)(void *user, const char *path, size_t line,
                                 size_t col);
typedef void (*AteProjectChangedFn)(void *user, const char *root);
typedef const char *(*AteProjectActivePathFn)(void *user);
typedef void (*AteProjectFocusFn)(void *user);

AteProjectUi *ate_project_ui_new(GtkWindow *window, AteProjectOpenFn open_fn,
                                 AteProjectChangedFn changed_fn,
                                 AteProjectActivePathFn active_path_fn,
                                 AteProjectFocusFn focus_fn, void *user);
void ate_project_ui_free(AteProjectUi *pui);

/* Widgets to pack: sidebar is a left revealer, search a right revealer,
 * quick open a centered overlay panel plus a full-size scrim. */
GtkWidget *ate_project_ui_sidebar(AteProjectUi *pui);
GtkWidget *ate_project_ui_search_panel(AteProjectUi *pui);
GtkWidget *ate_project_ui_quick_scrim(AteProjectUi *pui);
GtkWidget *ate_project_ui_quick_open(AteProjectUi *pui);

void ate_project_ui_set_project(AteProjectUi *pui, const char *root);
const char *ate_project_ui_project(const AteProjectUi *pui);

bool ate_project_ui_sidebar_visible(const AteProjectUi *pui);
void ate_project_ui_set_sidebar_visible(AteProjectUi *pui, bool visible);

bool ate_project_ui_quick_open_visible(const AteProjectUi *pui);
void ate_project_ui_show_quick_open(AteProjectUi *pui);
void ate_project_ui_hide_quick_open(AteProjectUi *pui);

bool ate_project_ui_search_visible(const AteProjectUi *pui);
void ate_project_ui_show_search(AteProjectUi *pui);
void ate_project_ui_hide_search(AteProjectUi *pui);
void ate_project_ui_focus_search(AteProjectUi *pui);

void ate_project_ui_reveal_active(AteProjectUi *pui);
void ate_project_ui_choose_folder(AteProjectUi *pui);

#endif
