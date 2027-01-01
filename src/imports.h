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

struct CoverResult {
    ImageBytes jpeg;
    std::string key;
    bool failed{}; // An inconclusive read must not suppress future attempts.
};

// All disk work runs in a separate COM apartment. Only deliver() invokes
// completion handlers on the window thread, and no posted message owns memory.
class Imports {
public:
    static constexpr UINT ready = WM_APP + 4;
    explicit Imports(HWND window);
    struct Sheet {
        size_t before; // Number of ordinary files preceding this selection.
        cue::Songs tracks;
    };
    void readSheets(Paths paths,std::function<void(Paths,std::vector<Sheet>)> done);
    void details(std::filesystem::path path, FileStamp cached, std::function<void(Details)> done);
    void cover(std::filesystem::path path, std::filesystem::path playlist,std::string cachedKey,
               std::function<void(CoverResult)> done);
    void cancelCover() {coverRequest_.request_stop();}
    void cancelBrowse() {browseRequest_.request_stop();}
    void deliver();
    void browse(std::filesystem::path folder, std::function<void(std::vector<BrowserEntry>,bool)> done,
                bool lyricsOnly=false,bool foldersOnly=false,ImportFilter formats={});
    void loadLyrics(std::filesystem::path path,std::filesystem::path manual,Paths folders,
                    std::wstring trackTitle,bool refresh,
                    std::function<void(lyrics::Sheet)> done);

private:
    using Completion = std::function<void()>;
    using Job = std::function<Completion(std::stop_token)>;
    struct Queue {
        std::condition_variable_any signal;
        std::deque<Job> pending;
        std::jthread thread;
    };
    void submit(Job job, bool urgent,bool folderSearch=false);
    void run(Queue& queue,std::stop_token stop);

    HWND window_;
    std::mutex lock_;
    std::deque<Completion> results_;
    std::stop_source lyricRequest_,coverRequest_,browseRequest_;
    lyrics::FolderIndex lyricIndex_;
    Queue general_,lyrics_; // Joined before the index and completion queue are destroyed.
};
