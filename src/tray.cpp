#include "app.h"
#include <shellapi.h>
#include <windowsx.h>

bool App::notifyTray(HWND window,HICON icon,DWORD action) {
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd=window;
    data.uID=1;
    if (action==NIM_DELETE) return Shell_NotifyIconW(NIM_DELETE,&data)!=FALSE;
    data.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP|NIF_SHOWTIP;
    data.uCallbackMessage=trayMessage;
    data.hIcon=icon;
    wcscpy_s(data.szTip,L"MyMusic");
    if (action==NIM_MODIFY && Shell_NotifyIconW(NIM_MODIFY,&data)) return true;
    // Explorer may have restarted while the window was hidden.
    if (!Shell_NotifyIconW(NIM_ADD,&data)) return false;
    data.uVersion=NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION,&data);
    return true;
}

bool App::publishTrayIcon() {
    auto icon=icons_[ICON_SMALL]?icons_[ICON_SMALL]:classIcons_[ICON_SMALL];
    if (!icon) icon=LoadIconW(nullptr,IDI_APPLICATION);
    return trayNotify_(window_,icon,inTray_?NIM_MODIFY:NIM_ADD);
}

void App::removeTrayIcon() {
    if (!inTray_) return;
    inTray_=false;
    RemovePropW(window_,L"MyMusic.InTray");
    trayNotify_(window_,nullptr,NIM_DELETE);
}

void App::hideToTray() {
    if (closing_ || inTray_) return;
    // Keep a reachable taskbar button if there is no notification area.
    if (!publishTrayIcon()) {
        ShowWindow(window_,SW_MINIMIZE);
        return;
    }
    inTray_=true;
    if (IsWindowVisible(window_)) restoreMax_=IsZoomed(window_)!=FALSE;
    // The portable build helper also supports windows launched silently.
    // Only a hidden player with this property should restart in the tray.
    SetPropW(window_,L"MyMusic.InTray",reinterpret_cast<HANDLE>(TRUE));
    if (recordingKey_>=0) cancelRecording();
    cancelPress();
    hover_={};
    showTip_=showWheelVolume_=false;
    KillTimer(window_,tipTimer);
    stopLyricHeader();
    syncPlaybackTimers(true);
    if (floating_.editWindow) ShowWindow(floating_.editWindow,SW_HIDE);
    if (floating_.window) ShowWindow(floating_.window,SW_HIDE);
    ShowWindow(window_,SW_HIDE);
}

void App::restorePlayer() {
    if (closing_) return;
    const bool hidden=inTray_;
    if (hidden) removeTrayIcon();
    if (IsIconic(window_)) ShowWindow(window_,SW_RESTORE);
    else if (hidden) ShowWindow(window_,restoreMax_ && !mini_?SW_SHOWMAXIMIZED:SW_SHOW);
    if (hidden) {
        if (floating_.window) {
            ShowWindow(floating_.window,SW_SHOWNOACTIVATE);
            if (edit_) positionEditor();
        }
        syncSpectrum();
        refresh();
    }
    if (IsWindowVisible(window_)) SetForegroundWindow(window_);
}

void App::trayEvent(WPARAM position,LPARAM event) {
    if (!inTray_ || closing_) return;
    const auto code=LOWORD(event);
    if (code==NIN_SELECT || code==NIN_KEYSELECT || code==WM_LBUTTONUP) {
        restorePlayer();
        return;
    }
    // Version 4 supplies screen coordinates with WM_CONTEXTMENU. A legacy
    // callback reports the icon ID in wParam and only sends WM_RBUTTONUP.
    if (code!=WM_CONTEXTMENU && !(code==WM_RBUTTONUP && !HIWORD(event))) return;
    POINT p{GET_X_LPARAM(position),GET_Y_LPARAM(position)};
    if (!HIWORD(event) || (p.x==-1 && p.y==-1)) GetCursorPos(&p);
    HMENU menu=CreatePopupMenu();
    if (!menu) return;
    constexpr UINT show=1,quit=2;
    AppendMenuW(menu,MF_STRING,show,L"显示 MyMusic");
    SetMenuDefaultItem(menu,show,FALSE);
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,quit,L"退出 MyMusic");
    SetForegroundWindow(window_);
    const auto command=TrackPopupMenu(menu,TPM_RIGHTBUTTON|TPM_RETURNCMD|TPM_NONOTIFY,
                                      p.x,p.y,0,window_,nullptr);
    DestroyMenu(menu);
    PostMessageW(window_,WM_NULL,0,0);
    if (command==show) restorePlayer();
    if (command==quit) PostMessageW(window_,WM_CLOSE,0,0);
}
