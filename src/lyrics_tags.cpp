#include "lyrics.h"
#include "media_file.h"
#include <windows.h>
#include <shobjidl.h>
#include <propkey.h>
#include <winrt/base.h>
#include <algorithm>

// Read only headers and lyric fields. Skip image frames, audio chunks and
// MP4 mdat by offset, even when the metadata follows several GB of audio.
namespace lyrics::detail {
namespace {
using Bytes=std::string_view;
using Offset=uint64_t;
uint32_t be(Bytes b,int bits=8) {
    uint32_t n=0;
    for (unsigned char c:b) n=(n<<bits)+c;
    return n;
}
uint32_t le(Bytes b) {
    uint32_t n=0;
    for (auto i=b.size();i;--i) n=(n<<8)+static_cast<unsigned char>(b[i-1]);
    return n;
}
bool consume(Bytes& data,int enc,Bytes& field) {
    size_t unit=(enc==1 || enc==2)?2:1;
    for (size_t i=0;i+unit<=data.size();i+=unit) {
        if (data[i] || (unit==2 && data[i+1])) continue;
        field=data.substr(0,i);
        data.remove_prefix(i+unit);
        return true;
    }
    return false;
}

Sheet synchronizedText(Bytes b,int enc) {
    Sheet sheet;
    Bytes raw;
    while (!b.empty() && sheet.lines.size()<maxLines) {
        if (!consume(b,enc,raw) || b.size()<4) return {};
        auto text=decode(raw,enc);
        auto ms=be(b.substr(0,4));
        b.remove_prefix(4);
        if (text.empty()) continue;
        if (text.size()>maxLine) return {};
        sheet.lines.push_back({ms,std::move(text)});
    }
    // SYLT can contain whole lines, or syllables with explicit line breaks.
    auto& lines=sheet.lines;
    if (std::any_of(lines.begin(),lines.end(),[](const Line& l){return l.text.find_first_of(L"\r\n")!=std::wstring::npos;})) {
        std::vector<Line> grouped;
        bool newLine=true;
        for (auto& part:lines) {
            std::wstring_view rest=part.text;
            while (!rest.empty()) {
                auto at=rest.find_first_of(L"\r\n");
                auto token=rest.substr(0,at);
                if (!token.empty()) {
                    if (newLine) grouped.push_back({part.ms});
                    auto& line=grouped.back();
                    if (line.text.size()+token.size()>maxLine || grouped.size()>maxLines) return {};
                    line.text+=token;
                    if (!line.words.empty() && part.ms<line.words.back().ms) return {};
                    line.words.push_back({part.ms,line.text.size()});
                }
                newLine=at!=rest.npos;
                if (!newLine) break;
                rest.remove_prefix(at+1);
            }
        }
        lines=std::move(grouped);
    }
    normalize(sheet);
    return sheet;
}

Sheet id3Text(Bytes b,bool sync) {
    const size_t header=sync?6:4;
    if (b.size()<=header || unsigned(b[0])>3 || (sync && b[4]!=2)) return {};
    int enc=b[0];
    b.remove_prefix(header);
    Bytes descriptor;
    if (!consume(b,enc,descriptor)) return {};
    if (enc==1 && descriptor.starts_with("\xfe\xff")) enc=2;
    return sync?synchronizedText(b,enc):parse(decode(b,enc));
}

struct Reader {
    media_file::File in;
    std::stop_token stop;
    size_t budget=4*maxBytes;
    int reads=8192;
    Sheet result;
    bool wordTimed{};
    bool done() const {return wordTimed || reads<=0 || !budget || stop.stop_requested();}
    std::string read(Offset at,size_t size) {
        if (done() || !size || size>budget || size>maxBytes) return {};
        budget-=size;
        --reads;
        std::string s(size,'\0');
        DWORD got{};
        if (!media_file::readAt(in.handle.get(),at,s.data(),DWORD(size),got) || got!=size) return {};
        return s;
    }
    void offer(Sheet s) {
        if (s.lines.empty()) return;
        const bool words=s.hasWordTiming();
        if (result.lines.empty() || (s.timed && !result.timed) || (words && !wordTimed)) {
            result=std::move(s);
            wordTimed=words;
        }
    }
    void id3(Offset pos,Offset end) {
        if (end-pos<10) return;
        const auto hdr=read(pos,10);
        if (!hdr.starts_with("ID3")) return;
        int v=hdr[3];
        if (v<2 || v>4 || (v==2 && (hdr[5]&64))) return;
        pos+=10;
        end=std::min(end,pos+be(Bytes(hdr).substr(6),7));
        if (hdr[5]&64) {
            auto ext=read(pos,4);
            if (ext.empty()) return;
            pos+=v==4?be(ext,7):4ULL+be(ext);
        }
        const size_t header=v==2?6:10;
        while (!done() && pos+header<=end) {
            auto frame=read(pos,header);
            if (frame.empty() || !frame[0]) return;
            auto id=Bytes(frame).substr(0,v==2?3:4);
            auto n=v==2?be(Bytes(frame).substr(3)):be(Bytes(frame).substr(4,4),v==4?7:8);
            pos+=header;
            if (pos+n>end) return;
            const bool sync=id=="SYLT" || id=="SLT";
            if (sync || id=="USLT" || id=="ULT") {
                int flags=v==2?0:static_cast<unsigned char>(frame[9]);
                if (!(flags&(v==4?0x4c:0xe0))) {
                    auto data=read(pos,n);
                    if ((hdr[5]&128) || (v==4 && (flags&2))) {
                        size_t out=0;
                        for (size_t i=0;i<data.size();++i) {
                            data[out++]=data[i];
                            if (data[i]=='\xff' && i+1<data.size() && !data[i+1]) ++i;
                        }
                        data.resize(out);
                    }
                    auto prefix=v==4 && (flags&1)?4u:0u;
                    if (data.size()>prefix) offer(id3Text(Bytes(data).substr(prefix),sync));
                }
            }
            pos+=n;
        }
    }
    void comments(Offset pos,Offset end,auto fetch) {
        if (pos+8>end) return;
        pos+=4ULL+le(fetch(pos,4));
        if (pos+4>end) return;
        auto count=le(fetch(pos,4));
        pos+=4;
        while (count-- && pos+4<=end && !done()) {
            auto size=le(fetch(pos,4));
            pos+=4;
            if (pos+size>end) return;
            auto prefix=fetch(pos,std::min(size,32u));
            for (auto name:{"LYRICS=","UNSYNCEDLYRICS=","SYNCEDLYRICS=","UNSYNCED LYRICS="}) {
                auto n=std::char_traits<char>::length(name);
                if (prefix.size()>=n && !_strnicmp(prefix.data(),name,n))
                    offer(parse(decode(fetch(pos+n,size-n),3)));
            }
            pos+=size;
        }
    }
    void ogg(Offset end) {
        // The second packet is Vorbis comments or OpusTags. A packet may
        // span multiple pages, or end in the middle of a page.
        std::string packet;
        Offset pos=0;
        bool first=true;
        for (int pages=0;pages<128 && pos+27<=end && !done();++pages) {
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
                    if (packet.size()+span>maxBytes) return;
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
                if (packet.size()+span>maxBytes) return;
                packet+=read(pos,span);
            }
            pos+=span;
        }
    }
    void flac(Offset end) {
        Offset pos=4;
        while (!done() && pos+4<=end) {
            auto h=read(pos,4);
            if (h.empty()) break;
            pos+=4;
            auto next=pos+be(Bytes(h).substr(1));
            if (next>end) return;
            if ((h[0]&127)==4) comments(pos,next,[this](Offset at,size_t len){return read(at,len);});
            if (h[0]&128) return;
            pos=next;
        }
    }
    void mp4(Offset pos,Offset end,int depth=0,bool lyric=false) {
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
            if (type=="moov" || type=="udta" || type=="meta" || type=="ilst" || type=="\xa9lyr")
                mp4(pos+header+(type=="meta"?4:0),pos+n,depth+1,type=="\xa9lyr");
            else if (lyric && type=="data" && n>header+8) {
                auto format=be(read(pos+header,4));
                offer(parse(decode(read(pos+header+8,n-header-8),format==2?2:3)));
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
            if (h.starts_with("id3 ") || h.starts_with("ID3 ")) id3(pos,pos+n);
            pos+=Offset(n)+(n%2);
        }
    }
    void syncedBlob(Bytes blob) {
        if (blob.empty() || blob.size()>maxBytes) return;
        offer(id3Text(blob,true));
        if (!done() && blob.size()>4 && blob[0]==2) {
            // Timestamp format and content type, then a UTF-16 descriptor.
            blob.remove_prefix(2);
            Bytes descriptor;
            if (consume(blob,1,descriptor) && blob.size()>=4 && le(blob.substr(0,4))==blob.size()-4)
                offer(synchronizedText(blob.substr(4),1));
        }
    }
    void asf(Offset end) {
        // ASF Extended Content Description. Only touch the header objects.
        auto header=read(16,14);
        if (header.empty() || le(Bytes(header).substr(4,4))) return;
        end=std::min<Offset>(end,le(Bytes(header).substr(0,4)));
        Offset pos=30;
        while (!done() && pos+24<=end) {
            auto object=read(pos,24);
            if (object.empty() || le(Bytes(object).substr(20,4))) return;
            auto n=le(Bytes(object).substr(16,4));
            if (n<24 || pos+n>end) return;
            auto next=pos+n;
            if (n>=26 && object.starts_with(Bytes("\x40\xa4\xd0\xd2\x07\xe3\xd2\x11\x97\xf0\x00\xa0\xc9\x5e\xa8\x50",16))) {
                auto count=le(read(pos+24,2));
                pos+=26;
                while (count-- && !done() && pos+6<=next) {
                    auto len=le(read(pos,2));
                    pos+=2;
                    if (pos+len+4>next) return;
                    auto name=len<=64?decode(read(pos,len),1):std::wstring{};
                    pos+=len;
                    auto type=le(read(pos,2)),size=le(read(pos+2,2));
                    pos+=4;
                    if (pos+size>next) return;
                    if (!_wcsicmp(name.c_str(),L"WM/Lyrics") || !_wcsicmp(name.c_str(),L"WM/Lyrics_Synchronised")) {
                        if (type==0) offer(parse(decode(read(pos,size),1)));
                        if (type==1) syncedBlob(read(pos,size));
                    }
                    pos+=size;
                }
            }
            pos=next;
        }
    }
    void shell(const std::filesystem::path& path) {
        winrt::com_ptr<IShellItem2> item;
        if (FAILED(SHCreateItemFromParsingName(path.c_str(),nullptr,IID_PPV_ARGS(item.put())))) return;
        PROPVARIANT pv{};
        if (SUCCEEDED(item->GetProperty(PKEY_Music_SynchronizedLyrics,&pv))) {
            if (pv.vt==VT_BLOB && pv.blob.pBlobData)
                syncedBlob({reinterpret_cast<char*>(pv.blob.pBlobData),pv.blob.cbSize});
            else if (pv.vt==(VT_VECTOR|VT_UI1) && pv.caub.pElems)
                syncedBlob({reinterpret_cast<char*>(pv.caub.pElems),pv.caub.cElems});
            PropVariantClear(&pv);
        }
        if (!result.lines.empty() || done()) return;
        PWSTR text=nullptr;
        if (SUCCEEDED(item->GetString(PKEY_Music_Lyrics,&text)) && text) {
            offer(parse(text));
            CoTaskMemFree(text);
        }
    }
};
}

Sheet embedded(const std::filesystem::path& audio,std::stop_token stop) {
    Reader r{media_file::File(audio),stop};
    const Offset end=r.in.size;
    if (end<12) return {};
    auto head=r.read(0,12);
    if (head.starts_with("ID3")) r.id3(0,end);
    else if (head.starts_with("fLaC")) r.flac(end);
    else if (head.starts_with("OggS")) r.ogg(end);
    else if (head.starts_with("RIFF") && head.ends_with("WAVE")) r.chunks(end,false);
    else if (head.starts_with("FORM") && (head.ends_with("AIFF") || head.ends_with("AIFC"))) r.chunks(end,true);
    else if (head.starts_with("\x30\x26\xb2\x75\x8e\x66\xcf\x11")) r.asf(end);
    else if (head.size()==12 && Bytes(head).substr(4,4)=="ftyp") r.mp4(0,end);
    r.in.handle.close();
    if (!r.result.timed && !r.done() && !head.starts_with("RIFF")) r.shell(audio);
    return std::move(r.result);
}
}
