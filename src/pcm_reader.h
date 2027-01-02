#pragma once
#include "media_file.h"
#include "cue.h"
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>

bool isOggAudio(const std::filesystem::path& path);
namespace dsd {class Decoder;}
namespace ape {class Decoder;}

// One synchronous decoder per worker. rate() describes the interleaved
// floating-point output, not the source bit clock of a DSD file.
class PcmReader {
public:
    static constexpr size_t blockBytes=64*1024;
    explicit PcmReader(const std::filesystem::path& path,std::stop_token stop={},const media_file::Remote& remote={});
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
    std::unique_ptr<ape::Decoder> ape_;
};

// Track boundaries are absolute source frames. Round the two ends separately
// so adjacent slices never repeat or omit a sample at a shared index.
class PcmSlice {
public:
    PcmSlice(const std::filesystem::path& path,std::stop_token stop,AudioRange range,const media_file::Remote& remote={});
    unsigned rate() const {return source_.rate();}
    unsigned channels() const {return source_.channels();}
    double duration() const {return duration_;}
    bool atEnd() const {return cursor_>=end_ || source_.atEnd();}
    size_t read(std::span<float> out,std::stop_token stop);
    void seek(double seconds);
private:
    PcmReader source_;
    uint64_t first_{},cursor_{},end_{UINT64_MAX};
    double duration_{};
};
