#include "cover_cache.h"
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <algorithm>
#include <fstream>
#include <limits>

namespace fs=std::filesystem;
namespace {
std::string digest(const ImageBytes& data) {
    if (data.empty() || data.size()>covers::maxJpeg) return {};
    unsigned char hash[32]{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<PUCHAR>(data.data()),
                   static_cast<ULONG>(data.size()),hash,sizeof(hash))<0) return {};
    constexpr char hex[]="0123456789abcdef";
    std::string key;
    key.reserve(64);
    for (auto byte:hash) {
        key+=hex[byte>>4];
        key+=hex[byte&15];
    }
    return key;
}

fs::path location(const fs::path& playlist,const std::string& key) {
    return playlist.parent_path()/L"cache"/L"covers"/(key+".jpg");
}

constexpr size_t maxLength=12*1024*1024;
constexpr size_t chunk=64*1024;
template<class Sink>
bool transfer(std::istream& in,CoverRef range,Sink sink) {
    std::array<char,chunk> data;
    if (!range.length || range.length>maxLength || !in.seekg(range.offset)) return false;
    while (range.length) {
        auto count=static_cast<DWORD>(std::min(range.length,chunk));
        if (!in.read(data.data(),count) || !sink(data.data(),count)) return false;
        range.length-=count;
    }
    return true;
}
}

namespace covers {
bool validKey(std::string_view key) {
    return key.size()==64 && key.find_first_not_of("0123456789abcdef")==std::string_view::npos;
}

ImageBytes load(const fs::path& playlist,const std::string& key) {
    if (playlist.empty() || !validKey(key)) return {};
    std::ifstream in(location(playlist,key),std::ios::binary|std::ios::ate);
    if (!in) return {};
    auto length=static_cast<std::streamoff>(in.tellg());
    if (length<1 || length>static_cast<std::streamoff>(maxJpeg)) return {};
    ImageBytes bytes(static_cast<size_t>(length));
    if (!in.seekg(0) || !in.read(reinterpret_cast<char*>(bytes.data()),length) || digest(bytes)!=key) return {};
    return bytes;
}

void discard(const fs::path& playlist,const std::set<std::string>& keys) {
    if (playlist.empty() || keys.empty()) return;
    const auto cache=playlist.parent_path()/L"cache";
    for (const auto& dir:{cache,cache/L"covers"}) {
        const auto attr=GetFileAttributesW(dir.c_str());
        if (attr==INVALID_FILE_ATTRIBUTES || !(attr&FILE_ATTRIBUTE_DIRECTORY) ||
            (attr&FILE_ATTRIBUTE_REPARSE_POINT)) return;
    }
    for (const auto& key:keys) {
        if (!validKey(key)) continue;
        const auto file=location(playlist,key);
        const auto attr=GetFileAttributesW(file.c_str());
        if (attr==INVALID_FILE_ATTRIBUTES || (attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) continue;
        // A foreign or replaced file is not ours to remove.
        if (!load(playlist,key).empty()) DeleteFileW(file.c_str());
    }
}

std::string store(const fs::path& playlist,const ImageBytes& jpeg) {
    auto key=digest(jpeg);
    if (playlist.empty() || key.empty()) return {};
    if (load(playlist,key)==jpeg) return key;
    auto file=location(playlist,key);
    std::error_code ec;
    fs::create_directories(file.parent_path(),ec);
    if (ec) return {};
    auto temp=file;
    temp+=L"."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(GetCurrentThreadId())+L".tmp";
    std::ofstream out(temp,std::ios::binary);
    if (!out) return {};
    out.write(reinterpret_cast<const char*>(jpeg.data()),static_cast<std::streamsize>(jpeg.size()));
    out.close();
    if (out && MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        return key;
    fs::remove(temp,ec);
    return load(playlist,key)==jpeg?key:std::string{};
}
}

ImageBytes Library::coverFor(const Track& track) const {
    if (!track.coverKey().empty()) return covers::load(coverFile_,track.coverKey());
    auto ref=track.storedCover;
    if (!ref.length || ref.length>maxLength || fileStamp(coverFile_)!=coverStamp_) return {};
    std::ifstream in(coverFile_,std::ios::binary);
    ImageBytes bytes(ref.length/4*3);
    size_t done=0;
    if (!transfer(in,ref,[&](const char* code,DWORD n) {
        auto count=static_cast<DWORD>(bytes.size()-done);
        if (!CryptStringToBinaryA(code,n,CRYPT_STRING_BASE64,bytes.data()+done,&count,nullptr,nullptr))
            return false;
        done+=count;
        return true;
    })) return {};
    bytes.resize(done);
    return bytes;
}

namespace covers {
void index(std::istream& in,Track& track,size_t hint) {
    if (in.peek()!='C') return;
    in.get();
    if (in.get()!=' ') {
        in.ignore(std::numeric_limits<std::streamsize>::max(),'\n');
        track.coverKnown=false;
        return;
    }
    const auto offset=static_cast<std::streamoff>(in.tellg());
    if (hint && hint<=maxLength && hint%4==0) {
        in.seekg(offset+static_cast<std::streamoff>(hint));
        if (in && in.peek()=='\n') {
            in.get();
            track.storedCover={offset,hint};
            return;
        }
        in.clear();
        in.seekg(offset);
    }
    // Older playlists have no length hint. Skip without allocating a whole line.
    in.ignore(std::numeric_limits<std::streamsize>::max(),'\n');
    auto length=in.gcount()-(in.eof()?0:1);
    if (length%4==1) --length; // CRLF
    if (length>0 && length<=static_cast<std::streamsize>(maxLength) && length%4==0)
        track.storedCover={offset,static_cast<size_t>(length)};
    else track.coverKnown=false;
}


std::string_view Writer::keyFor(std::ostream& out,Track& track) {
    if (!out) return {};
    if (!track.storedCover.length && (!relocate_ || track.coverKey().empty())) return track.coverKey();
    auto data=library_.coverFor(track);
    if (track.storedCover.length) data=thumbnail(data);
    auto key=store(destination_,data);
    if (key.empty()) {
        // A failed migration must not orphan the original inline image.
        out.setstate(std::ios::failbit);
        return {};
    }
    pending_.emplace_back(&track,std::move(key));
    return pending_.back().second;
}

void Writer::commit() {
    for (auto& [track,key]:pending_) {
        track->setCoverKey(std::move(key));
        track->storedCover={};
        track->coverKnown=true;
    }
}
}
