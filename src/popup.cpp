#include "app.h"
#include "mymusic_version.h"
#include <windowsx.h>
#include <shellapi.h>
#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace {
constexpr auto center=Align::center;
constexpr float optionHeight=36;
Rect optionBox(Rect r,int i) {
    return {r.left+6,r.top+6+i*optionHeight,r.right-6,r.top+6+(i+1)*optionHeight};
}
LRESULT CALLBACK editorProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    if (msg==WM_KEYDOWN && (wp==VK_RETURN || wp==VK_ESCAPE)) {
        PostMessageW(GetParent(hwnd),wp==VK_RETURN?WM_APP+6:WM_APP+7,0,0);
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
    if (editFont_) DeleteObject(editFont_);
    if (editBrush_) DeleteObject(editBrush_);
    editFont_=nullptr;
    editBrush_=nullptr;
}

void App::startEditor(std::wstring text) {
    closeEditor();
    auto c=palette().hover;
    editBrush_=CreateSolidBrush(RGB((c>>16)&255,(c>>8)&255,c&255));
    editFont_=CreateFontW(-std::lround(14*scale_),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
    edit_=CreateWindowExW(0,L"EDIT",text.c_str(),WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,
                          0,0,1,1,window_,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!edit_) return;
    SetWindowSubclass(edit_,editorProc,1,0);
    SendMessageW(edit_,WM_SETFONT,reinterpret_cast<WPARAM>(editFont_),FALSE);
    SendMessageW(edit_,EM_SETLIMITTEXT,panel_==Panel::edit?80:32767,0);
    positionPopup();
    SetFocus(edit_);
    SendMessageW(edit_,EM_SETSEL,0,-1);
}

std::wstring App::editorText() const {
    std::wstring value(GetWindowTextLengthW(edit_)+1,L'\0');
    value.resize(GetWindowTextW(edit_,value.data(),static_cast<int>(value.size())));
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
        float x=std::clamp(popup_.anchor.x,10.f,std::max(10.f,w-width-10));
        float y=popup_.anchor.y;
        if (y+height>h-10) y-=height+8;
        y=std::max(10.f,y);
        r={x,y,x+width,y+height};
        return;
    }
    float width=panel_==Panel::picker?764.f:panel_==Panel::info?590.f:422.f;
    float height=panel_==Panel::picker?std::min(548.f,h-32):panel_==Panel::info?384.f:panel_==Panel::edit?176.f:205.f;
    if (panel_==Panel::about) {width=332;height=218;}
    width=std::min(width,w-(w<500?16:44));
    r=box(w/2,h/2,width,height);
    ui_.panelClose=box(r.right-27,r.top+27,32,32);
    ui_.acceptBtn=box(r.right-72,r.bottom-40,98,35);
    if (panel_==Panel::about) {
        const float link=(width-48)/2;
        ui_.aboutLinks[0]=box(r.cx()-5-link/2,r.top+133,link,32);
        ui_.aboutLinks[1]=box(r.cx()+5+link/2,r.top+133,link,32);
        ui_.updateBtn=box(r.right-70,r.top+185,102,32);
        return;
    }
    ui_.cancelBtn=box(r.right-178,r.bottom-40,92,35);
    ui_.checkBox={r.left+24,r.bottom-107,r.left+253,r.bottom-75};
    ui_.editBox={r.left+24,r.top+65,r.right-24,r.top+100};
    if (panel_==Panel::picker) {
        ui_.upBtn=box(r.left+38,r.top+76,36,34);
        ui_.editBox={r.left+67,r.top+58,r.right-22,r.top+94};
        if (width<580) {
            ui_.places={};
            ui_.browser={r.left+16,r.top+107,r.right-16,r.bottom-136};
            ui_.checkBox={r.left+22,r.bottom-96,r.left+144,r.bottom-64};
            ui_.currentBtn=box(r.right-74,r.bottom-80,118,32);
        } else {
            ui_.places={r.left+16,r.top+107,r.left+141,r.bottom-100};
            ui_.browser={r.left+152,r.top+107,r.right-20,r.bottom-100};
            ui_.checkBox={r.left+22,r.bottom-56,r.left+215,r.bottom-22};
            ui_.currentBtn=box(r.right-296,r.bottom-40,122,35);
        }
        if (picker_.lyricsOnly) {
            ui_.checkBox=ui_.currentBtn={};
            ui_.browser.bottom=r.bottom-100;
        }
    }
    if (edit_) {
        auto b=ui_.editBox;
        MoveWindow(edit_,std::lround((b.left+10)*scale_),std::lround((b.cy()-10)*scale_),
                   std::lround((b.width()-20)*scale_),std::lround(21*scale_),TRUE);
    }
}

void App::windowMenu(Point pos) {
    if (panel_>=Panel::confirm) return;
    popup_={};
    popup_.anchor=pos;
    auto& items=popup_.options;
    if (!mini_) items.push_back({L"窗口置顶",Action::togglePin,pinned_});
    if (!mini_) items.push_back({playlistHidden()?L"展开播放列表":L"收起播放列表",Action::togglePlaylist});
    items.push_back({mini_?L"恢复主窗口":L"小窗模式",Action::toggleMini});
    items.push_back({L"最小化",Action::minimize});
    if (!mini_) items.push_back({IsZoomed(window_)?L"还原":L"最大化",Action::maximize});
    items.push_back({L"关闭窗口",Action::close,false,true});
    openPanel(Panel::commands);
}

void App::menu(Hit button,Point pos) {
    popup_={};
    if (button.index>=0 && button.index<static_cast<int>(rows_.size())) popup_.row=rows_[button.index];
    auto row=popup_.row;
    auto& options=popup_.options;
    if (button.control==Control::mode) {
        for (int i=0;i<static_cast<int>(modeNames.size());++i)
            options.push_back({modeNames[i],Action::changeMode,static_cast<int>(lib_.mode)==i});
        pos.y=ui_[Control::mode].top-10-optionHeight*static_cast<float>(options.size())-12;
    } else if (row.track>=0) {
        if (auto list=lib_.find(row.group);list && list->valid(row.track))
            popup_.trackPath=list->items[row.track].path;
        options={{L"播放",Action::start},{L"音频信息",Action::details},{row.group==Library::singlesId?L"从列表移除":L"从专辑移除",Action::remove,false,true}};
    } else if (row.group) {
        options={{L"从头播放专辑",Action::start},{L"添加单曲或文件夹",Action::add},{L"重命名",Action::rename},
                 {L"清空专辑",Action::empty,false,true},{L"删除专辑",Action::erase,false,true}};
    } else options={{L"添加音乐或文件夹",Action::add},{L"新建专辑",Action::create}};
    if (auto list=lib_.find(row.group);list && list->manualOrder)
        options.insert(options.begin()+2,{L"恢复数字排序",Action::sortNumbers});
    if (button.control==Control::groupMore) pos.x-=204;
    popup_.anchor=pos;
    openPanel(Panel::commands);
}

Hit App::popupHit(Point point) {
    using enum Control;
    if (panel_==Panel::commands) {
        for (int i=0;i<static_cast<int>(popup_.options.size());++i)
            if (optionBox(ui_.panel,i).contains(point)) return {choice,i};
        return {panelBody};
    }
    if (ui_.panelClose.contains(point)) return {dismiss};
    if (panel_==Panel::about) {
        for (int i=0;i<2;++i) if (ui_.aboutLinks[i].contains(point)) return {projectLink,i};
        if (ui_.updateBtn.contains(point)) return {checkUpdate};
        return {panelBody};
    }
    if (ui_.acceptBtn.contains(point)) return {accept};
    if (panel_!=Panel::info && ui_.cancelBtn.contains(point)) return {cancel};
    if ((panel_==Panel::picker || (panel_==Panel::confirm && popup_.action==Action::folderChoice))
        && ui_.checkBox.contains(point)) return {recursive};
    if (panel_==Panel::picker) {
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

void App::runOption(int index) {
    if (index<0 || index>=static_cast<int>(popup_.options.size())) return;
    const auto action=popup_.options[index].action;
    auto row=popup_.row;
    openPanel(Panel::none);
    if (row.track>=0) {
        auto group=lib_.find(row.group);
        if (!group) return;
        auto it=std::find_if(group->items.begin(),group->items.end(),[&](const Track& t){return samePath(t.path,popup_.trackPath);});
        if (it==group->items.end()) return;
        row.track=static_cast<int>(it-group->items.begin());
    }
    switch (action) {
    case Action::chooseLyrics: case Action::automaticLyrics: case Action::reloadLyrics:
    case Action::earlierLyrics: case Action::laterLyrics: case Action::resetLyrics:
        lyricAction(action);break;
    case Action::togglePin: click({Control::pin});break;
    case Action::togglePlaylist: togglePlaylist();break;
    case Action::toggleMini: click({Control::mini});break;
    case Action::minimize: click({Control::minimize});break;
    case Action::maximize: click({Control::maximize});break;
    case Action::close: click({Control::close});break;
    case Action::changeMode:
        lib_.setMode(static_cast<Mode>(index));
        scheduleLevels();
        if (!player_.active() && !playback_.seconds && lib_.current() &&
            (lib_.mode==Mode::reverse || lib_.mode==Mode::order)) {
            auto list=lib_.active();
            list->select(list->first());
            updateCover();
        }
        break;
    case Action::start: playGroup(row.group,row.track); break;
    case Action::details: showDetails(row); break;
    case Action::sortNumbers:
        if (auto list=lib_.find(row.group)) {
            list->sortByFilename();
            rebuild(false);
            reveal(rowIndex({list->id,list->expanded?list->current:-1}));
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
    const bool back=(panel_==Panel::edit || panel_==Panel::confirm) && popup_.presetDialog();
    openPanel(back?Panel::eq:Panel::none);
}

void App::acceptPopup() {
    if ((panel_==Panel::edit || panel_==Panel::confirm) && popup_.presetDialog()) {
        commitPreset(popup_.action);
        return;
    }
    if (panel_==Panel::picker) {choosePaths();return;}
    int id=popup_.row.group;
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
    openPanel(Panel::none);
    if (popup_.action==Action::folderChoice) {
        lib_.recursive=picker_.recursive;
        add(std::move(popup_.dropped),popup_.autoplay,false,id,popup_.startup);
        return;
    }
    if (popup_.action==Action::clear || id==lib_.activeId) {
        stop();
        lib_.activeId=0;
        updateCover();
    }
    if (popup_.action==Action::clear) {
        adding_.clear();
        refreshing_.clear();
        lib_.clear();
    } else {
        adding_.erase(id);
        refreshing_.erase(id);
        if (popup_.action==Action::erase) lib_.remove(id);
        else if (auto list=lib_.find(id)) list->clear();
    }
    rebuild();
}

void App::popupClick(Hit hit) {
    using enum Control;
    switch (hit.control) {
    case checkUpdate:
        if (panel_==Panel::about && (!update_ || update_->status!=updates::Status::checking)) {
            linkFailed_=false;
            update_=updates::start(window_);
        }
        break;
    case projectLink: {
        if (panel_!=Panel::about) break;
        const auto url=updates::homepage(hit.index?updates::Host::gitee:updates::Host::github);
        linkFailed_=reinterpret_cast<INT_PTR>(ShellExecuteW(window_,L"open",url,nullptr,nullptr,SW_SHOWNORMAL))<=32;
        break;
    }
    case choice: runOption(hit.index);break;
    case cancel: cancelPopup();break;
    case accept: acceptPopup();break;
    case recursive: picker_.recursive=!picker_.recursive;break;
    case browsePath: startEditor(picker_.folder.empty()?L"此电脑":picker_.folder.native());break;
    case browseUp: navigate(picker_.folder==picker_.folder.root_path()?std::filesystem::path{}:picker_.folder.parent_path());break;
    case browsePlace: navigate(picker_.places[hit.index].path);break;
    case browseInto: navigate(picker_.entries[hit.index].path);break;
    case browseEntry: pickerSelect(hit.index,GetKeyState(VK_SHIFT)<0,GetKeyState(VK_CONTROL)<0 ||
                         cursor_.x<ui_.browser.left+33);break;
    case browseCurrent:
        if (!picker_.folder.empty() && !picker_.loading) choosePaths(true);
        break;
    default:break;
    }
    refresh();
}

void App::popupKey(UINT code) {
    if (code==VK_ESCAPE) {cancelPopup();return;}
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
        if (code==VK_DOWN || code==VK_UP) {
            if (popup_.highlight<0) popup_.highlight=code==VK_DOWN?0:count-1;
            else popup_.highlight=(popup_.highlight+count+(code==VK_DOWN?1:-1))%count;
        }
        if (code==VK_RETURN && popup_.highlight>=0) runOption(popup_.highlight);
    } else if (panel_==Panel::picker) {
        if (code==VK_BACK) popupClick({Control::browseUp});
        if (code=='L' && GetKeyState(VK_CONTROL)<0) popupClick({Control::browsePath});
        if (code=='A' && GetKeyState(VK_CONTROL)<0 && !picker_.folder.empty() && !picker_.lyricsOnly)
            for (int i=0;i<static_cast<int>(picker_.entries.size());++i) picker_.selected.insert(i);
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
    } else if (code==VK_RETURN) acceptPopup();
    refresh();
}

void App::drawPopup() {
    auto& t=palette();
    auto r=ui_.panel;
    if (panel_==Panel::commands) {
        for (int i=0;i<static_cast<int>(popup_.options.size());++i) {
            auto b=optionBox(r,i);
            const auto& opt=popup_.options[i];
            bool hot=hover_==Hit{Control::choice,i} || (hover_.control!=Control::choice && popup_.highlight==i);
            if (hot || opt.checked) g_.fill(b,hot?t.hover:t.light,8);
            auto color=opt.danger?(t.dark()?0xFF92A1:0xBC4054):opt.checked?t.accent:t.ink;
            g_.text(opt.label,{b.left+14,b.top,b.right-29,b.bottom},14,color,opt.checked?600:400);
            if (opt.checked) g_.path({{b.right-24,b.cy()},{b.right-20,b.cy()+4},{b.right-12,b.cy()-5}},color,2);
        }
        return;
    }
    g_.text(popup_.title,{r.left+23,r.top+10,r.right-60,r.top+46},17,t.ink,600);
    if (hover_.control==Control::dismiss) g_.fill(ui_.panelClose,t.hover,8);
    g_.icon(Icon::close,ui_.panelClose.cx(),ui_.panelClose.cy(),16,t.secondary);
    bool picker=panel_==Panel::picker;
    bool folder=panel_==Panel::confirm && popup_.action==Action::folderChoice;
    if (picker || panel_==Panel::edit) {
        g_.fill(ui_.editBox,t.hover,8);
        if (edit_) g_.outline(ui_.editBox,t.accent,8);
    }
    if (panel_==Panel::about) {
        const float y=r.top, left=r.left+19;
        g_.logo(box(left+24,y+78,48,48),t.accent,onAccent());
        g_.text(L"MyMusic",{left+62,y+50,left+166,y+81},21,t.ink,700);
        g_.fill(box(left+201,y+66,66,24),t.light,7);
        g_.text(L"v" MYMUSIC_VERSION,box(left+201,y+66,66,24),13,t.accent,600,center);
        g_.text(L"作者  " MYMUSIC_AUTHOR "   ·   GPL v3",{left+63,y+80,r.right-16,y+104},13,t.secondary,500);
        auto external=[&](Rect link,const wchar_t* label,Hit target,int tab) {
            const bool hot=hover_==target || popup_.highlight==tab;
            g_.fill(link,hot?t.light:t.hover,9);
            g_.text(label,{link.left,link.top,link.right-14,link.bottom},14,hot?t.accent:t.ink,600,center);
            const auto a=link.right-24,b=link.cy();
            g_.path({{a-4,b+4},{a+4,b-4}},t.accent,1.6f);
            g_.path({{a-3,b-4},{a+4,b-4},{a+4,b+3}},t.accent,1.6f);
        };
        external(ui_.aboutLinks[0],L"GitHub 主页",{Control::projectLink,0},0);
        external(ui_.aboutLinks[1],L"Gitee 主页",{Control::projectLink,1},1);
        g_.path({{left,y+159},{r.right-19,y+159}},t.rail,1);
        std::wstring status=L"尚未检查更新";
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
        g_.text(status,{left+2,y+167,ui_.updateBtn.left-6,y+203},13,newer?t.accent:t.secondary,500);
        const bool hot=hover_.control==Control::checkUpdate || popup_.highlight==2;
        g_.fill(ui_.updateBtn,busy?t.hover:hot?t.hot:t.accent,9);
        g_.text(busy?L"检查中…":L"检查更新",ui_.updateBtn,14,busy?t.secondary:onAccent(),600,center);
        return;
    }
    if (picker) drawPicker();
    if (panel_==Panel::info) {
        auto list=lib_.find(popup_.row.group);
        if (list) {
            auto it=std::find_if(list->items.begin(),list->items.end(),[&](const auto& item){return samePath(item.path,popup_.trackPath);});
            if (it!=list->items.end()) {
                const auto& item=*it;
                auto& data=item.info;
                g_.text(item.displayName(),{r.left+24,r.top+56,r.right-24,r.top+86},17,t.accent,600);
                g_.text(item.artist.empty()?list->name:item.artist,{r.left+24,r.top+85,r.right-24,r.top+108},13,t.secondary);
                g_.text(formatInfo(item),{r.left+24,r.top+113,r.right-24,r.top+140},14,t.ink,500);
                auto more=L"时长  "+timeLabel(item.duration,true);
                if (data.bits) more+=std::format(L"     位深  {} bit",data.bits);
                if (data.channels) more+=std::format(L"     声道  {}",data.channels);
                g_.text(more,{r.left+24,r.top+143,r.right-24,r.top+170},13,t.ink);
                auto bytes=std::format(L"文件大小  {} 字节",data.bytes);
                if (item.level.audible()) bytes+=std::format(L"     {} RMS  {:.1f} dBFS",item.level.sampled?L"抽样":L"整曲",20*std::log10(item.level.rms));
                g_.text(bytes,{r.left+24,r.top+174,r.right-24,r.top+203},13,t.secondary);
                if (!item.title.empty() && item.title!=item.displayName())
                    g_.text(L"标签标题  "+item.title,{r.left+24,r.top+206,r.right-24,r.top+232},13,t.secondary);
                g_.text(item.path.parent_path().native(),{r.left+24,r.top+246,r.right-24,r.top+272},13,t.secondary);
                g_.text(item.path.filename().native(),{r.left+24,r.top+273,r.right-24,r.top+300},13,t.ink);
            }
        }
    } else if (panel_==Panel::confirm) {
        g_.text(popup_.message,{r.left+24,r.top+56,r.right-24,r.top+86},14,t.ink);
        if (!folder) g_.text(popup_.action==Action::deletePreset?L"当前音效会保留，删除后无法恢复此预设。":L"磁盘上的音频文件会保留。",{r.left+24,r.top+91,r.right-24,r.top+118},13,t.secondary);
    }
    if (folder || (picker && !picker_.lyricsOnly)) {
        auto b=ui_.checkBox;
        auto mark=box(b.left+9,b.cy(),17,17);
        if (picker_.recursive) {
            g_.fill(mark,t.accent,5);
            g_.path({{mark.cx()-4,b.cy()},{mark.cx()-1,b.cy()+3},{mark.cx()+5,b.cy()-4}},onAccent(),1.7f);
        } else g_.outline(mark,t.secondary,5,1.3f);
        g_.text(L"包含子文件夹",{b.left+26,b.top,b.right,b.bottom},13,t.ink);
    }
    auto ok=ui_.acceptBtn;
    auto danger=panel_==Panel::confirm && !folder;
    auto text=picker?L"确认选择":folder?L"导入":danger?
        (popup_.action==Action::erase || popup_.action==Action::deletePreset?L"删除":L"清空"):
        popup_.action==Action::newPreset?L"保存":L"确定";
    bool hot=hover_.control==Control::accept;
    g_.fill(ok,danger?(hot?0xB53250:0xC44157):(hot?t.hot:t.accent),9);
    g_.text(text,ok,14,danger?0xFFFFFF:onAccent(),600,center);
    if (panel_!=Panel::info) {
        auto cancel=ui_.cancelBtn;
        g_.fill(cancel,hover_.control==Control::cancel?t.light:t.hover,9);
        g_.text(L"取消",cancel,14,t.ink,500,center);
    }
}
