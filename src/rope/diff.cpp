#include "rope/diff.hpp"

#include <algorithm>
#include <optional>
#include <vector>

namespace rope {

namespace {

// Stack-based in-order leaf iterator, forwards or backwards.
class LeafIter {
public:
    LeafIter(const NodePtr& root, bool reverse) : reverse_(reverse) {
        if (root) stack_.push_back(root.get());
    }
    const Node* next() {
        while (!stack_.empty()) {
            const Node* cur = stack_.back();
            stack_.pop_back();
            if (cur->is_leaf()) return cur;
            if (reverse_) {
                stack_.push_back(cur->left().get());
                stack_.push_back(cur->right().get());
            } else {
                stack_.push_back(cur->right().get());
                stack_.push_back(cur->left().get());
            }
        }
        return nullptr;
    }

private:
    bool reverse_;
    std::vector<const Node*> stack_;
};

// Tier 1, left side. nullopt when the shapes diverge.
std::optional<std::size_t> parallel_prefix(const NodePtr& a, const NodePtr& b) {
    if (a == b) return length(a);
    if (!a || !b) return 0;
    if (a->is_leaf() && b->is_leaf()) {
        const std::size_t m = std::min(a->length(), b->length());
        for (std::size_t k = 0; k < m; ++k) {
            if (a->text()[k] != b->text()[k]) return k;
        }
        return m;
    }
    if (!a->is_leaf() && !b->is_leaf()) {
        if (a->left() == b->left()) {  // shared left subtree: skip it in O(1)
            auto r = parallel_prefix(a->right(), b->right());
            if (!r) return std::nullopt;
            return a->weight() + *r;
        }
        auto l = parallel_prefix(a->left(), b->left());
        if (!l) return std::nullopt;
        if (*l < std::min(a->weight(), b->weight())) return l;  // mismatch inside the lefts
        if (a->weight() == b->weight()) {
            auto r = parallel_prefix(a->right(), b->right());
            if (!r) return std::nullopt;
            return a->weight() + *r;
        }
    }
    return std::nullopt;
}

// Tier 1, right side (mirror image). nullopt when the shapes diverge.
std::optional<std::size_t> parallel_suffix(const NodePtr& a, const NodePtr& b) {
    if (a == b) return length(a);
    if (!a || !b) return 0;
    if (a->is_leaf() && b->is_leaf()) {
        const std::size_t m = std::min(a->length(), b->length());
        for (std::size_t k = 1; k <= m; ++k) {
            if (a->text()[a->length() - k] != b->text()[b->length() - k]) return k - 1;
        }
        return m;
    }
    if (!a->is_leaf() && !b->is_leaf()) {
        const std::size_t ar = a->length() - a->weight();
        const std::size_t br = b->length() - b->weight();
        if (a->right() == b->right()) {
            auto l = parallel_suffix(a->left(), b->left());
            if (!l) return std::nullopt;
            return ar + *l;
        }
        auto r = parallel_suffix(a->right(), b->right());
        if (!r) return std::nullopt;
        if (*r < std::min(ar, br)) return r;
        if (ar == br) {
            auto l = parallel_suffix(a->left(), b->left());
            if (!l) return std::nullopt;
            return ar + *l;
        }
    }
    return std::nullopt;
}

// Tier 2: walk leaves from the left, skipping shared leaf objects.
std::size_t leaf_walk_prefix(const NodePtr& a, const NodePtr& b) {
    LeafIter ia(a, false), ib(b, false);
    const Node* la = ia.next();
    const Node* lb = ib.next();
    std::size_t oa = 0, ob = 0, prefix = 0;
    while (la && lb) {
        if (la == lb && oa == 0 && ob == 0) {
            prefix += la->length();
            la = ia.next();
            lb = ib.next();
            continue;
        }
        const std::size_t chunk = std::min(la->length() - oa, lb->length() - ob);
        for (std::size_t k = 0; k < chunk; ++k) {
            if (la->text()[oa + k] != lb->text()[ob + k]) return prefix + k;
        }
        prefix += chunk;
        oa += chunk;
        ob += chunk;
        if (oa == la->length()) { la = ia.next(); oa = 0; }
        if (ob == lb->length()) { lb = ib.next(); ob = 0; }
    }
    return prefix;
}

// Tier 2 reversed, bounded by max_suffix so it never overlaps the prefix.
std::size_t leaf_walk_suffix(const NodePtr& a, const NodePtr& b, std::size_t max_suffix) {
    if (max_suffix == 0) return 0;
    LeafIter ia(a, true), ib(b, true);
    const Node* la = ia.next();
    const Node* lb = ib.next();
    std::size_t oa = 0, ob = 0, suffix = 0;
    while (la && lb && suffix < max_suffix) {
        if (la == lb && oa == 0 && ob == 0 && suffix + la->length() <= max_suffix) {
            suffix += la->length();
            la = ia.next();
            lb = ib.next();
            continue;
        }
        const std::size_t chunk =
            std::min({la->length() - oa, lb->length() - ob, max_suffix - suffix});
        for (std::size_t k = 0; k < chunk; ++k) {
            if (la->text()[la->length() - 1 - (oa + k)] != lb->text()[lb->length() - 1 - (ob + k)]) {
                return suffix + k;
            }
        }
        suffix += chunk;
        oa += chunk;
        ob += chunk;
        if (oa == la->length()) { la = ia.next(); oa = 0; }
        if (ob == lb->length()) { lb = ib.next(); ob = 0; }
    }
    return suffix;
}

}  // namespace

Hunk diff(const NodePtr& a, const NodePtr& b) {
    if (a == b) return {};
    const std::size_t la = length(a), lb = length(b);

    std::size_t prefix = parallel_prefix(a, b).value_or(static_cast<std::size_t>(-1));
    if (prefix == static_cast<std::size_t>(-1)) prefix = leaf_walk_prefix(a, b);
    prefix = std::min({prefix, la, lb});

    const std::size_t max_suffix = std::min(la, lb) - prefix;
    std::size_t suffix;
    if (auto s = parallel_suffix(a, b)) {
        suffix = *s;
    } else {
        suffix = leaf_walk_suffix(a, b, max_suffix);
    }
    suffix = std::min(suffix, max_suffix);

    Hunk h;
    h.start = prefix;
    h.removed = la - prefix - suffix;
    h.inserted = substring(b, prefix, lb - suffix);
    return h;
}

Text apply(const Text& text, const Hunk& h) {
    Text out;
    out.reserve(text.size() - h.removed + h.inserted.size());
    out.append(text, 0, h.start).append(h.inserted).append(text, h.start + h.removed, Text::npos);
    return out;
}

}  // namespace rope
