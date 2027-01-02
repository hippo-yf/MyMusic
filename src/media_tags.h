#pragma once
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string_view>

struct Details;
namespace media_file {struct File;}
namespace media_tags {
// Use an already open member so a decoder fallback can reuse the same pages.
void details(const media_file::File& file,std::stop_token stop,Details& result);
enum class Target { lyrics, artwork };
enum class Field {
    id3Lyrics, id3Sync, utf8, utf16, utf16be, asfSync,
    apic, pic, flacPicture, vorbisPicture, vorbisArt, mp4Art, asfPicture
};
struct Status {
    bool readFailed{};
    bool allowShell{};
};
// Only fields for the requested target are loaded. Views expire when the
// callback returns. Return true to stop once the preferred field is usable.
using Visitor=std::function<bool(Field,std::string_view)>;
Status scan(const std::filesystem::path& path,std::stop_token stop,Target target,const Visitor& visit);
}
