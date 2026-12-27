#pragma once
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>

bool isOggAudio(const std::filesystem::path& path);
namespace dsd {class Decoder;}

// One synchronous decoder per worker. rate() describes the interleaved
// floating-point output, not the source bit clock of a DSD file.
class PcmReader {
public:
    static constexpr size_t blockBytes=64*1024;
    explicit PcmReader(const std::filesystem::path& path,std::stop_token stop={});
    ~PcmReader();
    unsigned rate() const {return rate_;}
    unsigned channels() const {return channels_;}
    double duration() const {return duration_;}
    bool atEnd() const;
    size_t read(std::span<float> out, std::stop_token stop);
    void seek(double seconds);
private:
    unsigned rate_{},channels_{};
    double duration_{};
    struct Decoder;
    std::unique_ptr<Decoder> decoder_;
    std::unique_ptr<dsd::Decoder> dsd_;
};
