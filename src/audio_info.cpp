#include "app.h"
#include "dsd_reader.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
bool putText(HWND owner,std::wstring_view text) {
    if (text.empty()) return false;
    auto data=GlobalAlloc(GMEM_MOVEABLE,(text.size()+1)*sizeof(wchar_t));
    if (!data) return false;
    bool copied=false;
    if (auto buffer=static_cast<wchar_t*>(GlobalLock(data))) {
        std::memcpy(buffer,text.data(),text.size()*sizeof(wchar_t));
        buffer[text.size()]=L'\0';
        GlobalUnlock(data);
        if (OpenClipboard(owner)) {
            copied=EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,data);
            CloseClipboard();
        }
    }
    if (!copied) GlobalFree(data);
    return copied;
}
}

UINT32 InfoText::position(Point p) const {
    p.y+=scroll;
    for (const auto& row:lines) {
        const auto b=row.bounds;
        if (p.y>=b.bottom) continue;
        if (p.y<b.top) return row.start;
        BOOL trailing{},inside{};
        DWRITE_HIT_TEST_METRICS hit{};
        row.layout->HitTestPoint(p.x-b.left,p.y-b.top,&trailing,&inside,&hit);
        return row.start+std::min(row.length,hit.textPosition+(trailing?hit.length:0));
    }
    return static_cast<UINT32>(text.size());
}

std::wstring_view InfoText::selection() const {
    const auto [first,last]=std::minmax(anchor,caret);
    return std::wstring_view(text).substr(first,last-first);
}

void App::copySelection() {
    if (panel_==Panel::info && !info_.selection().empty()) putText(panelHost(),info_.selection());
}

void App::prepareInfo() {
    const auto& t=palette();
    const auto r=ui_.panel;
    const bool narrow=r.width()<290;
    const float margin=narrow?14.f:18.f;
    info_.viewport={r.left+margin,r.top+48,r.right-margin,r.bottom-53};
    const float width=info_.viewport.width();
    auto list=lib_.find(popup_.row.group);
    const Track* track=nullptr;
    if (list) {
        auto& index=popup_.row.track;
        if (!list->valid(index) || !popup_.matches(list->items[index])) {
            auto found=std::find_if(list->items.begin(),list->items.end(),[&](const Track& item) {
                return popup_.matches(item);
            });
            index=found==list->items.end()?-1:static_cast<int>(found-list->items.begin());
        }
        if (list->valid(index)) track=&list->items[index];
    }

    // Visual wrapping must not insert newlines into a copied file path.
    std::wstring content;
    size_t count=0;
    float y=info_.viewport.top;
    auto line=[&](std::wstring_view value,Color ink,bool heading=false) {
        if (value.empty()) return;
        if (!content.empty()) content+=L"\r\n";
        const auto start=static_cast<UINT32>(content.size());
        content.append(value);
        const auto size=heading?16.f:narrow?12.f:12.5f;
        if (count==info_.lines.size()) info_.lines.emplace_back();
        auto& row=info_.lines[count++];
        if (!row.layout || row.layout->GetMaxWidth()!=width ||
            static_cast<IDWriteTextFormat*>(row.layout.Get())->GetFontSize()!=size || std::wstring_view(info_.text).substr(row.start,row.length)!=value)
            row.layout=g_.infoLayout(value,width,size,heading);
        DWRITE_TEXT_METRICS metrics{};
        row.layout->GetMetrics(&metrics);
        row.bounds={r.left+margin,y,r.right-margin,y+std::ceil(metrics.height)};
        y=row.bounds.bottom+(narrow?3.f:5.f);
        row.ink=ink;
        row.start=start;
        row.length=static_cast<UINT32>(value.size());
    };
    if (track) {
        const auto& item=*track;
        const auto& data=item.info;
        const auto name=item.displayName();
        line(name,t.accent,true);
        line(item.artist.empty()?list->name:item.artist,t.secondary);
        if (item.hasAlbum()) line(L"专辑名  "+*item.album,t.secondary);
        if (item.part) {
            line(L"CUE  第 "+std::to_wstring(item.trackNumber())+L" 轨     起点  "+
                 timeLabel(item.range().start,true),t.ink);
            if (cue::isSheet(item.part->sheet)) line(item.part->sheet.native(),t.secondary);
        }
        line(formatInfo(item,narrow?InfoLevel::encoding:InfoLevel::player),t.ink);
        auto duration=L"时长  "+timeLabel(item.duration,true);
        std::wstring details;
        if (data.bits) details=L"位深  "+std::to_wstring(data.bits)+L" bit";
        if (data.channels) {
            if (!details.empty()) details+=L"     ";
            details+=L"声道  "+std::to_wstring(data.channels);
        }
        if (narrow) {line(duration,t.ink);line(details,t.ink);}
        else line(details.empty()?duration:duration+L"     "+details,t.ink);
        if (data.bits==1 && dsd::isFile(item.path))
            line(L"解码格式  PCM Float32  ·  "+kiloLabel(dsd::pcmRate)+L" kHz",t.ink);
        auto bytes=L"文件大小  "+std::to_wstring(data.bytes)+L" 字节";
        std::wstring level;
        if (item.level.audible())
            level=(item.level.sampled?L"抽样 RMS  ":L"整曲 RMS  ")+decimalLabel(20*std::log10(item.level.rms),1)+L" dBFS";
        line(bytes,t.secondary);
        line(level,t.secondary);
        if (!item.title.empty() && item.title!=name) line(L"标签标题  "+item.title,t.secondary);
    }
    line(navidrome::remote(popup_.trackPath)?L"Navidrome  ·  在线播放":popup_.trackPath.native(),t.secondary);
    info_.lines.resize(count);
    if (info_.text!=content) {
        info_.text=std::move(content);
        info_.anchor=info_.caret=0;
        info_.scroll=0;
    }
    info_.limit=count?std::max(0.f,info_.lines.back().bounds.bottom-info_.viewport.bottom):0;
    info_.scroll=std::min(info_.scroll,info_.limit);
}

void App::drawInfo() {
    prepareInfo();
    const auto area=info_.viewport;
    const auto [first,last]=std::minmax(info_.anchor,info_.caret);
    g_.clip(area);
    for (const auto& row:info_.lines) {
        auto b=row.bounds;
        b.top-=info_.scroll;
        b.bottom-=info_.scroll;
        if (b.bottom<=area.top || b.top>=area.bottom) continue;
        auto start=std::clamp(first,row.start,row.start+row.length);
        auto end=std::clamp(last,row.start,row.start+row.length);
        g_.drawInfoLine(row.layout.Get(),b,row.ink,palette().accent,start-row.start,end-start);
    }
    g_.unclip();
    if (info_.limit>0) {
        const float length=std::max(18.f,area.height()*area.height()/(info_.limit+area.height()));
        const float top=area.top+info_.scroll/info_.limit*(area.height()-length);
        g_.fill(box(ui_.panel.right-7,top+length/2,3,length),palette().rail,1.5f);
    }
}
