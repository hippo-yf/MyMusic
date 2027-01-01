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
}
