#include "monitor.h"
#include <chrono>

namespace fs=std::filesystem;

Monitor::Monitor(HWND window):window_(window),thread_([this](std::stop_token stop){run(stop);}){}

void Monitor::follow(const Library& library) {
    std::vector<Source> next;
    auto followList=[&](const Playlist& list) {
        Source source{list.id,list.folders,{}};
        for (const auto& track:list.items)
            if (!list.linked(track.path)) source.singles.push_back({track.path,track.fileId});
        next.push_back(std::move(source));
    };
    if (library.singles.size()) followList(library.singles);
    for (const auto& list:library.groups) followList(list);
    std::lock_guard lock(mutex_);
    sources_=std::move(next);
    for (const auto& result:ready_) if (result.manual) requested_.insert(result.id);
    ready_.clear();
    ++revision_;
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
    bool recursive{},tracksFiles{};
    std::set<int> groups;
    void close() {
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
    unsigned version=0, tick=0;
    while (!stop.stop_requested()) {
        std::set<int> dirty,manual;
        {
            std::unique_lock lock(mutex_);
            auto needsScan=[&]{return version!=revision_ || !requested_.empty();};
            if (watches.empty()) signal_.wait(lock,stop,needsScan);
            else signal_.wait_for(lock,stop,800ms,needsScan);
            manual.swap(requested_);
            dirty=manual;
            if (stop.stop_requested()) break;
            if (version!=revision_) {
                version=revision_;
                sources=std::move(sources_);
                watches.clear();
                for (auto& s:sources) {
                    dirty.insert(s.id);
                    for (const auto& f:s.folders) {
                        auto& w=watches[f.root];
                        w.tracksFiles=true;
                        w.recursive|=f.recursive;
                        w.groups.insert(s.id);
                        if (f.root!=f.root.root_path())
                            watches[f.root.parent_path()].groups.insert(s.id);
                    }
                    for (auto& item:s.singles) {
                        auto& w=watches[item.path.parent_path()];
                        w.tracksFiles=true;
                        w.groups.insert(s.id);
                    }
                }
            }
        }
        ++tick;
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
                // Unsupported filesystems and disconnected drives get a slow fallback.
                rescan=watch.handle!=INVALID_HANDLE_VALUE || tick%10==0;
            } else {
                DWORD result=WaitForSingleObject(watch.handle,0);
                if (result==WAIT_TIMEOUT && tick%10==0 && GetFileAttributesW(folder.c_str())==INVALID_FILE_ATTRIBUTES) {
                    watch.close();
                    rescan=true;
                } else if (result!=WAIT_TIMEOUT) {
                    rescan=true;
                    if (result!=WAIT_OBJECT_0 || !FindNextChangeNotification(watch.handle)) watch.close();
                }
            }
            if (rescan) dirty.insert(watch.groups.begin(),watch.groups.end());
        }
        if (dirty.empty()) continue;
        // Albums commonly live side by side. Enumerating the same parent
        // once per album makes startup quadratic in the number of siblings.
        DirectoryMap directories;
        for (const auto& source:sources) {
            if (!dirty.contains(source.id)) continue;
            for (const auto& folder:source.folders)
                if (folder.root!=folder.root.root_path()) ++directories[folder.root.parent_path()].remaining;
            for (const auto& file:source.singles)
                if (file.path!=file.path.root_path()) ++directories[file.path.parent_path()].remaining;
        }
        for (auto& source:sources) {
            if (!dirty.contains(source.id)) continue;
            Snapshot data;
            data.id=source.id;
            data.manual=manual.contains(source.id);
            source.scan(data,directories,stop);
            if (stop.stop_requested()) return;
            std::lock_guard lock(mutex_);
            if (revision_!=version) {requested_.merge(manual);break;}
            manual.erase(source.id);
            ready_.push_back(std::move(data));
            if (ready_.size()==1) PostMessageW(window_,changed,0,0);
        }
    }
}
