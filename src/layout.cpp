#include "app.h"
#include <algorithm>
#include <cmath>

Rect Layout::row(int index, float offset) const {
    float y = list.top + index * rowHeight - offset;
    return {list.left, y, list.right, y + rowHeight - 2};
}

Rect Layout::groupButton(Control control,int index,float offset) const {
    const auto r=row(index,offset);
    const float step=r.width()<355?31.f:36.f;
    const int slot=control==Control::groupMore?0:control==Control::groupRefresh?1:
                   control==Control::groupAdd?2:3;
    return box(r.right-24-slot*step,r.cy(),step,38);
}

Rect Layout::spectrumPlot(int bands,bool compact) const {
    const auto area=(*this)[Control::visualizer];
    if (area.width()<=0) return {};
    float span=std::min(area.width()-12,29.f*bands);
    if (compact) {
        // Grow the plot faster at low band counts, then pack the columns
        // more tightly. The full gap stays clickable even at four bands.
        const float fraction=float(bands-spectrum::minimum)/(spectrum::maximum-spectrum::minimum);
        span=std::min(area.width()-8,std::lerp(64.f,128.f,std::sqrt(fraction)));
    }
    return box(area.cx(),area.cy(),span,area.height()-8);
}

void Layout::arrange(float w, float h, int count, bool compact, Panel open, const Session& session,
                     int eqBands,int presetCount,int lyricRows) {
    using enum Control;
    width = w;
    height = h;
    bounds = {};
    list = {};
    panel = {};
    auto& b = *this;
    auto volumePopup=[&](float cx,float cy,float height) {
        panel=box(cx-34,cy,114,height);
        b[volume]=box(cx,cy-(compact?12.f:0.f),34,height-(compact?50.f:74.f));
        b[mute]=box(cx,panel.bottom-20,32,30);
        b[matchVolume]=box(panel.left+34,cy,66,compact?76.f:84.f);
    };
    auto spectrumPopup=[&](float cx,float cy,float width,float height) {
        panel=box(cx,cy,width,height);
        panelClose=box(panel.right-(compact?18.f:23.f),panel.top+(compact?21.f:19.f),28,28);
        const int columns=compact?6:3;
        const float margin=compact?8.f:13.f;
        const float card=(width-2*margin-(compact?28.f:0.f))/columns;
        for (int i=0;i<static_cast<int>(spectrumStyles.size());++i) {
            auto x=panel.left+margin+(i%columns+.5f)*card;
            auto y=panel.top+(compact?28.f:58.f)+(i/columns)*46;
            spectrumStyles[i]=box(x,y,card-(compact?4.f:6.f),compact?40.f:42.f);
        }
        if (compact) {
            spectrumBar={panel.left+49,panel.top+55,panel.cx()-36,panel.top+75};
            spectrumHeightBar={panel.cx()+48,panel.top+55,panel.right-36,panel.top+75};
        } else {
            spectrumBar={panel.left+56,panel.top+131,panel.right-48,panel.top+149};
            spectrumHeightBar={panel.left+56,panel.top+157,panel.right-48,panel.top+175};
        }
        float step=(width-2*margin)/static_cast<float>(spectrumChoices.size());
        for (int i=0;i<static_cast<int>(spectrumChoices.size());++i)
            spectrumChoices[i]=box(panel.left+margin+(i+.5f)*step,panel.bottom-(compact?21.f:23.f),step-6,compact?25.f:27.f);
    };
    if (compact) {
        split = w;
        const bool hasLine=lyricRows==3;
        const float buttons=hasLine?58.f:69.f;
        art = hasLine?box(46,39,60,60):box(49,54,72,72);
        b[pin] = box(w-109,19,28,30);
        b[mini] = box(w-79,19,29,30);
        b[minimize] = box(w-49,19,29,30);
        b[close] = box(w-19,19,29,30);
        b[previous] = box(119,buttons,34,32);
        b[play] = box(164,buttons,38,38);
        b[next] = box(209,buttons,34,32);
        b[sound]=box(w-26,buttons,34,34);
        constexpr float bar=115.f;
        b[spectrumToggle]=box(25,bar,34,24);
        b[lyricToggle]=box(65,bar,34,24);
        if (hasLine) b[lyric]={14,82,w-14,102};
        if (session.showSpectrum) {
            const float half=(session.miniSpectrumHeight+8)*.5f;
            b[visualizer]={b[next].right+4,buttons-half,b[sound].left-4,buttons+half};
        }
        if (open==Panel::spectrum) spectrumPopup(w/2,h/2,w-16,116);
        if (open==Panel::volume) volumePopup(w-77,h/2,h-16);
        b[seek] = {b[lyricToggle].right+12,bar-12,w-116,bar+12};
        return;
    }
    const bool solo=session.playlistHidden();
    constexpr float minimum=minPlayerWidth;
    split = solo?w:std::clamp(std::round(w*session.split),minimum,std::max(minimum,w-340));
    if (!solo) b[splitter]={split-6,5,split+6,h-5};
    const float x = split/2;
    // The spectrum grows equally above and below its center. The cover
    // gives up half of the added height, the rows above Play the other half.
    const float maxCover=split-56;
    const float lyricHeight=std::clamp(h-452.f,60.f,74.f);
    const float space=lyricRows==3?lyricHeight:lyricRows==1?28.f:0.f;
    const float footer=h-203;
    const float toolbar=solo?87.f:54.f;
    // Center the controls between the two layouts. Only the cover should
    // move when lyrics arrive or the user clicks the switch a second time.
    const float baseline=footer-std::max(0.f,footer-toolbar-maxCover-lyricHeight/2-12)*.5f;
    const auto range=spectrum::mainHeight;
    const float shift=session.showSpectrum?(session.spectrumHeight-range.initial)*.5f:0.f;
    const float scale=(164-shift)/164;
    artY=baseline+shift;
    const float gap=space+(session.showSpectrum?session.spectrumHeight+20.f:12.f);
    const float limit=session.showSpectrum?maxCover-(session.spectrumHeight-range.low)*.5f:maxCover;
    const float edge=std::clamp(artY-gap-toolbar,72.f,limit);
    art=box(x,artY-gap-edge/2,edge,edge);
    if (lyricRows) {
        const float y=art.bottom+8+space/2;
        b[lyric]=box(x,y,std::min(split-72,540.f),space);
        b[lyricMenu]=box(b[lyric].right+14,y,26,26);
    }
    headerY = 76;
    emptyY = h/2-26;
    if (!solo) list = {split+18,109,w-18,h-12};
    const float actionsY=solo?61.f:21.f;
    const float miniX=solo?w-31:w-162;
    b[playlist]=box(miniX-76,actionsY,36,34);
    b[pin]=box(miniX-38,actionsY,36,34);
    b[mini]=box(miniX,actionsY,36,34);
    b[minimize] = {w-134,0,w-90,40};
    b[maximize] = {w-90,0,w-46,40};
    b[close] = {w-46,0,w,40};
    b[about]=solo?Rect{14,5,132,41}:Rect{20,10,136,50};
    const float paletteX=solo?36.f:split-125;
    const float paletteY=solo?actionsY:30.f;
    b[theme]=box(paletteX,paletteY,48,36);
    b[appearance]=box(paletteX+(solo?43:46),paletteY,34,36);
    b[equalizer]=box(paletteX+(solo?81:88),paletteY,36,36);
    const float dx=std::clamp(x-36,115.f,230.f);
    title=box(x,artY+16*scale,split-46,32*scale);
    artist=box(x,artY+41*scale,split-52,22*scale);
    b[details]=box(x,artY+63*scale,split-32,20*scale);
    const float seekY=artY+90*scale;
    b[speed]=box(x+dx-26,seekY,56,28);
    b[seek]={x-dx,seekY-12,b[speed].left-14,seekY+12};
    // Leave room on both sides for elapsed time and duration, including hours.
    const float buttonWidth=std::clamp(b[seek].width()/2-56,26.f,36.f);
    const float offset=buttonWidth/2+3;
    b[spectrumToggle]=box(b[seek].cx()-offset,seekY+24,buttonWidth,24);
    b[lyricToggle]=box(b[seek].cx()+offset,seekY+24,buttonWidth,24);
    if (session.showSpectrum) {
        const float half=std::clamp(art.width()+shift,212.f,292.f)/2;
        b[visualizer]={x-half,art.bottom+space+8,x+half,artY-4};
    }
    const float controlsY=baseline+164;
    const float diameter=std::round(std::min(58.f,58*scale));
    b[mode]=box(x-dx+12,controlsY,42,40);
    b[previous]=box(x-dx*.48f,controlsY,42,42);
    b[play]=box(x,controlsY,diameter,diameter);
    b[next]=box(x+dx*.48f,controlsY,42,42);
    b[sound]=box(x+dx-12,controlsY,42,40);
    if (!solo) {
        if (count==0) {
            b[add]=box(list.cx(),emptyY+118,54,48);
            b[newGroup]=box(w-45,headerY,34,34);
        } else {
            b[newGroup]=box(w-84,headerY,35,35);
            b[add]=box(w-128,headerY,36,35);
            b[clearAll]=box(w-40,headerY,35,35);
            if (count*rowHeight>list.height()) b[scrollbar]={w-15,list.top,w-3,list.bottom};
        }
    }
    if (open==Panel::none || open>=Panel::commands) return;
    if (open==Panel::spectrum) {
        // Leave the entire graph visible and the slider stationary even
        // while the height changes. Short windows have room to the right.
        const float bottom=baseline-(range.high+range.initial)*.5f-20;
        if (solo || bottom>=271) spectrumPopup(x,std::max(117.f,bottom-109),std::min(318.f,split-24),218);
        else spectrumPopup(split+169,h/2,318,218);
        return;
    }
    if (open==Panel::volume) {
        const float cx=b[sound].cx(), cy=b[sound].top-105;
        volumePopup(cx,cy,190);
        return;
    }
    const float available=w-(w<400?16:44);
    const bool twoColumns=available<566;
    float ph=open==Panel::eq?450.f:open==Panel::rate?262.f:twoColumns?404.f:366.f;
    float py=open==Panel::rate?b[speed].top-ph-10:54;
    panel=box(x,py+ph/2,std::min(split-26,370.f),ph);
    if (open==Panel::eq || open==Panel::colors) {
        eqBands=std::clamp(eqBands,Bands::minimum,Bands::maximum);
        const float desired=open==Panel::eq?236.f+38.f*eqBands:686.f;
        panel=box(w/2,h/2,std::min(available,desired),ph);
        py=panel.top;
    }
    panelClose=box(panel.right-26,py+26,32,32);
    const float column = (panel.width()-32)/3;
    auto card = [&](int i, float y) {
        return box(panel.left+16+column*(.5f+i%3),y+39.f*(i/3),column-7,32);
    };
    if (open == Panel::rate) {
        rateBar = box(x,py+81,panel.width()-52,28);
        for (int i=0;i<static_cast<int>(speeds.size());++i) speeds[i] = card(i,py+148);
    } else if (open == Panel::eq) {
        // Keep the entire selector stationary as the panel changes width.
        const float selectorStep=std::min(28.f,(panel.width()-64)/eqCounts.size());
        for (int i=0;i<static_cast<int>(eqCounts.size());++i)
            eqCounts[i]=box(panel.cx()+18+selectorStep*(i-4.5f),py+68,selectorStep,30);
        const bool wrap=panel.width()<450;
        sliders.resize(eqBands);
        const float step=std::min(77.f,(panel.width()-68)/eqBands);
        const float bottom=py+(wrap?219:254);
        for (int i=0;i<eqBands;++i)
            sliders[i]=box(panel.cx()+8+step*(i+.5f-eqBands*.5f),(py+119+bottom)/2,
                           step-(step<34?1:5),bottom-py-119);
        const int columns=wrap?4:static_cast<int>(eqChoices.size());
        const float pw=(panel.width()-34)/columns;
        for (int i=0;i<static_cast<int>(eqChoices.size());++i)
            eqChoices[i]=box(panel.left+17+pw*(i%columns+.5f),py+311-(wrap && i<4?36:0),pw-6,31);
        const float right=panel.right-20, actionY=py+366;
        eqSaveBtn=box(right-28,actionY,56,32);
        eqSaveAsBtn=box(right-97,actionY,68,32);
        eqDeleteBtn=box(right-160,actionY,44,32);
        eqRenameBtn=box(right-214,actionY,58,32);
        const float tagY=py+414;
        float tagRoom=panel.width()-40;
        auto capacity=[&]{return std::clamp(static_cast<int>(tagRoom/80),2,static_cast<int>(eqTags.size()));};
        if (presetCount>capacity()) tagRoom-=94;
        eqPageSize=capacity();
        const int slots=std::clamp(presetCount,1,eqPageSize);
        const float stepTag=std::min(146.f,tagRoom/slots);
        for (int i=0;i<slots;++i)
            eqTags[i]=box(panel.left+20+stepTag*(i+.5f)-3,tagY,stepTag-6,32);
        eqPrevBtn=box(right-76,tagY,28,30);
        eqNextBtn=box(right-14,tagY,28,30);
    } else {
        const float col=twoColumns?(panel.width()-24)/2:(panel.width()-32)/4;
        int light=0,dark=0;
        for (int i=0;i<static_cast<int>(colors.size());++i) {
            const bool night=themes[i].dark();
            int index=night?dark++:light++;
            if (twoColumns)
                colors[i]=box(panel.left+12+col*(.5f+index%2),py+(night?316:96)+index/2*46.f,col-6,40);
            else
                colors[i]=box(panel.left+16+col*(.5f+index%4),py+(night?310:122)+index/4*70.f,col-10,58);
        }
    }
}

void App::layout() {
    RECT r{};
    GetClientRect(window_, &r);
    if (r.right <= 0 || r.bottom <= 0) return;
    const int previousSize=ui_.eqPageSize;
    ui_.arrange(r.right/scale_, r.bottom/scale_, static_cast<int>(rows_.size()), mini_, panel_,lib_.session,
                lib_.gains.size(),static_cast<int>(lib_.userPresets.size()),lyricRows());
    if (panel_==Panel::eq && previousSize!=ui_.eqPageSize) {
        const int first=lib_.currentPreset()?lib_.selectedPreset:eqPage_*previousSize;
        eqPage_=std::min(first/ui_.eqPageSize,lastEqPage());
    }
    if (panel_>=Panel::commands) positionPopup();
    if (ui_.hasList()) scroll_ = std::clamp(scroll_, 0.f, maxScroll());
}

void App::rebuild(bool watch) {
    if (drag_.active()) endDrag(false);
    if (watch) monitor_.follow(lib_);
    warmCache(true);
    rows_ = lib_.rows();
    if (!opening_) scheduleLevels();
    // A background directory refresh should not interrupt a slider drag.
    if (focus_.control>=Control::row && focus_.control<=Control::groupAdd) focus_={};
    if (pressed_.control>=Control::row && pressed_.control<=Control::groupAdd) pressed_={};
    layout();
    hover_ = hit(cursor_);
    refresh();
}

int App::rowIndex(Row row) const {
    auto it = std::find(rows_.begin(),rows_.end(),row);
    return it == rows_.end() ? -1 : static_cast<int>(it-rows_.begin());
}

float App::maxScroll() const {
    return std::max(0.f, static_cast<float>(rows_.size())*ui_.rowHeight - ui_.list.height());
}

Rect App::scrollThumb() const {
    const auto area = ui_[Control::scrollbar];
    if (maxScroll() <= 0) return {};
    const float length = std::max(28.f, area.height()*area.height() / (area.height()+maxScroll()));
    const float top = area.top + (area.height()-length)*scroll_/maxScroll();
    return {area.left,top,area.right,top+length};
}

void App::scrollTo(float offset) {
    scroll_ = std::clamp(offset, 0.f, maxScroll());
    hover_ = hit(cursor_);
    refresh();
}

void App::reveal(int index) {
    if (!ui_.hasList() || index < 0 || index >= static_cast<int>(rows_.size())) return;
    float y = index*ui_.rowHeight;
    if (y < scroll_) scrollTo(y);
    else if (y+ui_.rowHeight > scroll_+ui_.list.height()) scrollTo(y+ui_.rowHeight-ui_.list.height());
}
