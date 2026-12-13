#include "engine.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <windows.h>

#include <memory>
#include <string>

namespace {

constexpr UINT WM_APP_LOG = WM_USER + 1;
constexpr UINT WM_APP_STATUS = WM_USER + 2;

constexpr int ID_BTN_SWITCH = 101;
constexpr int ID_BTN_TOGGLE = 102;
constexpr int ID_BTN_CLEAR = 103;
constexpr int ID_CHK_AUTOSWITCH = 104;
constexpr int ID_LBL_STATUS = 105;
constexpr int ID_EDT_LOG = 106;
constexpr int ID_EDT_UPSTREAM = 107;
constexpr int ID_BTN_DETECT = 108;
constexpr int ID_BTN_APPLY = 109;
constexpr int ID_LBL_UPSTREAM = 110;
constexpr int HOTKEY_SWITCH_ID = 1;

HWND g_hwnd = nullptr;
HWND g_lblStatus = nullptr;
HWND g_btnSwitch = nullptr;
HWND g_btnToggle = nullptr;
HWND g_btnClear = nullptr;
HWND g_chkAuto = nullptr;
HWND g_edtLog = nullptr;
HWND g_edtUpstream = nullptr;
HWND g_lblUpstream = nullptr;
HWND g_btnDetect = nullptr;
HWND g_btnApply = nullptr;

HFONT g_fontUi = nullptr;
HFONT g_fontMono = nullptr;
HBRUSH g_brushBg = nullptr;
HBRUSH g_brushEdit = nullptr;

std::unique_ptr<OpenCodeEngine> g_engine;

void AppendLogText(const std::wstring& line) {
    if (!g_edtLog) return;
    int len = GetWindowTextLengthW(g_edtLog);
    if (len > 30000) {
        SetWindowTextW(g_edtLog, L"");
        len = 0;
    }
    SendMessageW(g_edtLog, EM_SETSEL, static_cast<WPARAM>(len), static_cast<LPARAM>(len));
    std::wstring withCrLf = line + L"\r\n";
    SendMessageW(g_edtLog, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(withCrLf.c_str()));
    SendMessageW(g_edtLog, EM_SCROLLCARET, 0, 0);
}

void PostLog(const std::wstring& msg) {
    if (!g_hwnd) return;
    auto* copy = new std::wstring(msg);
    if (!PostMessageW(g_hwnd, WM_APP_LOG, 0, reinterpret_cast<LPARAM>(copy))) {
        delete copy;
    }
}

void RefreshStatus() {
    if (!g_engine || !g_hwnd) return;
    EngineStatus st = g_engine->GetStatus();
    std::wstring proxyText = st.proxyActive ? L"Active (127.0.0.1:41987)" : L"Stopped";
    std::wstring ocText = st.serviceJsonWired ? L"Wired" : L"Direct";

    auto* statusStr = new std::wstring(
        L"Upstream: " + st.upstreamLabel + L"   |   Egress IP: " + st.egressIp +
        L"\r\nProxy: " + proxyText + L"   |   OpenCode: " + ocText
    );
    if (!PostMessageW(g_hwnd, WM_APP_STATUS, st.proxyActive ? 1 : 0, reinterpret_cast<LPARAM>(statusStr))) {
        delete statusStr;
    }
}

std::wstring GetUpstreamEditText() {
    if (!g_edtUpstream) return {};
    int len = GetWindowTextLengthW(g_edtUpstream);
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(g_edtUpstream, buf.data(), len + 1);
    buf.resize(static_cast<size_t>(len));
    return buf;
}

DWORD WINAPI DetectThreadProc(LPVOID) {
    if (g_engine) {
        std::wstring spec = g_engine->DetectUpstream();
        if (g_edtUpstream && !spec.empty()) {
            SetWindowTextW(g_edtUpstream, spec.c_str());
        }
        RefreshStatus();
    }
    return 0;
}

DWORD WINAPI ApplyThreadProc(LPVOID) {
    if (g_engine) {
        std::wstring spec = GetUpstreamEditText();
        g_engine->SetUpstream(spec);
        g_engine->TestUpstream(spec);
        RefreshStatus();
    }
    return 0;
}

void PostStatusRefreshRequest() {
    if (g_hwnd) {
        PostMessageW(g_hwnd, WM_APP_STATUS, 0, 0);
    }
}

DWORD WINAPI InitThreadProc(LPVOID) {
    if (g_engine) {
        g_engine->StartProtection();
        RefreshStatus();
    }
    return 0;
}

DWORD WINAPI ToggleThreadProc(LPVOID) {
    if (g_engine) {
        if (g_engine->IsProxyActive()) {
            g_engine->StopProtection();
        } else {
            g_engine->StartProtection();
        }
        RefreshStatus();
    }
    return 0;
}

DWORD WINAPI RefreshStatusThreadProc(LPVOID) {
    RefreshStatus();
    return 0;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_brushBg = CreateSolidBrush(RGB(21, 22, 25));
        g_brushEdit = CreateSolidBrush(RGB(31, 33, 38));
        g_fontUi = CreateFontW(18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fontMono = CreateFontW(16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

        g_lblStatus = CreateWindowExW(0, L"STATIC", L"Initializing OpenCode Unlimited...",
                                      WS_CHILD | WS_VISIBLE,
                                      16, 14, 548, 42, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_LBL_STATUS)),
                                      nullptr, nullptr);
        SendMessageW(g_lblStatus, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);

        g_btnSwitch = CreateWindowExW(0, L"BUTTON", L"Switch Fresh Address (Ctrl+Alt+H)",
                                      WS_CHILD | WS_VISIBLE,
                                      16, 66, 268, 36, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_SWITCH)),
                                      nullptr, nullptr);
        SendMessageW(g_btnSwitch, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);

        g_btnToggle = CreateWindowExW(0, L"BUTTON", L"Stop Protection",
                                      WS_CHILD | WS_VISIBLE,
                                      294, 66, 145, 36, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_TOGGLE)),
                                      nullptr, nullptr);
        SendMessageW(g_btnToggle, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);

        g_btnClear = CreateWindowExW(0, L"BUTTON", L"Clear Lockout",
                                     WS_CHILD | WS_VISIBLE,
                                     449, 66, 115, 36, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_CLEAR)),
                                     nullptr, nullptr);
        SendMessageW(g_btnClear, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);

        g_chkAuto = CreateWindowExW(0, L"BUTTON", L"Auto-Switch when Free Limit hits",
                                    WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                    16, 110, 320, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CHK_AUTOSWITCH)),
                                    nullptr, nullptr);
        SendMessageW(g_chkAuto, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);
        SendMessageW(g_chkAuto, BM_SETCHECK, BST_CHECKED, 0);

        g_lblUpstream = CreateWindowExW(0, L"STATIC", L"Upstream:",
                                        WS_CHILD | WS_VISIBLE,
                                        16, 142, 74, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_LBL_UPSTREAM)),
                                        nullptr, nullptr);
        SendMessageW(g_lblUpstream, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);

        g_edtUpstream = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"auto",
                                        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                        92, 140, 284, 26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_EDT_UPSTREAM)),
                                        nullptr, nullptr);
        SendMessageW(g_edtUpstream, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontMono), TRUE);

        g_btnDetect = CreateWindowExW(0, L"BUTTON", L"Detect",
                                      WS_CHILD | WS_VISIBLE,
                                      382, 138, 86, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_DETECT)),
                                      nullptr, nullptr);
        SendMessageW(g_btnDetect, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);

        g_btnApply = CreateWindowExW(0, L"BUTTON", L"Apply & Test",
                                     WS_CHILD | WS_VISIBLE,
                                     474, 138, 90, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_APPLY)),
                                     nullptr, nullptr);
        SendMessageW(g_btnApply, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);

        g_edtLog = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                   WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
                                   16, 176, 548, 222, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_EDT_LOG)),
                                   nullptr, nullptr);
        SendMessageW(g_edtLog, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontMono), TRUE);

        if (g_engine) {
            std::wstring spec = g_engine->GetUpstreamSpec();
            if (!spec.empty()) {
                SetWindowTextW(g_edtUpstream, spec.c_str());
            }
        }

        RegisterHotKey(hwnd, HOTKEY_SWITCH_ID, MOD_CONTROL | MOD_ALT, 'H');
        if (HANDLE h = CreateThread(nullptr, 0, InitThreadProc, nullptr, 0, nullptr)) {
            CloseHandle(h);
        }
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        HWND ctrl = reinterpret_cast<HWND>(lParam);
        COLORREF color = (ctrl == g_lblStatus) ? RGB(242, 179, 24) : RGB(235, 235, 238);
        SetTextColor(hdc, color);
        SetBkColor(hdc, RGB(21, 22, 25));
        return reinterpret_cast<LRESULT>(g_brushBg);
    }

    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, RGB(235, 235, 238));
        SetBkColor(hdc, RGB(31, 33, 38));
        return reinterpret_cast<LRESULT>(g_brushEdit);
    }

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (!g_engine) return 0;
        if (id == ID_BTN_SWITCH) {
            g_engine->SwitchFreshAddressAsync();
        } else if (id == ID_BTN_TOGGLE) {
            if (HANDLE h = CreateThread(nullptr, 0, ToggleThreadProc, nullptr, 0, nullptr)) {
                CloseHandle(h);
            }
        } else if (id == ID_BTN_CLEAR) {
            int cleared = g_engine->ClearLockout();
            PostLog(L"[*] Cleared " + std::to_wstring(cleared) + L" lockout entries from drafts.sqlite.");
        } else if (id == ID_CHK_AUTOSWITCH) {
            LRESULT checked = SendMessageW(g_chkAuto, BM_GETCHECK, 0, 0);
            g_engine->SetAutoSwitch(checked == BST_CHECKED);
        } else if (id == ID_BTN_DETECT) {
            if (HANDLE h = CreateThread(nullptr, 0, DetectThreadProc, nullptr, 0, nullptr)) {
                CloseHandle(h);
            }
        } else if (id == ID_BTN_APPLY) {
            if (HANDLE h = CreateThread(nullptr, 0, ApplyThreadProc, nullptr, 0, nullptr)) {
                CloseHandle(h);
            }
        }
        return 0;
    }

    case WM_HOTKEY: {
        if (wParam == HOTKEY_SWITCH_ID && g_engine) {
            PostLog(L"[*] Hotkey Ctrl+Alt+H pressed -> Switching fresh address...");
            g_engine->SwitchFreshAddressAsync();
        }
        return 0;
    }

    case WM_APP_LOG: {
        auto* line = reinterpret_cast<std::wstring*>(lParam);
        if (line) {
            AppendLogText(*line);
            delete line;
        }
        return 0;
    }

    case WM_APP_STATUS: {
        auto* statusStr = reinterpret_cast<std::wstring*>(lParam);
        if (!statusStr) {
            if (HANDLE h = CreateThread(nullptr, 0, RefreshStatusThreadProc, nullptr, 0, nullptr)) {
                CloseHandle(h);
            }
            return 0;
        }
        SetWindowTextW(g_lblStatus, statusStr->c_str());
        delete statusStr;
        SetWindowTextW(g_btnToggle, wParam ? L"Stop Protection" : L"Start Protection");
        return 0;
    }

    case WM_CLOSE: {
        UnregisterHotKey(hwnd, HOTKEY_SWITCH_ID);
        if (g_engine) {
            g_engine->StopProtection();
        }
        DestroyWindow(hwnd);
        return 0;
    }

    case WM_DESTROY: {
        if (g_fontUi) { DeleteObject(g_fontUi); g_fontUi = nullptr; }
        if (g_fontMono) { DeleteObject(g_fontMono); g_fontMono = nullptr; }
        if (g_brushBg) { DeleteObject(g_brushBg); g_brushBg = nullptr; }
        if (g_brushEdit) { DeleteObject(g_brushEdit); g_brushEdit = nullptr; }
        PostQuitMessage(0);
        return 0;
    }

    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    g_engine = std::make_unique<OpenCodeEngine>();
    g_engine->SetLogCallback(PostLog);
    g_engine->SetStatusCallback(PostStatusRefreshRequest);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(21, 22, 25));
    wc.lpszClassName = L"OpenCodeUnlimitedWnd";
    RegisterClassExW(&wc);

    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, 580, 414};
    AdjustWindowRect(&rc, style, FALSE);

    g_hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"OpenCode Unlimited",
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        rc.right - rc.left,
        rc.bottom - rc.top,
        nullptr,
        nullptr,
        hInstance,
        nullptr
    );
    if (!g_hwnd) {
        g_engine.reset();
        return 1;
    }

    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    ShowWindow(g_hwnd, nCmdShow);
    UpdateWindow(g_hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_engine.reset();
    return static_cast<int>(msg.wParam);
}
