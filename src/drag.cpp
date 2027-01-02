#include "app.h"
#include <algorithm>
#include <cmath>

DropTarget App::dropTarget(Point p) {
    const auto& list=ui_.list;
    const bool header=drag_.source.track<0;
    if (p.x<list.left || p.x>=list.right) return {};
    if (p.y>=ui_.headerY-25 && p.y<ui_.headerY+25) return {{0,0},-1,-1,true};
    if (!list.contains(p)) return {};

    const int i=ui_.rowAt(p.y,scroll_);
    if (i>=static_cast<int>(rows_.size())) {
        const auto line=ui_.row(static_cast<int>(rows_.size()),scroll_).top;
        if (header) return {{0,static_cast<int>(lib_.groups.size())},-1,line};
        auto dest=rows_.empty()?nullptr:lib_.find(rows_.back().group);
        if (!dest) return {};
        return {{dest->id,dest->size()},-1,line};
    }
    const auto row=rows_[i];
    const auto r=ui_.row(i,scroll_);
    // Near the centre, dropping on the neighbouring row swaps their positions.
    const bool after=p.y>r.cy()+4 || (p.y>=r.cy()-4 && i>pressed_.index);
    const float line=after?r.bottom+1:r.top-1;
    if (!header && row.track>=0) return {{row.group,row.track+int(after)},-1,line};
    auto dest=lib_.find(row.group);
    if (!dest) return {};
    if (!header) return {{row.group,row.group==drag_.source.group?0:dest->size()},i};
    // Hidden albums still occupy slots in the real queue.
    const int slot=static_cast<int>(dest-lib_.groups.data());
    return {{0,slot+int(after)},-1,line};
}

bool App::moveDrag(Point p) {
    const bool starting=!drag_.active();
    if (starting) {
        if (pressed_.control!=Control::row && pressed_.control!=Control::group) return false;
        if (pressed_.index<0 || pressed_.index>=static_cast<int>(rows_.size())) return false;
        const float dx=p.x-drag_.origin.x,dy=p.y-drag_.origin.y;
        // A sideways slip on a pinned album must not select the first saved slot.
        if (dx*dx+dy*dy<25) return false;
        if (ui_.frozenRow>=0 && pressed_==Hit{Control::group,ui_.frozenRow} && std::abs(dy)<5) return false;
        drag_.source=rows_[pressed_.index];
        drag_.scroll=scroll_;
        if (drag_.source.track<0) {
            // Anchor to the header reached by the first movement, if any.
            const int over=ui_.list.contains(p)?ui_.rowAt(p.y,scroll_):-1;
            const int anchor=over>=0 && over<int(rows_.size()) && rows_[over].track<0?over:pressed_.index;
            const float top=ui_.row(anchor,scroll_).top;
            const Row header=rows_[anchor];
            rows_=lib_.rows(true,&filter_,&ui_.albums.indices);
            ui_.playingRow=-1;
            pressed_.index=rowIndex(drag_.source);
            const float desired=ui_.list.top+ui_.rowTop(rowIndex(header))-top;
            scroll_=std::clamp(desired,0.f,maxScroll());
            layout();
            // At either end the header may shift when the tracks disappear.
            // Keep the initial drop on that header if released without moving.
            if (over==anchor && desired!=scroll_) {
                drag_.target=dropTarget({p.x,p.y+desired-scroll_});
                drag_.initialDropY=p.y+scroll_;
            }
        } else positionSearch();
        KillTimer(window_,tipTimer);
        showTip_=false;
    }
    hover_={};
    // Mouse-up repeats the last pointer position. A vertical move or scroll
    // switches hit testing to the compacted rows shown on screen.
    if (!ui_.list.contains(p) || drag_.initialDropY!=p.y+scroll_) {
        drag_.initialDropY.reset();
        drag_.target=dropTarget(p);
    }
    // Only request ticks inside an edge zone, at the original speed of up to
    // 32 DIPs per 35 ms. Pauses in the message loop must not cause a large jump.
    const auto list=ui_.scrollArea();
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
    ui_.positionRows(scroll_);
    moveDrag(cursor_);
}

void App::endDrag(bool commit) {
    if (!drag_.active()) return;
    const auto drag=drag_;
    drag_={};
    pressed_={};
    KillTimer(window_,dragTimer);
    if (GetCapture()==window_) ReleaseCapture();

    auto slot=drag.target.slot;
    const auto src=drag.source;
    if (commit && slot.valid() && src.track>=0 && drag.target.topBar) slot.group=lib_.defaultAlbum().id;
    const bool changingList=src.track>=0 && src.group!=slot.group;
    const bool movingCurrent=lib_.activeId==src.group && lib_.active() && lib_.active()->current==src.track;
    const auto result=commit && slot.valid()?lib_.move(src,slot):Row{};
    if (result.group) {
        if (src.track<0) scroll_=drag.scroll;
        rebuild(changingList);
        auto dest=lib_.find(result.group);
        const int index=rowIndex(filter_.expanded(*dest)?result:Row{dest->id});
        // Show the moved header in context even if the old scroll position
        // would immediately pin it again and hide its new neighbour.
        if (src.track<0 && index>=0 && index==ui_.frozenRow)
            scrollTo(ui_.rowTop(index-1));
        else reveal(index);
        if (changingList) {
            if (movingCurrent) {
                // Library::move changed the active playlist without opening a
                // new graph. Apply its sound in place and keep the audio clock.
                playlistSoundChanged();
                setRate(lib_.rate);
                setBands(lib_.gains);
                updateCover();
            }
            toast(L"已移入「"+dest->name+L"」");
        }
        SetTimer(window_,cacheTimer,900,nullptr);
    } else {
        if (commit && slot.valid() && changingList) {
            const auto from=lib_.find(src.group),to=lib_.find(slot.group);
            if (from && to && from->valid(src.track) && !to->accepts(from->items[src.track]))
                toast(L"目标专辑已过滤该格式，已保留原位置");
            else if (from && to && from->valid(src.track) && to->conflictsWithImage(from->items[src.track]))
                toast(L"同一文件的整轨和分轨不能混放，已保留原位置");
            else toast(L"目标中已有这首单曲，已保留原位置");
        }
        scroll_=drag.scroll;
        updateRows();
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
    const auto label=header?L"拖到这里移至列表开头":
        src.group==lib_.defaultId?L"拖到这里移至专辑开头":L"拖到这里移入"+defaultAlbumLabel();
    g_.text(label,area,14,dest.topBar?onAccent():t.accent,600,Align::center);
    const auto body=ui_.scrollArea();
    g_.clip(body);
    auto source=ui_.row(pressed_.index,scroll_);
    g_.fill(source,t.paper,10,.58f);
    g_.outline(source.inset(1),t.rail,9);
    g_.unclip();
    g_.clip(dest.header>=0 && dest.header==ui_.frozenRow?list:body);
    if (dest.header>=0) {
        auto r=ui_.row(dest.header,scroll_).inset(1);
        g_.fill(r,t.accent,9,.09f);
        g_.outline(r,t.accent,9,2);
    } else if (dest.line>=0) {
        float y=std::clamp(dest.line,body.top+3,body.bottom-3);
        float left=list.left+(dest.slot.group?35.f:5.f);
        g_.line({left,y},{list.right-3,y},t.accent,2.4f);
        g_.circle(left,y,3.5f,t.accent);
    }
    g_.unclip();
    if (dest.topBar || dest.header>=0 || !dest.slot.valid()) return;
    auto origin=lib_.find(src.group);
    if (!origin || (!header && !origin->valid(src.track))) return;
    std::wstring text=header?origin->name:origin->items[src.track].displayName();
    float w=std::clamp(36.f+static_cast<float>(text.size())*14.f,92.f,std::min(260.f,list.width()-12));
    // Offset the badge to leave the insertion line and neighbouring titles visible.
    float x=list.right-10-w/2;
    float y=cursor_.y+65<list.bottom?cursor_.y+48:cursor_.y-48;
    auto badge=box(x,y,w,32);
    g_.fill(badge,t.ink,9,.98f);
    g_.text(text,{badge.left+12,badge.top,badge.right-12,badge.bottom},13,t.paper,header?500:400,Align::center);
}
