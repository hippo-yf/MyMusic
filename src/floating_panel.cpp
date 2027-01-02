#include "app.h"
#include <algorithm>
#include <cmath>
#include <winrt/base.h>

namespace {
constexpr wchar_t panelClass[]=L"MyMusic.FloatingPanel";
}

bool App::movablePanel() const {
    return panel_==Panel::colors || panel_==Panel::fonts || panel_==Panel::eq || panel_==Panel::rate ||
           panel_==Panel::spectrum || panel_==Panel::hotkeys || panel_==Panel::listSettings || panel_>=Panel::confirm;
}

bool App::panelTitle(Point p,Hit target) const {
    return target.control==Control::panelBody && movablePanel() &&
           p.y<ui_.panel.top+(panel_==Panel::spectrum?34.f:46.f);
}

// Layout, hit tests and rendering always use the same logical coordinates.
// Only convert at the boundary of the floating window, using its own DPI.
Point App::inputPoint(HWND source,POINT pixel) const {
    if (source==window_) return {pixel.x/scale_,pixel.y/scale_};
    return {ui_.panel.left+pixel.x/floating_.scale,ui_.panel.top+pixel.y/floating_.scale};
}

void App::beginPanelDrag(HWND source,POINT pixel,Point point) {
    ClientToScreen(source,&pixel);
    floating_.start=pixel;
    floating_.grip={point.x-ui_.panel.left,point.y-ui_.panel.top};
    floating_.dragSource=source;
    pressed_=hover_={};
    cursor_={-1,-1};
    showTip_=false;
    KillTimer(window_,tipTimer);
    SetCapture(source);
    SetCursor(LoadCursorW(nullptr,IDC_SIZEALL));
}

void App::movePanel(HWND source,POINT pixel) {
    ClientToScreen(source,&pixel);
    if (!floating_.window) {
        if (std::abs(pixel.x-floating_.start.x)<3*scale_ &&
            std::abs(pixel.y-floating_.start.y)<3*scale_) return;
        if (!detachPanel(pixel)) {
            endPanelDrag();
            toast(L"无法创建浮窗，仍可在主窗口中使用");
        }
    } else placePanel(&pixel);
}

void App::endPanelDrag() {
    const auto source=floating_.dragSource;
    if (!source) return;
    floating_.dragSource=nullptr;
    if (GetCapture()==source) ReleaseCapture();
    if (floating_.window) placePanel();
    refresh();
}

void App::openFloating() {
    // Keep the previous location near the invoking control. Only the initial
    // center comes from the player, never the size of the tool window.
    POINT center{std::lround(ui_.panel.cx()*scale_),std::lround(ui_.panel.cy()*scale_)};
    ClientToScreen(window_,&center);
    if (mini_) {
        RECT owner{};
        MONITORINFO monitor{sizeof(monitor)};
        if (GetWindowRect(window_,&owner) &&
            GetMonitorInfoW(MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST),&monitor)) {
            const auto& work=monitor.rcWork;
            const auto above=owner.top-work.top,below=work.bottom-owner.bottom;
            const auto gap=std::lround(8*scale_);
            const auto height=std::lround((panel_==Panel::spectrum?Layout::spectrumPanelHeight:ui_.panel.height())*scale_);
            center.x=(owner.left+owner.right)/2;
            center.y=below>=height+gap || below>=above?owner.bottom+gap+height/2:owner.top-gap-height/2;
            center.y=std::clamp(center.y,work.top,work.bottom-1);
        }
    }
    if (!detachPanel(center) && mini_) {
        // The full inline fallback needs the normal player area.
        const auto requested=panel_;
        toggleMini();
        openPanel(requested);
    }
}

bool App::detachPanel(POINT screen) {
    const auto instance=GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc=floatingProc;
    wc.hInstance=instance;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.lpszClassName=panelClass;
    wc.style=CS_DBLCLKS;
    if (!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
    const auto host=CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED,panelClass,L"MyMusic",
        WS_POPUP,screen.x,screen.y,1,1,window_,nullptr,instance,this);
    if (!host) return false;
    floating_.window=host;
    if (edit_) {
        auto parent=editorParent();
        if (!parent || !SetParent(edit_,parent)) {
            DestroyWindow(host);
            if (GetCapture()==window_) ReleaseCapture();
            return false;
        }
    }
    layout();
    // layout() centers a new panel on the initial 1x1 window and fits it
    // to the work area. Only a drag needs to preserve a specific grip.
    if (floating_.dragSource) placePanel(&screen);
    // A new layered window has no backing image. Invalidating the hidden
    // HWND and calling UpdateWindow can leave it fully transparent until
    // the next input event. Publish the first frame before removing the inline one.
    if (!drawFloatingPanel()) {
        closeFloating();
        layout();
        return false;
    }
    if (IsWindowVisible(window_)) {
        ShowWindow(host,SW_SHOWNOACTIVATE);
        if (edit_) positionEditor();
    }
    InvalidateRect(window_,nullptr,FALSE);
    return true;
}

bool App::drawFloatingPanel() {
    try {
        Graphics::PanelFrame frame(g_,floating_.window,floating_.scale,ui_.panel);
        drawPanel();
        if (floating_.cursorInside) drawOverlay(true);
    } catch (const winrt::hresult_error&) {
        g_.releasePanel();
        return false;
    }
    return g_.presentPanel(floating_.window);
}

// UpdateLayeredWindow presents a single bitmap. Keep the native EDIT (and
// its caret, IME and selection) in a borderless owned window above it.
HWND App::editorParent() {
    if (!floating_.window) return window_;
    if (!floating_.editWindow)
        floating_.editWindow=CreateWindowExW(WS_EX_TOOLWINDOW,panelClass,L"",WS_POPUP|WS_CLIPCHILDREN,
            0,0,1,1,floating_.window,nullptr,GetModuleHandleW(nullptr),this);
    return floating_.editWindow;
}

void App::placePanel(const POINT* pointer,bool keepOrigin) {
    auto host=floating_.window;
    if (!host || floating_.adjusting) return;
    floating_.adjusting=true;
    bool moveOnly=pointer!=nullptr;
    // Moving between displays can change the DPI during SetWindowPos.
    // Keep the grabbed point under the mouse through that transition.
    for (int attempt=0;attempt<2;++attempt) {
        RECT old{};
        GetWindowRect(host,&old);
        const auto dpi=GetDpiForWindow(host);
        MONITORINFO monitor{sizeof(monitor)};
        const auto display=pointer?MonitorFromPoint(*pointer,MONITOR_DEFAULTTONEAREST):
                                   MonitorFromWindow(host,MONITOR_DEFAULTTONEAREST);
        const bool hasArea=GetMonitorInfoW(display,&monitor)!=FALSE;
        const auto& area=monitor.rcWork;
        float scale=dpi/96.f;
        if (hasArea) {
            // Even a large picker must fit on a small, high-DPI display.
            scale=std::min({scale,(area.right-area.left)/ui_.panel.width(),
                                  (area.bottom-area.top)/ui_.panel.height()});
        }
        floating_.scale=scale;
        const int w=std::lround(ui_.panel.width()*scale), h=std::lround(ui_.panel.height()*scale);
        const bool resize=w!=old.right-old.left || h!=old.bottom-old.top;
        if (resize) moveOnly=false;
        int x=keepOrigin?old.left:(old.left+old.right-w)/2;
        int y=keepOrigin?old.top:(old.top+old.bottom-h)/2;
        if (pointer) {
            x=pointer->x-std::lround(floating_.grip.x*scale);
            y=pointer->y-std::lround(floating_.grip.y*scale);
        } else if (hasArea) {
            x=std::clamp<int>(x,area.left,area.right-w);
            y=std::clamp<int>(y,area.top,area.bottom-h);
        }
        if (resize || x!=old.left || y!=old.top) {
            const UINT flags=SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER;
            SetWindowPos(host,nullptr,x,y,w,h,resize?flags:flags|SWP_NOSIZE);
        }
        if (resize) InvalidateRect(host,nullptr,FALSE);
        if (dpi==GetDpiForWindow(host)) break;
    }
    floating_.adjusting=false;
    if (edit_) positionEditor(moveOnly);
}

void App::closeFloating() {
    endPanelDrag();
    if (!floating_.window) return;
    // If rendering failed, keep the current panel and its editor usable inline.
    if (edit_ && GetParent(edit_)!=window_) SetParent(edit_,window_);
    DestroyWindow(floating_.window);
}

LRESULT CALLBACK App::floatingProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if (msg==WM_NCCREATE) {
        auto* info=reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(info->lpCreateParams));
    }
    auto* app=reinterpret_cast<App*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (app && app->floating_.editWindow==hwnd) {
        if (msg==WM_COMMAND || msg==WM_CTLCOLOREDIT || msg==editEnter || msg==editEsc || msg==WM_CLOSE)
            return SendMessageW(app->floating_.window,msg,wp,lp);
        if (msg==WM_NCDESTROY) app->floating_.editWindow=nullptr;
        return DefWindowProcW(hwnd,msg,wp,lp);
    }
    if (!app || app->floating_.window!=hwnd) return DefWindowProcW(hwnd,msg,wp,lp);
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd,&ps);
        const bool drawn=app->drawFloatingPanel();
        EndPaint(hwnd,&ps);
        if (!drawn) {
            if (app->mini_) app->toggleMini();
            app->closeFloating();
            app->layout();
            app->refresh();
        }
        return 0;
    }
    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        app->placePanel();
        InvalidateRect(hwnd,nullptr,FALSE);
        return 0;
    case WM_CLOSE:
        app->cancelPopup();
        return 0;
    case WM_NCDESTROY:
        app->g_.releasePanel();
        if (app->floating_.cursorInside) {
            app->cursor_={-1,-1};
            app->hover_={};
        }
        app->floating_={};
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        break;
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: case WM_MOUSEWHEEL:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_CAPTURECHANGED: case WM_CANCELMODE: case WM_SETCURSOR:
    case WM_COMMAND: case WM_CTLCOLOREDIT: case WM_KEYDOWN: case WM_APPCOMMAND:
    case WM_SYSKEYDOWN: case WM_SYSCHAR: case WM_KEYUP: case WM_SYSKEYUP: case WM_KILLFOCUS:
    case editEnter: case editEsc:
        return app->handle(msg,wp,lp,hwnd);
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
