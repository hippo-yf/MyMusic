#pragma once
#include "library.h"
#include <iosfwd>
#include <span>

namespace covers {
constexpr unsigned maxEdge=640;
constexpr size_t maxImage=32*1024*1024;
constexpr size_t maxJpeg=2*1024*1024;
bool validKey(std::string_view key);
ImageBytes thumbnail(std::span<const unsigned char> original,unsigned edge=maxEdge);
struct Picture {
    ImageBytes jpeg;
    bool failed{};
};
Picture embedded(const std::filesystem::path& path,std::stop_token stop={});
Picture adjacent(const std::filesystem::path& audio,std::stop_token stop={});
std::string store(const std::filesystem::path& playlist,const ImageBytes& jpeg);
ImageBytes load(const std::filesystem::path& playlist,const std::string& key);
void discard(const std::filesystem::path& playlist,const std::set<std::string>& keys);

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
    std::set<std::string_view> copied_; // Views into the source tracks during export.
    std::vector<std::pair<Track*,std::shared_ptr<const std::string>>> pending_;
};
}
