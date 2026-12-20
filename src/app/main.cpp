// Rope Editor: a native Windows text editor built on the persistent rope.
//
//   RopeEditor.exe [file]
//   RopeEditor.exe --self-test <folder>   (scripted smoke test, writes a log)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "edit_view.hpp"
#include "resource.h"
#include "rope/rope.hpp"

using editor::Text;

namespace {

constexpr wchar_t kAppName[] = L"Rope Editor";
constexpr wchar_t kMainClass[] = L"RopeEditorMain";
constexpr UINT WM_APP_REFRESH = WM_APP + 1;
constexpr int IDC_EDITOR = 10;
constexpr int IDC_HISTORY = 11;
constexpr int IDC_STATUS = 12;

enum class Encoding { Utf8, Utf8Bom, Utf16LE, Utf16BE, Ansi };

const wchar_t* EncodingName(Encoding e) {
    switch (e) {
        case Encoding::Utf8: return L"UTF-8";
        case Encoding::Utf8Bom: return L"UTF-8 BOM";
        case Encoding::Utf16LE: return L"UTF-16 LE";
        case Encoding::Utf16BE: return L"UTF-16 BE";
        case Encoding::Ansi: return L"ANSI";
    }
    return L"";
}

std::wstring ToW(const Text& t) { return std::wstring(reinterpret_cast<const wchar_t*>(t.data()), t.size()); }
Text FromW(const std::wstring& s) { return Text(reinterpret_cast<const char16_t*>(s.data()), s.size()); }

// ---------------------------------------------------------------- file I/O
bool ReadBytes(const std::wstring& path, std::string& out, std::wstring& err) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        err = L"Cannot open the file (error " + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    if (size.QuadPart > (1LL << 31)) {
        CloseHandle(f);
        err = L"Files over 2 GB are not supported.";
        return false;
    }
    out.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t done = 0;
    while (done < out.size()) {
        DWORD got = 0;
        if (!ReadFile(f, out.data() + done, static_cast<DWORD>(out.size() - done), &got, nullptr) || got == 0) break;
        done += got;
    }
    CloseHandle(f);
    out.resize(done);
    return true;
}

bool WriteBytesAtomic(const std::wstring& path, const std::string& bytes, std::wstring& err) {
    const std::wstring tmp = path + L".ropetmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        err = L"Cannot write the file (error " + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    std::size_t done = 0;
    bool ok = true;
    while (done < bytes.size()) {
        DWORD wrote = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1u << 30));
        if (!WriteFile(f, bytes.data() + done, chunk, &wrote, nullptr)) {
            ok = false;
            break;
        }
        done += wrote;
    }
    ok = FlushFileBuffers(f) && ok;
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        err = L"Saving failed (error " + std::to_wstring(GetLastError()) + L").";
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

struct Loaded {
    Text text;
    Encoding encoding = Encoding::Utf8;
    bool crlf = false;
};

std::optional<Loaded> LoadText(const std::wstring& path, std::wstring& err) {
    std::string bytes;
    if (!ReadBytes(path, bytes, err)) return std::nullopt;
    Loaded L;
    std::size_t skip = 0;
    const auto b = [&](std::size_t i) { return static_cast<unsigned char>(bytes[i]); };
    if (bytes.size() >= 3 && b(0) == 0xEF && b(1) == 0xBB && b(2) == 0xBF) {
        L.encoding = Encoding::Utf8Bom;
        skip = 3;
    } else if (bytes.size() >= 2 && b(0) == 0xFF && b(1) == 0xFE) {
        L.encoding = Encoding::Utf16LE;
        skip = 2;
    } else if (bytes.size() >= 2 && b(0) == 0xFE && b(1) == 0xFF) {
        L.encoding = Encoding::Utf16BE;
        skip = 2;
    }
    Text raw;
    if (L.encoding == Encoding::Utf16LE || L.encoding == Encoding::Utf16BE) {
        const bool be = L.encoding == Encoding::Utf16BE;
        for (std::size_t i = skip; i + 1 < bytes.size(); i += 2) {
            raw.push_back(be ? static_cast<char16_t>((b(i) << 8) | b(i + 1))
                             : static_cast<char16_t>((b(i + 1) << 8) | b(i)));
        }
    } else if (bytes.size() > skip) {
        const char* src = bytes.data() + skip;
        const int n = static_cast<int>(bytes.size() - skip);
        int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, n, nullptr, 0);
        UINT cp = CP_UTF8;
        DWORD flags = MB_ERR_INVALID_CHARS;
        if (len == 0) {  // not valid UTF-8: fall back to the system ANSI code page
            cp = CP_ACP;
            flags = 0;
            L.encoding = Encoding::Ansi;
            len = MultiByteToWideChar(cp, flags, src, n, nullptr, 0);
        }
        raw.resize(static_cast<std::size_t>(len));
        MultiByteToWideChar(cp, flags, src, n, reinterpret_cast<wchar_t*>(raw.data()), len);
    }
    L.text.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == u'\r' && i + 1 < raw.size() && raw[i + 1] == u'\n') {
            L.crlf = true;
            continue;  // CRLF -> LF; the original style is restored on save
        }
        L.text.push_back(raw[i]);
    }
    return L;
}

bool SaveText(const std::wstring& path, const Text& text, Encoding enc, bool crlf, std::wstring& err) {
    Text out;
    out.reserve(text.size() + (crlf ? text.size() / 40 : 0));
    for (char16_t c : text) {
        if (c == u'\n' && crlf) out.push_back(u'\r');
        out.push_back(c);
    }
    std::string bytes;
    if (enc == Encoding::Utf16LE || enc == Encoding::Utf16BE) {
        const bool be = enc == Encoding::Utf16BE;
        bytes.reserve(2 + out.size() * 2);
        bytes += be ? "\xFE\xFF" : "\xFF\xFE";
        for (char16_t c : out) {
            const char hi = static_cast<char>(c >> 8), lo = static_cast<char>(c & 0xFF);
            bytes.push_back(be ? hi : lo);
            bytes.push_back(be ? lo : hi);
        }
    } else {
        const UINT cp = enc == Encoding::Ansi ? CP_ACP : CP_UTF8;
        if (enc == Encoding::Utf8Bom) bytes = "\xEF\xBB\xBF";
        if (!out.empty()) {
            const wchar_t* src = reinterpret_cast<const wchar_t*>(out.data());
            const int n = static_cast<int>(out.size());
            const int len = WideCharToMultiByte(cp, 0, src, n, nullptr, 0, nullptr, nullptr);
            const std::size_t at = bytes.size();
            bytes.resize(at + static_cast<std::size_t>(len));
            WideCharToMultiByte(cp, 0, src, n, bytes.data() + at, len, nullptr, nullptr);
        }
    }
    return WriteBytesAtomic(path, bytes, err);
}

// ---------------------------------------------------------------- dialogs
struct CompareArgs {
    std::size_t last = 0, from = 0, to = 0;
};

INT_PTR CALLBACK GotoProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_INITDIALOG: {
            const auto lines = static_cast<std::size_t>(lp);
            SetDlgItemTextW(dlg, IDC_RANGE, (L"Line number (1 - " + std::to_wstring(lines) + L"):").c_str());
            SetFocus(GetDlgItem(dlg, IDC_LINE));
            return FALSE;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK) {
                BOOL ok = FALSE;
                const UINT n = GetDlgItemInt(dlg, IDC_LINE, &ok, FALSE);
                EndDialog(dlg, ok ? static_cast<INT_PTR>(n) : 0);
                return TRUE;
            }
            if (LOWORD(wp) == IDCANCEL) {
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        default: break;
    }
    return FALSE;
}

INT_PTR CALLBACK CompareProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_INITDIALOG: {
            auto* a = reinterpret_cast<CompareArgs*>(lp);
            SetWindowLongPtrW(dlg, DWLP_USER, lp);
            SetDlgItemTextW(dlg, IDC_RANGE, (L"Versions 0 - " + std::to_wstring(a->last)).c_str());
            SetDlgItemInt(dlg, IDC_FROM, static_cast<UINT>(a->from), FALSE);
            SetDlgItemInt(dlg, IDC_TO, static_cast<UINT>(a->to), FALSE);
            return TRUE;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK) {
                auto* a = reinterpret_cast<CompareArgs*>(GetWindowLongPtrW(dlg, DWLP_USER));
                BOOL ok1 = FALSE, ok2 = FALSE;
                const UINT f = GetDlgItemInt(dlg, IDC_FROM, &ok1, FALSE);
                const UINT t = GetDlgItemInt(dlg, IDC_TO, &ok2, FALSE);
                if (!ok1 || !ok2 || f > a->last || t > a->last) {
                    MessageBeep(MB_ICONWARNING);
                    return TRUE;
                }
                a->from = f;
                a->to = t;
                EndDialog(dlg, IDOK);
                return TRUE;
            }
            if (LOWORD(wp) == IDCANCEL) {
                EndDialog(dlg, IDCANCEL);
                return TRUE;
            }
            break;
        default: break;
    }
    return FALSE;
}

std::wstring Preview(const Text& t, std::size_t max_chars) {
    std::wstring out;
    for (char16_t c : t) {
        if (out.size() >= max_chars) {
            out += L"\u2026";
            break;
        }
        out.push_back(c == u'\n' ? L'\u23CE' : static_cast<wchar_t>(c));
    }
    return out.empty() ? L"(nothing)" : out;
}

double MsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// ---------------------------------------------------------------- application
class App {
public:
    int Run(HINSTANCE inst, int show);

private:
    static LRESULT CALLBACK StaticProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Proc(UINT msg, WPARAM wp, LPARAM lp);

    void OnCreate();
    void Layout();
    void ApplyDpi(UINT dpi);
    void OnCommand(int id);
    LRESULT OnNotify(NMHDR* nm);
    void ScheduleRefresh();
    void Refresh();

    bool ConfirmDiscard();
    void NewFile();
    void OpenFile();
    bool OpenPath(const std::wstring& path);
    bool Save();
    bool SaveAs();
    void ShowFind();
    void FindNext(bool from_dialog);
    void ShowStats();
    void CompareVersions();
    void CheckInvariants();
    int SelfTest(const std::wstring& dir);
    bool Screenshot(const std::wstring& file);
    void Message(const std::wstring& text, UINT icon = MB_ICONINFORMATION) {
        MessageBoxW(hwnd_, text.c_str(), kAppName, MB_OK | icon);
    }

    HINSTANCE inst_ = nullptr;
    HWND hwnd_ = nullptr, history_ = nullptr, status_ = nullptr, find_dlg_ = nullptr;
    std::unique_ptr<EditView> view_;
    HFONT ui_font_ = nullptr;
    UINT dpi_ = 96;
    std::wstring path_;
    Encoding encoding_ = Encoding::Utf8;
    bool crlf_ = false;
    bool history_visible_ = true;
    bool refresh_pending_ = false;
    std::vector<editor::HistoryEntry> hist_;
    std::size_t hist_current_ = 0;
    std::wstring note_;  // extra status text (e.g. load time)
    UINT find_msg_ = 0;
    FINDREPLACEW fr_{};
    wchar_t find_buf_[256] = {};
};

App* g_app = nullptr;

LRESULT CALLBACK App::StaticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) g_app->hwnd_ = hwnd;
    return g_app ? g_app->Proc(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

int App::Run(HINSTANCE inst, int show) {
    inst_ = inst;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);
    EditView::Register(inst);
    find_msg_ = RegisterWindowMessageW(FINDMSGSTRINGW);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = StaticProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MAINMENU);
    wc.lpszClassName = kMainClass;
    RegisterClassExW(&wc);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args(argv + 1, argv + argc);
    LocalFree(argv);
    const bool self_test = args.size() >= 2 && args[0] == L"--self-test";

    HDC screen = GetDC(nullptr);
    const int sys_dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(nullptr, screen);
    CreateWindowExW(WS_EX_ACCEPTFILES, kMainClass, kAppName, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                    MulDiv(1100, sys_dpi, 96), MulDiv(720, sys_dpi, 96), nullptr, nullptr, inst, nullptr);
    if (!hwnd_) return 1;
    ShowWindow(hwnd_, self_test ? SW_SHOWNOACTIVATE : show);
    UpdateWindow(hwnd_);

    if (self_test) {
        const int code = SelfTest(args[1]);
        DestroyWindow(hwnd_);
        return code;
    }
    if (!args.empty()) OpenPath(args[0]);
    SetFocus(view_->hwnd());

    HACCEL accel = LoadAcceleratorsW(inst, MAKEINTRESOURCEW(IDR_ACCEL));
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (find_dlg_ && IsDialogMessageW(find_dlg_, &msg)) continue;
        if (TranslateAcceleratorW(hwnd_, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void App::OnCreate() {
    status_ = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0,
                              hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_STATUS)), inst_, nullptr);
    history_ = CreateWindowExW(0, WC_LISTVIEWW, L"",
                               WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL |
                                   LVS_NOCOLUMNHEADER | LVS_SHOWSELALWAYS,
                               0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_HISTORY)),
                               inst_, nullptr);
    ListView_SetExtendedListViewStyle(history_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW col{};
    col.mask = LVCF_WIDTH;
    col.cx = 280;
    ListView_InsertColumn(history_, 0, &col);

    view_.reset(EditView::Create(hwnd_, IDC_EDITOR, inst_));
    view_->on_change = [this] { ScheduleRefresh(); };
    ApplyDpi(GetDpiForWindow(hwnd_));
    Refresh();
}

void App::ApplyDpi(UINT dpi) {
    dpi_ = dpi ? dpi : 96;
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi_);
    if (ui_font_) DeleteObject(ui_font_);
    ui_font_ = CreateFontIndirectW(&ncm.lfMessageFont);
    SendMessageW(history_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    view_->SetDpi(dpi_);
    Layout();
}

void App::Layout() {
    if (!view_) return;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    SendMessageW(status_, WM_SIZE, 0, 0);
    RECT sr;
    GetWindowRect(status_, &sr);
    const int sh = sr.bottom - sr.top;
    const int w = rc.right, h = std::max(0, static_cast<int>(rc.bottom) - sh);
    const int hw = history_visible_ ? std::min(MulDiv(300, static_cast<int>(dpi_), 96), w / 2) : 0;
    MoveWindow(view_->hwnd(), 0, 0, w - hw, h, TRUE);
    ShowWindow(history_, history_visible_ ? SW_SHOW : SW_HIDE);
    MoveWindow(history_, w - hw, 0, hw, h, TRUE);
    ListView_SetColumnWidth(history_, 0, std::max(50, hw - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi_) - 6));
    int parts[2] = {std::max(100, w - MulDiv(260, static_cast<int>(dpi_), 96)), -1};
    SendMessageW(status_, SB_SETPARTS, 2, reinterpret_cast<LPARAM>(parts));
}

void App::ScheduleRefresh() {
    if (!refresh_pending_) {
        refresh_pending_ = true;
        PostMessageW(hwnd_, WM_APP_REFRESH, 0, 0);
    }
}

void App::Refresh() {
    refresh_pending_ = false;
    editor::EditorBuffer& b = view_->buffer();

    hist_ = b.history();
    hist_current_ = 0;
    for (std::size_t i = 0; i < hist_.size(); ++i) {
        if (hist_[i].version <= b.version()) hist_current_ = i;
    }
    ListView_SetItemCountEx(history_, static_cast<int>(hist_.size()), LVSICF_NOSCROLL);
    InvalidateRect(history_, nullptr, FALSE);
    ListView_EnsureVisible(history_, static_cast<int>(hist_current_), FALSE);

    const std::wstring name = path_.empty() ? L"Untitled" : path_.substr(path_.find_last_of(L"\\/") + 1);
    const std::wstring title = (b.is_modified() ? L"\u25CF " : L"") + name + L" \u2014 " + kAppName;
    SetWindowTextW(hwnd_, title.c_str());

    const std::size_t caret = view_->caret();
    const std::size_t line = b.line_of(caret);
    const std::size_t col = caret - b.line_start(line) + 1;
    wchar_t buf[512];
    swprintf(buf, 512, L"  Ln %zu, Col %zu     %zu chars     version %zu of %zu     rope height %d     leaf B=%zu",
             line + 1, col, b.length(), b.version(), b.version_count() - 1, rope::height(b.root()), b.leaf_size());
    SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(buf));
    const std::wstring right = std::wstring(EncodingName(encoding_)) + (crlf_ ? L"   CRLF" : L"   LF") +
                               (note_.empty() ? L"" : L"   " + note_);
    SendMessageW(status_, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(right.c_str()));
}

LRESULT App::OnNotify(NMHDR* nm) {
    if (nm->hwndFrom != history_) return 0;
    switch (nm->code) {
        case LVN_GETDISPINFOW: {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(nm);
            const auto i = static_cast<std::size_t>(di->item.iItem);
            if ((di->item.mask & LVIF_TEXT) && i < hist_.size()) {
                const std::wstring s = std::wstring(i == hist_current_ ? L"\u25B6  v" : L"     v") +
                                       std::to_wstring(hist_[i].version) + L"   " + ToW(hist_[i].label);
                wcsncpy_s(di->item.pszText, static_cast<std::size_t>(di->item.cchTextMax), s.c_str(), _TRUNCATE);
            }
            return 0;
        }
        case NM_CUSTOMDRAW: {
            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(nm);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                const auto i = static_cast<std::size_t>(cd->nmcd.dwItemSpec);
                if (i > hist_current_) cd->clrText = RGB(160, 164, 171);  // redo tail
                if (i == hist_current_) cd->clrTextBk = RGB(224, 234, 255);
                return CDRF_DODEFAULT;
            }
            return CDRF_DODEFAULT;
        }
        case NM_CLICK:
        case NM_RETURN: {
            const int i = ListView_GetNextItem(history_, -1, LVNI_SELECTED);
            if (i >= 0 && static_cast<std::size_t>(i) < hist_.size()) {
                view_->Checkout(hist_[static_cast<std::size_t>(i)].version);
                ListView_SetItemState(history_, -1, 0, LVIS_SELECTED);
                SetFocus(view_->hwnd());
            }
            return 0;
        }
        default: return 0;
    }
}

void App::OnCommand(int id) {
    switch (id) {
        case IDM_NEW: NewFile(); break;
        case IDM_OPEN: OpenFile(); break;
        case IDM_SAVE: Save(); break;
        case IDM_SAVEAS: SaveAs(); break;
        case IDM_EXIT: SendMessageW(hwnd_, WM_CLOSE, 0, 0); break;
        case IDM_UNDO: view_->Undo(); break;
        case IDM_REDO: view_->Redo(); break;
        case IDM_CUT: view_->Cut(); break;
        case IDM_COPY: view_->Copy(); break;
        case IDM_PASTE: view_->Paste(); break;
        case IDM_SELECTALL: view_->SelectAll(); break;
        case IDM_FIND: ShowFind(); break;
        case IDM_FINDNEXT: FindNext(false); break;
        case IDM_GOTO: {
            const INT_PTR n = DialogBoxParamW(inst_, MAKEINTRESOURCEW(IDD_GOTO), hwnd_, GotoProc,
                                              static_cast<LPARAM>(view_->buffer().line_count()));
            if (n > 0) view_->GoToLine(static_cast<std::size_t>(n));
            break;
        }
        case IDM_HISTORY:
            history_visible_ = !history_visible_;
            Layout();
            break;
        case IDM_INSPECT: ShowStats(); break;
        case IDM_COMPARE: CompareVersions(); break;
        case IDM_CHECK: CheckInvariants(); break;
        case IDM_ABOUT:
            Message(L"Rope Editor\n\n"
                    L"A native Windows text editor whose document is a persistent\n"
                    L"(immutable, structurally shared) AVL rope, ported to C++ from\n"
                    L"the Persistent Rope Text Engine.\n\n"
                    L"Every edit is a new version. Undo, redo and history jumps are\n"
                    L"O(1) pointer moves; the rope diff finds what changed.");
            break;
        default: break;
    }
    SetFocus(view_->hwnd());
}

// ---------------------------------------------------------------- files
bool App::ConfirmDiscard() {
    if (!view_->buffer().is_modified()) return true;
    const int r = MessageBoxW(hwnd_, L"Save changes to this document?", kAppName, MB_YESNOCANCEL | MB_ICONQUESTION);
    if (r == IDCANCEL) return false;
    return r == IDYES ? Save() : true;
}

void App::NewFile() {
    if (!ConfirmDiscard()) return;
    path_.clear();
    encoding_ = Encoding::Utf8;
    crlf_ = false;
    note_.clear();
    view_->SetBuffer(std::make_unique<editor::EditorBuffer>());
}

void App::OpenFile() {
    if (!ConfirmDiscard()) return;
    wchar_t file[MAX_PATH * 4] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"Text files\0*.txt;*.md;*.log;*.csv;*.json;*.xml;*.ini\0All files\0*.*\0";
    ofn.nFilterIndex = 2;
    ofn.lpstrFile = file;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (GetOpenFileNameW(&ofn)) OpenPath(file);
}

bool App::OpenPath(const std::wstring& path) {
    std::wstring err;
    auto loaded = LoadText(path, err);
    if (!loaded) {
        Message(L"Could not open " + path + L"\n\n" + err, MB_ICONERROR);
        return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto buf = std::make_unique<editor::EditorBuffer>(loaded->text);
    const double ms = MsSince(t0);
    path_ = path;
    encoding_ = loaded->encoding;
    crlf_ = loaded->crlf;
    wchar_t note[64];
    swprintf(note, 64, L"rope built in %.1f ms", ms);
    note_ = note;
    view_->SetBuffer(std::move(buf));
    return true;
}

bool App::Save() {
    if (path_.empty()) return SaveAs();
    std::wstring err;
    if (!SaveText(path_, view_->buffer().text(), encoding_, crlf_, err)) {
        Message(L"Could not save " + path_ + L"\n\n" + err, MB_ICONERROR);
        return false;
    }
    view_->buffer().mark_saved();
    note_ = L"saved";
    Refresh();
    return true;
}

bool App::SaveAs() {
    wchar_t file[MAX_PATH * 4] = L"untitled.txt";
    if (!path_.empty()) wcsncpy_s(file, path_.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"Text files\0*.txt\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file));
    ofn.lpstrDefExt = L"txt";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (!GetSaveFileNameW(&ofn)) return false;
    path_ = file;
    return Save();
}

// ---------------------------------------------------------------- find & rope tools
void App::ShowFind() {
    if (find_dlg_) {
        SetFocus(find_dlg_);
        return;
    }
    fr_ = FINDREPLACEW{};
    fr_.lStructSize = sizeof(fr_);
    fr_.hwndOwner = hwnd_;
    fr_.lpstrFindWhat = find_buf_;
    fr_.wFindWhatLen = static_cast<WORD>(std::size(find_buf_));
    fr_.Flags = FR_DOWN;
    find_dlg_ = FindTextW(&fr_);
}

void App::FindNext(bool from_dialog) {
    if (!find_buf_[0]) {
        ShowFind();
        return;
    }
    const bool match_case = (fr_.Flags & FR_MATCHCASE) != 0;
    const bool down = (fr_.Flags & FR_DOWN) != 0 || !from_dialog;
    if (!view_->FindNext(FromW(find_buf_), match_case, down)) {
        MessageBoxW(find_dlg_ ? find_dlg_ : hwnd_, (std::wstring(L"Cannot find \u201C") + find_buf_ + L"\u201D").c_str(),
                    kAppName, MB_OK | MB_ICONINFORMATION);
    }
}

void App::ShowStats() {
    const auto t0 = std::chrono::steady_clock::now();
    const editor::EditorBuffer& b = view_->buffer();
    const rope::Stats s = b.stats();
    const double ms = MsSince(t0);
    wchar_t buf[1024];
    swprintf(buf, 1024,
             L"Length: %zu UTF-16 units\nLines: %zu\nTree height: %d\nNodes: %zu (%zu leaves)\n"
             L"Leaf size B: %zu\n\nVersions kept: %zu\nCurrent version: %zu\nUndo groups: %zu\n\n"
             L"Versions share every unchanged subtree, so each edit costs\n"
             L"O(log n + B) extra memory, not a copy of the document.\n\n(node walk: %.2f ms)",
             s.length, b.line_count(), s.height, s.nodes, s.leaves, b.leaf_size(), b.version_count(), b.version(),
             b.groups().size(), ms);
    MessageBoxW(hwnd_, buf, L"Rope Inspector", MB_OK | MB_ICONINFORMATION);
}

void App::CompareVersions() {
    editor::EditorBuffer& b = view_->buffer();
    CompareArgs args{b.version_count() - 1, 0, b.version()};
    if (DialogBoxParamW(inst_, MAKEINTRESOURCEW(IDD_COMPARE), hwnd_, CompareProc, reinterpret_cast<LPARAM>(&args)) !=
        IDOK) {
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const editor::Hunk h = b.diff_versions(args.from, args.to);
    const double ms = MsSince(t0);
    const Text removed = b.version_substring(args.from, h.start, h.start + h.removed);
    wchar_t head[256];
    swprintf(head, 256, L"v%zu \u2192 v%zu: one hunk at offset %zu, %zu removed, %zu inserted\n(rope diff took %.3f ms)\n\n",
             args.from, args.to, h.start, h.removed, h.inserted.size(), ms);
    const std::wstring msg = std::wstring(head) + L"Removed:\n" + Preview(removed, 400) + L"\n\nInserted:\n" +
                             Preview(h.inserted, 400);
    MessageBoxW(hwnd_, msg.c_str(), L"Compare Versions", MB_OK | MB_ICONINFORMATION);
}

void App::CheckInvariants() {
    const auto t0 = std::chrono::steady_clock::now();
    const editor::EditorBuffer& b = view_->buffer();
    const std::string err = rope::check_invariants(b.root(), b.leaf_size());
    const double ms = MsSince(t0);
    wchar_t buf[256];
    swprintf(buf, 256, L"%ls\n\n(weights, lengths, newline counts, heights, AVL balance and leaf sizes; %.2f ms)",
             err.empty() ? L"All rope invariants hold for the current version." : L"Invariant violated:", ms);
    std::wstring msg = buf;
    if (!err.empty()) msg += L"\n" + std::wstring(err.begin(), err.end());
    Message(msg, err.empty() ? MB_ICONINFORMATION : MB_ICONERROR);
}

// ---------------------------------------------------------------- window procedure
LRESULT App::Proc(UINT msg, WPARAM wp, LPARAM lp) {
    if (find_msg_ && msg == find_msg_) {
        const auto* fr = reinterpret_cast<FINDREPLACEW*>(lp);
        if (fr->Flags & FR_DIALOGTERM) find_dlg_ = nullptr;
        else if (fr->Flags & FR_FINDNEXT) FindNext(true);
        return 0;
    }
    switch (msg) {
        case WM_CREATE: OnCreate(); return 0;
        case WM_SIZE: Layout(); return 0;
        case WM_SETFOCUS:
            if (view_) SetFocus(view_->hwnd());
            return 0;
        case WM_COMMAND: OnCommand(LOWORD(wp)); return 0;
        case WM_NOTIFY: return OnNotify(reinterpret_cast<NMHDR*>(lp));
        case WM_APP_REFRESH: Refresh(); return 0;
        case WM_INITMENUPOPUP: {
            HMENU m = reinterpret_cast<HMENU>(wp);
            const editor::EditorBuffer& b = view_->buffer();
            const auto [s0, s1] = view_->selection();
            EnableMenuItem(m, IDM_UNDO, b.can_undo() ? MF_ENABLED : MF_GRAYED);
            EnableMenuItem(m, IDM_REDO, b.can_redo() ? MF_ENABLED : MF_GRAYED);
            EnableMenuItem(m, IDM_CUT, s0 < s1 ? MF_ENABLED : MF_GRAYED);
            EnableMenuItem(m, IDM_COPY, s0 < s1 ? MF_ENABLED : MF_GRAYED);
            CheckMenuItem(m, IDM_HISTORY, history_visible_ ? MF_CHECKED : MF_UNCHECKED);
            return 0;
        }
        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wp);
            wchar_t file[MAX_PATH * 4];
            if (DragQueryFileW(drop, 0, file, static_cast<UINT>(std::size(file))) && ConfirmDiscard()) OpenPath(file);
            DragFinish(drop);
            return 0;
        }
        case WM_DPICHANGED: {
            const auto* r = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ApplyDpi(HIWORD(wp));
            return 0;
        }
        case WM_CLOSE:
            if (ConfirmDiscard()) DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            if (ui_font_) DeleteObject(ui_font_);
            ui_font_ = nullptr;
            PostQuitMessage(0);
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

// ---------------------------------------------------------------- self-test
bool App::Screenshot(const std::wstring& file) {
    RECT rc;
    GetWindowRect(hwnd_, &rc);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    const bool ok = PrintWindow(hwnd_, dc, PW_RENDERFULLCONTENT) != FALSE;
    GdiFlush();
    std::string bytes;
    BITMAPFILEHEADER fh{};
    const DWORD pixels = static_cast<DWORD>(w) * static_cast<DWORD>(h) * 4;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(bi.bmiHeader);
    fh.bfSize = fh.bfOffBits + pixels;
    bytes.append(reinterpret_cast<const char*>(&fh), sizeof(fh));
    bytes.append(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(bi.bmiHeader));
    bytes.append(static_cast<const char*>(bits), pixels);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    std::wstring err;
    return ok && WriteBytesAtomic(file, bytes, err);
}

int App::SelfTest(const std::wstring& dir) {
    std::string log;
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        log += ok ? "PASS  " : "FAIL  ";
        log += what;
        log += "\r\n";
        if (!ok) ++failures;
    };
    auto note = [&](const std::string& s) { log += "      " + s + "\r\n"; };
    auto key = [&](WPARAM vk) { SendMessageW(view_->hwnd(), WM_KEYDOWN, vk, 0); };
    auto type = [&](const std::u16string& s) {
        for (char16_t c : s) SendMessageW(view_->hwnd(), WM_CHAR, c, 0);
    };
    char line[256];

    // 1. A 20,000-line CRLF file with accents and emoji.
    Text original;
    for (int i = 0; i < 20000; ++i) {
        wchar_t buf[96];
        swprintf(buf, 96, L"line %05d the quick brown fox jumps over the lazy dog \u00e9", i);
        original += FromW(buf) + u"\U0001F600\n";
    }
    const std::wstring big = dir + L"\\big.txt";
    std::wstring err;
    check(SaveText(big, original, Encoding::Utf8, true, err), "write 20,000-line CRLF test file");

    auto t0 = std::chrono::steady_clock::now();
    check(OpenPath(big), "open file");
    std::snprintf(line, sizeof line, "open + build rope: %.1f ms", MsSince(t0));
    note(line);
    editor::EditorBuffer& b = view_->buffer();
    check(b.text() == original && crlf_ && encoding_ == Encoding::Utf8, "loaded text, CRLF and UTF-8 detected");

    // 2. Typing through real window messages.
    view_->GoToLine(100);
    for (int i = 0; i < 5; ++i) key(VK_RIGHT);
    type(u"hello");
    check(b.line_text(99).rfind(u"line hello00099", 0) == 0, "typed 'hello' at line 100, column 6");
    key(VK_BACK);
    type(u"\U0001F601");  // arrives as two WM_CHARs (a surrogate pair)
    check(b.line_text(99).rfind(u"line hell\U0001F60100099", 0) == 0, "backspace + emoji via surrogate WM_CHARs");
    key(VK_LEFT);
    check(view_->caret() == b.line_start(99) + 9, "Left arrow steps over the whole emoji");
    key(VK_END);
    key(VK_RIGHT);
    key(VK_HOME);
    check(view_->caret() == b.line_start(100), "End, Right (next line), Home");

    // 3. Undo groups through the menu commands.
    check(b.history().size() == 4, "history: opened + typed + deleted + typed");
    SendMessageW(hwnd_, WM_COMMAND, IDM_UNDO, 0);
    SendMessageW(hwnd_, WM_COMMAND, IDM_UNDO, 0);
    SendMessageW(hwnd_, WM_COMMAND, IDM_UNDO, 0);
    check(b.text() == original && !b.is_modified(), "three undos restore the original (not modified)");
    for (int i = 0; i < 3; ++i) SendMessageW(hwnd_, WM_COMMAND, IDM_REDO, 0);
    check(b.line_text(99).rfind(u"line hell\U0001F60100099", 0) == 0 && b.is_modified(), "three redos");

    // 4. Enter keeps indentation; Ctrl-less Delete works.
    view_->GoToLine(1);
    type(u"    indented");
    type(u"\r");
    type(u"x");
    check(b.line_text(0) == u"    indented", "Enter splits the line at the caret");
    check(b.line_text(1).rfind(u"    xline 00000", 0) == 0, "new line copies the indentation");
    key(VK_BACK);
    key(VK_BACK);
    check(b.line_text(1).rfind(u"   line 00000", 0) == 0, "backspace run");

    // 5. Keystroke latency on a 1.2M-unit document (edit + full repaint).
    view_->GoToLine(10000);
    t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 200; ++i) {
        SendMessageW(view_->hwnd(), WM_CHAR, u'x', 0);
        UpdateWindow(view_->hwnd());
    }
    std::snprintf(line, sizeof line, "200 keystrokes with repaint: %.3f ms each", MsSince(t0) / 200);
    note(line);

    // 6. Save and reload: CRLF and content round-trip.
    path_ = dir + L"\\out.txt";
    check(Save(), "save");
    check(!b.is_modified(), "not modified after save");
    auto back = LoadText(path_, err);
    check(back && back->text == b.text() && back->crlf, "reloaded file matches the rope, CRLF kept");

    // 7. Find, history jump, invariants.
    t0 = std::chrono::steady_clock::now();
    check(view_->FindNext(u"LINE 19999", false, true), "case-insensitive find");
    std::snprintf(line, sizeof line, "find over whole document: %.1f ms", MsSince(t0));
    note(line);
    {
        const auto [s0, s1] = view_->selection();
        check(b.substring(s0, s1) == u"line 19999", "find selected the match");
    }
    const std::size_t versions = b.version_count();
    view_->Checkout(0);
    check(b.text() == original, "history jump to v0");
    view_->Checkout(versions - 1);
    check(b.version() == versions - 1, "history jump back to latest");
    check(rope::check_invariants(b.root(), b.leaf_size()).empty(), "rope invariants hold");

    // 8. Screenshot of the window for visual inspection.
    view_->GoToLine(100);
    Refresh();
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    check(Screenshot(dir + L"\\screenshot.bmp"), "screenshot");

    std::snprintf(line, sizeof line, "%d failure(s)\r\n", failures);
    log += line;
    WriteBytesAtomic(dir + L"\\self-test.log", log, err);
    view_->buffer().mark_saved();
    return failures == 0 ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    App app;
    g_app = &app;
    return app.Run(inst, show);
}
