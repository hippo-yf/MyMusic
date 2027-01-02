#include "app.h"
#include "archive.h"
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <cwchar>
#include <climits>

std::wstring gainLabel(int db) {
    return db>0?L"+"+std::to_wstring(db):std::to_wstring(db);
}

std::wstring decimalLabel(double value,int places,bool sign) {
    // Fixed precision only. Leave room even for the largest finite double.
    wchar_t number[336];
    const int n=std::swprintf(number,std::size(number),sign?L"%+.*f":L"%.*f",places,value);
    return n>0?std::wstring(number,n):std::wstring{};
}

std::wstring kiloLabel(unsigned value) {
    auto text=std::to_wstring(value/1000);
    if (value%1000) {
        text+=L'.';
        text+=std::to_wstring(1000+value%1000).substr(1);
        while (text.back()==L'0') text.pop_back();
    }
    return text;
}

static int clockSeconds(double seconds) {
    return static_cast<int>(std::min<double>(INT_MAX,std::round(std::max(0.,seconds)*1000.)/1000.));
}

static std::wstring twoDigits(int value) {
    if (value>99) return std::to_wstring(value);
    return {wchar_t(L'0'+value/10),wchar_t(L'0'+value%10)};
}

std::wstring timeLabel(double seconds,bool hours) {
    // A transfer between sample rates can leave a track one frame shy
    // of a whole second. Round to milliseconds before displaying the clock.
    const auto total=clockSeconds(seconds);
    std::wstring label;
    if (hours || total>=3600) label=std::to_wstring(total/3600)+L":";
    label+=twoDigits(total/60%60);
    label+=L':';
    return label+twoDigits(total%60);
}

namespace {
constexpr auto center = Align::center;
void grip(Graphics& g,float x,float y,Color ink) {
    for (int k=-1;k<=1;++k)
        for (float offset:{-2.2f,2.2f})
            g.circle(x+offset,y+4.5f*k,1.25f,ink,.82f);
}
std::wstring fileType(const Track& track) {
    auto ext = track.path.extension().native();
    if (!ext.empty()) ext.erase(0,1);
    std::transform(ext.begin(),ext.end(),ext.begin(),[](wchar_t c){return std::towupper(c);});
    return ext;
}
}

std::wstring sortLabel(TrackSort order) {
    std::wstring name=sortNames[static_cast<size_t>(order.field)];
    if (order.field!=SortField::random) name+=order.descending?L" · 倒序":L" · 顺序";
    return name;
}

std::wstring rateLabel(double value) {
    if (value <= minRate+.00001) return L"1/3×";
    auto label = decimalLabel(value,2);
    if (label.back() == L'0') label.pop_back();
    return label + L"×";
}

std::wstring formatInfo(const Track& item, InfoLevel level) {
    const auto& data = item.info;
    std::wstring out = fileType(item);
    const bool dsd=data.bits==1 && data.sampleRate && (out==L"DSF" || out==L"DFF");
    if (item.part) out+=L"  ·  CUE "+std::to_wstring(item.trackNumber());
    if (dsd) out+=L"  ·  DSD"+std::to_wstring(data.sampleRate/44100);
    if (dsd && (level==InfoLevel::player || level==InfoLevel::encoding))
        return out+L"  ·  "+decimalLabel(data.sampleRate/1.e6,4)+L" MHz  ·  "+
            std::to_wstring((data.bitrate+500ull)/1000)+L" kbps";
    if (level!=InfoLevel::encoding && !item.part) {
        if (data.bytes >= 1024*1024)
            out += L"  ·  "+decimalLabel(data.bytes/1048576.,2)+L" MB";
        else if (data.bytes)
            out += L"  ·  "+decimalLabel(data.bytes/1024.,1)+L" KB";
    }
    if (level==InfoLevel::compact) return out;
    if (data.bitrate) out += L"  ·  "+std::to_wstring((data.bitrate+500ull)/1000)+L" kbps";
    else if (!item.part && data.bytes && item.duration>0)
        out += L"  ·  ≈"+decimalLabel(data.bytes*.008/item.duration,0)+L" kbps";
    if (data.sampleRate && level!=InfoLevel::row) out += L"  ·  "+kiloLabel(data.sampleRate)+L" kHz";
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
    g_.cover(ui_.art,t.landscape);
    auto item = lib_.current();
    float top=ui_[lyric].width()>0?5.f:9.f;
    g_.text(item ? item->displayName() : L"MyMusic",{102,top,ui_.width-125,top+30},15,t.ink,600);
}

Rect App::progressBounds() const {
    const auto bar=ui_[Control::seek];
    // The mini cover shadow extends seven units below the artwork.
    if (mini_) return {bar.left-8,bar.cy()-10,ui_.width-10,bar.cy()+13};
    const float s=ui_.playerScale;
    return {bar.left-8*s,bar.cy()-9*s,bar.right+8*s,ui_[Control::spectrumToggle].bottom+s};
}

bool App::progressChanged() {
    if (progressSecond_!=clockSeconds(playback_.seconds) || lyricsChanged()) return true;
    const double distance=std::abs(progressPosition_-playback_.seconds)*ui_[Control::seek].width()*scale_;
    // Accumulate against the last painted position, not the last timer tick.
    return duration()>0 && distance>=duration()*.25;
}

void App::drawProgress() {
    using enum Control;
    auto hot=[this](Control c) { return hover_.control==c || pressed_.control==c; };
    const auto& t=palette();
    const auto bar = ui_.playerRect(seek);
    double position = pressed_.control == seek ? seekTarget(cursor_.x) :
                      opening_ ? pendingSeek_ : playback_.seconds;
    progressPosition_=position;
    progressSecond_=clockSeconds(position);
    if (mini_) {
        g_.text(timeLabel(position)+L" / "+timeLabel(duration()),
                {bar.right+7,bar.cy()-13,ui_.width-14,bar.cy()+12},11,t.secondary,500,Align::right);
    } else {
        const auto wave=ui_.playerRect(spectrumToggle),eq=ui_.playerRect(equalizer);
        const float size=bar.width()<160 && duration()>=36000?10.f:
                         bar.width()<184 && duration()>=3600?11.f:12.f;
        g_.text(timeLabel(position),{bar.left,wave.top,wave.left-4,wave.bottom},size,t.secondary,500);
        g_.text(timeLabel(duration()),{eq.right+4,eq.top,bar.right,eq.bottom},size,t.secondary,500,Align::right);
    }
    for (auto id:{spectrumToggle,lyricToggle,equalizer}) {
        const auto area=ui_.playerRect(id);
        const auto toggle=box(area.cx(),area.cy(),area.width()-2,20);
        const bool shown=id==spectrumToggle?lib_.session.showSpectrum:
                         id==lyricToggle?lyricsVisible():panel_==Panel::eq || !lib_.gains.neutral();
        g_.fill(toggle,shown?(hot(id)?t.hot:t.accent):(hot(id)?t.light:t.paper),6);
        if (!shown) g_.outline(toggle.inset(.5f),hot(id)?t.accent:t.rail,6);
        const auto ink=shown?onAccent():hot(id)?t.accent:t.secondary;
        if (id==lyricToggle) g_.text(L"词",toggle,12,ink,600,center);
        else g_.icon(id==equalizer?Icon::equalizer:Icon::wave,toggle.cx(),toggle.cy(),14,ink);
    }
    drawSlider(bar,duration() > 0 ? position/duration() : 0,!mini_,hot(seek));
}

Rect App::playingMarkBounds() {
    if (!ui_.hasList() || !playing()) return {};
    const auto* group=lib_.active();
    if (!group || group->current<0) return {};
    // Search only on-screen rows, even when the playlist has many tracks.
    const auto body=ui_.scrollArea();
    for (int i=ui_.rowAt(body.top,scroll_);i<static_cast<int>(rows_.size());++i) {
        const auto r=ui_.row(i,scroll_);
        if (r.top>=ui_.list.bottom) break;
        if (rows_[i]!=Row{group->id,group->current}) continue;
        auto mark=box(ui_.trackMarkX(),r.cy(),20,22);
        if (mark.bottom>body.top && mark.top<body.bottom) return mark;
        break;
    }
    return {};
}

void App::drawPlayingMark(Rect r) {
    paintedBars_=playingBars_;
    const auto ink=palette().accent;
    for (size_t i=0;i<playingBars_.size();++i) {
        const float level=playingBars_[i];
        const float height=3+17*level*level;
        g_.fill(box(ui_.trackMarkX()+(i-1.5f)*4.4f,r.cy(),2.6f,height),ink,lib_.session.flatSpectrum?0.f:1.3f);
    }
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

void App::drawCover() {
    using enum Control;
    auto hot=[this](Control c) {return hover_.control==c || pressed_.control==c;};
    const auto& t=palette();
    Graphics::ScaleScope zoom(g_,ui_.coverScale);
    const float inv=1.f/ui_.coverScale;
    if (hot(about)) g_.fill(ui_[about].scaled(inv),t.paper,10);
    const auto brand=ui_[about].scaled(inv);
    const bool smallBrand=brand.width()<110;
    const float logo=smallBrand?22.f:26.f;
    g_.logo(box(brand.left+(smallBrand?14:17),brand.cy()-1,logo,logo),t.accent,onAccent());
    g_.text(L"MyMusic",{brand.left+(smallBrand?30:39),brand.top,brand.right,brand.bottom-2},
            smallBrand?14.f:17.f,hot(about)?t.accent:t.ink,700);
    for (auto id : {theme,appearance}) {
        auto r=ui_[id].scaled(inv);
        bool on=hot(id) || (id==theme && (panel_==Panel::colors || panel_==Panel::fonts));
        if (on) g_.fill(r,t.paper,10);
        if (id==theme) drawSwatch({r.cx(),r.cy()},t,on?t.paper:t.top,smallBrand?7.f:8.3f);
        else g_.icon(t.dark()?Icon::moon:Icon::sun,r.cx(),r.cy(),18,on?t.accent:t.secondary);
    }
    g_.cover(ui_.art.scaled(inv),t.landscape);
    if (hot(coverGrip)) {
        const auto area=ui_[coverGrip].scaled(inv);
        const float y=area.cy()+4;
        const bool dragging=pressed_.control==coverGrip;
        g_.fill(box(area.cx(),y,area.width(),1),t.accent,0,dragging?.6f:.32f);
        g_.fill(box(area.cx(),y,dragging?72.f:52.f,dragging?4.f:3.f),t.accent,2);
    }
}

void App::drawPlayer() {
    using enum Control;
    auto hot = [this](Control c) {return hover_.control == c || pressed_.control == c;};
    auto& t = palette();
    g_.gradient({0,0,ui_.split,ui_.height},t.top,t.bottom);
    if (ui_.hasSidebar()) g_.fill({ui_.split-1,0,ui_.split,ui_.height},t.rail,0,.52f);
    if (!mini_) drawCover();
    Graphics::ScaleScope zoom(g_,ui_.playerScale);
    if (mini_) drawMini();
    else {
        const float inv=1.f/ui_.playerScale;
        const auto title=ui_.title.scaled(inv),artist=ui_.artist.scaled(inv);
        const float scale=std::min(1.f,title.height()/32);
        if (auto track = lib_.current()) {
            g_.text(track->nameView(),title,std::round(21*scale),t.ink,600,center);
            const float tagSize=std::max(12.f,std::round(13*scale));
            if (error_ || waitingLevel_ || opening_) {
                const auto status=error_?L"无法播放":waitingLevel_?L"正在分析音量…":L"正在打开…";
                g_.text(status,artist,tagSize,error_?0xDB5664:t.secondary,400,center);
            } else {
                g_.trackTags(artist,track->artist.empty()?L"未知艺术家":track->artist.c_str(),
                             track->hasAlbum()?track->album->c_str():L"未知专辑",tagSize,t.secondary);
            }
            const auto info=ui_.split*inv<280?InfoLevel::row:InfoLevel::player;
            g_.text(formatInfo(*track,info),ui_.playerRect(details),12,hot(details) ? t.accent : t.secondary,500,center);
        } else g_.text(L"等待播放",box(artist.cx(),artist.cy(),ui_.split*inv-36,45),std::round(20*scale),t.ink,600,center);

        constexpr Icon icons[]{Icon::order,Icon::loop,Icon::repeat,Icon::shuffle,Icon::reverse};
        auto m = ui_.playerRect(mode), s = ui_.playerRect(speed);
        if (hot(mode)) g_.fill(m,t.light,10);
        g_.icon(icons[static_cast<int>(lib_.mode)],m.cx(),m.cy(),22,hot(mode) || lib_.mode != Mode::order ? t.accent : t.secondary);
        g_.text(rateLabel(lib_.rate),s,s.width()<50?13.f:14.f,
                hot(speed) || panel_==Panel::rate || lib_.rate != 1 ? t.accent : t.secondary,600,center);
    }
    if (!ui_.sideLyrics) drawLyrics();
    if (lib_.session.showSpectrum) drawSpectrum();
    drawProgress();
    auto button=ui_.playerRect(sound);
    bool active=hot(sound) || panel_==Panel::volume;
    if (active) g_.fill(button,t.light,10);
    auto colorV=active || lib_.match.enabled?t.accent:t.secondary;
    if (showWheelVolume_ && !mini_ && (panel_==Panel::none || floating_.window))
        g_.text(std::to_wstring(std::lround(lib_.volume*100))+L"%",button,12,t.accent,600,center);
    else g_.icon(lib_.volume==0?Icon::muted:Icon::speaker,button.cx(),button.cy(),mini_?20.f:22.f,colorV);
    for (auto id : {previous,next}) {
        auto r = ui_.playerRect(id);
        if (hot(id)) g_.fill(r,t.light,10);
        g_.icon(id == previous ? Icon::previous : Icon::next,r.cx(),r.cy(),mini_ ? 21.f : 26.f,hot(id) ? t.accent : t.ink);
    }
    const auto p = ui_.playerRect(play);
    const float radius = p.width()/2-(pressed_.control == play ? 2 : 0);
    g_.circle(p.cx(),p.cy(),radius,hot(play) ? t.hot : t.accent);
    g_.icon(playing() ? Icon::pause : Icon::play,p.cx(),p.cy(),std::round(p.width()*.49f),onAccent());
}

void App::drawAlbumRow(int i,const Playlist& album) {
    using enum Control;
    const auto& t=palette();
    const auto r=ui_.row(i,scroll_);
    const bool stacked=ui_.stackedHeaders;
    const bool active=album.id==lib_.activeId;
    const bool expanded=filter_.expanded(album) && (!filter_.active() || filter_.counts.contains(album.id)) &&
                        !(drag_.active() && drag_.source.track<0);
    g_.fill(r,t.hover,10);
    const Color albumInk=active?t.accent:t.secondary;
    if (album.id == lib_.targetId) g_.fill({r.left,r.cy()-9,r.left+3,r.cy()+9},t.accent,1.5f);
    const float labelBottom=stacked?r.top+ui_.albumHeight*.5f:r.bottom;
    const float labelY=(r.top+labelBottom)/2;
    g_.icon(expanded ? Icon::down : Icon::chevron,
            r.left+(stacked?16:19),labelY+1,13,albumInk);
    bool compact=r.width()<355;
    const bool busy=refreshing_.contains(album.id) || adding_.contains(album.id);
    if (!compact) {
        if (hover_==Hit{Control::group,i}) grip(g_,r.left+44,r.cy(),t.secondary);
        else g_.icon(Icon::folder,r.left+44,r.cy(),19,albumInk);
    }
    auto playButton=ui_.groupButton(groupPlay,i,scroll_);
    const bool current=i==ui_.playingRow;
    const bool filtered=album.hasFilteredFiles();
    const float right=ui_.countRight();
    const auto match=filter_.counts.find(album.id);
    const int total=current || match==filter_.counts.end()?album.size():match->second;
    const auto digits=std::to_wstring(total);
    const float size=Layout::countSize(total);
    const float width=2+size*.62f*digits.size();
    const Rect countBox{current?ui_.trackNumber.left-2:right-width,r.top,right,labelBottom};
    g_.text(album.name,{r.left+(stacked?30:compact?36:62),r.top,countBox.left-3,labelBottom},
            float(lib_.session.display.size),active?t.accent:t.ink,600);
    if (current) {
        // Shape the fraction as one right-aligned label, with just the link in bold.
        const auto ordinal=std::to_wstring(album.current+1);
        const lyrics::StyleRun link[]{{0,ordinal.size(),{.bold=true}}};
        g_.text(ordinal+L"/"+digits,countBox,size,t.secondary,400,Align::right,false,1,{link});
    } else {
        g_.text(digits,countBox,size,filter_.active()?t.accent:t.secondary,500,Align::right);
    }
    if (filtered) g_.icon(Icon::filter,right+Layout::filterMarkSpace/2,labelY,13,t.accent);
    if (drag_.active() && drag_.target.header==i) {
        const bool same=drag_.source.group==album.id;
        g_.text(same?L"移到专辑开头":L"移入专辑",{playButton.left,playButton.top,r.right-16,playButton.bottom},
                13,t.accent,600,Align::right);
        return;
    }
    const float hoverWidth=std::min(28.f,playButton.width()-2);
    const float hoverHeight=stacked?20.f:30.f;
    auto action=[&](Control control,Icon icon,Color ink) {
        auto button=ui_.groupButton(control,i,scroll_);
        bool hovered=hover_==Hit{control,i};
        if (hovered) g_.fill(box(button.cx(),button.cy(),hoverWidth,hoverHeight),t.light,8);
        g_.icon(icon,button.cx(),button.cy(),18,hovered?t.accent:ink);
    };
    if (album.size()) action(groupPlay,active && playing()?Icon::pause:Icon::play,albumInk);
    action(groupAdd,Icon::add,albumInk);
    const auto sort=ui_.groupButton(groupSort,i,scroll_);
    const bool sortHot=hover_==Hit{groupSort,i};
    const auto ink=sortHot?t.accent:albumInk;
    if (sortHot) g_.fill(box(sort.cx(),sort.cy(),hoverWidth,hoverHeight),t.light,8);
    if (album.sorting.field==SortField::random)
        g_.icon(Icon::shuffle,sort.cx(),sort.cy(),18,ink);
    else {
        g_.icon(sortIcons[static_cast<size_t>(album.sorting.field)],sort.cx()-4,sort.cy(),16,ink);
        g_.icon(album.sorting.descending?Icon::descending:Icon::ascending,sort.cx()+6.5f,sort.cy()+2.5f,11,ink);
    }
    if (album.manualOrder) {
        g_.circle(sort.cx()+10,sort.cy()-9,4,sortHot?t.light:t.hover);
        g_.circle(sort.cx()+10,sort.cy()-9,2.7f,ink);
    }
    action(groupMore,Icon::more,busy?t.accent:albumInk);
}

void App::drawSidebarTabs() {
    using enum Control;
    const auto& t=palette();
    for (const auto tab:{listTab,lyricsTab}) {
        const auto r=ui_[tab];
        const bool on=(tab==lyricsTab)==ui_.sideLyrics;
        const bool hot=hover_.control==tab;
        if (hot && !on) g_.fill(r,t.hover,9);
        g_.text(tab==listTab?L"播放列表":L"歌词",r,16,on?t.ink:hot?t.accent:t.secondary,on?650:500,center);
        if (on) g_.fill(box(r.cx(),r.bottom,22,3),t.accent,1.5f);
    }
    if (sideMenuVisible()) {
        const auto more=ui_[lyricMenu];
        const bool hot=hover_.control==lyricMenu || (panel_==Panel::commands && popup_.action==Action::chooseLyrics);
        if (hot) g_.fill(more.inset(2),t.light,8);
        g_.icon(Icon::more,more.cx(),more.cy(),18,hot?t.accent:t.secondary);
    }
}

void App::finishTrackCover(Row row,const std::shared_ptr<TrackPreview>& entry,CoverResult result) {
    if (!result.key.empty() && (!entry->coverId || result.key!=*entry->coverId)) {
        auto group=lib_.find(row.group);
        if (!group) return;
        auto matches=[&](const Track& t) {
            return t.path==entry->path && FileStamp{t.modified,t.info.bytes}==entry->stamp &&
                   (t.coverId==entry->coverId || t.coverKey()==result.key);
        };
        auto& tracks=group->items;
        auto hit=group->valid(row.track) && matches(tracks[row.track])?tracks.begin()+row.track:
                 std::find_if(tracks.begin(),tracks.end(),matches);
        if (hit==tracks.end()) return;
        if (hit->coverKey()!=result.key) {
            lib_.rememberCover(*hit,std::move(result.key));
            SetTimer(window_,cacheTimer,1800,nullptr);
        }
        entry->coverId=hit->coverId;
        // Several first-time previews can finish with the same content ID.
        // Keep the existing decoded bitmap and drop the redundant request.
        for (const auto& other:previews_) {
            if (other==entry || other->coverId!=entry->coverId) continue;
            if (!other->image && !result.jpeg.empty()) {
                other->image=std::make_shared<Graphics::Thumbnail>();
                other->image->bytes=std::move(result.jpeg);
            }
            std::erase(previews_,entry);
            return;
        }
    }
    if (result.jpeg.empty() || entry->image) return;
    // Loose sidecars have no persistent ID. Share their rendered pixels
    // without making their lifetime depend on an audio file's timestamp.
    for (const auto& other:previews_) if (other->image && other->image->bytes==result.jpeg) {
        entry->image=other->image;
        return;
    }
    entry->image=std::make_shared<Graphics::Thumbnail>();
    entry->image->bytes=std::move(result.jpeg);
}

void App::drawTrackCover(Row row,const Track& track,Rect area) {
    // Only visible rows request previews. Share CUE tracks and repeated
    // covers across albums. Missing pictures also occupy a cache entry.
    const FileStamp stamp{track.modified,track.info.bytes};
    const auto& key=track.coverKey();
    const auto access=track.unavailable?TrackAccess::cacheOnly:track.access;
    auto found=std::find_if(previews_.begin(),previews_.end(),[&](const auto& entry) {
        return entry->coverId==track.coverId && (!key.empty() || (entry->stamp==stamp && entry->path==track.path));
    });
    if (found!=previews_.end()) {
        std::rotate(previews_.begin(),found,found+1);
        const auto& image=previews_.front()->image;
        if (image && g_.drawThumbnail(area,*image)) return;
    } else if (pendingPreviews_<3 && (access!=TrackAccess::cacheOnly || !key.empty())) {
        auto item=std::make_shared<TrackPreview>();
        item->path=track.path;
        item->stamp=stamp;
        item->coverId=track.coverId;
        previews_.push_front(item);
        if (previews_.size()>96) previews_.pop_back();
        ++pendingPreviews_;
        imports_.listCover(track.path,statePath_,key,access,
            [this,row,weak=std::weak_ptr(item)](CoverResult result) {
                --pendingPreviews_;
                if (auto entry=weak.lock()) finishTrackCover(row,entry,std::move(result));
                if (lib_.session.display.cover && ui_.hasList()) refreshList();
            });
    }
    const auto& t=palette();
    g_.fill(area,t.light,5);
    g_.icon(Icon::note,area.cx(),area.cy(),area.width()*.48f,t.accent);
}

void App::drawList() {
    showNameTip_=false;
    const auto& display=lib_.session.display;
    using enum Control;
    const auto& t = palette();
    const auto& list = ui_.list;
    const float y = ui_.headerY;
    const bool tight=ui_[newGroup].width()<36;
    const bool stacked=ui_.stackedRows();
    const bool single=display.singleLine();
    int tracks=filter_.total;
    if (!filter_.active()) {
        tracks=0;
        for (const auto& collection:lib_.groups) tracks+=collection.size();
    }
    const auto field=ui_[searchBox];
    const bool inlineField=field.width()>0 && field.cy()==y;
    const float start=ui_[listTab].cy()==y?ui_[lyricsTab].right+10:list.left;
    const float space=(inlineField?field.left:ui_[search].left)-start-6;
    std::wstring count=std::to_wstring(tracks);
    const float digits=8.f*static_cast<float>(count.size());
    const bool unit=digits+28<=space;
    if (unit) count+=L" 首";
    const float pillWidth=std::min(space,digits+(unit?34:12));
    auto pill=box(start+pillWidth/2,y,pillWidth,26);
    g_.fill(pill,filter_.active()?t.light:t.hover,10);
    g_.text(count,pill,digits>space-4?11.f:13.f,filter_.active()?t.accent:t.ink,600,center);
    if (field.width()>0) {
        g_.fill(field,t.hover,10);
        const bool focused=GetFocus()==searchEdit_;
        g_.outline(field,focused?t.accent:t.rail,10,focused?1.5f:1.f);
        const auto clear=ui_[searchClear];
        if (!IsWindowVisible(searchEdit_)) {
            g_.text(filter_.active()?filter_.query:L"搜索歌曲或专辑",
                    {field.left+10,field.top,clear.left,field.bottom},14,filter_.active()?t.ink:t.secondary);
        }
        if (filter_.active()) {
            const bool hot=hover_.control==searchClear;
            if (hot) g_.circle(clear.cx(),clear.cy(),11,t.light);
            g_.icon(Icon::close,clear.cx(),clear.cy(),16,hot?t.accent:t.secondary);
        }
    }
    const bool empty=emptyResults();
    auto listButton=[&](Control id,Icon icon,float size,Color background,Color ink,float opacity=1.f) {
        const auto rect=ui_[id];
        const bool down=pressed_.control==id && hover_.control==id;
        g_.fill(down?rect.inset(1):rect,background,11,opacity);
        g_.icon(icon,rect.cx(),rect.cy(),down?size-2:size,ink);
    };
    const bool findHot=searchEdit_ || hover_.control==search;
    listButton(search,Icon::search,tight?18.f:21.f,findHot?t.light:t.hover,findHot?t.accent:t.ink);
    listButton(add,Icon::add,tight?20.f:23.f,hover_.control==add?t.hot:t.accent,onAccent());
    const bool createHot=hover_.control==newGroup;
    listButton(newGroup,Icon::folderPlus,tight?19.f:22.f,createHot?t.accent:t.light,createHot?onAccent():t.accent);
    if (empty) listButton(clearAll,Icon::trash,tight?19.f:22.f,t.hover,t.rail);
    else {
        const Color danger=t.dark()?0xFF92A1:0xBC4054;
        listButton(clearAll,Icon::trash,tight?19.f:22.f,danger,danger,hover_.control==clearAll?.22f:.11f);
    }
    const auto body=ui_.scrollArea();
    if (ui_.frozenRow>=0) {
        if (const auto album=currentAlbumRow()) drawAlbumRow(ui_.frozenRow,*album);
    }
    if (empty && filter_.active()) {
        g_.icon(Icon::search,list.cx(),body.cy()-31,31,t.secondary);
        g_.text(L"没有匹配的歌曲",box(list.cx(),body.cy()+6,list.width(),26),16,t.ink,600,center);
        g_.text(L"试试其他关键词",box(list.cx(),body.cy()+33,list.width(),24),13,t.secondary,400,center);
        return;
    }
    if (empty) {
        g_.emptyArt(list.cx(),ui_.emptyY-18,t.accent,t.light);
        g_.text(!adding_.empty() ? L"正在查找音频…" : L"拖入音乐、文件夹或压缩包",
                box(list.cx(),ui_.emptyY+58,list.width(),32),16,t.secondary,500,center);
        return;
    }
    g_.clip(body);
    std::filesystem::path lastArchive;
    for (int i=ui_.rowAt(body.top,scroll_);i<static_cast<int>(rows_.size());++i) {
        auto r=ui_.row(i,scroll_);
        if (r.top>=list.bottom) break;
        const auto entry = rows_[i];
        const auto group = lib_.find(entry.group);
        if (!group) continue;
        const bool over = hover_.index == i && hover_.control >= row && hover_.control <= groupAdd;
        const bool active = group->id == lib_.activeId;
        if (entry.track<0) {
            drawAlbumRow(i,*group);
            continue;
        }
        const auto& track = group->items[entry.track];
        const bool selected = active && entry.track == group->current;
        // The idle worker fills visible archive rows first, one at a time.
        if (!track.requested && group->needsDetails(track,display.album) &&
            (selected || !archives::inside(track.path,&lastArchive)))
            requestDetails(entry.group,entry.track,display.album);
        // The 20 x 22 playing indicator repaints a solid rectangle starting
        // eight pixels from the left edge in a narrow pane. Keep it inside the fill.
        if (selected || over) g_.fill(r,selected ? t.light : t.hover,stacked && r.height()<26?8.f:10.f);
        const bool dragging=hover_==Hit{Control::row,i};
        if (dragging && !stacked) grip(g_,r.left+11,r.cy(),t.secondary);
        const float mark=ui_.trackMarkX();
        if (selected && playing()) drawPlayingMark(r);
        else if (selected) g_.icon(Icon::play,mark,r.cy(),17,t.accent);
        else if (stacked && dragging) grip(g_,mark,r.cy(),t.secondary);
        else g_.text(twoDigits(entry.track+1),box(mark,r.cy(),stacked?34.f:46.f,26),
                     stacked?11.f:12.f,t.secondary,500,center);
        float left=r.left+(stacked?36:59);
        if (display.cover) {
            const float side=std::min(stacked?32.f:44.f,r.height()-(single?4:10));
            drawTrackCover(entry,track,box(left+side/2,r.cy(),side,side));
            left+=side+(stacked?6:10);
        }
        const auto name=track.nameView();
        std::wstring line;
        auto append=[&](std::wstring_view value) {
            if (value.empty()) return;
            if (!line.empty()) line+=L"  ·  ";
            line+=value;
        };
        if (track.unavailable && !single) append(L"文件不可用");
        if (filter_.active() && display.fileInfo && track.title!=name) append(track.title);
        if (display.artist) append(track.artist);
        if (display.album && track.hasAlbum()) append(*track.album);
        if (display.fileInfo) append(formatInfo(track,stacked?InfoLevel::compact:InfoLevel::row));
        const float font=float(display.size)-(stacked?1:0);
        const float extra=float(display.size-PlaylistDisplay::defaultSize);
        const float distance=9.f+.6f*extra+.5f*(display.spacing-PlaylistDisplay::defaultSpacing);
        const bool twoLines=!line.empty() || (stacked && !single);
        const float right=r.right-(stacked?(over?35:single?57:9):77);
        const auto title=box((left+right)/2,r.cy()-(twoLines?distance-1:0),right-left,24+extra);
        bool clipped{};
        const bool check=dragging && display.tip==FilenameTip::truncated;
        g_.text(name,title,font,selected?t.accent:t.ink,400,Align::left,false,1,{},check?&clipped:nullptr);
        if (dragging) showNameTip_=display.tip==FilenameTip::always || clipped;
        const float infoRight=r.right-(stacked?(over?35:57):64);
        const float infoY=twoLines?r.cy()+distance+1:r.cy();
        if (!line.empty())
            g_.text(line,box((left+infoRight)/2,infoY,infoRight-left,20+extra),font-2,t.secondary);
        if (over) g_.icon(Icon::close,r.right-(stacked?17:24),r.cy(),17,hover_.control==remove?0xDC3650:t.secondary);
        else {
            const Rect time=stacked?box(r.right-32,infoY,48,20+extra):Rect{r.right-75,r.top,r.right-14,r.bottom};
            if (single && track.unavailable)
                g_.text(stacked?L"不可用":L"文件不可用",time,stacked?11.f:12.f,t.secondary,400,Align::right);
            else
                g_.text(track.duration>0 ? timeLabel(track.duration) : L"--:--",time,stacked?11.f:12.f,
                        selected?t.accent:t.secondary,400,Align::right);
        }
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

void App::drawCheckBox(std::wstring_view label,bool checked,bool hot) {
    const auto& t=palette();
    const auto mark=ui_.checkMark();
    const float x=mark.cx(),y=mark.cy();
    if (checked) {
        g_.fill(mark,hot?t.hot:t.accent,5);
        g_.path({{x-4,y},{x-1,y+3},{x+5,y-4}},onAccent(),1.7f);
    } else g_.outline(mark,hot?t.accent:t.secondary,5,1.3f);
    g_.text(label,ui_.checkText(),Layout::checkFontSize,hot?t.accent:t.ink);
}

void App::drawListSettings() {
    const auto& t=palette();
    const auto& d=lib_.session.display;
    const auto& boxes=ui_.listSettings;
    const auto r=ui_.panel;
    const float left=r.left+20,right=r.right-20;
    auto hot=[&](int i){return hover_==Hit{Control::listSetting,i};};
    g_.text(L"悬停时显示完整文件名",{left,r.top+49,right,r.top+81},14,t.ink,500);
    constexpr std::array tips{L"是",L"否",L"仅在显示不全时"};
    for (int i=0;i<3;++i) {
        const bool on=i==int(d.tip);
        g_.fill(boxes[i],on?t.accent:hot(i)?t.light:t.hover,8);
        g_.text(tips[i],boxes[i],13,on?onAccent():t.ink,500,center);
    }
    constexpr std::array labels{L"显示文件信息",L"显示歌手",L"显示专辑",L"显示单曲封面"};
    for (int i=0;i<4;++i) {
        const auto b=boxes[3+i];
        const bool on=d.*PlaylistDisplay::fields[i];
        if (hot(3+i)) g_.fill(b,t.hover,7);
        g_.text(labels[i],{b.left+2,b.top,b.right-50,b.bottom},14,hot(3+i)?t.accent:t.ink);
        const float x=b.right-20;
        g_.fill(box(x,b.cy(),36,20),on?t.accent:t.rail,10);
        g_.circle(x+(on?8:-8),b.cy(),7,on?onAccent():t.paper);
    }
    const float divider=boxes[6].bottom+8;
    g_.line({left,divider},{right,divider},t.rail,1);
    constexpr std::array dimensions{L"字号",L"行高"};
    for (int i=0;i<2;++i) {
        const int first=7+i*3;
        const float y=boxes[first].cy();
        const auto setting=d.adjustment(i);
        g_.text(dimensions[i],{left+2,y-16,boxes[first].left-4,y+16},14,t.ink);
        if (i==1) {
            const auto mode=!d.height?L"自动":d.height<setting.minimum?L"已适应文字高度":L"手动";
            g_.text(mode,{left+43,y-16,boxes[first].left-4,y+16},12,t.secondary);
        }
        for (int j=0;j<3;++j) {
            const auto b=boxes[first+j];
            const bool disabled=(j==0 && setting.value==setting.minimum) || (j==2 && setting.value==setting.maximum);
            g_.fill(b,hot(first+j) && !disabled?t.light:t.hover,7);
            g_.text(j==1?std::to_wstring(setting.value):j?L"＋":L"−",b,j==1?14.f:16.f,
                    disabled?t.secondary:j==1?t.ink:t.accent,600,center,false,disabled?.45f:1.f);
        }
    }
    if (listSettingFocus_>=0) g_.outline(boxes[listSettingFocus_].inset(-1),t.accent,8,1.5f);
}

void App::drawPanel() {
    if (panel_ == Panel::none) return;
    using enum Control;
    const auto& t = palette();
    const auto r = ui_.panel;
    if (!floating_.window && (panel_==Panel::eq || panel_==Panel::colors || panel_==Panel::fonts || panel_>=Panel::confirm))
        g_.fill({0,0,ui_.width,ui_.height},0x0C1020,0,.28f);
    if (!floating_.window)
        for (int k=1;k<=9;++k) g_.fill(r.inset(-static_cast<float>(k)),0x151434,16.f+k,.014f);
    g_.fill(r,t.paper,15);
    g_.outline(r.inset(.5f),t.rail,15);
    if (movablePanel()) {
        const bool hot=panelTitle(cursor_,hover_) && floating_.cursorInside==bool(floating_.window);
        g_.fill(box(r.cx(),r.top+7,32,3),hot?t.accent:t.rail,1.5f);
    }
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
                    status=decimalLabel(db,0,true)+L" dB";
                else status=decimalLabel(db,1,true)+L" dB";
            }
        }
        g_.text(status,box(x,y+28,64,23),11.5f,on?t.accent:t.secondary,500,center);
        drawVertical(ui_[volume],lib_.volume,hover_.control==volume || pressed_.control==volume,false);
        g_.icon(lib_.volume==0?Icon::muted:Icon::speaker,ui_[mute].cx(),ui_[mute].cy(),18,
                hover_.control==mute?t.accent:t.secondary);
        return;
    }
    const auto title = panel_==Panel::listSettings ? L"播放列表设置" : panel_==Panel::hotkeys ? L"全局快捷键" :
                       panel_ == Panel::eq ? L"均衡器" : panel_ == Panel::rate ? L"播放速度" : L"颜色主题";
    const bool slimKeys=panel_==Panel::hotkeys && r.width()<314;
    if (panel_==Panel::colors || panel_==Panel::fonts) {
        auto tab=[&](Rect b,Control control,std::wstring_view label,bool active) {
            if (hover_.control==control) g_.fill(b,t.hover,7);
            g_.text(label,b,b.width()<70?13.f:16.f,active?t.ink:t.secondary,active?650:500,center);
            if (active) g_.fill(box(b.cx(),b.bottom+1,25,2.5f),t.accent,1.25f);
        };
        tab(ui_.themePage,themePage,L"颜色主题",panel_==Panel::colors);
        tab(ui_.fontPage,fontPage,L"全局字体",panel_==Panel::fonts);
    } else g_.text(title,{r.left+(slimKeys?10:22),r.top+7,r.right-65,r.top+48},slimKeys?15.f:17.f,t.ink,600);
    if (hover_.control == dismiss) g_.fill(ui_.panelClose,t.hover,8);
    g_.icon(Icon::close,ui_.panelClose.cx(),ui_.panelClose.cy(),16,t.secondary);
    if (panel_==Panel::hotkeys) {drawHotkeys();return;}
    if (panel_==Panel::listSettings) {drawListSettings();return;}
    if (panel_==Panel::fonts) {drawFonts();return;}
    auto option = [&](Rect b, Hit id, std::wstring_view label, bool selected) {
        g_.fill(b,selected ? t.accent : hover_ == id ? t.light : t.hover,8);
        g_.text(label,b,13,selected ? onAccent() : t.ink,500,center);
    };
    if (panel_ == Panel::rate) {
        g_.text(rateLabel(lib_.rate),{r.left+94,r.top+7,r.right-48,r.top+48},16,t.accent,600,Align::right);
        const auto bar=ui_.rateBar;
        drawSlider(bar,(lib_.rate-minRate)/(maxRate-minRate),true,hover_.control==rateSlider);
        g_.text(L"1/3×",{bar.left,bar.cy()+8,bar.cx(),bar.cy()+32},12,t.secondary);
        g_.text(L"3.0×",{bar.cx(),bar.cy()+8,bar.right,bar.cy()+32},12,t.secondary,400,Align::right);
        for (int i=0;i<static_cast<int>(speedChoices.size());++i)
            option(ui_.speeds[i],{ratePreset,i},rateLabel(speedChoices[i]),std::abs(lib_.rate-speedChoices[i])<.0001);
        drawCheckBox(Layout::pitchLabel,lib_.keepPitch,hover_.control==keepPitch);
    } else if (panel_ == Panel::eq) {
        drawEqualizer();
    } else {
        auto heading=[&](float y,Icon icon,const wchar_t* title) {
            g_.icon(icon,r.left+30,y,17,t.secondary);
            g_.text(title,{r.left+47,y-14,r.left+114,y+14},13,t.secondary,600);
            g_.fill({r.left+118,y-.5f,r.right-22,y+.5f},t.rail);
        };
        heading(ui_.themeHeadings[0],Icon::sun,L"浅色主题");
        heading(ui_.themeHeadings[1],Icon::moon,L"深色主题");
        for (int i=0;i<static_cast<int>(ui_.colors.size());++i) {
            auto b=ui_.colors[i];
            const auto& choice=themes[i];
            const bool selected=lib_.theme==i, hot=hover_==Hit{color,i};
            const auto background=selected || hot ? choice.light : choice.top;
            const bool slim=b.width()<100;
            const float radius=b.height()<30?7.f:9.f;
            g_.fill(b,background,radius);
            g_.outline(b,selected || hot?choice.accent:choice.rail,radius,selected?1.8f:1.f);
            drawSwatch({b.left+(slim?17:23),b.cy()},choice,background,slim?5.5f:7.5f,selected);
            g_.text(choice.name,{b.left+(slim?32:43),b.top,b.right-(slim?17:20),b.bottom},
                    slim?11.f:12.f,choice.ink,selected?650:500);
            g_.icon(choice.dark()?Icon::moon:Icon::sun,b.right-(slim?10:13),b.cy(),
                    slim?11.f:13.f,choice.secondary);
        }
    }
}

void App::drawHotkeys() {
    const auto& t=palette();
    const Rect r=ui_.panel;
    const bool slim=r.width()<314;
    const auto reset=ui_.shortcutDefaults;
    const bool resetHot=hover_.control==Control::hotkeyDefaults;
    if (resetHot) g_.fill(reset,t.light,7);
    g_.text(slim?L"全部还原":L"全部恢复默认",reset,12,resetHot?t.hot:t.accent,500,center);
    for (int i=0;i<hotkeys::count;++i) {
        const auto& row=ui_.shortcuts[i];
        const auto& b=playbackHotkeys_[i];
        const auto field=row.field;
        const bool conflict=hotkeyIssue_==i || (b.enabled && !hotkeyRegistered_[i]);
        const bool recording=recordingKey_==i;
        const bool active=recording || hover_==Hit{Control::hotkeyField,i};
        const float y=field.cy();
        g_.text(slim && i==hotkeys::play?L"播放/暂停":hotkeys::names[i],
                {r.left+(slim?8:22),field.top,field.left,field.bottom},slim?11.f:13.f,b.enabled?t.ink:t.secondary,500);
        g_.fill(field,active?t.light:t.hover,8);
        if (recording || conflict) g_.outline(field,conflict?t.error():t.accent,8,1.4f);
        const auto mods=recording?hotkeys::modifiers():0u;
        const std::wstring label=recording?(mods?hotkeys::label({0,mods},slim):L"请按组合键"):hotkeys::label(b,slim);
        g_.text(label,field,slim?10.5f:label.size()>21?11.5f:13.f,
                conflict?t.error():active?t.accent:b.enabled?t.ink:t.secondary,500,center);
        const float x=row.toggle.cx(),w=slim?28.f:34.f;
        const bool switchHot=hover_==Hit{Control::hotkeySwitch,i};
        g_.fill(box(x,y,w,18),b.enabled?(switchHot?t.hot:t.accent):(switchHot?t.secondary:t.rail),9);
        g_.circle(x+(b.enabled?1:-1)*(w/2-9),y,6.5f,b.enabled?onAccent():t.paper);
        const bool resetRow=hover_==Hit{Control::hotkeyReset,i};
        if (resetRow) g_.fill(row.reset,t.hover,7);
        g_.icon(Icon::refresh,row.reset.cx(),y,15,resetRow?t.accent:t.secondary);
    }
    const float margin=slim?8.f:20.f;
    g_.fill({r.left+margin,r.bottom-37,r.right-margin,r.bottom-36},t.rail);
    std::wstring_view hint=L"点击组合键修改，右侧开关可单独停用";
    if (!hotkeyError_.empty()) hint=hotkeyError_;
    else if (recordingKey_>=0) hint=slim?L"按 Esc 取消录入":L"按下新组合键即保存，按 Esc 取消";
    else if (retryHotkeys_) hint=slim?L"红色快捷键不可用":L"红色快捷键已被占用，点击可修改";
    const bool error=!hotkeyError_.empty() || (recordingKey_<0 && retryHotkeys_);
    g_.text(hint,{r.left+margin,r.bottom-36,r.right-margin,r.bottom-3},slim?10.5f:12.f,
            error?t.error():t.secondary,400,center);
}

void App::drawFocus() {
    if (focus_.control == Control::none || panel_ != Panel::none) return;
    Rect r = focus_.index >= 0 ? ui_.row(focus_.index,scroll_) : ui_[focus_.control];
    if (focus_.control==Control::speed) {
        const float s=ui_.playerScale;
        g_.fill(box(r.cx(),r.bottom-2*s,30*s,1.5f*s),palette().accent);
        return;
    }
    const bool scrolling=focus_.index>=0 && focus_.index!=ui_.frozenRow;
    if (scrolling) g_.clip(ui_.scrollArea());
    const auto id=focus_.control;
    const bool header=id==Control::about || id==Control::theme || id==Control::appearance ||
                      id==Control::playlist || id==Control::pin || id==Control::mini;
    const float s=r.right>ui_.split?1.f:header?ui_.coverScale:ui_.playerScale;
    if (r.width()>0) g_.outline(r.inset(-2*s),palette().accent,focus_.control==Control::play?r.width()/2+2*s:9*s,1.3f*s);
    if (scrolling) g_.unclip();
}

void App::drawOverlay(bool onFloating) {
    using enum Control;
    if (!onFloating && drag_.active()) {drawDrag();return;}
    if (!onFloating && (!notice_.empty() || (!adding_.empty() && !rows_.empty()))) {
        std::wstring msg=notice_.empty()?L"正在查找音频…":notice_;
        float w=std::min(ui_.hasList()?ui_.list.width():ui_.width-20,40.f+static_cast<float>(msg.size())*13.f);
        Rect r=box(ui_.hasList()?ui_.list.cx():ui_.width/2,ui_.height-37,w,37);
        g_.fill(r,palette().ink,10,.96f);
        g_.text(msg,r.inset(5),13,palette().paper,400,center);
    }
    if (onFloating!=floating_.cursorInside || (!showTip_ && pressed_.control!=seek && pressed_.control!=volume)) return;
    auto c=pressed_.control!=none?pressed_.control:hover_.control;
    std::wstring tip,detail,extra;
    switch (c) {
    case close: tip=L"隐藏到系统托盘";break;
    case sourceAdd: tip=L"添加文件夹、压缩包或单曲";break;
    case sourceEdit: case sourceRemove: case sourceRecursive:
        tip=c==sourceRemove?L"从专辑移除来源，保留磁盘文件":c==sourceRecursive?L"包含子文件夹":L"替换来源";
        if (hover_.index>=0 && hover_.index<int(popup_.sources.size())) {
            const auto& source=popup_.sources[hover_.index];
            detail=source.remoteTitle.empty()?source.path.native():L"Navidrome  ·  "+source.remoteTitle;
            if (c==sourceRemove && !source.remoteTitle.empty()) tip=L"仅从本地专辑中移除";
        }
        break;
    case listTab: tip=L"右键设置播放列表显示"; break;
    case listSetting:
        if (hover_.index==8) tip=L"滚轮调整，点击恢复默认值";
        if (hover_.index==11) tip=L"滚轮调整，点击恢复自动行高";
        break;
    case panelBody:
        if (!onFloating && panelTitle(cursor_,hover_)) tip=L"拖动标题可移到主窗口外";
        break;
    case mute: tip=lib_.volume==0?L"取消静音":L"静音"; break;
    case matchVolume: tip=lib_.match.enabled?L"关闭音量均衡":L"后续曲目匹配当前曲目的平均音量";break;
    case sound:
        if (panel_!=Panel::volume) {
            tip=L"音量 +   "+shortcutTip(hotkeys::volumeUp);
            detail=L"音量 −   "+shortcutTip(hotkeys::volumeDown);
            if (!mini_) {
                extra=std::move(detail);
                detail=std::move(tip);
                tip=L"音量 "+std::to_wstring(std::lround(lib_.volume*100))+L"%";
            }
        }
        break;
    case hotkeyReset: tip=L"恢复本项默认设置"; break;
    case hotkeySwitch:
        if (hover_.index>=0 && hover_.index<hotkeys::count)
            tip=playbackHotkeys_[hover_.index].enabled?L"停用快捷键":L"启用快捷键";
        break;
    case search: tip=searchEdit_?L"关闭搜索  Esc":L"搜索歌曲或专辑  Ctrl + F"; break;
    case searchClear: if (filter_.active()) tip=L"清空搜索"; break;
    case locateTrack:
        if (auto album=lib_.active()) tip=L"定位到「"+album->name+L"」中的当前曲目";
        break;
    case add: tip=L"单曲加入"+defaultAlbumLabel()+L"，文件夹新建专辑"; break;
    case clearAll: tip=L"清空全部"; break;
    case splitter: tip=L"拖动分栏，双击复位"; break;
    case coverGrip: tip=L"拖动调整封面高度，双击恢复自动布局"; break;
    case newGroup: tip=L"新建专辑"; break;
    case mode: tip=modeNames[static_cast<int>(lib_.mode)]; break;
    case previous: tip=L"上一曲  全局 "+shortcutTip(hotkeys::previous); break;
    case next: tip=L"下一曲  全局 "+shortcutTip(hotkeys::next); break;
    case play:
        tip=(playing()?L"暂停  全局 ":L"播放  全局 ")+shortcutTip(hotkeys::play);
        detail=L"右键设置全局快捷键";
        break;
    case speed: tip=L"播放速度 · Shift + 滚轮微调"; break;
    case keepPitch: tip=L"变速时保持原来的音高  P"; break;
    case spectrumToggle: tip=lib_.session.showSpectrum?L"关闭频谱":L"打开频谱"; break;
    case spectrumShape: tip=hover_.index?L"扁平 · 直角频谱":L"圆角频谱"; break;
    case lyricToggle: tip=lyricsVisible()?L"隐藏歌词  L":L"显示歌词  L"; break;
    case lyricSize: case lyricSpacing:
        if (hover_.index==0) tip=c==lyricSize?L"恢复默认字号":L"恢复默认行距";
        break;
    case mistDensity: case mistSpeed:
        if (hover_.index==0) tip=c==mistDensity?L"恢复默认浓度":L"恢复默认扩散速度";
        break;
    case lyricTiming:
        tip=hover_.index<0?L"歌词提前 0.1 秒":hover_.index>0?L"歌词延后 0.1 秒":L"双击偏移量归零";
        if (!hover_.index && lyrics_.timed) detail=L"滚轮向上提前，向下延后";
        break;
    case visualizer: if (panel_!=Panel::spectrum) tip=L"动态频谱 · 点击设置，Shift + 滚轮调节分段"; break;
    case details: tip=L"查看音频信息"; break;
    case lyricMenu:
        tip=L"歌词选项";
        if (!lyrics_.lines.empty()) {
            if (!lyrics_.source.empty()) tip+=L" · "+lyrics_.source.filename().wstring();
            else tip+=navidrome::remote(lyricTrack_)?L" · Navidrome":L" · 内嵌歌词";
        }
        break;
    case lyric:
        if (ui_.sideLyrics) break;
        if (lyrics_.lines.empty()) tip=L"选择歌词文件，也可直接拖入";
        else if (lyrics_.timed) tip=L"点击跳转 · Shift + 滚轮浏览 · Ctrl + 滚轮校时";
        else tip=lyricOverflow_?L"左右移动查看长句 · Shift + 滚轮换行":L"Shift + 滚轮浏览歌词";
        break;
    case about: tip=L"关于 MyMusic"; break;
    case equalizer: tip=L"均衡器 · "+std::to_wstring(lib_.gains.size())+L" 段"; break;
    case eqCount: tip=L"点击选择段数，滚轮逐段调节"; break;
    case eqInterpolation: tip=hover_.index?L"立方样条插值":L"线性插值"; break;
    case eqFilter:
        tip=hover_.index==0?L"IIR 反向拟合，补偿各段之间的影响":
            hover_.index==1?L"最小相位 FIR，按增益曲线设计滤波器":L"原有多段级联，各段增益直接叠加";
        break;
    case eqPoint: tip=L"左右调频率，上下调增益，从上方或下方拖出删除"; break;
    case eqLeft: tip=L"上一个分频点"; break;
    case eqRight: tip=L"下一个分频点"; break;
    case eqInsert: tip=lib_.gains.size()==Bands::maximum?L"最多 12 个频点":L"添加分频点 · "+std::to_wstring(hover_.index)+L" Hz"; break;
    case eqFrequency:
        if (hover_.index>=0 && hover_.index<lib_.gains.size())
            tip=L"编辑分频点 · "+std::to_wstring(lib_.gains.frequency(hover_.index))+L" Hz";
        break;
    case eqUser:
        if (hover_.index>=0 && hover_.index<static_cast<int>(lib_.userPresets.size()))
            tip=lib_.userPresets[hover_.index].name+L" · "+std::to_wstring(lib_.userPresets[hover_.index].gains.size())+L" 段";
        break;
    case eqSave: tip=L"保存  Ctrl + S"; break;
    case eqSaveAs: tip=L"另存为  Ctrl + Shift + S"; break;
    case eqRename: tip=L"重命名  F2"; break;
    case eqDelete: tip=L"删除预设  Delete"; break;
    case theme: tip=L"颜色主题 · 右键设置全局字体"; break;
    case fontDefaults: tip=L"恢复默认字体"; break;
    case fontSearch: tip=L"搜索字体  Ctrl + F"; break;
    case fontClear: tip=L"清除搜索"; break;
    case fontChinese:
    case fontEnglish: {
        const int script=c==fontChinese?UiFonts::chinese:UiFonts::english;
        const auto& matches=fontPanel_.matches[script];
        if (panel_!=Panel::fonts || hover_.index<0 || hover_.index>=int(matches.size())) break;
        const auto& face=fontPanel_.lists[script][matches[hover_.index]];
        tip=face.label;
        if (tip!=face.family) detail=face.family.empty()?UiFonts::defaults[script]:face.family;
        if (detail==tip) detail.clear();
        break;
    }
    case appearance: tip=palette().dark()?L"切换至浅色主题":L"切换至深色主题"; break;
    case pin: tip=pinned_?L"取消置顶":L"窗口置顶"; break;
    case playlist: tip=playlistHidden()?L"展开右栏  Ctrl + L":L"收起右栏  Ctrl + L"; break;
    case mini: tip=mini_?L"恢复主窗口":L"小窗模式"; break;
    case group: tip=L"点击展开或收起，拖动调整专辑顺序"; break;
    case groupMore: tip=L"专辑操作"; break;
    case groupAdd: tip=L"添加到此专辑"; break;
    case groupSort:
        if (hover_.index>=0 && hover_.index<static_cast<int>(rows_.size())) {
            auto group=lib_.find(rows_[hover_.index].group);
            if (group) {
                tip=group->manualOrder?L"手动排序 · 上次为":L"专辑排序 · ";
                tip+=sortLabel(group->sorting);
            }
        }
        break;
    case groupPlay:
        tip=L"播放专辑";
        if (hover_.index>=0 && hover_.index<static_cast<int>(rows_.size())) {
            auto list=lib_.find(rows_[hover_.index].group);
            if (!list || !list->valid(list->current)) break;
            const bool active=list->id==lib_.activeId;
            if (active && playing()) tip=L"暂停专辑";
            else if (list->resumeSeconds || (active && (player_.active() || playback_.seconds>0))) {
                const auto seconds=active?(opening_?pendingSeek_:playback_.seconds):*list->resumeSeconds;
                tip=L"续播第 "+std::to_wstring(list->current+1)+L" 首 · "+timeLabel(seconds);
            }
        }
        break;
    case remove: tip=L"从列表移除"; break;
    case seek: if (duration()>0) tip=timeLabel(seekTarget(cursor_.x)); break;
    case row:
        if (showNameTip_ && hover_.index>=0 && hover_.index<static_cast<int>(rows_.size())) {
            auto entry=rows_[hover_.index];
            if (auto list=lib_.find(entry.group);list && list->valid(entry.track)) {
                const auto& song=list->items[entry.track];
                tip=song.remote()?song.title+song.path.extension().native():song.path.filename().native();
            }
        }
        if (!tip.empty()) {
            const float limit=std::min(640.f,ui_.width-44);
            auto layout=g_.infoLayout(tip,limit,13,false);
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_CHARACTER);
            DWRITE_TEXT_METRICS metrics{};
            layout->GetMetrics(&metrics);
            const float w=std::min(limit,std::ceil(metrics.width)+2)+20;
            const float h=std::min(ui_.height-20,std::ceil(metrics.height)+12);
            const float x=std::clamp(cursor_.x,10+w/2,ui_.width-10-w/2);
            const float y=std::clamp(cursor_.y>h+22?cursor_.y-h-10:cursor_.y+18,10.f,ui_.height-h-10);
            const auto rect=box(x,y+h/2,w,h);
            g_.fill(rect,palette().ink,7,.97f);
            g_.drawInfoLine(layout.Get(),{rect.left+10,y+6,rect.right-10,rect.bottom-6},palette().paper,0,0,0);
        }
        return;
    default: break;
    }
    if (tip.empty()) return;
    const auto bounds=onFloating?ui_.panel:Rect{0,0,ui_.width,ui_.height};
    const auto longest=std::max({tip.size(),detail.size(),extra.size()});
    float w=std::min(bounds.width()-24,24.f+static_cast<float>(longest)*12.f);
    float x=std::clamp(cursor_.x,bounds.left+w/2+10,bounds.right-w/2-10);
    const float h=extra.empty()?(detail.empty()?28.f:45.f):62.f;
    float y=cursor_.y>bounds.cy() || cursor_.y>bounds.top+h+32?cursor_.y-22-h/2:cursor_.y+22+h/2;
    y=std::clamp(y,bounds.top+h/2+4,bounds.bottom-h/2-4);
    if (!ui_.sideLyrics && (c==lyric || c==lyricMenu)) y=ui_[lyric].top-20;
    Rect r=box(x,y,w,h);
    g_.fill(r,palette().ink,7,.96f);
    float line=r.top+14;
    for (const auto* text:{&tip,&detail,&extra}) {
        if (text->empty()) break;
        g_.text(*text,box(x,line,w-14,20),12,palette().paper,400,center);
        line+=17;
    }
}

void App::drawTick(bool progress,bool visualizer,bool lyricFrame) {
    const auto& t=palette();
    auto repaint=[&](Rect area,auto drawContent) {
        g_.clip(area);
        g_.gradient({0,0,ui_.split,ui_.height},t.top,t.bottom);
        Graphics::ScaleScope zoom(g_,ui_.playerScale);
        drawContent();
        g_.unclip();
    };
    if (visualizer && lib_.session.showSpectrum)
        repaint(ui_[Control::visualizer],[&]{drawSpectrum();});
    if (visualizer) {
        auto mark=playingMarkBounds();
        if (mark.width()>0) {
            g_.clip(ui_.scrollArea());
            g_.fill(mark,t.light);
            drawPlayingMark(mark);
            g_.unclip();
        }
    }
    if ((lyricFrame || (progress && lyricsChanged())) && ui_[Control::lyric].width()>0) {
        if (ui_.sideLyrics) drawSideLyrics(lyricFrame?LyricPaint::rows:LyricPaint::word);
        else repaint(ui_[Control::lyric],[&]{drawLyrics();});
    }
    if (!progress) return;
    // Between second boundaries only the slider moves. Keep the elapsed
    // text, duration and three toolbar buttons on the retained surface.
    if (!opening_ && pressed_.control!=Control::seek && progressSecond_==clockSeconds(playback_.seconds)) {
        const auto bar=ui_.playerRect(Control::seek);
        const Rect strip{bar.left-8,bar.cy()-8,bar.right+7,bar.cy()+8};
        repaint(strip.scaled(ui_.playerScale),[&] {
            progressPosition_=playback_.seconds;
            drawSlider(bar,duration()>0?progressPosition_/duration():0,!mini_,hover_.control==Control::seek);
        });
    } else repaint(progressBounds(),[&]{drawProgress();});
}

void App::refreshList() {
    if (!ui_.hasList() || (panel_!=Panel::none && !floating_.window) || showTip_) {
        refreshSurface(false);
        return;
    }
    const auto area=pixelBounds(listBounds());
    InvalidateRect(window_,&area,FALSE);
}

bool App::canDrawPartial(bool listOnly,bool mistOnly) const {
    if (!notice_.empty() || !adding_.empty()) return false;
    const bool idle=!drag_.active() && pressed_.control==Control::none;
    const bool clear=panel_==Panel::none || floating_.window;
    // A pane frame also paints any focus outline, tooltip and menu overlap.
    if (mistOnly) return idle && (clear || (panel_==Panel::commands && popup_.action==Action::chooseLyrics));
    const bool hiddenTip=hover_.control==Control::row && !showNameTip_;
    return clear && (!showTip_ || hiddenTip || floating_.cursorInside) && (listOnly || (idle && focus_.control==Control::none));
}

void App::draw(const RECT& dirty) {
    // Retained contents are valid for isolated list and timer repaints. A changed
    // render target, resize, overlay or other invalidation needs a full draw.
    const auto graph=pixelBounds(lib_.session.showSpectrum?ui_[Control::visualizer]:playingMarkBounds());
    const auto progress=pixelBounds(progressBounds());
    RECT combined{};
    UnionRect(&combined,&graph,&progress);
    const bool both=!IsRectEmpty(&graph) && EqualRect(&dirty,&combined);
    const bool tick=both || EqualRect(&dirty,&progress);
    const bool spectrum=both || (!IsRectEmpty(&graph) && EqualRect(&dirty,&graph));
    const auto list=pixelBounds(listBounds());
    const bool listOnly=ui_.hasList() && EqualRect(&dirty,&list);
    const auto lyrics=pixelBounds(ui_[Control::lyric]);
    const bool lyricsOnly=!IsRectEmpty(&lyrics) && EqualRect(&dirty,&lyrics);
    const auto header=pixelBounds(ui_.lyricHeader());
    const bool headerOnly=ui_.sideLyrics && EqualRect(&dirty,&header);
    const auto pane=mistBounds();
    const bool mistOnly=ui_.sideLyrics && EqualRect(&dirty,&pane) &&
                        (lyrics_.lines.empty() || size_t(lyricPage_.center)<lyrics_.lines.size());
    bool partial=(listOnly || tick || spectrum || lyricsOnly || headerOnly || mistOnly) && canDrawPartial(listOnly,mistOnly);
    if (!g_.begin(window_,scale_,partial)) return;
    if (partial && mistOnly) compose(false,true);
    else if (partial && headerOnly) {
        g_.clip(ui_.lyricHeader());
        drawLyricBackground();
        drawTopControls();
        g_.unclip();
    } else if (partial && !listOnly) drawTick(tick,spectrum,lyricsOnly);
    else compose(partial);
    g_.end();
}

void App::compose(bool listOnly,bool mistOnly) {
    auto& t=palette();
    if (listOnly) g_.clip(listBounds());
    else if (mistOnly) g_.clip({ui_.split,0,ui_.width,ui_.height});
    else drawPlayer();
    if (ui_.hasSidebar()) {
        if (ui_.sideLyrics) {
            // The rows paint their own background with the same clip as a
            // partial lyric update. Only paint the four margins here.
            if (lyrics_.lines.empty()) drawLyricBackground();
            else {
                const auto r=ui_[Control::lyric];
                auto margin=[&](Rect clip) {
                    g_.clip(clip);
                    drawLyricBackground();
                    g_.unclip();
                };
                margin({ui_.split,0,ui_.width,r.top});
                margin({ui_.split,r.bottom,ui_.width,ui_.height});
                margin({ui_.split,r.top,r.left,r.bottom});
                margin({r.right,r.top,ui_.width,r.bottom});
            }
            drawSideLyrics(mistOnly?LyricPaint::mist:LyricPaint::rows);
        } else {
            g_.fill({ui_.split,0,ui_.width,ui_.height},t.paper);
            drawList();
        }
        bool drag=hover_.control==Control::splitter || pressed_.control==Control::splitter;
        g_.fill(box(ui_.split,ui_.height/2,drag?4.f:3.f,drag?64.f:40.f),drag?t.accent:t.rail,2);
    }
    drawTopControls();
    drawFocus();
    if (!floating_.window) drawPanel();
    drawOverlay();
    if (listOnly || mistOnly) g_.unclip();
}

void App::drawTopControls() {
    const float opacity=lyricHeaderOpacity();
    if (opacity<=0) return;
    if (ui_.hasSidebar()) drawSidebarTabs();
    const auto& t=palette();
    const float actionScale=playlistHidden()?ui_.coverScale:1.f;
    auto toggle=ui_[Control::playlist];
    if (toggle.width()>0) {
        const bool hot=hover_.control==Control::playlist || pressed_.control==Control::playlist;
        if (hot) g_.fill(toggle,t.light,8*actionScale);
        g_.icon(playlistHidden()?Icon::showList:Icon::hideList,toggle.cx(),toggle.cy(),19*actionScale,
                hot || playlistHidden()?t.accent:t.ink);
    }
    for (auto c : {Control::pin,Control::mini,Control::minimize,Control::maximize,Control::close}) {
        auto b=ui_[c];
        if (b.width()<=0) continue;
        bool hot=hover_.control==c, on=c==Control::pin && pinned_;
        const bool action=c==Control::pin || c==Control::mini;
        if (hot || on) g_.fill(b,c==Control::close?0xDC3650:on?t.light:t.hover,mini_ || action?7*actionScale:0.f);
        auto symbol=c==Control::minimize?Icon::minimize:c==Control::close?Icon::close:
            c==Control::pin?(pinned_?Icon::unpin:Icon::pin):c==Control::mini?(mini_?Icon::expand:Icon::mini):
            IsZoomed(window_)?Icon::restore:Icon::maximize;
        g_.icon(symbol,b.cx(),b.cy(),(c==Control::mini?18.f:16.f)*(action?actionScale:1.f),
                hot&&c==Control::close?0xFFFFFF:on?t.accent:t.ink);
    }
    if (opacity<1) {
        g_.clip(ui_.lyricHeader());
        drawLyricBackground(1-opacity);
        g_.unclip();
    }
}
