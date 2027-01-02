#pragma once
#include "media_file.h"
#include <windows.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stop_token>
#include <vector>

struct IMFSourceReader;
struct IMFByteStream;
void openMediaStream(const std::filesystem::path& path,std::stop_token stop,IMFByteStream** result,const media_file::Remote& remote={});

// Upper bound (seconds) for starting a decoder before the final Ogg page.
double oggSeekLimit(const std::filesystem::path& path,double duration,unsigned rate,std::stop_token stop={},const media_file::Remote& remote={});

// Native ADTS and FLAC sources can report the requested timestamp even
// when the first decoded frame is elsewhere. Keep compressed offsets only.
class SeekIndex {
public:
    static std::filesystem::path cachedPath();
    static void discard(const std::filesystem::path& path);
    static std::shared_ptr<const SeekIndex> open(const std::filesystem::path& path,
                                                 std::stop_token stop={},const media_file::Remote& remote={});
    double duration() const {return static_cast<double>(samples_)/rate_;}
    bool supports(unsigned rate) const {
        return rate_ && (rate==rate_ || (header_[0]==0 && rate==2*rate_));
    }
    // Start a Windows reader before the target and return the PCM frames
    // to discard at its actual output rate, including decoder warm-up.
    uint64_t openAt(uint64_t target,unsigned rate,IMFSourceReader** reader,std::stop_token stop) const;

private:
    struct Point {uint64_t sample,offset;};
    std::filesystem::path path_;
    media_file::Remote remote_;
    uint64_t size_{},modified_{},samples_{},audioStart_{};
    unsigned rate_{};
    std::array<unsigned char,42> header_{};
    std::vector<Point> points_;

    bool readAdts(const media_file::File& file,std::stop_token stop);
    bool readFlac(const media_file::File& file,std::stop_token stop);
    Point findFlac(const media_file::File& file,uint64_t target) const;
};
