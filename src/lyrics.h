#pragma once
#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace lyrics {
struct Word {
    int64_t ms{};
    size_t end{};  // UTF-16 position immediately after this word
    int64_t until{INT64_MAX};
};
struct Highlight {
    size_t begin{},end{}; // completed prefix, then the active text range
    float fraction{};
    bool operator==(const Highlight&) const = default;
};
struct Line {
    int64_t ms{};
    std::wstring text;
    std::vector<Word> words;
    int64_t until{INT64_MAX};
    size_t originalLength{}; // nonzero when a translation follows
    Highlight highlight(int64_t time,int64_t next=INT64_MAX) const;
    void shift(int64_t delta);
};
struct Sheet {
    std::vector<Line> lines;
    bool timed{};
    std::filesystem::path source; // empty for embedded lyrics
    int current(int64_t time) const;
    bool hasWordTiming() const;
};
constexpr int maxDelay=60000;
bool supported(const std::filesystem::path& file);
Sheet parse(std::wstring_view text);
Sheet load(const std::filesystem::path& audio,const std::filesystem::path& manual={},std::stop_token stop={});

namespace detail {
inline constexpr size_t maxBytes=2*1024*1024, maxLines=20000, maxLine=4096;
std::wstring decode(std::string_view bytes,int encoding=-1);
Sheet embedded(const std::filesystem::path& audio,std::stop_token stop);
void normalize(Sheet& sheet);
}
}
