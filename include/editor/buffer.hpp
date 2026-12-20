// EditorBuffer: the editor's text model, built on the persistent rope.
//
// Every edit creates a new immutable rope version (O(log n + B)). Versions are
// filed into undo groups (a typed word, a run of backspaces, a paste, typing
// over a selection) so undo behaves like a normal editor. Undo, redo and
// checkout move the version pointer in O(1) and return the rope-diff hunk
// between the old and the new version, which the view uses to place the caret.
//
// Offsets are UTF-16 code units. Hunks returned to the view never start or end
// inside a surrogate pair.
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

#include "rope/diff.hpp"
#include "rope/rope.hpp"
#include "rope/versioning.hpp"

namespace editor {

using rope::Hunk;
using rope::Text;
using rope::TextView;

enum class EditKind { Type, Delete, Insert, Cut, Replace };

struct Group {
    std::size_t start;  // the group covers versions (start, next group's start]
    EditKind kind;
    std::size_t chars;
    Text preview;
};

struct HistoryEntry {
    std::size_t version;
    Text label;
};

inline bool is_high_surrogate(char16_t c) { return c >= 0xD800 && c <= 0xDBFF; }
inline bool is_low_surrogate(char16_t c) { return c >= 0xDC00 && c <= 0xDFFF; }

class EditorBuffer {
public:
    using Clock = std::function<double()>;  // seconds, monotonic

    explicit EditorBuffer(TextView text = {}, std::size_t B = rope::kDefaultLeafSize,
                          Clock clock = {});

    // Reading.
    const rope::NodePtr& root() const noexcept { return doc_.root(); }
    std::size_t version() const noexcept { return doc_.current(); }
    std::size_t version_count() const noexcept { return doc_.version_count(); }
    std::size_t length() const noexcept { return doc_.length(); }
    std::size_t leaf_size() const noexcept { return doc_.leaf_size(); }
    Text text() const { return rope::to_string(root()); }
    Text substring(std::size_t i, std::size_t j) const { return rope::substring(root(), i, j); }
    Text version_substring(std::size_t v, std::size_t i, std::size_t j) const;
    char16_t char_at(std::size_t i) const { return rope::char_at(root(), i); }
    rope::Stats stats() const { return rope::stats(root()); }

    // Lines (0-based). line_end is the offset of the line's '\n' (or the end).
    std::size_t line_count() const noexcept { return rope::line_count(root()); }
    std::size_t line_start(std::size_t line) const { return rope::line_start(root(), line); }
    std::size_t line_end(std::size_t line) const;
    std::size_t line_of(std::size_t offset) const { return rope::line_of(root(), offset); }
    Text line_text(std::size_t line) const { return substring(line_start(line), line_end(line)); }

    // Editing. Offsets are clamped to the document.
    void insert(std::size_t offset, TextView text);
    void erase(std::size_t i, std::size_t j);
    void break_group() noexcept { last_.reset(); }  // e.g. the caret moved

    // History.
    bool can_undo() const noexcept;
    bool can_redo() const noexcept { return version() + 1 < version_count(); }
    std::optional<Hunk> undo();
    std::optional<Hunk> redo();
    std::optional<Hunk> checkout(std::size_t version);
    Hunk diff_versions(std::size_t a, std::size_t b) const;
    std::vector<HistoryEntry> history() const;
    const std::vector<Group>& groups() const noexcept { return groups_; }

    // Saving: modified means "text differs from the last save" (checked with diff).
    void mark_saved() { saved_ = root(); }
    bool is_modified() const;

    double coalesce_seconds = 1.5;  // a typing pause this long starts a new group
    double replace_seconds = 0.05;  // erase + insert this close = one "replace"

private:
    struct LastEdit {
        EditKind kind;
        std::size_t cursor;   // caret offset right after the edit
        std::size_t version;  // version the edit produced
        double at;
    };

    void record(EditKind kind, std::size_t before, std::size_t start, std::size_t cursor,
                std::size_t count, TextView text, std::size_t erase_end);
    static Hunk snap(Hunk h, const rope::NodePtr& new_root);
    static Text label(const Group& g);

    rope::VersionedDocument doc_;
    Clock clock_;
    std::vector<Group> groups_;
    std::optional<LastEdit> last_;
    rope::NodePtr saved_;
};

}  // namespace editor
