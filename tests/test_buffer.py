import random

import pytest

from editor.buffer import EditorBuffer, Hunk
from editor.units import from_units, to_units


class FakeClock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        return self.t

    def tick(self, dt=0.1):
        self.t += dt


def apply(text: str, h: Hunk) -> str:
    return text[:h.start] + h.inserted + text[h.start + h.removed:]


def type_text(buf, clock, pos, s):
    for k, ch in enumerate(s):
        buf.insert(pos + k, ch)
        clock.tick()


def test_insert_delete_roundtrip():
    buf = EditorBuffer("hello world")
    buf.insert(5, ",")
    buf.delete(6, 7)
    assert buf.text() == "hello,world"
    assert buf.version == 2


def test_typing_is_one_undo_group():
    clock = FakeClock()
    buf = EditorBuffer("", clock=clock)
    type_text(buf, clock, 0, "hello")
    assert len(buf.groups) == 1
    h = buf.undo()
    assert buf.text() == ""
    assert apply("hello", h) == ""
    assert not buf.can_undo()
    h = buf.redo()
    assert apply("", h) == "hello"
    assert buf.text() == "hello"


def test_pause_starts_new_group():
    clock = FakeClock()
    buf = EditorBuffer("", clock=clock)
    type_text(buf, clock, 0, "abc")
    clock.tick(5)
    type_text(buf, clock, 3, "def")
    assert len(buf.groups) == 2
    buf.undo()
    assert buf.text() == "abc"
    buf.undo()
    assert buf.text() == ""
    buf.redo()
    buf.redo()
    assert buf.text() == "abcdef"


def test_cursor_jump_and_break_group():
    clock = FakeClock()
    buf = EditorBuffer("", clock=clock)
    type_text(buf, clock, 0, "ab")
    buf.insert(0, "x")          # not contiguous with the cursor
    assert len(buf.groups) == 2
    buf.break_group()
    buf.insert(1, "y")
    assert len(buf.groups) == 3


def test_backspace_run_grouped():
    clock = FakeClock()
    buf = EditorBuffer("abcdef", clock=clock)
    for j in range(6, 2, -1):
        buf.delete(j - 1, j)
        clock.tick()
    assert buf.text() == "ab"
    assert len(buf.groups) == 1
    buf.undo()
    assert buf.text() == "abcdef"


def test_typing_over_selection_is_one_replace():
    clock = FakeClock()
    buf = EditorBuffer("hello world", clock=clock)
    buf.delete(6, 11)             # selection removed...
    clock.tick(0.001)
    buf.insert(6, "rope")         # ...and the paste/typed text lands at once
    assert len(buf.groups) == 1 and buf.groups[0].kind == "replace"
    buf.undo()
    assert buf.text() == "hello world"


def test_edit_after_undo_drops_redo_tail():
    clock = FakeClock()
    buf = EditorBuffer("", clock=clock)
    type_text(buf, clock, 0, "one")
    clock.tick(5)
    type_text(buf, clock, 3, "two")
    buf.undo()
    clock.tick(5)
    type_text(buf, clock, 3, "THREE")
    assert buf.text() == "oneTHREE"
    assert not buf.can_redo()
    assert [label for _, label in buf.history()] == ["Opened", "Typed \u201cone\u201d",
                                                     "Typed \u201cTHREE\u201d"]


def test_modified_uses_content_not_identity():
    buf = EditorBuffer("abc")
    assert not buf.is_modified()
    buf.insert(3, "d")
    assert buf.is_modified()
    buf.delete(3, 4)               # new root, same text
    assert not buf.is_modified()
    buf.insert(0, "z")
    buf.mark_saved()
    assert not buf.is_modified()


def test_emoji_offsets_match_tk_units():
    buf = EditorBuffer("a\U0001F600b")
    assert buf.length() == 4       # Tk counts the emoji as 2
    buf.insert(3, "X")             # after the emoji, in Tk units
    assert buf.text() == "a\U0001F600Xb"
    assert from_units(to_units("x\U0001F680y")) == "x\U0001F680y"


def test_hunks_never_split_surrogate_pairs():
    buf = EditorBuffer("\U0001F600")         # 😀 and 😁 share a high surrogate
    buf.delete(0, 2)
    buf.insert(0, "\U0001F601")
    h = buf.checkout(0)
    assert h == Hunk(0, 2, to_units("\U0001F600"))


@pytest.mark.parametrize("seed", range(6))
def test_random_history_hunks_match_oracle(seed):
    rng = random.Random(seed)
    clock = FakeClock()
    alphabet = "abc \n\u00e9\U0001F600"
    buf = EditorBuffer("start", B=8, clock=clock)
    oracle = [to_units("start")]           # text of every version, in Tk units
    for _ in range(300):
        cur = buf.units_text()
        r = rng.random()
        clock.tick(rng.choice([0.01, 0.2, 3]))
        if r < 0.45:
            pos = rng.randint(0, len(cur))
            if 0 < pos < len(cur) and "\udc00" <= cur[pos] <= "\udfff":
                pos -= 1                   # Tk never lands inside a pair
            s = "".join(rng.choice(alphabet) for _ in range(rng.choice([1, 1, 3, 40])))
            buf.insert(pos, s)
        elif r < 0.7 and cur:
            i = rng.randint(0, len(cur) - 1)
            j = min(len(cur), i + rng.choice([1, 1, 4, 30]))
            if "\udc00" <= cur[i] <= "\udfff":
                i -= 1
            if j < len(cur) and "\udc00" <= cur[j] <= "\udfff":
                j += 1
            buf.delete(i, j)
        else:
            before = buf.units_text()
            op = rng.random()
            if op < 0.4:
                h = buf.undo()
            elif op < 0.8:
                h = buf.redo()
            else:
                h = buf.checkout(rng.randrange(buf.version_count))
            after = buf.units_text()
            assert apply(before, h) == after if h else before == after
            if h:
                for edge in (h.start, h.start + len(h.inserted)):
                    assert not (0 < edge < len(after) and "\udc00" <= after[edge] <= "\udfff")
            continue
        del oracle[buf.version:]
        oracle.append(buf.units_text())
        assert len(oracle) == buf.version_count
    for v in range(buf.version_count):
        buf.checkout(v)
        assert buf.units_text() == oracle[v]
