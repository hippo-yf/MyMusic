#pragma once
#include <windows.h>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace updates {
inline constexpr UINT finished=WM_APP+10;
enum class Host { github, gitee };
enum class Status { checking, current, newer, failed };

const wchar_t* homepage(Host host);
struct Release {
    Host host;
    std::wstring tag;
    bool newer;
};
std::optional<Release> parse(Host host,std::wstring_view json);
std::optional<Release> fetch(Host host);

// Only the worker writes the result, before publishing the final status.
// It holds no reference to App, the player, or the user's library.
struct Check {
    std::atomic<Status> status{Status::checking};
    std::optional<Release> result;
};
const wchar_t* downloadPage(const Check* check);
std::shared_ptr<Check> start(HWND window);
}
