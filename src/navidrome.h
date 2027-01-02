#pragma once
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>
#include <cstdint>
#include "library.h"
#include "media_file.h"

namespace lyrics {struct Sheet;}

// Remote references contain a server/account fingerprint and an opaque song
// identifier. They are never sent to the filesystem or used as network URLs.
namespace navidrome {
struct Connection {
    std::wstring url, user, secret; // Empty username selects an OpenSubsonic API key.
};
bool load(const std::filesystem::path& file, Connection& connection);
bool save(const std::filesystem::path& file, const Connection& connection);
bool validAddress(const std::wstring& url);
inline bool remote(const std::filesystem::path& path) {return path.native().starts_with(L"navidrome:");}
bool validReference(const std::filesystem::path& path);
std::wstring origin(const Connection& connection);
media_file::Remote openStream(const Connection& connection,const std::filesystem::path& path,std::stop_token stop);
lyrics::Sheet songLyrics(const Connection&,const std::filesystem::path&,std::stop_token);
std::vector<unsigned char> coverArt(const Connection&,const std::filesystem::path&,std::stop_token);

enum class Kind { libraries, albums, artists, songs, artist, album, song };
std::wstring collectionKey(const std::wstring& server,Kind kind,const std::wstring& library,const std::wstring& id);
constexpr int pageSize=200;
struct Location {
    Kind kind=Kind::libraries;
    std::wstring library, libraryName, id, name, query;
    int offset{}, total=-1, cursor=-1;
    float scroll{};
    bool paged() const {return kind==Kind::albums || kind==Kind::songs;}
};
struct Entry {
    Kind target;
    std::wstring id, title, artist, album, info;
    std::wstring suffix;
    uint64_t size{};
    int duration{},bitrate{},sampleRate{},channels{},bits{};
};
std::filesystem::path reference(const std::wstring& origin,const Entry& entry);
struct Page {
    std::vector<Entry> rows;
    int total=-1;
    bool more{};
    std::wstring error;
};
Page browse(const Connection&,const Location&,std::stop_token);
struct Collection {
    std::wstring name,key;
    std::vector<Track> tracks;
    int skipped{};
    void append(const std::wstring& server,std::vector<Entry> entries);
};
struct CollectionBatch {
    std::vector<Collection> collections;
    std::wstring error;
};
CollectionBatch readCollections(const Connection&,const std::wstring& library,const std::vector<Entry>& selected,
                                std::stop_token,const std::function<void(int,int)>& progress);
}
