#pragma once
#include "sound.h"
#include "fft.h"
#include <complex>
#include <span>
#include <vector>

// Immutable design shared by the UI readout and the streaming convolver.
class MinimumPhaseFir {
public:
    MinimumPhaseFir(const Bands& curve,unsigned rate);
    EqResponse::Sample response(double hz) const;
private:
    friend class FirConvolver;
    static constexpr unsigned block=256;
    static const Fft<float>& partitionFft();
    using Spectrum=std::array<std::complex<float>,2*block>;
    std::vector<Spectrum> partitions_;
    std::vector<std::complex<double>> response_;
    unsigned rate_;
};

using FirKernel=std::shared_ptr<const MinimumPhaseFir>;
FirKernel designFir(const Bands& curve,unsigned rate);

class FirConvolver {
public:
    void process(std::span<float> pcm,unsigned channels,const FirKernel& kernel);
private:
    using Spectrum=MinimumPhaseFir::Spectrum;
    FirKernel current_;
    std::vector<Spectrum> history_,input_;
    size_t head_{},filled_{},past_{};
};
