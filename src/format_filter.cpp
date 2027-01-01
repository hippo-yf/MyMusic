#include "app.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cwctype>
#include <numeric>

namespace {
struct Group {
    const wchar_t* title;
    const wchar_t* compact;
    int first,count;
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
static_assert([]{
    int next=0;
    for (auto& g:groups) {
        if (next!=g.first || g.count<1 || g.count>3) return false;
        next+=g.count;
    }
    return next==std::size(ImportFilter::extensions);
}());

struct Cell {
    Rect rect;
    uint32_t mask;
    int row,column;
};

// Layout, mouse targets and keyboard traversal share one ordered grid.
// Row zero contains the two bulk actions. Column zero toggles a group.
struct FormatGrid {
    static constexpr int count=2+int(std::size(groups))+int(std::size(ImportFilter::extensions));
    std::array<Cell,count> cells{};
    Rect status;
    float right;
    bool narrow,compact;
    explicit FormatGrid(Rect r):narrow(r.width()<516),compact(r.width()<300) {
        const float inset=compact?10.f:narrow?16.f:22.f;
        const float left=r.left+inset;
        right=r.right-inset;
        const float bulk=compact?48.f:68.f;
        const float y=r.top+(compact?61.f:68.f);
        status={left,y-14,right-2*bulk-5,y+14};
        cells[0]={box(right-bulk*1.5f,y,bulk-4,27),ImportFilter::all,0,0};
        cells[1]={box(right-bulk*.5f,y,bulk-4,27),ImportFilter::all,0,1};
        const float top=y+21,bottom=r.bottom-68;
        const float step=(bottom-top)/std::size(groups);
        const float labels=compact?56.f:narrow?94.f:124.f;
        const float width=(right-left-labels)/3;
        const float height=std::min(32.f,step-3);
        int i=2,row=0;
        for (const auto& group:groups) {
            const float cy=top+(row+.5f)*step;
            const auto mask=((1u<<group.count)-1)<<group.first;
            ++row;
            cells[i++]={box(left+labels*.5f,cy,labels-2,height),mask,row,0};
            for (int j=0;j<group.count;++j)
                cells[i++]={box(left+labels+(j+.5f)*width,cy,width-(narrow?3.f:7.f),height),
                            1u<<(group.first+j),row,j+1};
        }
    }
};

std::wstring formatName(uint32_t bit) {
    auto ext=ImportFilter::extensions[std::countr_zero(bit)];
    std::wstring name(ext.substr(1));
    for (auto& ch:name) ch=std::towupper(ch);
    return name;
}
}

Hit App::formatHit(Point p) const {
    const FormatGrid grid(ui_.panel);
    for (int i=0;i<grid.count;++i)
        if (grid.cells[i].rect.contains(p)) return {Control::formatChoice,i};
    return {Control::panelBody};
}

void App::toggleFormat(int index) {
    if (panel_!=Panel::formats || index<0 || index>=FormatGrid::count) return;
    auto& blocked=popup_.formats.blocked;
    const auto mask=FormatGrid(ui_.panel).cells[index].mask;
    if (index==0) blocked=0;
    else if (index==1) blocked=ImportFilter::all;
    else if (blocked&mask) blocked&=~mask;
    else blocked|=mask;
    // Retain the navigation anchor after a click, but show an outline
    // only when the user actually navigates with the keyboard.
    popup_.highlight=index;
    popup_.showFormatFocus=false;
}

void App::formatKey(UINT code) {
    if (code==VK_RETURN) {acceptPopup();return;}
    const FormatGrid grid(ui_.panel);
    auto& index=popup_.highlight;
    if (code=='A' && GetKeyState(VK_CONTROL)<0) toggleFormat(0);
    else if (code==VK_SPACE) toggleFormat(index);
    else if (code==VK_TAB) {
        const bool back=GetKeyState(VK_SHIFT)<0;
        index=((index<0 && back?0:index)+(back?-1:1)+grid.count)%grid.count;
    } else if (code==VK_LEFT || code==VK_RIGHT || code==VK_UP || code==VK_DOWN) {
        if (index<0) index=2;
        else {
            auto cell=grid.cells[index];
            if (code==VK_UP || code==VK_DOWN) {
                cell.row+=code==VK_DOWN?1:-1;
                for (int i=0;i<grid.count;++i)
                    if (grid.cells[i].row==cell.row && grid.cells[i].column<=cell.column) index=i;
            } else {
                const int next=index+(code==VK_RIGHT?1:-1);
                if (next>=0 && next<grid.count && grid.cells[next].row==cell.row) index=next;
            }
        }
    } else return;
    popup_.showFormatFocus=true;
    hover_={};
    refreshSurface(floating_.window!=nullptr);
}

void App::drawFormats() {
    const auto& t=palette();
    const FormatGrid grid(ui_.panel);
    const auto blocked=popup_.formats.blocked;
    const auto total=std::popcount(ImportFilter::all);
    const auto selected=total-std::popcount(blocked);
    const float font=grid.compact?11.f:grid.narrow?12.f:13.f;
    const auto& counts=popup_.formatCounts;
    auto files=std::accumulate(counts.begin(),counts.end(),uint64_t{});
    auto status=L"共 "+std::to_wstring(files)+L" 个文件";
    if (grid.status.width()>=250)
        status+=L"    ·    已选 "+std::to_wstring(selected)+L" / "+std::to_wstring(total)+L" 种格式";
    g_.text(status,grid.status,font,t.secondary,500);
    for (int i=0;i<grid.count;++i) {
        const auto& cell=grid.cells[i];
        const auto r=cell.rect;
        const bool hot=!popup_.showFormatFocus && hover_==Hit{Control::formatChoice,i};
        const bool focus=popup_.showFormatFocus && popup_.highlight==i;
        const bool on=!(blocked&cell.mask);
        const bool partial=!on && (blocked&cell.mask)!=cell.mask;
        if (i<2) {
            g_.fill(r,hot?t.light:t.hover,7);
            g_.text(i?L"全不选":L"全选",r,font,t.accent,600,Align::center);
        } else {
            const bool group=cell.column==0;
            if (group) {
                if (hot) g_.fill(r,t.hover,7);
            } else {
                g_.fill(r,on?(grid.narrow?t.accent:t.light):t.hover,7);
                if (hot) g_.outline(r.inset(.5f),t.accent,7);
            }
            auto label=r;
            const bool check=group || !grid.narrow;
            if (check) {
                const float side=grid.compact?12.f:15.f;
                const float x=r.left+(group?(grid.compact?8.f:13.f):18.f),y=r.cy();
                auto mark=box(x,y,side,side);
                if (on || partial) {
                    g_.fill(mark,hot?t.hot:t.accent,4);
                    if (partial) g_.line({x-3,y},{x+3,y},onAccent(),1.6f);
                    else g_.path({{x-3.5f,y},{x-1,y+2.5f},{x+3.7f,y-3}},onAccent(),1.6f);
                } else g_.outline(mark,hot?t.accent:t.secondary,4,1.2f);
                label.left=mark.right+(grid.compact?4.f:8.f);
            }
            const auto& category=groups[cell.row-1];
            const auto ink=group?t.ink:on?(grid.narrow?onAccent():t.accent):t.secondary;
            if (group) g_.text(grid.compact?category.compact:category.title,label,font,ink,600);
            else {
                const auto number=std::to_wstring(counts[std::countr_zero(cell.mask)]);
                const auto name=formatName(cell.mask);
                if (grid.narrow && r.width()<82) {
                    label.bottom=r.cy()+1;
                    g_.text(name,label,font-1,ink,600,Align::center);
                    label.top=r.cy()-1;
                    label.bottom=r.bottom;
                    g_.text(number,label,std::min(10.f,(r.width()-2)/(number.size()*.6f)),ink,500,Align::center);
                } else {
                    if (!check) label.left+=8;
                    label.right-=grid.narrow?8:10;
                    const float numberSize=std::min(font-1,(label.width()-34)/(number.size()*.62f));
                    g_.text(name,label,font,ink,on?600:500);
                    g_.text(number,label,numberSize,grid.narrow?ink:t.secondary,500,Align::right);
                }
            }
            if (!group && cell.mask==ImportFilter::sheet && !grid.narrow)
                g_.text(L"需同时勾选音频格式",{r.right+10,r.top,grid.right,r.bottom},12,t.secondary);
        }
        if (focus) g_.outline(r.inset(.5f),t.accent,7,1.4f);
    }
}
