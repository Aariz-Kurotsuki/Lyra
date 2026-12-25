#ifndef ATE_PROJECT_H
#define ATE_PROJECT_H

#include <stdbool.h>
#include <stddef.h>

/* Display-free project helpers for the sidebar, quick open and project
 * search. Everything is incremental and bounded: directory listings are read
 * one level at a time, scans and searches advance in small steps so the UI can
 * stay responsive, hidden/ignored directories and binary-looking files are
 * skipped, and symlinks are never followed. */

#define ATE_PROJECT_MAX_HITS 500
#define ATE_PROJECT_MAX_FILES 4000

/* One directory level, sorted (folders first, then case-insensitive name). */
typedef struct {
    char **names; /* basenames, malloc'd */
    bool *is_dir;
    size_t count;
    bool truncated; /* more entries existed than the requested limit */
} AteProjectDirList;

/* Lists a single directory under project_root. rel_dir is "" for the root or
 * a validated relative path. Returns 0 on success. */
int ate_project_list_dir(const char *project_root, const char *rel_dir,
                         size_t max_entries, AteProjectDirList *out, char *err,
                         size_t errsz);
void ate_project_dir_free(AteProjectDirList *list);

/* Incremental recursive scan collecting relative file paths. */
typedef struct AteProjectScan AteProjectScan;

AteProjectScan *ate_project_scan_new(const char *project_root, size_t max_files);
void ate_project_scan_free(AteProjectScan *scan);

/* Advances the scan by at most work_budget directories (0 = 256). Returns
 * true while more work remains. */
bool ate_project_scan_step(AteProjectScan *scan, size_t work_budget);
bool ate_project_scan_done(const AteProjectScan *scan);
size_t ate_project_scan_count(const AteProjectScan *scan);
const char *ate_project_scan_file(const AteProjectScan *scan, size_t index);
bool ate_project_scan_truncated(const AteProjectScan *scan);

/* One project search result. line and col are 1-based (byte column). */
typedef struct {
    char *rel;
    size_t line;
    size_t col;
    char *preview;
} AteProjectHit;

/* Incremental literal search across project files. */
typedef struct AteProjectSearch AteProjectSearch;

AteProjectSearch *ate_project_search_new(const char *project_root,
                                         const char *needle,
                                         bool case_sensitive);
void ate_project_search_free(AteProjectSearch *search);

/* Searches up to file_budget files (0 = 4) and discovers more files as
 * needed. Returns true while more work remains. */
bool ate_project_search_step(AteProjectSearch *search, size_t file_budget);
bool ate_project_search_done(const AteProjectSearch *search);
size_t ate_project_search_count(const AteProjectSearch *search);
const AteProjectHit *ate_project_search_hit(const AteProjectSearch *search,
                                            size_t index);
bool ate_project_search_truncated(const AteProjectSearch *search);
size_t ate_project_search_files_read(const AteProjectSearch *search);

#endif
