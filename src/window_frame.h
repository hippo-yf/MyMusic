#pragma once
#include <windows.h>
#include <dwmapi.h>

struct PlayerFrameResult {
    HRESULT extension, corners, border;
};

inline PlayerFrameResult configurePlayerFrame(HWND window) {
#ifndef DWMWA_COLOR_NONE
    // Windows 10 SDKs predate these Windows 11 DWM constants.
    constexpr DWORD DWMWA_WINDOW_CORNER_PREFERENCE=33, DWMWA_BORDER_COLOR=34;
    constexpr DWORD DWMWCP_ROUND=2;
    constexpr COLORREF DWMWA_COLOR_NONE=0xFFFFFFFEu;
#endif
    // Keep the original frame extension for the native shadow. Our custom
    // caption can prevent automatic rounding, so request it independently
    // of the visible outline. DWM handles maximizing and snapping.
    constexpr MARGINS margins{0,0,1,0};
    constexpr auto rounded=DWMWCP_ROUND;
    constexpr COLORREF none=DWMWA_COLOR_NONE;
    return {
        DwmExtendFrameIntoClientArea(window,&margins),
        DwmSetWindowAttribute(window,DWMWA_WINDOW_CORNER_PREFERENCE,&rounded,sizeof(rounded)),
        DwmSetWindowAttribute(window,DWMWA_BORDER_COLOR,&none,sizeof(none))
    };
}
