#include "media_tags.h"
#include "cover_cache.h"
#include "dsd_reader.h"
#include "id3.h"
#include "library.h"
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
    const media_file::File& in;
    std::stop_token stop;
    bool pictures;
    const Visitor& visit;
    Details* tags{};
    size_t budget=pictures?2*covers::maxImage:4*lyrics::detail::maxBytes;
    int reads=8192;
    bool finished{},failed{};
    bool done() const {return finished || reads<=0 || !budget || stop.stop_requested();}
    void offer(Field field,Bytes data) {
        if (visit && !done() && !data.empty()) finished=visit(field,data);
    }
    std::string read(Offset at,size_t size) {
        if (done() || !size) return {};
        if (size>budget || size>(pictures?2*covers::maxImage:lyrics::detail::maxBytes) ||
            at>in.size || size>in.size-at) {failed=true;return {};}
        budget-=size;
        --reads;
        std::string s(size,'\0');
        DWORD got{};
        if (!media_file::readAt(in,at,s.data(),DWORD(size),got) || got!=size) {
            failed=true;
            return {};
        }
        return s;
    }
    void id3(Offset pos,Offset end) {
        if (tags) {
            auto text=::id3::text(in,pos,end,stop);
            if (!text.title.empty()) tags->title=std::move(text.title);
            if (!text.artist.empty()) tags->artist=std::move(text.artist);
            if (!text.album.empty()) tags->album=std::move(text.album);
            return;
        }
        ::id3::scan(pos,end,[&](Offset at,size_t n){return read(at,n);},
            [&](Bytes id){return pictures?(id=="APIC" || id=="PIC"):
                (id=="SYLT" || id=="SLT" || id=="USLT" || id=="ULT");},
            [&](Bytes id,Bytes data) {
                if (pictures) offer(id=="PIC"?Field::pic:Field::apic,data);
                else offer(id=="SYLT" || id=="SLT"?Field::id3Sync:Field::id3Lyrics,data);
                return done();
            });
    }
    void text(std::wstring& dest,Offset pos,Offset n,int encoding=-1) {
        if (n && n<=65536 && dest.empty()) dest=lyrics::detail::decode(read(pos,n),encoding);
    }
    void mp3(Offset pos,Offset end) {
        // A frame count in the first Layer III frame avoids opening a decoder
        // that may seek to the end of a solid archive. Never infer a VBR
        // duration from the bitrate of a single frame.
        if (pos+54>end) return;
        const auto data=read(pos,54);
        if (data.empty()) return;
        const Bytes b=data;
        const auto header=be(b.substr(0,4)),version=(header>>19)&3,rate=(header>>10)&3;
        const auto bitrate=(header>>12)&15;
        if ((header>>21)!=0x7ff || ((header>>17)&3)!=1 || version==1 || rate==3 ||
            !bitrate || bitrate==15) return;
        const bool mono=((header>>6)&3)==3;
        size_t offset=4+(version==3?(mono?17:32):(mono?9:17));
        const auto xing=[&] {return b.substr(offset,4)=="Xing" || b.substr(offset,4)=="Info";};
        if (!xing() && !(header&(1u<<16))) offset+=2;
        uint32_t frames{};
        if (xing() && (be(b.substr(offset+4,4))&1)) frames=be(b.substr(offset+8,4));
        else if (b.substr(36,4)=="VBRI") frames=be(b.substr(50,4));
        if (!frames || frames>(end-pos)/24) return;
        constexpr unsigned mpegRates[]{44100,48000,32000};
        tags->info.sampleRate=mpegRates[rate]/(version==3?1:version==2?2:4);
        tags->info.channels=mono?1:2;
        tags->seconds=double(frames)*(version==3?1152:576)/tags->info.sampleRate;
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
            if (tags) {
                auto tag=[&](Bytes name,std::wstring& dest) {
                    if (!dest.empty() || size<=name.size() || size>65536 || prefix.size()<name.size() ||
                        _strnicmp(prefix.data(),name.data(),name.size())) return;
                    dest=lyrics::detail::decode(fetch(pos+name.size(),size-name.size()),3);
                };
                tag("TITLE=",tags->title);
                tag("ARTIST=",tags->artist);
                tag("ALBUM=",tags->album);
            } else if (pictures) {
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
            if (tags && (h[0]&127)==0 && next-pos==34) {
                // STREAMINFO packs the source format and 36-bit sample count together.
                const auto bytes=read(pos+10,8);
                if (bytes.size()==8) {
                    const auto fmt=be(Bytes(bytes).substr(0,4));
                    auto& a=tags->info;
                    a.sampleRate=fmt>>12;
                    a.channels=((fmt>>9)&7)+1;
                    a.bits=((fmt>>4)&31)+1;
                    const uint64_t samples=(uint64_t(fmt&15)<<32)|be(Bytes(bytes).substr(4));
                    if (a.sampleRate) tags->seconds=double(samples)/a.sampleRate;
                }
            } else if ((h[0]&127)==4) comments(pos,next,[this](Offset at,size_t len){return read(at,len);});
            else if (pictures && (h[0]&127)==6) offer(Field::flacPicture,read(pos,next-pos));
            if (h[0]&128) return;
            pos=next;
        }
    }
    void mp4(Offset pos,Offset end,int depth=0,bool matching=false,std::wstring* dest=nullptr) {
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
            auto tag=tags?(type=="\xa9nam"?&tags->title:type=="\xa9" "ART"?&tags->artist:
                           type=="\xa9" "alb"?&tags->album:nullptr):nullptr;
            const bool wanted=tags?tag!=nullptr:type==(pictures?"covr":"\xa9lyr");
            if (type=="moov" || type=="udta" || type=="meta" || type=="ilst" || wanted)
                mp4(pos+header+(type=="meta"?4:0),pos+n,depth+1,wanted,tag);
            else if (matching && type=="data" && n>header+8) {
                const auto field=pictures?Field::mp4Art:(be(read(pos+header,4))==2?Field::utf16be:Field::utf8);
                if (dest) text(*dest,pos+header+8,n-header-8,field==Field::utf16be?2:3);
                else offer(field,read(pos+header+8,n-header-8));
            }
            pos+=n;
        }
    }
    void waveInfo(Offset pos,Offset end) {
        if (pos+4>end || read(pos,4)!="INFO") return;
        pos+=4;
        while (!done() && pos+8<=end) {
            const auto h=read(pos,8);
            if (h.empty()) return;
            pos+=8;
            const auto n=le(Bytes(h).substr(4));
            if (pos+n>end) return;
            if (h.starts_with("INAM")) text(tags->title,pos,n);
            else if (h.starts_with("IART")) text(tags->artist,pos,n);
            else if (h.starts_with("IPRD")) text(tags->album,pos,n);
            pos+=Offset(n)+(n%2);
        }
    }
    void chunks(Offset end,bool bigEndian) {
        Offset pos=12;
        uint32_t bytesPerSecond{};
        while (!done() && pos+8<=end) {
            auto h=read(pos,8);
            if (h.empty()) return;
            auto n=bigEndian?be(Bytes(h).substr(4)):le(Bytes(h).substr(4));
            pos+=8;
            if (pos+n>end) return;
            if (!_strnicmp(h.data(),"id3 ",4)) id3(pos,pos+n);
            else if (tags && bigEndian) {
                if (h.starts_with("NAME")) text(tags->title,pos,n);
                else if (h.starts_with("AUTH")) text(tags->artist,pos,n);
                else if (h.starts_with("COMM") && n>=8) {
                    auto data=read(pos,8);
                    if (data.size()==8) tags->info.bits=be(Bytes(data).substr(6,2));
                }
            } else if (tags && h.starts_with("LIST")) waveInfo(pos,pos+n);
            else if (tags && h.starts_with("fmt ") && n>=16) {
                auto data=read(pos,16);
                if (data.size()==16) {
                    const Bytes fmt=data;
                    const auto codec=le(fmt.substr(0,2));
                    auto& a=tags->info;
                    a.channels=le(fmt.substr(2,2));
                    a.sampleRate=le(fmt.substr(4,4));
                    a.bits=le(fmt.substr(14,2));
                    if (codec==1 || codec==3 || codec==0xfffe) {
                        bytesPerSecond=le(fmt.substr(8,4));
                        if (bytesPerSecond<=UINT32_MAX/8) a.bitrate=bytesPerSecond*8;
                    }
                }
            } else if (tags && h.starts_with("data") && bytesPerSecond)
                tags->seconds=double(n)/bytesPerSecond;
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
            if (tags) {
                if (!type && !_wcsicmp(name.c_str(),L"WM/AlbumTitle")) text(tags->album,pos,size,1);
                if (!type && !_wcsicmp(name.c_str(),L"Author")) text(tags->artist,pos,size,1);
                if (!type && !_wcsicmp(name.c_str(),L"Title")) text(tags->title,pos,size,1);
            } else if (pictures) {
                if (type==1 && !_wcsicmp(name.c_str(),L"WM/Picture")) offer(Field::asfPicture,read(pos,size));
            } else if (!_wcsicmp(name.c_str(),L"WM/Lyrics") || !_wcsicmp(name.c_str(),L"WM/Lyrics_Synchronised")) {
                if (type==0 || type==1) offer(type?Field::asfSync:Field::utf16,read(pos,size));
            }
            pos+=size;
        }
    }
    void asf(Offset pos,Offset end,bool nested=false) {
        constexpr Bytes content("\x33\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c",16);
        constexpr Bytes description("\x40\xa4\xd0\xd2\x07\xe3\xd2\x11\x97\xf0\x00\xa0\xc9\x5e\xa8\x50",16);
        constexpr Bytes extension("\xb5\x03\xbf\x5f\x2e\xa9\xcf\x11\x8e\xe3\x00\xc0\x0c\x20\x53\x65",16);
        constexpr Bytes metadata("\xea\xcb\xf8\xc5\xaf\x5b\x77\x48\x84\x67\xaa\x8c\x44\xfa\x4c\xca",16);
        constexpr Bytes library("\x94\x1c\x23\x44\x98\x94\xd1\x49\xa1\x41\x1d\x13\x4e\x45\x70\x54",16);
        while (!done() && pos+24<=end) {
            auto object=read(pos,24);
            if (object.empty() || le(Bytes(object).substr(20,4))) return;
            const auto n=le(Bytes(object).substr(16,4));
            if (n<24 || n>end-pos) return;
            if (tags && object.starts_with(content) && n>=34) {
                const auto lengths=read(pos+24,4);
                if (lengths.size()==4) {
                    const auto title=le(Bytes(lengths).substr(0,2)),artist=le(Bytes(lengths).substr(2,2));
                    if (34+title+artist<=n) {
                        text(tags->title,pos+34,title,1);
                        text(tags->artist,pos+34+title,artist,1);
                    }
                }
            } else if (object.starts_with(description)) asfFields(pos+24,pos+n,true);
            else if (object.starts_with(metadata) || object.starts_with(library)) asfFields(pos+24,pos+n,false);
            else if (!nested && n>=46 && object.starts_with(extension)) asf(pos+46,pos+n,true);
            pos+=n;
        }
    }
};

Status scanFile(Reader& r) {
    auto stop=r.stop;
    const Offset end=r.in.size;
    if (!r.in || end<12) return {true};
    auto head=r.read(0,12);
    if (head.starts_with("ID3")) {
        r.id3(0,end);
        const Offset next=10ULL+be(Bytes(head).substr(6,4),7);
        if (!r.done() && next+4<=end && r.read(next,4)=="fLaC") r.flac(end,next+4);
        else if (r.tags && !r.done()) r.mp3(next,end);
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
    else if (r.tags && !head.empty() && static_cast<unsigned char>(head[0])==0xff) r.mp3(0,end);
    return {r.failed || r.reads<=0 || !r.budget, !r.done() && !head.starts_with("RIFF")};
}
}

Status scan(const std::filesystem::path& path,std::stop_token stop,Target target,const Visitor& visit) {
    if (stop.stop_requested()) return {true};
    const media_file::File file(path,stop);
    Reader r{file,stop,target==Target::artwork,visit};
    return scanFile(r);
}

void details(const media_file::File& file,std::stop_token stop,Details& result) {
    const Visitor unused;
    Reader r{file,stop,false,unused,&result};
    result.incomplete=scanFile(r).readFailed || stop.stop_requested();
}
}
