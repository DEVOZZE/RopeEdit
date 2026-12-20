#include "edit_view.hpp"

#include <algorithm>
#include <climits>
#include <cstring>
#include <vector>

using editor::Text;

static_assert(sizeof(wchar_t) == sizeof(char16_t), "Win32 build expects 16-bit wchar_t");

namespace {

constexpr wchar_t kClassName[] = L"RopeEditView";

const wchar_t* W(const Text& t) { return reinterpret_cast<const wchar_t*>(t.c_str()); }

Text FromW(const wchar_t* s, std::size_t n) {
    return Text(reinterpret_cast<const char16_t*>(s), n);
}

// Normalizes CRLF and lone CR to LF (the rope always stores LF).
Text NormalizeNewlines(const Text& in) {
    Text out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == u'\r') {
            out.push_back(u'\n');
            if (i + 1 < in.size() && in[i + 1] == u'\n') ++i;
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

int CharClass(char16_t c) {
    if (c == u' ' || c == u'\t') return 0;
    if (c == u'\n') return 3;
    if (c == u'_' || c >= 0x80 || IsCharAlphaNumericW(static_cast<wchar_t>(c))) return 1;
    return 2;
}

const COLORREF kBg = RGB(255, 255, 255);
const COLORREF kText = RGB(31, 35, 40);
const COLORREF kGutterBg = RGB(243, 244, 246);
const COLORREF kGutterText = RGB(138, 143, 152);
const COLORREF kCurrentLine = RGB(246, 248, 252);
const COLORREF kSelBg = RGB(37, 99, 235);
const COLORREF kSelText = RGB(255, 255, 255);
const COLORREF kSelBgInactive = RGB(199, 210, 254);

void FillSolid(HDC dc, int l, int t, int r, int b, COLORREF c) {
    RECT rc{l, t, r, b};
    SetBkColor(dc, c);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rc, nullptr, 0, nullptr);
}

}  // namespace

// ---------------------------------------------------------------- creation
bool EditView::Register(HINSTANCE inst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = StaticProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_IBEAM);
    wc.lpszClassName = kClassName;
    return RegisterClassExW(&wc) != 0;
}

EditView* EditView::Create(HWND parent, int id, HINSTANCE inst) {
    auto* view = new EditView();
    view->buf_ = std::make_unique<editor::EditorBuffer>();
    HWND h = CreateWindowExW(0, kClassName, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL,
                             0, 0, 100, 100, parent,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, view);
    if (!h) {
        delete view;
        return nullptr;
    }
    return view;
}

LRESULT CALLBACK EditView::StaticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    EditView* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<EditView*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<EditView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Proc(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

void EditView::SetBuffer(std::unique_ptr<editor::EditorBuffer> buf) {
    buf_ = std::move(buf);
    caret_ = anchor_ = 0;
    top_ = 0;
    xscroll_ = 0;
    max_width_ = 0;
    desired_x_ = -1;
    Changed();
}

void EditView::SetDpi(UINT dpi) {
    dpi_ = dpi ? dpi : 96;
    if (font_) DeleteObject(font_);
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(11, static_cast<int>(dpi_), 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(lf.lfFaceName, L"Consolas");
    font_ = CreateFontIndirectW(&lf);

    HDC dc = GetDC(hwnd_);
    HGDIOBJ old = SelectObject(dc, font_);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(hwnd_, dc);
    line_h_ = tm.tmHeight + tm.tmExternalLeading + MulDiv(3, static_cast<int>(dpi_), 96);
    char_w_ = std::max<int>(1, tm.tmAveCharWidth);
    tab_w_ = 4 * char_w_;
    pad_ = MulDiv(6, static_cast<int>(dpi_), 96);
    max_width_ = 0;
    if (focused_) {
        DestroyCaret();
        CreateCaret(hwnd_, nullptr, std::max(2, static_cast<int>(dpi_) / 48), line_h_);
        ShowCaret(hwnd_);
    }
    Changed();
}

// ---------------------------------------------------------------- geometry
int EditView::Advance(HDC dc, const wchar_t* s, std::size_t n, int x) const {
    std::size_t i = 0;
    while (i < n) {
        if (s[i] == L'\t') {
            x = (x / tab_w_ + 1) * tab_w_;
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < n && s[j] != L'\t') ++j;
        SIZE sz{};
        GetTextExtentPoint32W(dc, s + i, static_cast<int>(j - i), &sz);
        x += sz.cx;
        i = j;
    }
    return x;
}

int EditView::ColumnX(std::size_t line, std::size_t col) {
    const Text t = buf_->line_text(line);
    col = std::min(col, t.size());
    HDC dc = GetDC(hwnd_);
    HGDIOBJ old = SelectObject(dc, font_);
    const int x = Advance(dc, W(t), col, 0);
    SelectObject(dc, old);
    ReleaseDC(hwnd_, dc);
    return x;
}

std::size_t EditView::ColumnAtX(std::size_t line, int x) {
    const Text t = buf_->line_text(line);
    if (x <= 0 || t.empty()) return 0;
    HDC dc = GetDC(hwnd_);
    HGDIOBJ old = SelectObject(dc, font_);
    const wchar_t* s = W(t);
    const std::size_t n = t.size();
    std::size_t result = n;
    std::vector<int> dx;
    int cx = 0;
    bool found = false;
    for (std::size_t i = 0; i < n && !found;) {
        if (s[i] == L'\t') {
            const int next = (cx / tab_w_ + 1) * tab_w_;
            if (x < (cx + next) / 2) { result = i; found = true; }
            else if (x < next) { result = i + 1; found = true; }
            cx = next;
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < n && s[j] != L'\t') ++j;
        const int len = static_cast<int>(j - i);
        dx.assign(static_cast<std::size_t>(len), 0);
        SIZE sz{};
        GetTextExtentExPointW(dc, s + i, len, 0, nullptr, dx.data(), &sz);
        int prev = 0;
        for (int k = 0; k < len; ++k) {
            if (x < cx + (prev + dx[static_cast<std::size_t>(k)]) / 2) {
                result = i + static_cast<std::size_t>(k);
                found = true;
                break;
            }
            prev = dx[static_cast<std::size_t>(k)];
        }
        cx += sz.cx;
        i = j;
    }
    SelectObject(dc, old);
    ReleaseDC(hwnd_, dc);
    if (result > 0 && result < n && editor::is_low_surrogate(t[result])) --result;
    return result;
}

std::size_t EditView::HitTest(int x, int y) {
    const long long k = y >= 0 ? y / line_h_ : -((-static_cast<long long>(y) + line_h_ - 1) / line_h_);
    const long long last = static_cast<long long>(buf_->line_count()) - 1;
    const long long L = std::clamp(static_cast<long long>(top_) + k, 0LL, last);
    const std::size_t line = static_cast<std::size_t>(L);
    return buf_->line_start(line) + ColumnAtX(line, x - TextLeft());
}

int EditView::VisibleLines() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    return std::max(1, static_cast<int>(rc.bottom) / line_h_);
}

void EditView::UpdateGutterWidth() {
    std::size_t lines = buf_->line_count();
    int digits = 1;
    while (lines >= 10) {
        lines /= 10;
        ++digits;
    }
    gutter_ = (std::max(digits, 3) + 2) * char_w_;
}

void EditView::UpdateScrollBars() {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const std::size_t lines = buf_->line_count();
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = static_cast<int>(std::min<std::size_t>(lines - 1, INT_MAX));
    si.nPage = static_cast<UINT>(VisibleLines());
    si.nPos = static_cast<int>(std::min<std::size_t>(top_, INT_MAX));
    SetScrollInfo(hwnd_, SB_VERT, &si, TRUE);

    const int area = std::max(1, static_cast<int>(rc.right) - gutter_ - pad_);
    si.nMax = max_width_ + 4 * char_w_;
    si.nPage = static_cast<UINT>(area);
    si.nPos = xscroll_;
    SetScrollInfo(hwnd_, SB_HORZ, &si, TRUE);
}

void EditView::ScrollTo(long long top, int x) {
    const long long lines = static_cast<long long>(buf_->line_count());
    const long long max_top = std::max(0LL, lines - VisibleLines());
    top = std::clamp(top, 0LL, max_top);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int area = std::max(1, static_cast<int>(rc.right) - gutter_ - pad_);
    x = std::clamp(x, 0, std::max(0, max_width_ + 4 * char_w_ - area));
    if (static_cast<std::size_t>(top) != top_ || x != xscroll_) {
        top_ = static_cast<std::size_t>(top);
        xscroll_ = x;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    UpdateScrollBars();
    UpdateCaret();
}

void EditView::EnsureCaretVisible() {
    const std::size_t line = buf_->line_of(caret_);
    const long long page = VisibleLines();
    long long top = static_cast<long long>(top_);
    if (static_cast<long long>(line) < top) top = static_cast<long long>(line);
    else if (static_cast<long long>(line) >= top + page) top = static_cast<long long>(line) - page + 1;

    const int cx = ColumnX(line, caret_ - buf_->line_start(line));
    max_width_ = std::max(max_width_, cx + char_w_);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int area = std::max(1, static_cast<int>(rc.right) - gutter_ - pad_);
    int x = xscroll_;
    if (cx < x) x = std::max(0, cx - area / 4);
    else if (cx > x + area - char_w_) x = cx - area + area / 4;
    ScrollTo(top, x);
}

void EditView::UpdateCaret() {
    if (!focused_) return;
    const std::size_t line = buf_->line_of(caret_);
    const long long row = static_cast<long long>(line) - static_cast<long long>(top_);
    if (row < 0 || row > VisibleLines()) {
        SetCaretPos(-10000, -10000);
        return;
    }
    const int x = TextLeft() + ColumnX(line, caret_ - buf_->line_start(line));
    SetCaretPos(x < gutter_ ? -10000 : x, static_cast<int>(row) * line_h_);
}

void EditView::Changed() {
    UpdateGutterWidth();
    UpdateScrollBars();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateCaret();
    if (on_change) on_change();
}

// ---------------------------------------------------------------- painting
void EditView::Paint() {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd_, &ps);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int w = std::max(1, static_cast<int>(rc.right));
    const int h = std::max(1, static_cast<int>(rc.bottom));
    HDC dc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old_bmp = SelectObject(dc, bmp);
    HGDIOBJ old_font = SelectObject(dc, font_);
    FillSolid(dc, 0, 0, w, h, kBg);
    SetBkMode(dc, TRANSPARENT);

    const auto [s0, s1] = selection();
    const bool has_sel = s0 < s1;
    const std::size_t lines = buf_->line_count();
    const std::size_t caret_line = buf_->line_of(caret_);
    const int origin = TextLeft();
    const int text_y = MulDiv(1, static_cast<int>(dpi_), 96);
    const int rows = VisibleLines() + 1;

    // Draws s[0..n) starting at x (relative to origin); returns the end x.
    auto draw_run = [&](const wchar_t* s, std::size_t n, int x, int y) {
        std::size_t i = 0;
        while (i < n) {
            if (s[i] == L'\t') {
                x = (x / tab_w_ + 1) * tab_w_;
                ++i;
                continue;
            }
            std::size_t j = i;
            while (j < n && s[j] != L'\t') ++j;
            SIZE sz{};
            GetTextExtentPoint32W(dc, s + i, static_cast<int>(j - i), &sz);
            if (origin + x < w && origin + x + sz.cx > gutter_) {
                ExtTextOutW(dc, origin + x, y + text_y, 0, nullptr, s + i, static_cast<UINT>(j - i), nullptr);
            }
            x += sz.cx;
            i = j;
        }
        return x;
    };

    for (int k = 0; k < rows && top_ + static_cast<std::size_t>(k) < lines; ++k) {
        const std::size_t L = top_ + static_cast<std::size_t>(k);
        const int y = k * line_h_;
        const std::size_t ls = buf_->line_start(L), le = buf_->line_end(L);
        const Text t = buf_->substring(ls, le);
        const wchar_t* s = W(t);
        if (!has_sel && L == caret_line) FillSolid(dc, gutter_, y, w, y + line_h_, kCurrentLine);
        SetBkMode(dc, TRANSPARENT);

        const std::size_t a = has_sel ? std::clamp(s0, ls, le) - ls : 0;
        const std::size_t b = has_sel ? std::clamp(s1, ls, le) - ls : 0;
        SetTextColor(dc, kText);
        int x = draw_run(s, a, 0, y);
        if (b > a) {
            const int xb = Advance(dc, s + a, b - a, x);
            FillSolid(dc, origin + x, y, origin + xb, y + line_h_, focused_ ? kSelBg : kSelBgInactive);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, focused_ ? kSelText : kText);
            draw_run(s + a, b - a, x, y);
            SetTextColor(dc, kText);
            x = xb;
        }
        const int xe = draw_run(s + b, t.size() - b, x, y);
        if (has_sel && s0 <= le && s1 > le) {  // the line break itself is selected
            FillSolid(dc, origin + xe, y, origin + xe + char_w_ / 2 + 1, y + line_h_,
                      focused_ ? kSelBg : kSelBgInactive);
            SetBkMode(dc, TRANSPARENT);
        }
        max_width_ = std::max(max_width_, xe);
    }

    // Gutter with line numbers, drawn last so scrolled text slides under it.
    FillSolid(dc, 0, 0, gutter_, h, kGutterBg);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, kGutterText);
    for (int k = 0; k < rows && top_ + static_cast<std::size_t>(k) < lines; ++k) {
        const std::wstring num = std::to_wstring(top_ + static_cast<std::size_t>(k) + 1);
        RECT r{0, k * line_h_ + text_y, gutter_ - char_w_, (k + 1) * line_h_};
        DrawTextW(dc, num.c_str(), static_cast<int>(num.size()), &r, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);
    }

    BitBlt(hdc, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_font);
    SelectObject(dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd_, &ps);
}

// ---------------------------------------------------------------- editing
std::pair<std::size_t, std::size_t> EditView::selection() const {
    return {std::min(caret_, anchor_), std::max(caret_, anchor_)};
}

void EditView::ReplaceSelection(const Text& text) {
    const auto [s0, s1] = selection();
    if (s0 < s1) buf_->erase(s0, s1);
    if (!text.empty()) buf_->insert(s0, text);
    caret_ = anchor_ = std::min(s0 + text.size(), buf_->length());
    desired_x_ = -1;
    EnsureCaretVisible();
    Changed();
}

void EditView::EraseRange(std::size_t i, std::size_t j) {
    if (i >= j) return;
    buf_->erase(i, j);
    caret_ = anchor_ = i;
    desired_x_ = -1;
    EnsureCaretVisible();
    Changed();
}

void EditView::ApplyHunk(const std::optional<editor::Hunk>& h) {
    if (!h) return;
    caret_ = anchor_ = std::min(h->start + h->inserted.size(), buf_->length());
    desired_x_ = -1;
    EnsureCaretVisible();
    Changed();
}

void EditView::Undo() { ApplyHunk(buf_->undo()); }
void EditView::Redo() { ApplyHunk(buf_->redo()); }
void EditView::Checkout(std::size_t version) { ApplyHunk(buf_->checkout(version)); }

void EditView::SelectAll() {
    anchor_ = 0;
    caret_ = buf_->length();
    buf_->break_group();
    Changed();
}

void EditView::Copy() {
    const auto [s0, s1] = selection();
    if (s0 == s1) return;
    Text t;
    for (char16_t c : buf_->substring(s0, s1)) {
        if (c == u'\n') t.push_back(u'\r');
        t.push_back(c);
    }
    if (!OpenClipboard(hwnd_)) return;
    EmptyClipboard();
    const SIZE_T bytes = (t.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* p = GlobalLock(mem)) {
            std::memcpy(p, W(t), bytes);
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

void EditView::Cut() {
    const auto [s0, s1] = selection();
    if (s0 == s1) return;
    Copy();
    EraseRange(s0, s1);
}

void EditView::Paste() {
    if (!OpenClipboard(hwnd_)) return;
    Text t;
    if (HANDLE mem = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* p = static_cast<const wchar_t*>(GlobalLock(mem))) {
            t = FromW(p, wcslen(p));
            GlobalUnlock(mem);
        }
    }
    CloseClipboard();
    if (!t.empty()) ReplaceSelection(NormalizeNewlines(t));
}

bool EditView::FindNext(const Text& term, bool match_case, bool forward) {
    if (term.empty()) return false;
    Text doc = buf_->text();
    Text needle = term;
    if (!match_case) {
        if (!doc.empty()) CharLowerBuffW(reinterpret_cast<wchar_t*>(doc.data()), static_cast<DWORD>(doc.size()));
        CharLowerBuffW(reinterpret_cast<wchar_t*>(needle.data()), static_cast<DWORD>(needle.size()));
    }
    const auto [s0, s1] = selection();
    std::size_t idx;
    if (forward) {
        idx = doc.find(needle, s1);
        if (idx == Text::npos) idx = doc.find(needle);
    } else {
        idx = s0 > 0 ? doc.rfind(needle, s0 - 1) : Text::npos;
        if (idx == Text::npos) idx = doc.rfind(needle);
    }
    if (idx == Text::npos) return false;
    anchor_ = idx;
    MoveTo(idx + needle.size(), true);
    return true;
}

void EditView::GoToLine(std::size_t line1) {
    const std::size_t L = std::min(line1 ? line1 - 1 : 0, buf_->line_count() - 1);
    MoveTo(buf_->line_start(L), false);
    ScrollTo(static_cast<long long>(L) - VisibleLines() / 3, xscroll_);
}

// ---------------------------------------------------------------- caret movement
std::size_t EditView::NextPos(std::size_t pos) const {
    const std::size_t n = buf_->length();
    if (pos >= n) return n;
    if (pos + 1 < n && editor::is_high_surrogate(buf_->char_at(pos)) &&
        editor::is_low_surrogate(buf_->char_at(pos + 1))) {
        return pos + 2;
    }
    return pos + 1;
}

std::size_t EditView::PrevPos(std::size_t pos) const {
    if (pos == 0) return 0;
    if (pos >= 2 && editor::is_low_surrogate(buf_->char_at(pos - 1)) &&
        editor::is_high_surrogate(buf_->char_at(pos - 2))) {
        return pos - 2;
    }
    return pos - 1;
}

std::size_t EditView::WordRight(std::size_t pos) const {
    const std::size_t n = buf_->length();
    if (pos >= n) return n;
    const int c = CharClass(buf_->char_at(pos));
    if (c == 3) return pos + 1;
    while (pos < n && CharClass(buf_->char_at(pos)) == c) ++pos;
    while (pos < n && CharClass(buf_->char_at(pos)) == 0) ++pos;
    return pos;
}

std::size_t EditView::WordLeft(std::size_t pos) const {
    while (pos > 0 && CharClass(buf_->char_at(pos - 1)) == 0) --pos;
    if (pos == 0) return 0;
    const int c = CharClass(buf_->char_at(pos - 1));
    if (c == 3) return pos - 1;
    while (pos > 0 && CharClass(buf_->char_at(pos - 1)) == c) --pos;
    return pos;
}

void EditView::MoveTo(std::size_t pos, bool extend, bool keep_desired_x) {
    caret_ = std::min(pos, buf_->length());
    if (!extend) anchor_ = caret_;
    if (!keep_desired_x) desired_x_ = -1;
    buf_->break_group();
    EnsureCaretVisible();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateCaret();
    if (on_change) on_change();
}

void EditView::MoveVertical(long delta, bool extend) {
    const std::size_t line = buf_->line_of(caret_);
    if (desired_x_ < 0) desired_x_ = ColumnX(line, caret_ - buf_->line_start(line));
    const long long last = static_cast<long long>(buf_->line_count()) - 1;
    const long long target = std::clamp(static_cast<long long>(line) + delta, 0LL, last);
    if (delta > 1 || delta < -1) ScrollTo(static_cast<long long>(top_) + delta, xscroll_);
    const std::size_t L = static_cast<std::size_t>(target);
    MoveTo(buf_->line_start(L) + ColumnAtX(L, desired_x_), extend, true);
}

// ---------------------------------------------------------------- input
void EditView::OnKeyDown(WPARAM vk) {
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const auto [s0, s1] = selection();
    const bool has_sel = s0 < s1;
    const std::size_t line = buf_->line_of(caret_);
    switch (vk) {
        case VK_LEFT:
            if (!shift && has_sel && !ctrl) MoveTo(s0, false);
            else MoveTo(ctrl ? WordLeft(caret_) : PrevPos(caret_), shift);
            break;
        case VK_RIGHT:
            if (!shift && has_sel && !ctrl) MoveTo(s1, false);
            else MoveTo(ctrl ? WordRight(caret_) : NextPos(caret_), shift);
            break;
        case VK_UP: MoveVertical(-1, shift); break;
        case VK_DOWN: MoveVertical(1, shift); break;
        case VK_PRIOR: MoveVertical(-VisibleLines(), shift); break;
        case VK_NEXT: MoveVertical(VisibleLines(), shift); break;
        case VK_HOME: {
            if (ctrl) {
                MoveTo(0, shift);
                break;
            }
            const std::size_t ls = buf_->line_start(line);
            const Text t = buf_->line_text(line);
            std::size_t first = 0;
            while (first < t.size() && (t[first] == u' ' || t[first] == u'\t')) ++first;
            MoveTo(caret_ == ls + first ? ls : ls + first, shift);  // smart Home
            break;
        }
        case VK_END: MoveTo(ctrl ? buf_->length() : buf_->line_end(line), shift); break;
        case VK_BACK:
            if (has_sel) ReplaceSelection(Text());
            else if (caret_ > 0) EraseRange(ctrl ? WordLeft(caret_) : PrevPos(caret_), caret_);
            break;
        case VK_DELETE:
            if (has_sel) ReplaceSelection(Text());
            else if (caret_ < buf_->length()) EraseRange(caret_, ctrl ? WordRight(caret_) : NextPos(caret_));
            break;
        default: break;
    }
}

void EditView::OnChar(wchar_t ch) {
    const auto c = static_cast<char16_t>(ch);
    if (editor::is_high_surrogate(c)) {  // first half of an emoji etc.
        pending_high_ = ch;
        return;
    }
    if (editor::is_low_surrogate(c)) {
        if (pending_high_) {
            const Text pair{static_cast<char16_t>(pending_high_), c};
            pending_high_ = 0;
            ReplaceSelection(pair);
        }
        return;
    }
    pending_high_ = 0;
    if (ch == L'\r') {  // Enter: keep the current line's indentation
        const std::size_t line = buf_->line_of(caret_);
        const Text t = buf_->line_text(line);
        const std::size_t col = selection().first - buf_->line_start(line);
        Text ins = u"\n";
        for (std::size_t i = 0; i < t.size() && i < col && (t[i] == u' ' || t[i] == u'\t'); ++i) ins.push_back(t[i]);
        ReplaceSelection(ins);
        return;
    }
    if (ch == L'\t') {
        ReplaceSelection(u"\t");
        return;
    }
    if (ch < 0x20 || ch == 0x7F) return;  // other control characters
    ReplaceSelection(Text(1, c));
}

void EditView::OnMouse(UINT msg, int x, int y, WPARAM keys) {
    switch (msg) {
        case WM_LBUTTONDOWN:
            SetFocus(hwnd_);
            SetCapture(hwnd_);
            dragging_ = true;
            MoveTo(HitTest(x, y), (keys & MK_SHIFT) != 0);
            break;
        case WM_LBUTTONDBLCLK: {
            std::size_t pos = HitTest(x, y);
            const std::size_t n = buf_->length();
            if (n == 0) break;
            const std::size_t probe = pos < n ? pos : n - 1;
            const int c = CharClass(buf_->char_at(probe));
            if (c == 3) break;
            std::size_t a = probe, b = probe;
            while (a > 0 && CharClass(buf_->char_at(a - 1)) == c) --a;
            while (b < n && CharClass(buf_->char_at(b)) == c) ++b;
            anchor_ = a;
            MoveTo(b, true);
            break;
        }
        case WM_MOUSEMOVE:
            if (dragging_ && (keys & MK_LBUTTON)) MoveTo(HitTest(x, y), true);
            break;
        case WM_LBUTTONUP:
            if (dragging_) {
                dragging_ = false;
                ReleaseCapture();
            }
            break;
        default: break;
    }
}

LRESULT EditView::Proc(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            HDC screen = GetDC(nullptr);
            const UINT dpi = static_cast<UINT>(GetDeviceCaps(screen, LOGPIXELSY));
            ReleaseDC(nullptr, screen);
            SetDpi(dpi);
            return 0;
        }
        case WM_PAINT: Paint(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SIZE: ScrollTo(static_cast<long long>(top_), xscroll_); InvalidateRect(hwnd_, nullptr, FALSE); return 0;
        case WM_SETFOCUS:
            focused_ = true;
            CreateCaret(hwnd_, nullptr, std::max(2, static_cast<int>(dpi_) / 48), line_h_);
            ShowCaret(hwnd_);
            UpdateCaret();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_KILLFOCUS:
            focused_ = false;
            DestroyCaret();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_KEYDOWN: OnKeyDown(wp); return 0;
        case WM_CHAR: OnChar(static_cast<wchar_t>(wp)); return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONUP:
        case WM_MOUSEMOVE:
            OnMouse(msg, static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)), wp);
            return 0;
        case WM_CAPTURECHANGED: dragging_ = false; return 0;
        case WM_MOUSEWHEEL: {
            UINT per = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &per, 0);
            wheel_accum_ += GET_WHEEL_DELTA_WPARAM(wp);
            const int notches = wheel_accum_ / WHEEL_DELTA;
            wheel_accum_ -= notches * WHEEL_DELTA;
            if (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ScrollTo(static_cast<long long>(top_), xscroll_ - notches * 8 * char_w_);
            else ScrollTo(static_cast<long long>(top_) - notches * static_cast<long long>(per), xscroll_);
            return 0;
        }
        case WM_VSCROLL: {
            SCROLLINFO si{};
            si.cbSize = sizeof(si);
            si.fMask = SIF_ALL;
            GetScrollInfo(hwnd_, SB_VERT, &si);
            long long top = static_cast<long long>(top_);
            const long long page = VisibleLines();
            switch (LOWORD(wp)) {
                case SB_LINEUP: top -= 1; break;
                case SB_LINEDOWN: top += 1; break;
                case SB_PAGEUP: top -= page; break;
                case SB_PAGEDOWN: top += page; break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: top = si.nTrackPos; break;
                case SB_TOP: top = 0; break;
                case SB_BOTTOM: top = LLONG_MAX / 2; break;
                default: break;
            }
            ScrollTo(top, xscroll_);
            return 0;
        }
        case WM_HSCROLL: {
            SCROLLINFO si{};
            si.cbSize = sizeof(si);
            si.fMask = SIF_ALL;
            GetScrollInfo(hwnd_, SB_HORZ, &si);
            int x = xscroll_;
            switch (LOWORD(wp)) {
                case SB_LINELEFT: x -= 4 * char_w_; break;
                case SB_LINERIGHT: x += 4 * char_w_; break;
                case SB_PAGELEFT: x -= static_cast<int>(si.nPage); break;
                case SB_PAGERIGHT: x += static_cast<int>(si.nPage); break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: x = si.nTrackPos; break;
                default: break;
            }
            ScrollTo(static_cast<long long>(top_), x);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(hwnd_, &p);
                SetCursor(LoadCursor(nullptr, p.x < gutter_ ? IDC_ARROW : IDC_IBEAM));
                return TRUE;
            }
            break;
        case WM_GETDLGCODE: return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTTAB;
        case WM_DESTROY:
            if (font_) DeleteObject(font_);
            font_ = nullptr;
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}
