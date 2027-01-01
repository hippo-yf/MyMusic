#include "cover_cache.h"
#include "ape_reader.h"
#include "media_tags.h"
#include "id3.h"
#include <wincrypt.h>
#include <cstring>

namespace covers {
namespace {
using Bytes=std::string_view;
using media_tags::Field;
struct Candidate {
    unsigned type{};
    Bytes data;
};

bool skipDescription(Bytes& body,size_t unit) {
    for (size_t i=0;i+unit<=body.size();i+=unit) {
        if (body[i] || (unit==2 && body[i+1])) continue;
        body.remove_prefix(i+unit);
        return true;
    }
    return false;
}

Candidate id3Picture(Bytes b,bool shortId) {
    if (b.size()<5 || uint8_t(b[0])>3) return {};
    const size_t unit=b[0]==1 || b[0]==2?2:1;
    const size_t end=shortId?3:b.find('\0',1);
    if (end==Bytes::npos || end+2>=b.size() || b.substr(1,3)=="-->") return {};
    const auto type=uint8_t(b[end+1]);
    b.remove_prefix(end+2);
    if (!skipDescription(b,unit)) return {};
    return {type,b};
}

Candidate flacPicture(Bytes b) {
    if (b.size()<32) return {};
    const auto type=id3::be(b.substr(0,4));
    b.remove_prefix(4);
    for (int i=0;i<2;++i) { // MIME and UTF-8 description
        if (b.size()<4) return {};
        const auto n=id3::be(b.substr(0,4));
        if (n>b.size()-4 || (!i && b.substr(4,n)=="-->")) return {};
        b.remove_prefix(4+n);
    }
    if (b.size()<20) return {};
    const auto n=id3::be(b.substr(16,4));
    if (n>b.size()-20) return {};
    return {type,b.substr(20,n)};
}

Candidate asfPicture(Bytes b) {
    if (b.size()<9) return {};
    const auto type=uint8_t(b[0]);
    uint32_t n{};
    std::memcpy(&n,b.data()+1,sizeof(n)); // WM/Picture stores a little-endian DWORD.
    b.remove_prefix(5);
    if (!skipDescription(b,2) || !skipDescription(b,2) || n>b.size()) return {};
    return {type,b.substr(0,n)};
}

std::string unbase64(Bytes field) {
    DWORD n{};
    if (field.empty() || field.size()>maxImage*4/3+65536 ||
        !CryptStringToBinaryA(field.data(),DWORD(field.size()),CRYPT_STRING_BASE64,nullptr,&n,nullptr,nullptr) ||
        !n || n>maxImage+65536) return {};
    std::string data(n,0);
    if (!CryptStringToBinaryA(field.data(),DWORD(field.size()),CRYPT_STRING_BASE64,
                              reinterpret_cast<BYTE*>(data.data()),&n,nullptr,nullptr)) return {};
    data.resize(n);
    return data;
}
}

Picture embedded(const std::filesystem::path& path,std::stop_token stop) {
    Picture result;
    if (ape::isFile(path) && !stop.stop_requested()) {
        try { result.jpeg=ape::picture(path,stop); }
        catch (...) {result.failed=true;}
        if (!result.jpeg.empty()) return result;
    }
    unsigned best=0;
    int attempts=0;
    const auto status=media_tags::scan(path,stop,media_tags::Target::artwork,[&](Field field,Bytes data) {
        std::string decoded;
        Candidate image;
        switch (field) {
        case Field::apic: case Field::pic: image=id3Picture(data,field==Field::pic);break;
        case Field::flacPicture: image=flacPicture(data);break;
        case Field::vorbisPicture: case Field::vorbisArt:
            decoded=unbase64(data);
            image=field==Field::vorbisPicture?flacPicture(decoded):Candidate{0,decoded};
            break;
        case Field::mp4Art: image={0,data};break;
        case Field::asfPicture: image=asfPicture(data);break;
        default: return false;
        }
        // Only a successfully decoded front cover can terminate a typed
        // picture search. MP4 covr entries have no role, so take the first good one.
        const unsigned rank=image.type==3?3:(image.type==1 || image.type==2)?1:2;
        if (rank<=best) return false;
        if (image.data.empty() || image.data.size()>maxImage) {result.failed=true;return false;}
        if (stop.stop_requested() || ++attempts>32) {result.failed=true;return true;}
        auto jpeg=thumbnail({reinterpret_cast<const BYTE*>(image.data.data()),image.data.size()});
        if (jpeg.empty()) {result.failed=true;return false;}
        result.jpeg=std::move(jpeg);
        best=rank;
        return rank==3 || field==Field::mp4Art;
    });
    if (stop.stop_requested()) return {};
    result.failed=result.jpeg.empty() && (status.readFailed || result.failed);
    return result;
}

Picture adjacent(const std::filesystem::path& audio,std::stop_token stop) {
    // Only look beside the audio file. Never open paths or URLs from tags.
    const auto dir=audio.parent_path();
    if (dir.empty()) return {};
    const auto stem=audio.stem().wstring();
    Picture result;
    for (const auto* name:{stem.c_str(),L"cover",L"folder",L"front"}) {
        for (const auto* ext:{L".jpg",L".jpeg",L".png",L".webp"}) {
            if (stop.stop_requested()) return {};
            const auto path=dir/(std::wstring(name)+ext);
            media_file::File file(path);
            if (!file.handle) {
                const auto error=GetLastError();
                if (error!=ERROR_FILE_NOT_FOUND && error!=ERROR_PATH_NOT_FOUND) result.failed=true;
                continue;
            }
            result.failed=true;
            if (!file.size || file.size>maxImage) continue;
            ImageBytes bytes(static_cast<size_t>(file.size));
            DWORD got{};
            if (!media_file::readAt(file.handle.get(),0,bytes.data(),DWORD(bytes.size()),got) ||
                got!=bytes.size() || stop.stop_requested()) continue;
            if (auto jpeg=thumbnail(bytes);!jpeg.empty()) return {std::move(jpeg)};
        }
    }
    return result;
}
}
