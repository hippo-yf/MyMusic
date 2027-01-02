#include "app.h"
#include "archive.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cwctype>
#include <numeric>

namespace {
struct Group {
    const wchar_t* title;
    const wchar_t* compact;
    int first,count;
    uint32_t mask() const {return ((1u<<count)-1)<<first;}
};
constexpr Group groups[]{
    {L"常用压缩",L"压缩",0,3},
    {L"无损压缩",L"无损",3,2},
    {L"波形音频",L"波形",5,3},
    {L"MPEG-4",L"MP4",8,2},
    {L"Ogg / Opus",L"Ogg",10,3},
    {L"DSD",L"DSD",13,2},
    {L"分轨索引",L"索引",15,1}
};
constexpr int packages=2+int(std::size(groups))+int(std::size(ImportFilter::extensions));

void syncRecursive(Popup& p) {
    if (std::any_of(p.sources.begin(),p.sources.end(),[](const auto& s){return s.folder;}))
        p.sourceRecursive=std::all_of(p.sources.begin(),p.sources.end(),[](const auto& s){return !s.folder || s.recursive;});
}

struct Cell {
    Rect rect;
    int id,row,column;
    uint32_t mask{};
    std::wstring_view name;
    uint32_t count{};
};

struct ScrollArea {
    Rect rect;
    float range{},offset{};
    void set(float content,float scroll) {
        range=std::max(0.f,content-rect.height());
        offset=std::clamp(scroll,0.f,range);
    }
    Rect thumb() const {
        if (range<=0) return {};
        const auto size=std::max(20.f,rect.height()*rect.height()/(rect.height()+range));
        return box(rect.right-4,rect.top+size/2+offset/range*(rect.height()-size),8,size);
    }
};

struct FormatLayout {
    static constexpr float sourceStep=36,formatStep=36,sourceTop=88,separator=45,footer=67;
    uint32_t present{};
    int columns,sourceRows,formatRows;
    explicit FormatLayout(const Popup& p) {
        sourceRows=std::clamp(int(p.sources.size()),1,4);
        // The archive switch is always present, even for an empty album.
        formatRows=std::max(1,(int(p.archiveCounts.size())+2)/3);
        columns=p.archiveCounts.size()>2?3:2;
        for (size_t i=0;i<p.formatCounts.size();++i)
            if (p.formatCounts[i]) present|=1u<<i;
        for (const auto& group:groups) {
            const auto n=std::popcount(present&group.mask());
            if (n) ++formatRows;
            columns=std::max(columns,n);
        }
    }
    Point size() const {
        return {columns==3?620.f:524.f,
                sourceTop+sourceRows*sourceStep+separator+std::min(formatRows,8)*formatStep+footer};
    }
};

struct FormatGrid : FormatLayout {
    Rect add,recursive,status;
    ScrollArea sources,formats;
    std::vector<Cell> cells;
    bool slim,narrow;
    float step;
    FormatGrid(Rect r,const Popup& p):FormatLayout(p),slim(r.width()<340),narrow(r.width()<516) {
        const float inset=slim?10.f:narrow?16.f:22.f;
        const float left=r.left+inset,right=r.right-inset;
        const float y=r.top+sourceTop-20-(slim?7:0);
        add=box(right-(slim?14.f:42.f),y,slim?28.f:84.f,28);
        recursive={add.left-(slim?99:138),y-15,add.left-3,y+15};
        step=slim?40.f:formatStep;
        // Leave room for the filters if the inline fallback is height limited.
        const float room=r.bottom-footer-separator-(y+20)-std::min(formatRows,3)*step;
        const float space=std::clamp(std::floor(room/sourceStep),1.f,float(sourceRows))*sourceStep;
        sources.rect={left,y+20,right,y+20+space};
        sources.set(float(p.sources.size())*sourceStep,p.sourceScroll);
        const float divider=sources.rect.bottom+25,bulk=slim?45.f:66.f;
        status={left,divider-14,right-2*bulk-4,divider+14};
        cells.push_back({box(right-bulk*1.5f,divider,bulk-4,27),0,0,0,ImportFilter::all});
        cells.push_back({box(right-bulk*.5f,divider,bulk-4,27),1,0,1,ImportFilter::all});
        formats.rect={left,sources.rect.bottom+separator,right,r.bottom-footer};
        const float labels=slim?54.f:narrow?98.f:124.f;
        const float width=(right-left-labels-10)/columns;
        int row=1;
        auto rect=[&](int col) {
            const float cy=formats.rect.top+(row-.5f)*step;
            return col?box(left+labels+(col-.5f)*width,cy,width-(narrow?3.f:7.f),step-5):
                       box(left+labels*.5f,cy,labels-2,step-5);
        };
        // Header IDs stay fixed when an extension disappears during a rescan.
        cells.push_back({rect(0),packages,row,0,0,slim?L"归档":L"包含压缩包"});
        int col=0,index=packages+1;
        for (const auto& [name,n]:p.archiveCounts) {
            if (col==columns) {++row;col=0;}
            ++col;
            cells.push_back({rect(col),index++,row,col,0,name,n});
        }
        ++row;
        int id=2;
        for (const auto& group:groups) {
            const auto mask=group.mask()&present;
            if (mask) {
                cells.push_back({rect(0),id,row,0,mask,slim?group.compact:group.title});
                col=0;
                for (int j=0;j<group.count;++j) {
                    const int n=group.first+j;
                    if (!(mask&(1u<<n))) continue;
                    ++col;
                    cells.push_back({rect(col),id+j+1,row,col,1u<<n,{},p.formatCounts[n]});
                }
                ++row;
            }
            id+=1+group.count;
        }
        formats.set((row-1)*step,p.formatScroll);
        for (auto& cell:cells) if (cell.row) {
            cell.rect.top-=formats.offset;
            cell.rect.bottom-=formats.offset;
        }
    }
    Rect source(int i) const {
        auto r=sources.rect;
        r.right-=10;
        r.top+=i*sourceStep-sources.offset;
        r.bottom=r.top+sourceStep;
        return r;
    }
    Rect action(Rect row,Control c) const {
        const float width=slim?23.f:30.f;
        const int slot=c==Control::sourceRemove?0:c==Control::sourceEdit?1:2;
        return box(row.right-(slot+.5f)*width,row.cy(),width,30);
    }
    auto find(int id) const {
        return std::find_if(cells.begin(),cells.end(),[&](const auto& cell){return cell.id==id;});
    }
};
}

Point Popup::formatSize() const {
    return FormatLayout(*this).size();
}

void App::resizeFormats() {
    const auto before=ui_.panel;
    positionPopup();
    const FormatGrid grid(ui_.panel,popup_);
    popup_.sourceScroll=grid.sources.offset;
    popup_.formatScroll=grid.formats.offset;
    // Keep the header under the pointer when a preview adds or removes rows.
    if (floating_.window && !floating_.dragSource &&
        (before.width()!=ui_.panel.width() || before.height()!=ui_.panel.height()))
        placePanel(nullptr,true);
    hover_=cursorHit();
}

void App::loadFormats(Playlist& list) {
    popup_.formatCounts=list.fileCounts();
    popup_.archiveCounts=list.archiveCounts();
    popup_.sources=list.sources(&popup_.folderTotals);
    popup_.sourceRecursive=list.folders.empty()?lib_.recursive:
        std::all_of(list.folders.begin(),list.folders.end(),[](const auto& f){return f.recursive;});
}

void App::previewSources() {
    auto list=lib_.find(popup_.row.group);
    if (!list || panel_!=Panel::formats) return;
    popup_.previewPending=true;
    popup_.folderTotals.clear();
    popup_.message.clear();
    imports_.previewSources(popup_.sources,popup_.formats,list->excluded,
        [this,id=list->id](SourcePreview preview) {
            if (panel_!=Panel::formats || popup_.row.group!=id || preview.songs.size()!=popup_.sources.size()) return;
            popup_.previewPending=false;
            popup_.message=std::move(preview.warning);
            popup_.archiveCounts=std::move(preview.archives);
            popup_.formatCounts=preview.counts;
            popup_.sourceParts=std::move(preview.additions);
            for (size_t i=0;i<preview.songs.size();++i) popup_.sources[i].songs=preview.songs[i];
            popup_.folderTotals=std::move(preview.folderTotals);
            for (const auto& counts:popup_.folderTotals)
                popup_.sources[counts.source].songs=counts.selected(popup_.formats.blocked);
            if (popup_.savePending) {saveFormats();return;}
            resizeFormats();
            refreshSurface(floating_.window!=nullptr);
        });
}

void App::sourceAction(Hit hit) {
    if (panel_!=Panel::formats) return;
    auto& p=popup_;
    const int i=hit.index;
    p.showFormatFocus=false;
    if (hit.control==Control::sourceAdd || hit.control==Control::sourceEdit) {
        p.replaceSource=hit.control==Control::sourceAdd?-1:i;
        openPicker(p.row.group,Picker::Mode::albumSource);
        return;
    }
    if (hit.control==Control::sourceRecursive && i<0) {
        p.sourceRecursive=!p.sourceRecursive;
        for (auto& source:p.sources) if (source.folder) source.recursive=p.sourceRecursive;
    } else {
        if (i<0 || i>=int(p.sources.size())) return;
        if (hit.control==Control::sourceRemove) p.sources.erase(p.sources.begin()+i);
        else p.sources[i].recursive=!p.sources[i].recursive;
        syncRecursive(p);
    }
    p.sourcesEdited=true;
    resizeFormats();
    previewSources();
}

void App::finishSourcePicker(Paths paths) {
    auto& p=popup_;
    auto list=lib_.find(p.row.group);
    if (!list) {openPanel(Panel::none);toast(L"目标专辑已不存在");return;}
    if (!paths.empty()) {
        if (p.replaceSource>=0 && paths.size()!=1) {picker_.warning=L"请选择一个替换来源";refresh();return;}
        std::set<std::filesystem::path,PathLess> known;
        for (int i=0;i<int(p.sources.size());++i) if (i!=p.replaceSource) known.insert(p.sources[i].path);
        std::vector<AlbumSource> additions;
        for (auto& path:paths) {
            path=path.lexically_normal();
            if (auto first=archives::firstPart(path);!first.empty()) path=std::move(first);
            if (!p.formats.allowsContainer(path) || !known.insert(path).second) continue;
            const bool folder=archives::directory(path);
            if (!folder && !isAudio(path) && !cue::isSheet(path)) continue;
            additions.push_back({std::move(path),folder,folder && picker_.recursive,0,true});
        }
        if (additions.empty()) {picker_.warning=L"来源已存在或不可用";refresh();return;}
        if (p.replaceSource>=0) p.sources[p.replaceSource]=std::move(additions.front());
        else {
            p.sources.insert(p.sources.end(),std::make_move_iterator(additions.begin()),std::make_move_iterator(additions.end()));
            p.sourceScroll=float(p.sources.size())*FormatGrid::sourceStep;
        }
        p.sourcesEdited=true;
        syncRecursive(p);
    }
    p.title=L"文件过滤  ·  "+list->name;
    p.replaceSource=-1;
    openPanel(Panel::formats);
    p.sourceScroll=FormatGrid(ui_.panel,p).sources.offset;
    if (p.sourcesEdited || p.formats!=list->formats) previewSources();
}

void App::saveFormats() {
    auto& p=popup_;
    if (p.previewPending && p.sourcesEdited) {p.savePending=true;refresh();return;}
    const int id=p.row.group;
    auto list=lib_.find(id);
    if (!list) {openPanel(Panel::none);toast(L"目标专辑已不存在");return;}
    const bool edit=p.sourcesEdited;
    if (!edit && list->formats==p.formats) {openPanel(Panel::none);return;}
    if (edit) {
        std::set<std::filesystem::path,PathLess> sheets;
        for (const auto& s:p.sources) if (s.added && !s.folder && cue::isSheet(s.path)) sheets.insert(s.path);
        for (const auto& part:p.sourceParts) sheets.erase(part.part.sheet);
        if (!sheets.empty()) {
            p.message=L"新选的 CUE 没有可用音轨，请替换或移除";
            p.savePending=false;
            resizeFormats();
            refreshSurface(floating_.window!=nullptr);
            return;
        }
    }
    const bool resume=playing();
    const auto sources=edit?list->editSources(p.sources,std::move(p.sourceParts)):Changes{};
    const auto changes=list->setFormats(p.formats);
    const bool advance=(sources.selectedFiltered || changes.selectedFiltered) && id==lib_.activeId;
    openPanel(Panel::none);
    if (advance) {
        stop();
        if (!list->size()) activatePlaylist(0);
    }
    if (edit) {
        previews_.clear();
        rebuild();
    } else {
        if (list->hasSources()) monitor_.setFormats(id,list->formats);
        if (changes || (id==lib_.defaultId && !list->hasSources())) rebuild(false);
    }
    if (advance) {
        if (resume && list->size()) openCurrent(true);
        else updateCover();
    }
    SetTimer(window_,cacheTimer,900,nullptr);
}

Hit App::formatHit(Point point) const {
    const FormatGrid grid(ui_.panel,popup_);
    if (grid.add.contains(point)) return {Control::sourceAdd};
    if (grid.recursive.contains(point)) return {Control::sourceRecursive,-1};
    if (grid.sources.rect.contains(point)) {
        if (grid.sources.range && point.x>=grid.sources.rect.right-10) return {Control::formatScroll,0};
        const int i=int((point.y-grid.sources.rect.top+grid.sources.offset)/FormatGrid::sourceStep);
        if (i>=0 && i<int(popup_.sources.size())) {
            const auto r=grid.source(i);
            if (grid.action(r,Control::sourceRemove).contains(point)) return {Control::sourceRemove,i};
            if (popup_.sources[i].folder && grid.action(r,Control::sourceRecursive).contains(point))
                return {Control::sourceRecursive,i};
            if (r.contains(point)) return {Control::sourceEdit,i};
        }
    }
    if (grid.formats.range && grid.formats.rect.contains(point) && point.x>=grid.formats.rect.right-10)
        return {Control::formatScroll,1};
    for (const auto& cell:grid.cells)
        if ((!cell.row || grid.formats.rect.contains(point)) && cell.rect.contains(point) &&
            !(cell.id>packages && popup_.formats.skipArchives)) return {Control::formatChoice,cell.id};
    return {Control::panelBody};
}

void App::formatScroll(Point p,float delta,bool grab) {
    const FormatGrid grid(ui_.panel,popup_);
    const bool upper=delta?grid.sources.rect.contains(p):pressed_.index==0;
    const auto& area=upper?grid.sources:grid.formats;
    if (!area.range) return;
    auto& offset=upper?popup_.sourceScroll:popup_.formatScroll;
    if (delta) offset=std::clamp(area.offset-delta*2*(upper?FormatGrid::sourceStep:grid.step),0.f,area.range);
    else {
        const auto thumb=area.thumb();
        if (grab) popup_.formatGrab=thumb.contains(p)?p.y-thumb.top:thumb.height()/2;
        offset=std::clamp((p.y-area.rect.top-popup_.formatGrab)/(area.rect.height()-thumb.height()),0.f,1.f)*area.range;
    }
    showTip_=false;
    hover_=cursorHit();
    refreshSurface(floating_.window!=nullptr);
}

void App::toggleFormat(int index) {
    if (panel_!=Panel::formats) return;
    const FormatGrid grid(ui_.panel,popup_);
    const auto cell=grid.find(index);
    if (cell==grid.cells.end()) return;
    auto& f=popup_.formats;
    if (index==packages) f.skipArchives=!f.skipArchives;
    else if (index>packages) {
        if (f.skipArchives) return;
        const std::wstring key(cell->name);
        if (!f.blockedArchives.erase(key)) f.blockedArchives.insert(key);
    } else if (!index) f.blocked=0;
    else if (index==1) f.blocked=ImportFilter::all;
    else if (f.blocked&cell->mask) f.blocked&=~cell->mask;
    else f.blocked|=cell->mask;
    popup_.highlight=index;
    popup_.showFormatFocus=false;
    if (index>=packages) previewSources();
    else if (!popup_.previewPending) {
        if (popup_.folderTotals.empty() && std::any_of(popup_.sources.begin(),popup_.sources.end(),
                [](const AlbumSource& s){return s.folder;})) previewSources();
        else for (const auto& counts:popup_.folderTotals)
            popup_.sources[counts.source].songs=counts.selected(f.blocked);
    }
}

void App::formatKey(UINT code) {
    if (code==VK_RETURN) {acceptPopup();return;}
    if (code==VK_INSERT) {sourceAction({Control::sourceAdd});return;}
    if (code==VK_DELETE && hover_.control==Control::sourceEdit) {
        sourceAction({Control::sourceRemove,hover_.index});refresh();return;
    }
    FormatGrid grid(ui_.panel,popup_);
    if (popup_.formats.skipArchives)
        std::erase_if(grid.cells,[](const Cell& cell){return cell.id>packages;});
    auto& id=popup_.highlight;
    auto it=grid.find(id);
    if (code=='A' && GetKeyState(VK_CONTROL)<0) toggleFormat(0);
    else if (code==VK_SPACE) toggleFormat(id);
    else if (code==VK_TAB) {
        const bool back=GetKeyState(VK_SHIFT)<0;
        const int n=int(grid.cells.size());
        const int i=it==grid.cells.end()?(back?0:-1):int(it-grid.cells.begin());
        id=grid.cells[(i+(back?-1:1)+n)%n].id;
    } else if (code==VK_LEFT || code==VK_RIGHT || code==VK_UP || code==VK_DOWN) {
        if (it==grid.cells.end()) id=packages;
        else if (code==VK_UP || code==VK_DOWN) {
            const int row=it->row+(code==VK_DOWN?1:-1);
            for (auto& c:grid.cells) if (c.row==row && c.column<=it->column) id=c.id;
        } else {
            const int next=int(it-grid.cells.begin())+(code==VK_RIGHT?1:-1);
            if (next>=0 && next<int(grid.cells.size()) && grid.cells[next].row==it->row) id=grid.cells[next].id;
        }
    } else return;
    it=grid.find(id);
    if (it!=grid.cells.end() && it->row) {
        const auto r=it->rect,view=grid.formats.rect;
        popup_.formatScroll=std::clamp(grid.formats.offset+std::min(0.f,r.top-view.top)+
                                       std::max(0.f,r.bottom-view.bottom),0.f,grid.formats.range);
    }
    popup_.showFormatFocus=true;
    hover_={};
    refreshSurface(floating_.window!=nullptr);
}

void App::drawFormats() {
    const auto& t=palette();
    const auto& p=popup_;
    const auto& filter=p.formats;
    const FormatGrid grid(ui_.panel,p);
    const float font=grid.slim?11.f:grid.narrow?12.f:13.f;
    auto hot=[&](Hit h){return !p.showFormatFocus && hover_==h;};
    auto check=[&](float x,float y,bool on,bool partial=false) {
        const auto size=grid.slim?12.f:15.f;
        const auto r=box(x,y,size,size);
        if (on || partial) {
            g_.fill(r,t.accent,4);
            if (partial) g_.line({x-3,y},{x+3,y},onAccent(),1.6f);
            else g_.path({{x-3.5f,y},{x-1,y+2.5f},{x+3.7f,y-3}},onAccent(),1.6f);
        } else g_.outline(r,t.secondary,4,1.2f);
    };
    auto thumb=[&](const ScrollArea& area,int index) {
        if (area.range<=0) return;
        const auto r=area.thumb();
        g_.fill(box(r.cx(),r.cy(),hot({Control::formatScroll,index})?6.f:4.f,r.height()),t.rail,3);
    };
    const auto from=grid.sources.rect;
    const auto head=grid.recursive;
    g_.text(L"来源 "+std::to_wstring(p.sources.size()),{from.left,head.top,head.left-2,head.bottom},font,t.ink,600);
    if (hot({Control::sourceRecursive,-1})) g_.fill(head,t.hover,6);
    const bool any=std::any_of(p.sources.begin(),p.sources.end(),[](const auto& s){return s.folder && s.recursive;});
    check(head.left+11,head.cy(),p.sourceRecursive,!p.sourceRecursive && any);
    g_.text(L"包含子文件夹",{head.left+24,head.top,head.right,head.bottom},font,t.ink);
    g_.fill(grid.add,hot({Control::sourceAdd})?t.light:t.hover,7);
    g_.text(grid.slim?L"＋":L"＋ 添加",grid.add,font,t.accent,600,Align::center);
    g_.fill(from,t.hover,8);
    g_.clip(from);
    if (p.sources.empty()) g_.text(L"可添加文件夹、压缩包或单曲",from,font,t.secondary,400,Align::center);
    for (int i=int(grid.sources.offset/FormatGrid::sourceStep);i<int(p.sources.size());++i) {
        const auto r=grid.source(i);
        if (r.top>=from.bottom) break;
        const auto& entry=p.sources[i];
        const auto edit=grid.action(r,Control::sourceEdit);
        const auto remove=grid.action(r,Control::sourceRemove);
        const auto recursive=grid.action(r,Control::sourceRecursive);
        if (hot({Control::sourceEdit,i})) g_.fill(r.inset(1),t.light,6);
        if (!grid.slim) g_.icon(entry.folder?Icon::folder:Icon::note,r.left+17,r.cy(),15,t.accent);
        if (entry.folder) {
            if (hot({Control::sourceRecursive,i})) g_.fill(recursive,t.light,6);
            check(recursive.cx(),r.cy(),entry.recursive);
        }
        const float right=entry.folder?recursive.left:edit.left;
        const auto count=entry.folder || entry.songs>1;
        const float x=r.left+(grid.slim?5:32),edge=right-(count?(grid.slim?32:66):4);
        auto name=entry.remoteTitle.empty()?entry.path.filename().wstring():entry.remoteTitle;
        if (name.empty()) name=entry.path.native();
        if (grid.narrow) g_.text(name,{x,r.top,edge,r.bottom},font,t.ink);
        else {
            g_.text(name,{x,r.top+1,edge,r.cy()+2},font,t.ink,500);
            g_.text(entry.remoteTitle.empty()?entry.path.native():L"Navidrome",{x,r.cy(),edge,r.bottom-1},11,t.secondary);
        }
        if (count) g_.text(std::to_wstring(entry.songs)+(grid.slim?L"":L" 首"),{edge,r.top,right-3,r.bottom},
                           font-1,t.secondary,500,Align::right);
        g_.icon(Icon::edit,edit.cx(),r.cy(),15,hot({Control::sourceEdit,i})?t.accent:t.secondary);
        g_.icon(Icon::close,remove.cx(),r.cy(),15,hot({Control::sourceRemove,i})?0xDC3650:t.secondary);
    }
    g_.unclip();
    thumb(grid.sources,0);
    const auto n=std::accumulate(p.formatCounts.begin(),p.formatCounts.end(),uint64_t{});
    auto status=L"共 "+std::to_wstring(n)+L" 个文件";
    if (!grid.narrow) status+=L"   ·   已选 "+std::to_wstring(std::popcount(grid.present&~filter.blocked))+
                             L" / "+std::to_wstring(std::popcount(grid.present))+L" 种音频及索引格式";
    g_.text(status,grid.status,font,t.secondary,500);
    for (const auto& cell:grid.cells) {
        const auto r=cell.rect;
        const bool over=hot({Control::formatChoice,cell.id});
        if (cell.id==packages) g_.clip(grid.formats.rect);
        if (cell.row && (r.bottom<=grid.formats.rect.top || r.top>=grid.formats.rect.bottom)) continue;
        if (!cell.row) {
            g_.fill(r,over?t.light:t.hover,7);
            g_.text(cell.id?L"全不选":L"全选",r,font,t.accent,600,Align::center);
        } else {
            const bool group=!cell.column;
            const bool disabled=cell.id>packages && filter.skipArchives;
            const bool on=cell.id==packages?!filter.skipArchives:cell.id>packages?
                !filter.blockedArchives.contains(std::wstring(cell.name)):!(filter.blocked&cell.mask);
            const bool partial=cell.mask && !on && (filter.blocked&cell.mask)!=cell.mask;
            if (group) {
                if (over) g_.fill(r,t.hover,7);
            } else {
                g_.fill(r,on && !disabled?(grid.narrow?t.accent:t.light):t.hover,7);
                if (over) g_.outline(r.inset(.5f),t.accent,7);
            }
            Rect label=r;
            if (group || !grid.narrow) {
                const float x=r.left+(grid.slim?8.f:14.f);
                check(x,r.cy(),on && !disabled,partial);
                label.left=x+(grid.slim?10:14);
            }
            if (group) g_.text(cell.name,label,font,over?t.accent:t.ink,600);
            else {
                std::wstring name(cell.mask?ImportFilter::extensions[std::countr_zero(cell.mask)].substr(1):cell.name);
                for (auto& ch:name) ch=std::towupper(ch);
                const auto ink=disabled?t.secondary:on?(grid.narrow?onAccent():t.accent):t.ink;
                const auto number=std::to_wstring(cell.count);
                if (grid.narrow && r.width()<94) {
                    g_.text(name,{r.left,r.top,r.right,r.cy()+1},font-1,ink,600,Align::center);
                    g_.text(number,{r.left,r.cy()-1,r.right,r.bottom},font-1,ink,400,Align::center);
                } else {
                    label.left+=grid.narrow?6:0;
                    label.right-=8;
                    const float space=std::max(18.f,number.size()*(font-1)*.62f+4);
                    g_.text(name,{label.left,r.top,label.right-space,r.bottom},font,ink,600);
                    g_.text(number,label,font-1,grid.narrow?ink:t.secondary,500,Align::right);
                }
            }
            if (cell.id==packages && p.archiveCounts.empty() && !grid.narrow)
                g_.text(L"未发现压缩包",{r.right+8,r.top,grid.formats.rect.right,r.bottom},12,t.secondary);
            if (!group && cell.mask==ImportFilter::sheet && !grid.narrow)
                g_.text(L"需同时勾选音频格式",{r.right+8,r.top,grid.formats.rect.right,r.bottom},12,t.secondary);
        }
        if (p.showFormatFocus && p.highlight==cell.id) g_.outline(r.inset(.5f),t.accent,7,1.4f);
    }
    g_.unclip();
    thumb(grid.formats,1);
    if (!grid.slim) {
        const auto button=ui_.cancelBtn;
        const auto text=p.previewPending?(p.savePending?L"统计后保存…":L"正在统计…"):p.message.c_str();
        g_.text(text,{from.left,button.top,button.left-6,button.bottom},12,t.secondary);
    }
}
