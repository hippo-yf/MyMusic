#include "app.h"
#include <algorithm>
#include <cmath>

DropTarget App::dropTarget(Point p) {
    const auto& list=ui_.list;
    const bool header=drag_.source.track<0;
    if (p.x<list.left || p.x>=list.right) return {};
    if (p.y>=list.top-55 && p.y<list.top) return {{0,0},-1,-1,true};
    if (!list.contains(p)) return {};

    int i=static_cast<int>((p.y-list.top+scroll_)/Layout::rowHeight);
    if (i>=static_cast<int>(rows_.size())) {
        const int end=static_cast<int>(lib_.groups.size())+lib_.singles.size();
        return {{0,end},-1,ui_.row(static_cast<int>(rows_.size()),scroll_).top};
    }
    const auto row=rows_[i];
    const auto r=ui_.row(i,scroll_);
    // Near the centre, dropping on the neighbouring row swaps their positions.
    bool after=p.y>r.cy()+4 || (p.y>=r.cy()-4 && i>pressed_.index);
    if (!header && row.track<0) {
        auto dest=lib_.find(row.group);
        if (!dest) return {};
        const bool below=!dest->expanded || !dest->size();
        if (p.y>=r.top+7 && (!below || p.y<r.bottom-6))
            return {{row.group,row.group==drag_.source.group?0:dest->size()},i};
        after=below && p.y>=r.bottom-6;
    }
    const float line=after?r.bottom+1:r.top-1;
    if (row.track>=0 && row.group!=Library::singlesId)
        return {{row.group,row.track+(after?1:0)},-1,line};

    // Translate a visible row into a top-level insertion gap, skipping children.
    int slot=static_cast<int>(std::count_if(rows_.begin(),rows_.begin()+i,
        [](Row item){return item.track<0 || item.group==Library::singlesId;}));
    return {{0,slot+(after?1:0)},-1,line};
}

bool App::moveDrag(Point p) {
    if (!drag_.active()) {
        if (pressed_.control!=Control::row && pressed_.control!=Control::group) return false;
        if (pressed_.index<0 || pressed_.index>=static_cast<int>(rows_.size())) return false;
        const float dx=p.x-drag_.origin.x,dy=p.y-drag_.origin.y;
        if (dx*dx+dy*dy<25) return false;
        drag_.source=rows_[pressed_.index];
        drag_.scroll=scroll_;
        if (drag_.source.track<0) {
            // Temporarily fold collections so a long book can be moved as one row.
            rows_=lib_.rows(true);
            int index=rowIndex(drag_.source);
            scroll_+=(index-pressed_.index)*Layout::rowHeight;
            pressed_.index=index;
            layout();
        }
        KillTimer(window_,tipTimer);
        showTip_=false;
        SetTimer(window_,dragTimer,35,nullptr);
    }
    hover_={};
    drag_.target=dropTarget(p);
    if (GetCapture()==window_ && IsWindowVisible(window_)) SetCursor(LoadCursorW(nullptr,drag_.target.slot.valid()?IDC_SIZEALL:IDC_NO));
    refresh();
    return true;
}

void App::scrollDrag() {
    if (!drag_.active() || !ui_.list.contains(cursor_)) return;
    const float up=std::max(0.f,ui_.list.top+32-cursor_.y);
    const float down=std::max(0.f,cursor_.y-ui_.list.bottom+32);
    const float next=std::clamp(scroll_+down-up,0.f,maxScroll());
    if (next!=scroll_) {
        scroll_=next;
        moveDrag(cursor_);
    }
}

void App::endDrag(bool commit) {
    if (!drag_.active()) return;
    const auto drag=drag_;
    drag_={};
    pressed_={};
    KillTimer(window_,dragTimer);
    if (GetCapture()==window_) ReleaseCapture();

    const auto slot=drag.target.slot;
    const auto src=drag.source;
    const bool changingList=src.track>=0 && src.group!=(slot.group?slot.group:Library::singlesId);
    const bool movingCurrent=lib_.activeId==src.group && lib_.active() && lib_.active()->current==src.track;
    const auto result=commit && slot.valid()?lib_.move(src,slot):Row{};
    if (result.group) {
        rebuild(changingList);
        auto dest=lib_.find(result.group);
        const int index=rowIndex(dest->expanded?result:Row{dest->id});
        reveal(index);
        if (changingList) {
            if (movingCurrent) updateCover();
            toast(result.group==Library::singlesId?L"已移到列表外层":L"已移入「"+dest->name+L"」");
        }
        SetTimer(window_,cacheTimer,900,nullptr);
    } else {
        if (commit && slot.valid() && changingList) toast(L"目标中已有这首单曲，已保留原位置");
        rows_=lib_.rows();
        scroll_=drag.scroll;
        layout();
    }
    hover_=hit(cursor_);
    refresh();
}

void App::drawDrag() {
    const auto& t=palette();
    const auto& list=ui_.list;
    const auto& dest=drag_.target;
    const auto src=drag_.source;
    const bool header=src.track<0;
    auto area=box(list.cx(),ui_.headerY,list.width(),44);
    g_.fill(area.inset(-3),t.paper);
    g_.fill(area,dest.topBar?t.accent:t.light,10);
    const auto label=header || src.group==Library::singlesId?
        L"拖到这里移至列表开头":L"拖到这里移回列表外层";
    g_.text(label,area,14,dest.topBar?onAccent():t.accent,600,Align::center);
    g_.clip(list);
    auto source=ui_.row(pressed_.index,scroll_);
    g_.fill(source,t.paper,10,.58f);
    g_.outline(source.inset(1),t.rail,9);
    if (dest.header>=0) {
        auto r=ui_.row(dest.header,scroll_).inset(1);
        g_.fill(r,t.accent,9,.09f);
        g_.outline(r,t.accent,9,2);
    } else if (dest.line>=0) {
        float y=std::clamp(dest.line,list.top+3,list.bottom-3);
        float left=list.left+(dest.slot.group?35.f:5.f);
        g_.line({left,y},{list.right-3,y},t.accent,2.4f);
        g_.circle(left,y,3.5f,t.accent);
    }
    g_.unclip();
    if (dest.topBar || dest.header>=0 || !dest.slot.valid()) return;
    auto origin=lib_.find(src.group);
    if (!origin || (!header && !origin->valid(src.track))) return;
    std::wstring text=header?origin->name:origin->items[src.track].displayName();
    if (!header && !dest.slot.group && src.group!=Library::singlesId) text=L"移到列表外层";
    float w=std::clamp(36.f+static_cast<float>(text.size())*14.f,92.f,std::min(260.f,list.width()-12));
    // Offset the badge to leave the insertion line and neighbouring titles visible.
    float x=list.right-10-w/2;
    float y=cursor_.y+65<list.bottom?cursor_.y+48:cursor_.y-48;
    auto badge=box(x,y,w,32);
    g_.fill(badge,t.ink,9,.98f);
    g_.text(text,{badge.left+12,badge.top,badge.right-12,badge.bottom},13,t.paper,500,Align::center);
}
