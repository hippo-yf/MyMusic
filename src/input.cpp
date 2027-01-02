#include "app.h"
#include "eq_curve.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

Hit App::hit(Point p,bool onFloating) {
    const auto target=hoverHit(p,onFloating);
    // The dots can reveal themselves on hover, but only accept clicks once visible.
    if (target.control==Control::lyricMenu && ui_.sideLyrics && !sideMenuVisible()) return {};
    return target;
}

Hit App::hoverHit(Point p,bool onFloating) {
    using enum Control;
    if (panel_!=Panel::none && onFloating==bool(floating_.window) && ui_.panel.contains(p)) {
        if (panel_>=Panel::commands) return popupHit(p);
        if (panel_==Panel::volume) {
            if (ui_[volume].inset(-3).contains(p)) return {volume};
            if (ui_[mute].contains(p)) return {mute};
            if (ui_[matchVolume].contains(p)) return {matchVolume};
            return {panelBody};
        }
        if (ui_.panelClose.contains(p)) return {dismiss};
        if (panel_==Panel::colors || panel_==Panel::fonts) {
            if (ui_.themePage.contains(p)) return {panel_==Panel::colors?panelBody:themePage};
            if (ui_.fontPage.contains(p)) return {panel_==Panel::fonts?panelBody:fontPage};
            if (panel_==Panel::fonts) return fontHit(p);
        }
        if (panel_==Panel::hotkeys) {
            if (ui_.shortcutDefaults.contains(p)) return {hotkeyDefaults};
            for (int i=0;i<hotkeys::count;++i) {
                const auto& row=ui_.shortcuts[i];
                if (row.field.contains(p)) return {hotkeyField,i};
                if (row.toggle.contains(p)) return {hotkeySwitch,i};
                if (row.reset.contains(p)) return {hotkeyReset,i};
            }
            return {panelBody};
        }
        auto match = [p](const auto& buttons, Control id) -> Hit {
            for (int i=0;i<static_cast<int>(buttons.size());++i)
                if (buttons[i].contains(p)) return {id,i};
            return {Control::panelBody};
        };
        if (panel_==Panel::listSettings) return match(ui_.listSettings,listSetting);
        if (panel_==Panel::spectrum) {
            auto shape=match(ui_.spectrumShapes,spectrumShape);
            if (shape.control==spectrumShape) return shape;
            auto style=match(ui_.spectrumStyles,spectrumStyle);
            if (style.control==spectrumStyle) return style;
            if (ui_.spectrumHeightBar.inset(-4).contains(p)) return {spectrumHeight};
            if (ui_.spectrumWidthBar.inset(-4).contains(p)) return {spectrumWidth};
            if (ui_.spectrumBar.inset(-4).contains(p)) return {spectrumSlider};
            return match(ui_.spectrumChoices,spectrumPreset);
        }
        if (panel_ == Panel::rate) {
            if (ui_.rateBar.inset(-5).contains(p)) return {rateSlider};
            if (ui_.checkMark().contains(p) || ui_.checkText().contains(p)) return {keepPitch};
            return match(ui_.speeds,ratePreset);
        }
        if (panel_==Panel::eq) return eqHit(p);
        return match(ui_.colors,color);
    }
    if (onFloating || (!floating_.window && panel_>=Panel::confirm)) return {};
    const bool hiddenHeader=ui_.sideLyrics && !lyricHeaderOpacity();
    for (int i=1;i<static_cast<int>(row);++i) {
        auto c=static_cast<Control>(i);
        if (hiddenHeader && headerControl(c)) continue;
        if (c==details && !lib_.current()) continue;
        if (c==clearAll && emptyResults()) continue;
        if (ui_[c].width()>0 && ui_[c].contains(p)) return {c};
    }
    if (ui_.list.contains(p)) {
        const int i=ui_.rowAt(p.y,scroll_);
        if (i>=0 && i<static_cast<int>(rows_.size())) {
            const auto entry=rows_[i];
            if (entry.track>=0) return {p.x>ui_.list.right-(ui_.stackedRows()?34:45)?remove:row,i};
            for (auto control:{groupMore,groupSort,groupAdd,groupPlay}) {
                if (!ui_.groupButton(control,i,scroll_).contains(p)) continue;
                if (control==groupPlay) {
                    auto list=lib_.find(entry.group);
                    if (!list || !list->size()) return {group,i};
                }
                return {control,i};
            }
            return {group,i};
        }
    }
    return {};
}

LRESULT App::nonClient(LPARAM coordinates) {
    POINT point{GET_X_LPARAM(coordinates),GET_Y_LPARAM(coordinates)};
    ScreenToClient(window_,&point);
    Point p{point.x/scale_,point.y/scale_};
    if (!IsZoomed(window_) && !mini_) {
        const bool top=p.y<5, bottom=p.y>ui_.height-5;
        const bool left=p.x<5, right=p.x>ui_.width-5;
        if (top && left) return HTTOPLEFT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
    }
    // A hidden caption must still receive the first mouse move.
    if (ui_.sideLyrics && !lyricHeaderOpacity() && ui_.lyricHeader().contains(p)) return HTCLIENT;
    const bool listHeader=ui_.hasSidebar() && p.x>ui_.split &&
        p.y<(ui_.sideLyrics?ui_[Control::lyric].top:ui_.list.top);
    const bool header=mini_ || listHeader || (p.x<=ui_.split && p.y<(playlistHidden()?80.f:47.f)*ui_.coverScale);
    const bool narrowCover=ui_.split<292 && ui_.art.contains(p);
    if ((panel_==Panel::none || floating_.window) && (header || narrowCover) && hoverHit(p).control==Control::none) return HTCAPTION;
    return HTCLIENT;
}

void App::openPanel(Panel requested) {
    if (panel_==Panel::hotkeys) cancelRecording();
    if (panel_==Panel::fonts) {
        // Retain the catalog, but release layout and font resources used for previews.
        for (auto& list:fontPanel_.lists) for (auto& face:list) face.preview.Reset();
    }
    wheelRemainder_=0;
    endPanelDrag();
    if (eqGesture_) finishEqGesture(true);
    if (editingFrequency()) finishFrequency(false);
    if (edit_) closeEditor();
    if (panel_==Panel::picker) {++browseId_;imports_.cancelBrowse();picker_.catalog.reset();}
    if (panel_==Panel::formats) {
        imports_.cancelSources();
        popup_.previewPending=popup_.savePending=false;
        if (requested!=Panel::picker) {
            popup_.sources={};
            popup_.folderTotals={};
            popup_.sourceParts={};
            popup_.archiveCounts.clear();
        }
    }
    if (panel_==Panel::info) info_={};
    panel_ = requested == panel_ && requested<Panel::commands ? Panel::none : requested;
    listSettingFocus_=-1;
    if (panel_==Panel::hotkeys && retryHotkeys_) retryPlaybackHotkeys();
    if (!movablePanel()) closeFloating();
    if (panel_==Panel::eq) {
        eqSelected_=std::clamp(eqSelected_,0,lib_.gains.size()-1);
        eqPage_=lib_.currentPreset()?lib_.selectedPreset/ui_.eqPageSize:std::min(eqPage_,lastEqPage());
        focus_={};
    }
    showTip_ = false;
    KillTimer(window_,tipTimer);
    layout();
    if (panel_==Panel::fonts) openFonts();
    if (movablePanel() && !floating_.window && !IsIconic(window_)) openFloating();
    if (floating_.window && IsWindowVisible(floating_.window) && GetFocus()==window_)
        SetFocus(floating_.window);
    hover_=cursorHit();
    refresh();
}

void App::toggleMini() {
    const bool wasVisible=lyricsVisible();
    if (!floating_.window) openPanel(Panel::none);
    hover_=focus_=pressed_={};
    if (!mini_) {
        GetWindowPlacement(window_,&big_);
        if (!IsWindowVisible(window_)) big_.showCmd=SW_HIDE;
        if (IsZoomed(window_)) ShowWindow(window_,SW_RESTORE);
        RECT current{};
        GetWindowRect(window_,&current);
        mini_=true;
        placeMini(current.left,current.top);
    } else {
        mini_=false;
        SetWindowPlacement(window_,&big_);
    }
    syncLyricPane(wasVisible);
}

void App::cancelPress() {
    pressed_={};
    const auto capture=GetCapture();
    if (capture && (capture==window_ || capture==floating_.window)) ReleaseCapture();
}

void App::setCoverSplit(float fraction) {
    if (lib_.session.coverSplit==fraction) return;
    lib_.session.coverSplit=fraction;
    layout();
    hover_=cursorHit();
    showTip_=false;
    SetTimer(window_,cacheTimer,1200,nullptr);
    refreshSurface(false);
}

void App::mouseMove(Point p,bool onFloating) {
    const auto previous=cursor_;
    const bool previousSurface=floating_.cursorInside;
    cursor_=p;
    floating_.cursorInside=onFloating;
    if (ui_.sideLyrics && !onFloating && ui_.lyricHeader().contains(p) &&
        (previousSurface || previous.x!=p.x || previous.y!=p.y)) revealLyricHeader();
    if (eqGesture_) {moveEqGesture(p);return;}
    if (pressed_.control==Control::coverGrip && !mini_) {
        const float bottom=std::clamp(p.y-coverGrab_,ui_.minCoverBottom,ui_.maxCoverBottom);
        if (std::abs(bottom-ui_.art.bottom)>.01f) setCoverSplit(bottom/ui_.height);
        return;
    }
    if (!onFloating && moveDrag(p)) return;
    auto h=cursorHit();
    const bool hideFormatFocus=panel_==Panel::formats && popup_.showFormatFocus &&
                               onFloating==bool(floating_.window);
    if (hideFormatFocus) popup_.showFormatFocus=false;
    if (h==hover_ && h.control==Control::lyric && !lyrics_.lines.empty()) {
        const int row=lyricRowAt(p);
        if (lyricRowAt(previous)!=row ||
            (!ui_.sideLyrics && !lyrics_.timed && lyricOverflow_ && previous.x!=p.x && row>=0 &&
             lyricPage_.visibleRows()[row].line==lyricPage_.center))
            refreshSurface(false);
    }
    if (hideFormatFocus || h!=hover_ || panelTitle(p,h)!=panelTitle(previous,hover_)) {
        hover_=h;
        showTip_=false;
        KillTimer(window_,tipTimer);
        if (h.control!=Control::none && h.control!=Control::infoLine && pressed_.control==Control::none &&
            !(ui_.sideLyrics && (h.control==Control::lyric || h.control==Control::lyricsTab || h.control==Control::listTab)) &&
            !(h.control==Control::row && lib_.session.display.tip==FilenameTip::never))
            SetTimer(window_,tipTimer,600,nullptr);
        if (previousSurface!=onFloating) refreshSurface(previousSurface);
        refreshSurface(onFloating);
    }
    auto fraction = [p](Rect r) { return std::clamp((p.x-r.left)/r.width(),0.f,1.f); };
    auto vertical=[p](Rect r){return std::clamp((r.bottom-p.y)/r.height(),0.f,1.f);};
    switch (pressed_.control) {
    case Control::formatScroll: formatScroll(p,0);break;
    case Control::fontScroll: {
        const int script=pressed_.index;
        const auto r=ui_.fontLists[script];
        const auto span=r.height()-fontPanel_.thumb(r,script).height();
        if (span>0) scrollFonts(script,(p.y-r.top-fontPanel_.grab)*fontPanel_.limit(r,script)/span);
        break;
    }
    case Control::infoLine: {
        const auto caret=info_.position(p);
        if (caret!=info_.caret) {info_.caret=caret;refreshSurface(onFloating);}
        break;
    }
    case Control::splitter: {
        float split=Layout::clampSplit(ui_.width,p.x);
        if (split==ui_.split) break;
        lib_.session.split=split/ui_.width;
        layout();
        refreshSurface(false);
        break;
    }
    case Control::browseScroll: {
        auto r=ui_.browser;
        float extent=r.height()-picker_.thumb(r).height();
        if (extent>0) picker_.scroll=std::clamp((p.y-r.top-picker_.grab)/extent,0.f,1.f)*picker_.range(r);
        refreshSurface(onFloating);
        break;
    }
    case Control::volume: setVolume(vertical(ui_[Control::volume])); break;
    case Control::spectrumSlider:
        setSpectrum(spectrum::minimum+std::lround(fraction(ui_.spectrumBar)*(spectrum::maximum-spectrum::minimum)));
        break;
    case Control::spectrumWidth: {
        constexpr auto range=spectrum::widthPercent;
        setSpectrumWidth(range.low+std::lround(fraction(ui_.spectrumWidthBar)*(range.high-range.low)));
        break;
    }
    case Control::spectrumHeight: {
        const auto range=mini_?spectrum::miniHeight:spectrum::mainHeight;
        setSpectrumHeight(range.low+std::lround(fraction(ui_.spectrumHeightBar)*(range.high-range.low)));
        break;
    }
    case Control::rateSlider:
        setRate(minRate+(maxRate-minRate)*fraction(ui_.rateBar));
        break;
    case Control::band: {
        auto gains=lib_.gains;
        int i=pressed_.index;
        if (i<0 || i>=gains.size()) break;
        eqSelected_=i;
        gains[i]=eqGainAtY(ui_.sliders[i],p.y);
        if (gains!=lib_.gains) setBands(gains);
        break;
    }
    case Control::scrollbar: {
        const auto r=ui_[Control::scrollbar];
        const auto range=r.height()-scrollThumb().height();
        if (range>0) scrollTo((p.y-r.top-scrollGrab_)*maxScroll()/range);
        break;
    }
    default:
        if (pressed_.control==Control::seek || showTip_) refreshSurface(onFloating);
        break;
    }
}

void App::changeListSetting(int index,int steps) {
    if (index<0 || index>=int(ui_.listSettings.size())) return;
    auto& d=lib_.session.display;
    const auto before=d;
    if (index<3) d.tip=static_cast<FilenameTip>(index);
    else if (index<7) {
        auto& value=d.*PlaylistDisplay::fields[index-3];
        value=!value;
    } else {
        const auto setting=d.adjustment((index-7)/3);
        const int direction=(index-7)%3-1;
        const int next=direction?std::clamp(setting.value+direction*steps,setting.minimum,setting.maximum):setting.reset;
        if (direction && next==setting.value) return;
        d.*setting.field=next;
    }
    if (d==before) return;
    if (!d.cover) previews_.clear();
    if (before.rowHeight()!=d.rowHeight() || before.albumHeight()!=d.albumHeight()) {
        // Preserve the first visible row, including the fractional scroll.
        scroll_=ui_.albums.remap(scroll_,ui_.frozenRow>=0,before,d);
        if (filter_.active()) unfilteredScroll_=unfilteredAlbums_.remap(unfilteredScroll_,unfilteredPinned_,before,d);
        layout();
    }
    showTip_=false;
    SetTimer(window_,cacheTimer,1200,nullptr);
    refresh();
}

void App::click(Hit button) {
    if (button.control>=Control::choice) {popupClick(button);return;}
    if (button.control>=Control::eqCount && button.control<=Control::eqSave) {eqClick(button);return;}
    Row entry{};
    if (button.index>=0 && button.index<static_cast<int>(rows_.size())) entry=rows_[button.index];
    switch (button.control) {
    case Control::minimize: ShowWindow(window_,SW_MINIMIZE); break;
    case Control::maximize: ShowWindow(window_,IsZoomed(window_)?SW_RESTORE:SW_MAXIMIZE); break;
    case Control::close: hideToTray(); break;
    case Control::pin:
        if (SetWindowPos(window_,pinned_?HWND_NOTOPMOST:HWND_TOPMOST,0,0,0,0,
                         SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOSIZE)) pinned_=!pinned_;
        break;
    case Control::playlist: togglePlaylist(); break;
    case Control::listTab: showLyricsPane(false); break;
    case Control::listSetting: listSettingFocus_=-1; changeListSetting(button.index); return;
    case Control::lyricsTab: showLyricsPane(true); break;
    case Control::locateTrack: locateCurrentTrack(); break;
    case Control::lyric: clickLyrics(); break;
    case Control::lyricMenu: lyricOptions(); break;
    case Control::mini: toggleMini(); break;
    case Control::clearAll: clearAll(); break;
    case Control::sound: openPanel(Panel::volume); break;
    case Control::matchVolume: toggleMatch();break;
    case Control::mute: setVolume(lib_.volume==0?lastVolume_:0); break;
    case Control::previous: step(-1); break;
    case Control::next: step(1); break;
    case Control::play: toggle(); break;
    case Control::hotkeyField: case Control::hotkeySwitch:
    case Control::hotkeyDefaults: case Control::hotkeyReset: hotkeyClick(button); break;
    case Control::speed: openPanel(Panel::rate); break;
    case Control::spectrumToggle: toggleSpectrum(); break;
    case Control::lyricToggle: toggleLyrics(); break;
    case Control::visualizer: openPanel(Panel::spectrum); break;
    case Control::spectrumStyle: selectSpectrumStyle(button.index); break;
    case Control::spectrumShape: lib_.session.flatSpectrum=button.index==1; break;
    case Control::spectrumPreset: setSpectrum(spectrum::choices[button.index]); break;
    case Control::about:
        linkFailed_=false;
        popup_={};
        popup_.title=L"关于";
        openPanel(Panel::about);
        break;
    case Control::equalizer: openPanel(Panel::eq); break;
    case Control::theme: openPanel(panel_==Panel::fonts?Panel::none:Panel::colors); break;
    case Control::themePage: if (panel_!=Panel::colors) openPanel(Panel::colors); break;
    case Control::fontPage: if (panel_!=Panel::fonts) openPanel(Panel::fonts); break;
    case Control::fontChinese: chooseFont(UiFonts::chinese,button.index); break;
    case Control::fontEnglish: chooseFont(UiFonts::english,button.index); break;
    case Control::fontDefaults:
        if (edit_) closeEditor();
        applyFonts({});
        openFonts();
        break;
    case Control::fontSearch:
        if (ui_.fontSearch.width()>0) {
            if (!edit_) startEditor(fontPanel_.query);
            else SetFocus(edit_);
        }
        break;
    case Control::fontClear:
        if (edit_) closeEditor();
        filterFonts({});
        SetFocus(panelHost());
        break;
    case Control::dismiss: cancelPopup(); break;
    case Control::color: selectTheme(button.index); break;
    case Control::appearance:
        selectTheme(palette().dark()?lib_.session.lightTheme:lib_.session.darkTheme);
        break;
    case Control::ratePreset: setRate(speedChoices[button.index]); break;
    case Control::keepPitch: setRate(lib_.rate,!lib_.keepPitch); break;
    case Control::details:
        if (auto group=lib_.active()) showDetails({group->id,group->current});
        break;
    case Control::search:
        if (searchEdit_) closeSearch(); else openSearch();
        break;
    case Control::searchClear:
        SetWindowTextW(searchEdit_,L"");
        SetFocus(searchEdit_);
        break;
    case Control::searchBox: SetFocus(searchEdit_); break;
    case Control::add: choose(false); break;
    case Control::newGroup: nameGroup(); break;
    case Control::mode:
    case Control::groupSort:
    case Control::groupMore: {
        bool above=button.control==Control::mode;
        auto r=above ? ui_[button.control] : ui_.row(button.index,scroll_);
        menu(button,{above?r.left:r.right,above?r.top-6:r.bottom+4});
        break;
    }
    case Control::group:
        if (auto g=lib_.find(entry.group)) {
            lib_.targetId=entry.group;
            bool keyboard=focus_.control==Control::group;
            if (filter_.active() && !filter_.counts.contains(g->id)) {
                // The playing album has no search hits. Open its full list.
                g->expanded=true;
                closeSearch();
            } else if (filter_.active()) {
                if (!filter_.collapsed.erase(g->id)) filter_.collapsed.insert(g->id);
                updateRows();
            } else {
                g->expanded=!g->expanded;
                rebuild(false);
            }
            // The expanded header can be pinned or below the restored search
            // viewport. Reveal its first visible song in either case.
            if (entry.group==lib_.activeId && ui_.playingRow>=0 && filter_.expanded(*g))
                reveal(ui_.playingRow+1);
            if (keyboard) focus_={Control::group,rowIndex({entry.group})};
        }
        break;
    case Control::groupAdd: choose(false,entry.group); break;
    case Control::groupPlay:
        if (entry.group==lib_.activeId && player_.active()) toggle();
        else playGroup(entry.group);
        break;
    case Control::row:
        if (auto g=lib_.active();g && entry.group==g->id && entry.track==g->current) toggle();
        else playGroup(entry.group,entry.track);
        break;
    case Control::remove: removeTrack(entry); break;
    default: break;
    }
    refresh();
}

void App::changeFocus(int direction) {
    using enum Control;
    const Control order[]{play,next,previous,mode,speed,sound,seek,spectrumToggle,lyricToggle,equalizer,visualizer,theme,appearance,
                          about,playlist,pin,mini,listTab,lyricsTab,lyricMenu,
                          search,add,newGroup,clearAll,locateTrack,group};
    std::vector<Hit> available;
    int current=-1;
    for (auto id:order) {
        if (id==clearAll && emptyResults()) continue;
        if (id==group ? !ui_.hasList() || rows_.empty() : ui_[id].width()<=0) continue;
        if (id==focus_.control || (id==group && focus_.control==row)) current=static_cast<int>(available.size());
        if (id==group) available.push_back({rows_.front().track<0?group:row,0});
        else available.push_back({id});
    }
    int length=static_cast<int>(available.size());
    if (current<0 && direction<0) current=0;
    focus_=available[(current+direction+length)%length];
    reveal(focus_.index);
    refresh();
}

void App::key(UINT code,bool repeat,HWND source) {
    // Ctrl+Alt can arrive as WM_KEYDOWN. A disabled or reassigned global
    // shortcut must not fall through to Ctrl+arrow or plain arrow handling.
    if (GetKeyState(VK_MENU)<0) return;
    // A tool can stay open while the user works in the main window.
    const bool ownerInput=source==window_ && floating_.window;
    const auto keyPanel=ownerInput?Panel::none:panel_;
    bool ctrl=GetKeyState(VK_CONTROL)<0;
    bool shift=GetKeyState(VK_SHIFT)<0;
    if (drag_.active()) {if (code==VK_ESCAPE) endDrag(false);return;}
    if (eqGesture_) {if (code==VK_ESCAPE) finishEqGesture(true);return;}
    if (ownerInput && (panel_==Panel::confirm || panel_==Panel::edit) && code==VK_RETURN) return;
    if (keyPanel>=Panel::commands) {
        if (!repeat || code!=VK_RETURN) popupKey(code);
        return;
    }
    if (keyPanel==Panel::fonts) {
        if (ctrl && code=='F') click({Control::fontSearch});
        else if (!ctrl) fontKey(code);
        return;
    }
    if (repeat && code!=VK_LEFT && code!=VK_RIGHT && code!=VK_UP && code!=VK_DOWN) return;
    if (keyPanel==Panel::listSettings) {
        const int count=int(ui_.listSettings.size());
        const bool back=code==VK_UP || code==VK_LEFT || (code==VK_TAB && shift);
        if (code==VK_ESCAPE) openPanel(Panel::none);
        else if (code==VK_RETURN || code==VK_SPACE) changeListSetting(listSettingFocus_);
        else if (back || code==VK_TAB || code==VK_DOWN || code==VK_RIGHT) {
            if (listSettingFocus_<0) listSettingFocus_=back?count-1:0;
            else listSettingFocus_=(listSettingFocus_+(back?-1:1)+count)%count;
            refreshSurface(floating_.window!=nullptr);
        }
        return;
    }
    if (keyPanel==Panel::rate && !ctrl && code=='P') {click({Control::keepPitch});return;}
    if (keyPanel==Panel::spectrum || (keyPanel==Panel::none && focus_.control==Control::visualizer)) {
        if (!ctrl && (code==VK_LEFT || code==VK_RIGHT || code==VK_DOWN || code==VK_UP)) {
            setSpectrum(lib_.session.spectrumBands+(code==VK_RIGHT || code==VK_UP?1:-1));
            return;
        }
        if (keyPanel==Panel::spectrum && code==VK_RETURN) {openPanel(Panel::none);return;}
    }
    if (keyPanel==Panel::eq) {
        if (eqCurveMode_ && !ctrl && (code==VK_LEFT || code==VK_RIGHT)) {
            eqClick({code==VK_LEFT?Control::eqLeft:Control::eqRight});
            return;
        }
        if (eqCurveMode_ && !ctrl && (code==VK_UP || code==VK_DOWN)) {
            auto curve=lib_.gains;
            curve[eqSelected_]=std::clamp(curve[eqSelected_]+(code==VK_UP?1:-1),-12,12);
            setBands(curve);
            return;
        }
        if (eqCurveMode_ && code==VK_INSERT) {insertEqPoint(lib_.gains.gapFrequency());return;}
        if (eqCurveMode_ && code==VK_DELETE) {removeEqPoint();return;}
        if (ctrl && code=='S') {eqClick({shift?Control::eqSaveAs:Control::eqSave});return;}
        if (code==VK_F2) {eqClick({Control::eqRename});return;}
        if (code==VK_DELETE) {eqClick({Control::eqDelete});return;}
        if (code==VK_PRIOR || code==VK_NEXT) {changeEqPage(code==VK_PRIOR?-1:1);return;}
    }
    switch (code) {
    case VK_SPACE: toggle(); break;
    case VK_F5: refreshGroup(lib_.targetId); break;
    case VK_TAB:
        if (!ownerInput) openPanel(Panel::none);
        changeFocus(shift?-1:1);
        break;
    case VK_RETURN: click(focus_.control==Control::none?Hit{Control::play}:focus_); break;
    case VK_ESCAPE:
        if (panel_!=Panel::none) openPanel(Panel::none);
        else if (mini_) toggleMini();
        else if (searchEdit_ && ui_.hasList()) closeSearch();
        focus_={}; notice_.clear(); refresh(); break;
    case VK_DELETE:
        if (focus_.index>=0 && focus_.index<static_cast<int>(rows_.size())) {
            if (focus_.control==Control::row) removeTrack(rows_[focus_.index]);
            else if (focus_.control==Control::group) clearGroup(rows_[focus_.index].group,true);
        }
        break;
    case VK_LEFT:
    case VK_RIGHT: {
        int direction=code==VK_LEFT?-1:1;
        if (ctrl) step(direction);
        else if (keyPanel==Panel::rate) setRate(lib_.rate+direction*.01);
        else if (panel_==Panel::volume || focus_.control==Control::sound) setVolume(lib_.volume+direction*.05);
        else seek(playback_.seconds+5*direction);
        break;
    }
    case VK_UP:
    case VK_DOWN: {
        int delta=code==VK_UP?1:-1;
        if (panel_==Panel::volume) setVolume(lib_.volume+delta*.05);
        else if (focus_.index>=0 && !rows_.empty()) {
            focus_.index=std::clamp(focus_.index-delta,0,static_cast<int>(rows_.size())-1);
            focus_.control=rows_[focus_.index].track<0?Control::group:Control::row;
            reveal(focus_.index);
            refresh();
        } else setVolume(lib_.volume+delta*.05);
        break;
    }
    case 'F': if (ctrl) openSearch(); break;
    case 'O': if (ctrl) choose(shift); break;
    case 'N': if (ctrl) nameGroup(); break;
    case 'M': if (ctrl) toggleMini(); else click({Control::mute}); break;
    case 'L':
        if (ctrl && shift && !mini_ && lib_.current()) openPicker(0,Picker::Mode::lyricFile);
        else if (ctrl && !shift) togglePlaylist();
        else if (!ctrl && !shift) toggleLyrics();
        break;
    case 'T': if (ctrl) click({Control::pin}); break;
    case 'E': if (ctrl) click({Control::equalizer}); break;
    case VK_OEM_MINUS: {
        auto it=std::lower_bound(speedChoices.begin(),speedChoices.end(),lib_.rate-.0001);
        if (it!=speedChoices.begin()) setRate(*std::prev(it));
        break;
    }
    case VK_OEM_PLUS: {
        auto it=std::upper_bound(speedChoices.begin(),speedChoices.end(),lib_.rate+.0001);
        if (it!=speedChoices.end()) setRate(*it);
        break;
    }
    }
}
