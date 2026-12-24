# ATLAS Edit

A small, fast text editor for the ATLAS desktop, written from scratch in C99.

![ATLAS Edit showing a C file with syntax highlighting](docs/atlas-edit.png)

ATLAS Edit does not wrap GtkSourceView or any other editor widget. The text
buffer, undo system, syntax highlighter, file I/O and Cairo/Pango renderer are
its own, in a few thousand lines of readable C with only GTK3, Cairo and Pango
as dependencies.

## What makes it different

- **Own renderer and buffer** — instant startup, no heavy editor framework.
- **Constellation-aware** — publishes what you are editing to the ATLAS
  statusline and hands a project folder to ATLAS Terminal in one click.
- **Safe by default** — validated UTF-8 input, guarded reads, and atomic saves
  that preserve file mode and follow symlinks.
- **Typing-friendly undo** — a typed word is one undo step, not one per letter.
- **Five built-in themes** — Blue Rose (default), Rose, Midnight, Nord and Paper.

## Build and install

Dependencies: a C compiler, `make`, `pkg-config`, and the development headers
for GTK 3, Cairo and Pango (for example `libgtk-3-dev` on Debian/Ubuntu).

```sh
make
make test
sudo make install
```

The binary installs to `/usr/local/bin/atlas-edit`. Remove it with
`sudo rm /usr/local/bin/atlas-edit`. `make clean` removes local build output.

## Use it

```sh
atlas-edit                 # start with an empty buffer
atlas-edit file.c          # open a file (or create it on first save)
atlas-edit --theme nord file.md
atlas-edit --line 42 src/main.c
```

Missing files open as a new buffer with that path, so the first save writes
there. You can also drag a file onto the window.

### Keys

| Action | Keys |
| --- | --- |
| New / Open / Save / Save As | `Ctrl+N` / `Ctrl+O` / `Ctrl+S` / `Ctrl+Shift+S` |
| Find in file | `Ctrl+F`, `Enter` next, `Shift+Enter` previous, `Esc` closes |
| Go to line | `Ctrl+G` |
| Undo / Redo | `Ctrl+Z` / `Ctrl+Y` or `Ctrl+Shift+Z` |
| Copy / Cut / Paste | `Ctrl+C` / `Ctrl+X` / `Ctrl+V` (middle-click pastes too) |
| Select all | `Ctrl+A` |
| Toggle comment | `Ctrl+/` |
| Duplicate / delete line | `Ctrl+Shift+C` / `Ctrl+Shift+D` |
| Indent / outdent | `Tab` / `Shift+Tab` |
| Word / document movement | `Ctrl+Left` / `Ctrl+Right`, `Ctrl+Up` / `Ctrl+Down` |
| Cancel selection | `Esc` |
| Close | `Ctrl+Q` |

Mouse: click to place the caret, drag to select, double-click a word,
triple-click a line. The mouse wheel scrolls; hold `Shift` or use horizontal
scroll to pan sideways. Unsaved changes are confirmed before closing, opening
another file or quitting.

The header menu has theme selection, Save As, Find, Go to Line, Toggle Comment,
Duplicate Line, **Open Terminal Here** (starts `atlas-terminal` in the file's
folder when it is installed) and About.

## Configuration (optional)

Create `~/.config/atlas-edit/atlas-edit.conf` (or under
`$XDG_CONFIG_HOME/atlas-edit/atlas-edit.conf`). Missing files and unknown keys
are ignored.

```ini
theme=blue-rose
font=Monospace
font_size=12
tab_width=4
auto_indent=true
line_numbers=true
```

`theme` accepts `blue-rose`, `rose`, `midnight`, `nord` or `paper`. Setting
`ATLAS_EDIT_THEME` or passing `--theme NAME` overrides the config file.

## Integration

ATLAS Edit is a node in the ATLAS constellation (contract v1).

**Publishes:** `<cache>/atlas-edit/status.json` (cache = `$ATLAS_CACHE_DIR`,
else `$XDG_CACHE_HOME`, else `~/.cache`), written atomically about 180 ms after
edits, cursor moves or theme changes and removed on exit.

```json
{
  "node": "atlas-edit",
  "contract": 1,
  "version": "0.1.0",
  "present": true,
  "pid": 12345,
  "updated": 1798149562,
  "path": "/home/user/project/sample.c",
  "modified": false,
  "line": 12,
  "col": 5,
  "lines": 20,
  "lang": "C",
  "theme": "blue-rose"
}
```

`path` is empty for an untitled buffer, `line` and `col` are 1-based, and
`col` counts characters for display.

**Reads:** nothing it depends on. If `atlas-terminal` is absent, Open Terminal
Here shows a clear message and the editor keeps working.

**One-line hook for other nodes:**

```sh
atlas-edit --status --json
```

This prints the current status file, or
`{"node":"atlas-edit","contract":1,"version":"0.1.0","present":false}` when
ATLAS Edit is not running. Treat the file as absent if the process is gone or
the JSON is invalid.

## Limitations in 0.1.0

This is the single-document milestone. There are no tabs or split views yet,
and no session restore. Files must be valid UTF-8 (NUL bytes and binary files
are rejected). Find is a literal in-file search without replace or regular
expressions. Long lines scroll horizontally rather than wrapping. External
changes to an open file are not watched.

## Development

`make test` builds and runs the core self-tests (buffer, undo/redo, UTF-8,
atomic file I/O, highlighter and status output) without a display or GTK.
Source layout and design notes are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Licence

MIT — see [LICENSE](LICENSE).
