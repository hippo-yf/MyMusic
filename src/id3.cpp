#include "id3.h"
#include "lyrics.h"

namespace id3 {
namespace {
struct Fetch {
    const media_file::File& file;
    std::stop_token stop;
    size_t budget,limit;
    int reads=4096;
    std::string operator()(uint64_t at,size_t size) {
        if (stop.stop_requested() || reads--<=0 || !size || size>budget || size>limit) return {};
        budget-=size;
        std::string data(size,0);
        DWORD got{};
        if (!media_file::readAt(file.handle.get(),at,data.data(),DWORD(size),got) || got!=size) return {};
        return data;
    }
};
}

Text text(const media_file::File& file,uint64_t start,uint64_t end,std::stop_token stop) {
    Text result;
    auto field=[&](Bytes id)->std::wstring* {
        if (id=="TIT2" || id=="TT2") return &result.title;
        if (id=="TPE1" || id=="TP1") return &result.artist;
        if (id=="TALB" || id=="TAL") return &result.album;
        return nullptr;
    };
    scan(start,end,Fetch{file,stop,256*1024,64*1024},field,[&](Bytes id,Bytes data) {
        if (uint8_t(data[0])<=3) *field(id)=lyrics::detail::decode(data.substr(1),data[0]);
        return !result.title.empty() && !result.artist.empty() && !result.album.empty();
    });
    return result;
}

std::vector<unsigned char> cover(const media_file::File& file,uint64_t start,uint64_t end,std::stop_token stop) {
    std::vector<unsigned char> picture;
    auto wanted=[](Bytes id) {return id=="APIC" || id=="PIC";};
    scan(start,end,Fetch{file,stop,9*1024*1024,8*1024*1024},wanted,[&](Bytes id,Bytes data) {
        const auto encoding=uint8_t(data[0]);
        if (encoding>3) return false;
        const auto mimeEnd=id=="PIC"?size_t(3):data.find('\0',1);
        if (mimeEnd==Bytes::npos || mimeEnd+2>=data.size()) return false;
        const bool front=data[mimeEnd+1]==3;
        if (!front && !picture.empty()) return false;
        const size_t unit=encoding==1 || encoding==2?2:1;
        for (size_t i=mimeEnd+2;i+unit<data.size();i+=unit) {
            if (data[i] || (unit==2 && data[i+1])) continue;
            picture.assign(data.begin()+i+unit,data.end());
            return front;
        }
        return false;
    });
    return picture;
}
}
