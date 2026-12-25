#include "app.h"
#include <windowsx.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <winrt/base.h>

LRESULT App::handle(UINT message,WPARAM wParam,LPARAM lParam,HWND source) {
    if (!source) source=window_;
    const bool onFloating=source!=window_;
    static const UINT taskbarReady=RegisterWindowMessageW(L"TaskbarButtonCreated");
    if (!onFloating && taskbarReady && message==taskbarReady && !closing_) {
        // Explorer can recreate the taskbar after the window received its icons.
        publishWindowIcons();
        return 0;
    }
    const POINT pixel{GET_X_LPARAM(lParam),GET_Y_LPARAM(lParam)};
    auto point=[&]{return inputPoint(source,pixel);};
    auto targetAt=[&]{return hit(point(),onFloating);};
    auto closeEmptySearch=[&] {
        if (!onFloating && ui_.hasList() && searchEdit_ && !filter_.active()) closeSearch();
    };
    switch (message) {
    case WM_NCHITTEST: return nonClient(lParam);
    case WM_NCLBUTTONDOWN:
        // Empty header space doubles as the window's drag area.
        if (wParam==HTCAPTION) closeEmptySearch();
        break;
    case WM_NCLBUTTONDBLCLK:
        if (mini_ && wParam == HTCAPTION) { toggleMini(); return 0; }
        break;
    case WM_NCRBUTTONUP:
        if (wParam==HTCAPTION) {
            POINT p{GET_X_LPARAM(lParam),GET_Y_LPARAM(lParam)};
            ScreenToClient(window_,&p);
            windowMenu({p.x/scale_,p.y/scale_});
            return 0;
        }
        break;
    case WM_SYSCOMMAND:
        if ((wParam&0xfff0)==SC_KEYMENU && lParam==VK_SPACE) {
            windowMenu({12,40});
            return 0;
        }
        if (mini_ && (wParam & 0xfff0) == SC_MAXIMIZE) { toggleMini(); return 0; }
        break;
    case WM_SIZE:
        syncPlaybackTimers(wParam==SIZE_MINIMIZED);
        if (wParam==SIZE_MINIMIZED) return 0;
        layout();
        refresh();
        return 0;
    case WM_DPICHANGED: {
        scale_ = HIWORD(wParam)/96.f;
        updateWindowIcons(HIWORD(wParam));
        const auto& r = *reinterpret_cast<RECT*>(lParam);
        SetWindowPos(window_, nullptr, r.left, r.top, r.right-r.left, r.bottom-r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        refresh();
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(window_, &ps);
        if (!IsIconic(window_)) draw(ps.rcPaint);
        EndPaint(window_, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            if (floating_.dragSource) {
                SetCursor(LoadCursorW(nullptr,IDC_SIZEALL));
                return TRUE;
            }
            if (drag_.active()) {
                SetCursor(LoadCursorW(nullptr,drag_.target.slot.valid()?IDC_SIZEALL:IDC_NO));
                return TRUE;
            }
            auto pos=GetMessagePos();
            POINT here{GET_X_LPARAM(pos),GET_Y_LPARAM(pos)};
            ScreenToClient(source,&here);
            const auto location=inputPoint(source,here);
            const auto target=hit(location,onFloating);
            auto h=target.control;
            SetCursor(LoadCursorW(nullptr,panelTitle(location,target)?IDC_SIZEALL:
                      h==Control::infoLine?IDC_IBEAM:
                      h==Control::splitter || pressed_.control==Control::splitter?IDC_SIZEWE:
                      h==Control::none || h==Control::panelBody?IDC_ARROW:IDC_HAND));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: {
        if (floating_.dragSource==source) {movePanel(source,pixel);return 0;}
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, source, 0};
        TrackMouseEvent(&track);
        mouseMove(point(),onFloating);
        return 0;
    }
    case WM_MOUSELEAVE:
        volumeWheelRemainder_=0;
        if (drag_.active() || floating_.dragSource || onFloating!=floating_.cursorInside) return 0;
        floating_.cursorInside=false;
        hover_ = {};
        showTip_ = false;
        cursor_ = {-1,-1};
        KillTimer(window_, tipTimer);
        refreshSurface(onFloating);
        return 0;
    case WM_LBUTTONDBLCLK: {
        auto target=targetAt();
        if (target.control==Control::browseEntry) {
            auto& entry=picker_.entries[target.index];
            if (entry.folder) navigate(entry.path);
            else {picker_.selected={target.index};choosePaths();}
            return 0;
        }
        if (target.control==Control::splitter) {lib_.session.split=.45f;layout();refresh();return 0;}
        if (target.control==Control::band) {
            auto reset=lib_.gains;
            reset[target.index]=0;
            setBands(reset);
            return 0;
        }
        return handle(WM_LBUTTONDOWN,wParam,lParam,source);
    }
    case WM_LBUTTONDOWN: {
        if (panelTitle(point(),targetAt())) {
            beginPanelDrag(source,pixel,point());
            return 0;
        }
        SetFocus(source);
        focus_ = {};
        if (!floating_.window && panel_!=Panel::none && !ui_.panel.contains(point())) {
            if (panel_>=Panel::commands || panel_==Panel::colors || panel_==Panel::eq) {
                auto control=hit(point()).control;
                bool toolbar=control==Control::theme || control==Control::appearance || control==Control::equalizer ||
                             control==Control::playlist;
                bool passThrough=panel_<Panel::commands && toolbar;
                bool same=(panel_==Panel::colors && control==Control::theme) ||
                          (panel_==Panel::eq && control==Control::equalizer);
                cancelPopup();
                if (!passThrough || same) return 0;
            }
            auto c = hit(point()).control;
            if (c != Control::speed && c != Control::theme && c != Control::equalizer && c!=Control::sound && c!=Control::visualizer)
                openPanel(Panel::none);
        }
        pressed_=targetAt();
        if (pressed_.control==Control::infoLine) info_.anchor=info_.caret=info_.position(point());
        drag_.origin=point();
        showTip_ = false;
        KillTimer(window_,tipTimer);
        if (pressed_.control==Control::none) {
            closeEmptySearch();
            refresh();
            return 0;
        }
        SetCapture(source);
        if (pressed_.control==Control::browseScroll) {
            auto thumb=picker_.thumb(ui_.browser);
            picker_.grab=thumb.contains(point())?point().y-thumb.top:thumb.height()/2;
        }
        if (pressed_.control == Control::scrollbar) {
            auto thumb = scrollThumb();
            scrollGrab_ = thumb.contains(point()) ? point().y - thumb.top : thumb.height()/2;
        }
        mouseMove(point(),onFloating);
        refresh();
        return 0;
    }
    case WM_LBUTTONUP: {
        if (floating_.dragSource==source) {
            movePanel(source,pixel);
            endPanelDrag();
            return 0;
        }
        if (drag_.active() || pressed_.control==Control::row || pressed_.control==Control::group) {
            mouseMove(point(),onFloating);
            if (drag_.active()) {endDrag(true);return 0;}
        }
        auto action = pressed_;
        if (action.control == Control::volume || action.control == Control::rateSlider || action.control==Control::infoLine ||
            action.control == Control::spectrumSlider || action.control == Control::spectrumHeight ||
            action.control == Control::spectrumWidth ||
            action.control == Control::band || action.control == Control::scrollbar ||
            action.control==Control::splitter || action.control==Control::browseScroll)
            mouseMove(point(),onFloating);
        pressed_ = {};
        if (GetCapture()==source) ReleaseCapture();
        mouseMove(point(),onFloating);
        if (action.control == Control::seek) seek(seekTarget(point().x));
        else if (action == hover_) click(action);
        refresh();
        return 0;
    }
    case WM_CANCELMODE:
        if (floating_.dragSource==source) endPanelDrag();
        if (drag_.active()) endDrag(false);
        break;
    case WM_CAPTURECHANGED:
        if (floating_.dragSource==source) endPanelDrag();
        if (drag_.active()) endDrag(false);
        pressed_ = {};
        refresh();
        return 0;
    case WM_MOUSEWHEEL: {
        const int ticks=GET_WHEEL_DELTA_WPARAM(wParam);
        const float delta=ticks/float(WHEEL_DELTA);
        if (floating_.dragSource) return 0;
        POINT p=pixel;
        ScreenToClient(source,&p);
        const auto pos=inputPoint(source,p);
        const auto control=hit(pos,onFloating);
        const bool panelInput=onFloating==bool(floating_.window);
        const auto keys=GET_KEYSTATE_WPARAM(wParam);
        const bool shifted=(keys&MK_SHIFT) && (control.control==Control::lyric ||
                           control.control==Control::visualizer || control.control==Control::speed);
        const bool timing=(keys&MK_CONTROL) && control.control==Control::lyric;
        const bool overPanel=panelInput && panel_!=Panel::none && ui_.panel.contains(pos);
        const bool left=pos.x>=0 && pos.x<ui_.split && pos.y>=0 && pos.y<ui_.height;
        if (!drag_.active() && (!panelInput || panel_<Panel::commands) && !shifted && !timing &&
            (overPanel?panel_==Panel::volume:left)) {
            // Precision wheels and touchpads can deliver a notch in fragments.
            volumeWheelRemainder_+=ticks;
            const int steps=volumeWheelRemainder_/WHEEL_DELTA;
            volumeWheelRemainder_%=WHEEL_DELTA;
            if (steps) {
                if (!mini_ && (panel_==Panel::none || !panelInput)) {
                    showTip_=false;
                    KillTimer(window_,tipTimer);
                    showWheelVolume_=true;
                    SetTimer(window_,volumeTimer,900,nullptr);
                }
                setVolume(lib_.volume+steps*.01);
            }
            return 0;
        }
        volumeWheelRemainder_=0;
        if (drag_.active()) {
            scrollTo(scroll_-delta*ui_.rowHeight*2);
            mouseMove(pos);
            return 0;
        }
        if (panelInput && panel_==Panel::picker) {
            picker_.scroll=std::clamp(picker_.scroll-delta*Picker::rowHeight*3,0.f,picker_.range(ui_.browser));
            hover_=cursorHit();
            refreshSurface(onFloating);
            return 0;
        }
        if (panelInput && panel_==Panel::info) {
            info_.scroll=std::clamp(info_.scroll-delta*54.f,0.f,info_.limit);
            if (pressed_.control==Control::infoLine) info_.caret=info_.position(pos);
            refreshSurface(onFloating);
            return 0;
        }
        if (panelInput && panel_>=Panel::commands) {
            if (control.control==Control::lyricSize && delta && pressed_.control==Control::none)
                setLyricSize(lib_.session.lyricSize+(delta>0?1:-1));
            return 0;
        }
        if (control.control==Control::lyric) {
            if (delta && lyrics_.timed && (GET_KEYSTATE_WPARAM(wParam)&MK_CONTROL))
                adjustLyrics(lyricDelay_+(delta>0?-100:100));
            else if (delta) scrollLyrics(delta>0?-1:1);
            return 0;
        }
        if (control.control==Control::eqCount) {
            if (delta && pressed_.control==Control::none)
                changeEqCount(lib_.gains.size()+(delta>0?1:-1));
            return 0;
        }
        if (control.control==Control::spectrumWidth) {
            auto& s=lib_.session;
            if (delta) setSpectrumWidth((mini_?s.miniSpectrumWidth:s.spectrumWidth)+(delta>0?1:-1));
            return 0;
        }
        if (control.control==Control::spectrumHeight) {
            auto& s=lib_.session;
            if (delta) setSpectrumHeight((mini_?s.miniSpectrumHeight:s.spectrumHeight)+(delta>0?1:-1));
            return 0;
        }
        if (control.control==Control::visualizer || (panel_==Panel::spectrum && overPanel)) {
            if (delta) setSpectrum(lib_.session.spectrumBands+(delta>0?1:-1));
            return 0;
        }
        if (panelInput && panel_==Panel::eq && control.control!=Control::band) {
            if (overPanel && pos.y>=ui_.eqTags[0].top-8)
                changeEqPage(delta>0?-1:1);
            return 0;
        }
        if (control.control == Control::rateSlider || control.control == Control::speed)
            setRate(lib_.rate + delta*.01);
        else if (control.control == Control::band) {
            auto gains=lib_.gains;
            auto& value=gains[control.index];
            value=std::clamp(value+(delta>0?1:-1),-12,12);
            setBands(gains);
        } else if (ui_.hasList() && !overPanel && pos.x>=ui_.split) scrollTo(scroll_ - delta * ui_.rowHeight * 2);
        return 0;
    }
    case WM_CONTEXTMENU: {
        if (drag_.active()) {endDrag(false);return 0;}
        if (mini_ || panel_>=Panel::confirm) return 0;
        POINT screen{GET_X_LPARAM(lParam),GET_Y_LPARAM(lParam)};
        Point pos{ui_.list.cx(),ui_.list.cy()};
        Hit target=focus_;
        if (screen.x!=-1 || screen.y!=-1) {
            ScreenToClient(window_,&screen);
            pos={screen.x/scale_,screen.y/scale_};
            target=hit(pos);
            if (target.control==Control::lyric || target.control==Control::lyricMenu) {
                lyricOptions();
                return 0;
            }
            if (pos.x<ui_.split && target.control!=Control::mode) return 0;
            if (target.control>=Control::panelBody) return 0;
        }
        if (ui_.hasList() || target.control==Control::mode) menu(target,pos);
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wParam)==WA_INACTIVE && drag_.active()) endDrag(false);
        if (!floating_.window && LOWORD(wParam)==WA_INACTIVE && panel_!=Panel::none && panel_<Panel::confirm)
            openPanel(Panel::none);
        break;
    case WM_COMMAND:
        if (searchEdit_ && reinterpret_cast<HWND>(lParam)==searchEdit_) {
            if (HIWORD(wParam)==EN_CHANGE) updateSearch();
            if (HIWORD(wParam)==EN_SETFOCUS || HIWORD(wParam)==EN_KILLFOCUS) refreshList();
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT:
        if (lParam && (reinterpret_cast<HWND>(lParam)==edit_ || reinterpret_cast<HWND>(lParam)==searchEdit_)) {
            auto rgb=[](Color c){return RGB((c>>16)&255,(c>>8)&255,c&255);};
            auto dc=reinterpret_cast<HDC>(wParam);
            SetTextColor(dc,rgb(palette().ink));
            SetBkColor(dc,rgb(palette().hover));
            SetDCBrushColor(dc,rgb(palette().hover));
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case editEnter:
        if (panel_==Panel::picker) {
            auto path=editorText();
            if (path==L"此电脑") navigate({});
            else if (std::filesystem::path(path)==picker_.folder) SetFocus(panelHost());
            else navigate(path);
        } else if (panel_==Panel::edit) acceptPopup();
        return 0;
    case editEsc: cancelPopup();return 0;
    case WM_KEYDOWN:
        key(static_cast<UINT>(wParam), (lParam & (1 << 30)) != 0);
        return 0;
    case WM_APPCOMMAND:
        switch (GET_APPCOMMAND_LPARAM(lParam)) {
        case APPCOMMAND_MEDIA_NEXTTRACK: step(1); return TRUE;
        case APPCOMMAND_MEDIA_PREVIOUSTRACK: step(-1); return TRUE;
        case APPCOMMAND_MEDIA_PLAY_PAUSE: toggle(); return TRUE;
        }
        break;
    case WM_DROPFILES: {
        auto drop = reinterpret_cast<HDROP>(wParam);
        POINT dropPoint{};
        int destination=0;
        if (DragQueryPoint(drop,&dropPoint) && ui_.hasList()) {
            auto target=hit({dropPoint.x/scale_,dropPoint.y/scale_});
            if (target.control>=Control::row && target.control<=Control::groupAdd && target.index>=0)
                destination=std::max(0,rows_[target.index].group);
        }
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        Paths paths;
        for (UINT i = 0; i < count; ++i) {
            auto length = DragQueryFileW(drop, i, nullptr, 0);
            std::wstring path(length+1, L'\0');
            if (DragQueryFileW(drop, i, path.data(), length+1)) {
                path.resize(length);
                paths.emplace_back(std::move(path));
            }
        }
        DragFinish(drop);
        std::error_code ec;
        if (paths.size()==1 && lyrics::supported(paths.front()) && !std::filesystem::is_directory(paths.front(),ec)) {
            if (!lib_.current()) toast(L"请先选择一首曲目");
            else loadLyrics(paths.front());
        } else add(std::move(paths), false, true, destination);
        return 0;
    }
    case updates::finished:
        if (!closing_ && panel_==Panel::about) refresh();
        return 0;
    case Monitor::changed:
        if (!closing_) changed();
        return 0;
    case Imports::ready:
        imports_.deliver();
        refresh();
        return 0;
    case Meter::ready:
        if (!closing_) levelReady();
        return 0;
    case Player::opened:
        if (player_.accepts(wParam)) finishOpen();
        return 0;
    case Player::buffered:
        if (player_.accepts(wParam)) scheduleLevels();
        return 0;
    case Player::ended:
        if (player_.acceptsEnd(wParam,lParam)) step(1, true);
        return 0;
    case Player::failed:
        if (player_.accepts(wParam)) failure(static_cast<HRESULT>(lParam));
        return 0;
    case WM_TIMER:
        if (wParam==volumeTimer) {
            KillTimer(window_,volumeTimer);
            showWheelVolume_=false;
            refresh();
            return 0;
        }
        if (wParam==dragTimer) {scrollDrag();return 0;}
        if (wParam==sortTimer) {finishMetadataSorts();return 0;}
        if (wParam==spectrumTimer) {updateSpectrum();return 0;}
        if (wParam==lyricTimer) {
            KillTimer(window_,lyricTimer);
            lyricBrowse_=-1;
            refresh();
            return 0;
        }
        if (wParam==cacheTimer) {
            KillTimer(window_,cacheTimer);
            if (!closing_ && !pendingTags_) saveSession();
        } else if (wParam == clockTimer && player_.active() && !opening_) {
            const auto last = playback_;
            playback_ = player_.state();
            if (playback_.playing != last.playing || playback_.duration != last.duration) {
                syncSpectrum();
                if (!IsIconic(window_)) refresh();
            } else if (!IsIconic(window_) && (playback_.playing || playback_.seconds != last.seconds)) {
                auto area=pixelBounds(progressBounds());
                InvalidateRect(window_,&area,FALSE);
            }
        } else if (wParam == noticeTimer || wParam == tipTimer) {
            KillTimer(window_, wParam);
            if (wParam == noticeTimer) {
                notice_.clear();
                refreshSurface(false);
            } else if (pressed_.control==Control::none && !floating_.dragSource) {
                showTip_ = true;
                refreshSurface(floating_.cursorInside);
            }
        }
        return 0;
    case WM_QUERYENDSESSION: saveSession(); return TRUE;
    case WM_CLOSE:
        if (drag_.active()) endDrag(false);
        closing_=true;
        saveSession();
        closeEditor();
        closeFloating();
        DestroyWindow(window_);
        return 0;
    case WM_DESTROY:
        if (!closing_) saveSession();
        closing_=true;
        releaseWindowIcons();
        stop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(source,message,wParam,lParam);
}

LRESULT CALLBACK playerWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCALCSIZE) {
        if (wParam && IsZoomed(hwnd)) {
            auto& r = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0];
            MONITORINFO info{sizeof(info)};
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info);
            r = info.rcWork;
        }
        return 0;
    }
    auto app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_GETMINMAXINFO) {
        auto& sizing = *reinterpret_cast<MINMAXINFO*>(lParam);
        const int dpi = GetDpiForWindow(hwnd);
        if (app && app->isMini()) {
            sizing.ptMinTrackSize = {MulDiv(Layout::miniWidth,dpi,96),MulDiv(Layout::miniHeight,dpi,96)};
            sizing.ptMaxTrackSize = sizing.ptMinTrackSize;
        } else {
            int width=app && app->playlistHidden()?Layout::minPlayerWidth:Layout::minWidth;
            sizing.ptMinTrackSize = {MulDiv(width,dpi,96), MulDiv(Layout::minHeight,dpi,96)};
        }
        return 0;
    }
    if (!app) return DefWindowProcW(hwnd, message, wParam, lParam);
    try {
        return app->handle(message, wParam, lParam);
    } catch (const winrt::hresult_error& e) {
        MessageBoxW(hwnd, e.message().c_str(), L"MyMusic", MB_OK | MB_ICONERROR);
        PostQuitMessage(1);
    } catch (const std::exception&) {
        PostQuitMessage(1);
    }
    return 0;
}
