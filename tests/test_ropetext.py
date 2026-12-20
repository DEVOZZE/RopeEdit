"""Drive the real Tk widget and check the rope never drifts from the view."""
import random

import pytest

tk = pytest.importorskip("tkinter")

from editor.buffer import EditorBuffer  # noqa: E402
from editor.ropetext import RopeText  # noqa: E402


@pytest.fixture(scope="module")
def root():
    try:
        r = tk.Tk()
    except tk.TclError:
        pytest.skip("no display available")
    r.withdraw()
    yield r
    r.destroy()


def test_widget_edits_reach_the_rope(root):
    t = RopeText(root, EditorBuffer("hello\nworld"))
    t.insert("1.5", ", there")
    t.insert("end", "!")
    t.delete("2.0", "2.1")
    t.insert("2.0", "W")
    t.replace("1.0", "1.5", "HELLO")
    assert t.buffer.text() == "HELLO, there\nWorld!"
    assert t.in_sync()


def test_undo_redo_patch_the_view(root):
    t = RopeText(root, EditorBuffer("abc"))
    t.buffer.COALESCE_SECONDS = -1          # every edit is its own group
    t.insert("1.3", "def")
    t.delete("1.0", "1.1")
    assert t.get("1.0", "end-1c") == "bcdef"
    t.undo()
    assert t.get("1.0", "end-1c") == "abcdef"
    t.undo()
    assert t.get("1.0", "end-1c") == "abc"
    t.redo()
    t.redo()
    assert t.get("1.0", "end-1c") == "bcdef" and t.in_sync()


@pytest.mark.parametrize("seed", range(4))
def test_random_widget_session_stays_in_sync(root, seed):
    rng = random.Random(seed)
    t = RopeText(root, EditorBuffer("seed text\nline two\n", B=16))
    pieces = ["x", "yz", "\n", "\u00fc", "\U0001F600", "tab\there", "long " * 20]
    for _ in range(250):
        r = rng.random()
        end = t.index("end-1c")
        lines = int(end.split(".")[0])
        line = rng.randint(1, lines)
        col = rng.randint(0, 12)
        idx = f"{line}.{col}"
        if r < 0.4:
            t.insert(idx, rng.choice(pieces))
        elif r < 0.65:
            t.delete(idx, f"{idx} + {rng.randint(1, 15)} chars")
        elif r < 0.72:
            t.delete(idx)
        elif r < 0.8:
            t.undo()
        elif r < 0.88:
            t.redo()
        elif r < 0.94:
            t.checkout(rng.randrange(t.buffer.version_count))
        else:
            t.replace(idx, f"{idx} + 3 chars", rng.choice(pieces))
        assert t.in_sync(), f"drift after step with r={r:.2f}"
