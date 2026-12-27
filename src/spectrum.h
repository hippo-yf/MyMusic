#pragma once
#include "fft.h"
#include <array>
#include <complex>
#include <cstdint>
#include <span>
#include <vector>

namespace spectrum {
inline constexpr int minimum=4,maximum=32,initial=16;
struct Range { int low, high, initial; };
inline constexpr Range mainHeight{16,80,50}, miniHeight{12,38,24}, widthPercent{40,100,100};
inline constexpr std::array choices{4,8,16,24,32};
enum class Style { prism, fall, classic, mirror, wave, dots };
inline constexpr std::array styleNames{L"流光溢彩",L"坠落",L"经典",L"镜像",L"声浪",L"点阵"};
static_assert(styleNames.size()==static_cast<size_t>(Style::dots)+1);
using Levels=std::array<float,maximum>;
using Marker=std::array<float,4>;

// Keep enough frequency detail to regroup the already buffered sound
// immediately, without asking the decoder to seek or restart.
struct Slice {
    uint64_t frame{};
    std::array<float,96> power{};
};

// The playback worker owns the FFT and its sliding window. No graph callback,
// file-level metering, or system audio capture is involved.
class Analyzer {
public:
    Analyzer(unsigned rate,unsigned channels);
    void reset(uint64_t first);
    std::span<const Slice> push(std::span<const float> samples,bool last);
private:
    using Complex=std::complex<float>;
    unsigned channels_,hop_,size_,cursor_{},until_{};
    uint64_t center_{};
    std::vector<Complex> audio_,fft_;
    Fft<float> transform_;
    std::vector<float> hann_;
    float normalization_{};
    std::vector<uint16_t> bucket_;
    std::vector<Slice> batch_;
    void append(Complex sample);
    void transform(Slice& out);
};

// The playback queue spans at most 1.6 seconds. Keep two seconds at 40 Hz.
class Timeline {
public:
    void clear() {count_=next_=0;}
    void add(std::span<const Slice> samples);
    Levels at(uint64_t frame,int bands,Marker* marker=nullptr) const;
private:
    std::array<Slice,84> slices_{};
    size_t count_{},next_{};
};

struct Display {
    Levels bars{},peaks{},velocity{},hold{};
    float phase{};
    void update(const Levels& target,float seconds);
};
}
