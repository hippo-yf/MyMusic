#pragma once
#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <vector>

struct AudioRange {
    double start{},end{}; // seconds in the source, zero end means through EOF
    bool operator==(const AudioRange&) const = default;
};

struct ImportFilter;
struct Snapshot;
namespace cue {
struct Part {
    std::filesystem::path sheet; // the audio path itself for embedded indexes
    unsigned number{};
    AudioRange range;
    bool operator==(const Part&) const = default;
};
struct Song {
    std::filesystem::path path;
    Part part;
    std::wstring title,artist,album;
};
using Songs=std::vector<Song>;
bool isSheet(const std::filesystem::path& path);
bool mayContainSheet(const std::filesystem::path& path);
Songs read(const std::filesystem::path& path,std::stop_token stop={},const ImportFilter* filter=nullptr,
           const Snapshot* scan=nullptr);
}
