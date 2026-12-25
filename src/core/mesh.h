#ifndef ATE_MESH_H
#define ATE_MESH_H

#include <stdbool.h>
#include <stddef.h>

/* Passive read-only view of sibling ATLAS constellation nodes, discovered
 * from their contract-v1 status.json files. Nothing is polled or spawned;
 * callers load the mesh when convenient (startup, window focus, CLI). */

typedef enum {
    ATE_MESH_TERMINAL = 0,
    ATE_MESH_ATEX,
    ATE_MESH_ATFIND,
    ATE_MESH_DISK,
    ATE_MESH_MONITOR,
    ATE_MESH_COUNT
} AteMeshKind;

typedef struct {
    bool present;
    long pid;
    long updated;
    char version[32];
    char cwd[512];
    char theme[32];
    char branch[128];
    char root[512];
    char state[16];
    double cpu;
    double mem_pct;
    unsigned long long entries;
    unsigned long long disk;
} AteMeshNode;

typedef struct {
    AteMeshNode node[ATE_MESH_COUNT];
} AteMesh;

const char *ate_mesh_node_id(AteMeshKind kind);
const char *ate_mesh_node_label(AteMeshKind kind);

/* Load using <cache> from ATLAS_CACHE_DIR, XDG_CACHE_HOME or ~/.cache. */
void ate_mesh_load(AteMesh *mesh);
/* Load from an explicit cache root directory (for tests and embedding). */
void ate_mesh_load_root(AteMesh *mesh, const char *cache_root);

/* One-line status-bar summary of present nodes, or NULL when none are
 * present. Caller frees. */
char *ate_mesh_summary(const AteMesh *mesh);
/* Multi-line human detail for tooltips, or NULL when none are present. */
char *ate_mesh_details(const AteMesh *mesh);
/* Contract-v1 JSON including a "mesh" object for present nodes (free()). */
char *ate_mesh_json(const AteMesh *mesh);

/* CLI helper; prints human text or JSON to stdout and returns 0. */
int ate_mesh_print(bool json);

#endif
