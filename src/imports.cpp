#include "imports.h"
#include "dsd_reader.h"
#include "id3.h"
#include "seek_index.h"
#include "cover_cache.h"
#include <shobjidl.h>
#include <propkey.h>
#include <algorithm>
#include <shlwapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.FileProperties.h>
#include <winrt/Windows.Storage.Streams.h>

using namespace winrt::Windows::Storage;
using namespace winrt::Windows::Storage::FileProperties;

Imports::Imports(HWND window) : window_(window) {}

void Imports::submit(Job job, bool urgent) {
    {
        std::lock_guard guard(lock_);
        if (!thread_.joinable()) thread_=std::jthread([this](std::stop_token s) {run(s);});
        if (urgent) pending_.push_front(std::move(job));
        else pending_.push_back(std::move(job));
    }
    signal_.notify_one();
}

void Imports::run(std::stop_token stop) {
    winrt::init_apartment();
    while (!stop.stop_requested()) {
        Job job;
        {
            std::unique_lock guard(lock_);
            signal_.wait(guard, stop, [&] { return !pending_.empty(); });
            if (stop.stop_requested()) break;
            job = std::move(pending_.front());
            pending_.pop_front();
        }
        auto result = job(stop);
        if (!result) continue;
        std::lock_guard guard(lock_);
        results_.push_back(std::move(result));
        if (results_.size() == 1) PostMessageW(window_, ready, 0, 0);
    }
    winrt::uninit_apartment();
}

void Imports::deliver() {
    std::deque<Completion> batch;
    {
        std::lock_guard guard(lock_);
        results_.swap(batch);
    }
    for (auto& complete : batch) complete();
}

void Imports::loadLyrics(std::filesystem::path path,std::filesystem::path manual,
                         std::function<void(lyrics::Sheet)> done) {
    lyricRequest_.request_stop();
    if (path.empty()) return;
    lyricRequest_=std::stop_source{};
    submit([path=std::move(path),manual=std::move(manual),done=std::move(done),request=lyricRequest_]
           (std::stop_token stop) mutable -> Completion {
        std::stop_callback cancel(stop,[&]{request.request_stop();});
        if (request.stop_requested()) return {};
        lyrics::Sheet sheet;
        try { sheet=lyrics::load(path,manual,request.get_token()); }
        catch (const std::exception&) { /* A bad tag must not interrupt playback. */ }
        return [done=std::move(done),request,sheet=std::move(sheet)]() mutable {
            if (!request.stop_requested()) done(std::move(sheet));
        };
    },true);
}

void Imports::browse(std::filesystem::path folder, std::function<void(std::vector<BrowserEntry>,bool)> done,
                     bool lyricsOnly) {
    cancelBrowse();
    browseRequest_=std::stop_source{};
    submit([folder=std::move(folder),done=std::move(done),lyricsOnly,request=browseRequest_](std::stop_token stop) -> Completion {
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
                    const bool dir=(data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
                    auto path=folder/data.cFileName;
                    if (dir || (lyricsOnly?lyrics::supported(path):isAudio(path)))
                        entries.push_back({std::move(path),data.cFileName,dir});
                } while (FindNextFileW(listing.handle,&data));
                error=GetLastError()!=ERROR_NO_MORE_FILES;
            }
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

void Imports::details(std::filesystem::path path, FileStamp cached, std::function<void(Details)> done) {
    submit([path = std::move(path), cached, done](std::stop_token stop) {
        Details info;
        const auto stamp=fileStamp(path);
        info.info.bytes=stamp.bytes;
        info.modified=stamp.modified;
        // Old playlists already have the other tags and seek durations.
        info.albumOnly=stamp.modified && stamp==cached;
        if (dsd::isFile(path)) {
            media_file::File file(path);
            dsd::Info source;
            if (SUCCEEDED(dsd::inspect(file,source,stop))) {
                info.info={stamp.bytes,source.rate*2,source.rate,2,1};
                info.seconds=source.duration();
                auto tags=dsd::tags(file,source,stop);
                info.title=std::move(tags.title);
                info.artist=std::move(tags.artist);
                info.album=std::move(tags.album);
            }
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
        constexpr auto spaces=L" \t\r\n　";
        const auto first=info.album.find_first_not_of(spaces);
        if (first==std::wstring::npos) info.album.clear();
        else {
            info.album.erase(info.album.find_last_not_of(spaces)+1);
            info.album.erase(0,first);
        }
        return [done, info = std::move(info)]() mutable { done(std::move(info)); };
    }, false);
}

void Imports::cover(std::filesystem::path path,std::filesystem::path playlist,std::string cachedKey,
                    std::function<void(ImageBytes,std::string)> done) {
    cancelCover();
    coverRequest_=std::stop_source{};
    submit([path=std::move(path),playlist=std::move(playlist),cachedKey=std::move(cachedKey),
            done=std::move(done),request=coverRequest_](std::stop_token stop) mutable -> Completion {
        auto cancelled=[&]{return request.stop_requested() || stop.stop_requested();};
        if (cancelled()) return {};
        auto complete=[&](ImageBytes jpeg,std::string key) -> Completion {
            return [request,done=std::move(done),jpeg=std::move(jpeg),key=std::move(key)]() mutable {
                if (!request.stop_requested()) done(std::move(jpeg),std::move(key));
            };
        };
        if (!cachedKey.empty()) {
            auto cached=covers::load(playlist,cachedKey);
            if (cancelled()) return {};
            if (!cached.empty()) return complete(std::move(cached),std::move(cachedKey));
        }
        if (path.empty()) return complete({},{});
        ImageBytes bytes;
        if (dsd::isFile(path)) {
            media_file::File file(path);
            dsd::Info source;
            if (SUCCEEDED(dsd::inspect(file,source,request.get_token())) && source.tag)
                bytes=id3::cover(file,source.tag,source.tagEnd,request.get_token());
            if (cancelled()) return {};
        }
        if (bytes.empty()) try {
            auto file = StorageFile::GetFileFromPathAsync(path.native()).get();
            if (cancelled()) return {};
            auto thumb = file.GetThumbnailAsync(ThumbnailMode::MusicView, covers::maxEdge,
                ThumbnailOptions::UseCurrentScale).get();
            if (cancelled()) return {};
            if (thumb && thumb.Type() == ThumbnailType::Image && thumb.Size() < 8 * 1024 * 1024) {
                Streams::DataReader reader(thumb.GetInputStreamAt(0));
                const auto size = reader.LoadAsync(static_cast<unsigned>(thumb.Size())).get();
                bytes.resize(size);
                reader.ReadBytes(bytes);
            }
        } catch (const winrt::hresult_error&) {}
        if (cancelled()) return {};
        auto jpeg=covers::thumbnail(bytes);
        if (cancelled()) return {};
        auto key=covers::store(playlist,jpeg);
        return complete(std::move(jpeg),std::move(key));
    }, true);
}
