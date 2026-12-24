#pragma once
#include "library.h"
#include <iosfwd>

namespace covers {
constexpr unsigned maxEdge=640;
constexpr size_t maxJpeg=2*1024*1024;
bool validKey(std::string_view key);
ImageBytes thumbnail(ImageBytes& original);
std::string store(const std::filesystem::path& playlist,const ImageBytes& jpeg);
ImageBytes load(const std::filesystem::path& playlist,const std::string& key);

// Only older playlists contain inline images. Keep their ranges valid until
// the new playlist and all referenced files have been installed.
void index(std::istream& in,Track& track,size_t hint);
class Writer {
public:
    Writer(const Library& library,const std::filesystem::path& source,const std::filesystem::path& destination)
        :library_(library),destination_(destination),relocate_(!source.empty() &&
            source.parent_path()!=destination.parent_path()) {}
    // Consumed immediately, valid until the next keyFor() or commit().
    std::string_view keyFor(std::ostream& out,Track& track);
    void commit();
private:
    const Library& library_;
    std::filesystem::path destination_;
    bool relocate_{};
    std::vector<std::pair<Track*,std::string>> pending_;
};
}
