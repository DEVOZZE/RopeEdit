"""RopeText: a Tk Text widget whose every edit is mirrored into an EditorBuffer.

The widget's Tcl command is renamed and replaced with a Python proxy (the same
technique IDLE uses). Every ``insert``, ``delete`` and ``replace`` - whether
it comes from typing, the clipboard, drag and drop or code - is turned into a
character offset and applied to the persistent rope. The rope is the source
of truth for saving, undo/redo and history; the widget is the view.

Undo, redo and history jumps go the other way: the buffer returns a single
diff hunk computed by the rope engine, and only that span of the widget is
rewritten.
"""

import tkinter as tk
from typing import Callable, Optional

from .buffer import EditorBuffer, Hunk
from .units import from_units, to_units


class RopeText(tk.Text):
    def __init__(self, master: tk.Misc, buffer: Optional[EditorBuffer] = None, **kw) -> None:
        kw["undo"] = False  # the rope does undo
        super().__init__(master, **kw)
        self.buffer = buffer or EditorBuffer()
        self.on_change: Optional[Callable[[], None]] = None
        self._orig = self._w + "_rope_orig"
        self.tk.call("rename", self._w, self._orig)
        self.tk.createcommand(self._w, self._proxy)
        if self.buffer.length():
            self._raw("insert", "1.0", from_units(self.buffer.units_text()))

    # ---------------------------------------------------------------- plumbing
    def destroy(self) -> None:
        try:
            self.tk.deletecommand(self._w)
            self.tk.call("rename", self._orig, self._w)
        except tk.TclError:
            pass
        super().destroy()

    def _raw(self, *args):
        """Call the real Tk text command, bypassing the rope mirror."""
        return self.tk.call((self._orig,) + args)

    def _offset(self, index: str) -> int:
        """Tk index -> offset in Tk units, clamped to the document."""
        n = self._raw("count", "-chars", "1.0", index)
        n = int(n) if n not in ("", None) else 0
        return max(0, min(n, self.buffer.length()))

    def _line_start(self, line: int) -> int:
        n = self._raw("count", "-chars", "1.0", f"{line}.0")
        return int(n) if n not in ("", None) else 0

    def _tk_index(self, offset: int) -> str:
        """Offset in Tk units -> "line.col" index.

        Tk's ``count -chars`` and its columns use UTF-16 units, but ``+N chars``
        index arithmetic steps over an emoji as one character. So the offset
        is turned into an exact line and unit column instead. ``+N chars``
        only supplies a first guess for the line (exact when there are no
        emoji before the offset); otherwise a binary search over line starts
        finds it in O(log lines) Tk calls.
        """
        guess = str(self._raw("index", f"1.0 + {offset} chars"))
        line = int(guess.split(".")[0])
        start = self._line_start(line)
        if start > offset:
            lo, hi = 1, line - 1
            while lo < hi:
                mid = (lo + hi + 1) // 2
                if self._line_start(mid) <= offset:
                    lo = mid
                else:
                    hi = mid - 1
            line, start = lo, self._line_start(lo)
        return f"{line}.{offset - start}"

    def _proxy(self, *args):
        op = args[0] if args else ""
        try:
            if op == "insert" and len(args) >= 3:
                return self._mirror_insert(args)
            if op == "delete" and 2 <= len(args) <= 3:
                return self._mirror_delete(args)
            if op == "replace" and len(args) >= 4:
                return self._mirror_replace(args)
            if op == "delete":
                return self._mirror_fallback(args)  # multi-range delete
            return self._raw(*args)
        except tk.TclError:
            return ""

    def _changed(self) -> None:
        if self.on_change is not None:
            self.on_change()

    def _mirror_insert(self, args):
        text = "".join(args[2::2])  # insert index chars ?tags chars tags ...?
        offset = self._offset(args[1])
        result = self._raw(*args)
        if text:
            self.buffer.insert(offset, text)
            self._changed()
        return result

    def _widget_length(self) -> int:
        n = self._raw("count", "-chars", "1.0", "end-1c")
        return int(n) if n not in ("", None) else 0

    def _tail_adjusted_start(self, start: int, end: int, inserted: int) -> int:
        """Tk quirk: a delete that runs to the end of the text and starts at the
        beginning of a line also removes the newline before it (the widget must
        keep its final newline). Detect that and widen the range to match."""
        if end < self.buffer.length() or start == 0:
            return start
        expected = self.buffer.length() - (end - start) + inserted
        if self._widget_length() == expected - 1 and \
                self.buffer.substring(start - 1, start) == "\n":
            return start - 1
        return start

    def _mirror_delete(self, args):
        start = self._offset(args[1])
        end = self._offset(args[2]) if len(args) == 3 else \
            self._offset(self._raw("index", f"{args[1]} + 1 chars"))
        result = self._raw(*args)
        start = self._tail_adjusted_start(start, end, 0)
        if end > start:
            self.buffer.delete(start, end)
            self._changed()
        return result

    def _mirror_replace(self, args):
        start, end = self._offset(args[1]), self._offset(args[2])
        text = "".join(args[3::2])
        result = self._raw(*args)
        start = self._tail_adjusted_start(start, end, len(to_units(text)))
        if end > start:
            self.buffer.delete(start, end)
        if text:
            self.buffer.insert(start, text)
        self._changed()
        return result

    def _mirror_fallback(self, args):
        """Rare multi-range ops: apply in Tk, then re-sync via prefix/suffix."""
        result = self._raw(*args)
        self.resync_from_widget()
        return result

    def resync_from_widget(self) -> None:
        new = to_units(self._raw("get", "1.0", "end-1c"))
        old = self.buffer.units_text()
        if new == old:
            return
        p = 0
        limit = min(len(old), len(new))
        while p < limit and old[p] == new[p]:
            p += 1
        s = 0
        while s < limit - p and old[-1 - s] == new[-1 - s]:
            s += 1
        if len(old) - s > p:
            self.buffer.delete(p, len(old) - s)
        if len(new) - s > p:
            self.buffer.insert(p, new[p:len(new) - s])
        self._changed()

    # ---------------------------------------------------------------- buffer -> view
    def apply_hunk(self, hunk: Optional[Hunk]) -> None:
        """Repaint only the span that the rope diff says changed."""
        if hunk is None:
            return
        start = self._tk_index(hunk.start)
        if hunk.removed:
            self._raw("delete", start, self._tk_index(hunk.start + hunk.removed))
        if hunk.inserted:
            # The rope holds Tk units; Tk takes surrogate pairs (even lone ones)
            # as-is, so no conversion is needed and offsets stay exact.
            self._raw("insert", start, hunk.inserted)
        cursor = self._tk_index(hunk.start + len(hunk.inserted))
        self._raw("tag", "remove", "sel", "1.0", "end")
        self._raw("mark", "set", "insert", cursor)
        self._raw("see", "insert")
        self._changed()

    def load_buffer(self, buffer: EditorBuffer) -> None:
        """Show a different buffer (e.g. after opening a file)."""
        self.buffer = buffer
        self._raw("delete", "1.0", "end")
        if buffer.length():
            self._raw("insert", "1.0", from_units(buffer.units_text()))
        self._raw("mark", "set", "insert", "1.0")
        self._raw("see", "1.0")
        self._changed()

    def undo(self) -> bool:
        hunk = self.buffer.undo()
        self.apply_hunk(hunk)
        return hunk is not None

    def redo(self) -> bool:
        hunk = self.buffer.redo()
        self.apply_hunk(hunk)
        return hunk is not None

    def checkout(self, version: int) -> None:
        self.apply_hunk(self.buffer.checkout(version))

    def in_sync(self) -> bool:
        return to_units(self._raw("get", "1.0", "end-1c")) == self.buffer.units_text()
