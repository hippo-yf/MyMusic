#include "app.h"
#include <commctrl.h>
#include <algorithm>
#include <cmath>

void App::openSearch() {
    if (mini_) toggleMini();
    if (playlistHidden()) togglePlaylist();
    if (lib_.session.lyricsPane) showLyricsPane(false);
    if (panel_!=Panel::none) openPanel(Panel::none);
    if (!searchEdit_) {
        searchEdit_=textInput(window_,L"",0);
        if (!searchEdit_) return;
        SetWindowSubclass(searchEdit_,searchProc,1,reinterpret_cast<DWORD_PTR>(this));
        // The font survives closing search, but each new input starts with the
        // system font. Bind the cached font before layout checks for DPI changes.
        if (searchFont_) {
            SendMessageW(searchEdit_,WM_SETFONT,reinterpret_cast<WPARAM>(searchFont_),FALSE);
            styleInput(searchEdit_,true);
        }
        SendMessageW(searchEdit_,EM_SETLIMITTEXT,256,0);
        layout();
    }
    focus_={};
    showTip_=false;
    KillTimer(window_,tipTimer);
    SetFocus(searchEdit_);
    SendMessageW(searchEdit_,EM_SETSEL,0,-1);
    refresh();
}

void App::closeSearch() {
    if (!searchEdit_) return;
    if (GetFocus()==searchEdit_) SetFocus(window_);
    DestroyWindow(searchEdit_);
    searchEdit_=nullptr;
    if (filter_.active()) {
        scroll_=unfilteredScroll_;
        filter_={};
        updateRows();
    } else layout();
    focus_={};
    showTip_=false;
    refresh();
}

void App::updateSearch() {
    wchar_t text[257]{};
    GetWindowTextW(searchEdit_,text,static_cast<int>(std::size(text)));
    std::wstring_view query=text;
    constexpr auto spaces=L" \t\r\n　";
    const auto first=query.find_first_not_of(spaces);
    query=first==query.npos?std::wstring_view{}:query.substr(first,query.find_last_not_of(spaces)-first+1);
    if (query==filter_.query) return;

    if (!filter_.active()) {
        unfilteredScroll_=scroll_;
        unfilteredPinned_=ui_.frozenRow>=0;
        unfilteredAlbums_=std::move(ui_.albums);
    }
    filter_.query=query;
    filter_.collapsed.clear();
    scroll_=filter_.active()?0.f:unfilteredScroll_;
    // A keystroke only changes the view. Leave the file watcher, audio,
    // metadata queue and the album's actual order alone.
    updateRows();
    refreshList();
}

void App::positionSearch() {
    if (!searchEdit_) return;
    const auto field=ui_[Control::searchBox];
    if (field.width()<=0 || drag_.active() || panel_==Panel::confirm || panel_==Panel::edit ||
        (panel_!=Panel::none && !floating_.window)) {
        if (GetFocus()==searchEdit_) SetFocus(window_);
        ShowWindow(searchEdit_,SW_HIDE);
        return;
    }
    const int height=std::lround(14*scale_);
    if (!searchFont_ || height!=searchFontHeight_) {
        auto font=CreateFontW(-height,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,
                              DEFAULT_PITCH,g_.uiFonts().family(UiFonts::chinese));
        if (font) {
            SendMessageW(searchEdit_,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
            if (searchFont_) DeleteObject(searchFont_);
            searchFont_=font;
            searchFontHeight_=height;
            styleInput(searchEdit_,true);
        }
    }
    const int x=std::lround((field.left+10)*scale_);
    const int y=std::lround((field.cy()-10)*scale_);
    const int w=std::lround(ui_[Control::searchClear].left*scale_)-x;
    const int h=std::lround(20*scale_);
    RECT current{};
    GetWindowRect(searchEdit_,&current);
    MapWindowPoints(nullptr,window_,reinterpret_cast<POINT*>(&current),2);
    const RECT target{x,y,x+w,y+h};
    if (EqualRect(&current,&target) && (GetWindowLongPtrW(searchEdit_,GWL_STYLE)&WS_VISIBLE)) return;
    SetWindowPos(searchEdit_,nullptr,x,y,w,h,SWP_NOZORDER|SWP_NOACTIVATE|SWP_SHOWWINDOW);
}

LRESULT CALLBACK App::searchProc(HWND hwnd,UINT message,WPARAM key,LPARAM data,UINT_PTR,DWORD_PTR context) {
    auto& app=*reinterpret_cast<App*>(context);
    // Rich Edit has no cue banner. Paint the hint without inserting it into
    // the query or shifting the native caret and selection.
    if ((message==WM_PAINT || message==WM_PRINTCLIENT) && app.searchFont_ && !GetWindowTextLengthW(hwnd)) {
        const auto result=DefSubclassProc(hwnd,message,key,data);
        const auto dc=key?reinterpret_cast<HDC>(key):GetDC(hwnd);
        if (dc) {
            const int saved=SaveDC(dc);
            RECT r{};
            GetClientRect(hwnd,&r);
            const auto color=app.palette().secondary;
            SetBkMode(dc,TRANSPARENT);
            SetTextColor(dc,RGB(color>>16,color>>8,color));
            SelectObject(dc,app.searchFont_);
            DrawTextW(dc,L"搜索歌曲或专辑",-1,&r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
            RestoreDC(dc,saved);
            if (!key) ReleaseDC(hwnd,dc);
        }
        return result;
    }
    if (message==WM_KEYDOWN) {
        const bool ctrl=GetKeyState(VK_CONTROL)<0;
        if (ctrl && (key=='A' || key=='F')) {
            SendMessageW(hwnd,EM_SETSEL,0,-1);
            return 0;
        }
        if (key==VK_ESCAPE) {app.closeSearch();return 0;}
        if (key==VK_TAB || (ctrl && (key=='L' || key=='M'))) {
            SetFocus(app.window_);
            app.focus_={Control::search};
            app.key(static_cast<UINT>(key),false);
            return 0;
        }
        if (key==VK_DOWN || key==VK_RETURN) {
            if (key==VK_RETURN && !app.filter_.active()) return 0;
            auto it=std::find_if(app.rows_.begin(),app.rows_.end(),[](Row row){return row.track>=0;});
            if (it!=app.rows_.end()) {
                SetFocus(app.window_);
                app.focus_={Control::row,static_cast<int>(it-app.rows_.begin())};
                app.reveal(app.focus_.index);
                if (key==VK_RETURN) {
                    const auto active=app.lib_.active();
                    if (!active || !app.playing() || it->group!=active->id || it->track!=active->current)
                        app.click(app.focus_);
                }
                app.refresh();
            }
            return 0;
        }
    }
    if (message==WM_CHAR && (key==VK_ESCAPE || key==VK_RETURN || key==VK_TAB || key==1 || key==6)) return 0;
    if (message==WM_CONTEXTMENU) return 0;
    if (message==WM_NCDESTROY) {
        app.searchEdit_=nullptr;
        RemoveWindowSubclass(hwnd,searchProc,1);
    }
    return DefSubclassProc(hwnd,message,key,data);
}
