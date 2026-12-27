#include "fir.h"
#include "fft.h"
#include <bit>
#include <cmath>
#include <numbers>

namespace {
void accumulate(std::complex<float>* sum,const std::complex<float>* x,
                const std::complex<float>* h,size_t count) {
    size_t i=0;
#if defined(_M_X64)
    for (;i+1<count;i+=2) {
        auto* out=reinterpret_cast<float*>(sum+i);
        const auto a=_mm_loadu_ps(reinterpret_cast<const float*>(x+i));
        const auto b=_mm_loadu_ps(reinterpret_cast<const float*>(h+i));
        const auto product=fft_detail::multiply(a,b);
        _mm_storeu_ps(out,_mm_add_ps(_mm_loadu_ps(out),product));
    }
#endif
    for (;i<count;++i) sum[i]+=x[i]*h[i];
}
}

const Fft<float>& MinimumPhaseFir::partitionFft() {
    static const Fft<float> fft(2*block);
    return fft;
}

MinimumPhaseFir::MinimumPhaseFir(const Bands& curve,unsigned rate):rate_(rate) {
    // Sample an even real log-magnitude spectrum. For a minimum-phase
    // response its complex cepstrum is causal: retain DC and Nyquist,
    // double positive quefrencies and discard the mirrored half.
    const unsigned n=std::bit_ceil(std::clamp(rate/3,4096u,65536u));
    // Consecutive edits at the same rate reuse the bit permutation and
    // twiddles. Keep only one design size per thread.
    thread_local Fft<double> plan(n);
    if (plan.size()!=n) plan=Fft<double>(n);
    const auto& fft=plan;
    const GainCurve target(curve);
    // Design in double precision. The real impulse needs only the
    // non-negative half for display plus two bins for cubic interpolation.
    std::vector<std::complex<double>> spectrum(n);
    for (unsigned k=0;k<=n/2;++k) {
        const double db=target.at(double(k)*rate/n);
        spectrum[k]=db*(std::numbers::ln10/20);
        if (k) spectrum[n-k]=spectrum[k];
    }
    fft.transform(spectrum,true);
    for (unsigned k=1;k<n/2;++k) {
        spectrum[k]=2*spectrum[k].real();
        spectrum[n-k]=0;
    }
    fft.transform(spectrum);
    // The real cepstrum has a conjugate-symmetric spectrum.
    for (unsigned k=0;k<=n/2;++k) {
        spectrum[k]=std::exp(spectrum[k]);
        if (k) spectrum[n-k]=std::conj(spectrum[k]);
    }
    fft.transform(spectrum,true);

    // Smoothly truncate the causal impulse. Measure the actual float
    // coefficients after tapering, including any finite-length error.
    const unsigned taps=n/2;
    partitions_.resize(taps/block);
    for (unsigned i=0;i<taps;++i) {
        const double window=i<taps/2?1.:.5-.5*std::cos(2*std::numbers::pi*i/taps);
        const float tap=static_cast<float>(spectrum[i].real()*window);
        spectrum[i]=tap;
        partitions_[i/block][i%block]=tap;
    }
    std::fill(spectrum.begin()+taps,spectrum.end(),0.);
    fft.transform(spectrum);
    response_.assign(spectrum.begin(),spectrum.begin()+n/2+3);
    for (auto& partition:partitions_) partitionFft().transform(partition);
}

EqResponse::Sample MinimumPhaseFir::response(double hz) const {
    // Interpolate the complex spectrum, avoiding a wrap at +/-180 degrees.
    const auto n=(response_.size()-3)*2;
    const double bin=std::clamp(hz/rate_,0.,.5)*n;
    const auto k=static_cast<size_t>(bin);
    const double t=bin-k;
    const auto a=k?response_[k-1]:std::conj(response_[1]);
    const auto b=response_[k],c=response_[k+1],d=response_[k+2];
    const auto value=b+.5*t*(c-a+t*(2.*a-5.*b+4.*c-d+t*(3.*(b-c)+d-a)));
    return {20*std::log10(std::max(1e-12,std::abs(value))),std::arg(value)*180/std::numbers::pi};
}

FirKernel designFir(const Bands& curve,unsigned rate) {
    if (curve.mode!=EqMode::minimumPhaseFir || curve.neutral()) return {};
    if (!rate) rate=48000;
    // Drawing, hit-testing and applying the same edit share one FFT design.
    thread_local Bands last;
    thread_local unsigned lastRate{};
    thread_local FirKernel cached;
    if (lastRate!=rate || last!=curve) {
        cached=std::make_shared<MinimumPhaseFir>(curve,rate);
        last=curve;
        lastRate=rate;
    }
    return cached;
}

void FirConvolver::process(std::span<float> pcm,unsigned channels,const FirKernel& kernel) {
    if (!kernel) {
        *this={};
        return;
    }
    constexpr size_t block=MinimumPhaseFir::block;
    const auto count=kernel->partitions_.size();
    // Pack pairs of channels as real and imaginary inputs to the same real
    // filter. The last channel of an odd layout uses a silent partner.
    const size_t pairs=(channels+1)/2;
    if (input_.size()!=pairs || history_.size()!=count*pairs) {
        input_.assign(pairs,{});
        history_.assign(count*pairs,{});
        head_=filled_=past_=0;
        current_=kernel;
    }
    const auto& fft=MinimumPhaseFir::partitionFft();
    while (channels && pcm.size()>=channels) {
        const size_t frames=std::min(block-filled_,pcm.size()/channels);
        for (size_t pair=0;pair<pairs;++pair) {
            const bool stereo=2*pair+1<channels;
            auto& input=input_[pair];
            for (size_t i=0;i<frames;++i) {
                const size_t j=i*channels+2*pair;
                input[block+filled_+i]={pcm[j],stereo?pcm[j+1]:0.f};
            }
            auto& newest=history_[head_*pairs+pair];
            newest=input;
            fft.transform(newest);
            auto convolve=[&](const MinimumPhaseFir& design,Spectrum& output) {
                size_t slot=head_;
                for (size_t p=0;p<=past_;++p) {
                    const auto& x=history_[slot*pairs+pair];
                    accumulate(output.data(),x.data(),design.partitions_[p].data(),output.size());
                    slot=slot?slot-1:count-1;
                }
                fft.transform(output,true);
            };
            // Overlap-save: the second half is valid even for a partial
            // block. On edits both filters use the very same input history.
            Spectrum output{},previous{};
            convolve(*kernel,output);
            if (current_!=kernel) convolve(*current_,previous);
            for (size_t i=0;i<frames;++i) {
                const size_t k=block+filled_+i,j=i*channels+2*pair;
                auto y=output[k];
                if (current_!=kernel)
                    y=previous[k]+(y-previous[k])*(float(i+1)/float(frames));
                pcm[j]=y.real();
                if (stereo) pcm[j+1]=y.imag();
            }
            if (filled_+frames==block) {
                std::copy_n(input.begin()+block,block,input.begin());
                std::fill(input.begin()+block,input.end(),0.f);
            }
        }
        current_=kernel;
        filled_+=frames;
        pcm=pcm.subspan(frames*channels);
        if (filled_==block) {
            filled_=0;
            head_=(head_+1)%count;
            past_=std::min(past_+1,count-1);
        }
    }
}
