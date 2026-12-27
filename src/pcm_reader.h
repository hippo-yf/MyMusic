#pragma once
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>

bool isOggAudio(const std::filesystem::path& path);

// One synchronous Windows decoder belongs to one worker thread. Blocks
// contain interleaved floating-point samples at the file's native rate.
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
};
