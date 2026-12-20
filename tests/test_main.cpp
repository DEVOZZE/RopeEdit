// Tests for the rope engine and the editor buffer. No framework needed:
//   build.bat test     (or run build/rope_tests.exe)
#include <algorithm>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

#include "editor/buffer.hpp"
#include "rope/diff.hpp"
#include "rope/rope.hpp"
#include "rope/versioning.hpp"

using rope::Text;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (!(cond)) {                                                                \
            ++g_failures;                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                             \
    } while (0)

struct FakeClock {
    double t = 0;
    double operator()() const { return t; }
};

Text random_text(std::mt19937& rng, std::size_t n) {
    static const char16_t alphabet[] = u"abcdefgh \n\t\u00e9xyz";
    std::uniform_int_distribution<std::size_t> pick(0, std::size(alphabet) - 2);
    Text t;
    for (std::size_t k = 0; k < n; ++k) t.push_back(alphabet[pick(rng)]);
    return t;
}

std::size_t oracle_line_start(const Text& s, std::size_t line) {
    std::size_t pos = 0;
    for (std::size_t k = 0; k < line; ++k) {
        pos = s.find(u'\n', pos);
        if (pos == Text::npos) return s.size();
        ++pos;
    }
    return pos;
}

// ------------------------------------------------------------------ rope
void test_node_is_immutable() {
    static_assert(!std::is_copy_assignable_v<rope::Node>);
    static_assert(std::is_same_v<rope::NodePtr, std::shared_ptr<const rope::Node>>);
    auto r = rope::build(u"hello", 4);
    CHECK(rope::to_string(r) == u"hello");
    CHECK(rope::check_invariants(r, 4).empty());
}

void test_basics_and_edges() {
    rope::NodePtr empty;
    CHECK(rope::length(empty) == 0);
    CHECK(rope::to_string(empty).empty());
    CHECK(rope::line_count(empty) == 1);
    auto r = rope::insert(empty, 0, u"abc");
    r = rope::insert(r, 3, u"def");
    r = rope::insert(r, 0, u">");
    CHECK(rope::to_string(r) == u">abcdef");
    r = rope::erase(r, 0, rope::length(r));
    CHECK(r == nullptr);
    bool threw = false;
    try {
        rope::insert(rope::build(u"x"), 5, u"y");
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(rope::substring(rope::build(u"hello"), 1, 99) == u"ello");
}

void test_random_against_oracle() {
    for (std::size_t B : {2u, 4u, 8u, 64u}) {
        for (unsigned seed = 0; seed < 8; ++seed) {
            std::mt19937 rng(seed * 7919 + static_cast<unsigned>(B));
            Text oracle = random_text(rng, 50);
            rope::VersionedDocument doc(oracle, B);
            std::vector<Text> versions{oracle};
            for (int step = 0; step < 400; ++step) {
                std::uniform_int_distribution<int> op(0, 9);
                const int o = op(rng);
                const std::size_t n = oracle.size();
                if (o < 5 || n == 0) {
                    std::uniform_int_distribution<std::size_t> pos(0, n);
                    const std::size_t i = pos(rng);
                    const Text s = random_text(rng, o == 0 ? 3 * B + 5 : 1 + rng() % 4);
                    doc.insert(i, s);
                    oracle.insert(i, s);
                } else if (o < 9) {
                    std::uniform_int_distribution<std::size_t> pos(0, n - 1);
                    const std::size_t i = pos(rng);
                    const std::size_t j = std::min(n, i + 1 + rng() % (o == 8 ? 4 * B : 3));
                    doc.erase(i, j);
                    oracle.erase(i, j - i);
                } else {
                    const std::size_t k = rng() % doc.version_count();
                    doc.checkout(k);
                    oracle = versions[k];
                    continue;
                }
                versions.resize(doc.current());
                versions.push_back(oracle);

                CHECK(rope::to_string(doc.root()) == oracle);
                const std::string inv = rope::check_invariants(doc.root(), B);
                if (!inv.empty()) std::fprintf(stderr, "invariant: %s\n", inv.c_str());
                CHECK(inv.empty());

                // Diff from the previous version must reproduce this one.
                const rope::Hunk h = doc.diff(doc.current() - 1, doc.current());
                CHECK(rope::apply(versions[doc.current() - 1], h) == oracle);

                // Line index against the oracle.
                const std::size_t lines = rope::line_count(doc.root());
                CHECK(lines == static_cast<std::size_t>(std::count(oracle.begin(), oracle.end(), u'\n')) + 1);
                const std::size_t L = rng() % (lines + 1);
                CHECK(rope::line_start(doc.root(), L) == oracle_line_start(oracle, L));
                const std::size_t off = rng() % (oracle.size() + 1);
                CHECK(rope::line_of(doc.root(), off) ==
                      static_cast<std::size_t>(std::count(oracle.begin(), oracle.begin() + off, u'\n')));
                if (!oracle.empty()) {
                    const std::size_t c = rng() % oracle.size();
                    CHECK(rope::char_at(doc.root(), c) == oracle[c]);
                }
            }
            // Persistence: every kept version is still intact.
            for (std::size_t k = 0; k < doc.version_count(); ++k) {
                CHECK(rope::to_string(doc.version(k)) == versions[k]);
            }
        }
    }
}

void test_diff_unrelated_and_identical() {
    std::mt19937 rng(42);
    for (int k = 0; k < 300; ++k) {
        const Text a = random_text(rng, rng() % 300), b = random_text(rng, rng() % 300);
        auto ra = rope::build(a, 8), rb = rope::build(b, 8);
        CHECK(rope::apply(a, rope::diff(ra, rb)) == b);
        CHECK(rope::diff(ra, ra).empty());
    }
}

void test_split_concat() {
    std::mt19937 rng(7);
    const Text s = random_text(rng, 5000);
    auto r = rope::build(s, 16);
    for (int k = 0; k < 200; ++k) {
        const std::size_t i = rng() % (s.size() + 1);
        auto [l, rr] = rope::split(r, i, 16);
        CHECK(rope::to_string(l) == s.substr(0, i));
        CHECK(rope::to_string(rr) == s.substr(i));
        auto joined = rope::concat(l, rr, 16);
        CHECK(rope::to_string(joined) == s);
        CHECK(rope::check_invariants(joined, 16).empty());
    }
}

// ------------------------------------------------------------------ buffer
void type_text(editor::EditorBuffer& b, FakeClock& c, std::size_t pos, const Text& s) {
    for (std::size_t k = 0; k < s.size(); ++k) {
        b.insert(pos + k, Text(1, s[k]));
        c.t += 0.1;
    }
}

void test_typing_groups() {
    FakeClock c;
    editor::EditorBuffer b(u"", 512, std::ref(c));
    type_text(b, c, 0, u"hello");
    CHECK(b.groups().size() == 1);
    auto h = b.undo();
    CHECK(h && b.text().empty() && rope::apply(u"hello", *h).empty());
    CHECK(!b.can_undo());
    h = b.redo();
    CHECK(h && b.text() == u"hello");

    c.t += 5;  // pause -> new group
    type_text(b, c, 5, u" world");
    CHECK(b.groups().size() == 2);
    b.undo();
    CHECK(b.text() == u"hello");
}

void test_backspace_run_and_replace() {
    FakeClock c;
    editor::EditorBuffer b(u"abcdef", 512, std::ref(c));
    for (std::size_t j = 6; j > 2; --j) {
        b.erase(j - 1, j);
        c.t += 0.1;
    }
    CHECK(b.text() == u"ab" && b.groups().size() == 1);
    b.undo();
    CHECK(b.text() == u"abcdef");

    editor::EditorBuffer r(u"hello world", 512, std::ref(c));
    r.erase(6, 11);
    c.t += 0.001;
    r.insert(6, u"rope");
    CHECK(r.groups().size() == 1 && r.groups()[0].kind == editor::EditKind::Replace);
    r.undo();
    CHECK(r.text() == u"hello world");
}

void test_edit_after_undo_drops_tail() {
    FakeClock c;
    editor::EditorBuffer b(u"", 512, std::ref(c));
    type_text(b, c, 0, u"one");
    c.t += 5;
    type_text(b, c, 3, u"two");
    b.undo();
    c.t += 5;
    type_text(b, c, 3, u"THREE");
    CHECK(b.text() == u"oneTHREE");
    CHECK(!b.can_redo());
    const auto hist = b.history();
    CHECK(hist.size() == 3);
    CHECK(hist.back().label == u"Typed \u201CTHREE\u201D");
}

void test_modified_by_content() {
    editor::EditorBuffer b(u"abc");
    CHECK(!b.is_modified());
    b.insert(3, u"d");
    CHECK(b.is_modified());
    b.erase(3, 4);  // new root, same text
    CHECK(!b.is_modified());
    b.insert(0, u"z");
    b.mark_saved();
    CHECK(!b.is_modified());
}

void test_surrogate_snapping() {
    editor::EditorBuffer b(u"\U0001F600");  // 😀 and 😁 share the high surrogate
    b.erase(0, 2);
    b.insert(0, u"\U0001F601");
    auto h = b.checkout(0);
    CHECK(h && h->start == 0 && h->removed == 2 && h->inserted == u"\U0001F600");
}

void test_buffer_random_history() {
    for (unsigned seed = 0; seed < 6; ++seed) {
        std::mt19937 rng(seed);
        FakeClock c;
        editor::EditorBuffer b(u"start", 8, std::ref(c));
        std::vector<Text> versions{b.text()};
        const Text pieces[] = {u"a", u"b", u" ", u"\n", u"\u00e9", u"\U0001F600", u"long text here"};
        for (int step = 0; step < 400; ++step) {
            const double gaps[] = {0.01, 0.2, 3.0};
            c.t += gaps[rng() % 3];
            const Text cur = b.text();
            const int o = static_cast<int>(rng() % 10);
            if (o < 4) {
                std::size_t pos = rng() % (cur.size() + 1);
                if (pos > 0 && pos < cur.size() && editor::is_low_surrogate(cur[pos])) --pos;
                b.insert(pos, pieces[rng() % std::size(pieces)]);
            } else if (o < 7 && !cur.empty()) {
                std::size_t i = rng() % cur.size();
                std::size_t j = std::min(cur.size(), i + 1 + rng() % 6);
                if (editor::is_low_surrogate(cur[i])) --i;
                if (j < cur.size() && editor::is_low_surrogate(cur[j])) ++j;
                b.erase(i, j);
            } else {
                std::optional<rope::Hunk> h;
                if (o == 7) h = b.undo();
                else if (o == 8) h = b.redo();
                else h = b.checkout(rng() % b.version_count());
                const Text after = b.text();
                CHECK(h ? rope::apply(cur, *h) == after : cur == after);
                if (h) {
                    for (std::size_t edge : {h->start, h->start + h->inserted.size()}) {
                        CHECK(!(edge > 0 && edge < after.size() && editor::is_low_surrogate(after[edge])));
                    }
                }
                continue;
            }
            versions.resize(b.version());
            versions.push_back(b.text());
        }
        for (std::size_t v = 0; v < b.version_count(); ++v) {
            b.checkout(v);
            CHECK(b.text() == versions[v]);
        }
    }
}

void test_buffer_lines() {
    editor::EditorBuffer b(u"one\ntwo\n\nfour");
    CHECK(b.line_count() == 4);
    CHECK(b.line_text(0) == u"one");
    CHECK(b.line_text(2).empty());
    CHECK(b.line_text(3) == u"four");
    CHECK(b.line_end(3) == b.length());
    CHECK(b.line_of(4) == 1 && b.line_of(3) == 0);
}

}  // namespace

int main() {
    test_node_is_immutable();
    test_basics_and_edges();
    test_random_against_oracle();
    test_diff_unrelated_and_identical();
    test_split_concat();
    test_typing_groups();
    test_backspace_run_and_replace();
    test_edit_after_undo_drops_tail();
    test_modified_by_content();
    test_surrogate_snapping();
    test_buffer_random_history();
    test_buffer_lines();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
