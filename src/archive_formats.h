#pragma once
#include <windows.h>
#include <string>
#include <string_view>
#include <vector>

struct IInArchive;

namespace archives::formats {
struct Handler {
    GUID cls{};
    std::wstring name;
    bool keepName{};
    bool tar{};    // short extension such as .txz
    bool stub{};   // search behind a self-extracting stub
};
const std::vector<Handler>& candidates(std::wstring_view suffix);
IInArchive* create(const Handler& format);
}
