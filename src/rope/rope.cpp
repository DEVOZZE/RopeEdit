#include "rope/rope.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace rope {

namespace {

std::size_t count_newlines(TextView t) {
    return static_cast<std::size_t>(std::count(t.begin(), t.end(), u'\n'));
}

NodePtr make_leaf(Text text) { return std::make_shared<Node>(std::move(text)); }

NodePtr make_node(NodePtr left, NodePtr right) {
    return std::make_shared<Node>(std::move(left), std::move(right));
}

int balance_factor(const Node& n) { return height(n.left()) - height(n.right()); }

//      node              left
//     /    \            /    \.
//   left    C   -->    A    node'
//   /  \                    /   \.
//  A    B                  B     C
NodePtr rotate_right(const NodePtr& n) {
    const NodePtr& l = n->left();
    return make_node(l->left(), make_node(l->right(), n->right()));
}

NodePtr rotate_left(const NodePtr& n) {
    const NodePtr& r = n->right();
    return make_node(make_node(n->left(), r->left()), r->right());
}

// Restores |height(left) - height(right)| <= 1 with at most two rotations.
NodePtr rebalance(NodePtr n) {
    const int bf = balance_factor(*n);
    if (bf > 1) {
        const NodePtr& l = n->left();
        if (!l->is_leaf() && balance_factor(*l) < 0) n = make_node(rotate_left(l), n->right());
        return rotate_right(n);
    }
    if (bf < -1) {
        const NodePtr& r = n->right();
        if (!r->is_leaf() && balance_factor(*r) > 0) n = make_node(n->left(), rotate_right(r));
        return rotate_left(n);
    }
    return n;
}

NodePtr build_range(const std::vector<Text>& chunks, std::size_t lo, std::size_t hi) {
    if (hi - lo == 1) return make_leaf(chunks[lo]);
    const std::size_t mid = lo + (hi - lo) / 2;
    return make_node(build_range(chunks, lo, mid), build_range(chunks, mid, hi));
}

// In-leaf insert: replaces one leaf and path-copies the spine, keeping the tree
// shape (so diffs stay O(log n + B)). nullptr if the leaf would exceed 2B.
NodePtr fast_insert(const NodePtr& n, std::size_t i, TextView text, std::size_t B) {
    if (n->is_leaf()) {
        if (n->length() + text.size() > 2 * B) return nullptr;
        Text t;
        t.reserve(n->length() + text.size());
        t.append(n->text(), 0, i).append(text).append(n->text(), i, Text::npos);
        return make_leaf(std::move(t));
    }
    if (i <= n->weight()) {
        if (NodePtr l = fast_insert(n->left(), i, text, B)) return make_node(l, n->right());
        if (i == n->weight()) {
            if (NodePtr r = fast_insert(n->right(), 0, text, B)) return make_node(n->left(), r);
        }
        return nullptr;
    }
    if (NodePtr r = fast_insert(n->right(), i - n->weight(), text, B)) return make_node(n->left(), r);
    return nullptr;
}

// In-leaf erase. Returns {handled, result}; result is nullptr when the subtree
// became empty. handled == false means the range spans several leaves.
std::pair<bool, NodePtr> fast_erase(const NodePtr& n, std::size_t i, std::size_t j,
                                    std::size_t B) {
    if (n->is_leaf()) {
        Text t;
        t.reserve(n->length() - (j - i));
        t.append(n->text(), 0, i).append(n->text(), j, Text::npos);
        return {true, t.empty() ? nullptr : make_leaf(std::move(t))};
    }
    if (j <= n->weight()) {
        auto [ok, l] = fast_erase(n->left(), i, j, B);
        if (!ok) return {false, nullptr};
        return {true, l ? concat(l, n->right(), B) : n->right()};
    }
    if (i >= n->weight()) {
        auto [ok, r] = fast_erase(n->right(), i - n->weight(), j - n->weight(), B);
        if (!ok) return {false, nullptr};
        return {true, r ? concat(n->left(), r, B) : n->left()};
    }
    return {false, nullptr};
}

void collect(const Node& n, std::size_t i, std::size_t j, Text& out) {
    if (n.is_leaf()) {
        out.append(n.text(), i, j - i);
        return;
    }
    if (i < n.weight()) collect(*n.left(), i, std::min(j, n.weight()), out);
    if (j > n.weight()) {
        collect(*n.right(), i > n.weight() ? i - n.weight() : 0, j - n.weight(), out);
    }
}

}  // namespace

Node::Node(Text text)
    : text_(std::move(text)),
      left_(nullptr),
      right_(nullptr),
      weight_(text_.size()),
      length_(text_.size()),
      newlines_(count_newlines(text_)),
      height_(1) {
    if (text_.empty()) throw std::invalid_argument("rope::Node: a leaf cannot be empty");
}

Node::Node(NodePtr left, NodePtr right)
    : text_(),
      left_(std::move(left)),
      right_(std::move(right)),
      weight_(left_ ? left_->length() : 0),
      length_((left_ ? left_->length() : 0) + (right_ ? right_->length() : 0)),
      newlines_((left_ ? left_->newlines() : 0) + (right_ ? right_->newlines() : 0)),
      height_(1 + std::max(left_ ? left_->height() : 0, right_ ? right_->height() : 0)) {
    if (!left_ || !right_) throw std::invalid_argument("rope::Node: internal node needs two children");
}

std::size_t length(const NodePtr& n) noexcept { return n ? n->length() : 0; }
int height(const NodePtr& n) noexcept { return n ? n->height() : 0; }
std::size_t newlines(const NodePtr& n) noexcept { return n ? n->newlines() : 0; }

NodePtr build(TextView text, std::size_t B) {
    if (text.empty()) return nullptr;
    if (B == 0) throw std::invalid_argument("rope::build: leaf size must be positive");
    std::vector<Text> chunks;
    chunks.reserve(text.size() / B + 1);
    for (std::size_t i = 0; i < text.size(); i += B) chunks.emplace_back(text.substr(i, B));
    return build_range(chunks, 0, chunks.size());
}

NodePtr concat(const NodePtr& a, const NodePtr& b, std::size_t B) {
    if (!a) return b;
    if (!b) return a;
    if (a->is_leaf() && b->is_leaf()) {
        if (a->length() + b->length() <= B) return make_leaf(a->text() + b->text());
        return make_node(a, b);
    }
    const int ha = a->height(), hb = b->height();
    if (ha - hb <= 1 && hb - ha <= 1) return make_node(a, b);
    if (ha > hb) {  // descend a's right spine, rebalance on the way up
        return rebalance(make_node(a->left(), concat(a->right(), b, B)));
    }
    return rebalance(make_node(concat(a, b->left(), B), b->right()));
}

std::pair<NodePtr, NodePtr> split(const NodePtr& n, std::size_t i, std::size_t B) {
    if (!n) return {nullptr, nullptr};
    if (i == 0) return {nullptr, n};
    if (i >= n->length()) return {n, nullptr};
    if (n->is_leaf()) {
        return {make_leaf(n->text().substr(0, i)), make_leaf(n->text().substr(i))};
    }
    if (i < n->weight()) {
        auto [ll, lr] = split(n->left(), i, B);
        return {ll, concat(lr, n->right(), B)};
    }
    auto [rl, rr] = split(n->right(), i - n->weight(), B);
    return {concat(n->left(), rl, B), rr};
}

NodePtr insert(const NodePtr& n, std::size_t i, TextView text, std::size_t B) {
    if (text.empty()) return n;
    if (!n) {
        if (i != 0) throw std::out_of_range("rope::insert: index out of range");
        return build(text, B);
    }
    if (i > n->length()) throw std::out_of_range("rope::insert: index out of range");
    if (NodePtr fast = fast_insert(n, i, text, B)) return fast;
    auto [left, right] = split(n, i, B);
    return concat(concat(left, build(text, B), B), right, B);
}

NodePtr erase(const NodePtr& n, std::size_t i, std::size_t j, std::size_t B) {
    if (!n || i >= j) return n;
    if (j > n->length()) throw std::out_of_range("rope::erase: range out of bounds");
    auto [handled, fast] = fast_erase(n, i, j, B);
    if (handled) return fast;
    auto [left, rest] = split(n, i, B);
    auto [mid, right] = split(rest, j - i, B);
    (void)mid;
    return concat(left, right, B);
}

char16_t char_at(const NodePtr& n, std::size_t i) {
    if (!n || i >= n->length()) throw std::out_of_range("rope::char_at: index out of range");
    const Node* cur = n.get();
    while (!cur->is_leaf()) {
        if (i < cur->weight()) {
            cur = cur->left().get();
        } else {
            i -= cur->weight();
            cur = cur->right().get();
        }
    }
    return cur->text()[i];
}

Text substring(const NodePtr& n, std::size_t i, std::size_t j) {
    j = std::min(j, length(n));
    if (!n || i >= j) return {};
    Text out;
    out.reserve(j - i);
    collect(*n, i, j, out);
    return out;
}

Text to_string(const NodePtr& n) { return substring(n, 0, length(n)); }

std::size_t line_count(const NodePtr& n) noexcept { return newlines(n) + 1; }

std::size_t line_start(const NodePtr& n, std::size_t line) {
    if (line == 0 || !n) return 0;
    if (line > n->newlines()) return n->length();
    std::size_t k = line;  // we want the position just after the k-th newline
    std::size_t offset = 0;
    const Node* cur = n.get();
    while (!cur->is_leaf()) {
        const std::size_t left_nl = cur->left()->newlines();
        if (k <= left_nl) {
            cur = cur->left().get();
        } else {
            k -= left_nl;
            offset += cur->weight();
            cur = cur->right().get();
        }
    }
    const Text& t = cur->text();
    for (std::size_t p = 0; p < t.size(); ++p) {
        if (t[p] == u'\n' && --k == 0) return offset + p + 1;
    }
    return n->length();  // unreachable when the counts are consistent
}

std::size_t line_of(const NodePtr& n, std::size_t offset) {
    if (!n) return 0;
    offset = std::min(offset, n->length());
    std::size_t count = 0;
    const Node* cur = n.get();
    while (!cur->is_leaf()) {
        if (offset < cur->weight()) {
            cur = cur->left().get();
        } else {
            count += cur->left()->newlines();
            offset -= cur->weight();
            cur = cur->right().get();
        }
    }
    const Text& t = cur->text();
    return count + static_cast<std::size_t>(
                       std::count(t.begin(), t.begin() + static_cast<std::ptrdiff_t>(offset), u'\n'));
}

void for_each_leaf(const NodePtr& n, const std::function<void(const Node&)>& f) {
    if (!n) return;
    std::vector<const Node*> stack{n.get()};
    while (!stack.empty()) {
        const Node* cur = stack.back();
        stack.pop_back();
        if (cur->is_leaf()) {
            f(*cur);
        } else {
            stack.push_back(cur->right().get());
            stack.push_back(cur->left().get());
        }
    }
}

Stats stats(const NodePtr& n) {
    Stats s;
    if (!n) return s;
    s.height = n->height();
    s.length = n->length();
    std::vector<const Node*> stack{n.get()};
    while (!stack.empty()) {
        const Node* cur = stack.back();
        stack.pop_back();
        ++s.nodes;
        if (cur->is_leaf()) {
            ++s.leaves;
        } else {
            stack.push_back(cur->left().get());
            stack.push_back(cur->right().get());
        }
    }
    return s;
}

namespace {
std::string check_node(const Node& n, std::size_t B) {
    if (n.is_leaf()) {
        if (n.text().empty()) return "empty leaf";
        if (n.length() != n.text().size()) return "leaf length mismatch";
        if (n.length() > 2 * B) return "leaf longer than 2B";
        if (n.newlines() != count_newlines(n.text())) return "leaf newline count mismatch";
        if (n.height() != 1) return "leaf height != 1";
        return {};
    }
    if (!n.left() || !n.right()) return "internal node with a null child";
    if (std::string e = check_node(*n.left(), B); !e.empty()) return e;
    if (std::string e = check_node(*n.right(), B); !e.empty()) return e;
    if (n.weight() != n.left()->length()) return "weight mismatch";
    if (n.length() != n.left()->length() + n.right()->length()) return "length mismatch";
    if (n.newlines() != n.left()->newlines() + n.right()->newlines()) return "newline count mismatch";
    if (n.height() != 1 + std::max(n.left()->height(), n.right()->height())) return "height mismatch";
    const int bf = n.left()->height() - n.right()->height();
    if (bf > 1 || bf < -1) return "AVL balance violated";
    return {};
}
}  // namespace

std::string check_invariants(const NodePtr& n, std::size_t B) {
    return n ? check_node(*n, B) : std::string();
}

}  // namespace rope
