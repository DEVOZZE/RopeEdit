#include "editor/buffer.hpp"

#include <algorithm>
#include <chrono>
#include <string>

namespace editor {

namespace {

constexpr std::size_t kPreviewChars = 24;

double steady_seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// Short, single-line preview of some text for the history list.
Text make_preview(TextView text) {
    Text out;
    for (char16_t c : text) {
        if (out.size() >= kPreviewChars + 2) break;
        if (c == u'\r') continue;
        out.push_back(c == u'\n' ? u'\u23CE' : c == u'\t' ? u'\u21E5' : c);
    }
    if (out.size() > kPreviewChars) {
        std::size_t cut = kPreviewChars - 1;
        if (is_low_surrogate(out[cut]) && cut > 0) --cut;  // keep pairs whole
        out.resize(cut);
        out.push_back(u'\u2026');
    }
    return out;
}

Text number(std::size_t n) {
    const std::string s = std::to_string(n);
    return Text(s.begin(), s.end());
}

bool is_single_char(TextView t) {
    return t.size() == 1 || (t.size() == 2 && is_high_surrogate(t[0]) && is_low_surrogate(t[1]));
}

}  // namespace

EditorBuffer::EditorBuffer(TextView text, std::size_t B, Clock clock)
    : doc_(text, B), clock_(clock ? std::move(clock) : Clock(steady_seconds)), saved_(doc_.root()) {}

Text EditorBuffer::version_substring(std::size_t v, std::size_t i, std::size_t j) const {
    return rope::substring(doc_.version(v), i, j);
}

std::size_t EditorBuffer::line_end(std::size_t line) const {
    if (line + 1 >= line_count()) return length();
    return line_start(line + 1) - 1;
}

void EditorBuffer::insert(std::size_t offset, TextView text) {
    if (text.empty()) return;
    offset = std::min(offset, length());
    const EditKind kind = (is_single_char(text) && text != u"\n") ? EditKind::Type : EditKind::Insert;
    const std::size_t before = version();
    doc_.insert(offset, text);
    record(kind, before, offset, offset + text.size(), text.size(), text, 0);
}

void EditorBuffer::erase(std::size_t i, std::size_t j) {
    const std::size_t n = length();
    i = std::min(i, n);
    j = std::min(j, n);
    if (i >= j) return;
    const Text removed = substring(i, std::min(j, i + kPreviewChars + 1));
    const bool single = j - i == 1 || (j - i == 2 && is_single_char(TextView(removed).substr(0, 2)));
    const EditKind kind = single ? EditKind::Delete : EditKind::Cut;
    const std::size_t before = version();
    doc_.erase(i, j);
    record(kind, before, i, i, j - i, removed, j);
}

void EditorBuffer::record(EditKind kind, std::size_t before, std::size_t start,
                          std::size_t cursor, std::size_t count, TextView text,
                          std::size_t erase_end) {
    const double now = clock_();
    // An edit after an undo cut off the redo tail; drop the groups that lived there.
    while (!groups_.empty() && groups_.back().start >= before) groups_.pop_back();

    if (last_ && !groups_.empty() && last_->version == before &&
        now - last_->at <= coalesce_seconds) {
        Group& g = groups_.back();
        if (kind == EditKind::Type && last_->kind == EditKind::Type && start == last_->cursor) {
            g.chars += count;
            Text joined = g.preview;
            joined.append(text);
            g.preview = make_preview(joined);
            last_ = LastEdit{EditKind::Type, cursor, version(), now};
            return;
        }
        if (kind == EditKind::Delete && last_->kind == EditKind::Delete &&
            (erase_end == last_->cursor || start == last_->cursor)) {
            g.chars += count;  // a run of Backspace or Delete
            last_ = LastEdit{EditKind::Delete, cursor, version(), now};
            return;
        }
        if ((kind == EditKind::Type || kind == EditKind::Insert) && last_->kind == EditKind::Cut &&
            start == last_->cursor && now - last_->at <= replace_seconds) {
            g.kind = EditKind::Replace;  // typing or pasting over a selection
            g.chars = count;
            g.preview = make_preview(text);
            last_ = LastEdit{kind, cursor, version(), now};
            return;
        }
    }
    groups_.push_back(Group{before, kind, count, kind == EditKind::Delete ? Text() : make_preview(text)});
    last_ = LastEdit{kind, cursor, version(), now};
}

bool EditorBuffer::can_undo() const noexcept {
    return !groups_.empty() && groups_.front().start < version();
}

std::optional<Hunk> EditorBuffer::undo() {
    // Target: the last group start strictly before the current version.
    std::optional<std::size_t> target;
    for (const Group& g : groups_) {
        if (g.start < version()) target = g.start;
        else break;
    }
    if (!target) return std::nullopt;
    return checkout(*target);
}

std::optional<Hunk> EditorBuffer::redo() {
    if (!can_redo()) return std::nullopt;
    std::size_t target = version_count() - 1;
    for (const Group& g : groups_) {
        if (g.start > version()) {
            target = g.start;
            break;
        }
    }
    return checkout(target);
}

std::optional<Hunk> EditorBuffer::checkout(std::size_t v) {
    if (v >= version_count() || v == version()) return std::nullopt;
    const rope::NodePtr old_root = root();
    doc_.checkout(v);
    last_.reset();
    return snap(rope::diff(old_root, root()), root());
}

Hunk EditorBuffer::diff_versions(std::size_t a, std::size_t b) const {
    return snap(doc_.diff(a, b), doc_.version(b));
}

// Widens a hunk so that it never begins or ends inside a surrogate pair.
Hunk EditorBuffer::snap(Hunk h, const rope::NodePtr& new_root) {
    std::size_t ins = h.inserted.size();
    bool changed = false;
    if (h.start > 0 && is_high_surrogate(rope::char_at(new_root, h.start - 1))) {
        --h.start;
        ++h.removed;
        ++ins;
        changed = true;
    }
    const std::size_t end = h.start + ins;
    if (end < rope::length(new_root) && is_low_surrogate(rope::char_at(new_root, end))) {
        ++h.removed;
        ++ins;
        changed = true;
    }
    if (changed) h.inserted = rope::substring(new_root, h.start, h.start + ins);
    return h;
}

std::vector<HistoryEntry> EditorBuffer::history() const {
    std::vector<HistoryEntry> out;
    out.reserve(groups_.size() + 1);
    out.push_back({0, u"Opened"});
    const std::size_t last = version_count() - 1;
    for (std::size_t k = 0; k < groups_.size(); ++k) {
        const std::size_t end = k + 1 < groups_.size() ? groups_[k + 1].start : last;
        if (end > groups_[k].start) out.push_back({end, label(groups_[k])});
    }
    return out;
}

Text EditorBuffer::label(const Group& g) {
    const Text n = number(g.chars);
    const Text s = g.chars == 1 ? u"" : u"s";
    switch (g.kind) {
        case EditKind::Type: return u"Typed \u201C" + g.preview + u"\u201D";
        case EditKind::Delete: return u"Deleted " + n + u" char" + s;
        case EditKind::Cut: return u"Removed " + n + u" chars \u201C" + g.preview + u"\u201D";
        case EditKind::Replace: return u"Replaced with \u201C" + g.preview + u"\u201D";
        case EditKind::Insert: break;
    }
    return u"Inserted " + n + u" char" + s + u" \u201C" + g.preview + u"\u201D";
}

bool EditorBuffer::is_modified() const {
    const rope::NodePtr& a = saved_;
    const rope::NodePtr& b = root();
    if (a == b) return false;
    if (rope::length(a) != rope::length(b)) return true;
    return !rope::diff(a, b).empty();
}

}  // namespace editor
