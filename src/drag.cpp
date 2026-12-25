#include "app.h"
#include <algorithm>
#include <cmath>

DropTarget App::dropTarget(Point p) {
    const auto& list=ui_.list;
    const bool header=drag_.source.track<0;
    if (p.x<list.left || p.x>=list.right) return {};
    if (p.y>=ui_.headerY-25 && p.y<list.top) return {{0,0},-1,-1,true};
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
        const bool below=!filter_.expanded(*dest) || !dest->size();
        if (p.y>=r.top+7 && (!below || p.y<r.bottom-6))
            return {{row.group,row.group==drag_.source.group?0:dest->size()},i};
        after=below && p.y>=r.bottom-6;
    }
    const float line=after?r.bottom+1:r.top-1;
    if (row.track>=0 && row.group!=Library::singlesId)
        return {{row.group,row.track+(after?1:0)},-1,line};

    // Folded albums have no child rows. For a moving song only count
    // the rows crossed since the last top-level insertion point.
    int slot=i;
    if (filter_.active()) {
        // Hidden songs and albums still occupy slots in the real queue.
        slot=std::max(0,row.track);
        for (const auto& album:lib_.groups) {
            const int size=lib_.singles.size();
            const int before=album.singlesBefore<0?size:std::min(album.singlesBefore,size);
            if (row.group==album.id) {slot+=before;break;}
            if (row.track>=0 && before>row.track) break;
            ++slot;
        }
    } else if (!header && !lib_.groups.empty()) {
        const int from=drag_.countedRows;
        const auto first=rows_.begin()+std::min(from,i);
        const auto last=rows_.begin()+std::max(from,i);
        const auto crossed=static_cast<int>(std::count_if(first,last,
            [](Row item){return item.track<0 || item.group==Library::singlesId;}));
        drag_.topLevelRows+=i<from?-crossed:crossed;
        drag_.countedRows=i;
        slot=drag_.topLevelRows;
    }
    return {{0,slot+(after?1:0)},-1,line};
}

bool App::moveDrag(Point p) {
    const bool starting=!drag_.active();
    if (starting) {
        if (pressed_.control!=Control::row && pressed_.control!=Control::group) return false;
        if (pressed_.index<0 || pressed_.index>=static_cast<int>(rows_.size())) return false;
        const float dx=p.x-drag_.origin.x,dy=p.y-drag_.origin.y;
        if (dx*dx+dy*dy<25) return false;
        drag_.source=rows_[pressed_.index];
        drag_.scroll=scroll_;
        if (drag_.source.track<0) {
            // Temporarily fold collections so a long book can be moved as one row.
            rows_=lib_.rows(true,&filter_);
            int index=rowIndex(drag_.source);
            scroll_+=(index-pressed_.index)*Layout::rowHeight;
            pressed_.index=index;
            layout();
        } else positionSearch();
        KillTimer(window_,tipTimer);
        showTip_=false;
    }
    hover_={};
    drag_.target=dropTarget(p);
    // Only request ticks inside an edge zone, at the original speed of up to
    // 32 DIPs per 35 ms. Pauses in the message loop must not cause a large jump.
    const auto& list=ui_.list;
    float speed=0;
    if (list.contains(p)) {
        if (scroll_>0 && p.y<list.top+32) speed=(p.y-list.top-32)/.035f;
        else if (scroll_<maxScroll() && p.y>list.bottom-32) speed=(p.y-list.bottom+32)/.035f;
    }
    if (speed && !drag_.scrollSpeed) {
        drag_.lastScroll=std::chrono::steady_clock::now();
        SetTimer(window_,dragTimer,15,nullptr);
    } else if (!speed && drag_.scrollSpeed) KillTimer(window_,dragTimer);
    drag_.scrollSpeed=speed;
    if (GetCapture()==window_ && IsWindowVisible(window_)) SetCursor(LoadCursorW(nullptr,drag_.target.slot.valid()?IDC_SIZEALL:IDC_NO));
    if (starting) refreshSurface(false);
    else refreshList();
    return true;
}

void App::scrollDrag() {
    if (!drag_.active() || !drag_.scrollSpeed) return;
    const auto now=std::chrono::steady_clock::now();
    const std::chrono::duration<float> elapsed=now-drag_.lastScroll;
    drag_.lastScroll=now;
    scroll_=std::clamp(scroll_+drag_.scrollSpeed*std::min(.05f,elapsed.count()),0.f,maxScroll());
    moveDrag(cursor_);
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
        const int index=rowIndex(filter_.expanded(*dest)?result:Row{dest->id});
        reveal(index);
        if (changingList) {
            if (movingCurrent) {
                // Library::move changed the active playlist without opening a
                // new graph. Apply its sound in place and keep the audio clock.
                playlistSoundChanged();
                setRate(lib_.rate);
                setBands(lib_.gains);
                updateCover();
            }
            toast(result.group==Library::singlesId?L"已移到列表外层":L"已移入「"+dest->name+L"」");
        }
        SetTimer(window_,cacheTimer,900,nullptr);
    } else {
        if (commit && slot.valid() && changingList) toast(L"目标中已有这首单曲，已保留原位置");
        rows_=lib_.rows(false,&filter_);
        scroll_=drag.scroll;
        layout();
    }
    hover_=cursorHit();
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
