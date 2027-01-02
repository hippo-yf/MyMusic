#include "app.h"
#include <windowsx.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <winrt/base.h>

bool App::nextMessage(MSG& msg,HANDLE frameTimer) {
    using namespace std::chrono;
    using TimerTick=std::chrono::duration<LONGLONG,std::ratio<1,10'000'000>>;
    const auto& slide=lyricPage_.slide;
    while (slide.active()) {
        const auto now=steady_clock::now();
        if (now>=slide.nextFrame) {
            // Share a paint with the clouds while keeping their slower cadence.
            if (mist_.period && now-mist_.last>=milliseconds(mist_.period)) updateMist();
            advanceLyricSlide(now);
        }
        // Deliver input and coalesce paints even when a frame ran long.
        if (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) return msg.message!=WM_QUIT;
        if (!slide.active()) break;

        // Wait for either input or the next frame without changing the
        // system timer resolution. Older systems can use a timed wait.
        const auto left=slide.nextFrame-steady_clock::now();
        if (left<=0ns) continue;
        LARGE_INTEGER due{};
        due.QuadPart=-std::chrono::ceil<TimerTick>(left).count();
        const bool armed=frameTimer && SetWaitableTimer(frameTimer,&due,0,nullptr,nullptr,FALSE);
        const auto result=MsgWaitForMultipleObjectsEx(armed?1:0,armed?&frameTimer:nullptr,
            armed?INFINITE:DWORD(std::chrono::ceil<milliseconds>(left).count()),QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if (result==WAIT_FAILED) advanceLyricSlide(slide.start+slide.duration);
    }
    return GetMessageW(&msg,nullptr,0,0)>0;
}

LRESULT App::handle(UINT message,WPARAM wParam,LPARAM lParam,HWND source) {
    if (!source) source=window_;
    const bool onFloating=source!=window_;
    static const UINT taskbarReady=RegisterWindowMessageW(L"TaskbarButtonCreated");
    static const UINT explorerReady=RegisterWindowMessageW(L"TaskbarCreated");
    if (!onFloating && explorerReady && message==explorerReady && inTray_ && !closing_) {
        if (!publishTrayIcon()) restorePlayer();
        return 0;
    }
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
    case trayMessage:
        if (!onFloating) trayEvent(wParam,lParam);
        return 0;
    case WM_COPYDATA: {
        auto data=reinterpret_cast<const COPYDATASTRUCT*>(lParam);
        if (onFloating || !started_ || closing_ || !data || data->dwData!=launchTag ||
            data->cbData>1024*1024 || data->cbData%sizeof(wchar_t) || (data->cbData && !data->lpData))
            return FALSE;
        // Copy the sender's buffer before returning. File access and playback
        // happen on the normal message loop, outside the synchronous send.
        Paths files;
        if (data->cbData) {
            std::wstring_view paths(static_cast<const wchar_t*>(data->lpData),data->cbData/sizeof(wchar_t));
            while (!paths.empty()) {
                const auto end=paths.find(L'\0');
                if (!end || end>32767) return FALSE;
                if (!files.emplace_back(paths.substr(0,end)).is_absolute()) return FALSE;
                paths.remove_prefix(end+1);
            }
        }
        launches_.push_back(std::move(files));
        if (PostMessageW(window_,openLaunch,0,0)) return TRUE;
        launches_.pop_back();
        return FALSE;
    }
    case openLaunch: {
        if (closing_ || launches_.empty()) return 0;
        auto files=std::move(launches_.front());
        launches_.pop_front();
        restorePlayer();
        if (!files.empty()) add(std::move(files),0,ImportSource::open);
        return 0;
    }
    case WM_NCHITTEST: return nonClient(lParam);
    case WM_NCMOUSEMOVE:
        // The draggable gaps between the caption buttons are non-client.
        if (ui_.sideLyrics && !onFloating) {
            POINT p=pixel;
            ScreenToClient(window_,&p);
            if (ui_.lyricHeader().contains({p.x/scale_,p.y/scale_})) revealLyricHeader();
        }
        break;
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
    case WM_SHOWWINDOW:
        if (!onFloating) {
            syncMist(wParam && !IsIconic(window_));
            if (!wParam) resetLyricPage();
        }
        break;
    case WM_SIZE:
        syncPlaybackTimers(wParam==SIZE_MINIMIZED);
        if (wParam==SIZE_MINIMIZED) {syncMist(false);stopLyricHeader();resetLyricPage();return 0;}
        layout();
        refresh();
        return 0;
    case WM_FONTCHANGE:
        // Re-resolve the saved preferences, including fonts that previously
        // fell back to defaults on this machine. Keep any search in progress.
        applyFonts(lib_.session.uiFonts,true);
        if (panel_==Panel::fonts) {
            fontPanel_.lists=g_.fontChoices();
            filterFonts(fontPanel_.query);
        } else fontPanel_.lists={};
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
        if (!inTray_ && !IsIconic(window_)) {
            if (!mist_.period && canAnimateMist() && IsWindowVisible(window_)) syncMist(true);
            draw(ps.rcPaint);
        }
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
            const auto target=hoverHit(location,onFloating);
            auto h=target.control;
            SetCursor(LoadCursorW(nullptr,panelTitle(location,target)?IDC_SIZEALL:
                      h==Control::eqPoint || eqGesture_?IDC_SIZEALL:
                      h==Control::eqInsert?IDC_CROSS:
                      h==Control::infoLine?IDC_IBEAM:
                      h==Control::coverGrip || pressed_.control==Control::coverGrip?IDC_SIZENS:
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
        wheelRemainder_=0;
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
        if (target==Hit{Control::lyricTiming,0}) {
            adjustLyricSetting(Control::lyricTiming,0);
            return 0;
        }
        // The first click can pin a different album or remove the row. Never
        // reinterpret the second click at the same list coordinates.
        if (!onFloating && ui_.list.contains(point()) &&
            (floating_.window || panel_==Panel::none || !ui_.panel.contains(point()))) return 0;
        if (picker_.catalog && target.control==Control::browseInto) return 0;
        if (target.control==Control::browseEntry) {
            if (picker_.catalog) {
                // A navigation click can have changed the directory under the pointer.
                auto& v=*picker_.catalog;
                if (!v.selected.contains(target.index) || point().x<ui_.browser.left+33) return 0;
                if (v.page.rows[target.index].target!=navidrome::Kind::song)
                    catalogClick({Control::browseInto,target.index});
                else {pickerSelect(target.index,false,false);choosePaths();}
                return 0;
            }
            auto& entry=picker_.entries[target.index];
            if (entry.folder) navigate(entry.path);
            else {picker_.selected={target.index};choosePaths();}
            return 0;
        }
        if (target.control==Control::coverGrip) {setCoverSplit(0);return 0;}
        if (target.control==Control::splitter) {lib_.session.split=Session::defaultSplit;layout();refresh();return 0;}
        if (target.control==Control::band) {
            auto reset=lib_.gains;
            reset[target.index]=0;
            setBands(reset);
            return 0;
        }
        return handle(WM_LBUTTONDOWN,wParam,lParam,source);
    }
    case WM_LBUTTONDOWN: {
        if (panel_==Panel::hotkeys && targetAt().control!=Control::hotkeyField) cancelRecording();
        if (editingFrequency()) finishFrequency(false);
        if (panelTitle(point(),targetAt())) {
            beginPanelDrag(source,pixel,point());
            return 0;
        }
        SetFocus(source);
        focus_ = {};
        if (!floating_.window && panel_!=Panel::none && !ui_.panel.contains(point())) {
            if (panel_>=Panel::commands || panel_==Panel::colors || panel_==Panel::fonts || panel_==Panel::eq) {
                auto control=hit(point()).control;
                bool toolbar=control==Control::theme || control==Control::appearance || control==Control::equalizer ||
                             control==Control::playlist;
                bool passThrough=panel_<Panel::commands && toolbar;
                bool same=((panel_==Panel::colors || panel_==Panel::fonts) && control==Control::theme) ||
                          (panel_==Panel::eq && control==Control::equalizer);
                cancelPopup();
                if (!passThrough || same) return 0;
            }
            auto c = hit(point()).control;
            if (c != Control::speed && c != Control::theme && c != Control::equalizer && c!=Control::sound && c!=Control::visualizer)
                openPanel(Panel::none);
        }
        pressed_=targetAt();
        if (pressed_.control==Control::seek) resetLyricPage();
        if (pressed_.control==Control::coverGrip) coverGrab_=point().y-ui_.art.bottom;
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
        if (pressed_.control==Control::formatScroll) formatScroll(point(),0,true);
        if (pressed_.control==Control::fontScroll) {
            const auto thumb=fontPanel_.thumb(ui_.fontLists[pressed_.index],pressed_.index);
            fontPanel_.grab=point().y>=thumb.top && point().y<thumb.bottom?point().y-thumb.top:thumb.height()*.5f;
        }
        if (pressed_.control==Control::eqPoint || pressed_.control==Control::eqInsert)
            beginEqGesture(pressed_,point());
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
        if (eqGesture_) {
            moveEqGesture(point());
            finishEqGesture(false);
            mouseMove(point(),onFloating);
            return 0;
        }
        if (floating_.dragSource==source) {
            movePanel(source,pixel);
            endPanelDrag();
            return 0;
        }
        if (!drag_.active() && ui_.frozenRow>=0 && pressed_==Hit{Control::group,ui_.frozenRow} &&
            std::abs(point().y-drag_.origin.y)<5 && std::abs(point().x-drag_.origin.x)>=5) {
            cancelPress();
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
            action.control == Control::band || action.control == Control::scrollbar || action.control==Control::fontScroll ||
            action.control==Control::splitter || action.control==Control::coverGrip || action.control==Control::browseScroll)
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
        if (eqGesture_) finishEqGesture(true);
        if (floating_.dragSource==source) endPanelDrag();
        if (drag_.active()) endDrag(false);
        break;
    case WM_CAPTURECHANGED:
        if (eqGesture_) finishEqGesture(true);
        if (floating_.dragSource==source) endPanelDrag();
        if (drag_.active()) endDrag(false);
        pressed_ = {};
        refresh();
        return 0;
    case WM_MOUSEWHEEL: {
        const int ticks=GET_WHEEL_DELTA_WPARAM(wParam);
        const float delta=ticks/float(WHEEL_DELTA);
        if (floating_.dragSource || eqGesture_) return 0;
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
        const bool volumeInput=!drag_.active() && (!panelInput || panel_<Panel::commands) && !shifted && !timing &&
            (overPanel?panel_==Panel::volume:left);
        // Accumulate fragments for discrete edits only within the same control.
        // Scrolling lists and adjusting the rate still use the fractional delta.
        const Hit target=volumeInput?Hit{Control::volume}:control;
        if (target!=wheelTarget_ || timing!=wheelTiming_) {
            wheelTarget_=target;
            wheelTiming_=timing;
            wheelRemainder_=0;
        }
        wheelRemainder_+=ticks;
        const int steps=wheelRemainder_/WHEEL_DELTA;
        wheelRemainder_%=WHEEL_DELTA;
        if (volumeInput) {
            if (steps) adjustVolume(steps*.01);
            return 0;
        }
        if (drag_.active()) {
            scrollTo(scroll_-delta*ui_.rowHeight*2);
            mouseMove(pos);
            return 0;
        }
        if (panelInput && panel_==Panel::listSettings && overPanel) {
            if (control.control==Control::listSetting && control.index>=7 && steps) {
                const int base=control.index-(control.index-7)%3;
                changeListSetting(base+(steps>0?2:0),std::abs(steps));
            }
            return 0;
        }
        if (panelInput && panel_==Panel::fonts) {
            const int script=pos.x<ui_.panel.cx()?UiFonts::chinese:UiFonts::english;
            scrollFonts(script,fontPanel_.scroll[script]-delta*FontPanel::rowHeight*3);
            return 0;
        }
        if (panelInput && panel_==Panel::formats) {
            if (delta) formatScroll(pos,delta);
            return 0;
        }
        if (panelInput && panel_==Panel::picker) {
            picker_.scroll=std::clamp(picker_.scroll-delta*picker_.stride(ui_.browser)*3,0.f,picker_.range(ui_.browser));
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
            if (!steps || pressed_.control!=Control::none) return 0;
            if (control.control==Control::lyricSize || control.control==Control::lyricSpacing ||
                control.control==Control::mistDensity || control.control==Control::mistSpeed)
                adjustLyricSetting(control.control,steps);
            else if (control.control==Control::lyricTiming)
                adjustLyricSetting(Control::lyricTiming,-steps);
            return 0;
        }
        if (control.control==Control::lyric) {
            if (steps && lyrics_.timed && timing) adjustLyrics(lyricDelay_-steps*100);
            else if (steps && ui_.sideLyrics && shifted) adjustLyricSetting(Control::lyricSize,steps);
            else if (steps) scrollLyrics(-steps);
            return 0;
        }
        if (control.control==Control::eqCount) {
            if (steps && pressed_.control==Control::none) {
                if (editingFrequency()) finishFrequency(false);
                changeEqCount(std::clamp(lib_.gains.size()+steps,Bands::minimum,Bands::maximum));
            }
            return 0;
        }
        if (control.control==Control::eqPoint || control.control==Control::band) {
            if (!steps || pressed_.control!=Control::none) return 0;
            if (editingFrequency()) finishFrequency(false);
            eqSelected_=control.index;
            auto curve=lib_.gains;
            curve[eqSelected_]=std::clamp(curve[eqSelected_]+steps,-12,12);
            setBands(curve);
            return 0;
        }
        if (control.control==Control::spectrumWidth) {
            auto& s=lib_.session;
            if (steps) setSpectrumWidth((mini_?s.miniSpectrumWidth:s.spectrumWidth)+steps);
            return 0;
        }
        if (control.control==Control::spectrumHeight) {
            auto& s=lib_.session;
            if (steps) setSpectrumHeight((mini_?s.miniSpectrumHeight:s.spectrumHeight)+steps);
            return 0;
        }
        if (control.control==Control::visualizer || (panel_==Panel::spectrum && overPanel)) {
            if (steps) setSpectrum(lib_.session.spectrumBands+steps);
            return 0;
        }
        if (panelInput && panel_==Panel::eq) {
            if (steps && overPanel && pos.y>=ui_.eqTags[0].top-8)
                changeEqPage(-steps);
            return 0;
        }
        if (control.control == Control::rateSlider || control.control == Control::speed)
            setRate(lib_.rate + delta*.01);
        else if (ui_.hasList() && !overPanel && pos.x>=ui_.split) scrollTo(scroll_ - delta * ui_.rowHeight * 2);
        return 0;
    }
    case WM_CONTEXTMENU: {
        if (drag_.active()) {endDrag(false);return 0;}
        if (panel_>=Panel::confirm) return 0;
        POINT screen{GET_X_LPARAM(lParam),GET_Y_LPARAM(lParam)};
        Point pos{ui_.list.cx(),ui_.list.cy()};
        Hit target=focus_;
        const bool pointer=screen.x!=-1 || screen.y!=-1;
        if (pointer) {
            ScreenToClient(window_,&screen);
            pos={screen.x/scale_,screen.y/scale_};
            target=hit(pos);
        }
        if (target.control==Control::theme) {
            SetFocus(window_);
            openPanel(Panel::fonts);
            return 0;
        }
        if (target.control==Control::play) {
            SetFocus(window_);
            openPanel(Panel::hotkeys);
            return 0;
        }
        if (mini_) return 0;
        // An inactive lyrics tab must not fall through to the playlist's
        // empty-space menu. The standalone player keeps its lyrics menu.
        if (target.control==Control::lyricsTab || target.control==Control::lyric || target.control==Control::lyricMenu) {
            if (!ui_.hasList()) lyricOptions();
            return 0;
        }
        if (ui_.hasList() && (target.control==Control::listTab ||
            (pointer && target.control==Control::none && pos.x>=ui_.split && pos.y>=ui_.headerY-18))) {
            SetFocus(window_);
            openPanel(Panel::listSettings);
            return 0;
        }
        if (pointer) {
            if (pos.x<ui_.split && target.control!=Control::mode) return 0;
            if (target.control>=Control::panelBody) return 0;
        }
        if (ui_.hasList() || target.control==Control::mode) menu(target,pos);
        return 0;
    }
    case WM_ACTIVATE:
        if (!onFloating && LOWORD(wParam)!=WA_INACTIVE && retryHotkeys_ && !closing_) retryPlaybackHotkeys();
        if (LOWORD(wParam)==WA_INACTIVE && drag_.active()) endDrag(false);
        if (!floating_.window && LOWORD(wParam)==WA_INACTIVE && panel_!=Panel::none && panel_<Panel::confirm)
            openPanel(Panel::none);
        break;
    case WM_COMMAND:
        if (lParam && HIWORD(wParam)==EN_CHANGE &&
            (reinterpret_cast<HWND>(lParam)==edit_ || reinterpret_cast<HWND>(lParam)==searchEdit_))
            styleInput(reinterpret_cast<HWND>(lParam),false);
        if (edit_ && reinterpret_cast<HWND>(lParam)==edit_ && panel_==Panel::fonts) {
            if (HIWORD(wParam)==EN_CHANGE) filterFonts(editorText());
            if (HIWORD(wParam)==EN_KILLFOCUS) PostMessageW(window_,editBlur,0,lParam);
            return 0;
        }
        if (edit_ && reinterpret_cast<HWND>(lParam)==edit_ && editingFrequency()) {
            if (HIWORD(wParam)==EN_CHANGE) {
                updateFrequency();
                InvalidateRect(edit_,nullptr,FALSE);
                refreshSurface(onFloating);
            } else if (HIWORD(wParam)==EN_KILLFOCUS) PostMessageW(window_,editBlur,0,lParam);
            return 0;
        }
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
            const bool error=reinterpret_cast<HWND>(lParam)==edit_ && invalidFrequency();
            SetTextColor(dc,rgb(error?palette().error():palette().ink));
            SetBkColor(dc,rgb(palette().hover));
            SetDCBrushColor(dc,rgb(palette().hover));
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case editBlur:
        if (panel_==Panel::fonts && edit_ && reinterpret_cast<HWND>(lParam)==edit_ &&
            GetFocus()!=edit_ && fontPanel_.query.empty()) {
            closeEditor();
            refreshSurface(floating_.window!=nullptr);
        }
        if (editingFrequency() && reinterpret_cast<HWND>(lParam)==edit_ && GetFocus()!=edit_) finishFrequency(false);
        return 0;
    case editEsc:
    case editEnter:
        if (lParam && reinterpret_cast<HWND>(lParam)!=edit_) return 0;
        if (panel_==Panel::picker && picker_.catalog) {
            catalogKey(message==editEsc?VK_ESCAPE:wParam==VK_TAB?VK_TAB:VK_RETURN);
            return 0;
        }
        if (panel_==Panel::fonts) {
            if (message==editEsc) click({Control::fontClear});
            else SetFocus(panelHost());
            return 0;
        }
        if (editingFrequency()) {
            if (message==editEnter && invalidFrequency()) {SetFocus(edit_);return 0;}
            finishFrequency(message==editEsc);
            if (IsWindowVisible(panelHost())) SetFocus(panelHost());
            return 0;
        }
        if (message==editEsc) {cancelPopup();return 0;}
        if (panel_==Panel::picker) {
            auto path=editorText();
            if (path==L"此电脑") navigate({});
            else if (std::filesystem::path(path)==picker_.folder) SetFocus(panelHost());
            else navigate(path);
        } else if (panel_==Panel::edit) acceptPopup();
        return 0;
    case WM_KILLFOCUS:
        if (source==panelHost() && recordingKey_>=0) cancelRecording();
        break;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (panel_==Panel::hotkeys && source==panelHost()) {
            if (recordingKey_>=0) refreshSurface(onFloating);
            if (wParam==VK_MENU) return 0;
        }
        break;
    case WM_SYSCHAR:
        if (panel_==Panel::hotkeys && source==panelHost()) return 0;
        break;
    case WM_SYSKEYDOWN: case WM_KEYDOWN:
        if (panel_==Panel::hotkeys && source==panelHost()) {
            if (recordingKey_>=0) {
                if (!(lParam & (1 << 30))) recordHotkey(static_cast<UINT>(wParam),hotkeys::modifiers());
                return 0;
            }
            if (message==WM_KEYDOWN) {
                if (wParam==VK_ESCAPE && !(lParam & (1 << 30))) cancelPopup();
                return 0;
            }
        }
        if (message==WM_SYSKEYDOWN) break;
        key(static_cast<UINT>(wParam), (lParam & (1 << 30)) != 0,source);
        return 0;
    case WM_HOTKEY:
        if (!onFloating && !closing_) playbackHotkey(wParam,lParam);
        return 0;
    case WM_APPCOMMAND:
        if (recordingKey_>=0) return TRUE;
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
            if (target.control==Control::locateTrack) destination=lib_.activeId;
            else if (target.control>=Control::row && target.control<=Control::groupAdd && target.index>=0)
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
        } else add(std::move(paths),destination,ImportSource::drop);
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
        return 0;
    case Meter::ready:
        if (!closing_) levelReady();
        return 0;
    case Player::opened:
        if (player_.accepts(wParam)) finishOpen();
        return 0;
    case Player::previewReady:
        if (player_.accepts(wParam)) {
            const auto hr=player_.applyPreview();
            if (FAILED(hr)) failure(hr);
            else if (hr==S_OK && panel_==Panel::eq && eqCurveMode_) refreshSurface(floating_.window!=nullptr);
        }
        return 0;
    case Player::buffered:
        if (player_.accepts(wParam)) scheduleLevels();
        return 0;
    case Player::boundary:
        if (player_.acceptsBoundary(wParam,lParam)) advanceCue();
        return 0;
    case Player::ended:
        if (player_.acceptsEnd(wParam,lParam)) step(1, true);
        return 0;
    case skipFailed:
        if (opening_ && wParam==player_.requestId() && skipsLeft_>0) {
            const int remaining=skipsLeft_-1;
            skipsLeft_=0;
            const auto group=lib_.active();
            if (playOnOpen_ && group && group->mode!=Mode::repeat && group->advance(1,true)) {
                toast(L"已跳过无法播放的曲目");
                openCurrent(true,0,remaining);
            } else failure(static_cast<HRESULT>(lParam));
        }
        return 0;
    case Player::failed:
        if (player_.accepts(wParam)) failure(static_cast<HRESULT>(lParam));
        return 0;
    case WM_TIMER:
        if (wParam==coverDelayTimer || wParam==coverRetryTimer) {
            if (!KillTimer(window_,wParam) || closing_) return 0;
            if (wParam==coverRetryTimer) requestCover(false,false);
            else {g_.changeCover({});refreshSurface(false);}
            return 0;
        }
        if (wParam==mistTimer) {
            if (!lyricPage_.slide.active()) updateMist();
            return 0;
        }
        if (wParam==lyricHeaderTimer) {
            fadeLyricHeader(GetTickCount64());
            return 0;
        }
        if (wParam==volumeTimer) {
            KillTimer(window_,volumeTimer);
            showWheelVolume_=false;
            refresh();
            return 0;
        }
        if (wParam==dragTimer) {scrollDrag();return 0;}
        if (wParam==sortTimer) {finishMetadataSorts();return 0;}
        if (wParam==archiveTagTimer) {warmArchive();return 0;}
        if (wParam==spectrumTimer) {
            if (!spectrumRunning_) return 0;
            updateSpectrum();
            const auto now=GetTickCount64();
            if (!lyrics_.timed && now-clockTick_<125) return 0;
            clockTick_=now;
        }
        if (wParam==lyricTimer) {
            KillTimer(window_,lyricTimer);
            lyricBrowse_=-1;
            refresh();
            return 0;
        }
        if (wParam==cacheTimer) {
            // Keep live previews out of the playlist until the edit is settled.
            if (eqGesture_ || editingFrequency()) return 0;
            KillTimer(window_,cacheTimer);
            if (!closing_ && !pendingTags_) saveSession();
        } else if ((wParam==spectrumTimer || (wParam==clockTimer && clockPeriod_)) && player_.active() && !opening_) {
            const auto last = playback_;
            playback_ = playbackState();
            if (playback_.playing != last.playing || playback_.duration != last.duration) {
                syncSpectrum();
                if (!IsIconic(window_)) refresh();
            } else if (!IsIconic(window_) && (playback_.playing?progressChanged():playback_.seconds!=last.seconds)) {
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
    case WM_QUERYENDSESSION: saveSession(true); return TRUE;
    case WM_CLOSE:
        closePlayer();
        return 0;
    case WM_DESTROY:
        if (!closing_) saveSession();
        closing_=true;
        removeTrayIcon();
        syncMist(false);
        stopLyricHeader();
        resetLyricPage();
        releasePlaybackHotkeys();
        releaseWindowIcons();
        stop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(source,message,wParam,lParam);
}

LRESULT CALLBACK playerWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    static constexpr wchar_t nonRude[]=L"NonRudeHWND";
    if (message==WM_CREATE) {
        // With an auto-hidden taskbar the work area can fill the entire
        // monitor. Opt out of Explorer's fullscreen detection before showing
        // our captionless window so the taskbar can still slide over it.
        SetPropW(hwnd,nonRude,reinterpret_cast<HANDLE>(TRUE));
        // Windows adds WS_CAPTION to overlapped windows at creation. Remove
        // it before the initial SWP_FRAMECHANGED so a taskbar restore cannot
        // expose a second set of caption buttons above the player controls.
        const auto style=GetWindowLongPtrW(hwnd,GWL_STYLE);
        if (style&WS_CAPTION) SetWindowLongPtrW(hwnd,GWL_STYLE,style&~LONG_PTR(WS_CAPTION));
        return 0;
    }
    if (message==WM_NCDESTROY) RemovePropW(hwnd,nonRude);
    if (message==WM_NCCALCSIZE) return 0;
    auto app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_GETMINMAXINFO) {
        auto& sizing = *reinterpret_cast<MINMAXINFO*>(lParam);
        const int dpi = GetDpiForWindow(hwnd);
        if (app && app->isMini()) {
            sizing.ptMinTrackSize = {MulDiv(Layout::miniWidth,dpi,96),MulDiv(Layout::miniHeight,dpi,96)};
            sizing.ptMaxTrackSize = sizing.ptMinTrackSize;
        } else {
            // A captionless frame can maximize across the taskbar. Constrain
            // the outer window itself so client and window origins stay equal.
            MONITORINFO monitor{sizeof(monitor)};
            if (GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)) {
                const auto& work=monitor.rcWork;
                sizing.ptMaxPosition={work.left-monitor.rcMonitor.left,work.top-monitor.rcMonitor.top};
                sizing.ptMaxSize={work.right-work.left,work.bottom-work.top};
            }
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
