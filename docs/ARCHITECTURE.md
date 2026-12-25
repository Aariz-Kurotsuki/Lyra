# ATLAS Edit architecture

ATLAS Edit is split into a display-free core (`src/core`) and a GTK3/Cairo UI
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
  JavaScript, JSON, Markdown and Shell, selected from the file extension.
  Each line returns spans (byte ranges + token kind) and a carry-over state
  for multi-line block comments. No regex library.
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
- **`session.c` / `session.h`** — reads and writes the last-session JSON
  (`version`, absolute `path`, 1-based `line` and byte `col`) under
  `<state>/atlas-edit/session.json` (state root = `$ATLAS_STATE_DIR`, else
  `$XDG_STATE_HOME`, else `~/.local/state`). Loads are bounded to 16 KiB,
  require version 1, an absolute UTF-8 path without control bytes, and
  in-range positions; anything else fails closed and zeros the result. Saves
  validate first and use the atomic writer.
- **`status.c` / `status.h`** — builds the contract-v1 JSON in memory with the
  shared JSON writer and writes it with the atomic file writer to
  `<cache>/atlas-edit/status.json`. `--status --json` prints the file, or a
  minimal `present:false` object. `ate_status_remove` deletes it on exit.

## UI

- **`theme.c` / `theme.h`** — five palettes (window, header, gutter, status
  bar, selection, cursor and nine token colours) plus the token enum's colour
  slots. Theme changes regenerate the small GTK CSS provider used by the
  window.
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
- **`main.c`** — CLI parsing (`--status`, `--mesh`, `--json`, `--no-restore`),
  optional config, header bar, header menu, two-row find/replace bar with
  live match count, status bar with optional constellation readout, dialogs
  (Open, Save As, Go to Line, About, error and discard confirmation),
  drag-and-drop of `text/uri-list`, and the debounced status writer. On a
  no-argument start it restores a saved session only if the path is still a
  regular file and opening succeeds; failures fall back to a blank document.
  The same debounced timer writes the session (absolute path plus cursor) and
  `destroy` syncs it once more, while a blank buffer removes it. The mesh
  readout is refreshed at startup and on window focus-in, never on a timer. A
  `GFileMonitor` watches the open file's path; events are debounced 220 ms and
  reconciled against a stored mtime-nanosecond/size stamp so ATLAS Edit's own
  atomic saves are ignored. Clean buffers reload automatically, modified
  buffers get a top banner with Reload (confirm first) and Dismiss, and a
  removed file shows a notice until saved. The status timer is replaced on
  each change; on shutdown pending timers and the monitor are released and
  the status file is deleted in `destroy`.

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
  absolute path required, no control characters, bounded positions, and
  fallback to a blank document on any failure. No file contents or unsaved
  edits are ever written to the session file.
- External file changes are only applied automatically when the buffer is
  unmodified. Modified buffers require explicit confirmation before reload,
  invalid UTF-8 on disk is skipped with a banner, and own atomic saves are
  filtered by the disk stamp.
- No network access, telemetry, background daemons or polling of other
  processes.

## Tests

`tests/test_core.c` covers buffer construction, editing, slicing, typing
coalescing, undo/redo, UTF-8 validation and stepping, atomic save with CRLF,
mode preservation, symlink handling, highlighter spans and multi-line state,
literal search/count and single-step replace-all (including non-merging
undo), JSON field extraction and malformed-input cases, bounded file reads,
session save/load validation and rejection paths, constellation mesh parsing
with malformed/dead-pid/present:false cases, and the status writer/reader.
