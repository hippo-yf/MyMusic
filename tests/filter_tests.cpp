#include "fir.h"
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {
void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void testFit() {
    Bands flat{3,3,3,3,3,3,3,3};
    require(flat.mode==EqMode::fittedIir,"default fitted IIR");
    auto legacy=flat;
    legacy.mode=EqMode::cascade;
    require(std::abs(EqResponse(legacy,48000).db(500)-8.33)<.02,"preserve original overlap");
    for (auto mode:{EqMode::fittedIir,EqMode::minimumPhaseFir}) {
        flat.mode=mode;
        const EqResponse response(flat,48000);
        for (int hz:{20,31,500,630,3150,20000}) {
            auto s=response.at(hz);
            require(std::abs(s.db-3)<.001 && std::abs(s.degrees)<.001,"constant target is a single gain");
        }
        Bands peak{0,10,0};
        peak.mode=mode;
        require(peak.setFrequencies({100,400,1600}),"custom centres");
        double linear=EqResponse(peak,48000).db(200);
        peak.cubicSpline=true;
        double spline=EqResponse(peak,48000).db(200);
        std::cout<<"midpoint in mode "<<int(mode)<<": linear="<<linear<<" spline="<<spline<<'\n';
        require(spline>linear+1 && std::abs(spline-6.875)<.3 && std::abs(linear-5)<.3,
                "both interpolations affect the implemented filter");
        require(peak.resample(10).mode==mode,"resampling preserves filter");
    }
    for (int rate:{44100,48000,96000}) {
        double fitted=0,cascaded=0,fir=0,peakError=0;
        int n=0;
        for (const auto& preset:presets) for (bool cubic:{false,true}) {
            auto curve=preset.gains;
            curve.cubicSpline=cubic;
            const EqResponse adjusted(curve,rate);
            curve.mode=EqMode::cascade;
            const EqResponse original(curve,rate);
            curve.mode=EqMode::minimumPhaseFir;
            const EqResponse convolved(curve,rate);
            for (int i=0;i<curve.size();++i) {
                double hz=curve.frequency(i);
                peakError=std::max(peakError,std::abs(adjusted.db(hz)-curve[i]));
            }
            for (int i=0;i<=128;++i) {
                const double hz=20*std::pow(1000.,i/128.);
                auto target=curve.gainAt(hz);
                fitted+=std::pow(adjusted.db(hz)-target,2.);
                cascaded+=std::pow(original.db(hz)-target,2.);
                fir+=std::pow(convolved.db(hz)-target,2.);
                ++n;
            }
        }
        std::cout<<rate<<" Hz preset RMS error: cascade="<<std::sqrt(cascaded/n)
                 <<" fitted="<<std::sqrt(fitted/n)<<" FIR="<<std::sqrt(fir/n)
                 <<" max IIR anchor error="<<peakError<<" dB\n";
        require(fitted<cascaded*.1 && std::sqrt(fitted/n)<.25 && peakError<.5,
                "inverse fit reduces error at anchors and along the target");
        require(std::sqrt(fir/n)<.08,"FIR follows preset targets");
    }
    Bands dense{-12,12,-12,12,-12,12};
    require(dense.setFrequencies({20,21,22,23,19999,20000}),"dense edge layout");
    dense.cubicSpline=true;
    for (auto mode:{EqMode::fittedIir,EqMode::minimumPhaseFir}) for (unsigned rate:{8000,32000,48000,192000}) {
        dense.mode=mode;
        const EqResponse response(dense,rate);
        for (int i=0;i<=100;++i) {
            auto s=response.at(i*rate/200.);
            require(std::isfinite(s.db) && std::isfinite(s.degrees),"finite response near singular controls");
        }
    }
}

void testImpulse() {
    Bands curve{-4,5,0,-3,2,4,-2,1};
    curve.mode=EqMode::minimumPhaseFir;
    curve.cubicSpline=true;
    constexpr unsigned rate=48000,channels=3;
    const auto kernel=designFir(curve,rate);
    const EqResponse shown(curve,rate);
    FirConvolver filter;
    // An impulse crosses hundreds of non-aligned audio fragments. Capture
    // the real output independently of the FFT used to draw the response.
    std::vector<float> data(16384*channels);
    data[0]=1;
    data[2]=-.5f;
    size_t offset=0;
    while (offset<data.size()) {
        const auto count=std::min(data.size()-offset,(offset%787+1)*channels);
        filter.process(std::span(data).subspan(offset,count),channels,kernel);
        offset+=count;
    }
    double energy=0;
    for (size_t i=0;i<data.size();i+=channels) {
        energy+=data[i]*data[i];
        require(std::abs(data[i+1])<1.e-6 && std::abs(data[i+2]+.5*data[i])<1.e-6,
                "no crosstalk in a stereo pair or unpaired channel");
    }
    require(data.front()>0 && data.front()*data.front()>.7*energy,"minimum phase concentrates energy at onset");
    for (double hz:{20.,31.,79.,200.,365.5,500.,2600.,15500.,19999.}) {
        std::complex<double> measured{};
        for (size_t i=0;i<data.size()/channels;++i)
            measured+=double(data[i*channels])*std::polar(1.,-2*std::numbers::pi*hz*i/rate);
        const auto s=shown.at(hz);
        const double db=20*std::log10(std::abs(measured)),degrees=std::arg(measured)*180/std::numbers::pi;
        std::cout<<hz<<" Hz FIR output "<<db<<" dB "<<degrees<<" degrees, chart "
                 <<s.db<<" dB "<<s.degrees<<" degrees\n";
        require(std::abs(db-s.db)<.05 && std::abs(degrees-s.degrees)<.3,"measured FIR matches chart");
    }
    // A kernel edit must retain the old input history. One block later the
    // output must match an uninterrupted run of the new filter.
    auto other=curve;
    other[3]=11;
    auto next=designFir(other,rate);
    FirConvolver reference;
    std::vector<float> tone(4096,1.f),expected=tone;
    filter.process(std::span(tone).first(2048),1,kernel);
    filter.process(std::span(tone).subspan(2048),1,next);
    reference.process(expected,1,next);
    for (size_t i=2304;i<tone.size();++i)
        require(std::abs(tone[i]-expected[i])<1.e-5,"live edit keeps convolution history");
    auto neutral=Bands{};
    neutral.mode=EqMode::minimumPhaseFir;
    const auto before=tone;
    filter.process(tone,1,designFir(neutral,rate));
    require(before==tone,"flat FIR bypasses exactly");
}
}

int main() {
    try {
        testFit();
        testImpulse();
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
