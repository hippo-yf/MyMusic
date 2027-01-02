#include "library.h"
#include "navidrome.h"
#include "archive.h"
#include "seek_index.h"
#include <windows.h>
#include "cover_cache.h"
#include "lyrics.h"
#include "playlist_binary.h"
#include <cmath>
#include <cwctype>
#include <winrt/base.h>
#include <algorithm>
#include <bit>
#include <fstream>
#include <iomanip>
#include <map>
#include <random>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;
namespace {
// Map the twelve legacy text slots to their nearest eight-band positions.
constexpr std::array oldBandMap{0,1,1,2,2,3,4,5,5,6,6,7};
Bands readGains(std::istream& input,bool v2) {
    Bands result{};
    if (v2) {
        for (int i:{1,3,5,6}) input>>result[i];
    } else {
        std::array<int,oldBandMap.size()> old{};
        for (int& value:old) {
            input>>value;
            value=std::clamp(value,-12,12);
        }
        Bands count{};
        for (size_t j=0;j<old.size();++j) {
            result[oldBandMap[j]]+=old[j];
            ++count[oldBandMap[j]];
        }
        for (int i=0;i<result.size();++i)
            result[i]=static_cast<int>(std::lround(double(result[i])/count[i]));
    }
    for (int& value:result) value=std::clamp(value,-12,12);
    return result;
}

// Older versions read the eight-band approximation and ignore this suffix.
// If an extension is incomplete, retain the valid legacy values.
void readCurve(std::istream& input,Bands& curve) {
    std::string tag;
    int count{};
    if (!(input>>tag>>count) || tag!="EQ" || count<Bands::minimum || count>Bands::maximum) return;
    auto exact=Bands::flat(count);
    for (int& db:exact) {
        if (!(input>>db)) return;
        db=std::clamp(db,-12,12);
    }
    curve=exact;
}

// Saved collection indices start at zero, with -1 meaning no selection.
constexpr int savedSingles=-2;

FileStamp stampFrom(const auto& data) {
    return {(uint64_t(data.ftLastWriteTime.dwHighDateTime)<<32)|data.ftLastWriteTime.dwLowDateTime,
            (uint64_t(data.nFileSizeHigh)<<32)|data.nFileSizeLow};
}
}

bool PathLess::operator()(const fs::path& a,const fs::path& b) const {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_LESS_THAN;
}

bool samePath(const fs::path& a,const fs::path& b) {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}

FileStamp fileStamp(const fs::path& path) {
    if (archives::inside(path)) return archives::stat(path);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&data)) return {};
    return stampFrom(data);
}

void Track::setAlbum(std::wstring name,const Track* previous) {
    static const auto empty=std::make_shared<const std::wstring>();
    if (name.empty()) album=empty;
    else if (previous && previous->album && *previous->album==name) album=previous->album;
    else album=std::make_shared<const std::wstring>(std::move(name));
}

bool Track::updateStamp(FileStamp stamp,bool force) {
    if (!stamp.modified || (!force && modified==stamp.modified && info.bytes==stamp.bytes)) return false;
    if (modified) {
        coverKnown=false;
        coverId.reset();
        storedCover={};
    }
    if (!part) {
        useFilename();
        artist.clear();
        album.reset();
    }
    info={stamp.bytes};
    duration=partDuration(0);
    level={};
    levelFailed=false;
    modified=stamp.modified;
    access=TrackAccess::full;
    tagsFailed=false;
    cached=false;
    unavailable=false;
    return true;
}

uint32_t ImportFilter::type(const fs::path& path) {
    // Check the ASCII suffix directly. A leading dot alone is a filename.
    const std::wstring_view name=path.native();
    const auto dot=name.rfind(L'.');
    if (!dot || dot==name.npos || name.size()-dot>5 ||
        name[dot-1]==L'\\' || name[dot-1]==L'/' || name[dot-1]==L':') return 0;
    wchar_t lower[5];
    const auto suffix=name.substr(dot);
    for (size_t i=0;i<suffix.size();++i) {
        const auto c=suffix[i];
        lower[i]=c>=L'A' && c<=L'Z'?static_cast<wchar_t>(c+32):c;
    }
    const std::wstring_view ext(lower,suffix.size());
    for (size_t i=0;i<std::size(extensions);++i)
        if (extensions[i]==ext) return 1u<<i;
    return 0;
}

bool isAudio(const fs::path& path) {
    return (ImportFilter::type(path)&~ImportFilter::sheet)!=0;
}

std::wstring ImportFilter::archiveType(const fs::path& disk) {
    auto ext=disk.extension().wstring();
    auto stem=disk.stem();
    if (ext==L".001" && archives::supported(stem)) return archiveType(stem);
    if (!_wcsicmp(stem.extension().c_str(),L".tar")) ext=L".tar"+ext;
    if (!ext.empty() && ext.front()==L'.') ext.erase(0,1);
    for (auto& c:ext) c=std::towupper(c);
    return ext;
}

bool ImportFilter::allowsArchive(const fs::path& disk) const {
    return !skipArchives && (blockedArchives.empty() || !blockedArchives.contains(archiveType(disk)));
}

bool ImportFilter::allowsContainer(const fs::path& path) const {
    if (!filtersArchives()) return true;
    const auto disk=archives::container(path);
    return disk.empty() || allowsArchive(disk);
}

bool Snapshot::includeArchive(const fs::path& disk,const ImportFilter& filter) {
    if (!packages.insert(disk).second) return !skippedArchives.contains(disk);
    if (!filter.allowsArchive(disk)) {
        skippedArchives.insert(disk);
        archiveCache.erase(disk);
        return false;
    }
    if (auto it=archiveCache.find(disk);it!=archiveCache.end()) {
        auto& saved=it->second;
        // Only query Windows file attributes, never the archive directory.
        // Pre-cache playlists have a timestamp but no outer byte count.
        const auto stamp=fileStamp(disk);
        const bool same=stamp.modified && stamp.modified==saved.file.modified &&
                        (saved.file.bytes==UINT64_MAX || stamp.bytes==saved.file.bytes) &&
                        std::all_of(saved.volumes.begin(),saved.volumes.end(),
                            [](const auto& v){return fileStamp(v.first)==v.second;});
        if (!manual && same) {
            saved.file=stamp;
            unchangedArchives.insert(disk);
        } else {
            if (!same && stamp.modified) changedArchives.insert(disk);
            archiveCache.erase(it);
        }
    }
    return true;
}

// A directory listing already supplies sizes and last-write times. Do not
// open each song to validate unchanged metadata on startup or after a rename.
void Snapshot::scanFolder(const fs::path& root,bool recursive,std::stop_token stop,const ImportFilter& filter) {
    auto scanArchive=[&](const fs::path& disk,const fs::path& folder) {
        if (!includeArchive(disk,filter) || unchangedArchives.contains(disk)) return true;
        archives::Error error{};
        auto index=archives::list(disk,stop,manual,&error);
        if (!index) {
            unreadableArchives.insert(disk);
            archiveLibraryMissing|=error==archives::Error::library;
            return false;
        }
        skippedMembers|=index->encrypted || index->oversize;
        archiveCache.try_emplace(disk,ArchiveState{index->stamp,index->volumes});
        FolderSource range{folder,recursive};
        for (const auto& [name,entry]:index->files) {
            if (stop.stop_requested()) return false;
            auto path=disk/name;
            if (!range.contains(path)) continue;
            if (isAudio(name)) files.emplace(std::move(path),FileStamp{index->modified,entry.bytes});
            else if (cue::isSheet(name)) sheets.insert(std::move(path));
        }
        return true;
    };
    if (auto disk=archives::container(root);!disk.empty()) {
        if (scanArchive(disk,root)) scanned.push_back({root,recursive});
        else ++inaccessible;
        return;
    }
    struct Search {
        HANDLE handle;
        ~Search() { if (handle!=INVALID_HANDLE_VALUE) FindClose(handle); }
    };
    Paths pending{root};
    bool online=true;
    while (!pending.empty() && !stop.stop_requested()) {
        auto folder=std::move(pending.back());
        pending.pop_back();
        WIN32_FIND_DATAW data{};
        Search search{FindFirstFileExW((folder/L"*").c_str(),FindExInfoBasic,&data,FindExSearchNameMatch,nullptr,0)};
        if (search.handle==INVALID_HANDLE_VALUE) {
            // A partial listing must not erase cached tracks on an offline drive.
            if (GetLastError()!=ERROR_FILE_NOT_FOUND) online=false;
            continue;
        }
        do {
            if (stop.stop_requested()) return;
            std::wstring_view name=data.cFileName;
            if (name==L"." || name==L"..") continue;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (recursive && !(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    pending.push_back(folder/data.cFileName);
            } else {
                auto path=folder/data.cFileName;
                if (isAudio(path)) files.emplace(std::move(path),stampFrom(data));
                else if (cue::isSheet(path)) sheets.insert(std::move(path));
                else if (recursive && !(data.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) &&
                         archives::supported(path) && archives::firstPart(path).empty() && !scanArchive(path,path))
                    ++inaccessible;
            }
        } while (FindNextFileW(search.handle,&data));
        if (GetLastError()!=ERROR_NO_MORE_FILES) online=false;
    }
    std::error_code ec;
    if (online && !stop.stop_requested() && fs::is_directory(root,ec))
        scanned.push_back({root,recursive});
    else ++inaccessible;
}

void Snapshot::checkSingle(const fs::path& path,const ImportFilter& filter) {
    fs::path disk;
    if (archives::inside(path,&disk)) {
        if (!includeArchive(disk,filter) || unchangedArchives.contains(disk)) return;
        auto index=archives::list(disk,{},manual && !archiveCache.contains(disk));
        FileStamp stamp{};
        if (index) {
            archiveCache.try_emplace(disk,ArchiveState{index->stamp,index->volumes});
            const auto member=index->files.find(path.native().substr(disk.native().size()+1));
            if (member!=index->files.end()) stamp={index->modified,member->second.bytes};
        } else ++inaccessible;
        if (manual && index && !stamp.modified) deleted.insert(path);
        else files.emplace(path,stamp);
        return;
    }
    WIN32_FILE_ATTRIBUTE_DATA data{};
    const bool found=GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&data)!=FALSE;
    const auto reason=found?ERROR_SUCCESS:GetLastError();
    const bool directory=found && (data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY);
    if (manual && (!found || directory)) {
        std::error_code ec;
        // An unavailable drive or an access error is not evidence of deletion.
        if ((directory || reason==ERROR_FILE_NOT_FOUND || reason==ERROR_PATH_NOT_FOUND) &&
            fs::is_directory(path.parent_path(),ec)) {
            deleted.insert(path);
            return;
        }
        ++inaccessible;
    }
    files.emplace(path,found && !directory ? stampFrom(data) : FileStamp{});
}

Paths collectAudio(const Paths& input, bool recursive, std::stop_token stop) {
    Paths files;
    for (const auto& path : input) {
        if (stop.stop_requested()) break;
        if (!archives::supported(path) && archives::regular(path)) {
            if (isAudio(path)) files.push_back(path);
            continue;
        }
        Snapshot snapshot;
        snapshot.scanFolder(path,recursive,stop);
        for (auto& [song,stamp]:snapshot.files) files.push_back(song);
    }
    return files;
}

void Snapshot::readCues(std::stop_token stop,CueProbes* probes,ImportFilter filter) {
    parts.clear();
    unchangedSheets.clear();
    FileMap previous;
    previous.swap(sheetStamps);
    if (probes) {
        if (manual) probes->clear();
        else std::erase_if(*probes,[&](const auto& item){return !files.contains(item.first);});
    }
    // A separate sheet with track names takes precedence over an embedded index.
    for (const auto& sheet:sheets) {
        if (stop.stop_requested()) return;
        if (filter.blocked&ImportFilter::sheet) break;
        if (!archives::inside(sheet)) {
            const auto stamp=fileStamp(sheet);
            if (!stamp.modified) continue;
            sheetStamps.emplace(sheet,stamp);
            auto last=previous.find(sheet);
            if (!manual && last!=previous.end() && last->second==stamp) {
                unchangedSheets.insert(sheet);
                continue;
            }
        }
        for (auto& song:cue::read(sheet,stop,&filter,this)) {
            if (!files.contains(song.path) || (filter.active() && !filter.allows(song.path))) continue;
            auto& tracks=parts[song.path];
            if (tracks.empty() || samePath(tracks.front().part.sheet,sheet))
                tracks.push_back(std::move(song));
        }
    }
    fs::path lastArchive;
    for (const auto& [path,stamp]:files) {
        if (stop.stop_requested()) return;
        // An embedded-index probe would decompress every FLAC/APE in the
        // archive. Only read the small external sheets during a folder scan.
        if (!stamp.modified || !cue::mayContainSheet(path) ||
            archives::inside(path,&lastArchive)) continue;
        if (filter.blocked && !filter.allows(path)) continue;
        if (auto hit=parts.find(path);hit!=parts.end()) {
            if (probes) (*probes)[path]={stamp,hit->second.front().part.sheet};
            continue;
        }
        if (probes) {
            auto found=probes->find(path);
            if (found!=probes->end()) {
                const auto& known=found->second;
                if (known.external.empty()?known.file==stamp:unchangedSheets.contains(known.external)) continue;
            }
        }
        auto tracks=cue::read(path,stop);
        if (stop.stop_requested()) return;
        if (!tracks.empty()) parts.emplace(path,std::move(tracks));
        if (probes) (*probes)[path]={stamp,{}};
    }
}

void Track::assignPart(const cue::Song& song) {
    const double full=part && !part->range.end && duration>0?part->range.start+duration:0;
    if (part && part->range!=song.part.range) {level={};levelFailed=false;}
    part=std::make_shared<cue::Part>(song.part);
    requested=false;
    path=song.path;
    filenameTitle=false;
    title=song.title.empty()?L"曲目 "+std::to_wstring(song.part.number):song.title;
    artist=song.artist;
    setAlbum(song.album);
    duration=partDuration(full);
}

int Playlist::appendCue(const cue::Songs& songs) {
    if (songs.empty()) return -1;
    int first=-1;
    for (const auto& song:songs) {
        if (!formats.allows(song.path,song.part)) continue;
        excluded.erase(song.path);
        auto it=std::find_if(items.begin(),items.end(),[&](const Track& t) {
            return (!t.part || t.trackNumber()==song.part.number) && samePath(song.path,t.path);
        });
        const int index=int(it-items.begin());
        if (first<0) first=index;
        if (it==items.end()) items.emplace_back().assignPart(song);
        else if (!it->part || *it->part!=song.part) {
            it->assignPart(song);
            it->level={};it->cached=false;
        }
        items[index].direct=true;
    }
    return first<0?-1:applyOrder(first);
}

bool Track::remote() const {return navidrome::remote(path);}

int Playlist::appendRemote(std::vector<Track> tracks) {
    const int before=size();
    int firstAdded=-1;
    std::vector<size_t> keep;
    keep.reserve(tracks.size());
    {
        // Remote IDs are canonical lowercase ASCII. Borrow their strings until
        // the deduplication pass ends, before moving either vector.
        std::unordered_map<std::wstring_view,int> known;
        known.reserve(items.size()+tracks.size());
        for (int i=0;i<before;++i) if (items[i].remote()) known.emplace(items[i].path.native(),i);
        for (size_t i=0;i<tracks.size();++i) {
            auto& track=tracks[i];
            if (!navidrome::validReference(track.path) || !isAudio(track.path) ||
                (formats.active() && !formats.allows(track.path))) continue;
            auto [it,added]=known.try_emplace(track.path.native(),before+int(keep.size()));
            if (firstAdded<0) firstAdded=it->second;
            if (!added) continue;
            track.direct=track.cached=track.coverKnown=true;
            track.access=TrackAccess::cacheOnly;
            keep.push_back(i);
        }
    }
    if (keep.empty()) return firstAdded;
    if (items.empty() && keep.size()==tracks.size()) items=std::move(tracks);
    else {
        items.reserve(items.size()+keep.size());
        for (auto i:keep) items.push_back(std::move(tracks[i]));
    }
    return applyOrder(firstAdded);
}

int Playlist::append(const Paths& paths) {
    std::map<fs::path, int, PathLess> known;
    for (int i = 0; i < size(); ++i) known.emplace(items[i].path, i);
    const int before = size();
    int firstAdded = -1;
    for (const auto& path : paths) {
        const auto type=ImportFilter::type(path);
        if (!(type&~ImportFilter::sheet)) continue;
        auto normal = path.lexically_normal();
        if ((formats.blocked&type) || !formats.allowsContainer(normal)) continue;
        excluded.erase(normal);
        auto [it, added] = known.try_emplace(normal, size());
        if (firstAdded < 0) firstAdded = it->second;
        if (added) {
            auto& track=items.emplace_back();
            track.path=std::move(normal);
            track.useFilename();
        }
        items[it->second].direct=true;
    }
    return size()==before ? firstAdded : applyOrder(firstAdded);
}

bool Playlist::hasFilteredFiles() const {
    if (!formats.active()) return false;
    if (formats.filtersArchives() && skippedArchives_) return true;
    if (!filteredOut.empty()) return true;
    // Check the scan totals, not the entire album, on each header repaint.
    // Unused CUE sheets may be counted even when their format is enabled.
    for (auto mask=formats.blocked&ImportFilter::all;mask;mask&=mask-1)
        if (unlistedFiles_[std::countr_zero(mask)]) return true;
    return false;
}

ImportFilter::Counts Playlist::fileCounts() const {
    auto counts=unlistedFiles_;
    // Several virtual tracks can share an image and an external sheet. An
    // embedded index has no file of its own. A whole-file fallback can also
    // coexist with hidden external parts, so count their source just once.
    std::set<fs::path,PathLess> split;
    auto collect=[&](const Track& t) {
        if (!t.part) return;
        split.insert(t.path);
        if (cue::isSheet(t.part->sheet)) split.insert(t.part->sheet);
    };
    for (const auto& t:items) collect(t);
    for (const auto& entry:filteredOut) collect(entry.track);
    auto count=[&](const fs::path& path) {
        if (!formats.allowsContainer(path)) return;
        if (auto type=ImportFilter::type(path)) ++counts[std::countr_zero(type)];
    };
    for (const auto& file:split) count(file);
    for (const auto& t:items) if (!t.part && !split.contains(t.path)) count(t.path);
    for (const auto& entry:filteredOut)
        if (!entry.track.part && !split.contains(entry.track.path)) count(entry.track.path);
    return counts;
}

Changes Playlist::setFormats(ImportFilter filter) {
    if (filter!=formats) {
        archiveCache.clear();
        sheetStamps.clear();
    }
    formats=filter;
    Changes changes;
    // A folder can supply the whole audio file (or its embedded index)
    // while an external CUE is disabled. Restore the original parts once.
    std::set<fs::path,PathLess> restoredSheets;
    for (const auto& entry:filteredOut) {
        const auto& t=entry.track;
        if (!accepts(t)) continue;
        ++changes.added;
        if (t.part && cue::isSheet(t.part->sheet)) restoredSheets.insert(t.path);
    }
    auto replaced=[&](const Track& t) {
        return !restoredSheets.empty() && (!t.part || !cue::isSheet(t.part->sheet)) &&
               restoredSheets.contains(t.path);
    };
    for (const auto& t:items)
        if (!accepts(t) || replaced(t)) ++changes.removed;
    if (!changes) return changes;

    if (filteredOut.empty())
        canRestoreOrder_=!manualOrder && (sorting.field==SortField::chapter || sorting.field==SortField::filename);
    const auto selected=valid(current)?&items[current]:nullptr;
    int cursor=-1;
    std::vector<Track> visible;
    std::vector<FilteredTrack> hidden;
    visible.reserve(size()+changes.added-changes.removed);
    hidden.reserve(filteredOut.size()+changes.removed-changes.added);
    visitStored([&](Track& track) {
        const bool replace=replaced(track);
        const bool keep=!replace && accepts(track);
        if (&track==selected) {
            cursor=static_cast<int>(visible.size());
            changes.selectedFiltered=!keep;
        }
        if (keep) visible.push_back(std::move(track));
        else if (!replace) {
            track.requested=false;
            hidden.push_back({static_cast<int>(visible.size()),std::move(track)});
        }
    });
    filteredOut.swap(hidden);
    items.swap(visible);
    if (changes.selectedFiltered) {
        resumeSeconds.reset();
        if (mode==Mode::reverse && cursor>0) --cursor;
    }
    current=cursor<0?first():std::min(cursor,size()-1);
    if (changes.added && (!canRestoreOrder_ || !restoredSheets.empty())) applyOrder();
    else resetShuffle();
    return changes;
}

int Playlist::applyOrder(int target) {
    resetShuffle();
    // A random sequence stays in place until the user explicitly rolls it again.
    if (!manualOrder && sorting.field!=SortField::random) return sortBy(sorting,target);
    if (!valid(current)) current=first();
    return target;
}

void Playlist::resetShuffle() {
    bag_.clear();
    history_.clear();
    forward_.clear();
}

void Playlist::setMode(Mode next) {
    mode = next;
    resetShuffle();
}

void Playlist::select(int index) {
    if (!valid(index)) return;
    current = index;
    resumeSeconds.reset();
    resetShuffle();
}

Track Playlist::remove(int index,bool reordering) {
    if (!valid(index)) return {};
    if (index==current) resumeSeconds.reset();
    if (linked(items[index].path)) excluded.insert(items[index].path);
    // Explicit removal also removes a hidden alternative for the same file.
    if (!reordering) std::erase_if(filteredOut,[&](FilteredTrack& entry) {
        if (entry.before>index) --entry.before;
        return !items[index].part && samePath(entry.track.path,items[index].path);
    });
    auto removed=std::move(items[index]);
    items.erase(items.begin() + index);
    if (index < current || current >= size() || (index==current && current>0 && mode==Mode::reverse))
        --current;
    if (items.empty() && filteredOut.empty()) manualOrder=false;
    resetShuffle();
    return removed;
}

void Playlist::clear() {
    catalogKey.clear();
    manualOrder=folderName=false;
    canRestoreOrder_=false;
    sorting={};
    folders.clear();
    excluded.clear();
    items.clear();
    filteredOut.clear();
    unlistedFiles_={};
    packages_.clear();
    archiveCache.clear();
    sheetStamps.clear();
    skippedArchives_=false;
    current = -1;
    resumeSeconds.reset();
    resetShuffle();
}

bool Playlist::advance(int direction, bool automatic) {
    if (items.empty()) return false;
    resumeSeconds.reset();
    if (automatic && mode == Mode::order && current == size() - 1) return false;
    if (automatic && mode == Mode::reverse && current == 0) return false;
    if (mode == Mode::reverse) direction = -direction;
    if (automatic && mode == Mode::repeat) return true;
    if (mode != Mode::shuffle || size() == 1) {
        current = (current + direction + size()) % size();
        return true;
    }
    if (direction < 0 && !history_.empty()) {
        forward_.push_back(current);
        current = history_.back();
        history_.pop_back();
        return true;
    }
    if (history_.size() >= 1024) history_.erase(history_.begin());
    history_.push_back(current);
    if (!forward_.empty()) {
        current = forward_.back();
        forward_.pop_back();
    } else {
        if (bag_.empty()) {
            for (int i = 0; i < size(); ++i)
                if (i != current) bag_.push_back(i);
            // The history and bag belong to the album. A generator is
            // needed only on the thread that actually requests shuffle.
            static thread_local std::mt19937 generator{std::random_device{}()};
            std::shuffle(bag_.begin(),bag_.end(),generator);
        }
        current = bag_.back();
        bag_.pop_back();
    }
    return true;
}

Playlist& Library::create(std::wstring name) {
    auto& group = groups.emplace_back();
    group.id = nextId_++;
    group.name = std::move(name);
    group.setMode(mode);
    targetId = group.id;
    return group;
}

Playlist& Library::insertDefault(Playlist list,size_t preceding) {
    list.id=defaultId=nextId_++;
    list.name=L"默认专辑";
    list.setMode(mode);
    return *groups.insert(groups.begin()+preceding,std::move(list));
}

Playlist& Library::defaultAlbum() {
    if (auto list=find(defaultId)) return *list;
    return insertDefault({},0);
}

Library::OpenMatches Library::matchOpenFiles(const Paths& paths) const {
    OpenMatches matches;
    for (const auto& path:paths) matches.try_emplace(path);
    size_t remaining=matches.size();
    if (!remaining) return matches;
    // Only visible tracks are playable. Search in saved album order,
    // independent of temporary search results and collapsed rows.
    for (const auto& album:groups) {
        for (int i=0;i<album.size();++i) {
            auto hit=matches.find(album.items[i].path);
            if (hit==matches.end() || hit->second.group) continue;
            hit->second={album.id,i};
            if (!--remaining) return matches;
        }
    }
    return matches;
}

void Library::restoreSingles(Playlist singles,size_t preceding) {
    if (!singles.hasSources() && !singles.savedPlayback && !singles.eqSource) return;
    // Legacy headers could sit between loose tracks. Keep the new album at
    // the first loose track, preserving both album order and track order.
    insertDefault(std::move(singles),std::min(preceding,groups.size()));
    legacyFile_=coverFile_;
}

Playlist* Library::find(int id) {
    if (!id) return nullptr;
    auto it = std::find_if(groups.begin(), groups.end(), [id](const auto& g) { return g.id == id; });
    return it == groups.end() ? nullptr : &*it;
}

Track* Library::current() {
    auto group = active();
    return group && group->valid(group->current) ? &group->items[group->current] : nullptr;
}

std::optional<Bands>& Library::eqSource() {
    if (auto list=active()) return list->eqSource;
    return initialEqSource_;
}

void Library::activate(int id) {
    if (id==activeId) return;
    auto next=id?find(id):nullptr;
    if (id && !next) return;
    auto previous=active();
    if (previous) previous->savedPlayback=PlaybackSettings{rate,gains,currentPreset()?selectedPreset:-1,keepPitch};
    // Honor adjustments made before the first track is selected. Once a
    // playlist is active, never carry its settings into an unplayed album.
    if (!previous && next && !next->savedPlayback) {
        next->eqSource=initialEqSource_;
    } else {
        const auto settings=next && next->savedPlayback?*next->savedPlayback:PlaybackSettings{};
        rate=settings.rate;
        keepPitch=settings.keepPitch;
        gains=settings.gains;
        selectedPreset=settings.selectedPreset;
    }
    initialEqSource_.reset();
    if (next) next->savedPlayback.reset();
    activeId=id;
}

void Library::releaseAlbumData(int id) {
    // Only compare against cached paths. Do not stat every track on the UI
    // thread, particularly when an album lives on an unplugged drive.
    const auto seek=SeekIndex::cachedPath();
    bool releaseSeek=false;
    const auto roots=archives::cachedRoots();
    std::map<fs::path,FolderSource,PathLess> prefixes;
    for (const auto& root:roots) prefixes.emplace(root.native()+L"\\",FolderSource{root,true});
    std::set<fs::path,PathLess> removed;
    auto collect=[&](Playlist& group,bool deleting) {
        auto reference=[&](const fs::path& root) {
            if (deleting) removed.insert(root);
            else removed.erase(root);
        };
        for (const auto& source:group.folders) {
            for (const auto& [_,archive]:prefixes)
                if (samePath(source.root,archive.root) || archive.contains(source.root) ||
                    (source.recursive && source.contains(archive.root))) reference(archive.root);
        }
        group.visitStored([&](const Track& track) {
            if (deleting && !track.coverKey().empty()) removedCovers_.insert(track.coverKey());
            if (!seek.empty() && samePath(track.path,seek)) releaseSeek=deleting;
            auto it=prefixes.upper_bound(track.path);
            if (it!=prefixes.begin()) {
                const auto& archive=std::prev(it)->second;
                if (archive.contains(track.path)) reference(archive.root);
            }
        });
    };
    for (auto& group:groups) if (!id || group.id==id) collect(group,true);
    if (id) for (auto& group:groups)
        if (group.id!=id && (releaseSeek || !removed.empty())) collect(group,false);
    if (releaseSeek) SeekIndex::discard(seek);
    for (const auto& root:removed) archives::discard(root);
}

void Library::remove(int id) {
    if (!id || !find(id)) return;
    releaseAlbumData(id);
    if (activeId==id) activate(0);
    if (defaultId==id) defaultId=0;
    std::erase_if(groups, [id](const auto& g) { return g.id == id; });
    if (targetId==id) targetId=groups.empty()?0:groups.front().id;
}

void Library::clearAlbum(int id) {
    if (auto group=find(id)) {
        releaseAlbumData(id);
        group->clear();
    }
}

void Library::clear() {
    releaseAlbumData(0);
    initialEqSource_.reset();
    groups.clear();
    activeId = targetId = defaultId = 0;
}

void Library::setMode(Mode value) {
    mode = value;
    for (auto& group : groups) group.setMode(value);
}

void Playlist::addFolder(fs::path root,bool recursive) {
    root=root.lexically_normal();
    if (!root.is_absolute()) return;
    if (root!=root.root_path() && root.filename().empty()) root=root.parent_path();
    for (auto& source:folders) {
        if (samePath(source.root,root)) {
            if (recursive && !source.recursive) {
                archiveCache.clear();
                sheetStamps.clear();
            }
            source.recursive|=recursive;
            return;
        }
    }
    if (!archiveCache.empty()) {
        // A new source can expand a previously indexed subfolder or single.
        const auto archive=archives::container(root);
        FolderSource source{root,recursive};
        std::erase_if(archiveCache,[&](const auto& a) {
            return samePath(a.first,archive) || (recursive && source.contains(a.first));
        });
    }
    sheetStamps.clear();
    folders.push_back({std::move(root),recursive});
}

bool Playlist::linked(const fs::path& path) const {
    return std::any_of(folders.begin(),folders.end(),[&](const auto& f){return f.contains(path);});
}

namespace {
const fs::path& sourcePath(const Track& track) {
    return track.part && cue::isSheet(track.part->sheet)?track.part->sheet:track.path;
}
}

bool Playlist::hasSourceOptions() const {
    if (formats.filtersArchives()) return true;
    if (folders.empty()) return false;
    auto shared=[&](const Track& t){return t.direct && linked(t.path);};
    return std::any_of(items.begin(),items.end(),shared) ||
           std::any_of(filteredOut.begin(),filteredOut.end(),[&](const auto& h){return shared(h.track);});
}

int FolderTotals::selected(uint32_t blocked) const {
    const auto& counts=blocked&ImportFilter::sheet?withoutSheets:tracks;
    int n=0;
    for (size_t i=0;i<counts.size();++i) if (!(blocked&(1u<<i))) n+=counts[i];
    return n;
}

std::vector<AlbumSource> Playlist::sources(std::vector<FolderTotals>* totals) const {
    std::vector<AlbumSource> result;
    if (totals) totals->clear();
    // A blocked type can have unlisted files with no Track. Get per-folder
    // totals for those on the worker only if the user changes a choice.
    if (formats.blocked) totals=nullptr;
    for (const auto& folder:folders) {
        if (totals) totals->push_back({result.size()});
        result.push_back({folder.root,true,folder.recursive});
    }
    std::map<fs::path,size_t,PathLess> singles;
    std::set<fs::path,PathLess> images;
    auto count=[&](const Track& t,bool visible) {
        bool linked=false;
        const bool whole=totals && visible &&
            (!t.part || !cue::isSheet(t.part->sheet) || images.insert(t.path).second);
        for (size_t i=0;i<folders.size();++i) {
            if (!folders[i].contains(t.path)) continue;
            linked=true;
            if (visible) ++result[i].songs;
            if (totals && visible) {
                if (auto type=ImportFilter::type(t.path)) {
                    const auto bit=std::countr_zero(type);
                    ++(*totals)[i].tracks[bit];
                    if (whole) ++(*totals)[i].withoutSheets[bit];
                }
            }
        }
        if (linked && !t.direct) return;
        const auto& path=sourcePath(t);
        auto [it,added]=singles.try_emplace(path,result.size());
        if (added) {
            result.push_back({path});
            if (t.remote()) result.back().remoteTitle=t.title;
        }
        if (visible) ++result[it->second].songs;
    };
    for (const auto& track:items) count(track,true);
    for (const auto& hidden:filteredOut) count(hidden.track,false);
    return result;
}

std::map<std::wstring,uint32_t> Playlist::archiveCounts() const {
    auto disks=packages_;
    for (const auto& folder:folders) {
        auto disk=archives::container(folder.root);
        if (!disk.empty()) disks.insert(std::move(disk));
    }
    fs::path disk;
    auto collect=[&](const Track& track) {
        if (archives::inside(track.path,&disk)) disks.insert(disk);
    };
    for (const auto& track:items) collect(track);
    for (const auto& hidden:filteredOut) collect(hidden.track);
    std::map<std::wstring,uint32_t> counts;
    for (const auto& path:disks) ++counts[ImportFilter::archiveType(path)];
    return counts;
}

Changes Playlist::editSources(const std::vector<AlbumSource>& sources,cue::Songs additions) {
    std::vector<FolderSource> next;
    std::set<fs::path,PathLess> singles,fresh;
    for (const auto& source:sources) {
        if (source.folder) {
            auto existing=std::find_if(folders.begin(),folders.end(),[&](const auto& f){return samePath(f.root,source.path);});
            next.push_back({source.path,source.recursive,existing==folders.end()?0:existing->fileId});
        } else {
            singles.insert(source.path);
            if (source.added) fresh.insert(source.path);
        }
    }
    if (next.empty() || folders.empty() || !samePath(next.front().root,folders.front().root)) folderName=false;
    folders=std::move(next);
    std::erase_if(excluded,[&](const auto& path){return !linked(path);});
    // Retain a file covered by any remaining folder or explicit source.
    // Compact visible and hidden slots together, preserving the current song.
    Changes changes;
    changes.identity=true;
    auto keep=[&](Track& t) {
        t.direct=singles.contains(sourcePath(t));
        if (t.direct) fresh.erase(sourcePath(t));
        return t.direct || linked(t.path);
    };
    const int old=current;
    int cursor=-1,i=0;
    auto hidden=filteredOut.begin();
    std::erase_if(items,[&](Track& t) {
        while (hidden!=filteredOut.end() && hidden->before<=i) (hidden++)->before-=changes.removed;
        const bool retain=keep(t);
        if (i==old) {cursor=i-changes.removed;changes.selectedFiltered=!retain;}
        ++i;
        if (!retain) ++changes.removed;
        return !retain;
    });
    for (;hidden!=filteredOut.end();++hidden) hidden->before=size();
    std::erase_if(filteredOut,[&](auto& h){return !keep(h.track);});
    if (changes.selectedFiltered) {
        resumeSeconds.reset();
        if (mode==Mode::reverse && cursor>0) --cursor;
    }
    current=cursor<0?first():std::min(cursor,size()-1);
    packages_.clear();
    unlistedFiles_={};
    archiveCache.clear();
    sheetStamps.clear();
    skippedArchives_=false;
    if (!fresh.empty()) {
        // A new source can be initially hidden. Apply its filter after it
        // has joined the album so that enabling the format can restore it.
        auto filter=std::exchange(formats,{});
        const int before=size();
        std::erase_if(additions,[&](const auto& song){
            return !fresh.contains(song.path) && !fresh.contains(song.part.sheet);
        });
        for (const auto& song:additions) fresh.erase(song.path);
        Paths added;
        for (const auto& source:sources)
            if (fresh.contains(source.path) && isAudio(source.path)) added.push_back(source.path);
        if (!added.empty()) append(added);
        if (!additions.empty()) appendCue(additions);
        changes.added=size()-before;
        formats=std::move(filter);
    }
    resetShuffle();
    return changes;
}

bool FolderSource::contains(const fs::path& path) const {
    // Library paths are absolute. Check the boundary of the directory
    // component in place instead of constructing every ancestor per track.
    const std::wstring_view folder=root.native(),file=path.native();
    if (folder.empty() || file.size()<=folder.size()) return false;
    auto rest=file.substr(folder.size());
    auto slash=[](wchar_t c) { return c==L'\\' || c==L'/'; };
    if (!slash(folder.back())) {
        if (!slash(rest.front())) return false;
        rest.remove_prefix(1);
    }
    if (rest.empty() || (!recursive && rest.find_first_of(L"\\/")!=rest.npos)) return false;
    const int length=static_cast<int>(folder.size());
    return CompareStringOrdinal(folder.data(),length,file.data(),length,TRUE)==CSTR_EQUAL;
}

Changes Playlist::reconcile(const Snapshot& snapshot) {
    Changes changes;
    refreshNames(snapshot,changes);
    if (changes.renamed) canRestoreOrder_=false;
    // Renaming a file can also change its extension.
    if (changes.renamed && (formats.active() || !filteredOut.empty())) {
        auto delta=setFormats(formats);
        changes.added+=delta.added;
        changes.removed+=delta.removed;
        changes.selectedFiltered=delta.selectedFiltered;
    }
    // Keep the active song by path, even if files before it were removed.
    const auto selected=valid(current)?items[current].path:fs::path{};
    const auto selectedNumber=valid(current)?items[current].trackNumber():0;
    // Snapshot keys already have stable addresses and case-insensitive
    // uniqueness. Only paths absent from this scan need a separate copy.
    std::unordered_set<const fs::path*> known;
    known.reserve(std::min(items.size()+filteredOut.size(),snapshot.files.size()));
    std::set<fs::path,PathLess> unlisted;
    std::set<const cue::Song*> present;
    std::set<const fs::path*> expanding;
    changes.countsChanged=packages_!=snapshot.packages;
    packages_=snapshot.packages;
    skippedArchives_=!snapshot.skippedArchives.empty();
    fs::path lastArchive;
    auto unchanged=[&](const fs::path& path) {
        if (navidrome::remote(path)) return true;
        return !snapshot.unchangedArchives.empty() && archives::inside(path,&lastArchive) &&
               snapshot.unchangedArchives.contains(lastArchive);
    };
    auto replaced=[&](const fs::path& path) {
        return !snapshot.changedArchives.empty() && archives::inside(path,&lastArchive) &&
               snapshot.changedArchives.contains(lastArchive);
    };
    auto skipped=[&](const fs::path& path) {
        return !snapshot.skippedArchives.empty() && snapshot.skippedArchives.contains(archives::container(path));
    };
    auto deleted=[&](const fs::path& path) {
        // A bad package must not block removals elsewhere in a healthy folder.
        if (skipped(path) || (!snapshot.unreadableArchives.empty() && snapshot.unreadableArchives.contains(archives::container(path))))
            return false;
        return snapshot.deleted.contains(path) || std::any_of(snapshot.scanned.begin(),snapshot.scanned.end(),
            [&](const auto& source){return source.contains(path);});
    };
    // Only a complete directory listing can retire a missing external index.
    // Leave the image unclaimed so this same scan can import its embedded
    // index or the whole file, including when the old parts were filtered.
    auto lostSheet=[&](const Track& track) {
        return track.part && cue::isSheet(track.part->sheet) &&
               !snapshot.sheets.contains(track.part->sheet) && deleted(track.part->sheet);
    };
    std::erase_if(filteredOut,[&](FilteredTrack& entry) {
        auto& track=entry.track;
        if (unchanged(track.path) || skipped(track.path)) return false;
        auto file=snapshot.files.find(track.path);
        if ((file==snapshot.files.end() && deleted(track.path)) ||
            (file!=snapshot.files.end() && file->second.modified && lostSheet(track))) {
            changes.identity=true;
            return true;
        }
        track.unavailable=file==snapshot.files.end() || !file->second.modified;
        if (file!=snapshot.files.end()) {
            if (!formats.allows(track.path)) known.insert(&file->first);
            if (!track.unavailable && track.updateStamp(file->second,replaced(track.path))) changes.identity=true;
        }
        return false;
    });
    // Keep the insertion positions of hidden tracks in sync with deletions
    // in the visible queue in one pass, including manual album order.
    const int removedBefore=changes.removed;
    int index=0;
    auto nextHidden=filteredOut.begin();
    std::erase_if(items,[&](Track& item) {
        while (nextHidden!=filteredOut.end() && nextHidden->before<=index) {
            nextHidden->before-=changes.removed-removedBefore;
            ++nextHidden;
        }
        ++index;
        if (unchanged(item.path)) return false;
        const auto found=snapshot.files.find(item.path);
        if (found==snapshot.files.end() && deleted(item.path)) {
            ++changes.removed;
            return true;
        }
        if (found!=snapshot.files.end() && found->second.modified && lostSheet(item)) {
            expanding.insert(&found->first);
            ++changes.removed;
            return true;
        }
        const bool unique=found==snapshot.files.end()?unlisted.insert(item.path).second:
                                                     known.insert(&found->first).second;
        if (!unique && !item.part) {++changes.removed;return true;}
        const bool missing=found==snapshot.files.end() || !found->second.modified;
        if (missing!=item.unavailable) {item.unavailable=missing; item.levelFailed=false; changes.availability=true;}
        if (missing) return false;
        bool renamed=found->first!=item.path;
        if (renamed) {
            if (!item.part && !item.title.empty() && item.title==item.nameView()) item.useFilename();
            item.path=found->first;
        }
        bool updated=item.updateStamp(found->second,replaced(item.path)) || renamed;
        if (auto p=snapshot.parts.find(item.path);p!=snapshot.parts.end() &&
            !p->second.empty() && formats.allows(item.path,p->second.front().part)) {
            const auto& parts=p->second;
            auto track=std::find_if(parts.begin(),parts.end(),[&](const auto& s){
                return !item.part || s.part.number==item.trackNumber();
            });
            if (track==parts.end() || !present.insert(&*track).second) {++changes.removed;return true;}
            if (!item.part || *item.part!=track->part || (!track->title.empty() && item.title!=track->title) ||
                (!track->artist.empty() && item.artist!=track->artist) || !item.album || *item.album!=track->album) {
                if (!item.part) expanding.insert(&found->first);
                if (!item.part || item.range()!=track->part.range) {item.level={}; item.cached=false;}
                item.assignPart(*track);
                updated=true;
            }
        }
        if (updated) ++changes.updated;
        return false;
    });
    for (;nextHidden!=filteredOut.end();++nextHidden) nextHidden->before=size();
    const auto previousCounts=unlistedFiles_;
    unlistedFiles_={};
    auto nextCache=snapshot.archiveCache;
    for (const auto& disk:snapshot.unchangedArchives) {
        auto& extra=nextCache.at(disk).unlisted;
        // The monitor knows the file stamps. Only the reconciled playlist
        // knows which filtered files have no corresponding stored track.
        if (auto previous=archiveCache.find(disk);previous!=archiveCache.end())
            extra=previous->second.unlisted;
        for (size_t i=0;i<extra.size();++i) unlistedFiles_[i]+=extra[i];
    }
    auto countUnlisted=[&](const fs::path& path,int bit) {
        ++unlistedFiles_[bit];
        if (nextCache.empty() || !archives::inside(path,&lastArchive)) return;
        if (auto it=nextCache.find(lastArchive);it!=nextCache.end()) ++it->second.unlisted[bit];
    };
    for (const auto& [path,stamp]:snapshot.files) {
        if (!stamp.modified || excluded.contains(path) || (!linked(path) && !expanding.contains(&path))) continue;
        if (!formats.allowsContainer(path)) continue;
        if (formats.blocked) {
            const auto type=ImportFilter::type(path);
            if (formats.blocked&type) {
                if (!known.contains(&path)) countUnlisted(path,std::countr_zero(type));
                continue;
            }
        }
        if (auto p=snapshot.parts.find(path);p!=snapshot.parts.end() && !p->second.empty() &&
            formats.allows(path,p->second.front().part)) {
            for (const auto& song:p->second) if (!present.contains(&song)) {
                auto& t=items.emplace_back();
                t.assignPart(song);
                t.modified=stamp.modified;
                t.info.bytes=stamp.bytes;
                ++changes.added;
            }
            continue;
        }
        if (known.contains(&path)) continue;
        Track track{path};
        track.useFilename();
        track.modified=stamp.modified;
        track.info.bytes=stamp.bytes;
        items.push_back(std::move(track));
        ++changes.added;
    }
    if (!snapshot.sheets.empty() && !folders.empty()) {
        auto sheets=snapshot.sheets;
        visitStored([&](const Track& t) {
            if (t.part) sheets.erase(t.part->sheet);
        });
        for (const auto& file:sheets)
            if (linked(file) && formats.allowsContainer(file)) countUnlisted(file,std::countr_zero(ImportFilter::sheet));
    }
    changes.countsChanged|=previousCounts!=unlistedFiles_;
    if (archiveCache!=nextCache) {
        archiveCache=std::move(nextCache);
        changes.cacheChanged=true;
    }
    if (sheetStamps!=snapshot.sheetStamps) {
        sheetStamps=snapshot.sheetStamps;
        changes.cacheChanged=true;
    }
    if (changes.updated) canRestoreOrder_=false;
    if (changes.added || changes.removed || changes.renamed ||
        (changes.updated && !manualOrder && sorting.metadata())) {
        auto it=std::find_if(items.begin(),items.end(),[&](auto& item){
            return (!selectedNumber || item.trackNumber()==selectedNumber) && samePath(item.path,selected);
        });
        const bool removed=it==items.end() && current>=0;
        const int oldSlot=current;
        current=it==items.end() ? -1 : static_cast<int>(it-items.begin());
        applyOrder();
        if (removed) {
            current=std::min(oldSlot,size()-1);
            resumeSeconds.reset();
        }
    }
    return changes;
}

namespace {
std::wstring wide(const std::string& value) {return std::wstring(winrt::to_hstring(value));}

// V2 stored only names and absolute paths. Link only an unambiguous folder.
void migrateFolder(Playlist& list,bool recursive) {
    if (list.items.empty()) return;
    auto parent=list.items.front().path.parent_path();
    while (!parent.empty() && parent!=parent.root_path()) {
        if (parent.filename()==list.name) {
            list.addFolder(parent,recursive);
            if (std::all_of(list.items.begin(),list.items.end(),[&](const auto& item){return list.linked(item.path);})) return;
            list.folders.clear();
        }
        if (!recursive) break;
        parent=parent.parent_path();
    }
}
}

const UserPreset* Library::currentPreset() const {
    return selectedPreset>=0 && selectedPreset<static_cast<int>(userPresets.size())
        ? &userPresets[selectedPreset] : nullptr;
}

bool Library::presetNameAvailable(const std::wstring& name,int except) const {
    if (name.find_first_not_of(L" \t　")==std::wstring::npos ||
        name.find_first_of(L"\r\n")!=std::wstring::npos || name.find(L'\0')!=std::wstring::npos) return false;
    auto matches=[&](const wchar_t* other) {
        return CompareStringOrdinal(name.c_str(),-1,other,-1,TRUE)==CSTR_EQUAL;
    };
    for (const auto& p:presets) if (matches(p.name)) return false;
    for (int i=0;i<static_cast<int>(userPresets.size());++i)
        if (i!=except && matches(userPresets[i].name.c_str())) return false;
    return true;
}

bool Library::load(const fs::path& file) try {
    // A failed read must leave the live library intact and must never turn
    // into an empty playlist on the next timer tick or WM_CLOSE.
    protectedFile_=file;
    Library next;
    next.coverFile_=file;
    next.coverStamp_=fileStamp(file);
    std::ifstream in(file,std::ios::binary);
    bool empty=false;
    if (!in) {
        std::error_code ec;
        if (fs::exists(file,ec) || ec) return false;
        empty=true;
    } else {
        char signature[playlist_file::magic.size()]{};
        in.read(signature,sizeof(signature));
        const std::string_view head(signature,static_cast<size_t>(in.gcount()));
        if (in.bad()) return false;
        if (head==playlist_file::magic) {
            if (!playlist_file::read(in,next,next.savedBlocks_)) return false;
            next.loadedEncoding_=next.playlistEncoding();
        } else if (!head.empty()) {
            in.clear();
            in.seekg(0);
            if (!next.loadText(in,file)) return false;
        } else if (next.coverStamp_.bytes) return false;
        else empty=true;
    }
    // Missing state and the empty portable marker contain no settings.
    // Keep caller defaults such as a preconfigured mute on first launch.
    if (empty) {
        protectedFile_.clear();
        if (coverFile_.empty()) coverFile_=file;
    } else *this=std::move(next);
    return true;
} catch (const std::bad_alloc&) { return false; }

bool Library::loadText(std::istream& in,const fs::path& file) {
    // The legacy header is short and fixed in shape. A damaged signature
    // must not cause an unbounded getline on a large binary file.
    char headerLine[4096]{};
    if (!in.getline(headerLine,sizeof(headerLine))) return false;
    std::string line(headerLine);
    if (line.starts_with("\xEF\xBB\xBF")) line.erase(0,3);
    const bool v3=line.starts_with("MyMusic3 "),v2=line.starts_with("MyMusic2 ");
    int chosen=-1,destination=-1,modeId=0,selected=-1;
    std::istringstream header(v2||v3?line.substr(9):line);
    if (v2 || v3) {
        if (!(header>>chosen>>destination>>modeId>>rate>>volume>>theme>>recursive)) return false;
        gains=readGains(header,v2);
        if (v3) readCurve(header,gains);
    } else {
        int speedId,level;
        if (!(header>>selected>>modeId>>speedId>>level)) return false;
        if (speedId>=0 && speedId<static_cast<int>(rates.size())) rate=rates[speedId];
        volume=level/100.;
    }
    rate=std::clamp(rate,minRate,maxRate);
    volume=std::clamp(volume,0.,1.);
    if (modeId>=0 && modeId<static_cast<int>(modeNames.size())) mode=static_cast<Mode>(modeId);

    legacyFile_=file;
    Playlist singles;
    singles.setMode(mode);
    size_t preceding=0;
    Paths oldPaths;
    bool currentLevels=false,currentSeek=false;
    Playlist* reading=nullptr;
    auto finish=[&] {
        if (!reading) return;
        auto& list=*reading;
        reading=nullptr;
        // The saved index refers to the original file order, including on upgrade.
        list.current=selected;
        list.sorting={SortField::chapter}; // Legacy text playlists predate per-album sort rules.
        if (v3) list.applyOrder();
        else {
            list.append(oldPaths);
            oldPaths.clear();
            if (!list.size()) list.current=-1;
            if (v2) migrateFolder(list,recursive);
        }
    };
    while (std::getline(in,line)) {
        if (!line.empty() && line.back()=='\r') line.pop_back();
        if (line.empty()) continue;
        try {
            if (v3 && line.starts_with("W ")) {
                auto& s=session;
                std::istringstream row(line.substr(2));
                std::string dir;
                row>>s.x>>s.y>>s.width>>s.height>>s.dpi>>s.maximized>>s.mini>>s.miniX>>s.miniY
                   >>s.pinned>>s.split>>s.scroll>>s.playing>>s.position>>s.lastVolume>>std::quoted(dir);
                s.split=std::clamp(s.split,.05f,.95f);
                s.position=std::max(s.position,0.);
                s.lastVolume=std::clamp(s.lastVolume,.01,1.);
                s.directory=wide(dir);
                row>>s.lightTheme>>s.darkTheme;
                int bands{};
                if (row>>bands && bands>=spectrum::minimum && bands<=spectrum::maximum) {
                    s.spectrumBands=bands;
                    // Keep the 3.11 visibility slot and 3.12 style index.
                    // The two heights were appended in 3.13.
                    int visible{},style{};
                    if (row>>visible && (visible==0 || visible==1))
                        s.showSpectrum=visible!=0;
                    if (row>>style && style>=0 && style<static_cast<int>(spectrum::styleNames.size()))
                        s.spectrumStyle=static_cast<spectrum::Style>(style);
                    auto readHeight=[&](int& height,spectrum::Range range) {
                        int value{};
                        if (row>>value && value>=range.low && value<=range.high) height=value;
                    };
                    readHeight(s.spectrumHeight,spectrum::mainHeight);
                    readHeight(s.miniSpectrumHeight,spectrum::miniHeight);
                }
            } else if (v3 && line.starts_with("V ")) {
                std::istringstream row(line.substr(2));
                VolumeMatch stored;
                if (row>>stored.enabled>>stored.reference && stored.reference>=0 && std::isfinite(stored.reference)) {
                    unsigned revision{};
                    currentLevels=(row>>revision) && revision==AudioLevel::revision;
                    currentSeek=(row>>revision) && revision==playlist_file::seekRevision;
                    match.enabled=stored.enabled;
                    match.reference=currentLevels?stored.reference:0.;
                }
            } else if (v3 && line.starts_with("P ")) {
                std::istringstream row(line.substr(2));
                bool selectedEq{};
                std::string name;
                if (!(row>>selectedEq>>std::quoted(name))) continue;
                UserPreset preset{wide(name)};
                for (int& db:preset.gains) {
                    row>>db;
                    db=std::clamp(db,-12,12);
                }
                if (!row || !presetNameAvailable(preset.name)) continue;
                readCurve(row,preset.gains);
                userPresets.push_back(std::move(preset));
                if (selectedEq) selectedPreset=static_cast<int>(userPresets.size())-1;
            } else if (v3 && line.starts_with("U ") && groups.empty()) {
                finish();
                std::istringstream row(line.substr(2));
                if (row>>selected) {
                    reading=&singles;
                    row>>singles.manualOrder;
                }
            } else if ((v2||v3) && line.starts_with("G ")) {
                finish();
                std::istringstream row(line.substr(2));
                bool open{},sub{};
                std::string name,folder;
                if (!(row>>open>>selected)) continue;
                if (v3) row>>sub>>std::quoted(name)>>std::quoted(folder);
                else std::getline(row>>std::ws,name);
                auto& list=create(wide(name));
                reading=&list;
                list.expanded=open;
                int before=-1;
                if (v3 && row>>list.manualOrder>>before && before==0) ++preceding;
                if (!folder.empty()) {
                    list.addFolder(wide(folder),sub);
                    if (!(row>>list.folderName))
                        list.folderName=!list.folders.empty() && list.name==list.folders.front().root.filename().native();
                    if (!list.folders.empty()) row>>list.folders.front().fileId;
                }
            } else if (v3 && !groups.empty() && line.starts_with("F ")) {
                std::istringstream row(line.substr(2));
                std::string folder;
                bool sub{};
                if (row>>sub>>std::quoted(folder)) {
                    auto& list=groups.back();
                    auto before=list.folders.size();
                    list.addFolder(wide(folder),sub);
                    if (list.folders.size()>before) row>>list.folders.back().fileId;
                }
            } else if (v3 && !groups.empty() && line.starts_with("X ")) {
                groups.back().excluded.insert(wide(line.substr(2)));
            } else if (v3 && reading && line.starts_with("T ")) {
                Track item;
                std::string path,title,artist;
                auto& a=item.info;
                std::istringstream row(line.substr(2));
                if (!(row>>std::quoted(path)>>std::quoted(title)>>std::quoted(artist)>>item.duration
                    >>a.bytes>>a.bitrate>>a.sampleRate>>a.channels>>a.bits>>item.modified
                    >>item.cached>>item.coverKnown>>item.unavailable)) continue;
                AudioLevel level;
                row>>level.rms>>level.peak;
                size_t coverLength{};
                row>>item.fileId>>coverLength;
                std::string key;
                if (row>>std::quoted(key)) {
                    if (!key.empty() && !covers::validKey(key)) item.coverKnown=false;
                    else item.setCoverKey(std::move(key),reading->items.empty()?nullptr:&reading->items.back());
                    row>>level.sampled;
                }
                if (currentLevels && level.rms>=0 && level.peak>=level.rms &&
                    std::isfinite(level.peak) && item.modified) item.level=level;
                covers::index(in,item,coverLength);
                if (item.storedCover.length) {
                    hasInline_=true;
                    item.coverId.reset();
                }
                // Old versions also marked transient thumbnail failures as known.
                item.coverKnown=item.storedCover.length || !item.coverKey().empty();
                item.path=wide(path);
                if (!item.path.is_absolute() || !isAudio(item.path)) continue;
                if (!currentSeek) {
                    // Older Windows durations were estimates for ADTS and
                    // whole seconds for FLAC. Re-read only the affected types.
                    const auto ext=item.path.extension();
                    if (!_wcsicmp(ext.c_str(),L".aac") || !_wcsicmp(ext.c_str(),L".flac")) {
                        item.cached=false;
                        item.duration=0;
                        if (item.level.sampled) item.level={};
                    }
                }
                item.setTitle(wide(title));
                item.artist=wide(artist);
                reading->items.push_back(std::move(item));
            } else if (!v3) {
                fs::path path(wide(line));
                if (!path.is_absolute() || !isAudio(path)) continue;
                if (!v2 && groups.empty()) reading=&create(L"我的音乐");
                oldPaths.push_back(std::move(path));
            }
        } catch (const winrt::hresult_error&) {}
    }
    finish();
    if (!v2 && !v3 && !groups.empty()) activeId=groups.front().id;
    if (chosen>=0 && chosen<static_cast<int>(groups.size())) activeId=groups[chosen].id;
    if (destination>=0 && destination<static_cast<int>(groups.size())) targetId=groups[destination].id;
    restoreSingles(std::move(singles),preceding);
    if (chosen==savedSingles) activeId=defaultId;
    if (destination==savedSingles || !targetId) targetId=defaultId;
    return in.eof() && !in.bad();
}

bool Library::hasSavedPitch() const {
    return std::any_of(groups.begin(),groups.end(),[](const Playlist& group) {
        return group.savedPlayback && group.savedPlayback->keepPitch;
    });
}

bool Library::hasCue() const {
    for (const auto& list:groups)
        for (const auto& item:list.items) if (item.part) return true;
    return false;
}

bool Library::hasFormatFilters() const {
    return std::any_of(groups.begin(),groups.end(),[](const Playlist& list){return list.formats.active();});
}

bool Library::hasSourceOptions() const {
    return std::any_of(groups.begin(),groups.end(),[](const Playlist& list){return list.hasSourceOptions();});
}

bool Library::hasScanCache() const {
    for (const auto& list:groups) {
        if (!list.sheetStamps.empty()) return true;
        for (const auto& [disk,state]:list.archiveCache)
            if (state.file.bytes!=UINT64_MAX) return true;
    }
    return false;
}

bool Library::hasRemote() const {
    for (const auto& list:groups) {
        for (const auto& track:list.items) if (track.remote()) return true;
        for (const auto& hidden:list.filteredOut) if (hidden.track.remote()) return true;
    }
    return false;
}

bool Library::hasRemoteCollections() const {
    return std::any_of(groups.begin(),groups.end(),[](const Playlist& list){return !list.catalogKey.empty();});
}

Library::PlaylistEncoding Library::playlistEncoding() const {
    if (hasRemoteCollections()) return PlaylistEncoding::remoteCollections;
    if (hasRemote()) return PlaylistEncoding::remoteTracks;
    if (hasScanCache()) return PlaylistEncoding::scanCache;
    if (hasSourceOptions()) return PlaylistEncoding::sourceOptions;
    if (session.display.compactHeight()) return PlaylistEncoding::compactHeight;
    if (session.display.height) return PlaylistEncoding::playlistHeight;
    if (session.display!=PlaylistDisplay{}) return PlaylistEncoding::playlistDisplay;
    if (hasFormatFilters()) return PlaylistEncoding::albumFormats;
    if (!session.lyricFolders.empty()) return PlaylistEncoding::lyricFolders;
    // Earlier readers also reject standalone APE files in a track record.
    for (const auto& list:groups)
        for (const auto& item:list.items)
            if (item.part || !_wcsicmp(item.path.extension().c_str(),L".ape")) return PlaylistEncoding::cueTracks;
    if (session.lyricsByLine) return PlaylistEncoding::lineLyrics;
    // 1.5.0 rejects speeds above 3x and manually selected ASS files.
    // Auto-matched sidecars store no path and need no upgrade backup.
    if (session.mistSpeed>30) return PlaylistEncoding::assOrFastMist;
    for (const auto& group:groups)
        for (const auto& item:group.items)
            if (item.lyricSettings && lyrics::isAss(item.lyricSettings->file)) return PlaylistEncoding::assOrFastMist;
    if (session.uiFonts.custom()) return PlaylistEncoding::fonts;
    if (session.customMist()) return PlaylistEncoding::mist;
    if (session.customSidebar()) return PlaylistEncoding::sidebar;
    if (session.customLayout() || session.lyricSize>24) return PlaylistEncoding::playerLayout;
    if (keepPitch || hasSavedPitch()) return PlaylistEncoding::pitch;
    auto encoding=session.flatSpectrum?PlaylistEncoding::flatSpectrum:PlaylistEncoding::original;
    auto include=[&](const Bands& curve) {
        if (curve.mode!=EqMode::fittedIir) encoding=PlaylistEncoding::eqFilter;
        else if (curve.cubicSpline) encoding=std::max(encoding,PlaylistEncoding::spline);
        else if (curve.customFrequencies() && encoding==PlaylistEncoding::original) encoding=PlaylistEncoding::customCenters;
    };
    include(gains);
    for (const auto& preset:userPresets) include(preset.gains);
    for (const auto& group:groups) {
        if (group.savedPlayback) include(group.savedPlayback->gains);
        if (group.eqSource) include(*group.eqSource);
    }
    return encoding;
}

bool Library::save(const fs::path& file,bool keepRecovery) {
    if (file.empty() || (!protectedFile_.empty() && samePath(file,protectedFile_))) return false;
    // Revalidate the exact destination before suppressing a redundant
    // autosave. A missing, replaced, migrated or different file needs a write.
    if (removedCovers_.empty() && !savedBlocks_.empty() && !hasInline_ && legacyFile_.empty() && coverStamp_.modified &&
        samePath(file,coverFile_) && fileStamp(file)==coverStamp_ &&
        playlist_file::unchanged(*this,savedBlocks_)) return true;
    std::error_code ec;
    if (!file.parent_path().empty()) fs::create_directories(file.parent_path(),ec);
    if (ec) return false;
    auto temp=file;
    temp+=L"."+std::to_wstring(GetCurrentProcessId())+L".tmp";
    std::ofstream out(temp,std::ios::binary);
    if (!out) return false;
    covers::Writer artwork(*this,coverFile_,file);
    playlist_file::Fingerprints blocks;
    const bool written=playlist_file::write(out,*this,artwork,blocks);
    out.close();
    bool ready=written && out.good();
    // Older readers reject unknown flags and extended curve headers.
    // Keep the loaded file before first using an incompatible feature.
    const bool upgrade=ready && ((!legacyFile_.empty() && samePath(file,legacyFile_)) ||
                       (loadedEncoding_ && playlistEncoding()>*loadedEncoding_ && samePath(file,coverFile_)));
    if (upgrade) {
        // Preserve the original playlist, including embedded artwork. Keep only
        // one backup even if a locked destination makes us retry the rename.
        ready=fileStamp(file)==coverStamp_;
        if (ready && (backupFile_.empty() || fileStamp(backupFile_)!=coverStamp_)) {
            ready=false;
            for (int i=0;i<100;++i) {
                auto backup=file;
                backup+=L".bak";
                if (i) backup+=L"."+std::to_wstring(i);
                if (CopyFileW(file.c_str(),backup.c_str(),TRUE)) {
                    backupFile_=std::move(backup);
                    ready=fileStamp(file)==coverStamp_;
                    break;
                }
                if (GetLastError()!=ERROR_FILE_EXISTS) break;
            }
        }
    }
    if (ready && MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (upgrade) {
            legacyFile_.clear();
            backupFile_.clear();
        }
        if (upgrade || !samePath(file,coverFile_)) loadedEncoding_.reset();
        artwork.commit();
        // Delete only after a successful replace. A failed save, export to
        // another folder or a re-added shared reference must keep its cover.
        if (!removedCovers_.empty()) {
            if (!coverFile_.empty() && samePath(file,coverFile_)) {
                for (auto& group:groups) group.visitStored([&](const Track& t) {
                    if (!t.coverKey().empty()) removedCovers_.erase(t.coverKey());
                });
                covers::discard(file,removedCovers_);
            }
            removedCovers_.clear();
        }
        savedBlocks_=std::move(blocks);
        hasInline_=false;
        coverFile_=file;
        coverStamp_=fileStamp(file);
        return true;
    }
    // A shutdown query cannot wait on a save dialog. Retain a complete
    // write next to the original if the final replace was blocked, without
    // serializing twice, changing the live file binding or replacing a copy.
    if (keepRecovery && written && out.good()) {
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        const auto stamp=(uint64_t(now.dwHighDateTime)<<32)|now.dwLowDateTime;
        auto recovery=file.parent_path()/(file.stem().wstring()+L".recovery-"+std::to_wstring(stamp)+L".playlist");
        if (MoveFileW(temp.c_str(),recovery.c_str())) return false;
    }
    fs::remove(temp,ec);
    return false;
}
