#include "spectrum.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace spectrum {
Analyzer::Analyzer(unsigned rate,unsigned channels)
    :channels_(channels),hop_(std::max(1u,(rate+20)/40)),
     size_(std::bit_ceil(std::clamp(rate/16,512u,8192u))),
     audio_(size_),fft_(size_),roots_(size_/2),hann_(size_),reverse_(size_),bucket_(size_/2+1) {
    if (!rate || !channels) throw std::invalid_argument("invalid spectrum format");
    batch_.reserve(10);
    // Short-time Fourier transform with a periodic Hann window. Correct
    // the power by the window's energy so levels agree across FFT sizes.
    double windowEnergy=0.;
    const float delta=2*std::numbers::pi_v<float>/size_;
    for (unsigned i=0;i<size_;++i) {
        hann_[i]=.5f-.5f*std::cos(delta*i);
        windowEnergy+=static_cast<double>(hann_[i])*hann_[i];
        reverse_[i]=(reverse_[i/2]>>1) | ((i&1)*(size_/2));
        if (i<size_/2) roots_[i]=std::polar(1.f,-delta*i);
    }
    normalization_=static_cast<float>(1./(size_*windowEnergy*(channels_>1?2.:1.)));
    // Nearly linear near DC and logarithmic through the midrange and treble.
    const auto upper=std::min(20000.,rate*.5);
    const auto scale=Slice{}.power.size()/std::log1p(upper/65.);
    for (unsigned i=1;i<=size_/2;++i) {
        double hz=static_cast<double>(i)*rate/size_;
        bucket_[i]=static_cast<unsigned>(std::log1p(hz/65.)*scale);
    }
    reset(0);
}

void Analyzer::reset(uint64_t first) {
    std::fill(audio_.begin(),audio_.end(),Complex{});
    cursor_=0;
    until_=size_/2;
    center_=first;
}

void Analyzer::transform(Slice& out) {
    const auto mask=size_-1;
    for (unsigned i=0;i<size_;++i)
        fft_[reverse_[i]]=audio_[(cursor_+i)&mask]*hann_[i];
    for (unsigned half=1;half<size_;half*=2) {
        const unsigned stride=size_/(2*half);
        for (unsigned base=0;base<size_;base+=2*half) {
            for (unsigned j=0;j<half;++j) {
                auto& a=fft_[base+j];
                auto& b=fft_[base+j+half];
                const auto rotated=b*roots_[j*stride];
                b=a-rotated;
                a+=rotated;
            }
        }
    }
    // Left and right occupy the real and imaginary components. Summing
    // mirrored bin powers removes the cross term, even for inverted stereo.
    out.frame=center_;
    for (unsigned i=1;i<size_/2 && bucket_[i]<out.power.size();++i)
        out.power[bucket_[i]]+=(std::norm(fft_[i])+std::norm(fft_[size_-i]))*normalization_;
}

void Analyzer::append(Complex value) {
    audio_[cursor_]=value;
    cursor_=(cursor_+1)&(size_-1);
    if (--until_==0) {
        transform(batch_.emplace_back());
        center_+=hop_;
        until_=hop_;
    }
}

std::span<const Slice> Analyzer::push(std::span<const float> samples,bool last) {
    batch_.clear();
    for (size_t i=0;i+channels_<=samples.size();i+=channels_) {
        float left=samples[i],right=channels_>1?samples[i+1]:0.f;
        if (channels_>2) {
            for (unsigned c=2;c<channels_;++c)
                (c%2?right:left)+=samples[i+c];
            left/=(channels_+1)/2;
            right/=channels_/2;
        }
        append({left,right});
    }
    // Window centers, not the times at which the windows filled, identify
    // playback positions. Zero padding also covers very short tracks.
    if (last) for (unsigned i=0;i<size_/2;++i) append({});
    return batch_;
}

void Timeline::add(std::span<const Slice> samples) {
    for (const auto& slice:samples) {
        slices_[next_]=slice;
        next_=(next_+1)%slices_.size();
        count_=std::min(slices_.size(),count_+1);
    }
}

Levels Timeline::at(uint64_t frame,int bands,Marker* marker) const {
    Levels levels{};
    if (marker) *marker={};
    if (bands<minimum || bands>maximum) return levels;
    const Slice* later=nullptr;
    for (size_t i=0;i<count_;++i) {
        const auto& s=slices_[(next_+slices_.size()-i-1)%slices_.size()];
        if (frame<s.frame) {later=&s;continue;}
        const auto blend=later?static_cast<float>(frame-s.frame)/(later->frame-s.frame):0.f;
        for (size_t j=0;j<s.power.size();++j) {
            float power=later?std::lerp(s.power[j],later->power[j],blend):s.power[j];
            if (!std::isfinite(power)) continue;
            levels[j*bands/s.power.size()]+=power;
            // Group the same FFT snapshot before converting to dB. The
            // four playlist bars are independent of the main band count.
            if (marker) (*marker)[j*marker->size()/s.power.size()]+=power;
        }
        auto normalize=[](float power) {
            const float db=10*std::log10(std::max(power,1.e-8f));
            return std::clamp((db+72)/66,0.f,1.f);
        };
        for (int j=0;j<bands;++j) levels[j]=normalize(levels[j]);
        if (marker) for (auto& value:*marker) value=normalize(value);
        break;
    }
    return levels;
}

void Display::update(const Levels& target,float seconds) {
    const float attack=1-std::exp(-seconds/.024f);
    const float release=1-std::exp(-seconds/.135f);
    float loudest=0;
    for (size_t i=0;i<bars.size();++i) {
        bars[i]+=(target[i]-bars[i])*(target[i]>bars[i]?attack:release);
        if (bars[i]<.001f) bars[i]=0;
        loudest=std::max(loudest,bars[i]);
        // Hold the peak briefly, then fall with constant acceleration.
        // Distances are fractions of the available height, time in seconds.
        if (bars[i]>=peaks[i]) {
            peaks[i]=bars[i];
            velocity[i]=0;
            hold[i]=.085f;
        } else {
            const float dt=std::max(0.f,seconds-hold[i]);
            hold[i]=std::max(0.f,hold[i]-seconds);
            constexpr float gravity=5.8f;
            peaks[i]=std::max(bars[i],peaks[i]-dt*(velocity[i]+.5f*gravity*dt));
            velocity[i]=peaks[i]>bars[i]?velocity[i]+gravity*dt:0.f;
        }
    }
    if (loudest>0) {
        phase+=seconds*(.085f+.105f*loudest);
        phase-=std::floor(phase);
    }
}
}
