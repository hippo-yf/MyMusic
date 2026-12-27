#include "time_stretch.h"
#include "sound.h"
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {
void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::vector<float> render(TimeStretch& stretch,std::span<const float> source,unsigned channels,double speed) {
    stretch.reset();
    std::vector<float> result,output(stretch.hop()*channels);
    const auto frames=source.size()/channels;
    size_t cursor=0;
    while (cursor<frames) {
        const auto first=cursor-std::min(cursor,stretch.history());
        const auto end=std::min(frames,cursor+stretch.lookahead());
        auto block=source.subspan(first*channels,(end-first)*channels);
        auto [consumed,produced]=stretch.process(block,cursor-first,speed,output);
        require(consumed && produced && produced<=stretch.hop(),"valid grain lengths");
        cursor+=consumed;
        result.insert(result.end(),output.begin(),output.begin()+produced*channels);
    }
    require(cursor==frames && std::abs(double(result.size()/channels)-frames/speed)<=2,
            "source consumed exactly and tempo accurate to two frames");
    return result;
}

void tone(unsigned rate,unsigned channels,double hz) {
    TimeStretch stretch(rate,channels,std::min<size_t>(rate/10,16384/channels));
    std::vector<float> input((rate*2+73)*channels);
    for (size_t i=0;i<input.size();i+=channels) {
        input[i]=float(.7*std::sin(2*std::numbers::pi*hz*(i/channels)/rate));
        if (channels==2) input[i+1]=-input[i];
    }
    for (const double speed:{minRate,.5,.99,1.01,1.37,2.,maxRate}) {
        const auto samples=render(stretch,input,channels,speed);
        const auto frames=samples.size()/channels;
        double power=0;
        size_t first=0,last=0,crossings=0;
        for (size_t i=0;i<frames;++i) {
            const float x=samples[i*channels];
            require(std::isfinite(x) && std::abs(x)<.701,"finite output without overshoot");
            if (channels==2) require(x==-samples[i*channels+1],"inter-channel phase");
            power+=x*x;
            if (i && x>0 && samples[(i-1)*channels]<=0) {
                if (!crossings++) first=i;
                last=i;
            }
        }
        const double measured=double(crossings-1)*rate/(last-first);
        std::cout<<rate<<" Hz, "<<speed<<"x: "<<hz<<" -> "<<measured<<" Hz\n";
        require(std::abs(measured-hz)<hz*.003 && power/frames>.22,"pitch and level at arbitrary tempo");
    }
}
}

void harmonics() {
    constexpr unsigned rate=48000;
    const double angle=2*std::numbers::pi/rate;
    const std::array<double,3> peaks{220,550,1320};
    TimeStretch stretch(rate,1,rate/10);
    std::vector<float> source(rate*2);
    for (size_t i=0;i<source.size();++i)
        for (auto hz:peaks) source[i]+=float(.25*std::sin(angle*hz*i));
    for (double speed:{.5,1.37,2.,3.}) {
        auto audio=render(stretch,source,1,speed);
        for (auto hz:peaks) {
            // Project 100 ms windows onto the original three harmonics.
            constexpr size_t window=rate/10;
            double sum=0;
            for (size_t first=0;first+window<=audio.size();first+=window) {
                double x=0,y=0;
                for (size_t j=0;j<window;++j) {
                    x+=audio[first+j]*std::cos(angle*hz*j);
                    y+=audio[first+j]*std::sin(angle*hz*j);
                }
                sum+=2*std::hypot(x,y)/window;
            }
            const double amplitude=sum/(audio.size()/window);
            std::cout<<speed<<"x, "<<hz<<" Hz amplitude "<<amplitude<<"\n";
            require(amplitude>.225 && amplitude<.275,"simultaneous spectral peaks stay in their original bands");
        }
    }
}

int main() try {
    harmonics();
    tone(44100,1,220);
    tone(48000,2,440);
    tone(96000,2,1379);
    tone(48000,1,4000);
    tone(48000,2,41.2);
    TimeStretch stretch(48000,2,4800);
    for (size_t frames:{1,2,51,717,1151,1152,1153,3481,9999}) {
        std::vector<float> signal(2*frames,.25f);
        for (double speed:{minRate,.87,1.8,maxRate}) {
            const auto out=render(stretch,signal,2,speed);
            require(std::all_of(out.begin(),out.end(),[](float x){return x==.25f;}),"short clip or tail");
        }
        std::fill(signal.begin(),signal.end(),0.f);
        auto silent=render(stretch,signal,2,.5);
        require(std::all_of(silent.begin(),silent.end(),[](float x){return !x;}),"reset clears overlap");
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
