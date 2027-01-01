#pragma once
#include "library.h"

// Paths keep their normal filesystem spelling: album.zip\disc\01.flac.
// Only archive access resolves the physical file and the relative member.
namespace archives {
using Path=std::filesystem::path;
bool supported(const Path& path);
// Optional short-lived cache when walking consecutive members of the same package.
bool inside(const Path& path,Path* lastArchive=nullptr);
Path container(const Path& path);
std::wstring folderName(const Path& root);

struct Member {
    uint32_t index;
    uint64_t bytes;
};
struct Index {
    FileStamp stamp;
    std::map<Path,Member,PathLess> files;
    size_t nameChars{};
    bool encrypted{},oversize{},tarGzip{};
};
enum class Error { none, unreadable, library };
std::shared_ptr<const Index> list(const Path& archive,std::stop_token stop={},bool refresh=false,
                                  Error* error=nullptr);
FileStamp stat(const Path& path,bool* readable=nullptr);
bool regular(const Path& path);
bool directory(const Path& path);
std::shared_ptr<const unsigned char[]> read(const Path& path,FileStamp& stamp,std::stop_token stop);
}
