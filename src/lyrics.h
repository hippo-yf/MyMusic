#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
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
struct Style {
    static constexpr uint32_t inherit=0x1000000;
    uint32_t primary{inherit},secondary{inherit}; // RGB, or the current theme
    bool bold{},italic{},underline{},strike{};
    bool operator==(const Style&) const = default;
};
struct StyleRun {
    size_t begin{},end{};
    Style style;
    bool operator==(const StyleRun&) const = default;
};
struct Format {
    std::span<const StyleRun> runs;
    size_t offset{};
    bool karaoke{};
};
struct Line {
    int64_t ms{};
    std::wstring text;
    std::vector<Word> words;
    int64_t until{INT64_MAX};
    size_t originalLength{}; // nonzero when a translation follows
    std::vector<StyleRun> styles;
    Format format(size_t begin=0,size_t end=std::wstring::npos) const;
    Highlight highlight(int64_t time,int64_t next=INT64_MAX) const;
    void shift(int64_t delta);
};
enum class Quality { empty, plain, timed, styled, words, styledWords };
struct Sheet {
    std::vector<Line> lines;
    bool timed{};
    std::filesystem::path source; // empty for embedded or server-provided lyrics
    bool trackRelative{}; // manual file or a CUE track's own lyrics
    int current(int64_t time) const;
    bool hasWordTiming() const;
    Quality quality() const;
};
constexpr int maxDelay=60000;
bool isAss(const std::filesystem::path& file);
bool supported(const std::filesystem::path& file);
Sheet parse(std::wstring_view text);
// Owned by the lyrics worker. Each selected root is indexed on its first
// lookup, and checked for additions, renames and removals on later lookups.
class FolderIndex {
public:
    FolderIndex();
    ~FolderIndex();
    void configure(std::span<const std::filesystem::path> folders,bool refresh=false);
    Sheet find(const std::filesystem::path& audio,std::wstring_view trackTitle,std::stop_token stop);
private:
    struct Root;
    std::vector<std::unique_ptr<Root>> roots_;
};
Sheet load(const std::filesystem::path& audio,const std::filesystem::path& manual={},std::stop_token stop={},
           FolderIndex* folders=nullptr,std::wstring_view trackTitle={},bool externalOnly=false);

namespace detail {
inline constexpr size_t maxBytes=2*1024*1024, maxLines=20000, maxLine=4096;
std::wstring decode(std::string_view bytes,int encoding=-1);
Sheet embedded(const std::filesystem::path& audio,std::stop_token stop);
void normalize(Sheet& sheet);
}
}
