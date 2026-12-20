// Linear version history over immutable rope roots.
//
// versions_[k] is the root of version k; cur_ is the version being shown.
// undo / redo / checkout only move cur_ (O(1)). Editing after an undo cuts off
// the redo tail. Unchanged subtrees are shared between versions, so each
// version costs O(log n + B) extra memory instead of a full copy.
#pragma once

#include <cstddef>
#include <stdexcept>
#include <vector>

#include "rope/diff.hpp"
#include "rope/rope.hpp"

namespace rope {

class VersionedDocument {
public:
    explicit VersionedDocument(TextView initial = {}, std::size_t B = kDefaultLeafSize)
        : B_(B), versions_{build(initial, B)} {}

    const NodePtr& root() const noexcept { return versions_[cur_]; }
    const NodePtr& version(std::size_t k) const { return versions_.at(k); }
    std::size_t current() const noexcept { return cur_; }
    std::size_t version_count() const noexcept { return versions_.size(); }
    std::size_t leaf_size() const noexcept { return B_; }
    std::size_t length() const noexcept { return rope::length(root()); }

    void insert(std::size_t i, TextView text) {
        if (text.empty()) return;
        if (i > length()) throw std::out_of_range("VersionedDocument::insert: index out of range");
        push(rope::insert(root(), i, text, B_));
    }

    void erase(std::size_t i, std::size_t j) {
        if (i > j || j > length()) throw std::out_of_range("VersionedDocument::erase: bad range");
        if (i == j) return;
        push(rope::erase(root(), i, j, B_));
    }

    bool undo() noexcept { return cur_ > 0 ? (--cur_, true) : false; }
    bool redo() noexcept { return cur_ + 1 < versions_.size() ? (++cur_, true) : false; }
    bool checkout(std::size_t k) noexcept { return k < versions_.size() ? (cur_ = k, true) : false; }

    Hunk diff(std::size_t a, std::size_t b) const { return rope::diff(version(a), version(b)); }

private:
    void push(NodePtr root) {
        versions_.resize(cur_ + 1);  // drop the redo tail
        versions_.push_back(std::move(root));
        ++cur_;
    }

    std::size_t B_;
    std::vector<NodePtr> versions_;
    std::size_t cur_ = 0;
};

}  // namespace rope
