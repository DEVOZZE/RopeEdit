// Change-proportional diff between two rope versions.
//
// Finds the single hunk (common prefix + common suffix) that turns `a` into `b`:
//   Tier 1: parallel top-down descent that skips subtrees shared by identity
//           (O(log n + B) when the tree shapes still line up, e.g. in-leaf edits).
//   Tier 2: in-order leaf walk from both ends, skipping identical leaf objects
//           (O(n / B) once rotations have changed the shapes).
//   Tier 3: character comparison inside the first differing leaf (O(B)).
#pragma once

#include <cstddef>

#include "rope/rope.hpp"

namespace rope {

struct Hunk {
    std::size_t start = 0;    // first differing position
    std::size_t removed = 0;  // units removed from `a` at start
    Text inserted;            // units inserted from `b` at start

    bool empty() const noexcept { return removed == 0 && inserted.empty(); }
    bool operator==(const Hunk&) const = default;
};

Hunk diff(const NodePtr& a, const NodePtr& b);

// Applies a hunk to a plain string (used by tests and callers that hold text).
Text apply(const Text& text, const Hunk& h);

}  // namespace rope
