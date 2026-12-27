#include "app.h"
#include "eq_curve.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr auto center=Align::center;
const double logSpan=std::log(double(Bands::maxHz)/Bands::minHz);

bool traceIntersects(std::span<const Point> trace,Rect label) {
    for (size_t i=1;i<trace.size();++i) {
        const auto a=trace[i-1],b=trace[i];
        if (b.x<label.left || a.x>label.right) continue;
        auto yAt=[&](float x) {
            if (x<=a.x) return a.y;
            if (x>=b.x) return b.y;
            return std::lerp(a.y,b.y,(x-a.x)/(b.x-a.x));
        };
        const float left=yAt(label.left),right=yAt(label.right);
        if (std::min(left,right)<=label.bottom && std::max(left,right)>=label.top) return true;
    }
    return false;
}
}

int eqGainAtY(Rect rail,float y) {
    const float fraction=std::clamp((rail.bottom-y)/rail.height(),0.f,1.f);
    return std::lround(fraction*24)-12;
}

double EqPlot::frequency(float x) const {
    return Bands::minHz*std::exp(logSpan*std::clamp((x-axes.left)/axes.width(),0.f,1.f));
}

float EqPlot::x(double hz) const {
    return axes.left+axes.width()*static_cast<float>(std::log(hz/Bands::minHz)/logSpan);
}

EqGainPath::EqGainPath(Rect axes,std::span<const Point> anchors,const GainCurve& gain) {
    const int steps=gain.cubicSpline()?subdivisions:1;
    // The chart extends the endpoint gains to the edges and closes at 0 dB.
    vertices_[count_++]={axes.left,axes.cy()};
    vertices_[count_++]={axes.left,anchors.front().y};
    for (int i=0;i+1<static_cast<int>(anchors.size());++i) {
        vertices_[count_++]=anchors[i];
        for (int j=1;j<steps;++j) {
            const float fraction=float(j)/steps;
            vertices_[count_++]={std::lerp(anchors[i].x,anchors[i+1].x,fraction),
                                 EqPlot::gainY(axes,gain.between(i,fraction))};
        }
    }
    vertices_[count_++]=anchors.back();
    vertices_[count_++]={axes.right,anchors.back().y};
    vertices_[count_++]={axes.right,axes.cy()};
}

EqSystemPlot::EqSystemPlot(const EqPlot& plot,unsigned rate,EqResponse applied)
    :response(std::move(applied)),maxHz(std::min<double>(Bands::maxHz,(rate?rate:48000)*.5)) {
    const auto axes=plot.axes;
    const float end=plot.x(maxHz);
    double peakDb=12,peakPhase=30;
    for (size_t i=0;i<magnitude.size();++i) {
        const float x=std::lerp(axes.left,end,float(i)/(magnitude.size()-1));
        const auto sample=response.at(plot.frequency(x));
        magnitude[i]={x,static_cast<float>(sample.db)};
        phase[i]={x,static_cast<float>(sample.degrees)};
        peakDb=std::max(peakDb,std::abs(sample.db));
        peakPhase=std::max(peakPhase,std::abs(sample.degrees));
    }
    // Keep zero aligned on all axes. Only the two read-only scales can grow.
    dbRange=6*static_cast<int>(std::ceil((peakDb-1.e-5)/6));
    phaseRange=30*static_cast<int>(std::ceil(peakPhase/30));
    for (auto& p:magnitude) p.y=axes.cy()-p.y*axes.height()/(2*dbRange);
    for (auto& p:phase) p.y=axes.cy()-p.y*axes.height()/(2*phaseRange);
}

Hit App::curveHit(Point p) const {
    using enum Control;
    if (ui_.eqBack.contains(p)) return {eqLeft};
    if (ui_.eqForward.contains(p)) return {eqRight};
    if (!ui_.eqPlot.contains(p)) return {};
    const auto& curve=lib_.gains;
    const EqPlot plot(ui_.eqPlot,curve);
    int nearest=-1;
    float distance=81;
    for (int i=0;i<curve.size();++i) {
        const auto a=plot.point(curve.frequency(i));
        const float d=(p.x-a.x)*(p.x-a.x)+(p.y-a.y)*(p.y-a.y);
        if (d<distance || (i==eqSelected_ && d==distance)) {
            nearest=i;
            distance=d;
        }
    }
    if (nearest>=0 && distance<=36) return {eqPoint,nearest};
    const auto hz=plot.frequency(p.x);
    const auto delta=std::abs(p.y-plot.y(plot.gain.at(hz)));
    if (nearest<0 && delta>8) return {panelBody};
    // Keep the handles and gain stroke editable at crossings. A nearby
    // read-only stroke takes precedence over the wider click tolerance.
    if (delta>2) {
        const EqSystemPlot system(plot,player_.eqSampleRate(),player_.response(curve));
        const auto cursor=box(p.x,p.y,4,4);
        if (traceIntersects(system.magnitude,cursor) || traceIntersects(system.phase,cursor)) return {panelBody};
    }
    if (nearest>=0) return {eqPoint,nearest};
    return {eqInsert,static_cast<int>(std::lround(hz))};
}

bool App::insertEqPoint(int hz) {
    auto curve=lib_.gains;
    const int i=curve.insertFrequency(hz);
    if (i<0) return false;
    if (!setBands(curve)) return false;
    eqSelected_=i;
    return true;
}

void App::removeEqPoint() {
    auto curve=lib_.gains;
    if (curve.eraseFrequency(eqSelected_)) setBands(curve);
}

void App::beginEqGesture(Hit target,Point p) {
    EqEdit start{target.index,lib_.activeId,lib_.gains,lib_.eqSource()};
    if (target.control==Control::eqInsert) {
        if (!insertEqPoint(target.index)) return;
        start.index=eqSelected_;
    } else eqSelected_=target.index;
    const EqPlot plot(ui_.eqPlot,lib_.gains);
    const auto at=plot.point(lib_.gains.frequency(eqSelected_));
    eqGesture_=EqGesture{start,lib_.gains,p,{at.x-p.x,at.y-p.y}};
    pressed_={Control::eqPoint,eqSelected_};
    hover_={};
}

void App::moveEqGesture(Point p) {
    auto& drag=*eqGesture_;
    const int i=drag.start.index;
    if (!drag.moved && std::abs(p.x-drag.origin.x)<1 && std::abs(p.y-drag.origin.y)<1) return;
    drag.moved=true;
    auto next=drag.base;
    const auto frame=ui_.eqPlot;
    const bool outside=p.y<frame.top || p.y>frame.bottom;
    if (outside) {
        if (drag.outside) return;
        // Preview the deletion. Re-entry rebuilds from the captured points.
        if (next.size()>drag.start.before.size()) next=drag.start.before;
        else next.eraseFrequency(i);
    } else {
        const EqPlot plot(frame,next);
        const auto [low,high]=next.frequencyRange(i);
        const int hz=p.x<=frame.left?low:p.x>=frame.right?high:std::lround(plot.frequency(p.x+drag.grab.x));
        next.setFrequency(i,std::clamp(hz,low,high));
        next[i]=eqGainAtY(plot.axes,p.y+drag.grab.y);
    }
    const bool changed=next!=lib_.gains;
    if (changed && !setBands(next)) return;
    if (!changed && drag.outside!=outside) refreshSurface(floating_.window!=nullptr);
    drag.outside=outside;
    eqSelected_=std::min(i,lib_.gains.size()-1);
}

void App::finishEqGesture(bool cancel) {
    if (!eqGesture_) return;
    const auto start=eqGesture_->start;
    eqGesture_.reset();
    pressed_={};
    if (GetCapture()==panelHost()) ReleaseCapture();
    if (cancel) restoreEqEdit(start);
    else if (start.album==lib_.activeId && lib_.gains==start.before) lib_.eqSource()=start.source;
    hover_=cursorHit();
    refresh();
}

namespace {
std::wstring responseLabel(double db) {
    return std::abs(db)<.05?L"0":decimalLabel(db,1,true);
}

bool intersects(Rect a,Rect b) {
    return a.left<b.right && b.left<a.right && a.top<b.bottom && b.top<a.bottom;
}

// Give the selected point first choice of a label position. Try both sides
// of the line before moving farther away in crowded sections of the plot.
Rect placeLabel(Rect area,std::span<const Point> points,std::span<const Point> trace,const EqSystemPlot& system,
                std::span<const Rect> labels,int index,float width,float height) {
    const auto p=points[index];
    Rect fallback{},clear{};
    for (float level:{0.f,.35f,.7f,1.1f,1.5f,2.f,2.5f,3.f}) {
        for (float dx:{0.f,-.45f,.45f,-1.f,1.f,-1.5f,1.5f}) for (float sign:{-1.f,1.f}) {
            const float x=std::clamp(p.x+dx*width,area.left+width/2,area.right-width/2);
            const float y=std::clamp(p.y+sign*(8+height/2+level*(height+2)),area.top+height/2,area.bottom-height/2);
            const auto candidate=box(x,y,width,height);
            if (std::any_of(labels.begin(),labels.end(),[&](Rect r){return intersects(candidate.inset(-1),r);})) continue;
            if (std::any_of(points.begin(),points.end(),[&](Point a){return candidate.inset(-5).contains(a);})) continue;
            if (!fallback.width()) fallback=candidate;
            const auto bounds=candidate.inset(-2);
            if (traceIntersects(trace,bounds)) continue;
            if (!clear.width()) clear=candidate;
            if (traceIntersects(system.magnitude,bounds) || traceIntersects(system.phase,bounds)) continue;
            return candidate;
        }
        if (clear.width() && level>=.7f) return clear;
    }
    return fallback;
}
}

void App::drawEqCurve() {
    using enum Control;
    const auto& t=palette();
    const auto& curve=lib_.gains;
    const auto frame=ui_.eqPlot;
    const EqPlot plot(frame,curve);
    const EqSystemPlot system(plot,player_.eqSampleRate(),player_.response(curve));
    const bool outside=eqGesture_ && eqGesture_->outside;
    const bool wide=ui_.wideCurve();
    const bool compact=frame.width()<350 || frame.height()<135;
    const int selected=std::clamp(eqSelected_,0,curve.size()-1);
    const int hot=!eqGesture_ && hover_.control==eqPoint && hover_.index<curve.size()?hover_.index:-1;
    const int focus=hot>=0?hot:selected;
    const int hz=curve.frequency(focus);
    const bool canAdd=curve.size()<Bands::maximum;
    const auto axes=plot.axes;
    const auto panel=ui_.panel;
    const Color responseInk=t.dark()?0xC4C4C4:0xA4A4A4;
    const Color scaleInk=t.dark()?responseInk:0x666666;
    constexpr float magnitudeWidth=1.5f,phaseWidth=1.9f;
    const float legendY=panel.top+(wide?27.f:82.f);
    float legendX=panel.left+(wide?87.f:10.f);
    const float available=(wide?ui_.eqModes[0].left:ui_.eqInterpolationTabs[0].left)-legendX;
    const bool full=available>=268;
    auto legend=[&](std::wstring_view name,LineStyle style) {
        const bool handle=style==LineStyle::solid,phase=style==LineStyle::dotted;
        const float stroke=full?16.f:10.f;
        const float width=full?(phase?80.f:94.f):std::min(76.f,available/3);
        const float weight=handle?2.f:phase?phaseWidth:magnitudeWidth;
        g_.line({legendX,legendY},{legendX+stroke,legendY},handle?t.accent:responseInk,weight,style);
        if (handle) g_.circle(legendX+stroke/2,legendY,3,t.accent);
        const auto ink=handle?t.accent:scaleInk;
        const float x=legendX+stroke+(full?4:2);
        if (width<56) {
            // Stack the two words beside each stroke on the narrowest panels.
            g_.text(name.substr(0,2),{x,legendY-12,legendX+width,legendY+1},10,ink,500);
            g_.text(name.substr(2),{x,legendY-1,legendX+width,legendY+12},10,ink,500);
        } else {
            std::wstring label(name);
            if (width>=76) label+=phase?L" °":L" dB";
            g_.text(label,{x,legendY-9,legendX+width,legendY+9},full?12.f:10.f,ink,500);
        }
        legendX+=width;
    };
    legend(L"设定增益",LineStyle::solid);
    legend(L"实际增益",LineStyle::dashed);
    legend(L"实际相移",LineStyle::dotted);
    if (wide && ui_.eqModes[0].left-legendX>186)
        g_.text(L"点击增益线添加，上下拖出删除",{legendX,legendY-10,ui_.eqModes[0].left-12,legendY+10},
                12,t.secondary,400,Align::right);
    g_.fill(frame,t.hover,9,.62f);
    g_.outline(frame,outside?t.error():t.rail,9);
    auto guide=[&](float db,bool label) {
        const float y=plot.y(db);
        g_.fill({frame.left+2,y-(db?.5f:.8f),frame.right-2,y+(db?.5f:.8f)},
                db?t.rail:t.secondary,0,db?.7f:.78f);
        if (label) g_.text(gainLabel(int(db)),
                {ui_.panel.left+2,y-8,frame.left-5,y+8},10,t.secondary,500,Align::right);
    };
    const float step=axes.height()*1.5f/plot.range;
    for (float sign:{-1.f,1.f}) {
        guide(sign*plot.range,true);
        guide(sign*6,step>=5.5f);
        guide(sign*3,step>=9.f);
    }
    guide(0,true);
    // Right-side ticks follow the legend order: dB first, then degrees.
    const float scaleRight=wide?ui_.eqBack.left:panel.right;
    const bool columns=scaleRight-frame.right>=70;
    for (int tick=-2;tick<=2;++tick) {
        if (!columns && tick%2 && axes.height()<125) continue;
        const float y=axes.cy()-tick*axes.height()/4;
        const auto db=gainLabel(tick*system.dbRange/2);
        const auto degrees=gainLabel(tick*system.phaseRange/2)+L"°";
        if (columns) {
            g_.text(db,{frame.right+3,y-8,frame.right+32,y+8},10.5f,scaleInk,500,center);
            g_.text(degrees,{frame.right+32,y-8,scaleRight-2,y+8},10.5f,scaleInk,500,center);
        } else {
            g_.text(db,{frame.right+2,y-12,scaleRight-1,y},9.5f,scaleInk,500,center);
            g_.text(degrees,{frame.right+2,y,scaleRight-1,y+12},9.5f,scaleInk,500,center);
        }
    }
    for (int f:{20,50,100,200,500,1000,2000,5000,10000,20000}) {
        const float x=plot.x(f);
        if (f!=20 && f!=20000) g_.fill({x-.5f,axes.top,x+.5f,axes.bottom},t.rail,0,.47f);
        if (f!=20 && f!=20000 && f!=1000 && frame.width()<193) continue;
        if (f!=20 && f!=100 && f!=1000 && f!=20000 && frame.width()<325) continue;
        if (frame.width()<420 && (f==50 || f==200 || f==2000 || f==10000)) continue;
        const auto label=f>=1000?std::to_wstring(f/1000)+L"k":std::to_wstring(f);
        g_.text(label,box(x,frame.bottom+12,36,18),10.5f,t.secondary,500,center);
    }
    const auto accent=outside?t.error():t.accent;
    g_.clip(frame);
    std::array<Point,Bands::maximum> handles{};
    auto anchors=std::span(handles).first(curve.size());
    for (int i=0;i<curve.size();++i) anchors[i]=plot.point(curve.frequency(i));
    const EqGainPath path(axes,anchors,plot.gain);
    // The FIR and its target often coincide. Paint the dashes over a
    // slightly wider gain stroke so both stay visible at the same dB.
    g_.fillPath(path.filled(),accent,.18f);
    g_.path(system.phase,responseInk,phaseWidth,LineStyle::dotted);
    g_.path(path.trace(),accent,2.4f);
    g_.path(system.magnitude,responseInk,magnitudeWidth,LineStyle::dashed);
    if (!outside) {
        const auto p=anchors[focus];
        g_.fill({p.x-.6f,axes.top,p.x+.6f,axes.bottom},t.accent,0,.32f);
    }
    std::array<Rect,Bands::maximum> labels{};
    int used=0;
    for (int k=0;k<curve.size();++k) {
        const int i=k==0?focus:k<=focus?k-1:k;
        const auto a=anchors[i];
        const int frequencyHz=curve.frequency(i);
        const auto frequency=compact && frequencyHz%1000==0?
            std::to_wstring(frequencyHz/1000)+L"k":std::to_wstring(frequencyHz);
        const auto value=gainLabel(curve[i]);
        const bool active=i==focus && !outside;
        const float width=compact?5+5.f*std::max(frequency.size(),value.size()):53.f;
        const auto label=placeLabel(frame.inset(2),anchors,path.trace(),system,std::span(labels).first(used),
                                    i,width,compact?19.f:29.f);
        if (label.width()<=0) continue;
        labels[used++]=label;
        const auto color=active?t.accent:t.ink;
        const Point end{std::clamp(a.x,label.left+4,label.right-4),a.y<label.cy()?label.top:label.bottom};
        if (std::abs(end.y-a.y)>10 || std::abs(end.x-a.x)>6) g_.line(a,end,active?t.accent:t.secondary,1);
        g_.fill(label,active?t.light:t.paper,5,.94f);
        const float font=compact?9.f:10.5f;
        g_.text(frequency+(compact?L"":L" Hz"),{label.left,label.top,label.right,label.cy()},
                font,color,600,center);
        g_.text(value+(compact?L"":L" dB"),{label.left,label.cy(),label.right,label.bottom},
                font,active?color:t.secondary,500,center);
    }
    for (int k=0;k<curve.size();++k) {
        const int i=k+1==curve.size()?focus:k>=focus?k+1:k;
        const auto p=anchors[i];
        const bool active=!outside && (i==hot || i==selected);
        if (active) g_.circle(p.x,p.y,9,t.accent,.21f);
        g_.circle(p.x,p.y,active?5.6f:4.6f,accent);
        g_.circle(p.x,p.y,active?2.8f:2.4f,active?onAccent():t.paper);
    }
    if (hover_.control==eqInsert && !eqGesture_ && canAdd) {
        const auto p=plot.point(hover_.index);
        g_.circle(p.x,p.y,7,t.accent);
        g_.line({p.x-3,p.y},{p.x+3,p.y},onAccent());
        g_.line({p.x,p.y-3},{p.x,p.y+3},onAccent());
    }
    if (outside) {
        const auto badge=box(frame.cx(),frame.cy(),std::min(132.f,frame.width()-6),27);
        g_.fill(badge,t.paper,7);
        g_.text(eqGesture_->base.size()>Bands::minimum?L"松开删除频点":L"至少保留 3 个频点",
                badge,12,t.error(),600,center);
    }
    g_.unclip();

    const auto left=ui_.eqBack,right=ui_.eqForward;
    const float mid=(left.cx()+right.cx())/2;
    auto arrow=[&](Rect r,Control id,float sign) {
        const auto x=r.cx(),y=r.cy();
        if (hover_.control==id) g_.fill(r,t.light,7);
        g_.path({{x-2*sign,y-4},{x+2*sign,y},{x-2*sign,y+4}},t.accent,1.7f);
    };
    arrow(left,eqLeft,-1);
    arrow(right,eqRight,1);
    const auto gain=gainLabel(curve[focus])+L" dB";
    if (wide) {
        g_.text(std::to_wstring(focus+1)+L" / "+std::to_wstring(curve.size()),{left.right,left.top,right.left,left.bottom},
                13,t.ink,600,center);
        const float room=ui_.eqInterpolationTabs[0].top-left.bottom;
        const bool details=room>=80 && hz<=system.maxHz;
        if (room<39)
            g_.text(std::to_wstring(hz)+L" Hz · "+gain,box(mid,left.bottom+room/2,124,18),11,t.accent,500,center);
        else {
            g_.text(std::to_wstring(hz)+L" Hz",box(mid,left.bottom+room*(details?.17f:.27f),124,22),
                    room<90?14.f:18.f,t.accent,600,center);
            g_.text(L"设定增益  "+gain,box(mid,left.bottom+room*(details?.42f:.74f),124,18),12,t.ink,500,center);
        }
        if (details) {
            const auto total=system.response.at(hz);
            g_.text(L"实际增益  "+responseLabel(total.db)+L" dB",box(mid,left.bottom+room*.64f,124,18),
                    12,scaleInk,500,center);
            g_.text(L"实际相移  "+responseLabel(total.degrees)+L"°",box(mid,left.bottom+room*.85f,124,18),
                    12,scaleInk,500,center);
        }
    } else {
        g_.text(std::to_wstring(hz)+L" Hz · "+gain,{left.right,left.top,right.left,left.bottom},
                ui_.panel.width()<235?10.f:12.f,t.accent,600,center);
    }
}
