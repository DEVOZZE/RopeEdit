"""Rope Editor: a desktop text editor on top of the Persistent Rope Text Engine."""

import os
import sys
import time
import tkinter as tk
from tkinter import filedialog, font as tkfont, messagebox, simpledialog, ttk
from typing import Optional

from .buffer import EditorBuffer
from .ropetext import RopeText
from .units import from_units

APP_NAME = "Rope Editor"
CRLF = "\r\n"
NAV_KEYS = {"Left", "Right", "Up", "Down", "Home", "End", "Prior", "Next"}


def read_text_file(path: str):
    """Return (text, encoding, newline) for a file on disk."""
    with open(path, "rb") as f:
        raw = f.read()
    for enc in ("utf-8-sig", "cp1252", "latin-1"):
        try:
            text = raw.decode(enc)
            break
        except UnicodeDecodeError:
            continue
    newline = "\r\n" if b"\r\n" in raw else "\n"
    return text.replace("\r\n", "\n"), ("utf-8" if enc == "utf-8-sig" else enc), newline


class LineNumbers(tk.Canvas):
    def __init__(self, master, text: tk.Text, **kw):
        super().__init__(master, highlightthickness=0, **kw)
        self.text = text

    def redraw(self) -> None:
        self.delete("all")
        index = self.text.index("@0,0")
        last_line = int(self.text.index("end-1c").split(".")[0])
        width = max(3, len(str(last_line))) * 9 + 14
        if int(self.cget("width")) != width:
            self.configure(width=width)
        while True:
            info = self.text.dlineinfo(index)
            if info is None:
                break
            line = index.split(".")[0]
            self.create_text(width - 8, info[1], anchor="ne", text=line,
                             fill="#8a8f98", font=self.text.cget("font"))
            nxt = self.text.index(f"{index} + 1 line")
            if nxt == index:
                break
            index = nxt


class EditorApp:
    def __init__(self, root: tk.Tk, path: Optional[str] = None) -> None:
        self.root = root
        self.path: Optional[str] = None
        self.encoding = "utf-8"
        self.newline = "\n"
        self._pending = False
        self._find_term = ""

        root.title(APP_NAME)
        root.geometry("1100x700")
        root.protocol("WM_DELETE_WINDOW", self.quit)

        mono = tkfont.nametofont("TkFixedFont").copy()
        mono.configure(size=11)
        self.mono = mono

        self.paned = ttk.PanedWindow(root, orient="horizontal")
        self.paned.pack(fill="both", expand=True)

        edit_frame = ttk.Frame(self.paned)
        self.text = RopeText(edit_frame, wrap="none", font=mono, padx=6, pady=4,
                             borderwidth=0, insertwidth=2, tabs=(mono.measure("    "),))
        self.gutter = LineNumbers(edit_frame, self.text, background="#f3f4f6", width=40)
        ys = ttk.Scrollbar(edit_frame, orient="vertical", command=self.text.yview)
        xs = ttk.Scrollbar(edit_frame, orient="horizontal", command=self.text.xview)
        self.text.configure(yscrollcommand=lambda *a: (ys.set(*a), self.schedule_refresh()),
                            xscrollcommand=xs.set)
        self.gutter.grid(row=0, column=0, sticky="ns")
        self.text.grid(row=0, column=1, sticky="nsew")
        ys.grid(row=0, column=2, sticky="ns")
        xs.grid(row=1, column=1, sticky="ew")
        edit_frame.rowconfigure(0, weight=1)
        edit_frame.columnconfigure(1, weight=1)
        self.paned.add(edit_frame, weight=4)

        self.side = ttk.Frame(self.paned, padding=(6, 6))
        ttk.Label(self.side, text="History (persistent versions)").pack(anchor="w")
        self.history = tk.Listbox(self.side, activestyle="none", borderwidth=0,
                                  highlightthickness=0, font=("Segoe UI", 9),
                                  selectbackground="#2563eb")
        self.history.pack(fill="both", expand=True, pady=(4, 4))
        self.history.bind("<<ListboxSelect>>", self._on_history_select)
        ttk.Label(self.side, text="Click an entry to jump there in O(1).\n"
                                  "Grey entries can be redone.",
                  foreground="#6b7280", font=("Segoe UI", 8)).pack(anchor="w")
        self.paned.add(self.side, weight=1)
        self.history_visible = True
        self._history_versions = []

        self.status = ttk.Label(root, anchor="w", padding=(8, 2))
        self.status.pack(fill="x", side="bottom")

        self.text.on_change = self.schedule_refresh
        self._build_menu()
        self._bind_keys()

        if path:
            self.open_path(path)
        self.refresh()
        self.text.focus_set()

    # ------------------------------------------------------------------ UI setup
    def _build_menu(self) -> None:
        m = tk.Menu(self.root)
        f = tk.Menu(m, tearoff=False)
        f.add_command(label="New", accelerator="Ctrl+N", command=self.new_file)
        f.add_command(label="Open\u2026", accelerator="Ctrl+O", command=self.open_file)
        f.add_command(label="Save", accelerator="Ctrl+S", command=self.save)
        f.add_command(label="Save As\u2026", accelerator="Ctrl+Shift+S", command=self.save_as)
        f.add_separator()
        f.add_command(label="Exit", command=self.quit)
        m.add_cascade(label="File", menu=f)

        e = tk.Menu(m, tearoff=False)
        e.add_command(label="Undo", accelerator="Ctrl+Z", command=self.undo)
        e.add_command(label="Redo", accelerator="Ctrl+Y", command=self.redo)
        e.add_separator()
        e.add_command(label="Cut", accelerator="Ctrl+X",
                      command=lambda: self.text.event_generate("<<Cut>>"))
        e.add_command(label="Copy", accelerator="Ctrl+C",
                      command=lambda: self.text.event_generate("<<Copy>>"))
        e.add_command(label="Paste", accelerator="Ctrl+V",
                      command=lambda: self.text.event_generate("<<Paste>>"))
        e.add_command(label="Select All", accelerator="Ctrl+A", command=self.select_all)
        e.add_separator()
        e.add_command(label="Find\u2026", accelerator="Ctrl+F", command=self.find)
        e.add_command(label="Find Next", accelerator="F3", command=self.find_next)
        e.add_command(label="Go to Line\u2026", accelerator="Ctrl+G", command=self.goto_line)
        m.add_cascade(label="Edit", menu=e)

        v = tk.Menu(m, tearoff=False)
        self.wrap_var = tk.BooleanVar(value=False)
        v.add_checkbutton(label="Word Wrap", variable=self.wrap_var, command=self.toggle_wrap)
        v.add_command(label="Toggle History Panel", accelerator="Ctrl+H",
                      command=self.toggle_history)
        m.add_cascade(label="View", menu=v)

        t = tk.Menu(m, tearoff=False)
        t.add_command(label="Rope Inspector\u2026", command=self.show_stats)
        t.add_command(label="Compare Versions\u2026", command=self.compare_versions)
        t.add_command(label="Verify Rope \u2194 View Sync", command=self.verify_sync)
        m.add_cascade(label="Rope", menu=t)

        h = tk.Menu(m, tearoff=False)
        h.add_command(label="About", command=self.about)
        m.add_cascade(label="Help", menu=h)
        self.root.config(menu=m)

    def _bind_keys(self) -> None:
        r, t = self.root, self.text
        for seq, fn in (("<Control-n>", self.new_file), ("<Control-o>", self.open_file),
                        ("<Control-s>", self.save), ("<Control-S>", self.save_as),
                        ("<Control-h>", self.toggle_history), ("<Control-f>", self.find),
                        ("<F3>", self.find_next), ("<Control-g>", self.goto_line)):
            r.bind(seq, lambda e, fn=fn: (fn(), "break")[1])
        for seq, fn in (("<Control-z>", self.undo), ("<Control-y>", self.redo),
                        ("<Control-Z>", self.redo), ("<Control-a>", self.select_all),
                        ("<Control-h>", self.toggle_history), ("<Control-o>", self.open_file)):
            t.bind(seq, lambda e, fn=fn: (fn(), "break")[1])
        t.bind("<Button-1>", lambda e: self.text.buffer.break_group(), add="+")
        t.bind("<KeyPress>", self._on_key, add="+")
        t.bind("<KeyRelease>", lambda e: self.schedule_refresh(), add="+")
        t.bind("<ButtonRelease-1>", lambda e: self.schedule_refresh(), add="+")
        t.bind("<Configure>", lambda e: self.schedule_refresh(), add="+")

    def _on_key(self, event) -> None:
        if event.keysym in NAV_KEYS:
            self.text.buffer.break_group()

    # ------------------------------------------------------------------ refresh
    def schedule_refresh(self) -> None:
        if not self._pending:
            self._pending = True
            self.root.after_idle(self.refresh)

    def refresh(self) -> None:
        self._pending = False
        buf = self.text.buffer
        line, col = self.text.index("insert").split(".")
        modified = buf.is_modified()
        name = os.path.basename(self.path) if self.path else "Untitled"
        dot = "\u25cf " if modified else ""
        self.root.title(f"{dot}{name} \u2014 {APP_NAME}")
        height = buf.root.height if buf.root is not None else 0
        self.status.configure(text=(
            f"Ln {line}, Col {int(col) + 1}    {buf.length():,} chars    "
            f"version {buf.version} of {buf.version_count - 1}    "
            f"rope height {height}    leaf B={buf.B}    "
            f"{self.encoding.upper()} {'CRLF' if self.newline == CRLF else 'LF'}"))
        self.gutter.redraw()
        if self.history_visible:
            self._refresh_history()

    def _refresh_history(self) -> None:
        buf = self.text.buffer
        entries = buf.history()
        self._history_versions = [v for v, _ in entries]
        current = max((i for i, v in enumerate(self._history_versions) if v <= buf.version),
                      default=0)
        self.history.delete(0, "end")
        for i, (v, label) in enumerate(entries):
            marker = "\u25b6 " if i == current else "   "
            self.history.insert("end", f"{marker}v{v}  {label}")
            if i > current:
                self.history.itemconfigure(i, foreground="#a0a4ab")
        self.history.see(current)

    def _on_history_select(self, _event) -> None:
        sel = self.history.curselection()
        if not sel:
            return
        version = self._history_versions[sel[0]]
        self.history.selection_clear(0, "end")
        self.text.checkout(version)
        self.text.focus_set()

    # ------------------------------------------------------------------ edit
    def undo(self) -> None:
        self.text.undo()

    def redo(self) -> None:
        self.text.redo()

    def select_all(self) -> None:
        self.text.tag_add("sel", "1.0", "end-1c")
        self.text.mark_set("insert", "end-1c")

    def toggle_wrap(self) -> None:
        self.text.configure(wrap="word" if self.wrap_var.get() else "none")
        self.schedule_refresh()

    def toggle_history(self) -> None:
        if self.history_visible:
            self.paned.forget(self.side)
        else:
            self.paned.add(self.side, weight=1)
        self.history_visible = not self.history_visible
        self.schedule_refresh()

    def find(self) -> None:
        term = simpledialog.askstring("Find", "Find what:", initialvalue=self._find_term,
                                      parent=self.root)
        if term:
            self._find_term = term
            self.find_next()

    def find_next(self) -> None:
        if not self._find_term:
            return self.find()
        start = self.text.index("insert")
        pos = self.text.search(self._find_term, start, stopindex="end", nocase=True) or \
            self.text.search(self._find_term, "1.0", stopindex=start, nocase=True)
        if not pos:
            messagebox.showinfo("Find", f"\u201c{self._find_term}\u201d not found.",
                                parent=self.root)
            return
        end = f"{pos} + {len(self._find_term)} chars"
        self.text.tag_remove("sel", "1.0", "end")
        self.text.tag_add("sel", pos, end)
        self.text.mark_set("insert", end)
        self.text.see(pos)
        self.text.buffer.break_group()

    def goto_line(self) -> None:
        last = int(self.text.index("end-1c").split(".")[0])
        n = simpledialog.askinteger("Go to Line", f"Line (1\u2013{last}):",
                                    minvalue=1, maxvalue=last, parent=self.root)
        if n:
            self.text.mark_set("insert", f"{n}.0")
            self.text.see("insert")
            self.text.buffer.break_group()
            self.schedule_refresh()

    # ------------------------------------------------------------------ files
    def _confirm_discard(self) -> bool:
        if not self.text.buffer.is_modified():
            return True
        ans = messagebox.askyesnocancel(APP_NAME, "Save changes before continuing?",
                                        parent=self.root)
        if ans is None:
            return False
        return self.save() if ans else True

    def new_file(self) -> None:
        if self._confirm_discard():
            self.path, self.encoding, self.newline = None, "utf-8", "\n"
            self.text.load_buffer(EditorBuffer())

    def open_file(self) -> None:
        if not self._confirm_discard():
            return
        path = filedialog.askopenfilename(parent=self.root)
        if path:
            self.open_path(path)

    def open_path(self, path: str) -> None:
        try:
            text, enc, nl = read_text_file(path)
        except OSError as exc:
            messagebox.showerror(APP_NAME, f"Could not open file:\n{exc}", parent=self.root)
            return
        t0 = time.perf_counter()
        buf = EditorBuffer(text)
        built_ms = (time.perf_counter() - t0) * 1000
        self.path, self.encoding, self.newline = path, enc, nl
        self.text.load_buffer(buf)
        self.root.after(10, lambda: self.status.configure(
            text=self.status.cget("text") + f"    rope built in {built_ms:.1f} ms"))

    def save(self) -> bool:
        if not self.path:
            return self.save_as()
        text = self.text.buffer.text()
        if self.newline != "\n":
            text = text.replace("\n", self.newline)
        try:
            with open(self.path, "w", encoding=self.encoding, errors="replace",
                      newline="") as f:
                f.write(text)
        except OSError as exc:
            messagebox.showerror(APP_NAME, f"Could not save file:\n{exc}", parent=self.root)
            return False
        self.text.buffer.mark_saved()
        self.schedule_refresh()
        return True

    def save_as(self) -> bool:
        path = filedialog.asksaveasfilename(parent=self.root, defaultextension=".txt",
                                            initialfile=os.path.basename(self.path or
                                                                         "untitled.txt"))
        if not path:
            return False
        self.path = path
        return self.save()

    def quit(self) -> None:
        if self._confirm_discard():
            self.root.destroy()

    # ------------------------------------------------------------------ rope tools
    def show_stats(self) -> None:
        t0 = time.perf_counter()
        s = self.text.buffer.stats()
        ms = (time.perf_counter() - t0) * 1000
        messagebox.showinfo("Rope Inspector", (
            f"Length: {s['length']:,} chars\n"
            f"Tree height: {s['height']}\n"
            f"Nodes (leaves + internal): {s['nodes']:,}\n"
            f"Leaf size B: {s['leaf_size']}\n\n"
            f"Versions kept: {s['versions']:,}\n"
            f"Current version: {s['current']}\n"
            f"Undo groups: {s['groups']:,}\n\n"
            f"Every version shares unchanged subtrees with the others, so\n"
            f"each edit costs O(log n + B) extra memory, not a full copy.\n\n"
            f"(node walk took {ms:.2f} ms)"), parent=self.root)

    def compare_versions(self) -> None:
        buf = self.text.buffer
        last = buf.version_count - 1
        a = simpledialog.askinteger("Compare Versions", f"From version (0\u2013{last}):",
                                    minvalue=0, maxvalue=last, initialvalue=0,
                                    parent=self.root)
        if a is None:
            return
        b = simpledialog.askinteger("Compare Versions", f"To version (0\u2013{last}):",
                                    minvalue=0, maxvalue=last, initialvalue=buf.version,
                                    parent=self.root)
        if b is None:
            return
        t0 = time.perf_counter()
        hunk = buf.diff_versions(a, b)
        ms = (time.perf_counter() - t0) * 1000
        old = from_units(buf.version_substring(a, hunk.start, hunk.start + hunk.removed))
        win = tk.Toplevel(self.root)
        win.title(f"Diff v{a} \u2192 v{b}")
        win.geometry("640x420")
        ttk.Label(win, padding=8, text=(
            f"Single hunk at offset {hunk.start}: {hunk.removed} removed, "
            f"{len(hunk.inserted)} inserted   (rope diff: {ms:.3f} ms)")).pack(anchor="w")
        body = tk.Text(win, wrap="word", font=self.mono, padx=8, pady=8)
        body.pack(fill="both", expand=True)
        body.tag_configure("del", background="#fde2e2", overstrike=True)
        body.tag_configure("ins", background="#dcfce7")
        body.tag_configure("head", foreground="#6b7280")
        body.insert("end", "Removed:\n", "head")
        body.insert("end", old or "(nothing)", "del" if old else "head")
        body.insert("end", "\n\nInserted:\n", "head")
        ins = from_units(hunk.inserted)
        body.insert("end", ins or "(nothing)", "ins" if ins else "head")
        body.configure(state="disabled")

    def verify_sync(self) -> None:
        ok = self.text.in_sync()
        (messagebox.showinfo if ok else messagebox.showwarning)(
            "Verify", "Rope and view are identical." if ok else
            "Rope and view differ! Re-syncing from the view.", parent=self.root)
        if not ok:
            self.text.resync_from_widget()

    def about(self) -> None:
        messagebox.showinfo("About", (
            f"{APP_NAME}\n\n"
            "A text editor whose document is a persistent (immutable,\n"
            "structurally shared) AVL rope from the Persistent Rope Text Engine.\n\n"
            "Every edit is a new version. Undo, redo and history jumps are O(1)\n"
            "pointer moves; the view is patched with a single rope-diff hunk."),
            parent=self.root)


def main(argv=None) -> None:
    argv = sys.argv[1:] if argv is None else argv
    root = tk.Tk()
    EditorApp(root, argv[0] if argv else None)
    root.mainloop()
