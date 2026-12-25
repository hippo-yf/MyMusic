// Copyright (C) 2026 Hippo-yf
// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include <algorithm>
#include <shellapi.h>
#include <dwmapi.h>
#include <winrt/base.h>

static int run(HINSTANCE instance, int show) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = instance;
    wc.lpfnWndProc = playerWindowProc;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hIconSm=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(101),IMAGE_ICON,
                                           GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),LR_SHARED));
    wc.lpszClassName = L"MyMusic.LocalPlayer";
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    if (!RegisterClassExW(&wc)) return 1;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    const int dpi = GetDpiForSystem();
    const int width = MulDiv(856, dpi, 96);
    const int height = std::min<int>(MulDiv(640, dpi, 96),area.bottom-area.top);
    HWND window = CreateWindowExW(WS_EX_ACCEPTFILES, wc.lpszClassName, L"MyMusic",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, (area.left+area.right-width)/2, (area.top+area.bottom-height)/2,
        width, height, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    MARGINS margins{0,0,1,0};
    DwmExtendFrameIntoClientArea(window, &margins);
    App app(window,{wc.hIconSm,wc.hIcon});
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));
    SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOACTIVATE |
                 SWP_NOZORDER | SWP_NOSIZE | SWP_NOMOVE);
    Paths files;
    int argc{};
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::error_code ec;
            auto path = std::filesystem::absolute(argv[i], ec);
            if (!ec) files.push_back(std::move(path));
        }
        LocalFree(argv);
    }
    app.start(std::move(files));
    ShowWindow(window, app.initialShow(show));
    UpdateWindow(window);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    try {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        int result = run(instance, show);
        winrt::uninit_apartment();
        return result;
    } catch (const winrt::hresult_error& e) {
        MessageBoxW(nullptr, e.message().c_str(), L"MyMusic", MB_OK | MB_ICONERROR);
        return 1;
    }
}
