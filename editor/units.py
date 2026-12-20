"""Conversion between Python strings and Tk text units.

Tk 8.6 counts a character outside the Basic Multilingual Plane (for example
an emoji) as two characters, because it stores text as UTF-16. Python counts
it as one. If the rope used Python characters, every offset after an emoji
would be off by one compared with the Text widget.

The editor therefore keeps its rope in *Tk units*: every non-BMP character is
stored as its UTF-16 surrogate pair. Offsets in the rope and in the widget
then always agree. Text is converted back to real characters before it is
saved to disk or handed to Tk.
"""

import re

_NON_BMP = re.compile("[\U00010000-\U0010FFFF]")
_SURROGATE = re.compile("[\ud800-\udfff]")


def _pair(match: "re.Match[str]") -> str:
    code = ord(match.group()) - 0x10000
    return chr(0xD800 + (code >> 10)) + chr(0xDC00 + (code & 0x3FF))


def to_units(text: str) -> str:
    """Python string -> Tk units (non-BMP characters become surrogate pairs)."""
    if text.isascii():
        return text
    return _NON_BMP.sub(_pair, text)


def from_units(text: str) -> str:
    """Tk units -> Python string (surrogate pairs become real characters)."""
    if text.isascii() or not _SURROGATE.search(text):
        return text
    return text.encode("utf-16-le", "surrogatepass").decode("utf-16-le", "replace")


def is_high_surrogate(ch: str) -> bool:
    return "\ud800" <= ch <= "\udbff"


def is_low_surrogate(ch: str) -> bool:
    return "\udc00" <= ch <= "\udfff"
