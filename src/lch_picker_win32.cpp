// SPDX-License-Identifier: 0BSD
//
// lch_picker_win32.cpp — native multi-select map picker.
//
// Windows: a small modal window with a checkbox ListView (one row per candidate
// map), plus All / None / OK / Cancel.  Mirrors the patterns used by the
// generic-checksum config dialog: registered class, comctl32 ListView,
// thisModule(), parent-disable + manual modal loop, and — importantly — the
// same high-DPI handling (query the parent's DPI once, scale every coordinate
// and the font with MulDiv(v, dpi, 96), and activate Common-Controls v6 for the
// session so the controls are themed and correctly sized).  The host UI-plugin
// ABI doesn't hand invoke() a parent HWND, so we parent to the foreground/active
// window (invoke runs on the host UI thread, so that's the host window).
//
// Other platforms: a stub returning -1 so the core falls back to the active map.

#include "lch_picker.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>

#pragma comment(lib, "comctl32.lib")

namespace {

// Control ids.
enum { IDC_LIST = 1001, IDC_OK = 1002, IDC_CANCEL = 1003, IDC_ALL = 1004, IDC_NONE = 1005 };

struct PickState {
    const std::vector<std::string> *labels = nullptr;
    std::vector<char>              *checked = nullptr;
    UINT  dpi  = 96;
    HWND  list = nullptr;
    HFONT font = nullptr;
    bool  ok   = false;
    bool  done = false;
};

std::wstring toW(const std::string &s)
{
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

HINSTANCE thisModule()
{
    HMODULE h = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&thisModule), &h);
    return reinterpret_cast<HINSTANCE>(h);
}

// Effective DPI for a window: GetDpiForWindow (Win10 1607+, loaded dynamically)
// with a GetDeviceCaps(LOGPIXELSY) fallback.  96 = 100%, 192 = 200%.
UINT dpiForWindow(HWND hwnd)
{
    using GetDpiFn = UINT (WINAPI *)(HWND);
    if (HMODULE u = GetModuleHandleW(L"user32.dll"))
        if (auto fn = reinterpret_cast<GetDpiFn>(GetProcAddress(u, "GetDpiForWindow")))
            if (hwnd) { if (UINT d = fn(hwnd)) return d; }
    HDC dc = GetDC(hwnd);
    UINT dpi = 96;
    if (dc) { if (int v = GetDeviceCaps(dc, LOGPIXELSY)) dpi = (UINT)v; ReleaseDC(hwnd, dc); }
    return dpi;
}

HFONT makeUiFont(UINT dpi)
{
    LOGFONTW lf{};
    NONCLIENTMETRICSW ncm{}; ncm.cbSize = sizeof ncm;
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0))
        lf = ncm.lfMessageFont;
    if (lf.lfFaceName[0] == L'\0') lstrcpynW(lf.lfFaceName, L"Segoe UI", LF_FACESIZE);
    lf.lfHeight = -MulDiv(9, (int)dpi, 72);
    lf.lfWidth  = 0;
    return CreateFontIndirectW(&lf);
}

// Common-Controls v6 activation context (themes the ListView/buttons and gives
// them correct metrics), built from a temp manifest and kept active for the
// dialog session.  Self-contained (writes the manifest with WriteFile).
struct ComctlV6Scope {
    HANDLE    ctx    = INVALID_HANDLE_VALUE;
    ULONG_PTR cookie = 0;
    bool      active = false;

    ComctlV6Scope()
    {
        wchar_t dir[MAX_PATH] = L"", file[MAX_PATH] = L"";
        if (!GetTempPathW(MAX_PATH, dir)) return;
        if (!GetTempFileNameW(dir, L"lch", 0, file)) return;
        static const char *kManifest =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
            "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">\r\n"
            "  <dependency><dependentAssembly>\r\n"
            "    <assemblyIdentity type=\"win32\" name=\"Microsoft.Windows.Common-Controls\"\r\n"
            "      version=\"6.0.0.0\" processorArchitecture=\"*\"\r\n"
            "      publicKeyToken=\"6595b64144ccf1df\" language=\"*\"/>\r\n"
            "  </dependentAssembly></dependency>\r\n"
            "</assembly>\r\n";
        HANDLE h = CreateFileW(file, GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) { DeleteFileW(file); return; }
        DWORD wr = 0;
        const BOOL okw = WriteFile(h, kManifest, (DWORD)lstrlenA(kManifest), &wr, nullptr);
        CloseHandle(h);
        if (!okw) { DeleteFileW(file); return; }
        ACTCTXW ac{}; ac.cbSize = sizeof ac; ac.lpSource = file;
        ctx = CreateActCtxW(&ac);
        DeleteFileW(file);                 // parsed into memory by now
        if (ctx != INVALID_HANDLE_VALUE) active = (ActivateActCtx(ctx, &cookie) != FALSE);
    }
    ~ComctlV6Scope()
    {
        if (active) DeactivateActCtx(0, cookie);
        if (ctx != INVALID_HANDLE_VALUE) ReleaseActCtx(ctx);
    }
    ComctlV6Scope(const ComctlV6Scope &) = delete;
    ComctlV6Scope &operator=(const ComctlV6Scope &) = delete;
};

BOOL CALLBACK setFontCb(HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }

void readChecks(PickState *st)
{
    if (!st->labels || !st->checked || !st->list) return;
    const int n = (int)st->labels->size();
    st->checked->assign((size_t)n, 0);
    for (int i = 0; i < n; ++i)
        if (ListView_GetCheckState(st->list, i))
            (*st->checked)[(size_t)i] = 1;
}

void setAll(PickState *st, BOOL on)
{
    if (!st->list || !st->labels) return;
    const int n = (int)st->labels->size();
    for (int i = 0; i < n; ++i)
        ListView_SetCheckState(st->list, i, on);
}

LRESULT CALLBACK PickProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PickState *st = reinterpret_cast<PickState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CREATE: {
        auto *cs = reinterpret_cast<CREATESTRUCTW *>(lp);
        st = reinterpret_cast<PickState *>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        HINSTANCE hi = thisModule();
        const int dpi = (int)st->dpi;
        auto S = [&](int v) { return MulDiv(v, dpi, 96); };

        CreateWindowExW(0, L"STATIC",
            L"Tick the maps to drive simultaneously, then OK. "
            L"More maps = heavier overlay load (a qualitative stress test).",
            WS_CHILD | WS_VISIBLE | SS_LEFT, S(12), S(10), S(516), S(34), hwnd, nullptr, hi, nullptr);

        st->list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            S(12), S(50), S(516), S(300), hwnd, reinterpret_cast<HMENU>(IDC_LIST), hi, nullptr);
        ListView_SetExtendedListViewStyle(st->list,
            LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

        LVCOLUMNW col{}; col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        col.cx = S(490); col.iSubItem = 0;
        col.pszText = const_cast<LPWSTR>(L"Map");
        SendMessageW(st->list, LVM_INSERTCOLUMNW, 0, (LPARAM)&col);

        if (st->labels) {
            for (int i = 0; i < (int)st->labels->size(); ++i) {
                std::wstring w = toW((*st->labels)[(size_t)i]);
                LVITEMW it{}; it.mask = LVIF_TEXT; it.iItem = i; it.iSubItem = 0;
                it.pszText = w.data();
                SendMessageW(st->list, LVM_INSERTITEMW, 0, (LPARAM)&it);
            }
        }

        CreateWindowExW(0, L"BUTTON", L"All",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            S(12), S(362), S(70), S(26), hwnd, reinterpret_cast<HMENU>(IDC_ALL), hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"None",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            S(90), S(362), S(70), S(26), hwnd, reinterpret_cast<HMENU>(IDC_NONE), hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"OK",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            S(358), S(362), S(80), S(26), hwnd, reinterpret_cast<HMENU>(IDC_OK), hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"Cancel",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            S(448), S(362), S(80), S(26), hwnd, reinterpret_cast<HMENU>(IDC_CANCEL), hi, nullptr);

        st->font = makeUiFont(st->dpi);
        if (st->font) EnumChildWindows(hwnd, setFontCb, (LPARAM)st->font);
        return 0;
    }
    case WM_COMMAND: {
        if (!st) break;
        switch (LOWORD(wp)) {
        case IDC_ALL:    setAll(st, TRUE);  return 0;
        case IDC_NONE:   setAll(st, FALSE); return 0;
        case IDC_OK:     readChecks(st); st->ok = true;  st->done = true; return 0;
        case IDC_CANCEL: st->ok = false; st->done = true; return 0;
        default: break;
        }
        break;
    }
    case WM_CLOSE:
        if (st) { st->ok = false; st->done = true; }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int lchPickMaps(const std::vector<std::string> &labels, std::vector<char> &checked)
{
    ComctlV6Scope v6;   // themed common controls for this dialog session

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    PickState st;
    st.labels  = &labels;
    st.checked = &checked;

    const wchar_t *kClass = L"LchMapPickerWindow";
    HINSTANCE hi = thisModule();
    WNDCLASSW wc{};
    wc.lpfnWndProc   = PickProc;
    wc.hInstance     = hi;
    wc.lpszClassName = kClass;
    wc.hCursor       = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
    RegisterClassW(&wc);

    HWND parent = GetActiveWindow();
    st.dpi = dpiForWindow(parent);   // capture BEFORE create; WM_CREATE reads st.dpi

    const int winW = MulDiv(556, (int)st.dpi, 96);
    const int winH = MulDiv(440, (int)st.dpi, 96);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass, L"Live Cell Highlighter — choose maps",
        WS_POPUPWINDOW | WS_CAPTION | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, winW, winH, parent, nullptr, hi, &st);
    if (!hwnd) { UnregisterClassW(kClass, hi); return 0; }

    if (parent) {
        RECT pr, wr; GetWindowRect(parent, &pr); GetWindowRect(hwnd, &wr);
        const int w = wr.right - wr.left, h = wr.bottom - wr.top;
        SetWindowPos(hwnd, nullptr,
            pr.left + ((pr.right - pr.left) - w) / 2,
            pr.top  + ((pr.bottom - pr.top) - h) / 2,
            0, 0, SWP_NOSIZE | SWP_NOZORDER);
        EnableWindow(parent, FALSE);
    }

    MSG m;
    while (!st.done && GetMessageW(&m, nullptr, 0, 0))
        if (!IsDialogMessageW(hwnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }

    if (parent) { EnableWindow(parent, TRUE); SetActiveWindow(parent); }
    DestroyWindow(hwnd);
    if (st.font) DeleteObject(st.font);
    UnregisterClassW(kClass, hi);

    return st.ok ? 1 : 0;
}

#else  // ---- non-Windows: no native picker ---------------------------------

int lchPickMaps(const std::vector<std::string> &, std::vector<char> &)
{
    return -1;   // caller falls back to the active map
}

#endif
