#include "app.h"
#include <algorithm>
#include <cmath>

namespace fs=std::filesystem;

int App::lyricRows() {
    if (!lib_.session.showLyrics || !lib_.current()) return 0;
    return lyrics_.lines.empty()?1:3;
}

void App::toggleLyrics() {
    if (panel_!=Panel::none) openPanel(Panel::none);
    if (focus_.control==Control::lyricMenu) focus_={Control::lyricToggle};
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

void App::loadLyrics(std::optional<fs::path> selected) {
    if (selected && !selected->empty() && !selected->is_absolute()) {
        std::error_code ec;
        *selected=fs::absolute(*selected,ec);
        if (ec || !selected->is_absolute()) {toast(L"歌词文件路径无效");return;}
    }
    // Passing an empty audio path cancels pending imports. A manual choice
    // can still be validated while hidden, and only a valid one reopens it.
    const auto track=(lib_.session.showLyrics || selected)?lib_.current():nullptr;
    const auto audio=track?track->path:fs::path{};
    const auto settings=track?track->lyricSettings:nullptr;
    const auto file=selected?*selected:settings?settings->file:fs::path{};
    lyricDelay_=settings?settings->delay:0;
    lyricBrowse_=-1;
    KillTimer(window_,lyricTimer);
    if (audio!=lyricTrack_ || audio.empty()) lyrics_={};
    lyricTrack_=audio;
    lyricLoading_=!audio.empty();
    layout();
    // Imports cancels pending and queued completions on each new request.
    imports_.loadLyrics(audio,file,[this,audio,file,explicitChoice=selected.has_value()](lyrics::Sheet sheet) {
        auto current=lib_.current();
        if (closing_ || !current || current->path!=audio) return;
        lyricLoading_=false;
        if (explicitChoice && !file.empty() && sheet.source!=file) {
            toast(L"歌词文件为空、过大或无法读取");
            if (lyrics_.lines.empty()) loadLyrics();
            return;
        }
        if (explicitChoice) {
            saveLyrics(file,lyricDelay_);
            lib_.session.showLyrics=true;
        }
        lyrics_=std::move(sheet);
        lyricBrowse_=-1;
        layout();
        hover_=cursorHit();
        syncPlaybackTimers(IsIconic(window_)!=FALSE);
        refreshSurface(false);
    });
}

int64_t App::lyricTime() {
    const auto pos=pressed_.control==Control::seek?seekTarget(cursor_.x):
                   opening_?pendingSeek_:playback_.seconds;
    return std::llround(pos*1000)-lyricDelay_;
}

int App::lyricCenter(int64_t time) const {
    if (lyricBrowse_>=0) return lyricBrowse_;
    int current=lyrics_.current(time);
    if (current<0) return 0;
    if (time>=lyrics_.lines[current].until && current+1<int(lyrics_.lines.size())) return current+1;
    return current;
}

lyrics::Highlight App::lyricHighlight(int index,int64_t time) {
    const auto& line=lyrics_.lines[index];
    if (index+1<int(lyrics_.lines.size())) return line.highlight(time,lyrics_.lines[index+1].ms);
    // No following timestamp. Limit the estimate to the remaining track time.
    auto end=std::llround(duration()*1000)-lyricDelay_;
    if (end<=line.ms) end=INT64_MAX;
    if (line.words.empty() && line.until==INT64_MAX) end=std::min(end,line.ms+6000);
    return line.highlight(time,end);
}

bool App::lyricsChanged() {
    if (!lyrics_.timed) return false;
    const auto now=lyricTime();
    if (now==lyricPaintTime_) return false;
    const auto current=lyrics_.current(now);
    if (current!=lyrics_.current(lyricPaintTime_)) return true;
    if (current<0 || (lyricBrowse_>=0 && lyricBrowse_!=current)) return false;
    const auto& line=lyrics_.lines[current];
    return (now<line.until)!=(lyricPaintTime_<line.until) ||
           lyricHighlight(current,now)!=lyricHighlight(current,lyricPaintTime_);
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
    lyricPaintTime_=time;
    const auto center=lyricCenter(time);
    const auto count=int(lyrics_.lines.size());
    const Point cursor{cursor_.x/ui_.playerScale,cursor_.y/ui_.playerScale};
    const float step=ui_.singleLyric?area.height():area.height()/3;
    const int radius=ui_.singleLyric?0:1;
    for (int i=std::max(0,center-radius);i<=std::min(count-1,center+radius);++i) {
        const auto& line=lyrics_.lines[i];
        const auto bounds=box(area.cx(),area.cy()+(i-center)*step,area.width(),step);
        const bool hover=hover_.control==lyric && bounds.contains(cursor);
        if (i!=center) {
            g_.text(line.text,bounds,ui_.lyricContextFont,hover?t.accent:t.secondary,400,Align::center);
            continue;
        }
        const bool active=!lyrics_.timed || (time>=line.ms && time<line.until &&
                                             (i==count-1 || time<lyrics_.lines[i+1].ms));
        const auto progress=active && lyrics_.timed?lyricHighlight(i,time):lyrics::Highlight{};
        const auto base=!lyrics_.timed?t.accent:active||hover||lyricBrowse_>=0?t.ink:t.secondary;
        const float pan=!lyrics_.timed && hover?
            std::clamp((cursor.x-bounds.left-8)/std::max(1.f,bounds.width()-16),0.f,1.f):-1.f;
        lyricOverflow_=g_.lyricText(line.text,bounds,ui_.lyricFont,base,t.accent,progress,pan);
    }
}

void App::scrollLyrics(int steps) {
    if (lyrics_.lines.empty()) return;
    lyricBrowse_=std::clamp(lyricCenter(lyricTime())+steps,0,int(lyrics_.lines.size())-1);
    if (lyrics_.timed) SetTimer(window_,lyricTimer,4000,nullptr);
    showTip_=false;
    KillTimer(window_,tipTimer);
    refresh();
}

void App::clickLyrics() {
    if (lyrics_.lines.empty()) {
        if (!mini_ && lib_.current()) openPicker(0,true);
        return;
    }
    auto area=ui_[Control::lyric];
    const auto row=ui_.singleLyric?0:std::clamp(int(3*(cursor_.y-area.top)/area.height()),0,2)-1;
    int index=lyricCenter(lyricTime())+row;
    if (index<0 || index>=int(lyrics_.lines.size())) return;
    if (lyrics_.timed) seek((lyrics_.lines[index].ms+lyricDelay_)/1000.);
    else if (row) scrollLyrics(row);
}

void App::lyricOptions() {
    const auto track=lib_.current();
    if (!track || mini_) return;
    popup_={};
    popup_.trackPath=track->path;
    popup_.action=Action::chooseLyrics;
    popup_.anchor.y=ui_[Control::lyricMenu].cy();
    auto& choices=popup_.options;
    const bool automatic=!track->lyricSettings || track->lyricSettings->file.empty();
    choices.push_back({L"选择歌词文件…",Action::chooseLyrics,!automatic});
    choices.push_back({L"自动匹配歌词",Action::automaticLyrics,automatic});
    choices.push_back({L"重新加载歌词",Action::reloadLyrics});
    choices.push_back({L"歌词字号",Action::lyricSize});
    choices.push_back({L"歌词行距",Action::lyricSpacing});
    if (lyrics_.timed) {
        choices.push_back({L"歌词提前 0.1 秒",Action::earlierLyrics});
        choices.push_back({L"歌词延后 0.1 秒",Action::laterLyrics});
    }
    if (lyrics_.timed || lyricDelay_) {
        choices.push_back({L"重置偏移  "+decimalLabel(lyricDelay_/1000.,1,true)+L" 秒",Action::resetLyrics});
    }
    openPanel(Panel::commands);
}

void App::adjustLyricSetting(Control setting,int delta) {
    auto& s=lib_.session;
    const bool spacing=setting==Control::lyricSpacing;
    auto& current=spacing?s.lyricSpacing:s.lyricSize;
    const int value=delta?current+delta:(spacing?Session::defaultLyricSpacing:Session::defaultLyricSize);
    const int next=spacing?std::clamp(value,Session::minLyricSpacing,Session::maxLyricSpacing):
                           std::clamp(value,Session::minLyricSize,Session::maxLyricSize);
    if (next==current) return;
    current=next;
    layout();
    hover_=cursorHit();
    SetTimer(window_,cacheTimer,1200,nullptr);
    refresh();
}

void App::lyricAction(Action action) {
    auto track=lib_.current();
    if (!track || track->path!=popup_.trackPath) {toast(L"当前曲目已切换");return;}
    if (action==Action::chooseLyrics) {openPicker(0,true);return;}
    if (action==Action::automaticLyrics) {loadLyrics(fs::path{});return;}
    if (action==Action::reloadLyrics) {loadLyrics();return;}
    adjustLyrics(action==Action::resetLyrics?0:lyricDelay_+(action==Action::earlierLyrics?-100:100));
}

void App::adjustLyrics(int delay) {
    auto track=lib_.current();
    if (!track) return;
    saveLyrics(track->lyricSettings?track->lyricSettings->file:fs::path{},delay);
    lyricBrowse_=-1;
    toast(L"歌词偏移  "+decimalLabel(lyricDelay_/1000.,1,true)+L" 秒");
    refresh();
}
