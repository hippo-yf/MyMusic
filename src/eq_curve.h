#pragma once
#include "graphics.h"
#include "sound.h"

int eqGainAtY(Rect rail,float y);

// One log-frequency transform for painting, hit tests and captured drags.
struct EqPlot {
    EqPlot(Rect frame,const Bands& curve):axes(frame.inset(6)),bands(curve),gain(curve) {}
    Rect axes;
    const Bands& bands;
    GainCurve gain;
    static constexpr float range=12;
    double frequency(float x) const;
    float x(double hz) const;
    static float gainY(Rect rail,double db) { return rail.cy()-static_cast<float>(db)*rail.height()/(2*range); }
    float y(double db) const { return gainY(axes,db); }
    Point point(double hz) const { return {x(hz),y(gain.at(hz))}; }
};

// The slider row and the log-frequency chart use different horizontal spacing.
// Both sample each interval at the same fractions of its log-frequency span.
class EqGainPath {
public:
    EqGainPath(Rect axes,std::span<const Point> anchors,const GainCurve& gain);
    std::span<const Point> filled() const { return std::span(vertices_).first(count_); }
    std::span<const Point> trace() const { return filled().subspan(1,count_-2); }
    std::span<const Point> betweenAnchors() const { return filled().subspan(2,count_-4); }
private:
    static constexpr int subdivisions=32;
    std::array<Point,(Bands::maximum-1)*subdivisions+5> vertices_{};
    size_t count_{};
};

// Read-only traces share the frequency axis, independently of editable gains.
struct EqSystemPlot {
    EqSystemPlot(const EqPlot& plot,unsigned rate):EqSystemPlot(plot,rate,EqResponse(plot.bands,rate)) {}
    EqSystemPlot(const EqPlot& plot,unsigned rate,EqResponse applied);
    EqResponse response;
    double maxHz;
    int dbRange,phaseRange;
    std::array<Point,129> magnitude,phase;
};
