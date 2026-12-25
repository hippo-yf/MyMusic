#include "app.h"
#include <algorithm>
#include <cmath>

float Layout::clampSplit(float width,float x) {
    constexpr float minimum=minPlayerWidth;
    const float maximum=std::max(minimum,width-minListWidth);
    // The client width can be fractional after converting physical pixels.
    return x>=maximum-.5f?maximum:std::clamp(std::round(x),minimum,maximum);
}

Rect Layout::row(int index, float offset) const {
    float y = list.top + index * rowHeight - offset;
    return {list.left, y, list.right, y + rowHeight - 2};
}

Rect Layout::groupButton(Control control,int index,float offset) const {
    const auto r=row(index,offset);
    const float step=r.width()<355?31.f:36.f;
    const int slot=control==Control::groupMore?0:control==Control::groupSort?1:
                   control==Control::groupAdd?2:3;
    if (stackedRows()) return box(r.right-22-slot*36,r.top+rowHeight*.75f,36,rowHeight*.5f);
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
    return box(area.cx(),area.cy(),span*plotScale,compact?miniPlotHeight:area.height()-8);
}

void Layout::arrange(float w, float h, int count, bool compact, Panel open, const Session& session,
                     int eqBands,int presetCount,int lyricRows,bool searching) {
    using enum Control;
    width = w;
    height = h;
    bounds = {};
    list = {};
    panel = {};
    singleLyric=compact;
    plotScale=(compact?session.miniSpectrumWidth:session.spectrumWidth)/100.f;
    auto& b = *this;
    const float size=static_cast<float>(session.lyricSize);
    constexpr float miniFont=13.f;
    lyricFont=compact?std::round(miniFont+(size-Session::defaultLyricSize)*.625f):size;
    lyricContextFont=std::round(size*.8f);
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
            const float step=(width-16)/3;
            auto slider=[&](int i) {
                const float x=panel.left+8+i*step;
                return Rect{x+34,panel.top+55,x+step-(i==2?40:31),panel.top+75};
            };
            spectrumBar=slider(0);
            spectrumHeightBar=slider(1);
            spectrumWidthBar=slider(2);
        } else {
            spectrumBar={panel.left+56,panel.top+131,panel.right-48,panel.top+149};
            spectrumHeightBar={panel.left+56,panel.top+157,panel.right-48,panel.top+175};
            spectrumWidthBar={panel.left+56,panel.top+183,panel.right-48,panel.top+201};
        }
        float step=(width-2*margin)/static_cast<float>(spectrumChoices.size());
        for (int i=0;i<static_cast<int>(spectrumChoices.size());++i)
            spectrumChoices[i]=box(panel.left+margin+(i+.5f)*step,panel.bottom-(compact?21.f:23.f),step-6,compact?25.f:27.f);
    };
    if (compact) {
        split = w;
        const bool hasLine=lyricRows==3;
        const float shift=hasLine?(lyricFont-miniFont)*.5f:0.f;
        const float buttons=hasLine?58.f-shift:69.f;
        art = hasLine?box(46,39-shift,60,60):box(49,54,72,72);
        b[pin] = box(w-109,19,28,30);
        b[mini] = box(w-79,19,29,30);
        b[minimize] = box(w-49,19,29,30);
        b[close] = box(w-19,19,29,30);
        b[previous] = box(119,buttons,34,32);
        b[play] = box(164,buttons,38,38);
        b[next] = box(209,buttons,34,32);
        b[sound]=box(w-26,buttons,34,34);
        const float bar=115.f+shift;
        b[spectrumToggle]=box(21,bar,27,24);
        b[lyricToggle]=box(51,bar,27,24);
        b[equalizer]=box(81,bar,27,24);
        if (hasLine) b[lyric]={14,82-shift,w-14,102+shift};
        if (session.showSpectrum) {
            // Use the spare plot margins first so large lyrics do not
            // change the chosen spectrum height in the fixed-size window.
            miniPlotHeight=static_cast<float>(session.miniSpectrumHeight);
            const float half=(miniPlotHeight+8)*.5f;
            const float top=std::max(buttons-half,b[pin].bottom+1);
            const float bottom=hasLine?std::min(buttons+half,b[lyric].top-1):buttons+half;
            b[visualizer]={b[next].right+4,top,b[sound].left-4,bottom};
        }
        if (open==Panel::spectrum) spectrumPopup(w/2,h/2,w-16,116);
        if (open==Panel::volume) volumePopup(w-77,h/2,h-16);
        b[seek] = {b[equalizer].right+12,bar-12,w-116,bar+12};
        return;
    }
    const bool solo=session.playlistHidden();
    split = solo?w:clampSplit(w,w*session.split);
    if (!solo) b[splitter]={split-6,5,split+6,h-5};
    const float x = split/2;
    const float maxCover=split-56;
    const float lyricHeight=std::clamp(h-452.f,60.f,74.f);
    const auto threeLines=[&](float font) {
        return std::max(4.f*font,lyricHeight+3.f*(font-Session::defaultLyricSize));
    };
    const bool narrow=split<292;
    const bool tightTop=narrow || h<490;
    const bool tightList=w-split<286;
    const float toolbar=solo?(tightTop?70.f:87.f):(tightTop?44.f:54.f);
    constexpr float minCover=36.f, minFooter=158.f;
    const float graphSpace=session.showSpectrum?session.spectrumHeight+20.f:12.f;
    // Keep the selected font and graph height even at the shortest size.
    singleLyric=lyricRows==3 && toolbar+minCover+threeLines(size)+graphSpace+minFooter>h;
    const auto lyricSpace=[&](float font) {
        return singleLyric?std::ceil(font*1.34f)+2.f:threeLines(font);
    };
    const float space=lyricRows==3?lyricSpace(size):lyricRows==1?28.f:0.f;
    constexpr float controlsSpan=164.f;
    const float lastRow=h-39; // Full-size play radius plus bottom margin.
    const float footer=lastRow-controlsSpan;
    const auto range=spectrum::mainHeight;
    // Anchor the adjustable rows at their reference sizes so changing
    // either one moves the content on both sides by half the difference.
    constexpr float referenceHeight=36.f;
    const float lyricShift=lyricRows==3?(space-lyricSpace(Session::defaultLyricSize))*.5f:0.f;
    const float spectrumShift=session.showSpectrum?(session.spectrumHeight-referenceHeight)*.5f:0.f;
    const float shift=lyricShift+spectrumShift;
    const float gap=space+graphSpace;
    const float referenceGap=gap-2*shift;
    const float spare=std::max(0.f,footer-toolbar-maxCover-referenceGap);
    // When both ends are crowded, share the remaining space between
    // cover and controls. The center still stays fixed during adjustments.
    const float balanced=(toolbar+minCover+referenceGap+h-minFooter)*.5f;
    const float baseline=std::max(footer-spare/2,balanced);
    artY=baseline+shift;
    // Translate the artwork and the controls into the free margins first.
    // Only compress a group once it reaches its edge of the window.
    const float edge=std::clamp(artY-gap-toolbar,minCover,maxCover);
    const float scale=std::min(1.f,(lastRow-artY)/controlsSpan);
    art=box(x,artY-gap-edge/2,edge,edge);
    if (lyricRows) {
        const float y=art.bottom+8+space/2;
        b[lyric]=box(x,y,std::min(split-72,540.f),space);
        b[lyricMenu]=box(b[lyric].right+13,y,26,std::min(space,26.f));
    }
    headerY = tightList?66.f:76.f;
    emptyY = h/2+22;
    if (!solo) list = tightList?Rect{split+8,94,w-12,h-12}:Rect{split+18,109,w-18,h-12};
    const bool tightCaption=solo?tightTop:tightList;
    const float actionsY=solo?(tightTop?52.f:61.f):21.f;
    const float captionStep=tightCaption?32.f:38.f;
    const float toggleX=solo?w-(tightCaption?21:31):split+(tightList?22:29);
    const float miniX=solo?toggleX-captionStep:w-(tightCaption?121:162);
    auto caption=[&](float cx) {return box(cx,actionsY,captionStep-2,tightCaption?30.f:34.f);};
    b[playlist]=caption(toggleX);
    b[pin]=caption(miniX-captionStep);
    b[mini]=caption(miniX);
    if (tightCaption) {
        b[minimize]={w-102,0,w-68,36};
        b[maximize]={w-68,0,w-34,36};
        b[close]={w-34,0,w,36};
    } else {
        b[minimize]={w-134,0,w-90,40};
        b[maximize]={w-90,0,w-46,40};
        b[close]={w-46,0,w,40};
    }
    if (tightTop) {
        b[about]=box(54,solo?18.f:21.f,96,34);
        const float start=solo?27.f:split-62, y=solo?actionsY:21.f;
        b[theme]=box(start,y,40,30);
        b[appearance]=box(start+37,y,30,30);
    } else {
        b[about]=solo?Rect{14,5,132,41}:Rect{20,10,136,50};
        const float paletteX=solo?36.f:split-82;
        const float paletteY=solo?actionsY:30.f;
        b[theme]=box(paletteX,paletteY,48,36);
        b[appearance]=box(paletteX+(solo?43:46),paletteY,34,36);
    }
    const float dx=std::min(x-13,std::clamp(x-36,115.f,230.f));
    title=box(x,artY+16*scale,split-46,32*scale);
    artist=box(x,artY+41*scale,split-(narrow?24:40),22*scale);
    b[details]=box(x,artY+63*scale,split-32,20*scale);
    const float seekY=artY+90*scale;
    b[speed]=box(x+dx-(narrow?19:26),seekY,narrow?42.f:56.f,std::min(28.f,32*scale));
    b[seek]={x-dx,seekY-12,b[speed].left-(narrow?8:14),seekY+12};
    // Leave room on both sides for elapsed time and duration, including hours.
    const float buttonWidth=std::clamp((b[seek].width()-104)/3,20.f,30.f);
    const float offset=buttonWidth+(narrow?2:4);
    for (int i=-1;auto id:{spectrumToggle,lyricToggle,equalizer})
        b[id]=box(b[seek].cx()+i++*offset,seekY+24,buttonWidth,24);
    if (session.showSpectrum) {
        const float half=std::clamp(std::min(maxCover,baseline-referenceGap-toolbar),std::min(212.f,split-24),292.f)/2;
        b[visualizer]={x-half,art.bottom+space+8,x+half,artY-4};
    }
    const float diameter=std::round(std::min({58.f,58*scale,dx*.96f-38}));
    // At maximum font and graph height, use some of the bottom margin
    // to keep the switches clear of the play button.
    const float controlsY=std::max(std::min(artY+controlsSpan,lastRow),b[lyricToggle].bottom+3+diameter/2);
    const float button=narrow?36.f:42.f;
    b[mode]=box(x-dx+12,controlsY,button,40);
    b[previous]=box(x-dx*.48f,controlsY,button,42);
    b[play]=box(x,controlsY,diameter,diameter);
    b[next]=box(x+dx*.48f,controlsY,button,42);
    b[sound]=box(x+dx-12,controlsY,button,40);
    if (!solo) {
        const bool narrowList=w-split<240;
        const float side=narrowList?28.f:tightList?32.f:36.f;
        const float last=w-(narrowList?22:tightList?26:40), stride=narrowList?32.f:tightList?37.f:44.f;
        b[clearAll]=box(last,headerY,side,side);
        const float plus=last-2*stride;
        b[newGroup]=box(plus+stride,headerY,side,side);
        b[add]=box(plus,headerY,side,side);
        b[search]=box(plus-stride,headerY,side,side);
        if (searching) {
            // On a narrow pane give the search field a line of its own.
            const float left=list.left+86,right=b[search].left-8;
            if (right-left>=134) b[searchBox]={left,headerY-17,right,headerY+17};
            else {
                b[searchBox]={list.left,list.top-4,list.right,list.top+30};
                list.top+=40;
            }
            b[searchClear]=box(b[searchBox].right-17,b[searchBox].cy(),30,30);
        }
        if (count*rowHeight>list.height()) b[scrollbar]={w-(tightList?12:15),list.top,w-3,list.bottom};
    }
    if (open==Panel::none || open>=Panel::commands) return;
    if (open==Panel::spectrum) {
        // Leave the entire graph visible and the slider stationary even
        // while the height changes. Short windows have room to the right.
        const float bottom=baseline+lyricShift-(range.high+referenceHeight)*.5f-20;
        constexpr float popupHeight=244;
        if (solo || bottom>=popupHeight+53)
            spectrumPopup(x,std::max(8.f,bottom-popupHeight)+popupHeight/2,std::min(318.f,split-24),popupHeight);
        else {
            const float popupWidth=std::min(318.f,w-split-16);
            spectrumPopup(split+popupWidth/2+8,h/2,popupWidth,popupHeight);
        }
        return;
    }
    if (open==Panel::volume) {
        const float cx=b[sound].cx(), cy=b[sound].top-105;
        volumePopup(cx,cy,190);
        return;
    }
    const float available=w-(w<400?16:44);
    const bool twoColumns=available<400;
    const float ph=std::min(h-16,open==Panel::eq?450.f:open==Panel::rate?262.f:twoColumns?356.f:292.f);
    float py=open==Panel::rate?std::max(8.f,b[speed].top-ph-10):54;
    panel=box(x,py+ph/2,std::min(split-26,370.f),ph);
    if (open==Panel::eq || open==Panel::colors) {
        eqBands=std::clamp(eqBands,Bands::minimum,Bands::maximum);
        const float desired=open==Panel::eq?236.f+38.f*eqBands:twoColumns?288.f:500.f;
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
        const float shrink=450-ph;
        const bool slim=panel.width()<280;
        const float selectorStep=std::min(28.f,(panel.width()-(slim?20:64))/eqCounts.size());
        for (int i=0;i<static_cast<int>(eqCounts.size());++i)
            eqCounts[i]=box(panel.cx()+(slim?0:18)+selectorStep*(i-4.5f),py+68-shrink*.1f,selectorStep,30);
        const bool wrap=panel.width()<450;
        sliders.resize(eqBands);
        const float step=std::min(77.f,(panel.width()-(slim?20:68))/eqBands);
        const float top=py+119-shrink*.15f;
        const float bottom=py+(wrap?219:254)-shrink*.8f;
        for (int i=0;i<eqBands;++i)
            sliders[i]=box(panel.cx()+(slim?0:8)+step*(i+.5f-eqBands*.5f),(top+bottom)/2,
                           step-(step<34?1:5),bottom-top);
        const int columns=wrap?4:static_cast<int>(eqChoices.size());
        const float pw=(panel.width()-34)/columns;
        for (int i=0;i<static_cast<int>(eqChoices.size());++i)
            eqChoices[i]=box(panel.left+17+pw*(i%columns+.5f),py+311-shrink*.8f-(wrap && i<4?36:0),pw-6,31);
        const float margin=slim?10.f:20.f;
        const float right=panel.right-margin, actionY=panel.bottom-84+shrink*.1f;
        if (slim) {
            eqSaveBtn=box(right-21,actionY,42,32);
            eqSaveAsBtn=box(right-72,actionY,52,32);
            eqDeleteBtn=box(right-119,actionY,38,32);
            eqRenameBtn=box(right-164,actionY,50,32);
        } else {
            eqSaveBtn=box(right-28,actionY,56,32);
            eqSaveAsBtn=box(right-97,actionY,68,32);
            eqDeleteBtn=box(right-160,actionY,44,32);
            eqRenameBtn=box(right-214,actionY,58,32);
        }
        const float tagY=panel.bottom-36+shrink*.1f;
        float tagRoom=panel.width()-2*margin;
        auto capacity=[&]{return std::clamp(static_cast<int>(tagRoom/80),1,static_cast<int>(eqTags.size()));};
        if (presetCount>capacity()) tagRoom-=94;
        eqPageSize=capacity();
        const int slots=std::clamp(presetCount,1,eqPageSize);
        const float stepTag=std::min(146.f,tagRoom/slots);
        for (int i=0;i<slots;++i)
            eqTags[i]=box(panel.left+margin+stepTag*(i+.5f)-3,tagY,stepTag-6,32);
        eqPrevBtn=box(right-76,tagY,28,30);
        eqNextBtn=box(right-14,tagY,28,30);
    } else {
        const int columns=twoColumns?2:4;
        const float margin=twoColumns?10.f:14.f;
        const float col=(panel.width()-2*margin)/columns;
        themeHeadings={py+56,py+(twoColumns?204:174)};
        int next[2]{};
        for (int i=0;i<static_cast<int>(colors.size());++i) {
            const int group=themes[i].dark()?1:0;
            const int index=next[group]++;
            const float y=themeHeadings[group]+(twoColumns?29:36)+index/columns*(twoColumns?31:46);
            colors[i]=box(panel.left+margin+col*(.5f+index%columns),y,col-(twoColumns?6:8),twoColumns?26.f:38.f);
        }
    }
}

void App::layout() {
    // The custom frame can leave a nonempty client rect while minimized.
    // Background updates must not lay out the player at the icon's size.
    if (IsIconic(window_)) return;
    RECT r{};
    GetClientRect(window_, &r);
    if (r.right <= 0 || r.bottom <= 0) return;
    const int previousSize=ui_.eqPageSize;
    ui_.arrange(r.right/scale_, r.bottom/scale_, static_cast<int>(rows_.size()), mini_, panel_,lib_.session,
                lib_.gains.size(),static_cast<int>(lib_.userPresets.size()),lyricRows(),searchEdit_!=nullptr);
    if (panel_==Panel::eq && previousSize!=ui_.eqPageSize) {
        const int first=lib_.currentPreset()?lib_.selectedPreset:eqPage_*previousSize;
        eqPage_=std::min(first/ui_.eqPageSize,lastEqPage());
    }
    if (panel_>=Panel::commands) positionPopup();
    if (floating_.window && !floating_.dragSource) placePanel();
    if (ui_.hasList()) scroll_ = std::clamp(scroll_, 0.f, maxScroll());
    positionSearch();
    if (!lib_.session.showSpectrum && playback_.playing) syncSpectrumTimer(IsIconic(window_)!=FALSE);
}

void App::rebuild(bool watch) {
    if (drag_.active()) endDrag(false);
    if (watch) monitor_.follow(lib_);
    warmCache(true);
    updateRows();
    if (!opening_) scheduleLevels();
    refresh();
}

void App::updateRows() {
    searchDirty_=false;
    rows_=lib_.rows(false,&filter_);
    // A background directory refresh should not interrupt a slider drag.
    if (focus_.control>=Control::row && focus_.control<=Control::groupAdd) focus_={};
    if (pressed_.control>=Control::row && pressed_.control<=Control::groupAdd) pressed_={};
    layout();
    hover_ = cursorHit();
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
    offset=std::clamp(offset,0.f,maxScroll());
    if (scroll_==offset) return;
    scroll_=offset;
    if (!lib_.session.showSpectrum && playback_.playing) syncSpectrumTimer(IsIconic(window_)!=FALSE);
    hover_ = cursorHit();
    refreshList();
}

void App::reveal(int index) {
    if (!ui_.hasList() || index < 0 || index >= static_cast<int>(rows_.size())) return;
    float y = index*ui_.rowHeight;
    if (y < scroll_) scrollTo(y);
    else if (y+ui_.rowHeight > scroll_+ui_.list.height()) scrollTo(y+ui_.rowHeight-ui_.list.height());
}
