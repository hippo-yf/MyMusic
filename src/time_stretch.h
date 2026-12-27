#pragma once
#include <cstddef>
#include <span>
#include <vector>

// Streaming waveform-similarity overlap-add. All lengths and offsets are
// sample frames, with interleaved channels sharing a single alignment.
class TimeStretch {
public:
    TimeStretch(unsigned sampleRate,unsigned channels,size_t blockFrames);
    void reset();
    size_t history() const { return 2*hop_; }
    size_t lookahead() const { return 3*hop_; }
    size_t hop() const { return hop_; }
    struct Chunk { size_t consumed,produced; };
    // Supply lookahead() frames from cursor onwards, or the remainder at
    // EOF, and up to history() preceding frames. Output holds at least hop().
    Chunk process(std::span<const float> input,size_t cursor,double speed,std::span<float> output);

private:
    size_t channels_,hop_,overlap_,search_,step_;
    double fraction_{};
    std::vector<float> tail_;
    size_t align(std::span<const float> input,size_t center,size_t last) const;
};
