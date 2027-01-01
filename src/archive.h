#pragma once
#include "library.h"
#include <atomic>
#include <windows.h>

// Paths keep their normal filesystem spelling: album.zip\disc\01.flac.
// Only archive access resolves the physical file and the relative member.
namespace archives {
using Path=std::filesystem::path;
bool supported(const Path& path);
// Returns the first part for a continuation volume, otherwise an empty path.
Path firstPart(const Path& path);
// Optional short-lived cache when walking consecutive members of the same package.
bool inside(const Path& path,Path* lastArchive=nullptr);
Path container(const Path& path);
std::wstring folderName(const Path& root);

struct Deflate;
struct Blocks;
struct SolidSpan;
struct Member {
    uint32_t index;
    uint64_t bytes;
    // Physical offset for a plain member, or its local header for stored ZIP.
    // Other formats use the SDK's member number and stream/block index.
    uint64_t offset{UINT64_MAX};
    std::optional<uint32_t> zipCrc;
    std::shared_ptr<Deflate> deflate;
    std::shared_ptr<const Blocks> blocks;
    // First SDK item of the solid group, including non-music members.
    uint32_t blockFirst{UINT32_MAX};
    uint64_t blockOffset{};
    std::shared_ptr<SolidSpan> solid;
};
struct Index {
    FileStamp stamp;
    std::map<Path,Member,PathLess> files;
    std::map<Path,FileStamp,PathLess> volumes;
    std::optional<Member> tar; // outer member containing the indexed TAR
    mutable std::atomic<bool> retired{};
    uint64_t modified{};
    size_t nameChars{},blockCount{};
    bool encrypted{},oversize{},tarStream{};
};
enum class Error { none, unreadable, library };
std::shared_ptr<const Index> list(const Path& archive,std::stop_token stop={},bool refresh=false,
                                  Error* error=nullptr);
FileStamp stat(const Path& path,bool* readable=nullptr);
bool regular(const Path& path);
bool directory(const Path& path);
void discard(const Path& archive);
Paths cachedRoots();
class Reader;
std::shared_ptr<Reader> open(const Path& path,FileStamp& stamp,std::stop_token stop);
bool readAt(Reader& reader,uint64_t offset,void* data,DWORD count,DWORD& got) noexcept;

inline constexpr size_t cacheLimit=64ull<<20;
struct CacheInfo {
    size_t bytes{},checkpointBytes{};
    uint64_t loaded{},hits{},evictions{};
};
CacheInfo cacheInfo();
}
