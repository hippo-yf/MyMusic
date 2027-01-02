#include "app.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace fs=std::filesystem;

static bool sideMenuTrigger(Control id) {
    return id==Control::lyricsTab || id==Control::lyricMenu;
}

bool App::lyricsVisible() const {
    const auto& s=lib_.session;
    return s.showLyrics || (s.lyricsPane && !mini_ && !s.playlistHidden());
}

bool App::headerControl(Control id) {
    return id==Control::playlist || id==Control::pin || id==Control::mini ||
           id==Control::minimize || id==Control::maximize || id==Control::close ||
           id==Control::listTab || id==Control::lyricsTab || id==Control::lyricMenu;
}

float App::lyricHeaderOpacity() const {
    if (!ui_.sideLyrics || headerControl(focus_.control) || headerControl(pressed_.control) ||
        (panel_==Panel::commands && popup_.action==Action::chooseLyrics)) return 1;
    return headerOpacity_;
}

void App::revealLyricHeader() {
    constexpr UINT idle=2000;
    // Mouse movements extend the deadline without recreating a timer per pixel.
    if (!lyricHeaderDeadline_ || headerOpacity_<1) SetTimer(window_,lyricHeaderTimer,idle,nullptr);
    lyricHeaderDeadline_=GetTickCount64()+idle;
    if (headerOpacity_==1) return;
    headerOpacity_=1;
    refreshSurface(false);
}

void App::stopLyricHeader() {
    KillTimer(window_,lyricHeaderTimer);
    lyricHeaderDeadline_=0;
    headerOpacity_=0;
}

void App::fadeLyricHeader(ULONGLONG now) {
    if (!lyricHeaderDeadline_) return;
    if (!ui_.sideLyrics || IsIconic(window_) || closing_) {stopLyricHeader();return;}
    if (now<lyricHeaderDeadline_) {
        SetTimer(window_,lyricHeaderTimer,UINT(lyricHeaderDeadline_-now),nullptr);
        return;
    }
    if (headerControl(pressed_.control) || sideMenuTrigger(hover_.control)) {revealLyricHeader();return;}
    if (headerControl(focus_.control) || (panel_==Panel::commands && popup_.action==Action::chooseLyrics)) {
        stopLyricHeader();
        return;
    }
    if (headerControl(hover_.control)) {
        hover_={};
        if (showTip_) refreshSurface(false);
        showTip_=false;
        KillTimer(window_,tipTimer);
    }
    const float u=std::min(1.f,float(now-lyricHeaderDeadline_)/200.f);
    if (u<1) {
        headerOpacity_=1-u*u*(3-2*u);
        SetTimer(window_,lyricHeaderTimer,16,nullptr);
    } else stopLyricHeader();
    const auto dirty=pixelBounds(ui_.lyricHeader());
    InvalidateRect(window_,&dirty,FALSE);
}

bool App::sideMenuVisible() const {
    if (!ui_.sideLyrics || !lyricHeaderOpacity()) return false;
    return sideMenuTrigger(hover_.control) || sideMenuTrigger(focus_.control) ||
           (panel_==Panel::commands && popup_.action==Action::chooseLyrics);
}

void App::syncLyricPane(bool wasVisible) {
    if (wasVisible!=lyricsVisible()) loadLyrics();
    else layout();
    syncPlaybackTimers(IsIconic(window_)!=FALSE);
    hover_=cursorHit();
    showTip_=false;
    KillTimer(window_,tipTimer);
    refresh();
}

void App::showLyricsPane(bool right) {
    auto& s=lib_.session;
    if (right==s.lyricsPane || drag_.active()) return;
    const bool wasVisible=lyricsVisible();
    if (!floating_.window && panel_!=Panel::none) openPanel(Panel::none);
    focus_={};
    if (right && searchEdit_ && !filter_.active()) closeSearch();
    s.lyricsPane=right;
    lyricBrowse_=-1;
    KillTimer(window_,lyricTimer);
    syncLyricPane(wasVisible);
}

int App::lyricRows() {
    if (!lib_.session.showLyrics || !lib_.current()) return 0;
    return lyrics_.lines.empty()?1:3;
}

void App::toggleLyrics() {
    if (panel_!=Panel::none) openPanel(Panel::none);
    if (focus_.control==Control::lyricMenu) focus_={Control::lyricToggle};
    if (ui_.sideLyrics) {
        lib_.session.showLyrics=false;
        showLyricsPane(false);
        return;
    }
    lib_.session.showLyrics=!lib_.session.showLyrics;
    loadLyrics();
    syncPlaybackTimers(IsIconic(window_)!=FALSE);
    hover_=cursorHit();
    showTip_=false;
    refresh();
}

void App::saveLyrics(fs::path path,int delay) {
    auto track=lib_.current();
    if (!track) return;
    lyricDelay_=std::clamp(delay,-lyrics::maxDelay,lyrics::maxDelay);
    if (path.empty() && !lyricDelay_) track->lyricSettings.reset();
    else track->lyricSettings=std::make_shared<LyricSettings>(std::move(path),lyricDelay_);
    SetTimer(window_,cacheTimer,1200,nullptr);
}

void App::loadLyrics(std::optional<fs::path> selected,bool refreshIndex) {
    if (selected && !selected->empty() && !selected->is_absolute()) {
        std::error_code ec;
        *selected=fs::absolute(*selected,ec);
        if (ec || !selected->is_absolute()) {toast(L"歌词文件路径无效");return;}
    }
    // Passing an empty audio path cancels pending imports. A manual choice
    // can still be validated while hidden, and only a valid one reopens it.
    const auto track=(lyricsVisible() || selected)?lib_.current():nullptr;
    const auto audio=track?track->path:fs::path{};
    const auto settings=track?track->lyricSettings:nullptr;
    const auto file=selected?*selected:settings?settings->file:fs::path{};
    lyricDelay_=settings?settings->delay:0;
    lyricBrowse_=-1;
    KillTimer(window_,lyricTimer);
    resetLyricPage();
    const int album=track?lib_.activeId:0;
    const unsigned number=track?track->trackNumber():0;
    // Only whole-file lyrics share a timeline across slices of one image.
    if (audio.empty() || audio!=lyricTrack_ || album!=lyricAlbum_ ||
        (number!=lyricNumber_ && lyrics_.trackRelative)) lyrics_={};
    lyricTrack_=audio;
    lyricAlbum_=album;
    lyricNumber_=number;
    lyricLoading_=!audio.empty();
    layout();
    // Imports cancels pending and queued completions on each new request.
    imports_.loadLyrics(audio,file,lib_.session.lyricFolders,track && (track->part || track->remote())?track->title:std::wstring{},refreshIndex,
                        track && (track->remote() || (track->access!=TrackAccess::full && !selected && !refreshIndex)),
                        [this,album,number,audio,file,explicitChoice=selected.has_value()](lyrics::Sheet sheet) {
        auto current=lib_.current();
        if (closing_ || !current || lib_.activeId!=album || current->trackNumber()!=number || current->path!=audio) return;
        lyricLoading_=false;
        if (explicitChoice && !file.empty() && sheet.source!=file) {
            toast(L"歌词文件为空、过大或无法读取");
            if (lyrics_.lines.empty()) loadLyrics();
            return;
        }
        if (explicitChoice) {
            saveLyrics(file,lyricDelay_);
            if (!ui_.sideLyrics) lib_.session.showLyrics=true;
        }
        lyrics_=std::move(sheet);
        resetLyricPage();
        lyricBrowse_=-1;
        layout();
        hover_=cursorHit();
        syncPlaybackTimers(IsIconic(window_)!=FALSE);
        refreshSurface(false);
    },track && track->remote() && player_.active()?playbackConnection_:nullptr);
}

double App::lyricOrigin() {
    auto track=lib_.current();
    return track && !lyrics_.trackRelative?track->range().start:0.;
}

int64_t App::lyricTime() {
    const auto pos=pressed_.control==Control::seek?seekTarget(cursor_.x):
                   opening_?pendingSeek_:playback_.seconds;
    return std::llround((pos+lyricOrigin())*1000)-lyricDelay_;
}

int App::lyricCenter(int64_t time) const {
    if (lyricBrowse_>=0) return lyricBrowse_;
    int current=lyrics_.current(time);
    if (current<0) return 0;
    if (time>=lyrics_.lines[current].until && current+1<int(lyrics_.lines.size())) return current+1;
    return current;
}

lyrics::Highlight App::lyricProgress(int index,int64_t time) {
    const auto& line=lyrics_.lines[index];
    const bool byLine=lib_.session.lyricsByLine;
    int64_t end;
    if (index+1<int(lyrics_.lines.size())) end=lyrics_.lines[index+1].ms;
    else {
        end=std::llround(duration()*1000)-lyricDelay_;
        if (end<=line.ms) end=INT64_MAX;
        if ((byLine || line.words.empty()) && line.until==INT64_MAX) end=std::min(end,line.ms+6000);
    }
    if (byLine) {
        // Use only the cue's own duration for scrolling overflowing text.
        // The entire cue, including any translation, is lit from the start.
        end=std::min(end,line.until);
        if (time<line.ms || time>=line.until) return {};
        return {0,line.text.size(),time>=end?1.f:float(time-line.ms)/float(end-line.ms)};
    }
    return line.highlight(time,end);
}

static int wrappedPart(const std::vector<UINT>& ends,float position) {
    const auto next=std::upper_bound(ends.begin(),ends.end(),position);
    return std::min(int(next-ends.begin()),int(ends.size())-1);
}

bool App::lyricsChanged() {
    if (!lyrics_.timed) return false;
    const auto now=lyricTime();
    if (now==lyricPaintTime_) return false;
    const auto current=lyrics_.current(now);
    if (current!=lyrics_.current(lyricPaintTime_)) return true;
    if (current<0 || (lyricBrowse_>=0 && lyricBrowse_!=current)) return false;
    const auto& line=lyrics_.lines[current];
    if ((now<line.until)!=(lyricPaintTime_<line.until)) return true;
    if (lib_.session.lyricsByLine) {
        if (ui_.sideLyrics) {
            const auto& ends=lyricPage_.centerBreaks;
            if (lyricBrowse_>=0 || int(ends.size())<=lyricPage_.capacity) return false;
            const auto progress=lyricProgress(current,now);
            return wrappedPart(ends,float(progress.end)*progress.fraction)!=lyricPage_.part;
        }
        if (!lyricOverflow_) return false;
    }
    return lyricProgress(current,now)!=lyricProgress(current,lyricPaintTime_);
}

void App::drawLyrics() {
    using enum Control;
    const auto area=ui_.playerRect(lyric);
    lyricOverflow_=false;
    if (area.width()<=0) return;
    const auto& t=palette();
    if (!mini_ && (hover_.control==lyric || hover_.control==lyricMenu)) {
        const auto more=ui_.playerRect(lyricMenu);
        bool hot=hover_.control==lyricMenu;
        if (hot) g_.fill(more,t.light,8);
        g_.icon(Icon::more,more.cx(),more.cy(),17,hot?t.accent:t.secondary);
    }
    if (lyrics_.lines.empty()) {
        auto color=hover_.control==lyric?t.accent:t.secondary;
        g_.icon(Icon::note,area.cx()-35,area.cy(),14,color);
        g_.text(lyricLoading_?L"匹配中…":L"选择歌词",box(area.cx()+10,area.cy(),76,24),12,color,500,Align::center);
        return;
    }
    const auto time=lyricTime();
    g_.setLyricBackground(t.dark());
    const auto center=lyricCenter(time);
    arrangeLyricPage(center,0,time);
    lyricPaintTime_=time;
    const auto& page=lyricPage_;
    const auto count=int(lyrics_.lines.size());
    const Point cursor{cursor_.x/ui_.playerScale,cursor_.y/ui_.playerScale};
    const float step=area.height()/page.capacity;
    float y=page.displayedTop()/ui_.playerScale;
    g_.clip(area);
    for (const auto& row:page.visibleRows()) {
        const Rect bounds{area.left,y,area.right,y+step};
        y=bounds.bottom;
        if (bounds.bottom<=area.top || bounds.top>=area.bottom) continue;
        const int i=row.line;
        const auto& line=lyrics_.lines[i];
        const bool hover=hover_.control==lyric && bounds.contains(cursor);
        const float distance=std::abs(bounds.cy()-area.cy())/step;
        const float emphasis=page.slide.active()?std::max(0.f,1-distance):float(i==center);
        const float alpha=std::clamp((page.capacity+1)*.5f-distance,0.f,1.f);
        const Point pivot{bounds.cx(),bounds.cy()};
        // Scale the two fixed font layouts so a slide never creates a new font per frame.
        const float size=std::lerp(ui_.lyricContextFont,ui_.lyricFont,emphasis);
        // A one-line player has no preview rows. Keep both moving phrases
        // in their karaoke layout, including the end of an overflowing line.
        const float weight=ui_.singleLyric?1.f:emphasis;
        if (weight<1) {
            Graphics::ScaleScope zoom(g_,size/ui_.lyricContextFont,pivot);
            g_.text(line.text,bounds,ui_.lyricContextFont,hover?t.accent:t.secondary,400,Align::center,
                    true,alpha*std::min(1.f,2*(1-weight)),line.format());
        }
        if (weight<=0) continue;
        Graphics::ScaleScope zoom(g_,size/ui_.lyricFont,pivot);
        if (i!=center) {
            const bool sung=lyrics_.timed && lyricBrowse_<0 && i<center;
            const auto progress=sung?lyrics::Highlight{0,line.text.size(),1}:lyrics::Highlight{};
            g_.lyricText(line.text,bounds,ui_.lyricFont,lyrics_.timed?t.ink:t.accent,t.accent,
                         progress,-1,alpha*weight,line.format());
            continue;
        }
        const bool active=!lyrics_.timed || (time>=line.ms && time<line.until &&
                                             (i==count-1 || time<lyrics_.lines[i+1].ms));
        auto progress=active && lyrics_.timed?lyricProgress(i,time):lyrics::Highlight{};
        const auto base=!lyrics_.timed?t.accent:active||hover||lyricBrowse_>=0?t.ink:t.secondary;
        float pan=!lyrics_.timed && hover?
            std::clamp((cursor.x-bounds.left-8)/std::max(1.f,bounds.width()-16),0.f,1.f):-1.f;
        if (lib_.session.lyricsByLine && active && lyrics_.timed) {
            pan=progress.fraction;
            progress={0,line.text.size(),1};
        }
        lyricOverflow_=g_.lyricText(line.text,bounds,ui_.lyricFont,base,t.accent,progress,pan,alpha*weight,line.format());
    }
    g_.unclip();
}

float App::LyricPage::displayedTop() const {
    return slide.active()?std::lerp(slide.fromTop,slide.toTop,slide.progress):top;
}

float App::LyricPage::displayedFocus() const {
    return slide.active()?std::lerp(slide.fromFocus,focusY,slide.progress):focusY;
}

int App::LyricPage::rowAt(float y) const {
    const auto first=displayedTop();
    if (step<=0 || y<first) return -1;
    const int index=static_cast<int>((y-first)/step);
    return index<int(visibleRows().size())?index:-1;
}

void App::resetLyricPage() {
    lyricPage_={};
}

void App::advanceLyricSlide(std::chrono::steady_clock::time_point now) {
    auto& slide=lyricPage_.slide;
    if (!slide.active()) return;
    if (ui_[Control::lyric].width()<=0 || IsIconic(window_) || closing_) {resetLyricPage();return;}
    const auto elapsed=std::chrono::duration<float,std::milli>(now-slide.start).count();
    const float u=std::clamp(elapsed/slide.duration.count(),0.f,1.f);
    const float previous=slide.progress;
    slide.progress=u*u*(3-2*u);
    if (slide.windSpan>0 && mist_.period && slide.progress>previous) {
        const float limit=1.35f*lyricPage_.step;
        const float distance=std::clamp(slide.fromTop-slide.toTop,-limit,limit);
        const float y=lyricPage_.displayedFocus()-std::copysign(.42f*lyricPage_.font,distance);
        mist_.field.lyricWind.push(y/ui_.height,slide.windSpan,lyricPage_.font/ui_.height,
                                   distance*(slide.progress-previous)/ui_.height);
    }
    if (u>=1) slide={};
    else {
        // Anchor deadlines to the start so a late frame never delays the rest.
        const auto frames=(now-slide.start)/slide.frame;
        slide.nextFrame=std::min(slide.start+(frames+1)*slide.frame,slide.start+slide.duration);
    }
    const auto dirty=pixelBounds(ui_[Control::lyric]);
    InvalidateRect(window_,&dirty,FALSE);
}

int App::lyricRowAt(Point point) const {
    const auto area=ui_[Control::lyric];
    if (!area.contains(point)) return -1;
    if (ui_.sideLyrics) return lyricPage_.rowAt(point.y);
    // Layout can move the cover and its lyrics before the next WM_PAINT.
    // Map the pointer into the last drawn rows relative to the center slot.
    const float offset=(point.y-area.cy())*(ui_.singleLyric?1:3)/area.height();
    return lyricPage_.rowAt(lyricPage_.focusY+offset*lyricPage_.step);
}

bool App::arrangeLyricPage(int center,float position,int64_t time) {
    auto& page=lyricPage_;
    const auto area=ui_[Control::lyric];
    const bool side=ui_.sideLyrics;
    const float font=ui_.lyricFont;
    const float spacing=static_cast<float>(lib_.session.sideLyricSpacing);
    const float sideStep=std::ceil(1.4f*font)+spacing;
    const int capacity=side?std::max(1,int((area.height()+spacing)/sideStep)):(ui_.singleLyric?1:3);
    const float step=side?sideStep:area.height()/capacity;
    auto wrap=[&](int i){
        const auto& line=lyrics_.lines[i];
        if (!side) return std::vector<UINT>{static_cast<UINT>(line.text.size())};
        return g_.lyricBreaks(line.text,area.width(),font,line.format());
    };
    const bool changed=page.center!=center || page.width!=area.width() || page.font!=font;
    if (changed) page.centerBreaks=wrap(center);
    const auto& ends=page.centerBreaks;
    // Keep every wrapped row of a line together whenever it fits in the pane.
    const int lastPart=int(ends.size())-1;
    int part;
    if (lyricBrowse_>=0) part=std::clamp(lyricBrowsePart_,0,lastPart);
    else if (lyrics_.timed && lib_.session.lyricsByLine && int(ends.size())<=capacity) part=lastPart/2;
    else part=wrappedPart(ends,position);
    const bool sameLayout=page.width==area.width() && page.height==area.height() &&
                          page.font==font && page.step==step && page.capacity==capacity &&
                          (side || page.focusY==area.cy());
    const bool rebuild=changed || page.part!=part || !sameLayout;
    if (rebuild) {
        auto& slide=page.slide;
        const float oldTop=page.displayedTop(),oldFocus=page.displayedFocus();
        const int oldCenter=page.center;
        std::vector<LyricRow> old;
        // Explicit seeks reset the page. A quiet gap can leave the last painted
        // timestamp several seconds behind even during continuous playback.
        const bool animate=!opening_ && pressed_.control!=Control::seek &&
                           (lyricBrowse_>=0 || time>=lyricPaintTime_);
        if (animate && sameLayout && std::abs(center-oldCenter)<=3)
            old=std::move(slide.active()?slide.rows:page.rows);
        slide={};
        page.center=center;
        page.part=part;
        page.width=area.width();
        page.height=area.height();
        page.font=font;
        page.step=step;
        page.capacity=capacity;
        // The sidebar fills unused space near the ends of a song. Under
        // the cover the first and last lines stay in the middle slot.
        auto& rows=page.rows;
        rows.clear();
        auto add=[&](int i,const std::vector<UINT>& breaks,int j) {
            rows.push_back({i,j,j?breaks[j-1]:0,breaks[j]});
        };
        const int prior=side?capacity-1:capacity/2;
        for (int j=part-1;j>=0 && int(rows.size())<prior;--j) add(center,ends,j);
        for (int i=center-1;i>=0 && int(rows.size())<prior;--i) {
            const auto breaks=wrap(i);
            for (int j=int(breaks.size())-1;j>=0 && int(rows.size())<prior;--j) add(i,breaks,j);
        }
        std::reverse(rows.begin(),rows.end());
        const int start=std::max(0,int(rows.size())-(capacity-1)/2);
        const int limit=side?start+capacity:int(rows.size())+1+capacity/2;
        for (int j=part;j<int(ends.size()) && int(rows.size())<limit;++j) add(center,ends,j);
        for (int i=center+1;i<int(lyrics_.lines.size()) && int(rows.size())<limit;++i) {
            const auto breaks=wrap(i);
            for (int j=0;j<int(breaks.size()) && int(rows.size())<limit;++j) add(i,breaks,j);
        }
        if (int(rows.size())>capacity) rows.erase(rows.begin(),rows.end()-capacity);
        const auto focus=std::find_if(rows.begin(),rows.end(),[&](const LyricRow& row) {
            return row.line==center && row.part==part;
        });
        const float offsetY=(float(focus-rows.begin())+.5f)*step;
        page.top=area.cy()-(side?step*static_cast<float>(rows.size())/2:offsetY);
        page.focusY=side?page.top+offsetY:area.cy();
        if (!old.empty()) {
            // Keep outgoing fragments until they are off screen. A second
            // scroll starts at the last painted positions, even mid-slide.
            const int first=std::max(0,int(std::floor((area.top-oldTop)/step)));
            const int last=std::min(int(old.size()),int(std::ceil((area.bottom-oldTop)/step)));
            if (first>=last) return true;
            auto before=[](const LyricRow& a,const LyricRow& b) {
                return std::tie(a.line,a.part)<std::tie(b.line,b.part);
            };
            slide.rows.reserve(capacity+4);
            std::set_union(old.begin()+first,old.begin()+last,rows.begin(),rows.end(),
                           std::back_inserter(slide.rows),before);
            auto offset=[&](const LyricRow& row) {
                return step*float(std::lower_bound(slide.rows.begin(),slide.rows.end(),row,before)-slide.rows.begin());
            };
            slide.fromTop=oldTop+first*step-offset(old[first]);
            slide.toTop=page.top-offset(rows.front());
            slide.fromFocus=oldFocus;
            slide.start=std::chrono::steady_clock::now();
            slide.nextFrame=slide.start+slide.frame;
            if (std::abs(slide.toTop-slide.fromTop)>3*step || std::abs(page.focusY-oldFocus)>3*step) slide={};
            else if (side && mist_.period && std::abs(slide.fromTop-slide.toTop)>.01f) {
                // Measure the highlighted visual row once, including wrapped lyrics.
                const auto text=std::wstring_view(lyrics_.lines[center].text).substr(focus->begin,focus->end-focus->begin);
                const auto style=lyrics_.lines[center].format(focus->begin,focus->end);
                slide.windSpan=std::min(g_.lyricWidth(text,font,style),area.width())/(ui_.width-ui_.split);
            }
        }
    }
    return rebuild;
}

void App::syncMist(bool visible) {
    if (!visible || !canAnimateMist()) {
        if (mist_.period) KillTimer(window_,mistTimer);
        mist_.period=0;
        mist_.last={};
        // Keep the last cloud image, but never replay a gust or a partial
        // lyric movement that occurred before the pause.
        mist_.field.lyricWind.clear();
        lyricPage_.slide.windSpan=0;
        return;
    }
    // Transport runs at 8 Hz at 1x. Only interpolation and presentation
    // follow the display timer, with a lower rate on very large surfaces.
    const float pixels=(ui_.width-ui_.split)*ui_.height*scale_*scale_;
    // Stay just below one or two 15.625 ms Windows timer ticks. Avoid
    // changing the system timer resolution for a background decoration.
    const UINT period=pixels>1500000.f || lib_.session.mistSpeed<=3?30u:15u;
    if (period==mist_.period) return;
    mist_.last=std::chrono::steady_clock::now();
    if (!SetTimer(window_,mistTimer,period,nullptr)) return;
    mist_.period=period;
}

RECT App::mistBounds() const {
    // The right and bottom edges are the physical client size. Rounding up at
    // fractional DPI could extend the dirty rect one pixel past WM_PAINT.
    return {std::lround(ui_.split*scale_),0,std::lround(ui_.width*scale_),std::lround(ui_.height*scale_)};
}

void App::updateMist() {
    if (!mist_.period) return;
    if (!canAnimateMist() || IsIconic(window_) || !IsWindowVisible(window_)) {
        syncMist(false);
        return;
    }
    const auto now=std::chrono::steady_clock::now();
    if (!canDrawPartial(false,true) || g_.occluded()) {
        mist_.last=now;
        return;
    }
    // Don't turn an outstanding spectrum or playhead update into a full
    // redraw. The next interpolation includes the time skipped here.
    if (GetUpdateRect(window_,nullptr,FALSE)) return;
    const float elapsed=std::chrono::duration<float>(now-mist_.last).count();
    mist_.last=now;
    mist_.field.advance(std::min(elapsed,.125f),lib_.session.mistSpeed*.1f);
    const auto dirty=mistBounds();
    InvalidateRect(window_,&dirty,FALSE);
}

void App::drawLyricBackground(float opacity) {
    const auto& t=palette();
    g_.lyricMist({ui_.split,0,ui_.width,ui_.height},
                 {t.top,t.bottom,t.paper,t.accent,t.landscape.sky,t.landscape.dusk,t.landscape.horizon,lib_.session.mistDensity},
                 mist_.field,opacity);
}

void App::drawSideLyrics(LyricPaint paint) {
    const auto area=ui_[Control::lyric];
    const auto& t=palette();
    if (lyrics_.lines.empty()) {
        const bool track=lib_.current()!=nullptr;
        const bool hot=track && hover_.control==Control::lyric;
        g_.icon(Icon::note,area.cx(),area.cy()-22,30,hot?t.accent:t.secondary);
        g_.text(!track?L"返回播放列表选歌":lyricLoading_?L"正在匹配歌词…":L"点击选择歌词文件",
                box(area.cx(),area.cy()+16,area.width(),30),14,hot?t.accent:t.secondary,500,Align::center);
        return;
    }
    const bool mist=paint==LyricPaint::mist;
    g_.setLyricBackground(t.dark());
    const auto time=mist?lyricPaintTime_:lyricTime();
    const int center=mist?lyricPage_.center:lyricCenter(time);
    const auto& active=lyrics_.lines[center];
    const bool timed=lyrics_.timed && time>=active.ms && time<active.until && lyrics_.current(time)==center;
    const bool byLine=lib_.session.lyricsByLine;
    const auto highlight=timed?lyricProgress(center,time):lyrics::Highlight{};
    const float position=std::lerp(float(highlight.begin),float(highlight.end),highlight.fraction);
    const bool rebuild=!mist && arrangeLyricPage(center,position,time);
    lyricPaintTime_=time;
    const auto& page=lyricPage_;
    const auto& slide=page.slide;
    const float focus=page.displayedFocus();
    const float radius=std::min({2.25f*page.step,focus-area.top,area.bottom-focus});
    // In between transitions, only one wrapped line needs a karaoke update.
    const Rect activeRow{area.left,std::max(area.top,focus-page.step*.5f),
                         area.right,std::min(area.bottom,focus+page.step*.5f)};
    const bool wordOnly=paint==LyricPaint::word && !byLine && !rebuild && !slide.active();
    const Rect dirty=wordOnly?activeRow:area;
    auto backdrop=[&] {
        drawLyricBackground();
        g_.lyricGlow(box(area.cx(),focus,area.width(),2*radius),t.accent,t.dark()?.075f:.05f);
    };
    g_.clip(dirty);
    if (!wordOnly) backdrop();
    if (!slide.active()) {
        // Direct2D's software bitmap sampler rounds from the clip origin.
        // Use the same clip for this row on full frames and karaoke ticks.
        g_.clip(activeRow);
        backdrop();
        g_.unclip();
    }
    float y=page.displayedTop();
    for (auto row:page.visibleRows()) {
        const Rect rect{area.left,y,area.right,y+page.step};
        y=rect.bottom;
        if (rect.bottom<=dirty.top || rect.top>=dirty.bottom) continue;
        const bool current=row.line==center && row.part==page.part;
        const auto& line=lyrics_.lines[row.line];
        const auto text=std::wstring_view(line.text).substr(row.begin,row.end-row.begin);
        const auto style=line.format(row.begin,row.end);
        const bool over=hover_.control==Control::lyric && rect.contains(cursor_);
        const float delta=std::abs(rect.cy()-focus);
        const bool whole=byLine && timed && row.line==center;
        const float emphasis=whole?1.f:std::max(0.f,1-delta/page.step);
        const float distance=std::min(1.f,delta/(area.height()*.5f));
        const float edge=std::min(rect.cy()-area.top,area.bottom-rect.cy());
        const float alpha=over?1.f:std::min(.73f-.42f*distance*distance,std::max(0.f,2*edge/page.step));
        // Scale a fixed DirectWrite layout, keeping the font cache independent of frame rate.
        const float scale=std::lerp(ui_.lyricContextFont/ui_.lyricFont,1.f,emphasis);
        Graphics::ScaleScope zoom(g_,scale,{rect.cx(),rect.cy()});
        if (emphasis<1)
            g_.text(text,rect,ui_.lyricFont,over?t.accent:t.ink,400,Align::center,
                    true,alpha*std::min(1.f,2*(1-emphasis)),style);
        if (emphasis<=0) continue;
        if (!byLine && current && timed && highlight.end>highlight.begin && position>row.begin && position<row.end) {
            const auto first=std::max<size_t>(highlight.begin,row.begin);
            const auto last=std::min<size_t>(highlight.end,row.end);
            const float fraction=(position-float(first))/float(last-first);
            g_.lyricText(text,rect,ui_.lyricFont,t.ink,t.accent,{first-row.begin,last-row.begin,fraction},-1,emphasis,style);
        } else {
            const bool sung=whole || (lyricBrowse_<0 && (row.line<center || (row.line==center && timed && position>=row.end)));
            if (sung && !style.runs.empty())
                g_.lyricText(text,rect,ui_.lyricFont,t.ink,t.accent,{0,text.size(),1},-1,emphasis,style);
            else g_.text(text,rect,ui_.lyricFont,!lyrics_.timed || sung?t.accent:t.ink,600,Align::center,
                         true,emphasis,style);
        }
    }
    g_.unclip();
}

void App::scrollLyrics(int steps) {
    if (lyrics_.lines.empty()) return;
    int line=lyricCenter(lyricTime());
    if (ui_.sideLyrics) {
        int part=lyricBrowse_>=0?lyricBrowsePart_:line==lyricPage_.center?lyricPage_.part:0;
        const auto area=ui_[Control::lyric];
        auto length=[&] {
            const auto& item=lyrics_.lines[line];
            return int(g_.lyricBreaks(item.text,area.width(),ui_.lyricFont,item.format()).size());
        };
        part+=steps;
        while (part<0 && line>0) {--line;part+=length();}
        int n=length();
        while (part>=n && line+1<int(lyrics_.lines.size())) {part-=n;++line;n=length();}
        lyricBrowsePart_=std::clamp(part,0,n-1);
    } else {
        line=std::clamp(line+steps,0,int(lyrics_.lines.size())-1);
        lyricBrowsePart_=0;
    }
    lyricBrowse_=line;
    if (lyrics_.timed) SetTimer(window_,lyricTimer,4000,nullptr);
    showTip_=false;
    KillTimer(window_,tipTimer);
    refresh();
}

void App::clickLyrics() {
    if (lyrics_.lines.empty()) {
        if (!mini_ && lib_.current()) openPicker(0,Picker::Mode::lyricFile);
        else if (ui_.sideLyrics) showLyricsPane(false);
        return;
    }
    const int index=lyricRowAt(cursor_);
    if (index<0) return;
    const auto row=lyricPage_.visibleRows()[index];
    if (lyrics_.timed) seek((lyrics_.lines[row.line].ms+lyricDelay_)/1000.-lyricOrigin());
    else {lyricBrowse_=row.line;lyricBrowsePart_=row.part;refresh();}
}

void App::lyricOptions() {
    const auto track=lib_.current();
    if ((!track && !ui_.sideLyrics) || mini_) return;
    popup_={};
    popup_.action=Action::chooseLyrics;
    popup_.anchor.y=ui_[Control::lyricMenu].cy();
    auto& choices=popup_.options;
    const bool automatic=track && (!track->lyricSettings || track->lyricSettings->file.empty());
    if (track) {
        popup_.row.group=lib_.activeId;
        popup_.trackPath=track->path;
        popup_.trackNumber=track->trackNumber();
        choices.push_back({L"选择歌词文件…",Action::chooseLyrics,!automatic});
    }
    choices.push_back({L"歌词文件夹…",Action::lyricFolders});
    if (track) {
        choices.push_back({L"自动匹配歌词",Action::automaticLyrics,automatic});
        choices.push_back({L"重新加载歌词",Action::reloadLyrics});
    }
    if (lyrics_.timed || lyricDelay_) choices.push_back({L"歌词偏移",Action::lyricTiming});
    choices.push_back({L"歌词字号",Action::lyricSize});
    choices.push_back({L"歌词行距",Action::lyricSpacing});
    choices.push_back({L"高亮方式",Action::lyricMode});
    if (ui_.sideLyrics) {
        choices.push_back({L"烟云浓度",Action::mistDensity});
        choices.push_back({L"扩散速度",Action::mistSpeed});
    }
    openPanel(Panel::commands);
}

void App::adjustLyricSetting(Control setting,int delta) {
    if (setting==Control::lyricTiming) {
        if (!popup_.matchesCurrent(lib_)) {
            cancelPopup();
            toast(L"当前曲目已切换");
            return;
        }
        if (!delta || lyrics_.timed) adjustLyrics(delta?lyricDelay_+delta*100:0);
        return;
    }
    auto& s=lib_.session;
    if (setting==Control::lyricMode) {
        const bool byLine=delta?delta>0:!s.lyricsByLine;
        if (s.lyricsByLine==byLine) return;
        s.lyricsByLine=byLine;
        resetLyricPage();
        SetTimer(window_,cacheTimer,1200,nullptr);
        refresh();
        return;
    }
    if (setting==Control::mistDensity || setting==Control::mistSpeed) {
        const bool density=setting==Control::mistDensity;
        auto& value=density?s.mistDensity:s.mistSpeed;
        const int step=density?Session::mistDensityStep:1;
        const int normal=density?Session::defaultMistDensity:Session::defaultMistSpeed;
        const int next=std::clamp(delta?value+step*delta:normal,0,density?Session::maxMistDensity:Session::maxMistSpeed);
        if (next==value) return;
        value=next;
        syncMist(!IsIconic(window_) && IsWindowVisible(window_));
        SetTimer(window_,cacheTimer,1200,nullptr);
        refresh();
        return;
    }
    const bool spacing=setting==Control::lyricSpacing;
    auto& current=s.lyricSetting(ui_.sideLyrics,spacing);
    const int normal=ui_.sideLyrics?(spacing?Session::defaultSideSpacing:Session::defaultSideSize):
                                    (spacing?Session::defaultLyricSpacing:Session::defaultLyricSize);
    const int next=std::clamp(delta?current+delta:normal,spacing?Session::minLyricSpacing:Session::minLyricSize,
                              Session::lyricLimit(ui_.sideLyrics,spacing));
    if (next==current) return;
    current=next;
    layout();
    hover_=cursorHit();
    SetTimer(window_,cacheTimer,1200,nullptr);
    refresh();
}

void App::lyricAction(Action action) {
    if (action==Action::lyricFolders) {showLyricFolders(lib_.session.lyricFolders);return;}
    if (!popup_.matchesCurrent(lib_)) {toast(L"当前曲目已切换");return;}
    if (action==Action::chooseLyrics) {openPicker(0,Picker::Mode::lyricFile);return;}
    if (action==Action::automaticLyrics) {loadLyrics(fs::path{});return;}
    if (action==Action::reloadLyrics) loadLyrics(std::nullopt,true);
}

void App::adjustLyrics(int delay) {
    auto track=lib_.current();
    if (!track) return;
    if (lyricDelay_==std::clamp(delay,-lyrics::maxDelay,lyrics::maxDelay)) return;
    saveLyrics(track->lyricSettings?track->lyricSettings->file:fs::path{},delay);
    lyricBrowse_=-1;
    if (panel_==Panel::commands && popup_.action==Action::chooseLyrics) {
        hover_=hit(cursor_); // A button can become disabled at either limit.
        refresh();
    } else toast(L"歌词偏移  "+decimalLabel(lyricDelay_/1000.,1,true)+L" 秒");
}
