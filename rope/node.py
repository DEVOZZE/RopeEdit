"""Node definitions for the persistent Rope data structure.

A Rope represents a string as a balanced binary tree:
- Leaf nodes store chunks of text up to size 2B.
- Internal nodes store structural metadata (weight, length, height).

All nodes are immutable: attributes are set once in __init__ and any later
assignment (or deletion) raises AttributeError. Edits path-copy instead.
(__slots__ only saves memory; the __setattr__ guard is what enforces read-only.)
"""

from typing import Optional, Union


class Leaf:
    """Leaf node storing a slice of text.
    
    Attributes (read-only):
        text (str): Chunk of string data stored in this leaf.
        length (int): Number of characters in this leaf.
        height (int): Always 1 for a leaf node.
    """
    __slots__ = ('text', 'length', 'height')

    def __init__(self, text: str) -> None:
        if not text:
            raise ValueError("Leaf cannot be instantiated with empty text.")
        # object.__setattr__ bypasses our read-only guard during construction
        object.__setattr__(self, 'text', text)
        object.__setattr__(self, 'length', len(text))
        object.__setattr__(self, 'height', 1)

    def __setattr__(self, name, value):
        raise AttributeError("Leaf is immutable")

    def __delattr__(self, name):
        raise AttributeError("Leaf is immutable")

    def __repr__(self) -> str:
        return f"Leaf({self.text!r})"


class Node:
    """Internal binary tree node in the Rope.
    
    Attributes (read-only):
        left (Leaf | Node): Left child subtree.
        right (Leaf | Node): Right child subtree.
        weight (int): Total character count of the left subtree.
                      Used for O(log n) indexing and navigation.
        length (int): Total character count under this entire subtree.
        height (int): Height of this node in the AVL tree.
    """
    __slots__ = ('left', 'right', 'weight', 'length', 'height')

    def __init__(
        self,
        left: Union['Node', Leaf],
        right: Union['Node', Leaf],
        weight: int,
        length: int,
        height: int,
    ) -> None:
        # object.__setattr__ bypasses our read-only guard during construction
        object.__setattr__(self, 'left', left)
        object.__setattr__(self, 'right', right)
        object.__setattr__(self, 'weight', weight)
        object.__setattr__(self, 'length', length)
        object.__setattr__(self, 'height', height)

    def __setattr__(self, name, value):
        raise AttributeError("Node is immutable")

    def __delattr__(self, name):
        raise AttributeError("Node is immutable")

    def __repr__(self) -> str:
        return f"Node(weight={self.weight}, len={self.length}, h={self.height})"


# Type alias for any valid rope node
RopeNode = Optional[Union[Node, Leaf]]
