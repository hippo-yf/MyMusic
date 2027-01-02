#pragma once
#include "archive.h"
#include <array>

namespace archives {
inline constexpr DWORD pageSize=256u<<10;
// Each consumer owns its seek position and cancellation token. For indexed
// solid files, the cache serializes misses through a single live decoder.
struct Source {
    virtual ~Source()=default;
    virtual void read(uint64_t offset,void* data,DWORD size)=0;
};
std::unique_ptr<Source> openSource(const Path& root,const Index& index,const Member& member,std::stop_token stop);
using InputSource=std::unique_ptr<Source>;
// External seekable streams use the same page pool and capacity as archives.
std::shared_ptr<Reader> pagedSource(InputSource source,uint64_t size,std::stop_token stop);
InputSource diskSource(const Path& root,std::stop_token stop);
InputSource slice(InputSource source,uint64_t offset,uint64_t size);
void discardPages(const Index& index);

struct Deflate {
    uint64_t packed;
    uint32_t crc;
    bool gzip;
    std::atomic<bool> retired{};
    Deflate(uint64_t size,uint32_t checksum,bool wrapped):packed(size),crc(checksum),gzip(wrapped) {}
};
struct Checkpoint {
    uint64_t packed{},position{};
    uint32_t crc{};
    unsigned bits{};
};
using Window=std::array<BYTE,32768>;
Checkpoint nearest(const Deflate& stream,uint64_t pos,Window& history);
void remember(const std::shared_ptr<Deflate>& stream,Checkpoint point,const Window& history);
InputSource inflateSource(InputSource compressed,const Member& member,std::stop_token stop);
uint32_t checksum32(const BYTE* data,size_t size,uint32_t previous=0);

enum class Framing {zstd,bzip,xz,lzma2};
struct Block {
    uint64_t start{},end{}; // bits for bzip2, bytes for Zstandard/XZ (without XZ padding)
    uint64_t position{},size{};
    uint32_t crc{};
    BYTE flags{}; // bzip2 level, XZ check type or LZMA2 dictionary property
    Framing format{Framing::zstd};
};
struct Blocks {
    std::vector<Block> entries;
    uint64_t bytes{};
};
struct SolidCursor;
struct SolidSpan {
    uint64_t position{},bytes{};
    uint32_t crc{},prefix{},prefixCrc{};
    std::atomic<bool> badCrc{};
    std::weak_ptr<SolidCursor> cursor; // protected by the page cache lock
};
std::shared_ptr<Blocks> indexLzma2(Source& file,uint64_t start,uint64_t packed,uint64_t bytes,
                                   BYTE dictionary,size_t maxBlocks,std::stop_token stop);
std::shared_ptr<Blocks> indexBlocks(const Path& root,uint64_t packed,Framing format,uint64_t limit,std::stop_token stop);
InputSource blockSource(const Path& root,const Member& member,std::stop_token stop);
// Each independent block/frame is decoded by the same bundled format handler.
uint64_t measureBlock(InputSource source,uint64_t packed,bool bzip,uint64_t limit,std::stop_token stop);
InputSource decodeBlock(InputSource source,uint64_t packed,Framing format,uint64_t size,std::stop_token stop);
}
