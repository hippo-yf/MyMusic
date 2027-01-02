#pragma once
#include "media_file.h"
#include <array>
#include <span>
#include <stop_token>

namespace id3 {struct Text;}
namespace dsd {
inline constexpr unsigned pcmRate=88200;
inline constexpr unsigned pageSize=4096; // bytes per channel in a DSF block
bool isFile(const std::filesystem::path& path);

struct Info {
    unsigned rate{}; // DSD bits per second per channel, independent of the PCM output
    uint64_t samples{},offset{},tag{},tagEnd{},master{},masterEnd{};
    bool planar{},lsb{},swap{};
    double duration() const {return rate?double(samples)/rate:0.;}
};

// Header probes never scan the audio or allocate storage for a tag.
HRESULT inspect(const media_file::File& file,Info& info,std::stop_token stop={});
id3::Text tags(const media_file::File& file,const Info& info,std::stop_token stop);

class Source {
public:
    Source(const std::filesystem::path& path,std::stop_token stop,const media_file::Remote& remote={});
    const Info& info() const {return info_;}
    // Channel-separated, oldest bit first (MSB). Pad filter wings with DSD silence.
    void read(int64_t firstByte,std::span<uint8_t> left,std::span<uint8_t> right);
private:
    media_file::File file_;
    Info info_;
    struct Page {
        uint64_t index=UINT64_MAX;
        std::array<uint8_t,2*pageSize> data;
    };
    // Adjacent FIR windows can overlap on both sides of a block boundary.
    Page pages_[2];
};
}
