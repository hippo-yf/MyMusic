#include "time_stretch.h"
#include <algorithm>
#include <cmath>

TimeStretch::TimeStretch(unsigned sampleRate,unsigned channels,size_t blockFrames)
    :channels_(channels),
     hop_(std::max<size_t>(1,std::min<size_t>(sampleRate*24ull/1000,blockFrames/2))),
     overlap_(hop_/2),search_(hop_),step_(std::max(1u,sampleRate/48000)) {}

void TimeStretch::reset() {
    fraction_=0;
    tail_.clear();
}

size_t TimeStretch::align(std::span<const float> input,size_t center,size_t last) const {
    if (tail_.empty() || !search_) return center;
    const size_t lo=center-std::min(center,search_),hi=std::min(center+search_,last);
    // Evaluate the overlap sparsely, then refine the best match with all
    // samples. Consecutive pairs avoid taking only zero crossings at higher
    // frequencies. Score channels separately so anti-phase stereo survives.
    const auto score=[&](size_t start,size_t stride) {
        float cross=0,energy=0;
        const auto* candidate=input.data()+start*channels_;
        for (size_t i=0;i<tail_.size();i+=stride*channels_) {
            const auto n=std::min((stride>1?2:1)*channels_,tail_.size()-i);
            for (size_t c=0;c<n;++c) {
                const auto a=tail_[i+c],b=candidate[i+c];
                cross+=a*b;
                energy+=a*a+b*b;
            }
        }
        const float distance=(float(start)-float(center))/float(search_);
        return 2*cross/(energy+1e-12f)-.025f*distance*distance;
    };
    auto best=center;
    auto scan=[&](size_t first,size_t end,size_t step,size_t stride) {
        float peak=score(best,stride);
        for (size_t i=first;i<=end;i+=step) {
            const auto value=score(i,stride);
            if (value>peak) {
                peak=value;
                best=i;
            }
        }
    };
    scan(lo,hi,step_,std::max<size_t>(1,overlap_/48));
    const auto radius=2*step_;
    scan(std::max(lo,best-std::min(best,radius)),std::min(hi,best+radius),1,1);
    return best;
}

TimeStretch::Chunk TimeStretch::process(std::span<const float> input,size_t cursor,double speed,
                                        std::span<float> output) {
    const size_t frames=input.size()/channels_;
    const size_t left=frames-cursor;
    if (!left) return {};
    // Advance the nominal clock independently of alignment offsets. Carry
    // the fractional advance so long tracks don't drift at arbitrary rates.
    const double advance=hop_*speed+fraction_;
    const auto consumed=std::min(left,std::max<size_t>(1,size_t(std::llround(advance))));
    const bool final=consumed==left;
    const size_t produced=final?std::clamp<size_t>(size_t(std::llround((left-fraction_)/speed)),1,hop_):hop_;
    fraction_=advance-consumed;

    const auto needed=std::max(produced+(final?0:overlap_),tail_.size()/channels_);
    const auto last=frames-std::min(frames,needed);
    const auto start=align(input,std::min(cursor,last),last);
    const auto samples=produced*channels_;
    const auto available=std::min(samples,(frames-start)*channels_);
    std::copy_n(input.data()+start*channels_,available,output.data());
    // A clip shorter than one hop can end before the first slow grain.
    for (size_t i=available;i<samples;++i) output[i]=output[i-available];
    const auto blend=std::min(produced,tail_.size()/channels_);
    for (size_t i=0;i<blend;++i) {
        const float t=float(i+1)/float(blend+1);
        const float weight=t*t*(3-2*t);
        for (size_t c=0;c<channels_;++c) {
            const auto j=i*channels_+c;
            output[j]=tail_[j]+weight*(output[j]-tail_[j]);
        }
    }
    const auto end=std::min(frames,start+produced);
    auto next=input.subspan(end*channels_,std::min(overlap_,frames-end)*channels_);
    tail_.assign(next.begin(),next.end());
    return {consumed,produced};
}
