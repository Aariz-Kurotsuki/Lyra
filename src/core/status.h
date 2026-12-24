#ifndef ATE_STATUS_H
#define ATE_STATUS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *path;
    bool modified;
    size_t line;
    size_t col;
    size_t lines;
    const char *lang;
    const char *theme;
} AteStatus;

char *ate_status_path(void);
int ate_status_write(const AteStatus *st);
void ate_status_remove(void);
int ate_status_print_json(void);

#endif
