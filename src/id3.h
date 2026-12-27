#pragma once
#include "media_file.h"
#include <algorithm>
#include <stop_token>
#include <string_view>
#include <vector>

namespace id3 {
using Bytes=std::string_view;
inline uint32_t be(Bytes b,int bits=8) {
    uint32_t n=0;
    for (unsigned char c:b) n=(n<<bits)+c;
    return n;
}

// ID3v2.2/3/4. The caller budgets reads and chooses which frames to load.
// In particular, probing text fields must never load the album artwork.
void scan(uint64_t pos,uint64_t end,auto fetch,auto wanted,auto accept) {
    if (pos>end || end-pos<10) return;
    const auto hdr=fetch(pos,10);
    if (!hdr.starts_with("ID3")) return;
    const int v=hdr[3];
    if (v<2 || v>4 || (v==2 && (hdr[5]&64))) return;
    pos+=10;
    end=std::min(end,pos+be(Bytes(hdr).substr(6),7));
    if (hdr[5]&64) {
        auto ext=fetch(pos,4);
        if (ext.empty()) return;
        pos+=v==4?be(ext,7):4ULL+be(ext);
    }
    const size_t header=v==2?6:10;
    while (pos+header<=end) {
        auto frame=fetch(pos,header);
        if (frame.empty() || !frame[0]) return;
        auto id=Bytes(frame).substr(0,v==2?3:4);
        auto n=v==2?be(Bytes(frame).substr(3)):be(Bytes(frame).substr(4,4),v==4?7:8);
        pos+=header;
        if (pos+n>end) return;
        const int flags=v==2?0:static_cast<unsigned char>(frame[9]);
        if (wanted(id) && !(flags&(v==4?0x4c:0xe0))) {
            auto data=fetch(pos,n);
            if ((hdr[5]&128) || (v==4 && (flags&2))) {
                size_t out=0;
                for (size_t i=0;i<data.size();++i) {
                    data[out++]=data[i];
                    if (data[i]=='\xff' && i+1<data.size() && !data[i+1]) ++i;
                }
                data.resize(out);
            }
            const auto prefix=v==4 && (flags&1)?4u:0u;
            if (data.size()>prefix && accept(id,Bytes(data).substr(prefix))) return;
        }
        pos+=n;
    }
}

struct Text {std::wstring title,artist,album;};
Text text(const media_file::File& file,uint64_t start,uint64_t end,std::stop_token stop);
std::vector<unsigned char> cover(const media_file::File& file,uint64_t start,uint64_t end,std::stop_token stop);
}
