#include "app.h"
#include <algorithm>
#include <cmath>

namespace {
using spectrum::Style;

Color flowingColor(float phase,bool dark) {
    constexpr std::array day{0x0EABACu,0x278BE6u,0x5554EFu,0x9540E4u,0xDA3EA0u,0xF5666Bu,0xF6A335u,0x10B692u};
    constexpr std::array night{0x4FF4E6u,0x58BCFFu,0x818BFFu,0xC38BFFu,0xFF72CFu,0xFF899Du,0xFFD270u,0x4FEBA4u};
    const auto& palette=dark?night:day;
    float position=(phase-std::floor(phase))*palette.size();
    auto index=static_cast<size_t>(position);
    auto a=palette[index%palette.size()],b=palette[(index+1)%palette.size()];
    auto channel=[&](int shift) {
        return static_cast<Color>(std::lround(std::lerp(float((a>>shift)&255),float((b>>shift)&255),position-index)));
    };
    return (channel(16)<<16)|(channel(8)<<8)|channel(0);
}

// Both the idle button and style thumbnails use a stationary icon. During
// playback the renderer always reads the actual, clock-aligned spectrum.
spectrum::Display icon(int count) {
    constexpr std::array shape{.23f,.52f,.88f,.44f,.68f,.98f,.62f,.30f};
    spectrum::Display result;
    for (int i=0;i<count;++i) {
        const float x=float(i)*(shape.size()-1)/(count-1);
        const auto a=static_cast<size_t>(x);
        result.bars[i]=std::lerp(shape[a],shape[std::min(a+1,shape.size()-1)],x-a);
        result.peaks[i]=std::min(1.f,result.bars[i]+(i%2?.1f:.32f));
        result.velocity[i]=1.3f;
    }
    return result;
}

void paintSpectrum(Graphics& g,const Theme& theme,Rect r,Style style,int count,
                   const spectrum::Display& levels,bool compact,bool flat,float opacity,float scale=1.f) {
    const auto ink=theme.accent;
    const float step=r.width()/count;
    const float base=compact?1.5f:2.5f;
    const auto span=r.height()-base;
    const float width=std::min((compact?10.f:18.f)*scale,step*(step<6*scale?.64f:.68f));
    auto center=[&](int i) {return r.left+(i+.5f)*step;};
    if (style==Style::wave) {
        std::array<Point,spectrum::maximum+2> curve{};
        curve[0]={r.left,r.bottom};
        curve[count+1]={r.right,r.bottom};
        auto trace=[&](const spectrum::Levels& bins,float strength) {
            for (int i=0;i<count;++i)
                curve[i+1]={center(i),r.bottom-base-span*bins[i]};
            g.wave(std::span(curve).first(count+2),ink,(compact?1.35f:2.1f)*std::sqrt(scale),opacity*strength,flat);
        };
        if (!compact) trace(levels.peaks,.23f);
        trace(levels.bars,1.f);
        return;
    }

    auto dot=[&](float x,float y,float size,float alpha) {
        if (flat) g.fill(box(x,y,2*size,2*size),ink,0,alpha);
        else g.circle(x,y,size,ink,alpha);
    };
    for (int i=0;i<count;++i) {
        const float x=center(i),value=levels.bars[i];
        const float h=base+span*value;
        const float top=r.bottom-h;
        const float alpha=opacity*(.46f+.54f*value);
        const float radius=flat?0.f:std::min({compact?2.5f:4.f,h*.5f,width*.5f});
        switch (style) {
        case Style::prism: {
            const auto color=flowingColor(.72f*i/(count-1)-levels.phase,theme.dark());
            auto bar=box(x,r.bottom-h/2,width,h);
            if (!flat && !compact && value>.1f) {
                g.fill(bar.inset(-3),color,radius+3,alpha*.07f);
                g.fill(bar.inset(-1.4f),color,radius+1.4f,alpha*.16f);
            }
            g.fill(bar,color,radius,opacity*(.43f+.57f*std::sqrt(value)));
            if (!flat && !compact && h>8 && width>5)
                g.fill(box(x,top+2.1f,width-4,1.5f),0xffffff,.75f,alpha*.34f);
            break;
        }
        case Style::fall: {
            // The stem follows the band. A detached peak gains speed as it
            // falls and leaves a trail proportional to its downward speed.
            const auto size=std::min((compact?1.9f:3.2f)*scale,width*.46f);
            const auto head=r.bottom-size-(r.height()-2*size)*levels.peaks[i];
            const auto stem=std::min(width*.82f,(compact?3.f:7.f)*scale);
            g.fill(box(x,r.bottom-h/2,stem,h),ink,std::min(radius,stem/2),alpha*.48f);
            for (int j=1;j<=3;++j) {
                float y=head-j*std::min(levels.velocity[i],2.8f)*size*.72f;
                if (y<head-size && y>r.top)
                    dot(x,y,size*(1-.17f*j),opacity*(.46f-.11f*j));
            }
            if (!flat && !compact) g.circle(x,head,size+2,ink,alpha*.16f);
            dot(x,head,size,opacity);
            break;
        }
        case Style::classic:
            g.fill(box(x,r.bottom-h/2,width,h),ink,radius,alpha);
            break;
        case Style::mirror: {
            const auto w=std::min(width,(compact?3.4f:10.f)*scale);
            const auto half=h*.5f;
            const float round=flat?0.f:std::min(w,half)*.5f;
            g.fill(box(x,r.cy()+half*.5f,w,half),ink,round,alpha*.47f);
            g.fill(box(x,r.cy()-half*.5f,w,half),ink,round,alpha);
            break;
        }
        case Style::dots: {
            const int rows=compact?4:7;
            const float unit=r.height()/rows;
            const float pitch=unit*scale;
            const float size=std::min(pitch,step)*.38f;
            const int columns=std::clamp(static_cast<int>(width/pitch),1,4);
            for (int j=0;j<rows;++j) {
                const float light=std::clamp(value*(rows-1)+1-j,0.f,1.f);
                if (!light) break;
                for (int k=0;k<columns;++k)
                    dot(x+(k-(columns-1)*.5f)*pitch,r.bottom-(j+.5f)*unit,size,
                        opacity*light*(.52f+.48f*j/(rows-1)));
            }
            break;
        }
        case Style::wave: break;
        }
    }
}
}

void App::syncSpectrum() {
    spectrum_={};
    playingBars_={};
    spectrumTick_=GetTickCount64();
    syncPlaybackTimers(IsIconic(window_)!=FALSE);
}

void App::syncPlaybackTimers(bool minimized) {
    minimized|=inTray_;
    const bool running=playback_.playing && !opening_ && !closing_ && !minimized;
    const bool visible=!minimized && (lib_.session.showSpectrum || playingMarkBounds().width()>0);
    player_.enableSpectrum(visible);
    // A spectrum tick can drive progress and lyrics in the same paint.
    // Keep a separate clock only while neither spectrum is on the screen.
    const bool animate=running && visible;
    const UINT period=running && !visible?(lyrics_.timed?33:130):0;
    if (animate==spectrumRunning_ && period==clockPeriod_) return;
    if (running && player_.active()) playback_=playbackState();
    clockTick_=GetTickCount64();
    if (period!=clockPeriod_) {
        if (period) SetTimer(window_,clockTimer,period,nullptr);
        else KillTimer(window_,clockTimer);
        clockPeriod_=period;
    }
    if (animate!=spectrumRunning_) {
        spectrumRunning_=animate;
        if (animate) SetTimer(window_,spectrumTimer,33,nullptr);
        else {
            KillTimer(window_,spectrumTimer);
            playingBars_={};
        }
    }
}

void App::toggleSpectrum() {
    auto& s=lib_.session;
    s.showSpectrum=!s.showSpectrum;
    if (panel_==Panel::spectrum) openPanel(Panel::none);
    if (focus_.control==Control::visualizer) focus_={Control::spectrumToggle};
    layout();
    syncSpectrum();
    if (s.showSpectrum && playback_.playing)
        spectrum_.update(player_.spectrumAtPlayback(s.spectrumBands),.06f);
    hover_=cursorHit();
    refresh();
}

void App::setSpectrumHeight(int height) {
    auto& s=lib_.session;
    auto& value=mini_?s.miniSpectrumHeight:s.spectrumHeight;
    const auto range=mini_?spectrum::miniHeight:spectrum::mainHeight;
    height=std::clamp(height,range.low,range.high);
    if (height==value) return;
    value=height;
    layout();
    refresh();
}

void App::setSpectrumWidth(int percent) {
    auto& s=lib_.session;
    auto& value=mini_?s.miniSpectrumWidth:s.spectrumWidth;
    constexpr auto range=spectrum::widthPercent;
    percent=std::clamp(percent,range.low,range.high);
    if (value==percent) return;
    value=percent;
    ui_.plotScale=value/100.f;
    refresh();
}

void App::setSpectrum(int bands) {
    auto& session=lib_.session;
    bands=std::clamp(bands,spectrum::minimum,spectrum::maximum);
    if (bands==session.spectrumBands) return;
    session.spectrumBands=bands;
    const auto phase=spectrum_.phase;
    spectrum_={};
    spectrum_.phase=phase;
    if (session.showSpectrum && playback_.playing) spectrum_.update(player_.spectrumAtPlayback(bands),.06f);
    refresh();
}

void App::selectSpectrumStyle(int index) {
    if (index<0 || index>=static_cast<int>(spectrum::styleNames.size())) return;
    lib_.session.spectrumStyle=static_cast<Style>(index);
    refresh();
}

RECT App::pixelBounds(Rect r) const {
    return {static_cast<LONG>(std::floor(r.left*scale_)),static_cast<LONG>(std::floor(r.top*scale_)),
            static_cast<LONG>(std::ceil(r.right*scale_)),static_cast<LONG>(std::ceil(r.bottom*scale_))};
}

void App::updateSpectrum() {
    if (!playback_.playing || opening_ || IsIconic(window_)) return;
    const bool graph=lib_.session.showSpectrum;
    const auto mark=playingMarkBounds();
    if (!graph && !mark.width()) return;
    const auto now=GetTickCount64();
    const float elapsed=static_cast<float>(std::min<ULONGLONG>(now-spectrumTick_,250))*.001f;
    spectrumTick_=now;
    spectrum::Marker target{};
    const auto levels=player_.spectrumAtPlayback(graph?lib_.session.spectrumBands:4,
                                                 graph && mark.width()?&target:nullptr);
    bool changed=false;
    if (graph) {
        const auto before=spectrum_;
        spectrum_.update(levels,elapsed);
        changed=before.bars!=spectrum_.bars || before.peaks!=spectrum_.peaks ||
                (lib_.session.spectrumStyle==Style::prism && before.phase!=spectrum_.phase);
    } else std::copy_n(levels.begin(),target.size(),target.begin());
    if (mark.width()) {
        const float attack=1-std::exp(-elapsed/.022f),release=1-std::exp(-elapsed/.11f);
        for (size_t i=0;i<target.size();++i) {
            auto& bar=playingBars_[i];
            const auto painted=paintedBars_[i];
            bar=std::lerp(bar,target[i],target[i]>bar?attack:release);
            if (bar<.001f) bar=0;
            // Compare with the last rendered height, so slow changes add up.
            const float motion=17*scale_*std::abs(bar*bar-painted*painted);
            changed|=motion>=.2f || (!bar && painted);
        }
    }
    if (changed) {
        auto area=pixelBounds(graph?ui_[Control::visualizer]:mark);
        InvalidateRect(window_,&area,FALSE);
    }
}

void App::drawSpectrum() {
    const auto& t=palette();
    const auto r=ui_.playerRect(Control::visualizer);
    const bool hot=hover_.control==Control::visualizer || panel_==Panel::spectrum;
    const auto count=lib_.session.spectrumBands;
    const bool playingNow=playback_.playing && !opening_;
    const auto style=lib_.session.spectrumStyle;
    const auto plot=ui_.spectrumPlot(count,mini_).scaled(1.f/ui_.playerScale);
    g_.clip(r);
    paintSpectrum(g_,t,plot,style,count,playingNow?spectrum_:icon(count),mini_,lib_.session.flatSpectrum,
                  hot || playingNow?1.f:.78f,ui_.plotScale);
    g_.unclip();
}

void App::drawSpectrumPanel() {
    using enum Control;
    const auto& t=palette();
    const auto r=ui_.panel;
    const auto& s=lib_.session;
    const bool miniPanel=mini_ && !floating_.window;
    if (!miniPanel) {
        const bool narrow=r.width()<230;
        g_.text(narrow?L"频谱":L"动态频谱",box(r.left+(narrow?33.f:55.f),r.top+20,narrow?46.f:76.f,30),
                16,t.ink,600,Align::center);
    }
    if (hover_.control==dismiss) g_.fill(ui_.panelClose,t.hover,8);
    g_.icon(Icon::close,ui_.panelClose.cx(),ui_.panelClose.cy(),15,t.secondary);

    const auto& shapes=ui_.spectrumShapes;
    g_.fill({shapes[0].left,shapes[0].top,shapes[1].right,shapes[1].bottom},t.hover,7);
    for (int i=0;i<2;++i) {
        auto b=shapes[i];
        const bool selected=s.flatSpectrum==bool(i);
        const auto color=selected?onAccent():t.ink;
        if (selected || hover_==Hit{spectrumShape,i})
            g_.fill(b.inset(1),selected?t.accent:t.light,6);
        if (b.width()>=54) {
            for (int j=0;j<3;++j)
                g_.fill(box(b.left+11+4*j,b.cy(),3,j==1?12.f:j==0?7.f:9.f),color,i?0.f:1.5f);
            b.left+=16;
        }
        g_.text(i?L"扁平":L"圆角",b,12,color,selected?600:400,Align::center);
    }
    const auto sample=icon(8);
    for (int i=0;i<static_cast<int>(spectrum::styleNames.size());++i) {
        const auto b=ui_.spectrumStyles[i];
        const auto style=static_cast<Style>(i);
        const bool selected=s.spectrumStyle==style;
        const bool hot=hover_==Hit{spectrumStyle,i};
        g_.fill(b,selected?t.light:hot?t.rail:t.hover,8);
        if (selected) g_.outline(b.inset(.5f),t.accent,8,1.3f);
        const auto plot=box(b.cx(),b.top+(miniPanel?11.f:12.f),miniPanel?40.f:std::min(52.f,b.width()-8),miniPanel?12.f:14.f);
        paintSpectrum(g_,t,plot,style,8,sample,true,s.flatSpectrum,1);
        g_.text(spectrum::styleNames[i],box(b.cx(),b.bottom-11,b.width()-2,20),
                miniPanel || b.width()<54?11.f:12.f,selected?t.accent:t.ink,selected?600:500,Align::center);
    }
    auto adjust=[&](Rect bar,Control control,const wchar_t* label,int value,int low,int high) {
        const bool percent=control==spectrumWidth;
        auto text=std::to_wstring(value)+(percent?L"%":L"");
        const float offset=miniPanel?(percent?23.f:17.f):24.f;
        g_.text(label,box(bar.left-(miniPanel?20.f:25.f),bar.cy(),32,24),miniPanel?11.f:12.f,t.secondary,500,Align::center);
        g_.text(text,box(bar.right+offset,bar.cy(),percent?42.f:26.f,24),
                miniPanel?11.f:13.f,t.accent,600,Align::center);
        drawSlider(bar,double(value-low)/(high-low),true,hover_.control==control || pressed_.control==control);
    };
    adjust(ui_.spectrumBar,spectrumSlider,L"分段",s.spectrumBands,spectrum::minimum,spectrum::maximum);
    const auto range=mini_?spectrum::miniHeight:spectrum::mainHeight;
    adjust(ui_.spectrumHeightBar,spectrumHeight,L"高度",mini_?s.miniSpectrumHeight:s.spectrumHeight,range.low,range.high);
    adjust(ui_.spectrumWidthBar,spectrumWidth,L"宽度",mini_?s.miniSpectrumWidth:s.spectrumWidth,
           spectrum::widthPercent.low,spectrum::widthPercent.high);
    for (int i=0;i<static_cast<int>(spectrum::choices.size());++i) {
        const auto b=ui_.spectrumChoices[i];
        const auto value=spectrum::choices[i];
        const bool selected=s.spectrumBands==value;
        g_.fill(b,selected?t.accent:hover_==Hit{spectrumPreset,i}?t.light:t.hover,8);
        g_.text(std::to_wstring(value),b,13,selected?onAccent():t.ink,500,Align::center);
    }
}
