#include "app.h"
#include "mymusic_version.h"
#include <windowsx.h>
#include <shellapi.h>
#include <commctrl.h>
#include <algorithm>
#include <cmath>

namespace {
constexpr auto center=Align::center;
constexpr float optionHeight=36;
constexpr float sortWidth=292;
Rect sortButton(Rect row,bool descending) {
    return box(row.right-(descending?30.f:82.f),row.cy(),48,27);
}
Rect optionBox(Rect r,int i,const Popup& popup) {
    if (popup.action==Action::sortAlbum) r.top+=Popup::sortHeader;
    const float step=(r.height()-12)/static_cast<float>(popup.options.size());
    return {r.left+6,r.top+6+i*step,r.right-6,r.top+6+(i+1)*step};
}
Control lyricControl(Action action) {
    if (action==Action::lyricMode) return Control::lyricMode;
    if (action==Action::lyricSize) return Control::lyricSize;
    if (action==Action::lyricSpacing) return Control::lyricSpacing;
    if (action==Action::mistDensity) return Control::mistDensity;
    if (action==Action::mistSpeed) return Control::mistSpeed;
    if (action==Action::lyricTiming) return Control::lyricTiming;
    return Control::none;
}
Rect lyricButton(Rect row,int change) {
    // Align the columns and leave room for a signed offset up to +60.0s.
    return box(row.right-62+change*38,row.cy(),change?30.f:44.f,row.height());
}
bool timingEnabled(bool timed,int delay,int change) {
    if (!change) return true;
    return timed && (change<0?delay>-lyrics::maxDelay:delay<lyrics::maxDelay);
}
LRESULT CALLBACK editorProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR catalog) {
    if (catalog && wp==VK_TAB && (msg==WM_CHAR || msg==WM_KEYDOWN)) {
        if (msg==WM_KEYDOWN) PostMessageW(GetParent(hwnd),WM_APP+6,VK_TAB,reinterpret_cast<LPARAM>(hwnd));
        return 0;
    }
    if (msg==WM_KEYDOWN && (wp==VK_RETURN || wp==VK_ESCAPE)) {
        PostMessageW(GetParent(hwnd),wp==VK_RETURN?WM_APP+6:WM_APP+7,0,reinterpret_cast<LPARAM>(hwnd));
        return 0;
    }
    if (msg==WM_CHAR && (wp==VK_RETURN || wp==VK_ESCAPE)) return 0;
    if (msg==WM_KEYDOWN && wp=='A' && GetKeyState(VK_CONTROL)<0) {
        SendMessageW(hwnd,EM_SETSEL,0,-1);
        return 0;
    }
    if (msg==WM_CONTEXTMENU) return 0;
    return DefSubclassProc(hwnd,msg,wp,lp);
}
}

void App::closeEditor() {
    if (edit_) {
        if (IsWindow(edit_)) DestroyWindow(edit_);
        edit_=nullptr;
    }
    if (floating_.editWindow) DestroyWindow(floating_.editWindow);
    if (editFont_) DeleteObject(editFont_);
    editFont_=nullptr;
}

void App::startEditor(std::wstring text) {
    closeEditor();
    auto parent=editorParent();
    if (!parent) return;
    const bool catalog=panel_==Panel::picker && picker_.catalog.has_value();
    const bool secret=catalog && picker_.catalog->field==CatalogView::secret;
    edit_=textInput(parent,text.c_str(),WS_VISIBLE|(editingFrequency()?ES_CENTER:0)|(secret?ES_PASSWORD:0));
    if (!edit_) {closeEditor();return;}
    SetWindowSubclass(edit_,editorProc,1,catalog);
    SendMessageW(edit_,EM_SETLIMITTEXT,catalog?2048:editingFrequency()?32:panel_==Panel::fonts?128:panel_==Panel::edit?80:32767,0);
    positionEditor();
    SetFocus(edit_);
    SendMessageW(edit_,EM_SETSEL,0,-1);
}

std::wstring App::editorText() const {
    std::wstring value(GetWindowTextLengthW(edit_)+1,L'\0');
    value.resize(GetWindowTextW(edit_,value.data(),static_cast<int>(value.size())));
    if (panel_==Panel::picker && picker_.catalog && picker_.catalog->field==CatalogView::secret) return value;
    const auto trim=panel_==Panel::picker?L" \t\"":L" \t　";
    auto start=value.find_first_not_of(trim);
    if (start==std::wstring::npos) return {};
    return value.substr(start,value.find_last_not_of(trim)-start+1);
}

void App::positionPopup() {
    float w=ui_.width,h=ui_.height;
    auto& r=ui_.panel;
    if (panel_==Panel::commands) {
        float width=204,height=12+optionHeight*static_cast<float>(popup_.options.size());
        if (mini_) height=std::min(height,h-20);
        auto [x,y]=popup_.anchor;
        if (popup_.action==Action::sortAlbum) {
            width=sortWidth;
            height+=Popup::sortHeader;
            x=ui_.list.right-width;
        }
        if (popup_.action==Action::chooseLyrics) {
            // Anchor to the pane rather than the changing lyric bounds so
            // repeated clicks and wheel steps stay over the same control.
            if (ui_.sideLyrics) {
                x=ui_.split-width-6;
                y+=20;
            } else if (ui_.hasList()) {
                x=ui_.split+6;
                y-=height/2;
            } else {
                x=w-width-12;
                const float rows=static_cast<float>(popup_.options.size());
                const float gap=88*ui_.coverScale;
                const float room=std::max(y,h-y)-10-gap;
                height=std::clamp(room,12+27*rows,12+30*rows);
                y+=y<h/2?gap:-height-gap;
            }
            height=std::min(height,h-20);
        } else if (y+height>h-10) y-=height+8;
        x=std::clamp(x,10.f,std::max(10.f,w-width-10));
        y=std::clamp(y,10.f,std::max(10.f,h-height-10));
        r={x,y,x+width,y+height};
        return;
    }
    float width=panel_==Panel::picker?764.f:panel_==Panel::info?312.f:422.f;
    float height=panel_==Panel::picker?548.f:panel_==Panel::info?312.f:panel_==Panel::edit?176.f:205.f;
    if (panel_==Panel::picker && picker_.managing()) {width=620;height=416;}
    if (panel_==Panel::formats) {
        const auto size=popup_.formatSize();
        width=size.x;
        height=size.y;
    }
    if (panel_==Panel::about) {width=262;height=update_ || linkFailed_?230.f:202.f;}
    const bool recovery=panel_==Panel::confirm && popup_.action==Action::discardExit;
    if (recovery) height=242;
    if (floating_.window) r={0,0,width,height};
    else {
        width=std::min(width,w-(w<500?16:44));
        if (panel_==Panel::picker || panel_==Panel::formats) height=std::min(height,h-32);
        r=box(w/2,h/2,width,height);
    }
    const bool slim=width<280;
    // Both the panel width and the counts can change during a folder scan.
    if (panel_==Panel::confirm && (popup_.action==Action::empty || popup_.action==Action::erase)) {
        if (const auto album=lib_.find(popup_.row.group)) {
            popup_.message=L"将移除 "+std::to_wstring(album->size())+L" 首";
            if (!album->filteredOut.empty()) {
                popup_.message+=width<380?L"可见曲目\n以及 ":L"可见曲目和 ";
                popup_.message+=std::to_wstring(album->filteredOut.size())+L" 首隐藏曲目";
            }
        }
    }
    ui_.panelClose=box(r.right-27,r.top+27,32,32);
    ui_.acceptBtn=slim?Rect{r.cx()+4,r.bottom-57,r.right-12,r.bottom-22}:box(r.right-72,r.bottom-40,98,35);
    if (panel_==Panel::about) {
        const float link=(width-38)/2;
        ui_.aboutLinks[0]=box(r.cx()-5-link/2,r.top+128,link,32);
        ui_.aboutLinks[1]=box(r.cx()+5+link/2,r.top+128,link,32);
        ui_.updateBtn=box(r.cx(),r.top+170,width-28,32);
        return;
    }
    if (panel_==Panel::info) {
        ui_.acceptBtn=box(r.right-55,r.bottom-30,78,30);
        ui_.cancelBtn={};
        prepareInfo();
        return;
    }
    ui_.cancelBtn=slim?Rect{r.left+12,r.bottom-57,r.cx()-4,r.bottom-22}:box(r.right-178,r.bottom-40,92,35);
    if (recovery) {
        const float half=(width-40)/2;
        ui_.retryBtn=box(r.cx()-half/2-4,r.bottom-87,half,35);
        ui_.saveCopyBtn=box(r.cx()+half/2+4,r.bottom-87,half,35);
        ui_.cancelBtn=box(r.cx()-half/2-4,r.bottom-43,half,35);
        ui_.acceptBtn=box(r.cx()+half/2+4,r.bottom-43,half,35);
        return;
    }
    ui_.checkBox={r.left+24,r.bottom-107,std::min(r.left+253,r.right-16),r.bottom-75};
    ui_.editBox={r.left+24,r.top+65,r.right-24,r.top+100};
    if (panel_==Panel::picker) {
        if (picker_.catalog) {
            ui_.browser={r.left+162,r.top+111,r.right-19,r.bottom-87};
            ui_.currentBtn=box(r.right-296,r.bottom-40,122,35);
            picker_.scroll=std::clamp(picker_.scroll,0.f,picker_.range(ui_.browser));
            if (edit_ && !floating_.window) positionEditor();
            return;
        }
        ui_.upBtn=box(r.left+38,r.top+76,36,34);
        ui_.editBox={r.left+67,r.top+58,r.right-22,r.top+94};
        if (picker_.mode==Picker::Mode::music) ui_.editBox.right=catalogButton().left-8;
        if (width<580) {
            ui_.places={};
            ui_.browser={r.left+16,r.top+107,r.right-16,r.bottom-136};
            if (slim) {
                ui_.checkBox={r.left+12,r.bottom-96,r.left+119,r.bottom-64};
                ui_.currentBtn={r.left+122,r.bottom-96,r.right-10,r.bottom-64};
            } else {
                ui_.checkBox={r.left+22,r.bottom-96,r.left+144,r.bottom-64};
                ui_.currentBtn=box(r.right-74,r.bottom-80,118,32);
            }
        } else {
            ui_.places={r.left+16,r.top+107,r.left+141,r.bottom-100};
            ui_.browser={r.left+152,r.top+107,r.right-20,r.bottom-100};
            ui_.checkBox={r.left+22,r.bottom-56,r.left+215,r.bottom-22};
            ui_.currentBtn=box(r.right-296,r.bottom-40,122,35);
        }
        if (picker_.managing()) {
            ui_.editBox=ui_.upBtn=ui_.places=ui_.checkBox={};
            ui_.browser={r.left+16,r.top+101,r.right-16,r.bottom-100};
            ui_.currentBtn=box(r.right-84,r.top+74,126,34);
            if (width<380) {
                ui_.currentBtn=box(r.cx(),r.top+89,r.width()-32,32);
                ui_.browser.top=r.top+112;
            }
        } else if (picker_.adding()) {
            ui_.checkBox={};
        } else if (picker_.singleFile()) {
            ui_.checkBox=ui_.currentBtn={};
            ui_.browser.bottom=r.bottom-100;
        }
        picker_.scroll=std::clamp(picker_.scroll,0.f,picker_.range(ui_.browser));
    }
    if (edit_ && !floating_.window) positionEditor();
}

void App::positionEditor(bool moveOnly) {
    const float scale=floating_.window?floating_.scale:scale_;
    const bool frequency=editingFrequency();
    if (frequency) {
        const auto label=ui_.frequencyBox(frequencyEdit_->index);
        const float cx=std::clamp(label.cx(),ui_.panel.left+31,ui_.panel.right-31);
        ui_.editBox=box(cx,label.cy(),54,22);
    }
    const auto b=ui_.editBox;
    const float x=b.left+(frequency?4:10)-(floating_.window?ui_.panel.left:0);
    const float y=b.cy()-(frequency?8:10)-(floating_.window?ui_.panel.top:0);
    POINT at{std::lround(x*scale),std::lround(y*scale)};
    if (moveOnly && floating_.editWindow) {
        ClientToScreen(floating_.window,&at);
        SetWindowPos(floating_.editWindow,nullptr,at.x,at.y,0,0,
                     SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
        return;
    }
    LOGFONTW font{};
    const LONG fontHeight=-std::lround((frequency?12:14)*scale);
    const auto family=g_.uiFonts().family(frequency?UiFonts::english:UiFonts::chinese);
    if (!editFont_ || !GetObjectW(editFont_,sizeof(font),&font) || font.lfHeight!=fontHeight ||
        wcsncmp(font.lfFaceName,family,LF_FACESIZE-1)!=0) {
        auto old=editFont_;
        editFont_=CreateFontW(fontHeight,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,
                              family);
        SendMessageW(edit_,WM_SETFONT,reinterpret_cast<WPARAM>(editFont_),FALSE);
        if (old) DeleteObject(old);
        styleInput(edit_,true);
    }
    const int width=std::lround((b.width()-(frequency?8:20))*scale),height=std::lround((frequency?17:21)*scale);
    if (auto parent=floating_.editWindow) {
        ClientToScreen(floating_.window,&at);
        SetWindowPos(parent,nullptr,at.x,at.y,width,height,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
        SetWindowPos(edit_,nullptr,0,0,width,height,SWP_NOZORDER|SWP_NOACTIVATE);
        if (IsWindowVisible(floating_.window) && !IsWindowVisible(parent))
            ShowWindow(parent,SW_SHOWNOACTIVATE);
    } else MoveWindow(edit_,at.x,at.y,width,height,TRUE);
}

void App::windowMenu(Point pos) {
    if (panel_>=Panel::confirm) return;
    popup_={};
    popup_.anchor=pos;
    auto& items=popup_.options;
    if (!mini_) items.push_back({L"窗口置顶",Action::togglePin,pinned_});
    if (!mini_) items.push_back({playlistHidden()?L"展开右栏":L"收起右栏",Action::togglePlaylist});
    items.push_back({mini_?L"恢复主窗口":L"小窗模式",Action::toggleMini});
    items.push_back({L"最小化",Action::minimize});
    if (!mini_) items.push_back({IsZoomed(window_)?L"还原":L"最大化",Action::maximize});
    items.push_back({L"隐藏到托盘",Action::close});
    items.push_back({L"退出 MyMusic",Action::exitPlayer,false,true});
    openPanel(Panel::commands);
}

void App::menu(Hit button,Point pos) {
    popup_={};
    if (button.control==Control::locateTrack) popup_.row={lib_.activeId};
    else if (button.index>=0 && button.index<static_cast<int>(rows_.size())) popup_.row=rows_[button.index];
    auto row=popup_.row;
    auto& options=popup_.options;
    if (button.control==Control::mode) {
        for (int i=0;i<static_cast<int>(modeNames.size());++i)
            options.push_back({modeNames[i],Action::changeMode,static_cast<int>(lib_.mode)==i});
        pos.y=ui_[Control::mode].top-10-optionHeight*static_cast<float>(options.size())-12;
    } else if (button.control==Control::groupSort) {
        const auto list=lib_.find(row.group);
        if (!list) return;
        popup_.action=Action::sortAlbum;
        popup_.descending=list->sorting.descending;
        for (size_t i=0;i<sortNames.size();++i)
            options.push_back({sortNames[i],Action::sortAlbum,i==static_cast<size_t>(list->sorting.field)});
    } else if (row.track>=0) {
        if (auto list=lib_.find(row.group);list && list->valid(row.track)) {
            popup_.trackPath=list->items[row.track].path;
            popup_.trackNumber=list->items[row.track].trackNumber();
        }
        options={{L"播放",Action::start},{L"音频信息",Action::details},{L"从专辑移除",Action::remove,false,true}};
    } else if (row.group) {
        const auto list=lib_.find(row.group);
        options={{L"从头播放专辑",Action::start},{L"添加单曲、文件夹或压缩包",Action::add},
                 {L"文件过滤…",Action::filterFormats,list && list->formats.active()},
                 {L"刷新专辑",Action::refreshAlbum},{L"重命名",Action::rename},
                 {L"清空专辑",Action::empty,false,true},{L"删除专辑",Action::erase,false,true}};
    } else options={{L"添加音乐、文件夹或压缩包",Action::add},{L"新建专辑",Action::create}};
    if (auto list=lib_.find(row.group);list && list->manualOrder && button.control!=Control::groupSort)
        options.insert(options.begin()+2,{L"恢复数字排序",Action::sortNumbers});
    if (button.control==Control::groupMore) pos.x-=204;
    popup_.anchor=pos;
    openPanel(Panel::commands);
}

Hit App::popupHit(Point point) {
    using enum Control;
    if (panel_==Panel::commands) {
        for (int i=0;i<static_cast<int>(popup_.options.size());++i) {
            const auto row=optionBox(ui_.panel,i,popup_);
            if (!row.contains(point)) continue;
            if (popup_.action==Action::sortAlbum && static_cast<SortField>(i)!=SortField::random)
                return {point.x<sortButton(row,true).left-2?sortAsc:sortDesc,i};
            if (const auto setting=lyricControl(popup_.options[i].action);setting!=none) {
                if (setting==lyricMode) return {lyricMode,point.x<row.cx()?-1:1};
                for (int change=-1;change<=1;++change) {
                    if (!lyricButton(row,change).contains(point)) continue;
                    if (setting==lyricTiming && !timingEnabled(lyrics_.timed,lyricDelay_,change)) return {panelBody};
                    return {setting,change};
                }
                return {panelBody};
            }
            return {choice,i};
        }
        return {panelBody};
    }
    if (ui_.panelClose.contains(point)) return {dismiss};
    if (panel_==Panel::picker && picker_.catalog) return catalogHit(point);
    if (panel_==Panel::about) {
        for (int i=0;i<2;++i) if (ui_.aboutLinks[i].contains(point)) return {projectLink,i};
        if (ui_.updateBtn.contains(point)) return {checkUpdate};
        return {panelBody};
    }
    if (ui_.acceptBtn.contains(point)) return {accept};
    if (panel_==Panel::info) {
        if (info_.viewport.contains(point)) return {infoLine};
        return {panelBody};
    }
    if (ui_.cancelBtn.contains(point)) return {cancel};
    if (panel_==Panel::formats) return formatHit(point);
    if (panel_==Panel::confirm && popup_.action==Action::discardExit) {
        if (!statePath_.empty() && ui_.retryBtn.contains(point)) return {retrySave};
        if (ui_.saveCopyBtn.contains(point)) return {saveCopy};
        return {panelBody};
    }
    if ((panel_==Panel::picker || (panel_==Panel::confirm && popup_.action==Action::folderChoice))
        && ui_.checkBox.contains(point)) return {recursive};
    if (panel_==Panel::picker) {
        if (picker_.managing()) return lyricFolderHit(point);
        if (picker_.mode==Picker::Mode::music && catalogButton().contains(point)) return {navOpen};
        if (ui_.upBtn.contains(point)) return {browseUp};
        if (ui_.currentBtn.contains(point)) return {browseCurrent};
        if (ui_.editBox.contains(point)) return {browsePath};
        if (ui_.places.contains(point)) {
            int i=static_cast<int>((point.y-ui_.places.top)/38);
            if (i<static_cast<int>(picker_.places.size())) return {browsePlace,i};
        }
        if (ui_.browser.contains(point)) {
            if (point.x>ui_.browser.right-13 && picker_.range(ui_.browser)>0) return {browseScroll};
            int i=static_cast<int>((point.y-ui_.browser.top+picker_.scroll)/Picker::rowHeight);
            if (i>=0 && i<static_cast<int>(picker_.entries.size())) {
                if (picker_.entries[i].folder && (picker_.folder.empty() || point.x>ui_.browser.right-55))
                    return {browseInto,i};
                return {browseEntry,i};
            }
        }
    }
    return {panelBody};
}

void App::runOption(int index,bool descending) {
    if (index<0 || index>=static_cast<int>(popup_.options.size())) return;
    const auto action=popup_.options[index].action;
    if (const auto setting=lyricControl(action);setting!=Control::none) {
        adjustLyricSetting(setting,0);
        return;
    }
    auto row=popup_.row;
    openPanel(Panel::none);
    if (row.track>=0) {
        auto group=lib_.find(row.group);
        if (!group) return;
        auto it=std::find_if(group->items.begin(),group->items.end(),[&](const Track& t){return popup_.matches(t);});
        if (it==group->items.end()) return;
        row.track=static_cast<int>(it-group->items.begin());
    }
    switch (action) {
    case Action::chooseLyrics: case Action::automaticLyrics: case Action::reloadLyrics: case Action::lyricFolders:
        lyricAction(action);break;
    case Action::togglePin: click({Control::pin});break;
    case Action::togglePlaylist: togglePlaylist();break;
    case Action::toggleMini: click({Control::mini});break;
    case Action::minimize: click({Control::minimize});break;
    case Action::maximize: click({Control::maximize});break;
    case Action::close: click({Control::close});break;
    case Action::exitPlayer: PostMessageW(window_,WM_CLOSE,0,0);break;
    case Action::changeMode:
        if (lib_.mode!=static_cast<Mode>(index) && player_.active() && lib_.current() && lib_.current()->part) {
            const auto position=opening_?pendingSeek_:playbackState().seconds;
            lib_.setMode(static_cast<Mode>(index));
            openCurrent(playing(),position);
            break;
        }
        lib_.setMode(static_cast<Mode>(index));
        scheduleLevels();
        if (!player_.active() && !playback_.seconds && lib_.current() &&
            (lib_.mode==Mode::reverse || lib_.mode==Mode::order)) {
            auto list=lib_.active();
            if (!list->resumeSeconds) {
                list->select(list->first());
                updateCover();
            }
        }
        break;
    case Action::start:
        if (auto list=lib_.find(row.group))
            playGroup(row.group,row.track<0?list->first():row.track);
        break;
    case Action::details: showDetails(row); break;
    case Action::refreshAlbum: refreshGroup(row.group); break;
    case Action::filterFormats:
        if (auto list=lib_.find(row.group)) {
            popup_={};
            popup_.row.group=list->id;
            popup_.formats=list->formats;
            loadFormats(*list);
            popup_.title=L"文件过滤  ·  "+list->name;
            openPanel(Panel::formats);
        }
        break;
    case Action::sortAlbum:
    case Action::sortNumbers:
        if (auto list=lib_.find(row.group)) {
            const auto order=action==Action::sortNumbers?TrackSort{SortField::chapter}:TrackSort{static_cast<SortField>(index),descending};
            list->sortBy(order);
            rebuild(false);
            if (action==Action::sortNumbers) reveal(rowIndex({list->id,filter_.expanded(*list)?list->current:-1}));
            SetTimer(window_,cacheTimer,900,nullptr);
        }
        break;
    case Action::remove: removeTrack(row); break;
    case Action::add: choose(false,row.group); break;
    case Action::create: nameGroup(); break;
    case Action::rename: nameGroup(row.group); break;
    case Action::empty: clearGroup(row.group,false); break;
    case Action::erase: clearGroup(row.group,true); break;
    default: break;
    }
    refresh();
}

void App::cancelPopup() {
    if (panel_==Panel::picker && picker_.sourcePicker()) {
        finishSourcePicker();
        return;
    }
    if (panel_==Panel::picker && picker_.adding()) {
        showLyricFolders(std::move(picker_.lyricFolders));
        return;
    }
    const bool back=(panel_==Panel::edit || panel_==Panel::confirm) && popup_.presetDialog();
    openPanel(back?Panel::eq:Panel::none);
    if (back) popup_={};
}

void App::acceptPopup() {
    if ((panel_==Panel::edit || panel_==Panel::confirm) && popup_.presetDialog()) {
        commitPreset(popup_.action);
        return;
    }
    if (panel_==Panel::picker) {choosePaths();return;}
    int id=popup_.row.group;
    if (panel_==Panel::formats) {
        saveFormats();
        return;
    }
    if (panel_==Panel::edit) {
        auto name=editorText();
        if (name.empty()) {SetFocus(edit_);return;}
        openPanel(Panel::none);
        if (!id) id=lib_.create(name).id;
        else if (auto list=lib_.find(id)) {list->name=name;list->folderName=false;}
        lib_.targetId=id;
        rebuild();
        reveal(rowIndex({id}));
        return;
    }
    if (panel_!=Panel::confirm) {openPanel(Panel::none);return;}
    if (popup_.action==Action::discardExit) {closePlayer(true);return;}
    openPanel(Panel::none);
    if (popup_.action==Action::folderChoice) {
        lib_.recursive=picker_.recursive;
        add(std::move(popup_.dropped),id,ImportSource::open);
        return;
    }
    if (popup_.action==Action::clear || id==lib_.activeId) {
        stop();
        activatePlaylist(0);
        updateCover();
    }
    if (popup_.action==Action::clear) {
        pendingImports_.clear();
        adding_.clear();
        refreshing_.clear();
        lib_.clear();
    } else {
        if (id==lib_.defaultId) singlesClearedThrough_=importSerial_;
        std::erase_if(pendingImports_,[&](const auto& entry){return entry.second==id;});
        adding_.erase(id);
        refreshing_.erase(id);
        if (popup_.action==Action::erase) lib_.remove(id);
        else lib_.clearAlbum(id);
    }
    SetTimer(window_,cacheTimer,900,nullptr);
    rebuild();
}

void App::popupClick(Hit hit) {
    using enum Control;
    if (panel_==Panel::picker && hit.control>=navOpen) {catalogClick(hit);return;}
    switch (hit.control) {
    case checkUpdate:
        if (panel_==Panel::about && (!update_ || update_->status!=updates::Status::checking)) {
            linkFailed_=false;
            update_=updates::start(window_);
            layout();
        }
        break;
    case projectLink: {
        if (panel_!=Panel::about) break;
        const auto url=updates::homepage(hit.index?updates::Host::gitee:updates::Host::github);
        linkFailed_=reinterpret_cast<INT_PTR>(ShellExecuteW(window_,L"open",url,nullptr,nullptr,SW_SHOWNORMAL))<=32;
        layout();
        break;
    }
    case choice: runOption(hit.index);break;
    case formatChoice: toggleFormat(hit.index);break;
    case sourceAdd: case sourceEdit: case sourceRemove: case sourceRecursive: sourceAction(hit);break;
    case sortAsc: case sortDesc: runOption(hit.index,hit.control==sortDesc);break;
    case lyricSize: case lyricSpacing: case lyricTiming: case lyricMode: case mistDensity: case mistSpeed:
        if (hit.control==lyricTiming && !hit.index) break; // Double-click resets the offset.
        adjustLyricSetting(hit.control,hit.index);
        break;
    case cancel: cancelPopup();break;
    case retrySave: closePlayer();break;
    case saveCopy: saveCopyAndClose();break;
    case accept: acceptPopup();break;
    case addLyricFolder: openPicker(0,Picker::Mode::addFolder);break;
    case lyricFolderRow: case lyricFolderUp: case lyricFolderDown: case removeLyricFolder:
        changeLyricFolder(hit);break;
    case recursive: picker_.recursive=!picker_.recursive;break;
    case browsePath: startEditor(picker_.folder.empty()?L"此电脑":picker_.folder.native());break;
    case browseUp: navigate(picker_.folder==picker_.folder.root_path()?std::filesystem::path{}:picker_.folder.parent_path());break;
    case browsePlace: navigate(picker_.places[hit.index].path);break;
    case browseInto:
        if (picker_.catalog) {catalogClick(hit);return;}
        navigate(picker_.entries[hit.index].path);
        break;
    case browseEntry:
        if (picker_.catalog) endCatalogEdit(true);
        pickerSelect(hit.index,GetKeyState(VK_SHIFT)<0,GetKeyState(VK_CONTROL)<0 ||
                     (cursor_.x>=ui_.browser.left && cursor_.x<ui_.browser.left+33));
        break;
    case browseCurrent:
        if (picker_.catalog || (!picker_.folder.empty() && !picker_.loading)) choosePaths(true);
        break;
    default:break;
    }
    refresh();
}

void App::popupKey(UINT code) {
    if (panel_==Panel::picker && picker_.catalog) {catalogKey(code);return;}
    if (code==VK_ESCAPE) {cancelPopup();return;}
    if (panel_==Panel::formats) {formatKey(code);return;}
    if (panel_==Panel::info && GetKeyState(VK_CONTROL)<0) {
        if (code=='A') {
            info_.anchor=0;
            info_.caret=static_cast<UINT32>(info_.text.size());
            refresh();
        }
        if (code=='C') copySelection();
        return;
    }
    if (panel_==Panel::about) {
        auto& selected=popup_.highlight;
        if (code==VK_TAB) {
            const bool reverse=GetKeyState(VK_SHIFT)<0;
            selected=reverse?(selected<=0?2:selected-1):(selected+1)%3;
        } else if (code==VK_RETURN || code==VK_SPACE) {
            if (selected<0) cancelPopup();
            else if (selected<2) popupClick({Control::projectLink,selected});
            else popupClick({Control::checkUpdate});
        }
        refresh();
        return;
    }
    if (panel_==Panel::commands) {
        int count=static_cast<int>(popup_.options.size());
        if (popup_.action==Action::sortAlbum && (code==VK_UP || code==VK_DOWN || code==VK_LEFT || code==VK_RIGHT))
            hover_={};
        if (popup_.action==Action::sortAlbum && (code==VK_LEFT || code==VK_RIGHT)) {
            if (popup_.highlight<0)
                for (int i=0;i<count;++i) if (popup_.options[i].checked) popup_.highlight=i;
            if (popup_.highlight!=static_cast<int>(SortField::random)) popup_.descending=code==VK_RIGHT;
        }
        if (code==VK_DOWN || code==VK_UP) {
            if (popup_.highlight<0) popup_.highlight=code==VK_DOWN?0:count-1;
            else popup_.highlight=(popup_.highlight+count+(code==VK_DOWN?1:-1))%count;
        }
        if (popup_.highlight>=0 && (code==VK_LEFT || code==VK_RIGHT)) {
            const auto setting=lyricControl(popup_.options[popup_.highlight].action);
            if (setting!=Control::none) adjustLyricSetting(setting,code==VK_RIGHT?1:-1);
        }
        if (code==VK_RETURN && popup_.highlight>=0) runOption(popup_.highlight,popup_.descending);
    } else if (panel_==Panel::picker) {
        if (picker_.managing()) {
            const int index=picker_.cursor;
            if (code==VK_INSERT || code==VK_ADD) popupClick({Control::addLyricFolder});
            else if (code==VK_DELETE) changeLyricFolder({Control::removeLyricFolder,index});
            else if (code==VK_UP || code==VK_DOWN) {
                if (GetKeyState(VK_CONTROL)<0)
                    changeLyricFolder({code==VK_UP?Control::lyricFolderUp:Control::lyricFolderDown,index});
                else changeLyricFolder({Control::lyricFolderRow,index+(code==VK_UP?-1:1)});
            } else if (code==VK_RETURN) choosePaths();
            return;
        }
        if (code==VK_BACK) popupClick({Control::browseUp});
        if (code=='L' && GetKeyState(VK_CONTROL)<0) popupClick({Control::browsePath});
        if (code=='A' && GetKeyState(VK_CONTROL)<0) pickerSelectAll();
        if ((code==VK_UP || code==VK_DOWN) && !picker_.entries.empty()) {
            int i=std::clamp(picker_.cursor+(code==VK_DOWN?1:-1),0,static_cast<int>(picker_.entries.size())-1);
            pickerSelect(i,GetKeyState(VK_SHIFT)<0,false);
            auto v=ui_.browser;
            float y=i*Picker::rowHeight;
            picker_.scroll=std::clamp(picker_.scroll,std::min(y,y+Picker::rowHeight-v.height()),y);
            picker_.scroll=std::clamp(picker_.scroll,0.f,picker_.range(v));
        }
        if (code==VK_RETURN) {
            if (picker_.selected.size()==1 && picker_.entries[*picker_.selected.begin()].folder)
                navigate(picker_.entries[*picker_.selected.begin()].path);
            else choosePaths();
        }
    } else if (code==VK_RETURN) {
        if (panel_==Panel::confirm && popup_.action==Action::discardExit) {
            if (!statePath_.empty()) closePlayer();
            else saveCopyAndClose();
            return;
        }
        acceptPopup();
    }
    refresh();
}

void App::drawPopup() {
    auto& t=palette();
    auto r=ui_.panel;
    if (panel_==Panel::commands) {
        const auto album=popup_.action==Action::sortAlbum?lib_.find(popup_.row.group):nullptr;
        if (album) {
            const float bottom=r.top+Popup::sortHeader;
            g_.text(L"当前排序",{r.left+16,r.top,r.left+80,bottom},13,t.secondary,500);
            g_.text(album->manualOrder?L"手动排序":sortLabel(album->sorting),
                    {r.left+82,r.top,r.right-16,bottom},14,t.accent,700,Align::right);
            g_.fill({r.left+14,bottom-1,r.right-14,bottom},t.rail);
        }
        for (int i=0;i<static_cast<int>(popup_.options.size());++i) {
            auto b=optionBox(r,i,popup_);
            const auto& opt=popup_.options[i];
            if (album) {
                const bool mouse=hover_.control==Control::sortAsc || hover_.control==Control::sortDesc ||
                                 hover_.control==Control::choice;
                const bool hot=mouse?hover_.index==i:popup_.highlight==i;
                const auto field=static_cast<SortField>(i);
                const bool selected=field==album->sorting.field && !album->manualOrder;
                const auto ink=selected?t.accent:t.ink;
                if (hot || selected) g_.fill(b,selected?t.light:t.hover,8);
                if (selected) g_.fill(box(b.left+2,b.cy(),3,19),t.accent,1.5f);
                g_.icon(sortIcons[i],b.left+18,b.cy(),18,selected?ink:t.secondary);
                g_.text(opt.label,{b.left+36,b.top,b.right-108,b.bottom},14,ink,selected?700:400);
                if (field==SortField::random) {
                    const auto button=box(b.right-56,b.cy(),100,27);
                    if (selected || hot) g_.fill(button,selected?(hot?t.hot:t.accent):t.light,7);
                    g_.text(selected?L"重新打乱":L"打乱顺序",button,13,
                            selected?onAccent():hot?t.accent:t.secondary,500,center);
                    continue;
                }
                for (bool desc:{false,true}) {
                    const auto button=sortButton(b,desc);
                    const bool over=hot && desc==(mouse?hover_.control==Control::sortDesc:popup_.descending);
                    const bool active=selected && album->sorting.descending==desc;
                    if (active) g_.fill(button,over?t.hot:t.accent,7);
                    else if (over) g_.outline(button.inset(.5f),t.accent,7);
                    g_.text(desc?L"倒序":L"顺序",button,13,active?onAccent():over?t.accent:t.secondary,active?650:500,center);
                }
                continue;
            }
            bool hot=hover_==Hit{Control::choice,i} || (hover_.control!=Control::choice && popup_.highlight==i);
            if (const auto setting=lyricControl(opt.action);setting!=Control::none) {
                if (setting==Control::lyricMode) {
                    const float width=b.width()*.5f;
                    const float height=std::min(30.f,b.height()-2);
                    g_.fill(box(b.cx(),b.cy(),b.width()-4,height),hot?t.hover:t.light,8);
                    for (int side:{-1,1}) {
                        const auto slot=box(b.cx()+side*(width-2)*.5f,b.cy(),width-6,height-4);
                        const bool active=lib_.session.lyricsByLine==(side>0);
                        const bool over=hover_==Hit{setting,side};
                        if (active) g_.fill(slot,over?t.hot:t.accent,6);
                        g_.text(side>0?L"逐行优先":L"逐字优先",slot,13,active?onAccent():over?t.accent:t.ink,
                                active?650:500,center);
                    }
                    continue;
                }
                if (hot) g_.fill(b,t.hover,8);
                const bool density=setting==Control::mistDensity,speed=setting==Control::mistSpeed;
                const bool spacing=setting==Control::lyricSpacing,timing=setting==Control::lyricTiming;
                auto& s=lib_.session;
                const int value=timing?lyricDelay_:density?s.mistDensity:speed?s.mistSpeed:s.lyricSetting(ui_.sideLyrics,spacing);
                const int low=density || speed?0:spacing?Session::minLyricSpacing:Session::minLyricSize;
                const int high=density?Session::maxMistDensity:speed?Session::maxMistSpeed:Session::lyricLimit(ui_.sideLyrics,spacing);
                const auto label=timing?decimalLabel(value/1000.,1,value>0)+L"s":
                                 speed?decimalLabel(value*.1,1)+L"×":std::to_wstring(value)+(density?L"%":L"");
                g_.text(opt.label,{b.left+14,b.top,b.left+82,b.bottom},14,t.ink);
                for (int change=-1;change<=1;++change) {
                    const auto slot=lyricButton(b,change);
                    const bool over=hover_==Hit{setting,change};
                    const bool disabled=timing?!timingEnabled(lyrics_.timed,value,change):value+change<low || value+change>high;
                    const auto ink=disabled?t.secondary:over?onAccent():t.accent;
                    const float x=slot.cx(),y=slot.cy();
                    if (change || over) g_.fill(box(x,y,change?28:slot.width()-4,26),disabled?t.hover:over?t.accent:t.light,7);
                    if (!change) g_.text(label,slot,timing || density || speed?13.f:14.f,over?ink:t.ink,600,center);
                    else {
                        g_.line({x-5,y},{x+5,y},ink);
                        if (change>0) g_.line({x,y-5},{x,y+5},ink);
                    }
                }
                continue;
            }
            if (hot || opt.checked) g_.fill(b,hot?t.hover:t.light,8);
            auto color=opt.danger?t.error():opt.checked?t.accent:t.ink;
            const float inset=opt.action==Action::add?14.f:29.f;
            g_.text(opt.label,{b.left+14,b.top,b.right-inset,b.bottom},14,color,opt.checked?600:400);
            if (opt.action==Action::refreshAlbum) g_.icon(Icon::refresh,b.right-18,b.cy(),16,t.secondary);
            if (opt.checked) g_.path({{b.right-24,b.cy()},{b.right-20,b.cy()+4},{b.right-12,b.cy()-5}},color,2);
        }
        return;
    }
    const bool slim=r.width()<280;
    const float titleInset=slim?15.f:panel_==Panel::info?18.f:23.f;
    const bool catalog=panel_==Panel::picker && picker_.catalog.has_value();
    g_.text(catalog?L"Navidrome":popup_.title,{r.left+titleInset,r.top+10,r.right-52,r.top+46},slim?15.f:17.f,t.ink,600);
    if (hover_.control==Control::dismiss) g_.fill(ui_.panelClose,t.hover,8);
    g_.icon(Icon::close,ui_.panelClose.cx(),ui_.panelClose.cy(),16,t.secondary);
    if (catalog) {drawCatalog();return;}
    bool picker=panel_==Panel::picker;
    bool folder=panel_==Panel::confirm && popup_.action==Action::folderChoice;
    const bool recovery=panel_==Panel::confirm && popup_.action==Action::discardExit;
    if ((picker && !picker_.managing()) || panel_==Panel::edit) {
        g_.fill(ui_.editBox,t.hover,8);
        if (edit_) g_.outline(ui_.editBox,t.accent,8);
    }
    if (panel_==Panel::about) {
        const float y=r.top, left=r.left+14;
        const auto version=box(r.right-42,y+63,56,23);
        g_.logo(box(left+15,y+63,30,30),t.accent,onAccent());
        g_.text(L"MyMusic",{left+38,y+48,version.left-2,y+79},17,t.ink,700);
        g_.fill(version,t.light,7);
        g_.text(L"v" MYMUSIC_VERSION,version,12,t.accent,600,center);
        g_.text(L"作者  " MYMUSIC_AUTHOR "   ·   GPL v3",{left,y+80,r.right-14,y+104},13,t.secondary,500);
        auto external=[&](Rect link,const wchar_t* label,Hit target,int tab) {
            const bool hot=hover_==target || popup_.highlight==tab;
            g_.fill(link,hot?t.light:t.hover,9);
            g_.text(label,{link.left,link.top,link.right-14,link.bottom},14,hot?t.accent:t.ink,600,center);
            const auto a=link.right-14,b=link.cy();
            g_.path({{a-4,b+4},{a+4,b-4}},t.accent,1.6f);
            g_.path({{a-3,b-4},{a+4,b-4},{a+4,b+3}},t.accent,1.6f);
        };
        external(ui_.aboutLinks[0],L"GitHub",{Control::projectLink,0},0);
        external(ui_.aboutLinks[1],L"Gitee",{Control::projectLink,1},1);
        std::wstring status;
        bool busy=false,newer=false;
        if (update_) {
            const auto state=update_->status.load();
            if (state==updates::Status::checking) {busy=true;status=L"正在检查…";}
            else if (state==updates::Status::failed) status=L"检查失败，请重试";
            else {
                newer=state==updates::Status::newer;
                status=L"最新版本  "+update_->result->tag;
            }
        }
        if (linkFailed_) status=L"无法打开浏览器";
        if (!status.empty())
            g_.text(status,{left,y+191,r.right-14,y+219},13,newer?t.accent:t.secondary,500,center);
        const bool hot=hover_.control==Control::checkUpdate || popup_.highlight==2;
        g_.fill(ui_.updateBtn,busy?t.hover:hot?t.hot:t.accent,9);
        g_.text(busy?L"检查中…":L"检查更新",ui_.updateBtn,14,busy?t.secondary:onAccent(),600,center);
        return;
    }
    if (picker) drawPicker();
    if (panel_==Panel::formats) drawFormats();
    if (panel_==Panel::info) {
        drawInfo();
    } else if (panel_==Panel::confirm) {
        const bool twoLines=popup_.message.find(L'\n')!=std::wstring::npos;
        g_.text(popup_.message,{r.left+titleInset,r.top+(twoLines?46:56),r.right-titleInset,r.top+(twoLines?91:86)},
                slim?13.f:14.f,t.ink);
        if (recovery) {
            g_.text(L"选择“不保存并退出”将丢失本次更改。",{r.left+16,r.top+86,r.right-16,r.top+110},13,t.secondary);
            auto choice=[&](Rect b,Control c,const wchar_t* text,bool enabled) {
                g_.fill(b,hover_.control==c?t.light:t.hover,9);
                g_.text(text,b,14,enabled?t.accent:t.secondary,600,center);
            };
            choice(ui_.retryBtn,Control::retrySave,L"重试保存",!statePath_.empty());
            choice(ui_.saveCopyBtn,Control::saveCopy,L"另存并退出",true);
        } else if (!folder) {
            const auto hint=popup_.action==Action::deletePreset?
                (slim?L"保留音效，预设无法恢复。":L"当前音效会保留，删除后无法恢复此预设。"):L"磁盘上的音频文件会保留。";
            if (popup_.action==Action::empty || popup_.action==Action::erase) {
                const auto album=lib_.find(popup_.row.group);
                if (album && !album->folders.empty())
                    g_.text(L"将解除文件夹关联。",{r.left+24,r.top+116,r.right-24,r.top+141},13,t.secondary);
            }
            g_.text(hint,{r.left+24,r.top+91,r.right-24,r.top+118},13,t.secondary);
        }
    }
    if (folder || (picker && (picker_.mode==Picker::Mode::music || picker_.sourcePicker())))
        drawCheckBox(L"包含子文件夹",picker_.recursive,hover_.control==Control::recursive);
    auto danger=panel_==Panel::confirm && !folder;
    auto text=recovery?L"不保存并退出":panel_==Panel::formats?L"保存":
        picker?(picker_.managing()?L"保存":picker_.adding()?L"添加":L"确认选择"):folder?L"导入":danger?
        (popup_.action==Action::erase || popup_.action==Action::deletePreset?L"删除":L"清空"):
        popup_.action==Action::newPreset?L"保存":L"确定";
    drawPopupButtons(text,danger);
}

void App::drawPopupButtons(std::wstring_view text,bool danger,bool enabled) {
    auto& t=palette();
    auto ok=ui_.acceptBtn;
    bool hot=hover_.control==Control::accept;
    g_.fill(ok,!enabled?t.hover:danger?(hot?0xB53250:0xC44157):(hot?t.hot:t.accent),9);
    g_.text(text,ok,14,!enabled?t.secondary:danger?0xFFFFFF:onAccent(),600,center);
    if (panel_!=Panel::info) {
        auto cancel=ui_.cancelBtn;
        g_.fill(cancel,hover_.control==Control::cancel?t.light:t.hover,9);
        g_.text(L"取消",cancel,14,t.ink,500,center);
    }
}
