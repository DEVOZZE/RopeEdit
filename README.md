# Persistent Rope Text Editor

A desktop text editor whose document **is** a persistent rope. It is built on
[Persistent Rope Text Engine](https://github.com/DEVOZZE/Persistent_Rope_Text_Engine):
an immutable, structurally shared, AVL-balanced rope with version history and
a change-proportional diff.

Every keystroke creates a new immutable version of the document. Undo, redo
and jumping anywhere in history are O(1) pointer moves. The rope diff engine
then works out the single hunk that changed, so the editor only repaints that
span.

## Features

- **Rope-backed editing.** Typing, paste, cut, drag-and-drop and programmatic
  edits are all mirrored into the rope. The rope is what gets saved.
- **Undo groups.** A typed word, a run of backspaces, a paste, or typing over a
  selection is one undo step, as in a normal editor.
- **History panel (Ctrl+H).** Lists every undo group. Click any entry to jump
  straight to that version. Grey entries are the redo tail.
- **Rope menu.**
  - *Rope Inspector*: tree height, node count, leaf size, versions kept.
  - *Compare Versions*: rope diff between any two versions, with timing.
  - *Verify Rope ↔ View Sync*: checks the rope against the widget.
- **Files.** Open and save UTF-8 or cp1252 text. CRLF/LF line endings are
  detected and kept. Dirty tracking compares content with the rope diff, so
  typing a character and deleting it again counts as unmodified.
- Line numbers, word wrap, Find / Find Next (Ctrl+F / F3), Go to Line (Ctrl+G).
- Emoji-safe (see *Design notes*).

## Running

Python 3.9+ with Tkinter (bundled with the python.org installers). There are no
runtime dependencies.

```bash
python main.py              # empty document
python main.py notes.txt    # open a file
python -m editor notes.txt  # same thing
```

Tests:

```bash
pip install -r requirements-dev.txt
python -m pytest -q
```

## Keyboard shortcuts

| Action | Keys |
|---|---|
| New / Open / Save / Save As | Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+Shift+S |
| Undo / Redo | Ctrl+Z / Ctrl+Y (or Ctrl+Shift+Z) |
| Select all | Ctrl+A |
| Find / Find next | Ctrl+F / F3 |
| Go to line | Ctrl+G |
| Toggle history panel | Ctrl+H |

## Architecture

```
 editor/app.py        EditorApp: window, menus, history panel, status bar, files
        |
 editor/ropetext.py   RopeText(tk.Text): the widget's Tcl command is replaced by a
        |             proxy; every insert/delete/replace becomes a rope edit.
        |             Undo/redo/checkout come back as one diff hunk to repaint.
        |
 editor/buffer.py     EditorBuffer: VersionedDocument + undo groups, dirty tracking,
        |             history labels, surrogate-safe hunks
        |
 rope/                Persistent Rope Text Engine (vendored, unchanged)
   core.py            build, index, concat, split, insert, delete, substring
   versioning.py      VersionedDocument: versions[], O(1) undo/redo/checkout
   diff.py            prefix/suffix descent that skips shared subtrees
   node.py            immutable Leaf / Node
```

### Data flow

- **View → rope:** the `RopeText` proxy turns a Tk index into a character
  offset (`count -chars 1.0 index`), lets Tk apply the edit, then calls
  `EditorBuffer.insert/delete`. The buffer creates a new rope version in
  O(log n + B) and files it into an undo group.
- **Rope → view:** `undo`, `redo` and `checkout(k)` move the version pointer in
  O(1). `rope.diff` compares the old and new roots and skips subtrees they share
  by identity. The result is a hunk `(start, removed, inserted)`, and only that
  span of the widget is rewritten.

## Design notes

- **Tk units.** Tk 8.6 stores text as UTF-16, so it counts an emoji as two
  characters while Python counts it as one. The rope therefore stores text in
  Tk units, with non-BMP characters as surrogate pairs (`editor/units.py`), so
  offsets in the rope and the widget always match. Text is converted back to
  real characters when saved. Tk's `+N chars` index arithmetic steps over an
  emoji as one character, so offsets are turned into exact `line.column`
  indices instead. Hunks are widened so they never split a surrogate pair.
- **A Tk quirk.** A delete that runs to the end of the text and starts at the
  beginning of a line also removes the newline before it, because the widget
  must keep its final newline. The proxy detects this and mirrors it.
- **Undo groups and history.** The rope keeps every keystroke as a version.
  Groups are only a list of version indices that undo stops at. Editing after
  an undo cuts off the redo tail, both in `VersionedDocument` and in the group
  list.
- **Testing.** `tests/test_buffer.py` replays random edits, undos, redos and
  checkouts (including emoji) and compares every version with a plain-string
  oracle. `tests/test_ropetext.py` drives a real Tk widget at random and checks
  after every step that the rope and the view are identical.

## Credits

The `rope/` package is vendored unchanged from
[DEVOZZE/Persistent_Rope_Text_Engine](https://github.com/DEVOZZE/Persistent_Rope_Text_Engine)
(commit `2e28557`). See that repository for its design, complexity analysis
and benchmarks.
