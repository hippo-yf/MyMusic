#include "monitor.h"
#include <algorithm>

namespace fs=std::filesystem;
// Directory metadata provides both the current spelling and the Windows file
// ID without opening each audio file. IDs only match within one parent.
void Monitor::Directory::read(const fs::path& dir,std::stop_token stop) {
    struct Handle {
        HANDLE h;
        ~Handle(){if (h!=INVALID_HANDLE_VALUE) CloseHandle(h);}
    } directory{CreateFileW(dir.c_str(),FILE_LIST_DIRECTORY,
        FILE_SHARE_DELETE|FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr)};
    if (directory.h==INVALID_HANDLE_VALUE) return;
    std::vector<unsigned char> buffer(64*1024);
    while (!stop.stop_requested() && GetFileInformationByHandleEx(directory.h,FileIdBothDirectoryInfo,
            buffer.data(),static_cast<DWORD>(buffer.size()))) {
        auto p=buffer.data();
        for (;;) {
            auto& record=*reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(p);
            bool folder=(record.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)!=0;
            fs::path name(std::wstring_view(record.FileName,record.FileNameLength/sizeof(wchar_t)));
            if ((folder && name!=L"." && name!=L"..") || (!folder && isAudio(name))) {
                FileStamp stamp{};
                if (!folder && !(record.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))
                    stamp={static_cast<uint64_t>(record.LastWriteTime.QuadPart),
                           static_cast<uint64_t>(record.EndOfFile.QuadPart)};
                entries.emplace(std::move(name),Entry{static_cast<uint64_t>(record.FileId.QuadPart),folder,stamp});
            }
            if (!record.NextEntryOffset) break;
            p+=record.NextEntryOffset;
        }
    }
}

SourceName Monitor::Directory::resolve(const fs::path& original,uint64_t known,bool folder,FileStamp& stamp) const {
    auto file=entries.find(original.filename());
    if (file==entries.end() && known) {
        // A different name is safe only if there is one unambiguous match.
        for (auto it=entries.begin();it!=entries.end();++it) {
            if (it->second.id!=known || it->second.folder!=folder) continue;
            if (file!=entries.end()) return {original,known};
            file=it;
        }
    }
    if (file==entries.end() || file->second.folder!=folder) return {original,known};
    stamp=file->second.stamp;
    return {original.parent_path()/file->first,file->second.id};
}

void Monitor::Source::scan(Snapshot& data,DirectoryMap& directories,std::stop_token stop) {
    auto resolve=[&](const fs::path& path,uint64_t& key,bool folder,FileStamp& stamp) {
        if (path==path.root_path()) return path;
        auto entry=directories.find(path.parent_path());
        auto& parent=entry->second;
        if (!parent.loaded) {
            parent.read(entry->first,stop);
            parent.loaded=true;
        }
        auto actual=parent.resolve(path,key,folder,stamp);
        if (!--parent.remaining) directories.erase(entry);
        if (actual.path!=path || actual.fileId!=key) data.names.emplace(path,actual);
        key=actual.fileId;
        return actual.path;
    };
    for (auto& f:folders) {
        if (stop.stop_requested()) return;
        FileStamp unused{};
        data.scanFolder(resolve(f.root,f.fileId,true,unused),f.recursive,stop);
    }
    for (auto& file:singles) {
        if (stop.stop_requested()) return;
        FileStamp stamp{};
        auto actual=resolve(file.path,file.fileId,false,stamp);
        if (stamp.modified && !data.manual) data.files.emplace(std::move(actual),stamp);
        else data.checkSingle(actual);
    }
}

void Playlist::refreshNames(const Snapshot& snapshot,Changes& changes) {
    std::vector<std::pair<FolderSource,fs::path>> moved;
    for (auto& folder:folders) {
        auto it=snapshot.names.find(folder.root);
        if (it==snapshot.names.end()) continue;
        auto& dest=it->second;
        if (folder.root!=dest.path) {
            moved.emplace_back(folder,dest.path);
            folder.root=dest.path;
            changes.renamed=true;
        }
        folder.fileId=dest.fileId;
        changes.identity=true;
    }
    if (folderName && !folders.empty()) {
        auto label=folders.front().root.filename().wstring();
        if (!label.empty() && label!=name) {
            name=std::move(label);
            changes.renamed=true;
        }
    }
    if (snapshot.names.empty()) return;
    auto rebase=[&](const fs::path& path) {
        for (auto& [source,dest]:moved)
            if (source.contains(path))
                return dest/path.native().substr(source.root.native().size()+1);
        return path;
    };
    if (!moved.empty()) {
        decltype(excluded) updated;
        for (const auto& path:excluded) updated.insert(rebase(path));
        excluded.swap(updated);
    }
    for (int i=0;i<size();++i) {
        auto& track=items[i];
        auto it=snapshot.names.find(track.path);
        if (it==snapshot.names.end() && moved.empty()) continue;
        auto path=rebase(track.path);
        if (it!=snapshot.names.end()) {
            path=it->second.path;
            track.fileId=it->second.fileId;
            changes.identity=true;
        }
        if (path==track.path) continue;
        if (!track.title.empty() && track.title==track.nameView()) track.useFilename();
        track.path=std::move(path);
        track.requested=false;
        if (i==current) changes.selectedRenamed=true;
        changes.renamed=true;
        ++changes.updated;
    }
}
