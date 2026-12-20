"""EditorBuffer: the text model of the editor, built on the persistent rope.

Every keystroke becomes a new immutable rope version (O(log n + B) time and
extra space, thanks to structural sharing). Undo, redo and jumping to any
point in history are O(1) pointer moves in ``VersionedDocument``; the buffer
then asks the rope diff engine for the single hunk that turns the old version
into the new one, so the view only has to repaint what changed.

Versions are grouped into *undo groups* (a typed word, a paste, a run of
backspaces) so that Ctrl+Z behaves like a normal editor rather than undoing
one character at a time.

All offsets are in Tk units (see ``editor.units``).
"""

import bisect
import time
from dataclasses import dataclass
from typing import Callable, List, NamedTuple, Optional, Tuple

from rope.core import length as rope_length, substring as rope_substring
from rope.diff import diff as rope_diff
from rope.node import RopeNode
from rope.versioning import VersionedDocument

from .units import from_units, is_high_surrogate, is_low_surrogate, to_units

PREVIEW_CHARS = 24


class Hunk(NamedTuple):
    """Replace ``removed`` units at ``start`` with ``inserted`` (Tk units)."""
    start: int
    removed: int
    inserted: str


@dataclass
class Group:
    """One undo group: versions (start, next group's start] in the history."""
    start: int
    kind: str          # "type", "delete", "insert", "cut", "replace", "load"
    chars: int
    preview: str
    created: float


@dataclass
class _LastEdit:
    kind: str
    cursor: int        # cursor offset right after the edit
    version: int       # version index produced by the edit
    at: float


def _preview(text: str) -> str:
    text = from_units(text)
    text = text.replace("\r", "").replace("\n", "\u23ce").replace("\t", "\u21e5")
    if len(text) > PREVIEW_CHARS:
        text = text[:PREVIEW_CHARS - 1] + "\u2026"
    return text


class EditorBuffer:
    """Versioned text buffer with editor-style undo groups."""

    COALESCE_SECONDS = 1.5   # typing pause that starts a new undo group
    REPLACE_SECONDS = 0.05   # delete+insert this close together = one "replace"

    def __init__(self, text: str = "", B: int = 512,
                 clock: Callable[[], float] = time.monotonic) -> None:
        self.B = B
        self.clock = clock
        self.doc = VersionedDocument(to_units(text), B=B)
        self.groups: List[Group] = []
        self._last: Optional[_LastEdit] = None
        self._saved_root: RopeNode = self.doc.root

    # ------------------------------------------------------------------ reading
    @property
    def root(self) -> RopeNode:
        return self.doc.root

    @property
    def version(self) -> int:
        return self.doc.cur

    @property
    def version_count(self) -> int:
        return len(self.doc.versions)

    def length(self) -> int:
        """Document length in Tk units."""
        return self.doc.length()

    def text(self) -> str:
        """The whole document as a normal Python string (for saving)."""
        return from_units(self.doc.to_string())

    def units_text(self) -> str:
        return self.doc.to_string()

    def substring(self, i: int, j: int) -> str:
        return self.doc.substring(i, j)

    def version_substring(self, version: int, i: int, j: int) -> str:
        """Slice [i, j) of any version, read straight from its immutable root."""
        return rope_substring(self.doc.versions[version], i, j)

    def stats(self) -> dict:
        nodes, height, n = self.doc.stats()
        return {
            "length": n,
            "height": height,
            "nodes": nodes,
            "leaf_size": self.B,
            "versions": self.version_count,
            "current": self.version,
            "groups": len(self.groups),
        }

    # ------------------------------------------------------------------ editing
    def insert(self, offset: int, text: str) -> None:
        """Insert ``text`` (Python str or Tk units) at ``offset``."""
        text = to_units(text)
        if not text:
            return
        offset = max(0, min(offset, self.length()))
        single = len(text) == 1 or (len(text) == 2 and is_high_surrogate(text[0]))
        if single and text != "\n":
            kind = "type"
        else:
            kind = "insert"
        before = self.version
        self.doc.insert(offset, text)
        self._record(kind, before, offset, offset + len(text), len(text), text)

    def delete(self, i: int, j: int) -> None:
        """Delete units [i, j)."""
        n = self.length()
        i, j = max(0, min(i, n)), max(0, min(j, n))
        if i >= j:
            return
        removed = self.doc.substring(i, min(j, i + PREVIEW_CHARS + 1))
        single = j - i == 1 or (j - i == 2 and is_high_surrogate(removed[0]))
        kind = "delete" if single else "cut"
        before = self.version
        self.doc.delete(i, j)
        self._record(kind, before, i, i, j - i, removed, delete_end=j)

    def _record(self, kind: str, before: int, start: int, cursor: int,
                count: int, text: str, delete_end: Optional[int] = None) -> None:
        """File the version just created (``before`` + 1) into an undo group."""
        now = self.clock()
        # An edit after an undo cuts off the redo tail; drop the groups that lived there.
        while self.groups and self.groups[-1].start >= before:
            self.groups.pop()

        last = self._last
        if (last is not None and self.groups and last.version == before
                and now - last.at <= self.COALESCE_SECONDS):
            g = self.groups[-1]
            if kind == "type" and last.kind == "type" and start == last.cursor:
                g.chars += count
                g.preview = _preview(g.preview + text)
                self._last = _LastEdit("type", cursor, self.version, now)
                return
            if kind == "delete" and last.kind == "delete" and \
                    (delete_end == last.cursor or start == last.cursor):
                g.chars += count
                self._last = _LastEdit("delete", cursor, self.version, now)
                return
            if kind in ("type", "insert") and last.kind == "cut" and \
                    start == last.cursor and now - last.at <= self.REPLACE_SECONDS:
                # Typing or pasting over a selection: Tk deletes, then inserts.
                g.kind, g.chars, g.preview = "replace", count, _preview(text)
                self._last = _LastEdit(kind, cursor, self.version, now)
                return

        preview = "" if kind == "delete" else _preview(text)
        self.groups.append(Group(before, kind, count, preview, now))
        self._last = _LastEdit(kind, cursor, self.version, now)

    def break_group(self) -> None:
        """Force the next edit to start a new undo group (e.g. cursor moved)."""
        self._last = None

    # ------------------------------------------------------------------ history
    def can_undo(self) -> bool:
        return bool(self.groups) and self.groups[0].start < self.version

    def can_redo(self) -> bool:
        return self.version < self.version_count - 1

    def undo(self) -> Optional[Hunk]:
        """Go back one undo group. Returns the hunk to apply to the view."""
        starts = [g.start for g in self.groups]
        k = bisect.bisect_left(starts, self.version) - 1
        if k < 0:
            return None
        return self.checkout(starts[k])

    def redo(self) -> Optional[Hunk]:
        """Go forward one undo group. Returns the hunk to apply to the view."""
        if not self.can_redo():
            return None
        starts = [g.start for g in self.groups]
        k = bisect.bisect_right(starts, self.version)
        target = starts[k] if k < len(starts) else self.version_count - 1
        return self.checkout(target)

    def checkout(self, version: int) -> Optional[Hunk]:
        """Jump to any version in O(1); return the view hunk (via rope diff)."""
        if not 0 <= version < self.version_count or version == self.version:
            return None
        old_root = self.doc.root
        self.doc.checkout(version)
        self._last = None
        return self._snap(rope_diff(old_root, self.doc.root), self.doc.root)

    def diff_versions(self, a: int, b: int) -> Hunk:
        """Hunk that turns version ``a`` into version ``b``."""
        return self._snap(self.doc.diff(a, b), self.doc.versions[b])

    @staticmethod
    def _snap(h: Tuple[int, int, str], new_root: RopeNode) -> Hunk:
        """Widen a hunk so it never starts or ends inside a surrogate pair."""
        start, removed, inserted = h
        ins_len = len(inserted)
        changed = False
        if start > 0 and is_high_surrogate(rope_substring(new_root, start - 1, start)):
            start, removed, ins_len, changed = start - 1, removed + 1, ins_len + 1, True
        end = start + ins_len
        if end < rope_length(new_root) and \
                is_low_surrogate(rope_substring(new_root, end, end + 1)):
            removed, ins_len, changed = removed + 1, ins_len + 1, True
        if changed:
            inserted = rope_substring(new_root, start, start + ins_len)
        return Hunk(start, removed, inserted)

    def history(self) -> List[Tuple[int, str]]:
        """(version, label) for the opened state and the end of each undo group."""
        entries = [(0, "Opened")]
        last = self.version_count - 1
        for idx, g in enumerate(self.groups):
            end = self.groups[idx + 1].start if idx + 1 < len(self.groups) else last
            if end <= g.start:
                continue
            entries.append((end, self._label(g)))
        return entries

    @staticmethod
    def _label(g: Group) -> str:
        if g.kind == "type":
            return f"Typed \u201c{g.preview}\u201d"
        if g.kind == "delete":
            return f"Deleted {g.chars} char{'s' if g.chars != 1 else ''}"
        if g.kind == "cut":
            return f"Removed {g.chars} chars \u201c{g.preview}\u201d"
        if g.kind == "replace":
            return f"Replaced with \u201c{g.preview}\u201d"
        return f"Inserted {g.chars} char{'s' if g.chars != 1 else ''} \u201c{g.preview}\u201d"

    # ------------------------------------------------------------------ saving
    def mark_saved(self) -> None:
        self._saved_root = self.doc.root

    def is_modified(self) -> bool:
        """True when the text differs from the last save (checked with rope diff)."""
        a, b = self._saved_root, self.doc.root
        if a is b:
            return False
        if rope_length(a) != rope_length(b):
            return True
        _, removed, inserted = rope_diff(a, b)
        return bool(removed or inserted)
