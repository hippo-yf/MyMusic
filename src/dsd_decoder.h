#pragma once
#include "dsd_reader.h"
#include <vector>

namespace dsd {
class Decoder {
public:
    Decoder(const std::filesystem::path& path,std::stop_token stop,const media_file::Remote& remote={});
    double duration() const {return source_.info().duration();}
    void seek(double seconds);
    bool atEnd() const {return position_==frames_;}
    size_t read(std::span<float> out,std::stop_token stop);
private:
    static constexpr size_t batch=1024;
    Source source_;
    size_t stride_,wing_; // bytes per PCM frame and per filter wing in one channel
    uint64_t frames_,position_{};
    std::vector<uint8_t> left_,right_;
    std::vector<float> work_;
    std::array<float,2*batch> pcm_;
    size_t next_{},available_{};
    void decode(std::span<const uint8_t> bytes,float* channel);
};
}
