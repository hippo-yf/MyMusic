#include "media_tags.h"
#include "cover_cache.h"
#include "dsd_reader.h"
#include "id3.h"
#include "lyrics.h"
#include <algorithm>
#include <cstring>

// Bounded, offset-based metadata walk shared by independent lyric and
// artwork jobs. Never read audio payloads or a whole MP4 mdat to get a tag.
namespace media_tags {
namespace {
using Bytes=std::string_view;
using Offset=uint64_t;
using id3::be;
uint32_t le(Bytes b) {
    uint32_t n=0;
    for (auto i=b.size();i;--i) n=(n<<8)+static_cast<unsigned char>(b[i-1]);
    return n;
}
struct Reader {
    media_file::File in;
    std::stop_token stop;
    bool pictures;
    const Visitor& visit;
    size_t budget=pictures?2*covers::maxImage:4*lyrics::detail::maxBytes;
    int reads=8192;
    bool finished{},failed{};
    bool done() const {return finished || reads<=0 || !budget || stop.stop_requested();}
    void offer(Field field,Bytes data) {
        if (!done() && !data.empty()) finished=visit(field,data);
    }
    std::string read(Offset at,size_t size) {
        if (done() || !size) return {};
        if (size>budget || size>(pictures?2*covers::maxImage:lyrics::detail::maxBytes) ||
            at>in.size || size>in.size-at) {failed=true;return {};}
        budget-=size;
        --reads;
        std::string s(size,'\0');
        DWORD got{};
        if (!media_file::readAt(in.handle.get(),at,s.data(),DWORD(size),got) || got!=size) {
            failed=true;
            return {};
        }
        return s;
    }
    void id3(Offset pos,Offset end) {
        ::id3::scan(pos,end,[&](Offset at,size_t n){return read(at,n);},
            [&](Bytes id){return pictures?(id=="APIC" || id=="PIC"):
                (id=="SYLT" || id=="SLT" || id=="USLT" || id=="ULT");},
            [&](Bytes id,Bytes data) {
                if (pictures) offer(id=="PIC"?Field::pic:Field::apic,data);
                else offer(id=="SYLT" || id=="SLT"?Field::id3Sync:Field::id3Lyrics,data);
                return done();
            });
    }
    void comments(Offset pos,Offset end,auto fetch) {
        if (pos+8>end) return;
        pos+=4ULL+le(fetch(pos,4));
        if (pos+4>end) return;
        auto count=le(fetch(pos,4));
        pos+=4;
        // An Ogg comment packet is already in memory. Limit iterations even
        // when the packet contains a huge number of empty fields.
        for (unsigned i=0;i<count && i<65536 && pos+4<=end && !done();++i) {
            const auto size=le(fetch(pos,4));
            pos+=4;
            if (pos+size>end) return;
            const auto prefix=fetch(pos,std::min(size,32u));
            auto field=[&](Bytes name,Field kind) {
                if (prefix.size()>=name.size() && !_strnicmp(prefix.data(),name.data(),name.size()))
                    offer(kind,fetch(pos+name.size(),size-name.size()));
            };
            if (pictures) {
                field("METADATA_BLOCK_PICTURE=",Field::vorbisPicture);
                field("COVERART=",Field::vorbisArt);
            } else {
                for (auto name:{"LYRICS=","UNSYNCEDLYRICS=","SYNCEDLYRICS=","UNSYNCED LYRICS="})
                    field(name,Field::utf8);
            }
            pos+=size;
        }
    }
    void ogg(Offset end) {
        // The second packet is Vorbis comments or OpusTags. A packet may
        // span multiple pages, or end in the middle of a page.
        std::string packet;
        Offset pos=0;
        const size_t limit=pictures?covers::maxImage*4/3+65536:lyrics::detail::maxBytes;
        bool first=true;
        for (int pages=0;pages<(pictures?1024:128) && pos+27<=end && !done();++pages) {
            auto header=read(pos,27);
            if (!header.starts_with("OggS")) return;
            pos+=27;
            auto sizes=read(pos,static_cast<unsigned char>(header[26]));
            pos+=sizes.size();
            size_t span=0;
            for (unsigned char n:sizes) {
                span+=n;
                if (pos+span>end) return;
                if (n==255) continue;
                if (!first) {
                    if (packet.size()+span>limit) {failed=true;return;}
                    packet+=read(pos,span);
                    auto skip=packet.starts_with("OpusTags")?8:packet.starts_with("\3vorbis")?7:0;
                    if (skip) comments(skip,packet.size(),[&](size_t at,size_t len){return Bytes(packet).substr(at,len);});
                    return;
                }
                first=false;
                pos+=span;
                span=0;
            }
            if (!first && span) {
                if (packet.size()+span>limit) {failed=true;return;}
                packet+=read(pos,span);
            }
            pos+=span;
        }
    }
    void flac(Offset end,Offset pos=4) {
        while (!done() && pos+4<=end) {
            auto h=read(pos,4);
            if (h.empty()) break;
            pos+=4;
            auto next=pos+be(Bytes(h).substr(1));
            if (next>end) return;
            if ((h[0]&127)==4) comments(pos,next,[this](Offset at,size_t len){return read(at,len);});
            else if (pictures && (h[0]&127)==6) offer(Field::flacPicture,read(pos,next-pos));
            if (h[0]&128) return;
            pos=next;
        }
    }
    void mp4(Offset pos,Offset end,int depth=0,bool matching=false) {
        while (!done() && pos+8<=end && depth<9) {
            auto hdr=read(pos,8);
            if (hdr.empty()) break;
            auto type=Bytes(hdr).substr(4);
            Offset n=be(Bytes(hdr).substr(0,4)),header=8;
            if (n==1) {
                header=16;
                auto ext=read(pos+8,8);
                if (ext.empty()) return;
                n=(Offset(be(Bytes(ext).substr(0,4)))<<32)+be(Bytes(ext).substr(4));
            } else if (!n) n=end-pos;
            if (n<header || n>end-pos) return;
            const bool wanted=type==(pictures?"covr":"\xa9lyr");
            if (type=="moov" || type=="udta" || type=="meta" || type=="ilst" || wanted)
                mp4(pos+header+(type=="meta"?4:0),pos+n,depth+1,wanted);
            else if (matching && type=="data" && n>header+8) {
                const auto field=pictures?Field::mp4Art:(be(read(pos+header,4))==2?Field::utf16be:Field::utf8);
                offer(field,read(pos+header+8,n-header-8));
            }
            pos+=n;
        }
    }
    void chunks(Offset end,bool bigEndian) {
        Offset pos=12;
        while (!done() && pos+8<=end) {
            auto h=read(pos,8);
            if (h.empty()) return;
            auto n=bigEndian?be(Bytes(h).substr(4)):le(Bytes(h).substr(4));
            pos+=8;
            if (pos+n>end) return;
            if (!_strnicmp(h.data(),"id3 ",4)) id3(pos,pos+n);
            pos+=Offset(n)+(n%2);
        }
    }
    void asfFields(Offset pos,Offset end,bool extended) {
        if (pos+2>end) return;
        auto count=le(read(pos,2));
        pos+=2;
        while (count-- && !done() && pos+(extended?6:12)<=end) {
            // Extended Content Description uses a 16-bit value size after
            // the name. Metadata and Metadata Library use a 32-bit size.
            const auto header=read(pos,extended?2:12);
            if (header.empty()) return;
            const auto len=le(Bytes(header).substr(extended?0:4,2));
            pos+=header.size();
            if (pos+len+(extended?4:0)>end) return;
            const auto name=len<=64?lyrics::detail::decode(read(pos,len),1):std::wstring{};
            pos+=len;
            const auto info=extended?read(pos,4):header.substr(6);
            if (info.empty()) return;
            const auto type=le(Bytes(info).substr(0,2)),size=le(Bytes(info).substr(2));
            if (extended) pos+=4;
            if (pos+size>end) return;
            if (pictures) {
                if (type==1 && !_wcsicmp(name.c_str(),L"WM/Picture")) offer(Field::asfPicture,read(pos,size));
            } else if (!_wcsicmp(name.c_str(),L"WM/Lyrics") || !_wcsicmp(name.c_str(),L"WM/Lyrics_Synchronised")) {
                if (type==0 || type==1) offer(type?Field::asfSync:Field::utf16,read(pos,size));
            }
            pos+=size;
        }
    }
    void asf(Offset pos,Offset end,bool nested=false) {
        constexpr Bytes description("\x40\xa4\xd0\xd2\x07\xe3\xd2\x11\x97\xf0\x00\xa0\xc9\x5e\xa8\x50",16);
        constexpr Bytes extension("\xb5\x03\xbf\x5f\x2e\xa9\xcf\x11\x8e\xe3\x00\xc0\x0c\x20\x53\x65",16);
        constexpr Bytes metadata("\xea\xcb\xf8\xc5\xaf\x5b\x77\x48\x84\x67\xaa\x8c\x44\xfa\x4c\xca",16);
        constexpr Bytes library("\x94\x1c\x23\x44\x98\x94\xd1\x49\xa1\x41\x1d\x13\x4e\x45\x70\x54",16);
        while (!done() && pos+24<=end) {
            auto object=read(pos,24);
            if (object.empty() || le(Bytes(object).substr(20,4))) return;
            const auto n=le(Bytes(object).substr(16,4));
            if (n<24 || n>end-pos) return;
            if (object.starts_with(description)) asfFields(pos+24,pos+n,true);
            else if (object.starts_with(metadata) || object.starts_with(library)) asfFields(pos+24,pos+n,false);
            else if (!nested && n>=46 && object.starts_with(extension)) asf(pos+46,pos+n,true);
            pos+=n;
        }
    }
};
}

Status scan(const std::filesystem::path& path,std::stop_token stop,Target target,const Visitor& visit) {
    if (stop.stop_requested()) return {true};
    Reader r{media_file::File(path),stop,target==Target::artwork,visit};
    const Offset end=r.in.size;
    if (!r.in.handle || end<12) return {true};
    auto head=r.read(0,12);
    if (head.starts_with("ID3")) {
        r.id3(0,end);
        const Offset next=10ULL+be(Bytes(head).substr(6,4),7);
        if (!r.done() && next+4<=end && r.read(next,4)=="fLaC") r.flac(end,next+4);
    }
    else if (head.starts_with("DSD ") || head.starts_with("FRM8")) {
        dsd::Info info;
        if (SUCCEEDED(dsd::inspect(r.in,info,stop)) && info.tag) r.id3(info.tag,info.tagEnd);
    }
    else if (head.starts_with("fLaC")) r.flac(end);
    else if (head.starts_with("OggS")) r.ogg(end);
    else if (head.starts_with("RIFF") && head.ends_with("WAVE")) r.chunks(end,false);
    else if (head.starts_with("FORM") && (head.ends_with("AIFF") || head.ends_with("AIFC"))) r.chunks(end,true);
    else if (head.starts_with("\x30\x26\xb2\x75\x8e\x66\xcf\x11")) {
        const auto header=r.read(16,14);
        if (!header.empty() && !le(Bytes(header).substr(4,4)))
            r.asf(30,std::min<Offset>(end,le(Bytes(header).substr(0,4))));
    }
    else if (head.size()==12 && Bytes(head).substr(4,4)=="ftyp") r.mp4(0,end);
    return {r.failed || r.reads<=0 || !r.budget, !r.done() && !head.starts_with("RIFF")};
}
}
