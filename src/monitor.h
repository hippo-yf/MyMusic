#pragma once
#include "library.h"
#include <windows.h>
#include <condition_variable>
#include <mutex>
#include <thread>

// File notifications and directory enumeration stay off both the window thread
// and the tag-reader thread. A new subscription supersedes old scan results.
class Monitor {
public:
    static constexpr UINT changed=WM_APP+5;
    explicit Monitor(HWND window);
    void follow(const Library& library);
    void setFormats(int id,ImportFilter formats);
    void refresh(int id);
    std::vector<Snapshot> drain();
private:
    // One index per parent within the current batch, released after its
    // last consumer. Never cache a listing across change notifications.
    struct Directory {
        struct Entry { uint64_t id; bool folder; FileStamp stamp; };
        std::map<std::filesystem::path,Entry,PathLess> entries;
        size_t remaining{};
        bool loaded{};
        void read(const std::filesystem::path& dir,std::stop_token stop);
        SourceName resolve(const std::filesystem::path& original,uint64_t known,bool folder,FileStamp& stamp) const;
    };
    using DirectoryMap=std::map<std::filesystem::path,Directory,PathLess>;
    struct Source {
        int id;
        std::vector<FolderSource> folders;
        std::vector<SourceName> singles;
        std::set<std::filesystem::path,PathLess> sheets;
        ImportFilter formats;
        ArchiveStates archiveCache;
        Snapshot::FileMap sheetStamps;
        Snapshot::CueProbes probes;
        void scan(Snapshot& data,DirectoryMap& directories,std::stop_token stop);
    };
    HWND window_;
    std::mutex mutex_;
    std::condition_variable_any signal_;
    unsigned revision_{};
    bool notified_{};
    std::set<int> requested_;
    std::map<int,ImportFilter> pendingFormats_;
    std::vector<Source> sources_;
    std::vector<Snapshot> ready_;
    void run(std::stop_token stop);
    std::jthread thread_;
};
