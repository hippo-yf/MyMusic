// Copyright (C) 2026 Hippo-yf
// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "window_frame.h"
#include <algorithm>
#include <shellapi.h>
#include <shobjidl.h>
#include <winrt/base.h>

static constexpr wchar_t playerClass[]=L"MyMusic.LocalPlayer";

static Paths arguments(bool& tray) {
    Paths files;
    int argc{};
    auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if (argv) {
        for (int i=1;i<argc;++i) {
            if (!*argv[i]) continue;
            if (argc==2 && !wcscmp(argv[i],L"--tray")) {tray=true;continue;}
            std::error_code ec;
            // A running player may have a different working directory.
            auto path=std::filesystem::absolute(argv[i],ec);
            if (!ec) files.push_back(path.lexically_normal());
        }
        LocalFree(argv);
    }
    return files;
}

static int run(HINSTANCE instance, int show, Paths files,bool tray) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = instance;
    wc.lpfnWndProc = playerWindowProc;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hIconSm=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(101),IMAGE_ICON,
                                           GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),LR_SHARED));
    wc.lpszClassName = playerClass;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    if (!RegisterClassExW(&wc)) return 1;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    const int dpi = GetDpiForSystem();
    const int width = MulDiv(Layout::defaultWidth, dpi, 96);
    const int height = std::min<int>(MulDiv(Layout::defaultHeight, dpi, 96),area.bottom-area.top);
    HWND window = CreateWindowExW(WS_EX_ACCEPTFILES, wc.lpszClassName, L"MyMusic",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, (area.left+area.right-width)/2, (area.top+area.bottom-height)/2,
        width, height, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    configurePlayerFrame(window);
    App app(window,{wc.hIconSm,wc.hIcon});
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));
    SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOACTIVATE |
                 SWP_NOZORDER | SWP_NOSIZE | SWP_NOMOVE);
    app.start(std::move(files));
    app.enablePlaybackHotkeys();
    ShowWindow(window,tray?SW_HIDE:app.initialShow(show));
    if (tray) app.hideToTray();
    UpdateWindow(window);
    winrt::handle frameTimer{CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                  TIMER_MODIFY_STATE|SYNCHRONIZE)};
    MSG msg{};
    while (app.nextMessage(msg,frameTimer.get())) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    try {
        bool tray=false;
        auto files=arguments(tray);
        winrt::handle lock{CreateMutexW(nullptr,FALSE,L"Local\\MyMusic.LocalPlayer")};
        if (!lock) return 1;
        std::wstring payload;
        for (const auto& file:files) {
            payload+=file.native();
            payload.push_back(L'\0');
        }
        COPYDATASTRUCT data{App::launchTag,static_cast<DWORD>(payload.size()*sizeof(wchar_t)),payload.data()};
        // Wait for the first instance to finish initializing, or take over
        // ownership if it exits while we are waiting for its window.
        const auto deadline=GetTickCount64()+10000;
        for (;;) {
            DWORD state=WaitForSingleObject(lock.get(),30);
            if (state==WAIT_OBJECT_0 || state==WAIT_ABANDONED) break;
            if (state!=WAIT_TIMEOUT || GetTickCount64()>=deadline) return 1;
            auto window=FindWindowW(playerClass,nullptr);
            if (!window) continue;
            DWORD pid{};
            GetWindowThreadProcessId(window,&pid);
            if (pid) AllowSetForegroundWindow(pid);
            DWORD_PTR accepted{};
            if (SendMessageTimeoutW(window,WM_COPYDATA,0,reinterpret_cast<LPARAM>(&data),
                                    SMTO_ABORTIFHUNG|SMTO_BLOCK|SMTO_ERRORONEXIT,10000,&accepted) && accepted)
                return 0;
        }
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        // Avoid Explorer matching a portable copy to a shortcut's static icon.
        // Keep the same taskbar identity across upgrades and theme changes.
        SetCurrentProcessExplicitAppUserModelID(L"HippoYf.MyMusic");
        int result = run(instance,show,std::move(files),tray);
        winrt::uninit_apartment();
        ReleaseMutex(lock.get());
        return result;
    } catch (const winrt::hresult_error& e) {
        MessageBoxW(nullptr, e.message().c_str(), L"MyMusic", MB_OK | MB_ICONERROR);
        return 1;
    }
}
