#pragma once
#include "library.h"
#include "lyrics.h"
#include "navidrome.h"
#include <windows.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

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
struct SourcePreview {
    std::vector<int> songs;
    std::vector<FolderTotals> folderTotals;
    ImportFilter::Counts counts{};
    std::map<std::wstring,uint32_t> archives;
    cue::Songs additions;
    std::wstring warning;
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
    void readSheets(Paths paths,ImportFilter filter,std::function<void(Paths,std::vector<Sheet>)> done);
    void details(std::filesystem::path path, FileStamp cached, std::function<void(Details)> done,
                 bool backgroundArchive=false);
    void cover(std::filesystem::path path, std::filesystem::path playlist,std::string cachedKey,
               TrackAccess access,std::function<void(CoverResult)> done,
               std::shared_ptr<const navidrome::Connection> connection={});
    void cancelCover() {coverRequest_.request_stop();}
    void listCover(std::filesystem::path path,std::filesystem::path playlist,std::string key,
                   TrackAccess access,std::function<void(CoverResult)> done);
    void cancelBrowse() {browseRequest_.request_stop();}
    void catalog(navidrome::Connection connection,navidrome::Location location,
                 std::function<void(navidrome::Page)> done);
    void catalogCollections(navidrome::Connection connection,std::wstring library,std::vector<navidrome::Entry> selected,
                       std::function<void(int,int)> progress,std::function<void(navidrome::CollectionBatch)> done);
    void cancelSources() {sourceRequest_.request_stop();}
    void previewSources(std::vector<AlbumSource> sources,ImportFilter filter,
                        std::set<std::filesystem::path,PathLess> excluded,std::function<void(SourcePreview)> done);
    void deliver();
    void browse(std::filesystem::path folder, std::function<void(std::vector<BrowserEntry>,bool)> done,
                bool lyricsOnly=false,bool foldersOnly=false,ImportFilter formats={});
    void loadLyrics(std::filesystem::path path,std::filesystem::path manual,Paths folders,
                    std::wstring trackTitle,bool refresh,bool externalOnly,
                    std::function<void(lyrics::Sheet)> done,
                    std::shared_ptr<const navidrome::Connection> connection={});

private:
    using Completion = std::function<void()>;
    using Job = std::function<Completion(std::stop_token)>;
    struct Queue {
        std::condition_variable_any signal;
        std::deque<Job> pending;
        std::jthread thread;
    };
    void submit(Job job, bool urgent,Queue* search=nullptr);
    void post(Completion result);
    void run(Queue& queue,std::stop_token stop);

    HWND window_;
    std::mutex lock_;
    std::deque<Completion> results_;
    std::stop_source lyricRequest_,coverRequest_,browseRequest_,sourceRequest_;
    lyrics::FolderIndex lyricIndex_;
    Queue general_,lyrics_,sources_,archiveTags_,catalog_,remoteArt_; // Joined before the index and completion queue are destroyed.
};
