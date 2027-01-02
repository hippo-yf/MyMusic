#pragma once
#include "media_file.h"
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace APE {class IAPEDecompress;}
namespace ape {
bool isFile(const std::filesystem::path& path);
struct Metadata {
    std::wstring title,artist,album;
    unsigned rate{},bits{},channels{},bitrate{};
    double seconds{};
};
Metadata metadata(const std::filesystem::path& path,std::stop_token stop={});
std::vector<unsigned char> picture(const std::filesystem::path& path,std::stop_token stop);
std::wstring cueSheet(const std::filesystem::path& path,std::stop_token stop={});

class Decoder {
public:
    explicit Decoder(const std::filesystem::path& path,std::stop_token stop={},const media_file::Remote& remote={});
    ~Decoder();
    unsigned rate() const {return rate_;}
    unsigned channels() const {return channels_;}
    double duration() const {return double(total_)/rate_;}
    bool atEnd() const {return position_>=total_;}
    size_t read(std::span<float> out,std::stop_token stop);
    void seek(double seconds);
private:
    std::shared_ptr<APE::IAPEDecompress> file_;
    unsigned rate_{},channels_{},bits_{};
    bool floating_{};
    int64_t position_{},total_{};
    std::vector<unsigned char> buffer_;
};
}
