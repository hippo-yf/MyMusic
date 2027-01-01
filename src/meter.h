#pragma once
#include "library.h"
#include <windows.h>
#include <thread>
#include <condition_variable>
#include <optional>

// The next selection supersedes speculative work. No decoder callbacks can
// access playlist entries after a drag, refresh, removal or window close.
class Meter {
public:
    static constexpr UINT ready=WM_APP+8;
    struct Result {
        std::filesystem::path path;
        FileStamp stamp;
        AudioRange range;
        AudioLevel level;
        bool changed{};
    };
    explicit Meter(HWND window):window_(window){}
    void request(const std::filesystem::path& path,FileStamp stamp={},AudioRange range={});
    void cancel(const std::filesystem::path& keep={});
    std::optional<Result> take();
private:
    HWND window_;
    std::mutex mutex_;
    std::condition_variable_any signal_;
    std::filesystem::path requested_;
    FileStamp stamp_;
    AudioRange range_;
    std::stop_source interrupt_;
    bool queued_{};
    std::optional<Result> result_;
    void run(std::stop_token stop);
    std::jthread thread_;
};
