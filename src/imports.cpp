#include "imports.h"
#include "archive.h"
#include "pcm_reader.h"
#include "ape_reader.h"
#include "dsd_reader.h"
#include "id3.h"
#include "media_tags.h"
#include "seek_index.h"
#include "cover_cache.h"
#include <shobjidl.h>
#include <propkey.h>
#include <algorithm>
#include <bit>
#include <utility>
#include <shlwapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.FileProperties.h>
#include <winrt/Windows.Storage.Streams.h>

using namespace winrt::Windows::Storage;
using namespace winrt::Windows::Storage::FileProperties;
namespace fs=std::filesystem;

Imports::Imports(HWND window) : window_(window) {}

void Imports::submit(Job job, bool urgent,Queue* search) {
    // Recursive searches may involve an entire drive. Keep them independent
    // of the browser, metadata and covers, and drop superseded requests.
    auto& queue=search?*search:general_;
    {
        std::lock_guard guard(lock_);
        if (!queue.thread.joinable()) queue.thread=std::jthread([this,&queue](std::stop_token s) {run(queue,s);});
        if (search && search!=&archiveTags_) queue.pending.clear();
        if (urgent) queue.pending.push_front(std::move(job));
        else queue.pending.push_back(std::move(job));
    }
    queue.signal.notify_one();
}

void Imports::run(Queue& queue,std::stop_token stop) {
    winrt::init_apartment();
    if (&queue==&archiveTags_) SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    while (!stop.stop_requested()) {
        Job job;
        {
            std::unique_lock guard(lock_);
            queue.signal.wait(guard, stop, [&] { return !queue.pending.empty(); });
            if (stop.stop_requested()) break;
            job = std::move(queue.pending.front());
            queue.pending.pop_front();
        }
        post(job(stop));
    }
    winrt::uninit_apartment();
}

void Imports::post(Completion result) {
    if (!result) return;
    std::lock_guard guard(lock_);
    results_.push_back(std::move(result));
    if (results_.size()==1) PostMessageW(window_,ready,0,0);
}

void Imports::deliver() {
    std::deque<Completion> batch;
    {
        std::lock_guard guard(lock_);
        results_.swap(batch);
    }
    for (auto& complete : batch) complete();
}

void Imports::readSheets(Paths paths,ImportFilter filter,std::function<void(Paths,std::vector<Sheet>)> done) {
    submit([paths=std::move(paths),filter=std::move(filter),done=std::move(done)](std::stop_token stop) mutable -> Completion {
        std::set<std::filesystem::path,PathLess> seen;
        std::map<std::filesystem::path,size_t,PathLess> split;
        std::vector<cue::Songs> parsed;
        // An explicit sheet takes precedence over an embedded copy or a
        // whole-file entry from the same drag selection.
        for (bool external:{true,false}) for (const auto& path:paths) {
            if (stop.stop_requested()) return {};
            if (!(external?cue::isSheet(path):cue::mayContainSheet(path)) ||
                split.contains(path) || !seen.insert(path).second) continue;
            auto songs=cue::read(path,stop,&filter);
            std::erase_if(songs,[&](const auto& s){return split.contains(s.path);});
            if (songs.empty()) continue;
            split.emplace(path,parsed.size());
            for (const auto& song:songs) split.emplace(song.path,parsed.size());
            parsed.push_back(std::move(songs));
        }
        // Resolve aliases in the original selection order, independent of
        // the order in which external and embedded indexes were parsed.
        std::vector<Sheet> sheets;
        size_t ordinary=0;
        std::erase_if(paths,[&](const auto& p) {
            if (auto it=split.find(p);it!=split.end()) {
                auto& tracks=parsed[it->second];
                if (!tracks.empty()) sheets.push_back({ordinary,std::exchange(tracks,{})});
                return true;
            }
            if (cue::isSheet(p)) return true;
            ++ordinary;
            return false;
        });
        return [paths=std::move(paths),sheets=std::move(sheets),done=std::move(done)]() mutable {
            done(std::move(paths),std::move(sheets));
        };
    },true);
}

void Imports::loadLyrics(std::filesystem::path path,std::filesystem::path manual,Paths folders,
                         std::wstring trackTitle,bool refresh,bool externalOnly,
                         std::function<void(lyrics::Sheet)> done,
                         std::shared_ptr<const navidrome::Connection> connection) {
    lyricRequest_.request_stop();
    const bool indexed=connection || !folders.empty() || lyrics_.thread.joinable();
    if (path.empty() && !lyrics_.thread.joinable()) return;
    lyricRequest_=std::stop_source{};
    submit([this,path=std::move(path),manual=std::move(manual),done=std::move(done),request=lyricRequest_,
            folders=std::move(folders),trackTitle=std::move(trackTitle),refresh,indexed,externalOnly,
            connection=std::move(connection)]
           (std::stop_token stop) mutable -> Completion {
        std::stop_callback cancel(stop,[&]{request.request_stop();});
        if (request.stop_requested()) return {};
        lyrics::Sheet sheet;
        try {
            if (indexed) lyricIndex_.configure(folders,refresh);
            if (path.empty()) return {};
            sheet=lyrics::load(path,manual,request.get_token(),folders.empty()?nullptr:&lyricIndex_,trackTitle,externalOnly);
            if (connection && sheet.lines.empty() && !request.stop_requested())
                sheet=navidrome::songLyrics(*connection,path,request.get_token());
        }
        catch (const std::exception&) { /* A bad tag must not interrupt playback. */ }
        return [done=std::move(done),request,sheet=std::move(sheet)]() mutable {
            if (!request.stop_requested()) done(std::move(sheet));
        };
    },true,indexed?&lyrics_:nullptr);
}

void Imports::previewSources(std::vector<AlbumSource> sources,ImportFilter filter,
                             std::set<std::filesystem::path,PathLess> excluded,std::function<void(SourcePreview)> done) {
    cancelSources();
    sourceRequest_=std::stop_source{};
    submit([sources=std::move(sources),filter=std::move(filter),excluded=std::move(excluded),
            done=std::move(done),request=sourceRequest_](std::stop_token stop) mutable -> Completion {
        std::stop_callback cancel(stop,[&]{request.request_stop();});
        auto token=request.get_token();
        SourcePreview preview;
        Snapshot snapshot;
        std::set<fs::path,PathLess> added;
        std::vector<FolderSource> folders;
        for (size_t i=0;i<sources.size();++i) {
            if (token.stop_requested()) return {};
            const auto& source=sources[i];
            if (source.folder) {
                folders.push_back({source.path,source.recursive});
                preview.folderTotals.push_back({i});
                snapshot.scanFolder(source.path,source.recursive,token,filter);
            } else {
                const auto& path=source.path;
                if (navidrome::remote(path)) {
                    if (auto type=ImportFilter::type(path)) ++preview.counts[std::countr_zero(type)];
                    continue;
                }
                if (source.added) added.insert(path);
                const auto disk=archives::container(path);
                if (!disk.empty() && !snapshot.includeArchive(disk,filter)) continue;
                excluded.erase(path);
                if (cue::isSheet(path)) {
                    snapshot.sheets.insert(path);
                    for (const auto& song:cue::read(path,token,&filter))
                        snapshot.checkSingle(song.path,filter);
                } else snapshot.checkSingle(path,filter);
            }
        }
        // Count actual CUE tracks while keeping the format totals in physical files.
        auto scan=filter;
        scan.blocked=0;
        snapshot.readCues(token,nullptr,scan);
        for (const auto& disk:snapshot.packages) ++preview.archives[ImportFilter::archiveType(disk)];
        preview.counts[std::countr_zero(ImportFilter::sheet)]=static_cast<uint32_t>(snapshot.sheets.size());
        std::map<fs::path,int,PathLess> split;
        for (const auto& [path,stamp]:snapshot.files) {
            if (token.stop_requested()) return {};
            const auto type=ImportFilter::type(path);
            if (!type || excluded.contains(path)) continue;
            const auto bit=std::countr_zero(type);
            ++preview.counts[bit];
            const auto parts=snapshot.parts.find(path);
            int tracks=1,withoutSheet=1;
            if (parts!=snapshot.parts.end() && !parts->second.empty()) {
                const auto& songs=parts->second;
                const auto& sheet=songs.front().part.sheet;
                if (added.contains(path) || added.contains(sheet))
                    preview.additions.insert(preview.additions.end(),songs.begin(),songs.end());
                tracks=int(songs.size());
                if (!cue::isSheet(sheet)) withoutSheet=tracks;
                split[sheet]+=tracks;
            }
            for (size_t i=0;i<folders.size();++i) {
                if (folders[i].contains(path)) {
                    preview.folderTotals[i].tracks[bit]+=tracks;
                    preview.folderTotals[i].withoutSheets[bit]+=withoutSheet;
                }
            }
        }
        preview.songs.resize(sources.size());
        for (size_t i=0;i<sources.size();++i) if (!sources[i].folder) {
            const auto entry=split.find(sources[i].path);
            preview.songs[i]=entry==split.end()?1:entry->second;
        }
        if (snapshot.inaccessible) preview.warning=L"部分来源暂时不可用";
        return [preview=std::move(preview),request,done=std::move(done)]() mutable {
            if (!request.stop_requested()) done(std::move(preview));
        };
    },false,&sources_);
}

void Imports::catalog(navidrome::Connection connection,navidrome::Location location,
                      std::function<void(navidrome::Page)> done) {
    cancelBrowse();
    browseRequest_=std::stop_source{};
    submit([connection=std::move(connection),location=std::move(location),done=std::move(done),
            request=browseRequest_](std::stop_token stop) mutable -> Completion {
        std::stop_callback cancel(stop,[&]{request.request_stop();});
        if (request.stop_requested()) return {};
        auto page=navidrome::browse(connection,location,request.get_token());
        if (request.stop_requested()) return {};
        return [page=std::move(page),done=std::move(done)]() mutable {done(std::move(page));};
    },true,&catalog_);
}

void Imports::catalogCollections(navidrome::Connection connection,std::wstring library,std::vector<navidrome::Entry> selected,
                            std::function<void(int,int)> progress,std::function<void(navidrome::CollectionBatch)> done) {
    cancelBrowse();
    browseRequest_=std::stop_source{};
    submit([this,connection=std::move(connection),library=std::move(library),selected=std::move(selected),
            progress=std::move(progress),done=std::move(done),request=browseRequest_](std::stop_token stop) mutable -> Completion {
        std::stop_callback cancel(stop,[&]{request.request_stop();});
        if (request.stop_requested()) return {};
        ULONGLONG nextUpdate{};
        auto batch=navidrome::readCollections(connection,library,selected,request.get_token(),[&](int count,int total) {
            // Coalesce progress on fast servers. A whole library can have thousands of albums.
            const auto now=GetTickCount64();
            if ((count && now<nextUpdate) || request.stop_requested()) return;
            nextUpdate=now+100;
            post([progress,count,total,request]{if (!request.stop_requested()) progress(count,total);});
        });
        if (request.stop_requested()) return {};
        return [batch=std::move(batch),done=std::move(done),request]() mutable {
            if (!request.stop_requested()) done(std::move(batch));
        };
    },true,&catalog_);
}

void Imports::browse(std::filesystem::path folder, std::function<void(std::vector<BrowserEntry>,bool)> done,
                     bool lyricsOnly,bool foldersOnly,ImportFilter formats) {
    cancelBrowse();
    browseRequest_=std::stop_source{};
    submit([folder=std::move(folder),done=std::move(done),lyricsOnly,foldersOnly,formats,request=browseRequest_](std::stop_token stop) -> Completion {
        if (request.stop_requested()) return {};
        std::vector<BrowserEntry> entries;
        bool error=false;
        if (folder.empty()) {
            DWORD drives=GetLogicalDrives();
            for (int i=0;i<26;++i) if (drives & (1u<<i)) {
                std::wstring drive=L"A:\\";
                drive[0]=static_cast<wchar_t>(L'A'+i);
                entries.push_back({drive,drive,true});
            }
        } else if (auto disk=archives::container(folder);!disk.empty() && !foldersOnly) {
            auto index=formats.allowsArchive(disk)?archives::list(disk,request.get_token()):nullptr;
            error=!index;
            FolderSource prefix{folder,true};
            std::set<std::filesystem::path,PathLess> dirs;
            if (index) for (const auto& [relative,member]:index->files) {
                if (request.stop_requested() || stop.stop_requested()) return {};
                auto path=disk/relative;
                if (!prefix.contains(path)) continue;
                const std::wstring_view rest=std::wstring_view(path.native()).substr(folder.native().size()+1);
                const auto end=rest.find(L'\\');
                if (end!=rest.npos) {
                    auto [it,inserted]=dirs.emplace(rest.substr(0,end));
                    if (inserted) entries.push_back({folder/(*it),it->native(),true});
                } else if (lyricsOnly?lyrics::supported(path):formats.allows(path))
                    entries.push_back({path,std::wstring(rest),false});
            }
        } else {
            // The directory listing already includes attributes. Avoid a
            // separate filesystem query per entry, especially on network shares.
            struct Search {
                HANDLE handle;
                ~Search() { if (handle!=INVALID_HANDLE_VALUE) FindClose(handle); }
            };
            WIN32_FIND_DATAW data{};
            Search listing{FindFirstFileExW((folder/L"*").c_str(),FindExInfoBasic,&data,FindExSearchNameMatch,nullptr,0)};
            if (listing.handle==INVALID_HANDLE_VALUE) error=GetLastError()!=ERROR_FILE_NOT_FOUND;
            else {
                do {
                    if (request.stop_requested() || stop.stop_requested()) return {};
                    const std::wstring_view name=data.cFileName;
                    if (name==L"." || name==L".." ||
                        (data.dwFileAttributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM))) continue;
                    auto path=folder/data.cFileName;
                    const bool dir=(data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0 ||
                        (!foldersOnly && archives::supported(path) && formats.allowsArchive(path) && archives::firstPart(path).empty());
                    if (dir || (!foldersOnly && (lyricsOnly?lyrics::supported(path):formats.allows(path))))
                        entries.push_back({std::move(path),data.cFileName,dir});
                } while (FindNextFileW(listing.handle,&data));
                error=GetLastError()!=ERROR_NO_MORE_FILES;
            }
        }
        if (!folder.empty()) {
            if (request.stop_requested() || stop.stop_requested()) return {};
            std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b) {
                if (a.folder!=b.folder) return a.folder;
                return StrCmpLogicalW(a.name.c_str(),b.name.c_str())<0;
            });
        }
        return [done,request,entries=std::move(entries),error]() mutable {
            if (!request.stop_requested()) done(std::move(entries),error);
        };
    },true);
}

void Imports::details(std::filesystem::path path,FileStamp cached,std::function<void(Details)> done,
                      bool backgroundArchive) {
    submit([path = std::move(path), cached, done](std::stop_token stop) {
        Details info;
        const auto stamp=fileStamp(path);
        info.info.bytes=stamp.bytes;
        info.modified=stamp.modified;
        const bool archived=archives::inside(path);
        // Old playlists already have the other tags and seek durations.
        info.albumOnly=stamp.modified && stamp==cached;
        if (ape::isFile(path)) {
            auto data=ape::metadata(path,stop);
            info.info={stamp.bytes,data.bitrate,data.rate,data.channels,data.bits};
            info.seconds=data.seconds;
            info.title=std::move(data.title);
            info.artist=std::move(data.artist);
            info.album=std::move(data.album);
        } else if (dsd::isFile(path)) {
            media_file::File file(path,stop);
            dsd::Info source;
            if (SUCCEEDED(dsd::inspect(file,source,stop))) {
                info.info={stamp.bytes,source.rate*2,source.rate,2,1};
                info.seconds=source.duration();
                auto tags=dsd::tags(file,source,stop);
                info.title=std::move(tags.title);
                info.artist=std::move(tags.artist);
                info.album=std::move(tags.album);
            }
        } else if (archived) {
            // Windows shell property handlers need a real path. Hold the
            // shared bytes across the tag and decoder probes.
            media_file::File file(path,stop);
            if (file) {
                media_tags::details(file,stop,info);
                if (!info.albumOnly && !stop.stop_requested() &&
                    (!info.info.sampleRate || !info.info.channels || !info.seconds)) try {
                    PcmReader reader(path,stop);
                    info.seconds=reader.duration();
                    info.info.channels=reader.channels();
                    info.info.sampleRate=reader.rate();
                } catch (const winrt::hresult_error&) {info.incomplete=true;}
                if (!info.info.bitrate && info.seconds>0) info.info.bitrate=static_cast<unsigned long>(
                    std::min<double>(ULONG_MAX,stamp.bytes*8.0/info.seconds));
            } else info.incomplete=true;
        } else {
            winrt::com_ptr<IShellItem2> item;
            if (!info.albumOnly && SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(item.put())))) {
                item->GetUInt32(PKEY_Audio_SampleRate, &info.info.sampleRate);
                item->GetUInt32(PKEY_Audio_ChannelCount, &info.info.channels);
                item->GetUInt32(PKEY_Audio_SampleSize, &info.info.bits);
                item->GetUInt32(PKEY_Audio_EncodingBitrate, &info.info.bitrate);
            }
            try {
                auto file = StorageFile::GetFileFromPathAsync(path.native()).get();
                auto props = file.Properties().GetMusicPropertiesAsync().get();
                info.album = props.Album();
                if (!info.albumOnly) {
                    info.title = props.Title();
                    info.artist = props.Artist();
                    info.seconds = std::chrono::duration<double>(props.Duration()).count();
                    if (props.Bitrate()) info.info.bitrate = props.Bitrate();
                }
            } catch (const winrt::hresult_error&) {
                // A missing tag or shell property handler must never prevent playback.
            }
            if (!info.albumOnly) {
                if (auto index=SeekIndex::open(path,stop)) info.seconds=index->duration();
            }
        }
        if (archived && !info.albumOnly && !info.info.sampleRate) info.incomplete=true;
        constexpr auto spaces=L" \t\r\n　";
        const auto first=info.album.find_first_not_of(spaces);
        if (first==std::wstring::npos) info.album.clear();
        else {
            info.album.erase(info.album.find_last_not_of(spaces)+1);
            info.album.erase(0,first);
        }
        return [done, info = std::move(info)]() mutable { done(std::move(info)); };
    },false,backgroundArchive?&archiveTags_:nullptr);
}

namespace {
ImageBytes systemCover(const std::filesystem::path& path,std::stop_token stop,bool& failed) try {
    auto file=StorageFile::GetFileFromPathAsync(path.native()).get();
    if (stop.stop_requested()) return {};
    auto thumb=file.GetThumbnailAsync(ThumbnailMode::MusicView,covers::maxEdge,ThumbnailOptions::UseCurrentScale).get();
    if (stop.stop_requested() || !thumb || thumb.Type()!=ThumbnailType::Image) return {};
    const auto n=thumb.Size();
    if (!n || n>covers::maxImage) {failed=true;return {};}
    Streams::DataReader reader(thumb.GetInputStreamAt(0));
    if (reader.LoadAsync(static_cast<unsigned>(n)).get()!=n) {failed=true;return {};}
    if (stop.stop_requested()) return {};
    ImageBytes bytes(static_cast<size_t>(n));
    reader.ReadBytes(bytes);
    auto jpeg=covers::thumbnail(bytes);
    if (jpeg.empty()) failed=true;
    return jpeg;
} catch (const winrt::hresult_error&) {
    failed=true;
    return {};
}

CoverResult readCover(const std::filesystem::path& path,const std::filesystem::path& playlist,
                      std::string key,std::stop_token stop,TrackAccess access) {
    if (!key.empty()) {
        auto cached=covers::load(playlist,key);
        if (!cached.empty()) return {std::move(cached),std::move(key)};
    }
    if (access==TrackAccess::cacheOnly || path.empty() || stop.stop_requested()) return {{},{},true};
    if (access==TrackAccess::sidecars) {
        auto sidecar=covers::adjacent(path,stop);
        // The audio itself has not been checked. Allow it on playback.
        return {std::move(sidecar.jpeg),{},true};
    }
    auto picture=covers::embedded(path,stop);
    if (stop.stop_requested()) return {};
    if (picture.jpeg.empty() && !archives::inside(path)) picture.jpeg=systemCover(path,stop,picture.failed);
    if (stop.stop_requested()) return {};
    if (!picture.jpeg.empty()) {
        auto stored=covers::store(playlist,picture.jpeg);
        return {std::move(picture.jpeg),std::move(stored)};
    }
    // A loose sidecar can change independently. An archived sidecar shares
    // the package stamp with its song, so the same cache key is safe to use.
    auto sidecar=covers::adjacent(path,stop);
    if (!sidecar.jpeg.empty() && archives::inside(path)) {
        auto stored=covers::store(playlist,sidecar.jpeg);
        return {std::move(sidecar.jpeg),std::move(stored)};
    }
    return {std::move(sidecar.jpeg),{},sidecar.failed || picture.failed || !key.empty()};
}
}

// Persist embedded art when first seen, so restored rows need no audio I/O.
void Imports::listCover(std::filesystem::path path,std::filesystem::path playlist,std::string key,
                        TrackAccess access,std::function<void(CoverResult)> done) {
    submit([path=std::move(path),playlist=std::move(playlist),key=std::move(key),
            done=std::move(done),access](std::stop_token stop) mutable -> Completion {
        CoverResult result;
        try {
            auto source=readCover(path,playlist,std::move(key),stop,access);
            if (!stop.stop_requested()) {
                result.jpeg=covers::thumbnail(source.jpeg,96);
                result.key=std::move(source.key);
            }
        } catch (const std::exception&) {}
        return [done=std::move(done),result=std::move(result)]() mutable {done(std::move(result));};
    },false);
}

void Imports::cover(std::filesystem::path path,std::filesystem::path playlist,std::string cachedKey,
                    TrackAccess access,std::function<void(CoverResult)> done,
                    std::shared_ptr<const navidrome::Connection> connection) {
    cancelCover();
    coverRequest_=std::stop_source{};
    auto* queue=connection?&remoteArt_:nullptr;
    submit([path=std::move(path),playlist=std::move(playlist),cachedKey=std::move(cachedKey),
            done=std::move(done),request=coverRequest_,access,connection=std::move(connection)]
           (std::stop_token stop) mutable -> Completion {
        std::stop_callback cancel(stop,[&]{request.request_stop();});
        if (request.stop_requested()) return {};
        CoverResult result;
        try {
            result=readCover(path,playlist,std::move(cachedKey),request.get_token(),access);
            if (connection && result.jpeg.empty() && !request.stop_requested()) {
                result.jpeg=navidrome::coverArt(*connection,path,request.get_token());
                result.failed=result.jpeg.empty();
                if (!result.failed && !request.stop_requested()) result.key=covers::store(playlist,result.jpeg);
            }
        }
        catch (const std::exception&) {result.failed=true;}
        if (request.stop_requested()) return {};
        return [request,done=std::move(done),result=std::move(result)]() mutable {
            if (!request.stop_requested()) done(std::move(result));
        };
    },true,queue);
}
