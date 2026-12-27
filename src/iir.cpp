#include "sound.h"
#include <cmath>
#include <numbers>

namespace {
// Gain and log bandwidth per section plus a common gain. Fit in dB, where
// cascaded responses add. A small diagonal penalty keeps nearly coincident
// centres from generating large cancelling boosts and cuts.
constexpr int maxTerms=2*Bands::maximum+1;
using Row=std::array<double,maxTerms>;
struct Observation {
    Row distance{};
    double target{},weight{};
};

Row solve(std::array<Row,maxTerms>& normal,Row rhs,int n) {
    // The damped normal matrix is positive definite.
    for (int i=0;i<n;++i) {
        for (int j=i+1;j<n;++j) {
            const double factor=normal[i][j]/normal[i][i];
            for (int k=j;k<n;++k) normal[j][k]-=factor*normal[i][k];
            rhs[j]-=factor*rhs[i];
        }
    }
    for (int i=n-1;i>=0;--i) {
        for (int j=i+1;j<n;++j) rhs[i]-=normal[i][j]*rhs[j];
        rhs[i]/=normal[i][i];
    }
    return rhs;
}
}

IirSettings designIir(const Bands& curve,unsigned sampleRate) {
    IirSettings out;
    if (curve.mode==EqMode::minimumPhaseFir) return out;
    const double rate=sampleRate?sampleRate:48000;
    const double radians=2*std::numbers::pi/rate;
    int n=0;
    for (int i=0;i<curve.size();++i) {
        const int hz=curve.frequency(i);
        if (curve.mode==EqMode::cascade) {
            out.sections[i]={hz,curve.bandwidth(),std::pow(10.,curve[i]/20.)};
        } else if (hz<rate*.5) {
            out.sections[n++]={hz,curve.bandwidth(),1};
        }
    }
    if (curve.mode==EqMode::cascade || curve.neutral()) return out;
    if (!n || std::all_of(curve.begin(),curve.end(),[&](int db){return db==curve[0];})) {
        out.scale=std::pow(10.,curve[0]/20.);
        return out;
    }

    Row width{},cosine{},sine{};
    for (int i=0;i<n;++i) {
        const double hz=curve.frequency(i);
        const double lo=i?std::log(hz/curve.frequency(i-1)):std::log(curve.frequency(1)/hz);
        const double hi=i+1<curve.size()?std::log(curve.frequency(i+1)/hz):lo;
        // Measure spacing on the bilinear frequency axis. Close neighbours
        // need narrower peaks, especially at the edges of a custom layout.
        sine[i]=std::sin(radians*hz);
        cosine[i]=std::cos(radians*hz);
        width[i]=std::clamp(.62*std::sqrt(lo*hi)*radians*hz/sine[i],.1,2.);
    }
    constexpr int samples=81;
    std::array<Observation,samples+Bands::maximum> rows{};
    const GainCurve target(curve);
    auto observe=[&](int index,double hz,double weight) {
        auto& row=rows[index];
        row.target=target.at(hz);
        row.weight=weight;
        const double c=std::cos(hz*radians),s=std::sin(hz*radians);
        for (int i=0;i<n;++i) {
            const double d=(c-cosine[i])/(s*sine[i]);
            row.distance[i]=d*d;
        }
    };
    const double top=std::min<double>(Bands::maxHz,rate*.4999);
    for (int k=0;k<samples;++k)
        observe(k,Bands::minHz*std::pow(top/Bands::minHz,double(k)/(samples-1)),1);
    for (int i=0;i<n;++i) observe(samples+i,curve.frequency(i),15);

    Row db{};
    const int terms=2*n+1;
    IirSettings best=out;
    double bestCost=1e30;
    for (int iteration=0;iteration<12;++iteration) {
        Row num{},den{},rhs{};
        std::array<bool,Bands::maximum> limited{};
        for (int i=0;i<n;++i) {
            auto& band=out.sections[i];
            band.gain=std::pow(10.,db[i]/20.);
            // Balance boost and cut widths while staying within the native
            // EQ's range. The derivative must include this width change.
            const double w=width[i]*std::pow(10.,db[n+1+i]/20.)/std::sqrt(band.gain);
            band.width=std::clamp(w,.1,2.);
            limited[i]=w!=band.width;
            den[i]=band.width*band.width;
            num[i]=den[i]*band.gain*band.gain;
        }
        out.scale=std::pow(10.,db[n]/20.);
        double cost=0;
        std::array<Row,maxTerms> normal{};
        for (int k=0;k<samples+n;++k) {
            const auto& row=rows[k];
            Row slope{};
            slope[n]=1;
            double power=1;
            for (int i=0;i<n;++i) {
                const double a=row.distance[i]+num[i],b=row.distance[i]+den[i];
                power*=a/b;
                slope[i]=limited[i]?num[i]/a:.5*(num[i]/a+den[i]/b);
                slope[n+1+i]=limited[i]?0:num[i]/a-den[i]/b;
            }
            const double error=row.target-db[n]-10*std::log10(power);
            cost+=row.weight*error*error;
            for (int i=0;i<terms;++i) {
                const double s=row.weight*slope[i];
                rhs[i]+=s*error;
                for (int j=i;j<terms;++j) normal[i][j]+=s*slope[j];
            }
        }
        for (int i=0;i<terms;++i) {
            const double penalty=i<n?.04:i==n?0.:.02;
            cost+=penalty*db[i]*db[i];
            normal[i][i]+=.12+penalty;
            rhs[i]-=penalty*db[i];
        }
        if (cost<bestCost) {
            best=out;
            bestCost=cost;
        }
        const auto step=solve(normal,rhs,terms);
        double change=0;
        for (int i=0;i<terms;++i) {
            const double bound=i<n?17.9:12.;
            const double next=std::clamp(db[i]+std::clamp(step[i],-6.,6.),-bound,bound);
            change=std::max(change,std::abs(next-db[i]));
            db[i]=next;
        }
        if (change<.001) break;
    }
    return best;
}
