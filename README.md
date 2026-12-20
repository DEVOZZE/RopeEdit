# Persistent Rope Text Editor

A native Windows text editor in C++20 whose document **is** a persistent rope.
The rope is a C++ port of
[Persistent Rope Text Engine](https://github.com/DEVOZZE/Persistent_Rope_Text_Engine):
an immutable, structurally shared, AVL-balanced rope with version history and
a change-proportional diff.

The editor draws text straight from the rope. There is no second copy of the
document in a text widget. Every keystroke creates a new immutable version.
Undo, redo and jumping anywhere in history are O(1) pointer moves, and the
rope diff works out what changed.

## Features

- **Rope-only storage.** Each paint reads just the visible lines from the
  current version (O(log n) per line). Each edit is O(log n + B).
- **Undo groups.** A typed word, a run of backspaces, a paste, or typing over
  a selection is one undo step. Editing after an undo drops the redo tail.
- **History panel (Ctrl+H).** Every undo group is listed. Click one to jump to
  that version. Grey entries are the redo tail.
- **Rope menu.**
  - *Rope Inspector*: length, lines, tree height, node and leaf counts,
    versions kept.
  - *Compare Versions*: the rope diff between any two versions, with timing.
  - *Check Rope Invariants*: weights, lengths, newline counts, heights, AVL
    balance and leaf sizes.
- **Files.** Opens UTF-8 (with or without a BOM), UTF-16 LE/BE and ANSI files,
  and saves in the same encoding and the same line endings (CRLF or LF). Saving
  writes a temporary file and then renames it over the original. Files can be
  dropped onto the window. Typing a character and deleting it again counts as
  unmodified, because the check uses the rope diff.
- **Editing.**
  - Keys: arrows, Ctrl+arrows (word by word), smart Home, End, Page Up/Down,
    Ctrl+Backspace/Delete.
  - Enter keeps the line's indentation.
  - Mouse selection, double-click to select a word, Shift+click to extend.
  - Clipboard, Find / Find Next (F3), Go to Line.
- Line-number gutter, current-line highlight, per-monitor DPI awareness.
- Emoji and other non-BMP characters are handled as whole characters
  (surrogate pairs).

## Build

Windows 10/11. Either toolchain works; `build.bat` builds the tests, runs them,
then builds the editor.

```bat
build.bat          :: MinGW-w64 g++ (e.g. MSYS2 UCRT64 on PATH) -> build\RopeEditor.exe
build.bat msvc     :: Visual Studio 2019/2022 C++ tools         -> build\msvc\RopeEditor.exe
build.bat test     :: g++, tests only
build.bat clean
```

Run it:

```bat
build\RopeEditor.exe [file]
build\RopeEditor.exe --self-test C:\some\empty\folder
```

`--self-test` is a scripted smoke test of the real window. It creates a
20,000-line CRLF file with emoji and drives the editor with key messages:
typing, backspace, surrogate-pair input, arrows, undo/redo, Enter with
indentation, save and reload, find, and history jumps. It then writes
`self-test.log` and `screenshot.bmp` to that folder. The exit code is 0 when
every check passes.

## Layout

```
include/rope/rope.hpp        immutable Node, build/concat/split/insert/erase/substring,
src/rope/rope.cpp            line index (line_start, line_of), stats, invariant checker
include/rope/diff.hpp        prefix/suffix diff that skips shared subtrees -> one Hunk
src/rope/diff.cpp
include/rope/versioning.hpp  VersionedDocument: versions[], O(1) undo/redo/checkout
include/editor/buffer.hpp    EditorBuffer: undo groups, history labels, dirty tracking,
src/editor/buffer.cpp        surrogate-safe hunks, line helpers
src/app/edit_view.*          custom-drawn Win32 text control reading from the rope
src/app/main.cpp             main window, menus, history list, status bar, file I/O, dialogs
src/app/app.rc, resource.h   menus, shortcuts, dialogs, manifest
tests/test_main.cpp          engine and buffer tests (no framework)
```

## How the rope was extended

The C++ engine follows the Python original: B = 512 leaves, join-based AVL
`concat`, in-leaf fast paths for insert and erase, and a three-tier diff. Each
node also stores **how many newlines its subtree holds**. An editor needs to
find the start of a line and the line of an offset constantly. With the count
in every node, both are one root-to-leaf descent, O(log n + B), and no separate
line table has to be kept in sync.

Text is stored as UTF-16 code units (`char16_t`), the native unit of Win32.
Caret movement, deletion and the hunks returned by undo and redo never split a
surrogate pair.

## Tests

`tests/test_main.cpp` runs about 85,000 checks:

- Random insert, erase and checkout sequences (4 leaf sizes × 8 seeds × 400
  steps), compared against a plain `std::u16string` oracle after every step.
  Each step also checks the invariants, `line_start`, `line_of` and `char_at`,
  and that applying the diff to the previous version gives the new one.
  Afterwards every kept version must still be intact (persistence).
- Diffs of unrelated texts, and split/concat round trips.
- Buffer: typing groups, typing pauses, backspace runs, typing over a
  selection, edits after undo, content-based dirty tracking, surrogate
  snapping, and a random undo/redo/checkout history (with emoji) compared
  against an oracle.

## Credits

The rope design is from
[DEVOZZE/Persistent_Rope_Text_Engine](https://github.com/DEVOZZE/Persistent_Rope_Text_Engine).
See that repository for the design write-up, complexity analysis and benchmarks.
