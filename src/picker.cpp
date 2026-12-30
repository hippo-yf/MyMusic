#include "app.h"
#include <shlobj.h>
#include <algorithm>
#include <cmath>

namespace fs=std::filesystem;
namespace {constexpr auto center=Align::center;}

float Picker::range(Rect list) const {
    return std::max(0.f,static_cast<float>(entries.size())*rowHeight-list.height());
}
Rect Picker::thumb(Rect list) const {
    if (range(list)<=0) return {};
    float length=std::max(25.f,list.height()*list.height()/(list.height()+range(list)));
    return box(list.right-6,list.top+length/2+(list.height()-length)*scroll/range(list),12,length);
}

void App::openPicker(int destination,bool lyricsOnly) {
    if (lyricsOnly && !lib_.current()) return;
    picker_={};
    picker_.lyricsOnly=lyricsOnly;
    picker_.destination=destination;
    picker_.recursive=lib_.recursive;
    picker_.places.push_back({{},L"此电脑",true});
    auto place=[this](REFKNOWNFOLDERID id,const wchar_t* label) {
        PWSTR p=nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id,0,nullptr,&p))) {
            picker_.places.push_back({p,label,true});
            CoTaskMemFree(p);
        }
    };
    place(FOLDERID_Music,L"音乐");
    place(FOLDERID_Desktop,L"桌面");
    place(FOLDERID_Downloads,L"下载");
    place(FOLDERID_Documents,L"文档");
    auto group=lib_.find(destination);
    if (group && !group->folders.empty())
        picker_.places.push_back({group->folders.back().root,L"最近加入",true});
    popup_={};
    popup_.title=group?L"添加到「"+group->name+L"」":L"选择音乐或文件夹";
    auto folder=lib_.session.directory;
    if (lyricsOnly) {
        popup_.title=L"选择歌词文件";
        popup_.trackPath=lib_.current()->path;
        folder=popup_.trackPath.parent_path();
        picker_.places.push_back({folder,L"曲目目录",true});
    }
    openPanel(Panel::picker);
    if (folder.empty() && group && !group->folders.empty()) folder=group->folders.back().root;
    if (folder.empty() && picker_.places.size()>1) folder=picker_.places[1].path;
    navigate(folder);
}

void App::navigate(fs::path path) {
    closeEditor();
    if (!path.empty()) {
        if (path.is_relative()) path=picker_.folder/path;
        path=path.lexically_normal();
        if (path!=path.root_path() && path.filename().empty()) path=path.parent_path();
        if (picker_.lyricsOnly?lyrics::supported(path):isAudio(path)) {
            std::error_code ec;
            if (fs::is_regular_file(path,ec)) {
                if (picker_.lyricsOnly) {
                    openPanel(Panel::none);
                    if (!lib_.current() || lib_.current()->path!=popup_.trackPath) toast(L"当前曲目已切换");
                    else loadLyrics(path);
                    return;
                }
                auto dest=picker_.destination;
                lib_.session.directory=path.parent_path();
                openPanel(Panel::none);
                add({path},dest);
                return;
            }
        }
    }
    picker_.folder=path;
    picker_.selected.clear();
    picker_.entries.clear();
    picker_.cursor=picker_.anchor=-1;
    picker_.warning.clear();
    picker_.scroll=0;
    picker_.loading=true;
    imports_.browse(path,[this,request=++browseId_](std::vector<BrowserEntry> entries,bool error) {
        if (request!=browseId_ || panel_!=Panel::picker) return;
        picker_.loading=false;
        picker_.entries=std::move(entries);
        if (error) picker_.warning=L"无法访问此目录，请检查路径或换一个目录。";
        else if (!picker_.lyricsOnly) lib_.session.directory=picker_.folder;
        hover_=cursorHit();
        refreshSurface(floating_.window!=nullptr);
    },picker_.lyricsOnly);
    refresh();
}

void App::pickerSelect(int index,bool extend,bool toggle) {
    auto& p=picker_;
    if (index<0 || index>=static_cast<int>(p.entries.size())) return;
    p.warning.clear();
    if (p.lyricsOnly) extend=toggle=false;
    p.cursor=index;
    if (extend && p.anchor>=0) {
        if (!toggle) p.selected.clear();
        for (int i=std::min(p.anchor,index);i<=std::max(p.anchor,index);++i) p.selected.insert(i);
    } else {
        p.anchor=index;
        if (!toggle) p.selected.clear();
        if (p.selected.contains(index)) p.selected.erase(index);
        else p.selected.insert(index);
    }
}

void App::choosePaths(bool currentFolder) {
    if (picker_.loading) return;
    if (edit_) {
        auto typed=editorText();
        if (typed!=picker_.folder.native() && typed!=L"此电脑") {navigate(typed);return;}
        closeEditor();
    }
    Paths paths;
    if (picker_.lyricsOnly) {
        if (picker_.selected.size()!=1) {picker_.warning=L"请选择一个歌词文件";refresh();return;}
        navigate(picker_.entries[*picker_.selected.begin()].path);
        return;
    }
    if (currentFolder && !picker_.folder.empty()) paths.push_back(picker_.folder);
    else for (auto index:picker_.selected) paths.push_back(picker_.entries[index].path);
    if (paths.empty()) {picker_.warning=L"请先选择音乐或文件夹";refresh();return;}
    for (auto& p:paths) {
        std::error_code ec;
        if (!fs::exists(p,ec)) {picker_.warning=L"选择的文件或目录已不可用";refresh();return;}
    }
    int destination=picker_.destination;
    lib_.recursive=picker_.recursive;
    openPanel(Panel::none);
    add(std::move(paths),destination);
}

void App::drawPicker() {
    auto& p=picker_;
    auto& t=palette();
    auto r=ui_.panel;
    auto b=ui_.browser;
    auto up=ui_.upBtn;
    g_.fill(up,hover_.control==Control::browseUp?t.light:t.hover,8);
    g_.path({{up.cx()-6,up.cy()-1},{up.cx(),up.cy()-7},{up.cx()+6,up.cy()-1}},t.ink,1.8f);
    g_.line({up.cx(),up.cy()-7},{up.cx(),up.cy()+7},t.ink,1.8f);
    if (!edit_) g_.text(p.folder.empty()?L"此电脑":p.folder.native(),ui_.editBox.inset(7),13,t.ink);
    for (int i=0;ui_.places.width()>0 && i<static_cast<int>(p.places.size());++i) {
        auto& place=p.places[i];
        auto rect=box(ui_.places.cx(),ui_.places.top+i*38.f+17,ui_.places.width(),34);
        bool selected=place.path==p.folder;
        if (selected || hover_==Hit{Control::browsePlace,i}) g_.fill(rect,selected?t.light:t.hover,8);
        g_.icon(Icon::folder,rect.left+19,rect.cy(),17,selected?t.accent:t.secondary);
        g_.text(place.name,{rect.left+36,rect.top,rect.right-5,rect.bottom},13,selected?t.accent:t.ink,500);
    }
    if (ui_.places.width()>0) g_.fill({b.left-6,b.top,b.left-5,b.bottom},t.rail);
    g_.clip(b);
    if (p.entries.empty()) g_.text(p.loading?L"正在读取目录…":p.lyricsOnly?L"没有歌词或子文件夹":L"没有音频或子文件夹",b,14,t.secondary,400,center);
    for (int i=static_cast<int>(p.scroll/Picker::rowHeight);i<static_cast<int>(p.entries.size());++i) {
        auto& entry=p.entries[i];
        float y=b.top+(i+.5f)*Picker::rowHeight-p.scroll;
        if (y-Picker::rowHeight/2>=b.bottom) break;
        auto row=box(b.cx()-6,y,b.width()-14,Picker::rowHeight-2);
        bool selected=p.selected.contains(i);
        if (selected || hover_==Hit{Control::browseEntry,i} || hover_==Hit{Control::browseInto,i})
            g_.fill(row,selected?t.light:t.hover,7);
        if (!p.folder.empty() && !p.lyricsOnly) {
            auto check=box(row.left+16,y,15,15);
            if (selected) {
                g_.fill(check,t.accent,4);
                g_.path({{check.cx()-4,y},{check.cx()-1,y+3},{check.cx()+4,y-3}},onAccent(),1.6f);
            } else g_.outline(check,t.rail,4,1.3f);
        }
        auto iconX=row.left+(p.lyricsOnly?20.f:42.f);
        g_.icon(entry.folder?Icon::folder:Icon::note,iconX,y,17,t.accent);
        g_.text(entry.name,{iconX+15,row.top,row.right-(entry.folder?32:6),row.bottom},13,selected?t.accent:t.ink,500);
        if (entry.folder) g_.icon(Icon::chevron,row.right-18,y,15,t.secondary);
    }
    g_.unclip();
    if (p.range(b)>0) {
        auto thumb=p.thumb(b);
        g_.fill(box(thumb.cx(),thumb.cy(),5,thumb.height()),t.rail,3);
    }
    std::wstring summary;
    if (!p.warning.empty()) summary=p.warning;
    else if (p.lyricsOnly) summary=p.selected.empty()?L"ASS · LRC · ELRC · YRC · SRT · TXT":p.entries[*p.selected.begin()].name;
    else if (p.selected.empty()) summary=p.destination>0?L"所选单曲和文件夹都会加入这张专辑。":
        L"单曲加入"+defaultAlbumLabel()+(b.width()<280?L"，文件夹新建专辑。":L"，每个文件夹新建一张专辑。");
    else {
        int folders=0;
        for (auto i:p.selected) if (p.entries[i].folder) ++folders;
        auto songs=p.selected.size()-folders;
        auto s=std::to_wstring(songs),f=std::to_wstring(folders);
        auto list=lib_.find(p.destination);
        if (b.width()<250 || list) {
            summary=L"已选 "+s+L" 个文件、"+f+L" 个文件夹";
            if (b.width()>=250 && list) summary+=L"    加入「"+list->name+L"」";
        } else if (songs && folders)
            summary=s+L" 首加入"+defaultAlbumLabel()+L"，按文件夹新建 "+f+L" 张专辑";
        else if (folders) summary=L"将按文件夹新建 "+f+L" 张专辑";
        else summary=L"将添加 "+s+L" 首单曲到"+defaultAlbumLabel();
    }
    g_.text(summary,{r.left+16,b.bottom+6,r.right-16,b.bottom+37},b.width()<250?12.f:13.f,t.secondary);
    if (!p.folder.empty() && !p.lyricsOnly) {
        if (hover_.control==Control::browseCurrent) g_.fill(ui_.currentBtn,t.light,8);
        g_.text(L"选当前目录",ui_.currentBtn,13,t.accent,600,center);
    }
}
