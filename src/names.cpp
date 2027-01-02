#include "monitor.h"
#include "archive.h"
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
            folder|=archives::supported(name);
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
    std::map<fs::path,fs::path,PathLess> renamedArchives;
    auto resolve=[&](const fs::path& path,uint64_t& key,bool folder,FileStamp& stamp) {
        if (path==path.root_path()) return path;
        // A selected subfolder or single member shares the Windows file
        // identity of its container. Preserve its suffix across a rename.
        const auto disk=archives::container(path);
        const auto& physical=disk.empty()?path:disk;
        auto entry=directories.find(physical.parent_path());
        if (entry==directories.end()) return path;
        auto& parent=entry->second;
        if (!parent.loaded) {
            parent.read(entry->first,stop);
            parent.loaded=true;
        }
        auto actual=parent.resolve(physical,key,folder || !disk.empty(),stamp);
        if (!disk.empty() && actual.path!=disk) renamedArchives.emplace(disk,actual.path);
        if (physical.native().size()<path.native().size())
            actual.path/=path.native().substr(physical.native().size()+1);
        if (!--parent.remaining) directories.erase(entry);
        if (actual.path!=path || actual.fileId!=key) data.names.emplace(path,actual);
        key=actual.fileId;
        return actual.path;
    };
    for (auto& f:folders) {
        if (stop.stop_requested()) return;
        FileStamp unused{};
        data.scanFolder(resolve(f.root,f.fileId,true,unused),f.recursive,stop,formats);
    }
    for (auto& file:singles) {
        if (stop.stop_requested()) return;
        FileStamp stamp{};
        auto actual=resolve(file.path,file.fileId,false,stamp);
        if (stamp.modified && !data.manual) data.files.emplace(std::move(actual),stamp);
        else data.checkSingle(actual,formats);
    }
    for (const auto& sheet:sheets) {
        const auto disk=archives::container(sheet);
        if (!disk.empty()) {
            const auto& actual=renamedArchives.contains(disk)?renamedArchives.at(disk):disk;
            if (!data.includeArchive(actual,formats) || data.unchangedArchives.contains(actual)) continue;
        }
        if (auto it=renamedArchives.find(disk);it!=renamedArchives.end()) {
            auto path=it->second/sheet.native().substr(disk.native().size()+1);
            data.sheets.insert(path);
            data.names.emplace(sheet,SourceName{path});
        } else data.sheets.insert(sheet);
    }
    data.readCues(stop,&probes,formats);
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
        auto label=archives::folderName(folders.front().root);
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
    const auto selected=valid(current)?&items[current]:nullptr;
    visitStored([&](Track& track) {
        auto it=snapshot.names.find(track.path);
        if (it==snapshot.names.end() && moved.empty()) return;
        auto path=rebase(track.path);
        if (it!=snapshot.names.end()) {
            path=it->second.path;
            track.fileId=it->second.fileId;
            changes.identity=true;
        }
        if (path==track.path) return;
        if (!track.part && !track.title.empty() && track.title==track.nameView()) track.useFilename();
        if (track.part) {
            auto part=std::make_shared<cue::Part>(*track.part);
            auto sheet=snapshot.names.find(part->sheet);
            part->sheet=sheet!=snapshot.names.end()?sheet->second.path:
                samePath(part->sheet,track.path)?path:rebase(part->sheet);
            track.part=std::move(part);
        }
        track.path=std::move(path);
        track.requested=false;
        if (&track==selected) changes.selectedRenamed=true;
        changes.renamed=true;
        ++changes.updated;
    });
}
