#ifndef ATE_GITREPO_H
#define ATE_GITREPO_H

#include <stdbool.h>
#include <stddef.h>

/* Read-only, shell-free git metadata lookup: walks up to find .git (directory
 * or worktree/submodule gitdir file), reads its config for a remote URL
 * (origin preferred) and HEAD for the current branch. All reads are bounded
 * and failures leave fields empty. */

typedef struct {
    char root[1024];       /* repository worktree root, absolute */
    char host[128];        /* remote host, lower-case */
    char owner[256];       /* owner or group path (may contain '/') */
    char repo[128];        /* repository name without .git */
    char branch[128];      /* branch name or detached commit id */
    char remote_url[512];  /* raw remote URL */
} AteGitRepo;

/* Finds the repository containing path (file or directory). Returns true when
 * a .git root was found, even if no usable remote exists. */
bool ate_git_repo_lookup(const char *path, AteGitRepo *out);

/* Parses https/ssh/git/scp-like remote URLs into host, owner and repo.
 * Trailing ".git" and slashes are stripped. Returns false on invalid input. */
bool ate_git_parse_remote(const char *url, char *host, size_t hostsz,
                          char *owner, size_t ownersz, char *repo,
                          size_t reposz);

/* Computes the URL path of file inside repo root (relative, '/'-separated).
 * Fails if the file is outside the root or the path is invalid. */
bool ate_git_file_rel(const AteGitRepo *repo, const char *file, char *out,
                      size_t outsz);

#endif
