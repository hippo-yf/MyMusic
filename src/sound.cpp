#include "sound.h"
#include "fir.h"
#include <cmath>
#include <numbers>

const Bands::Frequencies& Bands::frequencies() const {
    // Nominal centres in Hz. Keep the original eight-band layout exactly.
    static constexpr Frequencies centers[]{
        {80,1000,10000},
        {63,400,2500,12500},
        {63,250,1000,4000,16000},
        {50,160,500,1600,5000,16000},
        {40,100,315,800,2000,5000,16000},
        {31,80,200,500,1250,3150,8000,16000},
        {31,63,160,315,800,1600,3150,8000,16000},
        {31,63,125,250,500,1000,2000,4000,8000,16000},
        {31,63,100,200,400,630,1250,2500,5000,8000,16000},
        {31,50,100,160,315,500,1000,1600,3150,5000,10000,16000}
    };
    static_assert(std::size(centers)==maximum-minimum+1);
    return custom_?*custom_:centers[count_-minimum];
}

std::pair<int,int> Bands::frequencyRange(int index) const {
    if (index<0 || index>=count_) return {1,0};
    return {index?frequency(index-1)+1:minHz,index+1<count_?frequency(index+1)-1:maxHz};
}

bool Bands::setFrequency(int index,int hz) {
    const auto [low,high]=frequencyRange(index);
    if (hz<low || hz>high) return false;
    auto values=frequencies();
    values[index]=hz;
    return setFrequencies(values);
}

bool Bands::setFrequencies(Frequencies hz) {
    // Validate the whole saved layout before replacing any of its neighbours.
    for (int i=0;i<count_;++i)
        if (hz[i]<minHz || hz[i]>maxHz || (i && hz[i]<=hz[i-1])) return false;
    std::fill(hz.begin()+count_,hz.end(),0);
    custom_.reset();
    if (hz!=frequencies()) custom_=hz;
    return true;
}

int Bands::insertFrequency(int hz) {
    if (count_==maximum || hz<minHz || hz>maxHz) return -1;
    auto values=frequencies();
    auto at=std::lower_bound(values.begin(),values.begin()+count_,hz);
    if (at!=values.begin()+count_ && *at==hz) return -1;
    const int index=static_cast<int>(at-values.begin());
    const int gain=std::lround(gainAt(hz));
    std::move_backward(at,values.begin()+count_,values.begin()+count_+1);
    *at=hz;
    std::move_backward(begin()+index,end(),end()+1);
    db_[index]=gain;
    ++count_;
    setFrequencies(values);
    return index;
}

bool Bands::eraseFrequency(int index) {
    if (count_==minimum || index<0 || index>=count_) return false;
    auto values=frequencies();
    std::move(values.begin()+index+1,values.begin()+count_,values.begin()+index);
    std::move(begin()+index+1,end(),begin()+index);
    db_[--count_]=0;
    setFrequencies(values);
    return true;
}

int Bands::gapFrequency() const {
    // The widest visible gap is the widest ratio on a logarithmic axis.
    int result=0;
    double widest=0;
    for (int i=0;i<=count_;++i) {
        const int lo=i?frequency(i-1):minHz;
        const int hi=i<count_?frequency(i):maxHz;
        const double ratio=double(hi)/lo;
        if (hi-lo>1 && ratio>widest) {
            widest=ratio;
            result=std::lround(std::sqrt(double(lo)*hi));
        }
    }
    return result;
}

EqResponse::EqResponse(const Bands& curve,unsigned sampleRate)
    :radians_(2*std::numbers::pi/(sampleRate?sampleRate:48000)) {
    if (curve.mode==EqMode::minimumPhaseFir) {
        fir_=designFir(curve,sampleRate);
        return;
    }
    const auto settings=designIir(curve,sampleRate);
    scale_=settings.scale;
    for (const auto& section:settings.sections) {
        if (section.gain==1) continue;
        const double angle=section.hz*radians_;
        filters_[count_++]={std::cos(angle),section.width*std::sin(angle),section.gain};
    }
}

EqResponse::Sample EqResponse::at(double hz) const {
    if (fir_) return fir_->response(hz);
    // Each section is (d + j*gain*b) / (d + j*b). Summing the individual
    // angles avoids phase jumps at +/-180 degrees in a cascade.
    const double c=std::cos(hz*radians_),s=std::sin(hz*radians_);
    double power=scale_*scale_,phase=0;
    for (int i=0;i<count_;++i) {
        const auto& band=filters_[i];
        const double d=c-band.cosine;
        const double b=band.alpha*s,a=band.gain*b;
        if (d==0 && b==0) continue;
        power*=(d*d+a*a)/(d*d+b*b);
        phase+=std::atan2(d*(a-b),d*d+a*b);
    }
    return {10*std::log10(power),phase*180/std::numbers::pi};
}

GainCurve::GainCurve(const Bands& bands):bands_(bands) {
    const auto& hz=bands.frequencies();
    for (int i=0;i+1<bands.size();++i) widths_[i]=std::log(double(hz[i+1])/hz[i]);
    if (!bands.cubicSpline) return;
    // Natural cubic spline: zero second derivative at both endpoints.
    // Solve the tridiagonal system once for all the samples in this plot.
    std::array<double,Bands::maximum> upper{};
    for (int i=1;i+1<bands.size();++i) {
        const double a=widths_[i-1],b=widths_[i];
        const double change=(bands[i+1]-bands[i])/b-(bands[i]-bands[i-1])/a;
        const double diagonal=2*(a+b)-a*upper[i-1];
        upper[i]=b/diagonal;
        second_[i]=(6*change-a*second_[i-1])/diagonal;
    }
    for (int i=bands.size()-2;i>0;--i) second_[i]-=upper[i]*second_[i+1];
}

double GainCurve::between(int lower,double t) const {
    const double linear=std::lerp(double(bands_[lower]),double(bands_[lower+1]),t);
    if (!bands_.cubicSpline) return linear;
    const double s=1-t,h=widths_[lower];
    const double bend=(s*s*s-s)*second_[lower]+(t*t*t-t)*second_[lower+1];
    return std::clamp(linear+h*h*bend/6,-12.,12.);
}

double GainCurve::at(double hz) const {
    const auto& centers=bands_.frequencies();
    int hi=0;
    while (hi<bands_.size() && centers[hi]<hz) ++hi;
    if (hi==bands_.size()) return bands_[hi-1];
    if (!hi || centers[hi]==hz) return bands_[hi];
    return between(hi-1,std::log(hz/centers[hi-1])/widths_[hi-1]);
}

double Bands::gainAt(double hz) const {
    return GainCurve(*this).at(hz);
}

Bands Bands::resample(int count) const {
    auto result=flat(count);
    if (result.size()==count_) return *this;
    result.cubicSpline=cubicSpline;
    result.mode=mode;
    const GainCurve curve(*this);
    for (int i=0;i<result.size();++i)
        result[i]=std::lround(curve.at(result.frequency(i)));
    return result;
}
