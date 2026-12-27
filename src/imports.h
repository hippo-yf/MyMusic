#pragma once
#include "library.h"
#include "lyrics.h"
#include <windows.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

struct Details {
    std::wstring title, artist, album;
    double seconds{};
    AudioInfo info{};
    uint64_t modified{};
    bool albumOnly{};
};

struct BrowserEntry {
    std::filesystem::path path;
    std::wstring name;
    bool folder{};
};

// All disk work runs in a separate COM apartment. Only deliver() invokes
// completion handlers on the window thread, and no posted message owns memory.
class Imports {
public:
    static constexpr UINT ready = WM_APP + 4;
    explicit Imports(HWND window);
    void details(std::filesystem::path path, FileStamp cached, std::function<void(Details)> done);
    void cover(std::filesystem::path path, std::filesystem::path playlist,std::string cachedKey,
               std::function<void(ImageBytes,std::string)> done);
    void cancelCover() {coverRequest_.request_stop();}
    void cancelBrowse() {browseRequest_.request_stop();}
    void deliver();
    void browse(std::filesystem::path folder, std::function<void(std::vector<BrowserEntry>,bool)> done,
                bool lyricsOnly=false);
    void loadLyrics(std::filesystem::path path,std::filesystem::path manual,
                    std::function<void(lyrics::Sheet)> done);

private:
    using Completion = std::function<void()>;
    using Job = std::function<Completion(std::stop_token)>;
    void submit(Job job, bool urgent);
    void run(std::stop_token stop);

    HWND window_;
    std::mutex lock_;
    std::condition_variable_any signal_;
    std::deque<Job> pending_;
    std::deque<Completion> results_;
    std::stop_source lyricRequest_,coverRequest_,browseRequest_;
    std::jthread thread_; // Must join before the queues are destroyed.
};
