#include "archive_source.h"
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <list>
#include <mutex>

namespace archives {
namespace {
static_assert(cacheLimit%pageSize==0);

struct Page {
    std::weak_ptr<const Index> index;
    uint32_t block{};
    uint64_t offset{}; // position within the solid block or independent member
    bool loading{},expensiveStart{},badPrefix{};
    std::unique_ptr<BYTE[]> data=std::make_unique_for_overwrite<BYTE[]>(pageSize);
};

struct Saved {
    std::weak_ptr<Deflate> stream;
    Checkpoint point;
    Window history;
};

// Loading pages count against the same limit as ready ones. Readers copy
// their slice before releasing the lock; no decoder can pin an evicted page.
struct Cache {
    std::mutex mutex;
    std::condition_variable_any ready;
    std::list<Page> pages;
    std::list<Saved> windows;
    size_t bytes() const {return pages.size()*pageSize+windows.size()*sizeof(Window);}
    size_t readers{};
    uint64_t revision{};
    CacheInfo stats;

    // Reopening a later track in a solid group can require replaying the
    // entire prefix. Keep its first page over similarly cold ordinary pages.
    auto victim() {
        auto oldest=pages.rend();
        unsigned inspected=0;
        for (auto i=pages.rbegin();i!=pages.rend();++i) {
            if (i->loading) continue;
            if (oldest==pages.rend()) oldest=i;
            if (!i->expensiveStart) return i;
            if (++inspected==16) break;
        }
        return oldest;
    }
};
Cache cache;
void prune() {
    std::erase_if(cache.windows,[](const Saved& s) {
        auto owner=s.stream.lock();
        return !owner || owner->retired.load();
    });
}
}

// Share the 64 MiB allocation budget. Limit dictionaries to one quarter so
// that sequential playback always has space, even with many open albums.
void remember(const std::shared_ptr<Deflate>& stream,Checkpoint point,const Window& history) {
    std::lock_guard guard(cache.mutex);
    if (stream->retired) return;
    prune();
    auto& windows=cache.windows;
    for (auto& s:windows)
        if (s.point.position==point.position && s.stream.lock()==stream) return;
    if (windows.size()>=cacheLimit/4/sizeof(Window)) windows.pop_back();
    if (cache.bytes()+sizeof(Window)>cacheLimit) {
        auto& pages=cache.pages;
        auto last=cache.victim();
        if (last==pages.rend()) return;
        pages.erase(std::prev(last.base()));
        ++cache.stats.evictions;
    }
    auto& slot=windows.emplace_front();
    slot.stream=stream;
    slot.point=point;
    slot.history=history;
}

Checkpoint nearest(const Deflate& stream,uint64_t pos,Window& history) {
    std::lock_guard guard(cache.mutex);
    auto& windows=cache.windows;
    auto best=windows.end();
    for (auto i=windows.begin();i!=windows.end();++i)
        if (i->point.position<=pos && (best==windows.end() || best->point.position<i->point.position)
            && i->stream.lock().get()==&stream) best=i;
    if (best==windows.end()) return {};
    windows.splice(windows.begin(),windows,best);
    history=best->history;
    return best->point;
}

void discardPages(const Index& index) {
    std::lock_guard guard(cache.mutex);
    index.retired=true;
    if (index.tar && index.tar->deflate) index.tar->deflate->retired=true;
    for (const auto& [_,m]:index.files)
        if (m.deflate) m.deflate->retired=true;
    prune();
    std::erase_if(cache.pages,[&](const Page& p){return !p.loading && p.index.lock().get()==&index;});
    ++cache.revision;
    cache.ready.notify_all();
}

CacheInfo cacheInfo() {
    std::lock_guard guard(cache.mutex);
    prune();
    auto result=cache.stats;
    result.bytes=cache.bytes();
    result.checkpointBytes=cache.windows.size()*sizeof(Window);
    return result;
}

// One transient decoder per open indexed song. Tags, lyrics and playback
// have different cancellation tokens. Bind only the caller currently doing
// I/O, and never hold the cache mutex while waiting on the codec.
struct SolidCursor {
    InputSource source;
    std::stop_source cancel;
    uint64_t checked{},next{};
    uint32_t crc{};
    bool busy{};
};

class Reader {
    const Path root;
    const std::shared_ptr<const Index> index;
    Member member;
    const uint64_t length;
    uint64_t skip{};
    bool mp3{},lyric{};
    std::unique_ptr<Source> source;
    bool external{};
    std::shared_ptr<SolidCursor> cursor;

    void decode(uint64_t start,Page& page,DWORD bytes) {
        auto* data=page.data.get();
        page.badPrefix=false;
        if (!cursor) {
            if (!source && external) throw E_FAIL;
            if (!source) source=openSource(root,*index,member,stop);
            source->read(start,data,bytes);
            return;
        }
        auto& c=*cursor;
        if (!c.source) c.cancel=std::stop_source{};
        std::stop_callback cancel(stop,[&]{c.cancel.request_stop();});
        if (!c.source) c.source=openSource(root,*index,member,c.cancel.get_token());
        c.source->read(start,data,bytes);
        auto& span=*member.solid;
        if (!start) {
            c.checked=c.crc=0;
            if (span.prefix) page.badPrefix=checksum32(data,span.prefix)!=span.prefixCrc;
        }
        // An XZ envelope has no 7z member checksum. Preserve the original
        // checksums independently, even when the two files share a page.
        if (start==c.checked) {
            const auto prefix=start?0:span.prefix;
            c.crc=checksum32(data+prefix,bytes-prefix,c.crc);
            c.checked+=bytes;
            if (c.checked==span.bytes) {
                // Keep a known failure with this file version even if another
                // reader outlives the decoder or reopens with partial cache hits.
                if (c.crc!=span.crc) {
                    span.badCrc=true;
                    if (!lyric) throw E_FAIL;
                }
                c.source.reset(); // release the dictionary after a complete pass
            }
        }
    }

public:
    const std::stop_token stop;
    std::mutex mutex;

    Reader(Path disk,std::shared_ptr<const Index> directory,Member item,std::stop_token token,bool isMp3)
        :root(std::move(disk)),index(std::move(directory)),member(item),length(item.bytes),mp3(isMp3),stop(token) {
        std::lock_guard guard(cache.mutex);
        if (auto& span=member.solid) {
            skip=member.blockOffset-span->position;
            lyric=span->prefix && !skip;
            member.blockOffset=span->position;
            member.bytes=span->bytes;
            cursor=span->cursor.lock();
            if (!cursor) {
                cursor=std::make_shared<SolidCursor>();
                span->cursor=cursor;
            }
        }
        ++cache.readers;
    }
    Reader(InputSource stream,uint64_t size,std::stop_token token)
        :Reader({},std::make_shared<Index>(),Member{0,size},token,false) {
        external=true;
        source=std::move(stream);
    }
    ~Reader() {
        std::lock_guard guard(cache.mutex);
        if (!--cache.readers) cache.pages.clear();
        else if (external) std::erase_if(cache.pages,[&](const Page& p){return p.index.lock()==index;});
    }

    DWORD copy(uint64_t pos,BYTE* dest,DWORD count) {
        if (pos>=length) return 0;
        count=DWORD(std::min<uint64_t>(count,length-pos));
        pos+=skip;
        const auto start=pos-pos%pageSize;
        const auto block=member.blockFirst==UINT32_MAX?member.index:member.blockFirst;
        const auto offset=member.blockOffset+start;
        const auto bytes=DWORD(std::min<uint64_t>(pageSize,member.bytes-start));
        const auto within=DWORD(pos-start);
        const auto n=std::min(count,bytes-within);
        std::unique_lock guard(cache.mutex);
        auto& pages=cache.pages;
        bool tailProbe=mp3 && cursor && dest && member.bytes<=cacheLimit/2 &&
                       member.bytes-pos<=pageSize;
        for (;;) {
            if (stop.stop_requested()) throw E_ABORT;
            if (cursor && member.solid->badCrc && !lyric) throw E_FAIL;
            auto found=std::find_if(pages.begin(),pages.end(),[&](const Page& p) {
                return p.block==block && p.offset==offset && p.index.lock()==index;
            });
            if (found!=pages.end()) {
                if (!found->loading) {
                    if (lyric && found->badPrefix) throw E_FAIL;
                    pages.splice(pages.begin(),pages,found);
                    if (dest) std::memcpy(dest,found->data.get()+within,n);
                    ++cache.stats.hits;
                    return n;
                }
            } else if (!cursor || !cursor->busy) {
                // Media Foundation probes the MP3 tail and returns to the
                // head. Keep the intervening pages it would otherwise have
                // to decompress twice. A cold random seek never fills a gap.
                if (tailProbe && cursor->next && cursor->next<start) {
                    tailProbe=false;
                    auto p=cursor->next;
                    guard.unlock();
                    for (;p<start;p+=pageSize) copy(p-skip,nullptr,0);
                    guard.lock();
                    continue;
                }
                if (cache.bytes()+pageSize<=cacheLimit) {
                    pages.emplace_front();
                    break;
                }
                auto victim=cache.victim();
                if (victim!=pages.rend()) {
                    pages.splice(pages.begin(),pages,std::prev(victim.base()));
                    ++cache.stats.evictions;
                    break;
                }
            }
            // A different reader is fetching this page, or every slot is busy.
            const auto before=cache.revision;
            if (!cache.ready.wait(guard,stop,[&]{return before!=cache.revision;})) throw E_ABORT;
        }
        auto page=pages.begin();
        page->loading=true;
        page->index=index;
        page->block=block;
        page->offset=offset;
        page->expensiveStart=!start && member.blockOffset>=pageSize;
        if (cursor) cursor->busy=true;
        guard.unlock();
        try {
            decode(start,*page,bytes);
            if (stop.stop_requested()) throw E_ABORT;
        } catch (...) {
            // Never resume a failed decompressor or trust a completed CRC
            // cursor after a short read or checksum mismatch.
            source.reset();
            if (cursor) cursor->source.reset();
            guard.lock();
            if (cursor) {cursor->busy=false;cursor->next=0;}
            pages.erase(page);
            ++cache.revision;
            cache.ready.notify_all();
            throw;
        }
        guard.lock();
        page->loading=false;
        if (cursor) {cursor->busy=false;cursor->next=start+bytes;}
        cache.stats.loaded+=bytes;
        const bool failed=lyric && page->badPrefix;
        if (!failed && dest) std::memcpy(dest,page->data.get()+within,n);
        if (index->retired) pages.erase(page);
        ++cache.revision;
        cache.ready.notify_all();
        if (failed) throw E_FAIL;
        return n;
    }
};

std::shared_ptr<Reader> pagedSource(InputSource source,uint64_t size,std::stop_token stop) {
    return std::make_shared<Reader>(std::move(source),size,stop);
}

std::shared_ptr<Reader> open(const Path& path,FileStamp& stamp,std::stop_token stop) try {
    auto root=container(path);
    if (root.empty() || path.native().size()<=root.native().size()) return {};
    auto index=list(root,stop);
    if (!index || stop.stop_requested()) return {};
    const auto it=index->files.find(path.native().substr(root.native().size()+1));
    if (it==index->files.end()) return {};
    stamp={index->modified,it->second.bytes};
    return std::make_shared<Reader>(std::move(root),index,it->second,stop,!_wcsicmp(path.extension().c_str(),L".mp3"));
} catch (...) {return {};}

bool readAt(Reader& reader,uint64_t offset,void* data,DWORD count,DWORD& got) noexcept {
    got=0;
    try {
        std::lock_guard guard(reader.mutex);
        while (got<count) {
            const auto n=reader.copy(offset+got,static_cast<BYTE*>(data)+got,count-got);
            if (!n) break;
            got+=n;
        }
        return true;
    } catch (...) {
        got=0;
        SetLastError(reader.stop.stop_requested()?ERROR_CANCELLED:ERROR_INVALID_DATA);
        return false;
    }
}
}
