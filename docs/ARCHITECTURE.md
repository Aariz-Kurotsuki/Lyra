# Lyra architecture

Lyra (binary and node id `atlas-edit`) is split into a display-free core
(`src/core`) and a GTK3/Cairo UI
(`src/ui`). The core links and tests without GTK.

## Core

- **`buffer.c` / `buffer.h`** — `AteBuffer` stores a file as an array of
  `AteLine` byte strings with no embedded newlines, keeping a trailing empty
  line when the file ends with a newline. CRLF files are detected on load and
  saved back as CRLF; pasted CRLF is normalized to LF. Positions are byte
  offsets at UTF-8 boundaries. `ate_buffer_replace` stores snapshot undo
  records (old and new line blocks, cursor before/after), capped at 512
  steps. Plain single-line insertions that continue the previous typing run
  are merged into the same undo record; undo/redo marks a record non-mergeable
  so new typing after a jump starts a fresh step. Undo history is cleared on
  load and on `ate_buffer_set_text`.
- **`fileio.c` / `fileio.h`** — guarded reads reject directories and size
  buffers from `fstat` when possible. `ate_file_read_bounded` reads small
  regular files (status/session JSON) up to a byte cap and rejects NUL bytes;
  `ate_mkdir_p` creates state directories with a caller-supplied mode.
  `ate_file_write_atomic` resolves symlinks with `realpath`, copies the
  existing mode (new files get `0644`), writes a `mkstemp` file in the target
  directory, `fsync`s it and renames it over the target. Errors are reported
  with the path and `strerror`.
- **`highlight.c` / `highlight.h`** — small line tokenizers for C, Python,
  JavaScript, JSON, Markdown and Shell, plus a generic tokenizer driven by
  custom language extensions (keywords, types, strings, comments, numbers,
  punctuation). Custom languages match exact basenames and extensions before
  built-ins and carry custom ids as registry indexes from
  `ATE_LANG_CUSTOM_BASE`; `ate_lang_line_comment` supplies the comment
  prefix. Each line returns spans (byte ranges + token kind) and a carry-over
  state for multi-line block comments. No regex library.
- **`extension.c` / `extension.h`** — declarative `.ly` manifest registry
  (no code execution). Line-based `key=value` parsing requires `format=1`,
  validates `kind` (`language`/`host`) and an id of
  `[A-Za-z0-9_-]{1,31}`, strips one matching quote pair, normalizes
  extension lists and replaces duplicate ids. `kind=language` fields:
  `extensions`, `filenames`, `line_comment`, paired
  `block_start`/`block_end`, `quotes`, `keywords`, `types`.
  `kind=host` fields: `hosts` (comma/space tokens, case-insensitive),
  `repo_url`, `file_url`; URL templates expand `{host}`, `{owner}`,
  `{repo}`, `{branch}`, `{path}`, `{line}` with percent-encoding and
  reject unknown placeholders. Files are capped at 32 KiB, directories load
  sorted `*.ly` files (max 256, max 64 loaded); old `.ate` files are
  ignored. Search order:
  `ATLAS_EDIT_EXTENSIONS` (colon-separated) or XDG system data dirs then
  user config/data dirs under `atlas-edit/extensions` so user files override
  by id. A lazy global registry feeds the highlighter and UI.
- **`gitrepo.c` / `gitrepo.h`** — shell-free, bounded git metadata reader
  used for the status-bar repository label and host links. Walks up from a
  path to a `.git` directory or `gitdir:` file (linked worktrees/submodules,
  following `commondir`), parses only `remote` url and `HEAD` (branch or
  detached commit) from `.git/config` and `.git/HEAD`, preferring
  `origin`. Parses https/ssh/git/scp-style remotes, strips credentials,
  ports, `.git` and trailing slashes, and keeps nested GitLab group paths in
  `owner`. `ate_git_file_rel` yields the path relative to the worktree root
  (rejecting files outside it). Missing, malformed or oversized metadata fails
  closed.
- **`search.c` / `search.h`** — line-aware literal search: `ate_search_count`
  counts non-overlapping matches and `ate_search_replace_all` rebuilds the
  whole buffer in memory and commits it as one undo record (marked
  non-mergeable so the next typing run starts a fresh step). Invalid UTF-8
  replacements are rejected before the buffer is touched.
- **`json.c` / `json.h`** — shared defensive JSON helpers: extract one
  top-level field from a flat object while validating the whole document
  (strings decoded, nested values skipped with a depth limit, trailing
  garbage rejected), an exact non-truncating variant for paths, and a string
  writer that escapes quotes, backslashes and controls.
- **`mesh.c` / `mesh.h`** — passive, read-only reader for sibling contract-v1
  status files (`atlas-terminal`, `atex`, `atfind`, `atlas-disk`,
  `atlas-monitor`) under the cache root.
  Reads are bounded to 64 KiB, parse JSON fields through `json.c`, require
  matching `node` and `present:true`, and treat dead pids as absent. Produces
  a compact status-bar summary, multiline tooltip details, structured JSON
  and the `--mesh` CLI output. Nothing is polled or spawned.
- **`project.c` / `project.h`** — display-free helpers for the sidebar, quick
  open and project search, all bounded and incremental. `ate_project_list_dir`
  lists one directory level (hidden entries skipped, folders first,
  case-insensitive name order, entries with common binary extensions filtered,
  symlinks reported as files and never followed, hard entry cap).
  `AteProjectScan` is a breadth-first project walker driven one step at a time:
  it keeps a directory queue, skips hidden and ignored folders
  (`node_modules`, `build`, `dist`, `target`, `__pycache__`, `CMakeFiles`,
  `out`, `vendor`, `.git`), stores relative paths, and sorts the collected
  files when the budget (default 256 directories, `ATE_PROJECT_MAX_FILES` =
  4,000 files) is reached or the walk completes. `AteProjectSearch` reuses the
  scan and advances a few files per step: literal match (case-sensitive
  toggle), at most 8 hits per line/file (up to `ATE_PROJECT_MAX_HITS` = 500),
  files over 256 KiB skipped, NUL bytes or invalid UTF-8 / control-heavy files
  treated as binary, one hit per matching line with a 1-based byte column and a
  160-byte UTF-8-safe trimmed preview. Both structures are cancellable and hold
  no GTK state.
- **`session.c` / `session.h`** — reads and writes the session JSON under
  `<state>/atlas-edit/session.json` (state root = `$ATLAS_STATE_DIR`, else
  `$XDG_STATE_HOME`, else `~/.local/state`). Version 2 stores up to 32 tabs
  (absolute UTF-8 path without control bytes, 1-based `line` and byte `col`),
  the active tab index, an optional absolute project folder and a sidebar
  boolean. Loads are bounded to 64 KiB, validate every field (absolute paths,
  no controls, bounded positions, `active < tab_count`, empty or absolute
  project) and still accept version 1 (`path`/`line`/`col`) as a single tab;
  anything else fails closed and zeros the result. Zero tabs are allowed when
  a project is present; saves reject an empty session with no project and use
  the atomic writer.
- **`status.c` / `status.h`** — builds the contract-v1 JSON in memory with the
  shared JSON writer and writes it with the atomic file writer to
  `<cache>/atlas-edit/status.json`. `--status --json` prints the file, or a
  minimal `present:false` object. `ate_status_remove` deletes it on exit.

## UI

- **`theme.c` / `theme.h`** — six dark palettes (window, header, gutter,
  status bar, selection, cursor and nine token colours) plus the token enum's
  colour slots. Theme changes regenerate the GTK CSS provider used by the window and
  editor; CSS also themes the tab strip, sidebar, search panel, quick-open
  overlay, find bar, tooltips and in-app dialogs. When the window is composited
  (RGBA visual available) and `header_transparency` / `sidebar_transparency`
  are above 0, the window background becomes transparent, the header bar, tab
  strip and side panels take the matching alpha, and the editor, home page,
  status bar, find bar, menus and dialogs stay opaque; without a compositor
  every surface stays opaque.
- **`editor.c` / `editor.h`** — the editing widget. It is a `GtkDrawingArea`
  plus a thin vertical scrollbar. `on_draw` paints the background, current
  line, gutter, selection rectangles, token-coloured lines through a single
  `PangoLayout`, and the caret; only visible lines are laid out. Highlight
  state is cached per line and invalidated on edits. Input is handled in
  `handle_key` (movement, selection, Tab indentation, auto-indent Enter,
  clipboard, undo/redo, line duplicate/delete, comment toggle); mouse
  handlers do click/drag/double/triple selection, middle-click paste and
  wheel/horizontal scrolling. A timer blinks the caret; it is only a UI
  redraw and does no I/O. Clipboard paste is asynchronous via GTK. The editor
  exposes match counting and single-step replace-all to the find bar;
  `ate_editor_goto_position` places the cursor at a validated 1-based
  line/column and clamps to a UTF-8 boundary. Save resolves the language
  before calling the buffer save so a path aliasing `buf.path` cannot go
  stale. Reload keeps the cursor line/column where possible while
  `ate_editor_matches_data` compares disk bytes against buffer lines
  (accepting LF or CRLF separators).
- **`project_ui.c` / `project_ui.h`** — project-facing widgets on top of
  `project.c`, wired to `main.c` through open/change/active-path/focus
  callbacks. The sidebar is a `GtkTreeView` over a lazy `GtkTreeStore`
  (icon, name, relative path, is-dir, loaded, dummy-placeholder columns) with
  one-level loading on row-expanded, double-click activation, an Open Folder
  chooser, reveal-active-file (expands ancestors and selects the row), and a
  placeholder when no project is set. Quick open is an overlay panel with a
  scrim, search entry and `GtkListBox`: results are scored (basename prefix >
  basename contains > path contains > subsequence), refreshed on an 80 ms
  throttle from an idle scan in 400-directory steps, and navigated with
  Up/Down/Enter/Esc. Project search has an entry, case toggle, 180 ms debounce
  and an idle search advancing 4 files per step; results show `basename:line`
  plus preview and activate an open at the hit's line and byte column. All
  scans/searches carry a generation counter; closing or changing the query
  cancels the previous one, and `ate_project_ui_free` stops timers before the
  widgets are destroyed. Revealers for the sidebar (242 px, slide right) and
  search panel (344 px, slide left) are plain children of the main box.
- **`main.c`** — CLI parsing (`--status`, `--mesh`, `--json`, `--no-restore`,
  `--project DIR`, `--theme`, `--line`, multiple files, `--`), optional config,
  header bar with sidebar/new/open/save/quick-open buttons and menu, scrollable
  tab strip, stack of per-tab pages (change banner + editor), two-row
  find/replace bar with live match count, status bar with optional
  constellation and repository (`owner/repo · branch`) readout, dialogs (Open, Save As, Go to Line, Settings,
  About, error and per-tab discard confirmation), drag-and-drop of
  `text/uri-list`, and the debounced status writer. The menu popover is
  wrapped in a scrolled window (max 600 px) so its items stay reachable on
  short screens. The window requests an RGBA visual when the screen is
  composited, publishes `_KDE_NET_WM_BLUR_BEHIND_REGION` rectangles for the
  header bar, tab strip and visible side panels when their blur prefs are on,
  and updates them on size changes and panel reveal/hide notifications. Git
  metadata for the active tab is cached by path (no re-read on keystrokes);
  switching path, saving as, or switching tabs refreshes it. Host menu items
  relabel to the matched host extension name, build a URL only from validated
  templates, refuse non-http(s) results, require the file to be inside the
  repository root, and open it with `xdg-open` via `g_spawn_async` argv.
  Missing repository, remote, host extension, `xdg-open` or invalid URL shows
  a clear error.
  Config keys are read at start and written by the Settings dialog
  (`config_save`, atomic via `g_file_set_contents`). The Settings dialog
  holds the editor toggles (`line_numbers`, `relative_line_numbers`,
  `indent_guides`) above the existing header/sidebar transparency and blur
  controls; editor toggles call `apply_editor_config` across every open tab.
  The Cairo editor draws Neovim-style relative line numbers (cursor line
  absolute, other visible lines `abs(line - cursor_line)`) in the same
  right-aligned gutter, and draws small indent guide blocks at each leading
  indentation stop of lines whose leading whitespace contains spaces or tabs.
  The current language extension can disable guides and override the indent
  width/color (`indent_guides`, `indent_width`, `indent_guide_color`);
  otherwise the theme dim color is blended at low alpha. `ATLAS_EDIT_GLASS=1`
  forces the glass path on a non-composited test display and
  `ATLAS_EDIT_DUMP_CSS=path` writes the generated CSS for verification. A fixed array of up to 32 `Tab` records holds each
  editor, its widgets, watch state and change bar; the active tab is always
  valid (closing the last tab resets it to an empty untitled document). Opening
  an already-open canonical path focuses its tab; a pristine untitled active
  tab is reused for new/open operations. Editor change callbacks carry the
  `Tab*` and are suppressed while themes are applied across tabs. On a
  no-argument start the window restores the saved session: only tabs whose
  paths still exist as regular files are reopened, missing ones are skipped,
  the nearest remaining tab becomes active, and saved project/sidebar state is
  applied (a `--project` argument overrides it). The debounced timer writes the
  session (named tabs in order with cursors, active named-tab index, project,
  sidebar) and `destroy` syncs it once more; a session with no named tabs and
  no project is removed. On exit the window disarms every monitor and timer,
  frees the project UI, removes the status file and frees each tab's editor
  before quitting. The mesh readout is refreshed at startup and on window
  focus-in, never on a timer. Each tab has its own `GFileMonitor` on the open
  path; events are debounced 220 ms per tab and reconciled against a stored
  mtime-nanosecond/size stamp so Lyra's own atomic saves are ignored.
  Clean buffers reload automatically, modified buffers get a tab-local banner
  with Reload (confirm first) and Dismiss, and a removed file shows a notice
  until saved. Ctrl+Q, window close and closing a modified tab confirm each
  modified buffer in turn (Save/Discard/Cancel).

## Safety choices

- Invalid UTF-8, NUL bytes and directories are rejected at the core boundary;
  UI operations never call `ate_buffer_replace` with unvalidated text.
- All allocations and file operations check failures. Undo coalescing rolls
  back the record on allocation failure.
- Config parsing is line-based, trims whitespace and comments, ignores
  unknown keys and clamps numeric ranges.
- External programs are started with `g_spawn_async` using an argv vector and
  no shell.
- Sibling status files are treated as untrusted input: bounded reads, no NUL
  bytes, bounded JSON nesting, live-pid checks and fallback to absent.
- Session files are untrusted too: bounded reads, exact version/path fields,
  absolute path required, no control characters, bounded positions and
  per-field validation, and fallback to a blank document on any failure. No
  file contents, untitled buffers or unsaved edits are written to the session
  file.
- Project listing, scanning and searching are read-only, bounded (directory
  entry caps, ignored/hidden directories, 4,000-file cap, 500-hit cap, 256 KiB
  file cap), incremental, cancelable, and never follow symlinks. Binary or
  non-UTF-8 files are skipped rather than decoded.
- External file changes are only applied automatically when the buffer is
  unmodified. Modified buffers require explicit confirmation before reload,
  invalid UTF-8 on disk is skipped with a banner, and own atomic saves are
  filtered by the disk stamp.
- Extensions are untrusted, declarative input only: size/count caps, strict
  id/kind/format validation, quote stripping, no code loading, no network
  access, unknown keys/malformed files skipped, and overrides by id from user
  directories. Host URL templates cannot trigger anything unless the user
  invokes the menu action; only http(s) URLs are handed to `xdg-open`.
- Git metadata reads are bounded to regular files within the discovered
  `.git` location; no git binary, no subprocess, no network.
- No network access, telemetry, background daemons or polling of other
  processes.

## Tests

`tests/test_core.c` covers buffer construction, editing, slicing, typing
coalescing, undo/redo, UTF-8 validation and stepping, atomic save with CRLF,
mode preservation, symlink handling, highlighter spans and multi-line state,
literal search/count and single-step replace-all (including non-merging
undo), JSON field extraction and malformed-input cases, bounded file reads,
project directory listing (sorting, hidden/binary/ignored skipping, symlink
handling), incremental scan caps and project-search hits/columns/previews,
session v1/v2 save/load validation and rejection paths, constellation mesh
parsing with malformed/dead-pid/present:false cases, the status
writer/reader, extension parsing/caps/override/highlighting/URL templates, and
git repository/worktree/remote parsing and relative-path checks.
`make test` runs 431 checks without a display.
