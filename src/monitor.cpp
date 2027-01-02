#include "monitor.h"
#include "archive.h"
#include <chrono>

namespace fs=std::filesystem;

Monitor::Monitor(HWND window):window_(window){}

void Monitor::follow(const Library& library) {
    std::vector<Source> next;
    auto followList=[&](const Playlist& list) {
        if (!list.hasSources()) return;
        Source source{list.id,list.folders,{}};
        source.formats=list.formats;
        source.archiveCache=list.archiveCache;
        source.sheetStamps=list.sheetStamps;
        std::set<std::filesystem::path,PathLess> images;
        fs::path lastArchive;
        auto add=[&](const Track& track) {
            if (track.remote()) return;
            const bool external=track.part && cue::isSheet(track.part->sheet);
            // The playlist already represents both positive and negative
            // embedded-index probes for previously scanned FLAC/APE files.
            if (track.modified && !track.unavailable && cue::mayContainSheet(track.path) &&
                !archives::inside(track.path,&lastArchive)) {
                auto [it,first]=source.probes.try_emplace(track.path);
                if (first) it->second.file={track.modified,track.info.bytes};
                if (external && first) it->second.external=track.part->sheet;
            }
            // A linked folder supplies its own current list of sheets.
            // Reinserting old names would mask deletions on every rescan.
            if (external && !list.linked(track.part->sheet))
                source.sheets.insert(track.part->sheet);
            if (!list.linked(track.path) && (!track.part || images.insert(track.path).second))
                source.singles.push_back({track.path,track.fileId});
        };
        for (const auto& track:list.items) add(track);
        for (const auto& entry:list.filteredOut) add(entry.track);
        next.push_back(std::move(source));
    };
    for (const auto& list:library.groups) followList(list);
    std::lock_guard lock(mutex_);
    sources_=std::move(next);
    pendingFormats_.clear();
    for (const auto& result:ready_) if (result.manual) requested_.insert(result.id);
    ready_.clear();
    ++revision_;
    if (!sources_.empty() && !thread_.joinable())
        thread_=std::jthread([this](std::stop_token stop){run(stop);});
    signal_.notify_one();
}

void Monitor::setFormats(int id,ImportFilter formats) {
    // The directories being watched haven't changed. Rescan only this
    // album, carrying forward any manual refresh awaiting delivery.
    std::lock_guard lock(mutex_);
    pendingFormats_[id]=formats;
    std::erase_if(ready_,[&](const Snapshot& result) {
        if (result.id!=id) return false;
        if (result.manual) requested_.insert(id);
        return true;
    });
    signal_.notify_one();
}

void Monitor::refresh(int id) {
    std::lock_guard lock(mutex_);
    requested_.insert(id);
    signal_.notify_one();
}

std::vector<Snapshot> Monitor::drain() {
    std::lock_guard lock(mutex_);
    std::vector<Snapshot> batch;
    batch.swap(ready_);
    return batch;
}

namespace {
struct Watch {
    HANDLE handle=INVALID_HANDLE_VALUE;
    PTP_WAIT wait{};
    bool recursive{},tracksFiles{};
    std::set<int> groups;
    void close() {
        if (wait) {
            SetThreadpoolWait(wait,nullptr,nullptr);
            WaitForThreadpoolWaitCallbacks(wait,TRUE);
            CloseThreadpoolWait(wait);
            wait=nullptr;
        }
        if (handle!=INVALID_HANDLE_VALUE) FindCloseChangeNotification(handle);
        handle=INVALID_HANDLE_VALUE;
    }
    ~Watch(){ close(); }
};
}

void Monitor::run(std::stop_token stop) {
    using namespace std::chrono_literals;
    std::map<fs::path,Watch,PathLess> watches;
    std::vector<Source> sources;
    // Native waits work beyond MAXIMUM_WAIT_OBJECTS. The callback only
    // wakes this thread. This thread owns the handles and all scanning.
    auto notify=[](PTP_CALLBACK_INSTANCE,void* context,PTP_WAIT,TP_WAIT_RESULT) {
        auto& monitor=*static_cast<Monitor*>(context);
        std::lock_guard lock(monitor.mutex_);
        monitor.notified_=true;
        monitor.signal_.notify_one();
    };
    using Clock=std::chrono::steady_clock;
    auto maintenance=Clock::now();
    unsigned version=0;
    bool poll=false;
    while (!stop.stop_requested()) {
        std::set<int> dirty,manual;
        bool rebuild=false;
        {
            std::unique_lock lock(mutex_);
            auto requested=[&]{return version!=revision_ || !requested_.empty() || !pendingFormats_.empty();};
            auto wake=[&]{return requested() || notified_;};
            if (watches.empty()) signal_.wait(lock,stop,wake);
            else {
                const auto deadline=poll?std::min(maintenance,Clock::now()+800ms):maintenance;
                signal_.wait_until(lock,stop,deadline,wake);
            }
            // Coalesce a copy/rename burst. A manual refresh, subscription
            // change or shutdown always interrupts the short delay.
            if (notified_ && !requested()) signal_.wait_for(lock,stop,150ms,requested);
            notified_=false;
            if (stop.stop_requested()) break;
            manual.swap(requested_);
            dirty=manual;
            if (version!=revision_) {
                version=revision_;
                sources=std::move(sources_);
                rebuild=true;
            }
            if (!pendingFormats_.empty()) {
                for (auto& source:sources) {
                    auto it=pendingFormats_.find(source.id);
                    if (it==pendingFormats_.end()) continue;
                    source.formats=it->second;
                    source.archiveCache.clear();
                    source.sheetStamps.clear();
                    source.probes.clear();
                    dirty.insert(source.id);
                }
                pendingFormats_.clear();
            }
        }
        // Never join a pending wait callback while holding mutex_.
        if (rebuild) {
            watches.clear();
            for (const auto& s:sources) {
                dirty.insert(s.id);
                auto watchFile=[&](const fs::path& path) {
                    auto& w=watches[path.parent_path()];
                    w.tracksFiles=true;
                    w.groups.insert(s.id);
                };
                for (const auto& f:s.folders) {
                    if (auto disk=archives::container(f.root);!disk.empty()) {
                        watchFile(disk);
                        continue;
                    }
                    auto& w=watches[f.root];
                    w.tracksFiles=true;
                    w.recursive|=f.recursive;
                    w.groups.insert(s.id);
                    if (f.root!=f.root.root_path())
                        watches[f.root.parent_path()].groups.insert(s.id);
                }
                auto watchTrack=[&](const fs::path& path) {
                    auto disk=archives::container(path);
                    watchFile(disk.empty()?path:disk);
                };
                for (const auto& item:s.singles) watchTrack(item.path);
                for (const auto& sheet:s.sheets) watchTrack(sheet);
            }
        }
        const bool check=!rebuild && Clock::now()>=maintenance;
        poll=false;
        bool offline=false;
        for (auto& [folder,watch]:watches) {
            if (stop.stop_requested()) return;
            bool rescan=false;
            if (watch.handle==INVALID_HANDLE_VALUE) {
                // Parent-only watches follow directory renames. Writing a
                // playlist or an unrelated file there must not rescan albums.
                DWORD filter=FILE_NOTIFY_CHANGE_DIR_NAME;
                if (watch.tracksFiles)
                    filter|=FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_SIZE|FILE_NOTIFY_CHANGE_LAST_WRITE;
                watch.handle=FindFirstChangeNotificationW(folder.c_str(),watch.recursive,filter);
                if (watch.handle!=INVALID_HANDLE_VALUE) {
                    watch.wait=CreateThreadpoolWait(notify,this,nullptr);
                    if (watch.wait) SetThreadpoolWait(watch.wait,watch.handle,nullptr);
                    rescan=true;
                } else rescan=check;
            } else {
                const DWORD result=WaitForSingleObject(watch.handle,0);
                if (result==WAIT_TIMEOUT && check && GetFileAttributesW(folder.c_str())==INVALID_FILE_ATTRIBUTES) {
                    watch.close();
                    rescan=true;
                } else if (result!=WAIT_TIMEOUT) {
                    rescan=true;
                    if (result!=WAIT_OBJECT_0 || !FindNextChangeNotification(watch.handle)) watch.close();
                    else if (watch.wait) SetThreadpoolWait(watch.wait,watch.handle,nullptr);
                }
            }
            offline|=watch.handle==INVALID_HANDLE_VALUE;
            poll|=watch.handle!=INVALID_HANDLE_VALUE && !watch.wait;
            if (rescan) dirty.insert(watch.groups.begin(),watch.groups.end());
        }
        if (check || rebuild) maintenance=Clock::now()+(offline?8s:60s);
        else if (offline) maintenance=std::min(maintenance,Clock::now()+8s);
        if (dirty.empty()) continue;
        // Albums commonly live side by side. Enumerating the same parent
        // once per album makes startup quadratic in the number of siblings.
        DirectoryMap directories;
        for (const auto& source:sources) {
            if (!dirty.contains(source.id)) continue;
            auto count=[&](const fs::path& path) {
                if (path==path.root_path()) return;
                auto disk=archives::container(path);
                ++directories[(disk.empty()?path:disk).parent_path()].remaining;
            };
            for (const auto& folder:source.folders) count(folder.root);
            for (const auto& file:source.singles) count(file.path);
        }
        for (auto& source:sources) {
            if (!dirty.contains(source.id)) continue;
            Snapshot data;
            data.id=source.id;
            data.manual=manual.contains(source.id);
            data.archiveCache=source.archiveCache;
            data.sheetStamps=source.sheetStamps;
            source.scan(data,directories,stop);
            std::erase_if(data.archiveCache,[&](const auto& item){return !data.packages.contains(item.first);});
            if (stop.stop_requested()) return;
            std::lock_guard lock(mutex_);
            if (revision_!=version) {requested_.merge(manual);break;}
            manual.erase(source.id);
            if (pendingFormats_.contains(source.id)) {
                if (data.manual) requested_.insert(source.id);
                continue;
            }
            // Results are reconciled in order. A subscription or filter
            // change that drops results also replaces or clears this cache.
            if (source.archiveCache!=data.archiveCache) source.archiveCache=data.archiveCache;
            if (source.sheetStamps!=data.sheetStamps) source.sheetStamps=data.sheetStamps;
            ready_.push_back(std::move(data));
            if (ready_.size()==1) PostMessageW(window_,changed,0,0);
        }
    }
}
