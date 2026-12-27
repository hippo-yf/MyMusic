#pragma once
#include <iosfwd>
#include <array>
#include <vector>
#include <string_view>

class Library;
namespace covers { class Writer; }

namespace playlist_file {
inline constexpr std::string_view magic="MyMusic4";
inline constexpr unsigned seekRevision=1;

// Transient SHA-256 of each uncompressed 64 KiB block. Never persisted.
using Fingerprints=std::vector<std::array<unsigned char,32>>;
// read() starts immediately after magic and populates an empty, staged library.
bool read(std::istream& in,Library& lib,Fingerprints& blocks);
bool write(std::ostream& out,Library& lib,covers::Writer& artwork,Fingerprints& blocks);
bool unchanged(Library& lib,const Fingerprints& blocks);
}
