// CTest runs offscreen. Only --desktop may display a window and move the pointer.
#include "app.h"
#include "window_frame.h"
#include <shellapi.h>
#include <winrt/base.h>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

static void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Simulate a monitor with no space reserved for the taskbar, independent of
// the user's work area. Keep the real window procedure and maximize/restore.
static LRESULT CALLBACK offscreenProc(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam) {
    if (message==WM_WINDOWPOSCHANGING) {
        auto& flags=reinterpret_cast<WINDOWPOS*>(lParam)->flags;
        flags=(flags&~SWP_SHOWWINDOW)|SWP_NOACTIVATE;
    }
    const auto result=playerWindowProc(hwnd,message,wParam,lParam);
    if (message==WM_GETMINMAXINFO) {
        auto& sizing=*reinterpret_cast<MINMAXINFO*>(lParam);
        sizing.ptMaxPosition={0,0};
        sizing.ptMaxSize={GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
    }
    return result;
}

static bool idleDesktop() {
    LASTINPUTINFO input{sizeof(input)};
    const auto limit=GetTickCount64()+6000;
    while (GetTickCount64()<limit) {
        if (GetLastInputInfo(&input) && GetTickCount()-input.dwTime>=1500 &&
            !((GetAsyncKeyState(VK_LBUTTON)|GetAsyncKeyState(VK_RBUTTON))&0x8000)) return true;
        Sleep(100);
    }
    return false;
}

class ViewTest {
    App app;
    HWND previous{};
    POINT original{},last{};
    bool moved=false;

    bool ownsCursor() const {
        POINT current{};
        return GetCursorPos(&current) && current.x==last.x && current.y==last.y;
    }
    void moveTo(POINT p) {
        require(!moved || ownsCursor(),"pointer moved during the test");
        require(SetCursorPos(p.x,p.y),"cannot move the pointer on this desktop");
        moved=true;
        last=p;
        require(ownsCursor(),"desktop did not accept the requested pointer position");
    }
    void waitAt(POINT probe,HWND expected,const char* failure) {
        // Wait through Explorer's animation. A hidden taskbar can still have
        // WS_VISIBLE and own the very last pixel of the screen.
        const auto deadline=GetTickCount64()+4500;
        ULONGLONG since=0;
        while (GetTickCount64()<deadline) {
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                require(msg.message!=WM_QUIT,"test window closed");
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            require(ownsCursor(),"pointer moved during the test");
            auto now=GetTickCount64();
            if (GetForegroundWindow()==app.window_ && GetAncestor(WindowFromPoint(probe),GA_ROOT)==expected) {
                if (!since) since=now;
                if (now-since>=250) return;
            } else since=0;
            MsgWaitForMultipleObjectsEx(0,nullptr,20,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        }
        require(GetForegroundWindow()==app.window_,"test player was not the foreground window");
        throw std::runtime_error(failure);
    }

public:
    explicit ViewTest(HWND hwnd):app(hwnd) {
        // Use a separate empty player even when the user's player is running.
        app.statePath_.clear();
    }
    ~ViewTest() {
        if (moved && ownsCursor()) SetCursorPos(original.x,original.y);
        if (previous && GetForegroundWindow()==app.window_ && IsWindow(previous)) SetForegroundWindow(previous);
        DestroyWindow(app.window_);
    }
    void run(HWND taskbar,const MONITORINFO& screen) {
        const auto hwnd=app.window_;
        const auto setup=configurePlayerFrame(hwnd);
        require(SUCCEEDED(setup.extension),"keep the original DWM frame extension");
#ifdef DWMWA_COLOR_NONE
        // Both preferences are write-only. Probe for the Windows 11
        // frame attributes before checking the results of the two setters.
        UINT thickness{};
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd,DWMWA_VISIBLE_FRAME_BORDER_THICKNESS,&thickness,sizeof(thickness)))) {
            require(SUCCEEDED(setup.corners),"DWM must accept native rounded player corners");
            require(SUCCEEDED(setup.border),"DWM must accept a hidden player border");
        }
#endif
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        SetWindowPos(hwnd,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOSIZE|SWP_NOMOVE);
        app.start({});
        if (!taskbar) {
            RECT client{};
            GetClientRect(hwnd,&client);
            auto hit=[&](LONG x,LONG y) {
                POINT p{x,y};
                ClientToScreen(hwnd,&p);
                return SendMessageW(hwnd,WM_NCHITTEST,0,MAKELPARAM(p.x,p.y));
            };
            const LONG right=client.right-1,bottom=client.bottom-1;
            require((GetWindowLongPtrW(hwnd,GWL_STYLE)&WS_THICKFRAME) &&
                    hit(1,bottom/2)==HTLEFT && hit(right,bottom/2)==HTRIGHT &&
                    hit(right/2,1)==HTTOP && hit(right/2,bottom)==HTBOTTOM &&
                    hit(1,1)==HTTOPLEFT && hit(right,1)==HTTOPRIGHT &&
                    hit(1,bottom)==HTBOTTOMLEFT && hit(right,bottom)==HTBOTTOMRIGHT,
                    "borderless player must resize from all edges and corners");
            const auto& ui=app.ui_;
            const auto gap=(ui[Control::about].right+ui[Control::theme].left)/2;
            require(hit(std::lround(gap*app.scale_),std::lround(ui[Control::theme].cy()*app.scale_))==HTCAPTION,
                    "borderless player must retain a draggable title area");
            RECT mini{},restored{};
            app.toggleMini();
            require(app.isMini() && GetClientRect(hwnd,&mini) &&
                    mini.right==std::lround(Layout::miniWidth*app.scale_) &&
                    mini.bottom==std::lround(Layout::miniHeight*app.scale_),
                    "the native player frame must leave the full mini layout available");
            app.toggleMini();
            require(!app.isMini() && GetClientRect(hwnd,&restored) && EqualRect(&client,&restored) &&
                    !(GetWindowLongPtrW(hwnd,GWL_STYLE)&WS_CAPTION),
                    "returning from mini must preserve the client area without a system caption");
        }
        if (taskbar) {
            previous=GetForegroundWindow();
            require(GetCursorPos(&original),"cannot read cursor position");
            ShowWindow(hwnd,SW_SHOWNORMAL);
        }
        app.click({Control::maximize});

        const auto& r=screen.rcMonitor;
        const LONG x=r.left+(r.right-r.left)*3/4;
        const POINT away{x,(r.top+r.bottom)/2},edge{x,r.bottom-1},probe{x,r.bottom-12};
        auto checkMaximized=[&] {
            RECT frame{};
            const RECT& expected=taskbar?screen.rcWork:screen.rcMonitor;
            require(IsZoomed(hwnd) && !IsIconic(hwnd) && GetWindowRect(hwnd,&frame) &&
                    EqualRect(&frame,&expected) && PtInRect(&frame,probe),"player must fill the work area");
            require(GetPropW(hwnd,L"NonRudeHWND")==reinterpret_cast<HANDLE>(TRUE) &&
                    !(GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST),
                    "monitor-sized player must allow Explorer to reveal the taskbar");
            if (!taskbar) {
                require(!IsWindowVisible(hwnd),"offscreen player must stay hidden");
                return;
            }
            SetForegroundWindow(hwnd);
            moveTo(away);
            waitAt(probe,hwnd,"foreground player did not cover the hidden taskbar");
            moveTo(edge);
            waitAt(probe,taskbar,"bottom edge did not reveal the taskbar over the player");
            moveTo(away);
            waitAt(probe,hwnd,"taskbar did not hide after the pointer left");
        };
        checkMaximized();
        if (taskbar) std::cout<<"Taskbar revealed and hidden over maximized player\n";
        app.click({Control::minimize});
        require(IsIconic(hwnd),"player did not minimize");
        SendMessageW(hwnd,WM_SYSCOMMAND,SC_RESTORE,0);
        checkMaximized();
        if (taskbar) std::cout<<"Taskbar revealed and hidden again after restore\n";
    }
};

int main(int argc,char** argv) try {
    const bool desktop=argc==2 && std::string_view(argv[1])=="--desktop";
    require(argc==1 || desktop,"usage: taskbar_tests [--desktop]");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND bar{};
    if (desktop) {
        bar=FindWindowW(L"Shell_TrayWnd",nullptr);
        APPBARDATA data{sizeof(data)};
        if (!bar || !(SHAppBarMessage(ABM_GETSTATE,&data)&ABS_AUTOHIDE) ||
            !SHAppBarMessage(ABM_GETTASKBARPOS,&data) || data.uEdge!=ABE_BOTTOM) {
            std::cout<<"Requires an interactive desktop with a bottom auto-hide taskbar\n";
            return 77;
        }
        if (!idleDesktop()) {
            std::cout<<"Desktop in use, leaving the pointer alone\n";
            return 77;
        }
    }
    MONITORINFO screen{sizeof(screen)};
    require(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&screen),"read primary monitor");
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    WNDCLASSW wc{};
    wc.style=CS_HREDRAW|CS_VREDRAW|CS_DBLCLKS;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpfnWndProc=desktop?playerWindowProc:offscreenProc;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.lpszClassName=L"MyMusic.TaskbarTest";
    require(RegisterClassW(&wc),"register test window");
    HWND hwnd=CreateWindowExW(WS_EX_ACCEPTFILES,wc.lpszClassName,L"MyMusic 任务栏测试",
                              WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,0,0,856,584,nullptr,nullptr,wc.hInstance,nullptr);
    require(hwnd,"create test window");
    ViewTest(hwnd).run(bar,screen);
    winrt::uninit_apartment();
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
} catch (const winrt::hresult_error& e) {
    std::cerr<<winrt::to_string(e.message())<<'\n';
    return 1;
}
