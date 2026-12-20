"""Core operations for the persistent Rope data structure.

A persistent Rope is an immutable, balanced binary tree designed for efficient
text editing on large documents.

Complexity Guarantees:
- index(i): O(log n)
- concat(a, b): O(log n) join-based AVL
- split(i): O(log n + B)
- insert(i, s): O(log n + B) (fast-path O(log n + B) for in-leaf edits)
- delete(i, j): O(log n + B) (fast-path O(log n + B) for in-leaf edits)
- substring(i, j): O(log n + m) returning Python str
- to_string(): O(n)
"""

from typing import List, Optional, Tuple
from .node import Leaf, Node, RopeNode


def height(node: RopeNode) -> int:
    """Return the height of a rope node (0 if None)."""
    return 0 if node is None else node.height


def length(node: RopeNode) -> int:
    """Return total character length of a rope node (0 if None)."""
    return 0 if node is None else node.length


def make_node(left: RopeNode, right: RopeNode) -> Node:
    """Construct an internal Node from two non-null children.
    
    Computes weight (left subtree length), total length, and AVL height.
    Note: Leaf merging is explicitly handled in concat(), not here.
    
    Complexity: O(1)
    """
    if left is None or right is None:
        raise ValueError("Cannot create an internal Node with a None child.")
    left_len = left.length
    right_len = right.length
    h = 1 + max(left.height, right.height)
    return Node(left, right, left_len, left_len + right_len, h)


def _balance_factor(node: Node) -> int:
    """Return the AVL balance factor: height(left) - height(right)."""
    return height(node.left) - height(node.right)


def _rotate_right(node: Node) -> Node:
    r"""Perform a standard AVL right rotation (immutable, returns new nodes).
    
         node                left
        /    \              /    \
      left    C    -->     A    new_node
     /    \                     /      \
    A      B                   B        C
    """
    left = node.left
    if not isinstance(left, Node):
        raise TypeError("Cannot rotate right when left child is not an internal Node.")
    new_right = make_node(left.right, node.right)
    return make_node(left.left, new_right)


def _rotate_left(node: Node) -> Node:
    r"""Perform a standard AVL left rotation (immutable, returns new nodes).
    
      node                     right
     /    \                   /     \
    A    right      -->   new_node   C
        /     \           /      \
       B       C         A        B
    """
    right = node.right
    if not isinstance(right, Node):
        raise TypeError("Cannot rotate left when right child is not an internal Node.")
    new_left = make_node(node.left, right.left)
    return make_node(new_left, right.right)


def _balance(node: Node) -> Node:
    """Restore AVL balance invariant |height(left) - height(right)| <= 1."""
    bf = _balance_factor(node)
    
    # Left-heavy
    if bf > 1:
        left = node.left
        if isinstance(left, Node) and _balance_factor(left) < 0:
            # LR case: rotate left child left first
            node = make_node(_rotate_left(left), node.right)
        return _rotate_right(node)
    
    # Right-heavy
    if bf < -1:
        right = node.right
        if isinstance(right, Node) and _balance_factor(right) > 0:
            # RL case: rotate right child right first
            node = make_node(node.left, _rotate_right(right))
        return _rotate_left(node)
    
    return node


def concat(a: RopeNode, b: RopeNode, B: int = 512) -> RopeNode:
    """Concatenate two rope trees into a single balanced rope.
    
    Balancing Strategy:
      Join-based AVL (descend the taller tree's spine, rotate on the way back up).
    
    Leaf-level Optimization:
      When both inputs are Leaf nodes and their combined text length <= B,
      they are merged into a single Leaf to prevent fragmentation.
    
    Complexity: O(|height(a) - height(b)|) = O(log n)
    """
    if a is None:
        return b
    if b is None:
        return a

    # Leaf-level merge when adjacent leaves fit within B
    if isinstance(a, Leaf) and isinstance(b, Leaf):
        if a.length + b.length <= B:
            return Leaf(a.text + b.text)
        return make_node(a, b)

    # If heights are already balanced, join directly
    if abs(a.height - b.height) <= 1:
        return make_node(a, b)

    # a is taller: descend a's right spine until matching height, then rebalance up
    if a.height > b.height:
        if isinstance(a, Leaf):
            return make_node(a, b)
        new_right = concat(a.right, b, B)
        return _balance(make_node(a.left, new_right))

    # b is taller: descend b's left spine until matching height, then rebalance up
    if isinstance(b, Leaf):
        return make_node(a, b)
    new_left = concat(a, b.left, B)
    return _balance(make_node(new_left, b.right))


def build(text: str, B: int = 512) -> RopeNode:
    """Construct a balanced persistent rope from a string.
    
    Step 1: cut the text into chunks of B characters ONCE (each character is
            copied exactly once, O(n) total).
    Step 2: build the tree over index ranges [lo, hi) of the chunk list.
            No strings are sliced during this step; each tree node is O(1).
            Splitting the range in half keeps the child heights within 1
            of each other, so the result is AVL balanced without rotations.
    
    Complexity: O(n) time (O(n) chunking + O(n/B) nodes),
                O(log(n/B)) call stack depth.
    """
    if not text:
        return None
    chunks = [text[i:i + B] for i in range(0, len(text), B)]
    return _build_range(chunks, 0, len(chunks))


def _build_range(chunks: List[str], lo: int, hi: int) -> RopeNode:
    """Build a balanced subtree from chunks[lo:hi] using index ranges only.
    
    Complexity: O(hi - lo) nodes, recursion depth O(log(hi - lo)).
    """
    if hi - lo == 1:
        return Leaf(chunks[lo])
    mid = (lo + hi) // 2
    left = _build_range(chunks, lo, mid)
    right = _build_range(chunks, mid, hi)
    return make_node(left, right)


def index(node: RopeNode, i: int) -> str:
    """Retrieve character at 0-based index i.
    
    Uses the node's left-subtree weight for O(1) decision at each level.
    
    Complexity: O(log n)
    """
    if node is None or i < 0 or i >= node.length:
        raise IndexError(f"Index {i} out of bounds for rope of length {length(node)}")

    curr = node
    while isinstance(curr, Node):
        if i < curr.weight:
            curr = curr.left
        else:
            i -= curr.weight
            curr = curr.right
    return curr.text[i]


def split(node: RopeNode, i: int, B: int = 512) -> Tuple[RopeNode, RopeNode]:
    """Split the rope at 0-based character index i into two ropes (left, right).
    
    The left rope contains characters [0, i), and the right contains [i, n).
    Performs a single root-to-leaf descent, rebuilding subtrees with concat.
    
    Complexity: O(log n + B)
    """
    if node is None:
        return None, None
    if i <= 0:
        return None, node
    if i >= node.length:
        return node, None

    if isinstance(node, Leaf):
        left_text = node.text[:i]
        right_text = node.text[i:]
        left_leaf = Leaf(left_text) if left_text else None
        right_leaf = Leaf(right_text) if right_text else None
        return left_leaf, right_leaf

    if i < node.weight:
        left_left, left_right = split(node.left, i, B)
        return left_left, concat(left_right, node.right, B)
    else:
        right_left, right_right = split(node.right, i - node.weight, B)
        return concat(node.left, right_left, B), right_right


def _fast_insert(node: RopeNode, i: int, text: str, B: int) -> Optional[RopeNode]:
    """In-leaf fast path for insertion.
    
    If the insertion falls inside a single leaf and that leaf does not overflow
    2 * B characters, replaces only the single leaf and path-copies the spine.
    Tree structure is unchanged, preserving structural sharing for diffs.
    Returns None if the insertion would overflow or cannot be applied in-leaf.
    """
    if node is None:
        return None

    if isinstance(node, Leaf):
        if node.length + len(text) <= 2 * B:
            new_text = node.text[:i] + text + node.text[i:]
            return Leaf(new_text)
        return None  # Overflow -> fall back to general split/concat

    if i <= node.weight:
        # Try left child
        new_left = _fast_insert(node.left, i, text, B)
        if new_left is not None:
            return make_node(new_left, node.right)
        # If at exact boundary, right child at offset 0 might accept it
        if i == node.weight:
            new_right = _fast_insert(node.right, 0, text, B)
            if new_right is not None:
                return make_node(node.left, new_right)
        return None
    else:
        new_right = _fast_insert(node.right, i - node.weight, text, B)
        if new_right is not None:
            return make_node(node.left, new_right)
        return None


def insert(node: RopeNode, i: int, text: str, B: int = 512) -> RopeNode:
    """Insert text at 0-based character index i.
    
    First attempts the in-leaf fast path to preserve subtree identities.
    Falls back to split and concat if the target leaf overflows.
    
    Complexity: O(log n + B)
    """
    if not text:
        return node
    if node is None:
        return build(text, B)
    if i < 0 or i > node.length:
        raise IndexError(f"Insert index {i} out of bounds for rope length {node.length}")

    # Fast path: in-leaf insertion
    fast = _fast_insert(node, i, text, B)
    if fast is not None:
        return fast

    # General path: split and concat
    left, right = split(node, i, B)
    new_subtree = build(text, B)
    return concat(concat(left, new_subtree, B), right, B)


def _fast_delete(node: RopeNode, i: int, j: int, B: int) -> Tuple[bool, Optional[RopeNode]]:
    """In-leaf fast path for deletion.
    
    Returns (handled, result_node).
    - If handled is True:
        result_node is the updated subtree (or None if the entire subtree was deleted).
    - If handled is False:
        deletion spanned multiple leaves; fall back to split/concat.
    
    Handles a leaf becoming empty by removing it and rebalancing/joining with concat.
    """
    if node is None:
        return False, None

    if isinstance(node, Leaf):
        # The entire deletion range is within this single leaf
        new_text = node.text[:i] + node.text[j:]
        if new_text:
            return True, Leaf(new_text)
        # Leaf becomes empty: return None so parent collapses
        return True, None

    if j <= node.weight:
        handled, new_left = _fast_delete(node.left, i, j, B)
        if not handled:
            return False, None
        if new_left is None:
            # Left child was completely removed; right child moves up
            return True, node.right
        return True, concat(new_left, node.right, B)

    if i >= node.weight:
        handled, new_right = _fast_delete(node.right, i - node.weight, j - node.weight, B)
        if not handled:
            return False, None
        if new_right is None:
            # Right child was completely removed; left child moves up
            return True, node.left
        return True, concat(node.left, new_right, B)

    # Deletion range spans across node.weight (spans both children / multiple leaves)
    return False, None


def delete(node: RopeNode, i: int, j: int, B: int = 512) -> RopeNode:
    """Delete slice [i, j) from the rope.
    
    First attempts in-leaf fast path if the entire range is contained in one leaf.
    Falls back to two splits and concat if spanning multiple leaves.
    
    Complexity: O(log n + B)
    """
    if node is None or i >= j:
        return node
    if i < 0 or j > node.length:
        raise IndexError(f"Delete range [{i}, {j}) out of bounds for rope length {node.length}")

    # Fast path: in-leaf deletion
    handled, fast_res = _fast_delete(node, i, j, B)
    if handled:
        return fast_res

    # General path: split [0, i), [i, j), [j, n)
    left, remainder = split(node, i, B)
    _, right = split(remainder, j - i, B)
    return concat(left, right, B)


def substring(node: RopeNode, i: int, j: int) -> str:
    """Extract substring for character slice [i, j) as a Python str.
    
    Visits only subtrees intersecting [i, j) and collects leaf chunks.
    
    Complexity: O(log n + m) where m = j - i
    """
    if node is None or i >= j:
        return ""
    
    i = max(0, i)
    j = min(node.length, j)
    if i >= j:
        return ""

    chunks: List[str] = []

    def _collect(curr: RopeNode, start: int, end: int) -> None:
        if curr is None or start >= end:
            return
        if isinstance(curr, Leaf):
            chunks.append(curr.text[start:end])
            return
        
        # Traverse left child if interval overlaps [0, curr.weight)
        if start < curr.weight:
            _collect(curr.left, start, min(end, curr.weight))
        
        # Traverse right child if interval overlaps [curr.weight, curr.length)
        if end > curr.weight:
            _collect(curr.right, max(0, start - curr.weight), end - curr.weight)

    _collect(node, i, j)
    return "".join(chunks)


def to_string(node: RopeNode) -> str:
    """Flatten the entire rope into a standard Python str.
    
    Complexity: O(n)
    """
    if node is None:
        return ""
    return substring(node, 0, node.length)


def stats(node: RopeNode) -> Tuple[int, int, int]:
    """Compute structural metrics of the rope.
    
    Returns:
        (node_count, height, length)
    """
    if node is None:
        return 0, 0, 0

    count = 0
    def _walk(curr: RopeNode) -> None:
        nonlocal count
        if curr is None:
            return
        count += 1
        if isinstance(curr, Node):
            _walk(curr.left)
            _walk(curr.right)

    _walk(node)
    return count, node.height, node.length
