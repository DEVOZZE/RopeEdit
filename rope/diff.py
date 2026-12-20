"""Change-proportional diff engine for the persistent Rope.

Computes the minimal single hunk (start, removed_len, inserted_text) between
two rope versions.

Algorithm (3-Tiered Diff):
1. Tier 1 (Parallel descent): Walks matching tree shapes top-down, skipping
   any subtree pair where `a is b` in O(1). Runs in O(log n + B) for in-leaf edits.
2. Tier 2 (Leaf-identity walk): If rotations or splits diverged tree shapes,
   walks leaves in-order from both ends, skipping identical leaf objects
   where `leaf_a is leaf_b` in O(n/B).
3. Tier 3 (Character fallback): Pinpoints the exact mismatch within the
   differing leaf chunk in O(B) without scanning the rest of the document.

Complexity:
- In-leaf edits / aligned shapes: O(log n + B)
- Structural edits / diverged shapes: O(n/B)
- Disjoint / unshared text: O(n)
"""

from typing import Generator, List, Optional, Tuple
from .node import Leaf, Node, RopeNode
from .core import length, substring

# Switch for the right-side subtree-skipping optimisation (kept so tests and
# benchmarks can compare with/without it).
USE_PARALLEL_SUFFIX = True


def _iter_leaves(node: RopeNode) -> Generator[Leaf, None, None]:
    """Yield all Leaf nodes in in-order sequence."""
    if node is None:
        return
    stack: List[RopeNode] = [node]
    while stack:
        curr = stack.pop()
        if isinstance(curr, Leaf):
            yield curr
        elif isinstance(curr, Node):
            stack.append(curr.right)
            stack.append(curr.left)


def _iter_leaves_reversed(node: RopeNode) -> Generator[Leaf, None, None]:
    """Yield all Leaf nodes in reverse in-order sequence (right to left)."""
    if node is None:
        return
    stack: List[RopeNode] = [node]
    while stack:
        curr = stack.pop()
        if isinstance(curr, Leaf):
            yield curr
        elif isinstance(curr, Node):
            stack.append(curr.left)
            stack.append(curr.right)


def _parallel_prefix(a: RopeNode, b: RopeNode) -> Optional[int]:
    """Tier 1: Parallel top-down descent skipping identical subtrees.
    
    Returns common prefix length if tree shapes align, or None if shapes diverge.
    """
    if a is b:
        return length(a)
    if a is None or b is None:
        return 0

    if isinstance(a, Leaf) and isinstance(b, Leaf):
        # Character-level prefix in leaf
        min_len = min(a.length, b.length)
        for idx in range(min_len):
            if a.text[idx] != b.text[idx]:
                return idx
        return min_len

    if isinstance(a, Node) and isinstance(b, Node):
        if a.left is b.left:
            # Identical left subtree: skip it in O(1), continue in the right
            right_p = _parallel_prefix(a.right, b.right)
            return (a.weight + right_p) if right_p is not None else None
        left_p = _parallel_prefix(a.left, b.left)
        if left_p is None:
            return None
        if left_p < min(a.weight, b.weight):
            # Mismatch found strictly inside the left subtrees: that is the answer
            return left_p
        if a.weight == b.weight:
            # Lefts are fully equal; keep going in the right subtrees
            right_p = _parallel_prefix(a.right, b.right)
            return (a.weight + right_p) if right_p is not None else None

    return None  # Shapes diverged; fall back to Tier 2


def _leaf_walk_prefix(a: RopeNode, b: RopeNode) -> int:
    """Tier 2: In-order leaf scan skipping identical leaf objects."""
    gen_a = _iter_leaves(a)
    gen_b = _iter_leaves(b)

    leaf_a: Optional[Leaf] = next(gen_a, None)
    leaf_b: Optional[Leaf] = next(gen_b, None)
    off_a, off_b = 0, 0
    prefix_len = 0

    while leaf_a is not None and leaf_b is not None:
        # Fast object-identity skip
        if leaf_a is leaf_b and off_a == 0 and off_b == 0:
            prefix_len += leaf_a.length
            leaf_a = next(gen_a, None)
            leaf_b = next(gen_b, None)
            continue

        # Character comparison inside differing chunk
        rem_a = leaf_a.length - off_a
        rem_b = leaf_b.length - off_b
        chunk_len = min(rem_a, rem_b)

        mismatch_found = False
        for k in range(chunk_len):
            if leaf_a.text[off_a + k] != leaf_b.text[off_b + k]:
                prefix_len += k
                mismatch_found = True
                break
        
        if mismatch_found:
            return prefix_len

        prefix_len += chunk_len
        off_a += chunk_len
        off_b += chunk_len

        if off_a == leaf_a.length:
            leaf_a = next(gen_a, None)
            off_a = 0
        if off_b == leaf_b.length:
            leaf_b = next(gen_b, None)
            off_b = 0

    return prefix_len


def _leaf_walk_suffix(a: RopeNode, b: RopeNode, max_suffix: int) -> int:
    """Tier 2 reversed: Right-to-left scan skipping identical leaf objects."""
    if max_suffix <= 0:
        return 0

    gen_a = _iter_leaves_reversed(a)
    gen_b = _iter_leaves_reversed(b)

    leaf_a: Optional[Leaf] = next(gen_a, None)
    leaf_b: Optional[Leaf] = next(gen_b, None)
    off_a, off_b = 0, 0
    suffix_len = 0

    while leaf_a is not None and leaf_b is not None and suffix_len < max_suffix:
        # Fast object-identity skip if whole leaf is available and fits within max_suffix
        if leaf_a is leaf_b and off_a == 0 and off_b == 0:
            if suffix_len + leaf_a.length <= max_suffix:
                suffix_len += leaf_a.length
                leaf_a = next(gen_a, None)
                leaf_b = next(gen_b, None)
                continue

        rem_a = leaf_a.length - off_a
        rem_b = leaf_b.length - off_b
        chunk_len = min(rem_a, rem_b, max_suffix - suffix_len)

        mismatch_found = False
        for k in range(chunk_len):
            # Checking from back of current remaining window
            char_a = leaf_a.text[leaf_a.length - 1 - (off_a + k)]
            char_b = leaf_b.text[leaf_b.length - 1 - (off_b + k)]
            if char_a != char_b:
                suffix_len += k
                mismatch_found = True
                break

        if mismatch_found:
            return suffix_len

        suffix_len += chunk_len
        off_a += chunk_len
        off_b += chunk_len

        if off_a == leaf_a.length:
            leaf_a = next(gen_a, None)
            off_a = 0
        if off_b == leaf_b.length:
            leaf_b = next(gen_b, None)
            off_b = 0

    return suffix_len


def _parallel_suffix(a: RopeNode, b: RopeNode) -> Optional[int]:
    """Tier 1 (mirror image): parallel descent from the RIGHT, skipping identical subtrees.
    
    Returns the common suffix length if the right-hand sides line up, or None
    if the shapes diverge (the caller then falls back to the leaf walk).
    Two nodes line up when their right subtrees have the same length.
    """
    if a is b:
        return length(a)
    if a is None or b is None:
        return 0

    if isinstance(a, Leaf) and isinstance(b, Leaf):
        # Character-level suffix inside the leaf
        min_len = min(a.length, b.length)
        for k in range(1, min_len + 1):
            if a.text[-k] != b.text[-k]:
                return k - 1
        return min_len

    if isinstance(a, Node) and isinstance(b, Node):
        a_right_len = a.length - a.weight
        b_right_len = b.length - b.weight
        if a.right is b.right:
            # Identical right subtree: skip it in O(1), continue in the left
            left_s = _parallel_suffix(a.left, b.left)
            return (a_right_len + left_s) if left_s is not None else None
        right_s = _parallel_suffix(a.right, b.right)
        if right_s is None:
            return None
        if right_s < min(a_right_len, b_right_len):
            # Mismatch found strictly inside the right subtrees: that is the answer
            return right_s
        if a_right_len == b_right_len:
            # Rights are fully equal; keep going in the left subtrees
            left_s = _parallel_suffix(a.left, b.left)
            return (a_right_len + left_s) if left_s is not None else None

    return None  # Shapes diverged; fall back to the leaf walk


def diff(a: RopeNode, b: RopeNode) -> Tuple[int, int, str]:
    """Compute the single hunk difference between two rope versions.
    
    Returns:
        (start, removed_len, inserted_text)
        where:
        - start: 0-based character index where difference starts.
        - removed_len: number of characters removed from 'a'.
        - inserted_text: text inserted into 'b'.
    """
    if a is b:
        return 0, 0, ""

    len_a = length(a)
    len_b = length(b)

    # 1. Compute common prefix (try Tier 1 parallel, fallback to Tier 2 leaf walk)
    prefix_len = _parallel_prefix(a, b)
    if prefix_len is None:
        prefix_len = _leaf_walk_prefix(a, b)

    # 2. Compute common suffix (bounded so it doesn't overlap prefix)
    max_suffix = min(len_a, len_b) - prefix_len
    suffix_len = _parallel_suffix(a, b) if USE_PARALLEL_SUFFIX else None
    if suffix_len is None:
        suffix_len = _leaf_walk_suffix(a, b, max_suffix)
    suffix_len = min(suffix_len, max_suffix)

    start = prefix_len
    removed_len = len_a - prefix_len - suffix_len
    inserted_len = len_b - prefix_len - suffix_len

    # 3. Extract the inserted hunk directly from b in O(log n + inserted_len)
    inserted_text = substring(b, start, start + inserted_len)

    return start, removed_len, inserted_text
