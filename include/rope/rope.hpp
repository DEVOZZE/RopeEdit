// Persistent Rope: an immutable, structurally shared, AVL-balanced rope.
//
// C++ port of the Persistent Rope Text Engine
// (https://github.com/DEVOZZE/Persistent_Rope_Text_Engine), extended with a
// per-node newline count so that line <-> offset lookups are O(log n).
//
// Text is stored as UTF-16 code units (char16_t), the native unit of Win32.
// Every operation returns a new root and never modifies an existing node, so
// any number of versions can share unchanged subtrees.
//
// Complexity (n = length, B = leaf size, m = length of text involved):
//   build O(n) | char_at O(log n) | concat O(log n) | split O(log n + B)
//   insert / erase O(log n + B + m) | substring O(log n + m)
//   line_start / line_of O(log n + B)
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace rope {

using Text = std::u16string;
using TextView = std::u16string_view;

inline constexpr std::size_t kDefaultLeafSize = 512;

class Node;
using NodePtr = std::shared_ptr<const Node>;

// An immutable rope node: a leaf (holds text) or an internal node (two children).
// All members are const and set once in the constructor.
class Node {
public:
    explicit Node(Text text);           // leaf; text must be non-empty
    Node(NodePtr left, NodePtr right);  // internal; both children non-null

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    bool is_leaf() const noexcept { return left_ == nullptr; }
    const Text& text() const noexcept { return text_; }
    const NodePtr& left() const noexcept { return left_; }
    const NodePtr& right() const noexcept { return right_; }
    std::size_t weight() const noexcept { return weight_; }      // length of left subtree
    std::size_t length() const noexcept { return length_; }
    std::size_t newlines() const noexcept { return newlines_; }  // count of u'\n'
    int height() const noexcept { return height_; }

private:
    const Text text_;
    const NodePtr left_;
    const NodePtr right_;
    const std::size_t weight_;
    const std::size_t length_;
    const std::size_t newlines_;
    const int height_;
};

std::size_t length(const NodePtr& n) noexcept;
int height(const NodePtr& n) noexcept;
std::size_t newlines(const NodePtr& n) noexcept;

NodePtr build(TextView text, std::size_t B = kDefaultLeafSize);
NodePtr concat(const NodePtr& a, const NodePtr& b, std::size_t B = kDefaultLeafSize);
std::pair<NodePtr, NodePtr> split(const NodePtr& n, std::size_t i,
                                  std::size_t B = kDefaultLeafSize);
NodePtr insert(const NodePtr& n, std::size_t i, TextView text,
               std::size_t B = kDefaultLeafSize);
NodePtr erase(const NodePtr& n, std::size_t i, std::size_t j,
              std::size_t B = kDefaultLeafSize);

char16_t char_at(const NodePtr& n, std::size_t i);
Text substring(const NodePtr& n, std::size_t i, std::size_t j);
Text to_string(const NodePtr& n);

// Lines are 0-based and separated by u'\n'; a document has newlines() + 1 lines.
std::size_t line_count(const NodePtr& n) noexcept;
std::size_t line_start(const NodePtr& n, std::size_t line);  // clamped to length
std::size_t line_of(const NodePtr& n, std::size_t offset);   // newlines in [0, offset)

// Calls f(leaf) for every leaf from left to right.
void for_each_leaf(const NodePtr& n, const std::function<void(const Node&)>& f);

struct Stats {
    std::size_t nodes = 0;
    std::size_t leaves = 0;
    int height = 0;
    std::size_t length = 0;
};
Stats stats(const NodePtr& n);

// Checks weight/length/newline/height bookkeeping, AVL balance and leaf sizes.
// Returns an empty string when every invariant holds, else a description.
std::string check_invariants(const NodePtr& n, std::size_t B = kDefaultLeafSize);

}  // namespace rope
