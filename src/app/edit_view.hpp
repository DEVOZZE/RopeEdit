// EditView: a custom-drawn Win32 text control whose only storage is the rope.
//
// There is no hidden copy of the text: every paint reads just the visible
// lines from the current rope version (line_start / substring are O(log n)),
// and every keystroke is an EditorBuffer edit that creates a new version.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "editor/buffer.hpp"

class EditView {
public:
    static bool Register(HINSTANCE inst);
    static EditView* Create(HWND parent, int id, HINSTANCE inst);

    HWND hwnd() const { return hwnd_; }
    editor::EditorBuffer& buffer() { return *buf_; }
    void SetBuffer(std::unique_ptr<editor::EditorBuffer> buf);

    void Undo();
    void Redo();
    void Checkout(std::size_t version);
    void Cut();
    void Copy();
    void Paste();
    void SelectAll();
    bool FindNext(const editor::Text& term, bool match_case, bool forward);
    void GoToLine(std::size_t line1);  // 1-based
    void SetDpi(UINT dpi);

    std::size_t caret() const { return caret_; }
    std::pair<std::size_t, std::size_t> selection() const;

    std::function<void()> on_change;  // text, caret or version changed

private:
    static LRESULT CALLBACK StaticProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Proc(UINT msg, WPARAM wp, LPARAM lp);

    void Paint();
    void OnKeyDown(WPARAM vk);
    void OnChar(wchar_t ch);
    void OnMouse(UINT msg, int x, int y, WPARAM keys);

    // Editing.
    void ReplaceSelection(const editor::Text& text);
    void EraseRange(std::size_t i, std::size_t j);
    void ApplyHunk(const std::optional<editor::Hunk>& h);

    // Caret movement.
    void MoveTo(std::size_t pos, bool extend, bool keep_desired_x = false);
    void MoveVertical(long delta_lines, bool extend);
    std::size_t NextPos(std::size_t pos) const;
    std::size_t PrevPos(std::size_t pos) const;
    std::size_t WordRight(std::size_t pos) const;
    std::size_t WordLeft(std::size_t pos) const;

    // Geometry.
    int Advance(HDC dc, const wchar_t* s, std::size_t n, int x) const;  // tab-aware width
    int ColumnX(std::size_t line, std::size_t col);
    std::size_t ColumnAtX(std::size_t line, int x);
    std::size_t HitTest(int x, int y);
    int TextLeft() const { return gutter_ + pad_ - xscroll_; }
    int VisibleLines() const;
    void UpdateGutterWidth();
    void UpdateScrollBars();
    void EnsureCaretVisible();
    void UpdateCaret();
    void ScrollTo(long long top, int x);
    void Changed();

    HWND hwnd_ = nullptr;
    std::unique_ptr<editor::EditorBuffer> buf_;
    HFONT font_ = nullptr;
    UINT dpi_ = 96;
    int line_h_ = 16, char_w_ = 8, tab_w_ = 32, gutter_ = 40, pad_ = 6;
    std::size_t top_ = 0;  // first visible line
    int xscroll_ = 0;
    int max_width_ = 0;
    std::size_t caret_ = 0, anchor_ = 0;
    int desired_x_ = -1;
    bool dragging_ = false;
    bool focused_ = false;
    wchar_t pending_high_ = 0;
    int wheel_accum_ = 0;
};
