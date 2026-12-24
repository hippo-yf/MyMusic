#include "app.h"
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>

std::wstring timeLabel(double seconds,bool hours) {
    // A transfer between sample rates can leave a track one frame shy
    // of a whole second. Round to milliseconds before displaying the clock.
    int total = static_cast<int>(std::round(std::max(0.,seconds)*1000.)/1000.);
    if (hours || total >= 3600) return std::format(L"{}:{:02}:{:02}",total/3600,total/60%60,total%60);
    return std::format(L"{:02}:{:02}",total/60,total%60);
}

namespace {
constexpr auto center = Align::center;
std::wstring fileType(const Track& track) {
    auto ext = track.path.extension().native();
    if (!ext.empty()) ext.erase(0,1);
    std::transform(ext.begin(),ext.end(),ext.begin(),[](wchar_t c){return std::towupper(c);});
    return ext;
}
}

std::wstring rateLabel(double value) {
    if (value <= minRate+.00001) return L"1/3×";
    auto label = std::format(L"{:.2f}",value);
    if (label.back() == L'0') label.pop_back();
    return label + L"×";
}

std::wstring formatInfo(const Track& item, InfoLevel level) {
    const auto& data = item.info;
    std::wstring out = fileType(item);
    if (data.bytes >= 1024*1024)
        out += std::format(L"  ·  {:.2f} MB", data.bytes/1048576.);
    else if (data.bytes)
        out += std::format(L"  ·  {:.1f} KB", data.bytes/1024.);
    if (data.bitrate) out += std::format(L"  ·  {} kbps",(data.bitrate+500)/1000);
    else if (data.bytes && item.duration>0)
        out += std::format(L"  ·  ≈{:.0f} kbps",data.bytes*.008/item.duration);
    if (data.sampleRate && level!=InfoLevel::row) out += std::format(L"  ·  {} kHz",data.sampleRate/1000.);
    return out;
}

void App::drawSlider(Rect bar, double value, bool large, bool hot) {
    const auto& t = palette();
    const float x = bar.left+bar.width()*static_cast<float>(std::clamp(value,0.,1.));
    const float y = bar.cy();
    const float radius = large ? 2.f : 1.6f;
    g_.fill({bar.left,y-radius,bar.right,y+radius},t.rail,radius);
    if (x>bar.left) g_.fill({bar.left,y-radius,x,y+radius},t.accent,radius);
    g_.circle(x,y,(large ? 5.f : 4.f)+(hot ? 1.5f : 0),t.accent);
}

void App::drawMini() {
    using enum Control;
    auto& t = palette();
    g_.cover(ui_.art);
    auto item = lib_.current();
    float top=ui_[lyric].width()>0?5.f:9.f;
    g_.text(item ? item->displayName() : L"MyMusic",{102,top,ui_.width-125,top+30},15,t.ink,600);
}

Rect App::progressBounds() const {
    const auto bar=ui_[Control::seek];
    // The mini cover shadow extends seven units below the artwork.
    if (mini_) return {bar.left-8,bar.cy()-10,ui_.width-10,bar.cy()+13};
    return {bar.left-8,bar.cy()-9,bar.right+8,ui_[Control::spectrumToggle].bottom+1};
}

void App::drawProgress() {
    using enum Control;
    auto hot=[this](Control c) { return hover_.control==c || pressed_.control==c; };
    const auto& t=palette();
    const auto bar = ui_[seek];
    double position = pressed_.control == seek ? seekTarget(cursor_.x) :
                      opening_ ? pendingSeek_ : playback_.seconds;
    if (mini_) {
        g_.text(timeLabel(position)+L" / "+timeLabel(duration()),
                {bar.right+7,bar.cy()-13,ui_.width-14,bar.cy()+12},11,t.secondary,500,Align::right);
    } else {
        const auto wave=ui_[spectrumToggle],words=ui_[lyricToggle];
        const float size=bar.width()<184 && duration()>=3600?11.f:12.f;
        g_.text(timeLabel(position),{bar.left,wave.top,wave.left-4,wave.bottom},size,t.secondary,500);
        g_.text(timeLabel(duration()),{words.right+4,words.top,bar.right,words.bottom},size,t.secondary,500,Align::right);
    }
    for (auto id:{spectrumToggle,lyricToggle}) {
        const auto toggle=ui_[id];
        const bool shown=id==spectrumToggle?lib_.session.showSpectrum:lib_.session.showLyrics;
        g_.fill(toggle,shown?(hot(id)?t.hot:t.accent):(hot(id)?t.light:t.paper),8);
        if (!shown) g_.outline(toggle.inset(.5f),hot(id)?t.accent:t.rail,8);
        const auto ink=shown?onAccent():hot(id)?t.accent:t.secondary;
        if (id==spectrumToggle) g_.icon(Icon::wave,toggle.cx(),toggle.cy(),16,ink);
        else g_.text(L"词",toggle,14,ink,600,center);
    }
    drawSlider(bar,duration() > 0 ? position/duration() : 0,!mini_,hot(seek));
}

void App::drawPlayingMark(Rect r) {
    const auto& t=palette();
    auto tick = GetTickCount64()/150;
    constexpr float heights[]{7,12,17,9,5,15,11};
    for (int k=0;k<4;++k)
        g_.fill(box(r.left+28+4.f*k,r.cy(),2.4f,heights[(tick+2*k)%7]),t.accent,1.2f);
}

void App::drawSwatch(Point point,const Theme& theme,Color background,float radius,bool checked) {
    const float gap=radius*1.12f;
    auto dot=[&](float x,Color color) {
        g_.circle(x,point.y,radius+1.3f,background);
        g_.circle(x,point.y,radius,color);
    };
    dot(point.x-gap,theme.ink);
    dot(point.x,theme.rail);
    dot(point.x+gap,theme.accent);
    if (checked) {
        auto x=point.x+gap,y=point.y;
        g_.path({{x-4.5f,y},{x-1.4f,y+3.3f},{x+4.8f,y-3.5f}},theme.dark()?theme.paper:0xFFFFFF,1.9f);
    }
}

void App::drawPlayer() {
    using enum Control;
    auto hot = [this](Control c) {return hover_.control == c || pressed_.control == c;};
    auto& t = palette();
    g_.gradient({0,0,ui_.split,ui_.height},t.top,t.bottom);
    auto x = ui_.split/2;
    if (mini_) drawMini();
    else {
        if (ui_.hasList()) g_.fill({ui_.split-1,0,ui_.split,ui_.height},t.rail,0,.52f);
        if (hot(about)) g_.fill(ui_[about],t.paper,10);
        const auto brand=ui_[about];
        g_.logo(box(brand.left+17,brand.cy()-1,26,26),t.accent,onAccent());
        g_.text(L"MyMusic",{brand.left+39,brand.top,brand.right,brand.bottom-2},17,hot(about)?t.accent:t.ink,700);
        for (auto id : {theme,appearance,equalizer}) {
            auto r=ui_[id];
            bool selected=(id==theme && panel_==Panel::colors) ||
                          (id==equalizer && (panel_==Panel::eq || !lib_.gains.neutral()));
            bool on=hot(id) || selected;
            if (on) g_.fill(r,t.paper,10);
            if (id==theme) drawSwatch({r.cx(),r.cy()},t,on?t.paper:t.top,8.3f);
            else g_.icon(id==equalizer?Icon::equalizer:t.dark()?Icon::moon:Icon::sun,
                         r.cx(),r.cy(),id==equalizer?20.f:18.f,on?t.accent:t.secondary);
        }
        g_.cover(ui_.art);
        const float scale=std::min(1.f,ui_.title.height()/32);
        if (auto track = lib_.current()) {
            g_.text(track->displayName(),ui_.title,std::round(21*scale),t.ink,600,center);
            std::wstring subtitle = error_ ? L"无法播放" : waitingLevel_ ? L"正在分析音量…" : opening_ ? L"正在打开…" :
                track->artist.empty() ? lib_.active()->name : track->artist;
            g_.text(subtitle,ui_.artist,std::max(12.f,std::round(13*scale)),error_ ? 0xDB5664 : t.secondary,400,center);
            g_.text(formatInfo(*track),ui_[details],12,hot(details) ? t.accent : t.secondary,500,center);
        } else g_.text(L"等待播放",box(x,ui_.artist.cy(),ui_.split-36,45),std::round(20*scale),t.ink,600,center);

        constexpr Icon icons[]{Icon::order,Icon::loop,Icon::repeat,Icon::shuffle,Icon::reverse};
        auto m = ui_[mode], s = ui_[speed];
        if (hot(mode)) g_.fill(m,t.light,10);
        g_.icon(icons[static_cast<int>(lib_.mode)],m.cx(),m.cy(),22,hot(mode) || lib_.mode != Mode::order ? t.accent : t.secondary);
        g_.text(rateLabel(lib_.rate),s,14,hot(speed) || panel_==Panel::rate || lib_.rate != 1 ? t.accent : t.secondary,600,center);
    }
    drawLyrics();
    if (lib_.session.showSpectrum) drawSpectrum();
    drawProgress();
    auto button=ui_[sound];
    bool active=hot(sound) || panel_==Panel::volume;
    if (active) g_.fill(button,t.light,10);
    auto colorV=active || lib_.match.enabled?t.accent:t.secondary;
    g_.icon(lib_.volume==0?Icon::muted:Icon::speaker,button.cx(),button.cy(),mini_?20.f:22.f,colorV);
    for (auto id : {previous,next}) {
        auto r = ui_[id];
        if (hot(id)) g_.fill(r,t.light,10);
        g_.icon(id == previous ? Icon::previous : Icon::next,r.cx(),r.cy(),mini_ ? 21.f : 26.f,hot(id) ? t.accent : t.ink);
    }
    const auto p = ui_[play];
    const float radius = p.width()/2-(pressed_.control == play ? 2 : 0);
    g_.circle(p.cx(),p.cy(),radius,hot(play) ? t.hot : t.accent);
    g_.icon(playing() ? Icon::pause : Icon::play,p.cx(),p.cy(),std::round(p.width()*.49f),onAccent());
}

void App::drawList() {
    using enum Control;
    const auto& t = palette();
    const auto& list = ui_.list;
    const float y = ui_.headerY;
    g_.fill({ui_.split,0,ui_.width,ui_.height},t.paper);
    g_.text(L"播放列表",{list.left+8,y-20,list.left+95,y+20},19,t.ink,600);
    int tracks=lib_.singles.size();
    for (const auto& collection:lib_.groups) tracks+=collection.size();
    std::wstring count=std::to_wstring(tracks);
    const float pillWidth = 17.f+7.f*static_cast<float>(count.size());
    Rect pill = box(list.left+97+pillWidth/2,y+1,pillWidth,22);
    if (rows_.empty() || pill.right+8<ui_[add].left) {
        g_.fill(pill,t.hover,11);
        g_.text(count,pill,12,t.secondary,600,center);
    }
    const bool empty = rows_.empty(), hot = hover_.control == add;
    auto a = ui_[add];
    g_.fill(a,empty ? (hot ? t.hot : t.accent) : (hot ? t.rail : t.light),10);
    const Color buttonText = empty ? onAccent() : t.accent;
    g_.icon(Icon::add,a.cx(),a.cy(),empty?25.f:19.f,buttonText);
    auto create=ui_[newGroup];
    if (hover_.control==newGroup) g_.fill(create,t.hover,9);
    auto folderColor=hover_.control==newGroup?t.accent:t.secondary;
    g_.icon(Icon::folder,create.cx(),create.cy(),21,folderColor);
    g_.icon(Icon::add,create.cx(),create.cy()+1.5f,10,folderColor);
    if (empty) {
        g_.emptyArt(list.cx(),ui_.emptyY-18,t.accent,t.light);
        g_.text(!adding_.empty() ? L"正在查找音频…" : L"拖入音乐或文件夹",
                box(list.cx(),ui_.emptyY+58,list.width(),32),16,t.secondary,500,center);
        return;
    }
    auto c = ui_[clearAll];
    if (hover_.control == clearAll) g_.fill(c,t.hover,10);
    g_.icon(Icon::trash,c.cx(),c.cy(),20,hover_.control==clearAll?0xD9485A:t.secondary);
    g_.clip(list);
    for (int i=static_cast<int>(scroll_/ui_.rowHeight);i<static_cast<int>(rows_.size());++i) {
        auto r=ui_.row(i,scroll_);
        if (r.top>=list.bottom) break;
        const auto entry = rows_[i];
        const auto group = lib_.find(entry.group);
        if (!group) continue;
        const bool over = hover_.index == i && hover_.control >= row && hover_.control <= groupAdd;
        const bool active = group->id == lib_.activeId;
        auto grip=[&](float x) {
            for (int k=-1;k<=1;++k)
                for (float offset:{-2.2f,2.2f})
                    g_.circle(x+offset,r.cy()+4.5f*k,1.25f,t.secondary,.82f);
        };
        if (entry.track < 0) {
            g_.fill(r,t.hover,10);
            if (group->id == lib_.targetId) g_.fill({r.left,r.cy()-9,r.left+3,r.cy()+9},t.accent,1.5f);
            g_.icon(group->expanded && !(drag_.active() && drag_.source.track<0) ? Icon::down : Icon::chevron,r.left+19,r.cy(),15,t.secondary);
            bool compact=r.width()<355;
            const bool busy=refreshing_.contains(group->id) || adding_.contains(group->id);
            if (!compact) {
                if (hover_==Hit{Control::group,i}) grip(r.left+44);
                else g_.icon(Icon::folder,r.left+44,r.cy(),19,active?t.accent:t.secondary);
            }
            auto playButton=ui_.groupButton(groupPlay,i,scroll_);
            auto countBox=box(playButton.left-20,r.cy(),39,28);
            g_.text(group->name,{r.left+(compact?36.f:62.f),r.top,countBox.left-3,r.bottom},
                    14,active?t.accent:t.ink,600);
            g_.text(std::to_wstring(group->size()),countBox,12,t.secondary,500,center);
            if (drag_.active() && drag_.target.header==i) {
                const bool same=drag_.source.group==group->id;
                g_.text(same?L"移到专辑开头":L"移入专辑",{playButton.left,r.top,r.right-16,r.bottom},
                        13,t.accent,600,Align::right);
                continue;
            }
            auto action=[&](Control control,Icon icon,Color ink) {
                auto button=ui_.groupButton(control,i,scroll_);
                bool hovered=hover_==Hit{control,i};
                if (hovered) g_.fill(box(button.cx(),r.cy(),30,31),t.light,8);
                g_.icon(icon,button.cx(),r.cy(),18,hovered?t.accent:ink);
            };
            if (group->size()) action(groupPlay,active && playing()?Icon::pause:Icon::play,t.accent);
            action(groupAdd,Icon::add,t.accent);
            action(groupRefresh,Icon::refresh,busy?t.accent:t.secondary);
            action(groupMore,Icon::more,t.secondary);
            continue;
        }
        requestDetails(entry.group,entry.track);
        const auto& track = group->items[entry.track];
        const bool selected = active && entry.track == group->current;
        if (selected || over) g_.fill(r,selected ? t.light : t.hover,10);
        if (hover_==Hit{Control::row,i}) grip(r.left+11);
        if (selected && playing()) {
            drawPlayingMark(r);
        } else if (selected) g_.icon(Icon::play,r.left+34,r.cy(),17,t.accent);
        else g_.text(std::format(L"{:02}",entry.track+1),box(r.left+34,r.cy(),46,26),12,t.secondary,500,center);
        g_.text(track.displayName(),{r.left+59,r.cy()-21,r.right-77,r.cy()+3},14,selected?t.accent:t.ink,600);
        auto line = formatInfo(track,InfoLevel::row);
        if (track.unavailable) line=L"文件不可用  ·  "+line;
        if (!track.artist.empty() && r.width()>=402 && track.artist.size()<=9)
            line=track.artist+L"  ·  "+line;
        g_.text(line,{r.left+59,r.cy()+1,r.right-64,r.cy()+22},12,t.secondary);
        if (over) g_.icon(Icon::close,r.right-24,r.cy(),17,hover_.control==remove?0xDC3650:t.secondary);
        else g_.text(track.duration>0 ? timeLabel(track.duration) : L"--:--",
                {r.right-75,r.top,r.right-14,r.bottom},12,selected?t.accent:t.secondary,400,Align::right);
    }
    g_.unclip();
    if (maxScroll()>0) {
        auto thumb = scrollThumb();
        g_.fill(box(thumb.cx(),thumb.cy(),hover_.control==scrollbar?6.f:4.f,thumb.height()),t.rail,3);
    }
}

void App::drawVertical(Rect r,double value,bool hot,bool bipolar) {
    auto& t=palette();
    float pos=r.bottom-r.height()*static_cast<float>(std::clamp(value,0.,1.));
    float origin=bipolar?r.cy():r.bottom;
    g_.fill(box(r.cx(),r.cy(),4,r.height()),t.rail,2);
    if (std::abs(pos-origin)>.1f) g_.fill(box(r.cx(),(pos+origin)/2,4,std::abs(pos-origin)),t.accent,2);
    if (hot) g_.circle(r.cx(),pos,12,t.accent,.16f);
    g_.circle(r.cx(),pos,hot?7.f:6.f,t.accent);
    g_.circle(r.cx(),pos,2.4f,onAccent());
}

void App::drawPanel() {
    if (panel_ == Panel::none) return;
    using enum Control;
    const auto& t = palette();
    const auto r = ui_.panel;
    if (panel_==Panel::eq || panel_==Panel::colors || panel_>=Panel::confirm)
        g_.fill({0,0,ui_.width,ui_.height},0x0C1020,0,.28f);
    for (int k=1;k<=9;++k) g_.fill(r.inset(-static_cast<float>(k)),0x151434,16.f+k,.014f);
    g_.fill(r,t.paper,15);
    g_.outline(r,t.rail,15);
    if (panel_>=Panel::commands) {drawPopup();return;}
    if (panel_==Panel::spectrum) {drawSpectrumPanel();return;}
    if (panel_==Panel::volume) {
        if (!mini_) g_.text(std::to_wstring(std::lround(lib_.volume*100))+L"%",
                            box(ui_[volume].cx(),r.top+19,54,24),13,t.accent,600,center);
        const auto& match=lib_.match;
        auto b=ui_[matchVolume];
        const float x=b.cx(),y=r.cy();
        g_.fill({b.right+1,r.top+17,b.right+2,r.bottom-17},t.rail);
        g_.text(L"音量均衡",box(x,y-28,64,24),13,t.ink,600,center);
        const bool on=match.enabled;
        const bool hot=hover_.control==matchVolume;
        auto pill=box(x,y,36,20);
        g_.fill(pill,on?(hot?t.hot:t.accent):(hot?t.secondary:t.rail),12);
        g_.circle(x+(on?8.f:-8.f),y,7.f,on?onAccent():t.paper);
        const auto item=lib_.current();
        std::wstring status=L"已关闭";
        if (on) {
            if (!anchor_.empty() || waitingLevel_) status=L"分析中…";
            else if (!item) status=L"等待播放";
            else if (item->levelFailed) status=L"无法分析";
            else if (!item->level.measured()) status=L"待分析";
            else if (!item->level.audible()) status=L"静音曲目";
            else if (!lib_.volume) status=L"已静音";
            else {
                const double trim=match.gain(item->level,lib_.volume)/lib_.volume;
                const double db=std::round(200.*std::log10(trim))*.1;
                if (db==0) status=L"0 dB";
                else if (std::abs(db)>=100 || std::round(db)==db)
                    status=std::format(L"{:+.0f} dB",db);
                else status=std::format(L"{:+.1f} dB",db);
            }
        }
        g_.text(status,box(x,y+28,64,23),11.5f,on?t.accent:t.secondary,500,center);
        drawVertical(ui_[volume],lib_.volume,hover_.control==volume || pressed_.control==volume,false);
        g_.icon(lib_.volume==0?Icon::muted:Icon::speaker,ui_[mute].cx(),ui_[mute].cy(),18,
                hover_.control==mute?t.accent:t.secondary);
        return;
    }
    const auto title = panel_ == Panel::eq ? L"均衡器" : panel_ == Panel::rate ? L"播放速度" : L"颜色主题";
    g_.text(title,{r.left+22,r.top+7,r.right-65,r.top+48},17,t.ink,600);
    if (hover_.control == dismiss) g_.fill(ui_.panelClose,t.hover,8);
    g_.icon(Icon::close,ui_.panelClose.cx(),ui_.panelClose.cy(),16,t.secondary);
    auto option = [&](Rect b, Hit id, std::wstring_view label, bool selected) {
        g_.fill(b,selected ? t.accent : hover_ == id ? t.light : t.hover,8);
        g_.text(label,b,13,selected ? onAccent() : t.ink,500,center);
    };
    if (panel_ == Panel::rate) {
        g_.text(rateLabel(lib_.rate),{r.left+120,r.top+7,r.right-57,r.top+48},16,t.accent,600,Align::right);
        const auto bar=ui_.rateBar;
        drawSlider(bar,(lib_.rate-minRate)/(maxRate-minRate),true,hover_.control==rateSlider);
        g_.text(L"1/3×",{bar.left,bar.cy()+8,bar.cx(),bar.cy()+32},12,t.secondary);
        g_.text(L"3.0×",{bar.cx(),bar.cy()+8,bar.right,bar.cy()+32},12,t.secondary,400,Align::right);
        for (int i=0;i<static_cast<int>(speedChoices.size());++i)
            option(ui_.speeds[i],{ratePreset,i},rateLabel(speedChoices[i]),std::abs(lib_.rate-speedChoices[i])<.0001);
    } else if (panel_ == Panel::eq) {
        drawEqualizer();
    } else {
        auto heading=[&](float y,Icon icon,const wchar_t* title) {
            g_.icon(icon,r.left+30,y,17,t.secondary);
            g_.text(title,{r.left+47,y-14,r.left+114,y+14},13,t.secondary,600);
            g_.fill({r.left+118,y-.5f,r.right-22,y+.5f},t.rail);
        };
        const bool twoColumns=ui_.colors[0].height()<50;
        heading(r.top+(twoColumns?58:67),Icon::sun,L"浅色主题");
        heading(r.top+(twoColumns?276:255),Icon::moon,L"深色主题");
        for (int i=0;i<static_cast<int>(ui_.colors.size());++i) {
            auto b=ui_.colors[i];
            const auto& choice=themes[i];
            const bool selected=lib_.theme==i, hot=hover_==Hit{color,i};
            const auto background=selected || hot ? choice.light : choice.top;
            g_.fill(b,background,12);
            g_.outline(b,selected || hot?choice.accent:choice.rail,12,selected?2.f:1.f);
            const bool narrow=b.width()<143;
            drawSwatch({b.left+(narrow?23:36),b.cy()},choice,background,narrow?8.f:11.2f,selected);
            g_.text(choice.name,{b.left+(narrow?47:68),b.top,b.right-(narrow?23:30),b.bottom},
                    narrow?13.f:14.f,choice.ink,selected?650:500);
            g_.icon(choice.dark()?Icon::moon:Icon::sun,b.right-(narrow?14:19),b.cy(),narrow?13.f:15.f,choice.secondary);
        }
    }
}

void App::drawFocus() {
    if (focus_.control == Control::none || panel_ != Panel::none) return;
    Rect r = focus_.index >= 0 ? ui_.row(focus_.index,scroll_) : ui_[focus_.control];
    if (focus_.control==Control::speed) {
        g_.fill(box(r.cx(),r.bottom-2,30,1.5f),palette().accent);
        return;
    }
    if (r.width()>0) g_.outline(r.inset(-2),palette().accent,focus_.control==Control::play?31.f:9.f,1.3f);
}

void App::drawOverlay() {
    using enum Control;
    if (drag_.active()) {drawDrag();return;}
    if (!notice_.empty() || (!adding_.empty() && !rows_.empty())) {
        std::wstring msg=notice_.empty()?L"正在查找音频…":notice_;
        float w=std::min(ui_.hasList()?ui_.list.width():ui_.width-20,40.f+static_cast<float>(msg.size())*13.f);
        Rect r=box(ui_.hasList()?ui_.list.cx():ui_.width/2,ui_.height-37,w,37);
        g_.fill(r,palette().ink,10,.96f);
        g_.text(msg,r.inset(5),13,palette().paper,400,center);
    }
    if (!showTip_ && pressed_.control!=seek && pressed_.control!=volume) return;
    auto c=pressed_.control!=none?pressed_.control:hover_.control;
    std::wstring tip;
    switch (c) {
    case mute: tip=lib_.volume==0?L"取消静音":L"静音"; break;
    case matchVolume: tip=lib_.match.enabled?L"关闭音量均衡":L"后续曲目匹配当前曲目的平均音量";break;
    case sound:
        if (panel_!=Panel::volume) tip=mini_?L"音量":std::format(L"音量 {}%",std::lround(lib_.volume*100));
        break;
    case add: tip=L"添加单曲或按文件夹新建专辑"; break;
    case clearAll: tip=L"清空全部"; break;
    case splitter: tip=L"拖动分栏，双击复位"; break;
    case newGroup: tip=L"新建专辑"; break;
    case mode: tip=modeNames[static_cast<int>(lib_.mode)]; break;
    case previous: tip=L"上一曲"; break;
    case next: tip=L"下一曲"; break;
    case play: tip=playing()?L"暂停":L"播放"; break;
    case speed: tip=L"播放速度"; break;
    case spectrumToggle: tip=lib_.session.showSpectrum?L"关闭频谱":L"打开频谱"; break;
    case lyricToggle: tip=lib_.session.showLyrics?L"隐藏歌词  L":L"显示歌词  L"; break;
    case visualizer: if (panel_!=Panel::spectrum) tip=L"动态频谱 · 点击设置，滚轮调节分段"; break;
    case details: tip=L"查看音频信息"; break;
    case lyricMenu:
        tip=L"歌词选项";
        if (!lyrics_.lines.empty()) tip+=lyrics_.source.empty()?L" · 内嵌歌词":L" · "+lyrics_.source.filename().wstring();
        break;
    case lyric:
        if (lyrics_.lines.empty()) tip=L"选择歌词文件，也可直接拖入";
        else if (lyrics_.timed) tip=L"点击跳转 · 滚轮浏览 · Ctrl + 滚轮校时";
        else tip=L"滚轮浏览歌词";
        break;
    case about: tip=L"关于 MyMusic"; break;
    case equalizer: tip=std::format(L"均衡器 · {} 段",lib_.gains.size()); break;
    case eqCount: tip=L"点击选择段数，滚轮逐段调节"; break;
    case eqUser:
        if (hover_.index>=0 && hover_.index<static_cast<int>(lib_.userPresets.size()))
            tip=std::format(L"{} · {} 段",lib_.userPresets[hover_.index].name,lib_.userPresets[hover_.index].gains.size());
        break;
    case eqSave: tip=L"保存  Ctrl + S"; break;
    case eqSaveAs: tip=L"另存为  Ctrl + Shift + S"; break;
    case eqRename: tip=L"重命名  F2"; break;
    case eqDelete: tip=L"删除预设  Delete"; break;
    case theme: tip=L"颜色主题"; break;
    case appearance: tip=palette().dark()?L"切换至浅色主题":L"切换至深色主题"; break;
    case pin: tip=pinned_?L"取消置顶":L"窗口置顶"; break;
    case playlist: tip=playlistHidden()?L"展开播放列表  Ctrl + L":L"收起播放列表  Ctrl + L"; break;
    case mini: tip=mini_?L"恢复主窗口":L"小窗模式"; break;
    case group: tip=L"点击展开或收起，拖动调整专辑顺序"; break;
    case groupMore: tip=L"专辑操作"; break;
    case groupAdd: tip=L"添加到此专辑"; break;
    case groupRefresh:
        if (hover_.index>=0 && hover_.index<static_cast<int>(rows_.size())) {
            auto group=lib_.find(rows_[hover_.index].group);
            if (group && !group->folders.empty())
                tip=std::format(L"刷新 {} 个文件夹及单曲",group->folders.size());
            else tip=L"刷新专辑";
        }
        break;
    case groupPlay: tip=L"播放 / 暂停专辑"; break;
    case remove: tip=L"从列表移除"; break;
    case seek: if (duration()>0) tip=timeLabel(seekTarget(cursor_.x)); break;
    case row:
        if (hover_.index>=0 && hover_.index<static_cast<int>(rows_.size())) {
            auto entry=rows_[hover_.index];
            if (auto list=lib_.find(entry.group);list && list->valid(entry.track))
                tip=list->items[entry.track].path.filename().native();
        }
        break;
    default: break;
    }
    if (tip.empty()) return;
    float w=std::min(ui_.width-24,24.f+static_cast<float>(tip.size())*12.f);
    float x=std::clamp(cursor_.x,w/2+10,ui_.width-w/2-10);
    float y=cursor_.y>60?cursor_.y-36:cursor_.y+36;
    if (c==lyric || c==lyricMenu) y=ui_[lyric].top-20;
    Rect r=box(x,y,w,28);
    g_.fill(r,palette().ink,7,.96f);
    g_.text(tip,{r.left+7,r.top,r.right-7,r.bottom},12,palette().paper,400,center);
}

void App::drawTick(bool progress,bool visualizer) {
    const auto& t=palette();
    auto background=[&](Rect area) {
        g_.clip(area);
        g_.gradient({0,0,ui_.split,ui_.height},t.top,t.bottom);
    };
    if (visualizer) {
        background(ui_[Control::visualizer]);
        drawSpectrum();
        g_.unclip();
    }
    if (!progress) return;
    if (lyricsChanged() && ui_[Control::lyric].width()>0) {
        background(ui_[Control::lyric]);
        drawLyrics();
        g_.unclip();
    }
    background(progressBounds());
    drawProgress();
    g_.unclip();
    if (!ui_.hasList() || !playing()) return;
    const auto* group=lib_.active();
    if (!group || group->current<0) return;
    // The active row may have been collapsed or scrolled out of view.
    for (int i=static_cast<int>(scroll_/ui_.rowHeight);i<static_cast<int>(rows_.size());++i) {
        const auto r=ui_.row(i,scroll_);
        if (r.top>=ui_.list.bottom) break;
        if (rows_[i]!=Row{group->id,group->current}) continue;
        g_.clip(ui_.list);
        g_.fill(box(r.left+34,r.cy(),20,22),t.light);
        drawPlayingMark(r);
        g_.unclip();
        break;
    }
}

void App::draw(const RECT& dirty) {
    // Retained contents are valid for isolated timer repaints. A changed
    // render target, resize, overlay or other invalidation needs a full draw.
    const auto graph=pixelBounds(ui_[Control::visualizer]);
    const auto progress=pixelBounds(progressBounds());
    RECT combined{};
    UnionRect(&combined,&graph,&progress);
    const bool both=lib_.session.showSpectrum && EqualRect(&dirty,&combined);
    const bool tick=both || EqualRect(&dirty,&progress);
    const bool spectrum=both || (lib_.session.showSpectrum && EqualRect(&dirty,&graph));
    bool partial=(tick || spectrum) &&
                 panel_==Panel::none && !showTip_ && notice_.empty() && adding_.empty() &&
                 !drag_.active() && pressed_.control==Control::none && focus_.control==Control::none;
    if (!g_.begin(window_,scale_,partial)) return;
    if (partial) drawTick(tick,spectrum);
    else compose();
    g_.end();
}

void App::compose() {
    auto& t=palette();
    drawPlayer();
    if (ui_.hasList()) {
        drawList();
        bool drag=hover_.control==Control::splitter || pressed_.control==Control::splitter;
        g_.fill(box(ui_.split,ui_.height/2,drag?4.f:3.f,drag?64.f:40.f),drag?t.accent:t.rail,2);
    }
    auto toggle=ui_[Control::playlist];
    if (toggle.width()>0) {
        const bool hot=hover_.control==Control::playlist || pressed_.control==Control::playlist;
        if (hot) g_.fill(toggle,t.light,8);
        g_.icon(playlistHidden()?Icon::showList:Icon::hideList,toggle.cx(),toggle.cy(),19,
                hot || playlistHidden()?t.accent:t.ink);
    }
    for (auto c : {Control::pin,Control::mini,Control::minimize,Control::maximize,Control::close}) {
        auto b=ui_[c];
        if (b.width()<=0) continue;
        bool hot=hover_.control==c, on=c==Control::pin && pinned_;
        if (hot || on) g_.fill(b,c==Control::close?0xDC3650:on?t.light:t.hover,mini_ || c==Control::pin || c==Control::mini ? 7.f:0.f);
        auto symbol=c==Control::minimize?Icon::minimize:c==Control::close?Icon::close:
            c==Control::pin?(pinned_?Icon::unpin:Icon::pin):c==Control::mini?(mini_?Icon::expand:Icon::mini):
            IsZoomed(window_)?Icon::restore:Icon::maximize;
        g_.icon(symbol,b.cx(),b.cy(),c==Control::mini?18.f:16.f,
                hot&&c==Control::close?0xFFFFFF:on?t.accent:t.ink);
    }
    drawFocus();
    drawPanel();
    drawOverlay();
}
