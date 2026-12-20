"""Versioned document system with structural-sharing persistence.

Provides Git-like version management over an editing timeline:
- Linear history of immutable Rope roots: versions[]
- O(1) undo, redo, and checkout(k) via root pointer navigation
- Automatic redo-tail truncation when editing after an undo
- Change-proportional diffs between any two arbitrary versions
- Records operation metadata per version for history tables
"""

from typing import Any, List, Tuple
from .node import RopeNode
from .core import build, insert, delete, substring, to_string, stats, length
from .diff import diff as rope_diff


class VersionedDocument:
    """A persistent text document with full undo/redo version control.
    
    Attributes:
        B (int): Maximum leaf chunk size.
        versions (List[RopeNode]): Immutable root pointer history.
        operations (List[Tuple[str, Tuple[Any, ...]]]): (op_name, args) per version.
        cur (int): Current version index.
    """

    def __init__(self, initial_text: str = "", B: int = 512) -> None:
        self.B: int = B
        self.versions: List[RopeNode] = [build(initial_text, B=B)]
        self.operations: List[Tuple[str, Tuple[Any, ...]]] = [("init", ())]
        self.cur: int = 0

    @property
    def root(self) -> RopeNode:
        """Return the root node of the current version."""
        return self.versions[self.cur]

    def insert(self, i: int, text: str) -> None:
        """Insert text at 0-based character index i, creating a new version.
        
        Complexity: O(log n + B)
        """
        if not text:
            return
        cur_root = self.versions[self.cur]
        cur_len = length(cur_root)
        if i < 0 or i > cur_len:
            raise IndexError(f"Insert index {i} out of bounds for document of length {cur_len}")

        # Linear history: truncate any invalidated redo tail
        if self.cur < len(self.versions) - 1:
            self.versions = self.versions[:self.cur + 1]
            self.operations = self.operations[:self.cur + 1]

        new_root = insert(cur_root, i, text, B=self.B)
        self.versions.append(new_root)
        self.operations.append(("insert", (i, text)))
        self.cur += 1

    def delete(self, i: int, j: int) -> None:
        """Delete character slice [i, j), creating a new version.
        
        Complexity: O(log n + B)
        """
        cur_root = self.versions[self.cur]
        cur_len = length(cur_root)
        if i < 0 or j > cur_len or i > j:
            raise IndexError(f"Delete range [{i}, {j}) invalid for document of length {cur_len}")
        if i == j:
            return  # No-op

        # Linear history: truncate any invalidated redo tail
        if self.cur < len(self.versions) - 1:
            self.versions = self.versions[:self.cur + 1]
            self.operations = self.operations[:self.cur + 1]

        new_root = delete(cur_root, i, j, B=self.B)
        self.versions.append(new_root)
        self.operations.append(("delete", (i, j)))
        self.cur += 1

    def undo(self) -> bool:
        """Move one version backward in history.
        
        Complexity: O(1)
        Returns:
            True if undo succeeded, False if already at initial version (v0).
        """
        if self.cur > 0:
            self.cur -= 1
            return True
        return False

    def redo(self) -> bool:
        """Move one version forward in history.
        
        Complexity: O(1)
        Returns:
            True if redo succeeded, False if already at latest version.
        """
        if self.cur < len(self.versions) - 1:
            self.cur += 1
            return True
        return False

    def checkout(self, k: int) -> bool:
        """Jump directly to historical version k.
        
        Complexity: O(1)
        Returns:
            True if k is a valid version index, False otherwise.
        """
        if 0 <= k < len(self.versions):
            self.cur = k
            return True
        return False

    def to_string(self) -> str:
        """Flatten current document version to a Python str."""
        return to_string(self.root)

    def substring(self, i: int, j: int) -> str:
        """Extract slice [i, j) from current document version."""
        return substring(self.root, i, j)

    def length(self) -> int:
        """Return length of current document version."""
        return length(self.root)

    def stats(self) -> Tuple[int, int, int]:
        """Return (node_count, height, length) for current version."""
        return stats(self.root)

    def diff(self, version_a: int, version_b: int) -> Tuple[int, int, str]:
        """Compute the minimal hunk between two arbitrary historical versions.
        
        Complexity: O(log n + B) for aligned shapes, O(n/B) for leaf scans.
        """
        if not (0 <= version_a < len(self.versions)):
            raise IndexError(f"Invalid version_a index: {version_a}")
        if not (0 <= version_b < len(self.versions)):
            raise IndexError(f"Invalid version_b index: {version_b}")
        return rope_diff(self.versions[version_a], self.versions[version_b])
