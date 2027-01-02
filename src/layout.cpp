#include "app.h"
#include <algorithm>
#include <cmath>

float AlbumRows::top(int index,float song,float album) const {
    if (song==album) return index*song;
    const auto preceding=std::lower_bound(indices.begin(),indices.end(),index)-indices.begin();
    return index*song+float(preceding)*(album-song);
}

int AlbumRows::at(float offset,float song,float album) const {
    if (offset<=0) return 0;
    if (song==album) return static_cast<int>(offset/song);
    // Count the headers whose bottom edge is at or above the coordinate.
    size_t lo=0,hi=indices.size();
    while (lo<hi) {
        const size_t mid=lo+(hi-lo)/2;
        const float bottom=(indices[mid]+1)*song+float(mid+1)*(album-song);
        if (bottom<=offset) lo=mid+1;
        else hi=mid;
    }
    const int row=static_cast<int>((offset-float(lo)*(album-song))/song);
    return lo<indices.size()?std::min(row,indices[lo]):row;
}

float AlbumRows::remap(float offset,bool pinned,const PlaylistDisplay& before,const PlaylistDisplay& after) const {
    const float song=float(before.rowHeight()),album=float(before.albumHeight());
    const float newSong=float(after.rowHeight()),newAlbum=float(after.albumHeight());
    // Preserve the first visible song, not the content behind the sticky header.
    if (pinned) offset+=album;
    const int row=at(offset,song,album);
    const bool header=std::binary_search(indices.begin(),indices.end(),row);
    const float fraction=(offset-top(row,song,album))/(header?album:song);
    return top(row,newSong,newAlbum)+fraction*(header?newAlbum:newSong)-(pinned?newAlbum:0.f);
}

float Layout::clampSplit(float width,float x) {
    constexpr float minimum=minPlayerWidth;
    const float maximum=std::max(minimum,width-minListWidth);
    // The client width can be fractional after converting physical pixels.
    return x>=maximum-.5f?maximum:std::clamp(std::round(x),minimum,maximum);
}

void Layout::positionRows(float offset) {
    frozenRow=-1;
    auto& link=(*this)[Control::locateTrack];
    link={};
    if (playingRow<0 || !hasList() || trackNumber.width()<=0) return;
    if (offset>=rowTop(playingRow)) frozenRow=playingRow;
    const auto r=row(playingRow,offset);
    const float y=stackedHeaders?r.top+albumHeight/4:r.cy();
    const float half=stackedHeaders?std::min(11.f,albumHeight/4):11.f;
    trackNumber.top=y-half;
    trackNumber.bottom=y+half;
    if (trackNumber.top<list.bottom) {
        link=trackNumber;
        link.bottom=std::min(link.bottom,list.bottom);
    }
}

Rect Layout::scrollArea() const {
    auto area=list;
    if (frozenRow>=0) area.top+=albumHeight;
    return area;
}

float Layout::scrollLimit(int count) const {
    return std::max(0.f,rowTop(count)-list.height());
}

int Layout::rowAt(float y,float offset) const {
    if (frozenRow>=0 && y<list.top+albumHeight) return frozenRow;
    return albums.at(y-list.top+offset,rowHeight,albumHeight);
}

Rect Layout::row(int index, float offset) const {
    const float top=rowTop(index);
    if (index>=0 && index==frozenRow) offset=std::min(offset,top);
    const float y=list.top+top-offset;
    const float stride=rowHeight==albumHeight?rowHeight:rowTop(index+1)-top;
    return {list.left, y, list.right, y + stride - 2};
}

Rect Layout::groupButton(Control control,int index,float offset) const {
    const auto r=row(index,offset);
    const float step=stackedHeaders || r.width()>=355?32.f:29.f;
    const int slot=control==Control::groupMore?0:control==Control::groupSort?1:
                   control==Control::groupAdd?2:3;
    const float y=stackedHeaders?r.top+albumHeight*.75f:r.cy();
    return box(r.right-22-slot*step,y,step,stackedHeaders?albumHeight*.5f:std::min(38.f,r.height()));
}

float Layout::countRight() const {
    // Leave a fixed slot for the funnel so counts never shift between rows.
    const float edge=stackedHeaders?list.right-8:groupButton(Control::groupPlay,0,0).left-4;
    return edge-filterMarkSpace;
}

Rect Layout::frequencyBox(int index) const {
    const auto b=sliders[index];
    // In narrow layouts alternate rows so adjacent labels remain clickable.
    if (b.width()<32) return box(b.cx(),b.bottom+13+15*(index%2),2*b.width(),15);
    return box(b.cx(),b.bottom+20,b.width(),24);
}

Rect Layout::spectrumPlot(int bands,bool compact) const {
    const auto area=(*this)[Control::visualizer];
    if (area.width()<=0) return {};
    float span=std::min(area.width()-12*playerScale,29.f*bands*playerScale);
    if (compact) {
        // Grow the plot faster at low band counts, then pack the columns
        // more tightly. The full gap stays clickable even at four bands.
        const float fraction=float(bands-spectrum::minimum)/(spectrum::maximum-spectrum::minimum);
        span=std::min(area.width()-8,std::lerp(64.f,128.f,std::sqrt(fraction)));
    }
    return box(area.cx(),area.cy(),span*plotScale,compact?miniPlotHeight:area.height()-8*playerScale);
}

void Layout::arrange(float w, float h, int count, bool compact, Panel open, const Session& session,
                     int eqBands,int presetCount,int lyricRows,bool searching,TrackCount playingCount,bool curveMode,
                     bool detached) {
    using enum Control;
    width = w;
    height = h;
    rowHeight=float(session.display.rowHeight());
    albumHeight=float(session.display.albumHeight());
    bounds = {};
    frozenRow=-1;
    stackedHeaders=false;
    trackNumber={};
    list = {};
    sideLyrics=!compact && !session.playlistHidden() && session.lyricsPane;
    if (sideLyrics) lyricRows=0; // The left pane gets its entire cover and control area back.
    panel = {};
    coverScale=playerScale=1;
    minCoverBottom=maxCoverBottom=0;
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
        const bool miniPanel=compact && !detached;
        panel=box(cx,cy,width,height);
        panelClose=box(panel.right-(miniPanel?18.f:23.f),panel.top+(miniPanel?21.f:19.f),28,28);
        const int columns=miniPanel?6:3;
        const float margin=miniPanel?8.f:13.f;
        const float card=(width-2*margin-(miniPanel?28.f:0.f))/columns;
        for (int i=0;i<static_cast<int>(spectrumStyles.size());++i) {
            auto x=panel.left+margin+(i%columns+.5f)*card;
            auto y=panel.top+(miniPanel?28.f:58.f)+(i/columns)*46;
            spectrumStyles[i]=box(x,y,card-(miniPanel?4.f:6.f),miniPanel?40.f:42.f);
        }
        if (miniPanel) {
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
        // The mini panel shares its bottom row with the band presets.
        const float shapeWidth=miniPanel?98.f:std::min(120.f,width-(width<230?106.f:142.f));
        const float shapeRight=miniPanel?panel.right-margin-3:panelClose.left-8;
        const float shapeY=miniPanel?panel.bottom-21:panel.top+20;
        for (int i=0;i<2;++i)
            spectrumShapes[i]=box(shapeRight-shapeWidth*(.75f-.5f*i),shapeY,shapeWidth/2,miniPanel?25.f:22.f);
        const float step=(width-2*margin-(miniPanel?shapeWidth+8:0))/spectrumChoices.size();
        for (int i=0;i<static_cast<int>(spectrumChoices.size());++i)
            spectrumChoices[i]=box(panel.left+margin+(i+.5f)*step,panel.bottom-(miniPanel?21.f:23.f),step-6,miniPanel?25.f:27.f);
    };
    if (open==Panel::spectrum && detached)
        spectrumPopup(spectrumPanelWidth/2,spectrumPanelHeight/2,spectrumPanelWidth,spectrumPanelHeight);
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
        if (open==Panel::spectrum && !detached) spectrumPopup(w/2,h/2,w-16,116);
        if (open==Panel::volume) volumePopup(w-77,h/2,h-16);
        if (open==Panel::eq || open==Panel::rate || open==Panel::colors || open==Panel::fonts || open==Panel::hotkeys || open==Panel::listSettings)
            arrangeTools(open,eqBands,presetCount,curveMode,true);
        b[seek] = {b[equalizer].right+12,bar-12,w-116,bar+12};
        return;
    }
    const bool solo=session.playlistHidden();
    split = solo?w:clampSplit(w,w*session.split);
    if (!solo) b[splitter]={split-6,5,split+6,h-5};
    // Scale with height. In a tall pane let the controls keep growing at
    // half the rate once the cover is constrained by the available width.
    constexpr float defaultPane=defaultWidth*Session::defaultSplit;
    constexpr float toolbarWidth=292.f;
    const float heightScale=std::max(1.f,h/defaultHeight);
    const float widthScale=std::max(1.f,split/defaultPane);
    const float preferredScale=std::min({heightScale,(heightScale+widthScale)*.5f,maxPlayerScale});
    coverScale=std::min(preferredScale,std::max(1.f,split/toolbarWidth));
    const float paneWidth=split/coverScale,paneHeight=h/coverScale;
    const float lyricHeight=std::clamp(paneHeight-452.f,60.f,74.f);
    const auto threeLines=[&](float font,int spacing) {
        const float base=std::max(4.f*font,lyricHeight+3.f*(font-Session::defaultLyricSize));
        return std::max(3.6f*font,base+3.f*(spacing-Session::defaultLyricSpacing));
    };
    constexpr float defaultToolbar=54.f;
    const bool tightTop=split<toolbarWidth || paneHeight<490;
    const bool tightList=w-split<286;
    const float toolbar=solo?(tightTop?70.f:87.f):(tightTop?44.f:defaultToolbar);
    constexpr float minFooter=158.f;
    constexpr float graphPadding=20.f;
    const auto range=spectrum::mainHeight;
    const float graphSpace=session.showSpectrum?session.spectrumHeight+graphPadding:12.f;
    // Keep the selected font and graph height even at the shortest size.
    singleLyric=lyricRows==3 && toolbar+36+threeLines(size,session.lyricSpacing)+graphSpace+minFooter>paneHeight;
    const float minCover=singleLyric?28.f:36.f;
    const auto lyricSpace=[&](float font,int spacing) {
        return singleLyric?std::ceil(font*1.34f)+2.f:threeLines(font,spacing);
    };
    const float space=lyricRows==3?lyricSpace(size,session.lyricSpacing):lyricRows==1?28.f:0.f;
    const float gap=space+graphSpace;
    constexpr float controlsSpan=164.f;
    constexpr float lastMargin=39.f; // Full-size play radius plus bottom margin.
    constexpr float artInsets=56.f,defaultEdge=defaultPane-artInsets;
    // The square cover keeps its side margins as the window gets taller.
    const float maxCover=std::min({split-artInsets,std::max(defaultEdge,h*.45f),maxCoverSize})/coverScale;
    const float lastRow=paneHeight-lastMargin;
    const float footer=lastRow-controlsSpan;
    // Keep the transport buttons steady when toggling lyrics at the default size.
    const float normalText=lyricRows==3?lyricSpace(Session::defaultLyricSize,Session::defaultLyricSpacing):space;
    const float referenceGraph=defaultHeight-defaultToolbar-(std::round(defaultPane)-artInsets)-controlsSpan-lastMargin;
    const float referenceGap=normalText+(session.showSpectrum?referenceGraph:graphSpace);
    // Keep the artwork against the toolbar and the transport at the bottom.
    // If a row grows beyond the available room, share the deficit between
    // the artwork and the controls while preserving the selected row heights.
    const float rowSpace=footer-toolbar-maxCover;
    const float minGap=lyricRows==3 ?
        lyricSpace(Session::minLyricSize,std::min(session.lyricSpacing,Session::defaultLyricSpacing))+graphSpace :
        space+(session.showSpectrum?range.low+graphPadding:graphSpace);
    const float anchorGap=std::max(rowSpace,std::min(minGap,referenceGap));
    const float balanced=(toolbar+minCover+gap+paneHeight-minFooter)*.5f;
    const float autoY=std::min(std::max(footer+std::max(0.f,gap-anchorGap)*.5f,balanced),paneHeight-152);
    const float scale=std::min(1.f,(lastRow-autoY)/controlsSpan);

    // Cover, visible rows, track details, seek bar and transport buttons.
    // Two quarter-gaps keep the three lines of track information together.
    constexpr float grip=8.f;
    const float upperGaps=1.f+(lyricRows?1.f:0.f)+(session.showSpectrum?1.f:0.f);
    const float gapCount=upperGaps+2.5f;
    const float baseGap=upperGaps==1?12.f:10.f; // Includes the grip or button clearance.
    const float maxPadding=(maxPlayerGap-baseGap*maxPlayerScale)/coverScale;
    const float maxZoom=std::min(maxPlayerScale/coverScale,paneWidth/minPlayerWidth);
    const float contentHeight=gap-grip+controlsSpan*scale+lastMargin;
    // Below half the default cover size, recover up to 10% of the lower
    // group's height by shrinking its elements and gaps together.
    const float fittedEdge=std::clamp(autoY-gap-toolbar,minCover,maxCover);
    const float smallEdge=std::min(defaultEdge*.5f,maxCover);
    const float coverGain=std::clamp((smallEdge-fittedEdge)*.5f,0.f,contentHeight*.1f);
    const float autoEdge=fittedEdge+coverGain;
    const float maxBody=contentHeight*maxZoom+gapCount*maxPadding;
    const float bodyHeight=std::min(paneHeight-toolbar-autoEdge-grip,maxBody);
    const float bodyScale=std::min(preferredScale/coverScale,bodyHeight/contentHeight);

    // Keep the grip under the pointer even when the fully enlarged player
    // is shorter than the window and its excess space is split equally.
    const auto coverBottom=[&](float edge) {
        const float spare=std::max(0.f,paneHeight-toolbar-edge-grip-maxBody);
        return (toolbar+edge+spare*.5f)*coverScale;
    };
    const float minZoom=std::max(.75f,.82f/(coverScale*bodyScale));
    minCoverBottom=coverBottom(std::max(minCover,autoEdge-.6f*bodyHeight));
    maxCoverBottom=coverBottom(std::min({maxCoverSize/coverScale,paneWidth-24,autoEdge+(1-minZoom)*bodyHeight}));
    const float bottom=(session.coverSplit>0?
        std::clamp(h*session.coverSplit,minCoverBottom,maxCoverBottom):coverBottom(autoEdge))/coverScale;
    const float outerMargin=std::max(0.f,paneHeight-bottom-grip-maxBody);
    const float edge=bottom-toolbar-outerMargin;
    art=box(paneWidth/2,bottom-edge/2,edge,edge).scaled(coverScale);
    b[coverGrip]=box(split/2,art.bottom,std::max(art.width(),std::min(split-32,148*coverScale)),12*coverScale);

    // Share extra height between controls and gaps. Once the gaps reach
    // their limit, use any remaining headroom in the control sizes.
    const float available=paneHeight-outerMargin-bottom-grip;
    const float fit=(available-gapCount*maxPadding)/contentHeight;
    const float zoom=std::min(maxZoom,std::max(fit,bodyScale*(available/bodyHeight)));
    playerScale=coverScale*zoom;
    const float bodyWidth=split/playerScale;
    const float bodyTop=(bottom+grip)/zoom;
    const float padding=std::clamp((available-contentHeight*zoom)/gapCount,0.f,maxPadding)/zoom;
    artY=bodyTop+gap-grip+upperGaps*padding;
    const float x=bodyWidth/2;
    const bool narrow=bodyWidth<292;
    constexpr float maxTextWidth=540.f;
    if (lyricRows) {
        const float y=bodyTop+padding+space/2;
        b[lyric]=box(x,y,std::min(bodyWidth-72,maxTextWidth),space);
        b[lyricMenu]=box(b[lyric].right+13,y,26,std::min(space,26.f));
    }
    headerY = tightList?66.f:76.f;
    emptyY = h/2+22;
    if (!solo) {
        const float left=split+(tightList?8:18),right=w-(tightList?12:18);
        b[listTab]=box(left+41,headerY,82,36);
        b[lyricsTab]=box(left+112,headerY,54,36);
        if (!sideLyrics) {
            // Keep both tabs stationary across views, even with the search field open.
            if (w-split<412 || (searching && w-split<588)) headerY+=40;
            list={left,headerY+(tightList?28:33),right,h-12};
        }
    }
    const bool tightCaption=solo?tightTop:tightList;
    const float actionsY=solo?(tightTop?52.f:61.f):21.f;
    const float captionStep=tightCaption?32.f:38.f;
    const float toggleX=solo?paneWidth-(tightCaption?21:31):split+(tightList?22:29);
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
        const float start=solo?27.f:paneWidth-62, y=solo?actionsY:21.f;
        b[theme]=box(start,y,40,30);
        b[appearance]=box(start+37,y,30,30);
    } else {
        b[about]=solo?Rect{14,5,132,41}:Rect{20,10,136,50};
        const float paletteX=solo?36.f:paneWidth-82;
        const float paletteY=solo?actionsY:30.f;
        b[theme]=box(paletteX,paletteY,48,36);
        b[appearance]=box(paletteX+(solo?43:46),paletteY,34,36);
    }
    for (auto id:{about,theme,appearance}) b[id]=b[id].scaled(coverScale);
    if (solo) for (auto id:{playlist,pin,mini}) b[id]=b[id].scaled(coverScale);
    const float dx=std::min(x-13,std::clamp(x-36,115.f,230.f));
    title=box(x,artY+16*scale,std::min(bodyWidth-46,maxTextWidth),32*scale);
    artist=box(x,artY+41*scale+padding*.25f,std::min(bodyWidth-(narrow?24:40),maxTextWidth),22*scale);
    b[details]=box(x,artY+63*scale+padding*.5f,std::min(bodyWidth-32,maxTextWidth),20*scale);
    const float seekY=artY+90*scale+padding*1.5f;
    b[speed]=box(x+dx-(narrow?19:26),seekY,narrow?42.f:56.f,std::min(28.f,32*scale));
    const float reach=std::min(12.f,16*scale);
    b[seek]={x-dx,seekY-reach,b[speed].left-(narrow?8:14),seekY+reach};
    // Leave room on both sides for elapsed time and duration, including hours.
    const float buttonWidth=std::clamp((b[seek].width()-104)/3,20.f,30.f);
    const float offset=buttonWidth+(narrow?2:4);
    // Split the last gap around the time row and keep its switches close
    // to the transport when showing or hiding lyrics.
    for (int i=-1;auto id:{spectrumToggle,lyricToggle,equalizer})
        b[id]=box(b[seek].cx()+i++*offset,seekY+24+padding*.5f,buttonWidth,24);
    if (session.showSpectrum) {
        const float span=std::clamp(std::min(maxCover,footer-referenceGap-toolbar),212.f,292.f);
        const float half=std::min(span,bodyWidth-24)/2;
        const float top=(lyricRows?b[lyric].bottom:bodyTop)+padding;
        b[visualizer]={x-half,top,x+half,top+session.spectrumHeight+8};
    }
    const float diameter=std::round(std::min({58.f,58*scale,dx*.96f-38}));
    // At maximum font and graph height, use some of the bottom margin
    // to keep the switches clear of the play button.
    const float controlsY=std::max((paneHeight-outerMargin)/zoom-lastMargin,b[lyricToggle].bottom+3+diameter/2);
    const float button=narrow?36.f:42.f;
    b[mode]=box(x-dx+12,controlsY,button,40);
    b[previous]=box(x-dx*.48f,controlsY,button,42);
    b[play]=box(x,controlsY,diameter,diameter);
    b[next]=box(x+dx*.48f,controlsY,button,42);
    b[sound]=box(x+dx-12,controlsY,button,40);
    if (playerScale!=1.f) {
        artY*=playerScale;
        title=title.scaled(playerScale);
        artist=artist.scaled(playerScale);
        for (auto id:{lyric,lyricMenu,visualizer,details,seek,speed,
                      spectrumToggle,lyricToggle,equalizer,mode,previous,play,next,sound})
            b[id]=b[id].scaled(playerScale);
    }
    if (sideLyrics) {
        lyricFont=static_cast<float>(session.sideLyricSize);
        lyricContextFont=std::max(12.f,std::round(lyricFont*.85f));
        const float margin=tightList?12.f:20.f;
        // Keep the lyric lines stationary as the toolbar fades. Large windows
        // can leave as much space below the lyrics as above them.
        const float lyricBottomGap=std::clamp(14.f+(h-minHeight)*.29f,14.f,lyricHeader().bottom);
        b[lyric]={split+margin,lyricHeader().bottom,w-margin,h-lyricBottomGap};
        b[lyricMenu]=box(b[lyricsTab].right+16,headerY,32,b[lyricsTab].height());
    } else if (!solo) {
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
            const float left=(b[listTab].cy()==headerY?b[lyricsTab].right+10:list.left)+86,right=b[search].left-8;
            if (right-left>=134) b[searchBox]={left,headerY-17,right,headerY+17};
            else {
                b[searchBox]={list.left,list.top-4,list.right,list.top+30};
                list.top+=40;
            }
            b[searchClear]=box(b[searchBox].right-17,b[searchBox].cy(),30,30);
        }
        stackedHeaders=stackedRows();
        if (playingCount.total) {
            // Keep the button row stable, but locate the clickable digits
            // using the actual bold run in the user's font.
            const auto digits=std::to_wstring(playingCount.total).size();
            const float reserve=countSize(playingCount.total)*(.38f+1.15f*digits)+2;
            if (countRight()-reserve<list.left+64) stackedHeaders=true;
            const float start=countRight()-playingCount.width;
            trackNumber={start,0,start+playingCount.numerator,0};
        }
        // Keep the thumb's mapping continuous when a header sticks or releases.
        if (scrollLimit(count)>0) b[scrollbar]={w-(tightList?12:15),list.top,w-3,list.bottom};
    }
    if (open==Panel::none || open>=Panel::commands) return;
    if (open==Panel::spectrum) {
        if (detached) return;
        constexpr float popupWidth=spectrumPanelWidth,popupHeight=spectrumPanelHeight;
        // Leave the entire graph visible and the slider stationary even
        // while the height changes. Short windows have room to the right.
        const float popupBottom=std::min((toolbar+maxCover+space)*coverScale,
                                         (footer-range.high-graphPadding)*coverScale);
        if (solo || popupBottom>=popupHeight+53*coverScale)
            spectrumPopup(split/2,std::max(8.f,popupBottom-popupHeight)+popupHeight/2,std::min(popupWidth,split-24),popupHeight);
        else {
            const float room=std::min(popupWidth,w-split-16);
            spectrumPopup(split+room/2+8,h/2,room,popupHeight);
        }
        return;
    }
    if (open==Panel::volume) {
        const float cx=b[sound].cx(), cy=b[sound].top-105;
        volumePopup(cx,cy,190);
        return;
    }
    arrangeTools(open,eqBands,presetCount,curveMode,detached);
}

void Layout::arrangeTools(Panel open,int eqBands,int presetCount,bool curveMode,bool detached) {
    const float available=width-(width<400?16:44);
    if (open==Panel::listSettings) {
        constexpr float w=352,h=324;
        panel=detached?Rect{0,0,w,h}:box(std::clamp(split+(width-split)*.5f,w/2+6,std::max(w/2+6,width-w/2-6)),
                                       height/2,std::min(w,available),h);
        const float left=panel.left+20,right=panel.right-20,top=panel.top;
        panelClose=box(panel.right-26,top+26,32,32);
        listSettings[0]=box(left+30,top+101,60,32);
        listSettings[1]=box(left+96,top+101,60,32);
        listSettings[2]={left+132,top+85,right,top+117};
        listSettings[3]={left,top+126,right,top+160};
        listSettings[4]={left,top+160,panel.cx()-12,top+194};
        listSettings[5]={panel.cx()+12,top+160,right,top+194};
        listSettings[6]={left,top+194,right,top+228};
        for (int i=0;i<2;++i) {
            const auto y=listSettings[6].bottom+32+i*36;
            listSettings[7+3*i]=box(right-101,y,32,30);
            listSettings[8+3*i]=box(right-59,y,48,30);
            listSettings[9+3*i]=box(right-17,y,32,30);
        }
        return;
    }
    if (open==Panel::hotkeys) {
        constexpr float w=384,h=302;
        panel=detached?Rect{0,0,w,h}:box(width/2,height/2,std::min(available,w),h);
        panelClose=box(panel.right-26,panel.top+26,32,32);
        const bool slim=panel.width()<314;
        shortcutDefaults=box(panel.right-(slim?78:96),panel.top+27,slim?62.f:94.f,28);
        for (int i=0;i<hotkeys::count;++i) {
            const float y=panel.top+71+i*42.f;
            const float right=panel.right-(slim?3:12);
            auto& row=shortcuts[i];
            row.reset=box(right-(slim?11:16),y,slim?22.f:32.f,30);
            row.toggle=box(row.reset.left-(slim?19:28),y,slim?34.f:48.f,32);
            row.field={panel.left+(slim?64:112),y-16,row.toggle.left-(slim?2:9),y+16};
        }
        return;
    }
    const bool twoColumns=!detached && available<400;
    eqBands=std::clamp(eqBands,Bands::minimum,Bands::maximum);
    const float desiredWidth=open==Panel::rate?370.f:open==Panel::eq?(curveMode?704.f:236.f+38.f*eqBands):
                             twoColumns?288.f:500.f;
    const float desiredHeight=open==Panel::eq?486.f:open==Panel::rate?298.f:open==Panel::fonts?380.f:twoColumns?356.f:292.f;
    const float ph=detached?desiredHeight:std::min(height-16,desiredHeight);
    // Detached controls use panel-local coordinates. Only placePanel() fits
    // their native window to its monitor, independently of the player.
    if (detached) panel={0,0,desiredWidth,ph};
    else if (open==Panel::rate)
        panel=box(split/2,std::max(8.f,(*this)[Control::speed].top-ph-10)+ph/2,std::min(split-26,desiredWidth),ph);
    else panel=box(width/2,height/2,std::min(available,desiredWidth),ph);
    const float py=panel.top;
    panelClose=box(panel.right-26,py+26,32,32);
    if (open==Panel::colors || open==Panel::fonts) {
        const bool slim=panel.width()<320;
        const float tab=slim?65.f:84.f;
        themePage=box(panel.left+(slim?6:12)+tab*.5f,py+26,tab,32);
        fontPage=box(themePage.right+tab*.5f,py+26,tab,32);
        fontDefaults=box(panelClose.left-(slim?16:48),py+26,slim?28.f:84.f,28);
        const float inset=slim?9.f:19.f;
        fontLists[0]={panel.left+inset,py+93,panel.cx()-5,panel.bottom-54};
        fontLists[1]={panel.cx()+5,py+93,panel.right-inset,panel.bottom-54};
        if (open==Panel::fonts) {
            fontSearch={};
            if (fontDefaults.left-fontPage.right>140) {
                fontSearch={fontPage.right+12,py+12,fontDefaults.left-6,py+40};
                editBox={fontSearch.left+17,fontSearch.top,fontSearch.right-17,fontSearch.bottom};
            }
            return;
        }
    }
    const float column = (panel.width()-32)/3;
    auto card = [&](int i, float y) {
        return box(panel.left+16+column*(.5f+i%3),y+39.f*(i/3),column-7,32);
    };
    if (open == Panel::rate) {
        rateBar = box(panel.cx(),py+81,panel.width()-52,28);
        for (int i=0;i<static_cast<int>(speeds.size());++i) speeds[i] = card(i,py+148);
        // Each full-width character in the pitch label occupies one em.
        constexpr float pitchWidth=checkTextOffset+pitchLabel.size()*checkFontSize;
        checkBox=box(panel.left+21+pitchWidth/2,py+268,pitchWidth,18);
    } else if (open == Panel::eq) {
        // Keep the entire selector stationary as the panel changes width.
        const float shrink=std::max(0.f,450-ph);
        const float compact=std::min(1.f,(486-ph)/36);
        const bool slim=panel.width()<280;
        const float tab=slim?36.f:panel.width()<360?44.f:54.f;
        for (int i=0;i<2;++i) eqModes[i]=box(panel.right-54-tab*(1.5f-i),py+27,tab,28);
        const bool extraRow=!curveMode && eqModes[0].left-panel.left<194;
        const float selectorStep=std::min(28.f,(panel.width()-(slim?20:64))/eqCounts.size());
        const float countY=py+(extraRow?78.f:68-shrink*.1f);
        for (int i=0;i<static_cast<int>(eqCounts.size());++i)
            eqCounts[i]=box(panel.cx()+(slim?0:18)+selectorStep*(i-4.5f),countY,selectorStep,extraRow?22.f:30.f);
        const bool wrap=panel.width()<450;
        sliders.resize(eqBands);
        const float step=std::min(77.f,(panel.width()-(slim?20:68))/eqBands);
        const float top=py+119-shrink*.15f+(extraRow?8.f:0.f);
        const float bottom=py+(wrap?219:254)-shrink*.8f;
        for (int i=0;i<eqBands;++i)
            sliders[i]=box(panel.cx()+(slim?0:8)+step*(i+.5f-eqBands*.5f),(top+bottom)/2,
                           step-(step<34?1:5),bottom-top);
        const int columns=wrap?4:static_cast<int>(eqChoices.size());
        const float pw=(panel.width()-34)/columns;
        const float row=py+295.5f-shrink*.8f-(wrap?36:0);
        const float filterWidth=std::min(304.f,panel.width()-(slim?20:96));
        const float filterX=panel.cx()+(slim?0:28)-filterWidth/2;
        const float filterY=row+14-4*compact;
        constexpr float cuts[]{0,.3f,.69f,1};
        for (int i=0;i<3;++i)
            eqFilterTabs[i]=box(filterX+filterWidth*(cuts[i]+cuts[i+1])/2,filterY,
                                filterWidth*(cuts[i+1]-cuts[i]),28-8*compact);
        const float presetHeight=31-9*compact;
        for (int i=0;i<static_cast<int>(eqChoices.size());++i) {
            const float y=row+36-12*compact+presetHeight/2+(i/columns)*(36-10*compact);
            eqChoices[i]=box(panel.left+17+pw*(i%columns+.5f),y,pw-6,presetHeight);
        }
        const bool wide=wideCurve();
        const float side=124.f;
        const float base=row-11;
        if (wide) {
            const float cx=panel.right-20-side/2;
            eqPlot={panel.left+43,py+62,panel.right-side-(panel.width()>=540?94.f:64.f),base-24};
            eqBack=box(cx-side/2+14,py+69,28,28);
            eqForward=box(cx+side/2-14,py+69,28,28);
        } else {
            eqPlot={panel.left+(slim?28.f:38.f),py+94,panel.right-(slim?35.f:42.f),base-17};
            eqBack=box(panel.left+17,py+59,22,24);
            eqForward=box(panel.right-17,py+59,22,24);
        }
        Rect selector;
        if (curveMode) {
            const float span=wide?side:slim?80.f:108.f;
            const float right=wide?eqForward.right:panel.right-8;
            selector=box(right-span/2,wide?base-18:py+82,span,wide?28.f:20.f);
        } else if (extraRow) {
            selector=box(panel.cx()+28,py+54,120,20);
        } else {
            const float right=eqModes[0].left-12;
            const float span=std::min(side,right-panel.left-86);
            selector=box(right-span/2,py+27,span,28);
        }
        const float divider=selector.left+selector.width()*.39f;
        eqInterpolationTabs[0]={selector.left,selector.top,divider,selector.bottom};
        eqInterpolationTabs[1]={divider,selector.top,selector.right,selector.bottom};
        const float margin=slim?10.f:20.f;
        const float right=panel.right-margin, actionY=panel.bottom-84+shrink*.1f+5*compact;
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
    const bool wasSideLyrics=ui_.sideLyrics;
    ui_.arrange(r.right/scale_, r.bottom/scale_, static_cast<int>(rows_.size()), mini_, panel_,lib_.session,
                lib_.gains.size(),static_cast<int>(lib_.userPresets.size()),lyricRows(),searchEdit_!=nullptr,
                currentCount(),eqCurveMode_,floating_.window!=nullptr);
    if (wasSideLyrics!=ui_.sideLyrics) {
        resetLyricPage();
        if (ui_.sideLyrics) revealLyricHeader();
        else stopLyricHeader();
    }
    syncMist(IsWindowVisible(window_)!=FALSE);
    if (ui_.hasList()) scroll_=std::clamp(scroll_,0.f,maxScroll());
    ui_.positionRows(scroll_);
    if (editingFrequency() && !floating_.window) positionEditor();
    if (panel_==Panel::fonts && !floating_.window && edit_) {
        if (ui_.fontSearch.width()>0) positionEditor();
        else {closeEditor();filterFonts({});}
    }
    if (panel_==Panel::eq && previousSize!=ui_.eqPageSize) {
        const int first=lib_.currentPreset()?lib_.selectedPreset:eqPage_*previousSize;
        eqPage_=std::min(first/ui_.eqPageSize,lastEqPage());
    }
    if (panel_>=Panel::commands) positionPopup();
    if (floating_.window && !floating_.dragSource) placePanel();
    positionSearch();
    if (!lib_.session.showSpectrum && playback_.playing) syncPlaybackTimers(IsIconic(window_)!=FALSE);
}

void App::rebuild(bool watch) {
    if (drag_.active()) endDrag(false);
    lib_.linkCovers();
    if (watch) monitor_.follow(lib_);
    warmCache(true);
    updateRows();
    if (!opening_) scheduleLevels();
    refresh();
}

const Playlist* App::currentAlbumRow() {
    const int index=ui_.playingRow;
    if (index<0 || index>=static_cast<int>(rows_.size()) || rows_[index]!=Row{lib_.activeId})
        return nullptr;
    const auto album=lib_.active();
    return album && album->valid(album->current)?album:nullptr;
}

TrackCount App::currentCount() {
    const auto album=currentAlbumRow();
    if (!album) return {};
    return g_.measureTrackCount(album->current+1,album->size(),Layout::countSize(album->size()));
}

void App::updateRows() {
    searchDirty_=false;
    rows_=lib_.rows(false,&filter_,&ui_.albums.indices);
    ui_.playingRow=lib_.current()?rowIndex({lib_.activeId}):-1;
    if (!filter_.active() && lib_.defaultId && lib_.targetId==lib_.defaultId && rowIndex({lib_.defaultId})<0)
        lib_.targetId=rows_.empty()?0:rows_.front().group;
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
    return ui_.scrollLimit(static_cast<int>(rows_.size()));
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
    ui_.positionRows(scroll_);
    if (!lib_.session.showSpectrum && playback_.playing) syncPlaybackTimers(IsIconic(window_)!=FALSE);
    hover_ = cursorHit();
    refreshList();
}

void App::reveal(int index) {
    if (!ui_.hasList() || index < 0 || index >= static_cast<int>(rows_.size())) return;
    if (index==ui_.frozenRow) return;
    // Reserve space only below the playing header. Rows above it must be
    // reachable all the way back to the start of the playlist.
    const float top=ui_.rowTop(index)-(ui_.playingRow>=0 && index>ui_.playingRow?ui_.albumHeight:0.f);
    const float bottom=ui_.rowTop(index+1);
    if (top<scroll_) scrollTo(top);
    else if (bottom>scroll_+ui_.list.height()) scrollTo(bottom-ui_.list.height());
}

void App::locateCurrentTrack() {
    auto album=lib_.active();
    if (!album || !album->valid(album->current)) return;
    lib_.targetId=album->id;
    const bool expand=!album->expanded;
    album->expanded=true;
    if (filter_.active()) closeSearch();
    else if (expand) updateRows();
    const int index=rowIndex({album->id,album->current});
    if (index>=0) {
        const float center=ui_.row(index,0).cy()-ui_.list.cy();
        scrollTo(center-(ui_.playingRow>=0 && center>=ui_.rowTop(ui_.playingRow)?ui_.albumHeight/2:0));
    }
}
