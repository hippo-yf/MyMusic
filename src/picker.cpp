#include "app.h"
#include "archive.h"
#include <shlobj.h>
#include <algorithm>
#include <cmath>

namespace fs=std::filesystem;
namespace {constexpr auto center=Align::center;}

float Picker::range(Rect list) const {
    const auto count=catalog?catalog->page.rows.size():managing()?lyricFolders.size():entries.size();
    return std::max(0.f,static_cast<float>(count)*stride(list)-list.height());
}
Rect Picker::thumb(Rect list) const {
    if (range(list)<=0) return {};
    float length=std::max(25.f,list.height()*list.height()/(list.height()+range(list)));
    return box(list.right-6,list.top+length/2+(list.height()-length)*scroll/range(list),12,length);
}

void App::openPicker(int destination,Picker::Mode mode) {
    if (mode==Picker::Mode::lyricFile && !lib_.current()) return;
    auto draft=std::move(picker_.lyricFolders);
    picker_={};
    picker_.mode=mode;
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
    if (!picker_.sourcePicker()) popup_={};
    popup_.title=group?L"添加到「"+group->name+L"」":L"选择音乐、文件夹或压缩包";
    if (group && group->formats.active()) popup_.title+=L"  ·  已按格式过滤";
    auto folder=lib_.session.directory;
    if (picker_.sourcePicker()) {
        const int i=popup_.replaceSource;
        popup_.title=i<0?L"添加来源":L"替换来源";
        picker_.recursive=popup_.sourceRecursive;
        if (i>=0 && i<int(popup_.sources.size())) {
            const auto& source=popup_.sources[i];
            if (!navidrome::remote(source.path)) folder=source.path.parent_path();
            if (source.folder) picker_.recursive=source.recursive;
        }
    } else if (picker_.adding()) {
        popup_.title=L"添加歌词文件夹";
        picker_.lyricFolders=std::move(draft);
        if (!picker_.lyricFolders.empty()) folder=picker_.lyricFolders.back().parent_path();
        else if (lib_.current() && !lib_.current()->remote()) folder=lib_.current()->path.parent_path();
        if (auto disk=archives::container(folder);!disk.empty()) folder=disk.parent_path();
    } else if (picker_.singleFile()) {
        popup_.title=L"选择歌词文件";
        popup_.row.group=lib_.activeId;
        popup_.trackPath=lib_.current()->path;
        popup_.trackNumber=lib_.current()->trackNumber();
        if (!lib_.current()->remote()) {
            folder=popup_.trackPath.parent_path();
            picker_.places.push_back({folder,L"曲目目录",true});
        }
    }
    openPanel(Panel::picker);
    if (folder.empty() && group && !group->folders.empty()) folder=group->folders.back().root;
    if (folder.empty() && picker_.places.size()>1) folder=picker_.places[1].path;
    if (group && !(picker_.sourcePicker()?popup_.formats:group->formats).allowsContainer(folder))
        folder=archives::container(folder).parent_path();
    navigate(folder);
}

void App::navigate(fs::path path) {
    closeEditor();
    const auto album=lib_.find(picker_.destination);
    auto formats=picker_.sourcePicker()?popup_.formats:(album?album->formats:ImportFilter{});
    if (picker_.sourcePicker()) formats.blocked=0;
    if (!path.empty()) {
        if (path.is_relative()) path=picker_.folder/path;
        path=path.lexically_normal();
        if (path!=path.root_path() && path.filename().empty()) path=path.parent_path();
        if (!formats.allowsContainer(path)) {
            picker_.warning=L"此压缩包已被专辑过滤";
            refresh();
            return;
        }
        if (!picker_.adding() && (picker_.singleFile()?lyrics::supported(path):(isAudio(path) || cue::isSheet(path)))) {
            if (archives::regular(path)) {
                if (picker_.singleFile()) {
                    openPanel(Panel::none);
                    if (!popup_.matchesCurrent(lib_)) toast(L"当前曲目已切换");
                    else loadLyrics(path);
                    return;
                }
                if (picker_.sourcePicker()) {finishSourcePicker({path});return;}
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
        if (error) picker_.warning=archives::container(picker_.folder).empty()?
            L"无法访问此目录，请检查路径或换一个目录。":L"无法读取压缩包，请检查文件、加密状态和 7z.dll。";
        else if (picker_.mode==Picker::Mode::music) lib_.session.directory=picker_.folder;
        hover_=cursorHit();
        refreshSurface(floating_.window!=nullptr);
    },picker_.singleFile(),picker_.adding(),std::move(formats));
    refresh();
}

void App::pickerSelect(int index,bool extend,bool toggle) {
    auto& p=picker_;
    auto* remote=p.catalog?&*p.catalog:nullptr;
    if (remote && (remote->loading || !remote->selectable())) return;
    if (index<0 || index>=int(remote?remote->page.rows.size():p.entries.size())) return;
    auto& selected=remote?remote->selected:p.selected;
    auto& anchor=remote?remote->anchor:p.anchor;
    (remote?remote->notice:p.warning).clear();
    (remote?remote->location.cursor:p.cursor)=index;
    if (p.singleFile()) extend=toggle=false;
    if (!toggle) {
        selected.clear();
        if (remote) remote->otherPages.clear();
    }
    if (extend && anchor>=0) {
        for (int i=std::min(anchor,index);i<=std::max(anchor,index);++i) selected.insert(i);
    } else {
        anchor=index;
        if (!selected.erase(index)) selected.insert(index);
    }
}

void App::pickerSelectAll() {
    auto& p=picker_;
    if (p.catalog?(p.catalog->loading || !p.catalog->selectable()):(p.folder.empty() || p.singleFile())) return;
    auto& selected=p.catalog?p.catalog->selected:p.selected;
    const int count=int(p.catalog?p.catalog->page.rows.size():p.entries.size());
    (p.catalog?p.catalog->notice:p.warning).clear();
    for (int i=0;i<count;++i) selected.insert(i);
}

void App::choosePaths(bool currentFolder) {
    if (picker_.catalog) {importCatalog(currentFolder);return;}
    if (picker_.loading) return;
    if (picker_.managing()) {
        const bool changed=lib_.session.lyricFolders!=picker_.lyricFolders;
        if (changed) lib_.session.lyricFolders=std::move(picker_.lyricFolders);
        openPanel(Panel::none);
        if (changed) {
            loadLyrics(std::nullopt,true);
            SetTimer(window_,cacheTimer,900,nullptr);
        }
        return;
    }
    if (edit_) {
        auto typed=editorText();
        if (typed!=picker_.folder.native() && typed!=L"此电脑") {navigate(typed);return;}
        closeEditor();
    }
    Paths paths;
    if (picker_.singleFile()) {
        if (picker_.selected.size()!=1) {picker_.warning=L"请选择一个歌词文件";refresh();return;}
        navigate(picker_.entries[*picker_.selected.begin()].path);
        return;
    }
    if (currentFolder && !picker_.folder.empty()) paths.push_back(picker_.folder);
    else for (auto index:picker_.selected) paths.push_back(picker_.entries[index].path);
    if (paths.empty()) {
        picker_.warning=picker_.adding()?L"请选择文件夹，或点击“选当前目录”":L"请先选择音乐、文件夹或压缩包";
        refresh();
        return;
    }
    if (picker_.adding()) {
        auto& folders=picker_.lyricFolders;
        const auto old=folders.size();
        for (auto& path:paths) {
            std::error_code ec;
            path=path.lexically_normal();
            if (path!=path.root_path() && path.filename().empty()) path=path.parent_path();
            if (!path.is_absolute() || !fs::is_directory(path,ec)) {
                picker_.warning=L"选择的目录已不可用";
                refresh();
                return;
            }
        }
        std::set<fs::path,PathLess> seen(folders.begin(),folders.end());
        for (auto& path:paths) if (seen.insert(path).second) folders.push_back(std::move(path));
        if (folders.size()==old) {picker_.warning=L"所选文件夹已在列表中";refresh();return;}
        showLyricFolders(std::move(folders),static_cast<int>(old));
        return;
    }
    for (auto& p:paths) {
        std::error_code ec;
        if (!archives::inside(p) && !fs::exists(p,ec)) {picker_.warning=L"选择的文件或目录已不可用";refresh();return;}
    }
    if (picker_.sourcePicker()) {finishSourcePicker(std::move(paths));return;}
    int destination=picker_.destination;
    lib_.recursive=picker_.recursive;
    openPanel(Panel::none);
    add(std::move(paths),destination);
}

namespace {
Rect folderRow(Rect list,int index,const Picker& picker) {
    const float height=picker.stride(list);
    return box(list.cx()-6,list.top+(index+.5f)*height-picker.scroll,list.width()-14,height-2);
}
constexpr Control folderActions[]{Control::lyricFolderUp,Control::lyricFolderDown,Control::removeLyricFolder};
Rect folderButton(Rect row,Control action) {
    const bool compact=row.height()>Picker::rowHeight;
    const float width=compact?row.width()/3:row.width()<340?31.f:48.f;
    const int slot=action==Control::lyricFolderUp?2:action==Control::lyricFolderDown?1:0;
    return box(row.right-(slot+.5f)*width,compact?row.bottom-12:row.cy(),width-2,compact?23.f:27.f);
}
bool enabled(Control action,int index,int count) {
    return !(action==Control::lyricFolderUp && index==0) &&
           !(action==Control::lyricFolderDown && index==count-1);
}
}

void App::showLyricFolders(Paths folders,int selected) {
    picker_={};
    picker_.mode=Picker::Mode::lyricFolders;
    picker_.lyricFolders=std::move(folders);
    popup_={};
    popup_.title=L"歌词文件夹";
    openPanel(Panel::picker);
    if (!picker_.lyricFolders.empty()) changeLyricFolder({Control::lyricFolderRow,selected});
}

Hit App::lyricFolderHit(Point point) const {
    const auto list=ui_.browser;
    if (ui_.currentBtn.contains(point)) return {Control::addLyricFolder};
    if (!list.contains(point)) return {Control::panelBody};
    if (point.x>list.right-13 && picker_.range(list)>0) return {Control::browseScroll};
    const int index=int((point.y-list.top+picker_.scroll)/picker_.stride(list));
    const int count=int(picker_.lyricFolders.size());
    if (index<0 || index>=count) return {Control::panelBody};
    const auto row=folderRow(list,index,picker_);
    for (auto action:folderActions)
        if (folderButton(row,action).contains(point))
            return enabled(action,index,count)?Hit{action,index}:Hit{Control::panelBody};
    return {Control::lyricFolderRow,index};
}

void App::changeLyricFolder(Hit hit) {
    auto& p=picker_;
    auto& paths=p.lyricFolders;
    int i=hit.index;
    if (!p.managing() || i<0 || i>=int(paths.size()) || !enabled(hit.control,i,int(paths.size()))) return;
    if (hit.control==Control::removeLyricFolder) {
        paths.erase(paths.begin()+i);
        i=std::min(i,int(paths.size())-1);
    } else if (hit.control==Control::lyricFolderUp || hit.control==Control::lyricFolderDown) {
        const int next=i+(hit.control==Control::lyricFolderUp?-1:1);
        std::swap(paths[i],paths[next]);
        i=next;
    }
    p.cursor=i;
    const float height=p.stride(ui_.browser),top=i*height;
    p.scroll=std::max(top+height-ui_.browser.height(),std::min(p.scroll,top));
    p.scroll=std::clamp(p.scroll,0.f,p.range(ui_.browser));
    hover_=cursorHit();
    refresh();
}

void App::drawLyricFolders() {
    const auto& p=picker_;
    const auto& t=palette();
    const auto b=ui_.browser,add=ui_.currentBtn;
    const int count=int(p.lyricFolders.size());
    const bool hot=hover_.control==Control::addLyricFolder;
    g_.fill(add,hot?t.light:t.hover,8);
    g_.text(L"＋ 添加文件夹",add,14,t.accent,600,center);
    const bool stacked=ui_.panel.width()<380;
    const bool compact=b.width()<300;
    const auto hint=stacked?Rect{b.left,add.top-26,b.right,add.top}:Rect{b.left+4,add.top,add.left-6,add.bottom};
    g_.text(b.width()<490?L"按顺序查找，含子文件夹":L"按从上到下的顺序查找同名歌词，包含所有子文件夹",
            hint,13,t.secondary);
    g_.clip(b);
    if (!count) g_.text(L"尚未添加歌词文件夹",b,15,t.secondary,400,center);
    for (int i=int(p.scroll/p.stride(b));i<count;++i) {
        const auto row=folderRow(b,i,p);
        if (row.top>=b.bottom) break;
        const bool selected=i==p.cursor;
        if (selected || hover_==Hit{Control::lyricFolderRow,i}) g_.fill(row,selected?t.light:t.hover,7);
        const float bottom=compact?row.cy():row.bottom;
        g_.text(std::to_wstring(i+1),{row.left,row.top,row.left+32,bottom},13,t.accent,600,center);
        const auto left=compact?row.right:folderButton(row,Control::lyricFolderUp).left;
        const auto& folder=p.lyricFolders[i];
        const auto file=folder.filename();
        const auto& label=row.width()<340 && !file.empty() && folder.native().size()>12?file:folder;
        g_.text(label.native(),{row.left+32,row.top,left-5,bottom},13,t.ink,500);
        for (auto action:folderActions) {
            const auto button=folderButton(row,action);
            const bool over=hover_==Hit{action,i},remove=action==Control::removeLyricFolder;
            if (!enabled(action,i,count)) continue;
            if (over) g_.fill(button,t.hover,7);
            const auto ink=over?(remove?0xDC3650:t.accent):t.secondary;
            if (compact) g_.text(remove?L"移除":action==Control::lyricFolderUp?L"上移":L"下移",
                                 button,12,ink,500,center);
            else if (remove) g_.icon(Icon::close,button.cx(),button.cy(),15,ink);
            else {
                const float d=action==Control::lyricFolderUp?-1.f:1.f;
                const float x=button.cx(),y=button.cy();
                g_.path({{x-5,y-d*2.5f},{x,y+d*2.5f},{x+5,y-d*2.5f}},ink,1.7f);
            }
        }
    }
    g_.unclip();
    if (p.range(b)>0) {
        const auto thumb=p.thumb(b);
        g_.fill(box(thumb.cx(),thumb.cy(),5,thumb.height()),t.rail,3);
    }
    g_.text(b.width()<410?L"移除后保留原文件":L"手动指定的歌词始终优先。移除文件夹会保留磁盘上的文件。",
            {b.left+4,b.bottom+5,b.right,b.bottom+36},13,t.secondary);
}

void App::drawPickerCheck(Rect row,bool selected) {
    const auto& t=palette();
    const auto y=row.cy();
    auto check=box(row.left+16,y,15,15);
    if (selected) {
        g_.fill(check,t.accent,4);
        g_.path({{check.cx()-4,y},{check.cx()-1,y+3},{check.cx()+4,y-3}},onAccent(),1.6f);
    } else g_.outline(check,t.rail,4,1.3f);
}

void App::drawPicker() {
    auto& p=picker_;
    if (p.managing()) {drawLyricFolders();return;}
    auto& t=palette();
    auto r=ui_.panel;
    auto b=ui_.browser;
    auto up=ui_.upBtn;
    g_.fill(up,hover_.control==Control::browseUp?t.light:t.hover,8);
    g_.path({{up.cx()-6,up.cy()-1},{up.cx(),up.cy()-7},{up.cx()+6,up.cy()-1}},t.ink,1.8f);
    g_.line({up.cx(),up.cy()-7},{up.cx(),up.cy()+7},t.ink,1.8f);
    if (!edit_) g_.text(p.folder.empty()?L"此电脑":p.folder.native(),ui_.editBox.inset(7),13,t.ink);
    if (p.mode==Picker::Mode::music) {
        const auto button=catalogButton();
        g_.fill(button,hover_.control==Control::navOpen?t.light:t.hover,8);
        g_.icon(Icon::wave,button.left+18,button.cy(),16,t.accent);
        g_.text(L"Navidrome",{button.left+33,button.top,button.right-6,button.bottom},13,t.accent,600);
    }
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
    if (p.entries.empty()) g_.text(p.loading?L"正在读取目录…":p.adding()?L"没有子文件夹":
        p.singleFile()?L"没有歌词或子文件夹":L"没有音频或子文件夹",b,14,t.secondary,400,center);
    for (int i=static_cast<int>(p.scroll/Picker::rowHeight);i<static_cast<int>(p.entries.size());++i) {
        auto& entry=p.entries[i];
        float y=b.top+(i+.5f)*Picker::rowHeight-p.scroll;
        if (y-Picker::rowHeight/2>=b.bottom) break;
        auto row=box(b.cx()-6,y,b.width()-14,Picker::rowHeight-2);
        bool selected=p.selected.contains(i);
        if (selected || hover_==Hit{Control::browseEntry,i} || hover_==Hit{Control::browseInto,i})
            g_.fill(row,selected?t.light:t.hover,7);
        if (!p.folder.empty() && !p.singleFile()) drawPickerCheck(row,selected);
        auto iconX=row.left+(p.singleFile()?20.f:42.f);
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
    else if (p.adding()) summary=p.selected.empty()?L"可多选文件夹，自动包含所有子文件夹":
        L"已选 "+std::to_wstring(p.selected.size())+L" 个文件夹，包含子文件夹";
    else if (p.singleFile()) summary=p.selected.empty()?L"ASS · LRC · ELRC · YRC · SRT · TXT":p.entries[*p.selected.begin()].name;
    else if (p.selected.empty()) summary=p.destination>0?L"所选内容都会加入这张专辑。":
        L"单曲加入"+defaultAlbumLabel()+(b.width()<280?L"，目录新建专辑。":L"，每个文件夹或压缩包新建一张专辑。");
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
    if (!p.folder.empty() && !p.singleFile()) {
        if (hover_.control==Control::browseCurrent) g_.fill(ui_.currentBtn,t.light,8);
        g_.text(L"选当前目录",ui_.currentBtn,13,t.accent,600,center);
    }
}
