#pragma once
#include <iosfwd>
#include <string_view>

class Library;
namespace covers { class Writer; }

namespace playlist_file {
inline constexpr std::string_view magic="MyMusic4";
inline constexpr unsigned seekRevision=1;

// read() starts immediately after magic and populates an empty, staged library.
bool read(std::istream& in,Library& lib);
bool write(std::ostream& out,Library& lib,covers::Writer& artwork);
}
