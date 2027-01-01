#include "archive_source.h"
#include <algorithm>
#include <bit>
#include <cstring>

namespace archives {
namespace {
class Slice final : public Source {
    std::shared_ptr<Source> input;
    const uint64_t start,length;
public:
    Slice(std::shared_ptr<Source> source,uint64_t pos,uint64_t size):input(std::move(source)),start(pos),length(size) {}
    void read(uint64_t offset,void* data,DWORD size) override {
        if (offset>length || size>length-offset) throw E_FAIL;
        input->read(start+offset,data,size);
    }
};

// Small read-ahead for bit markers and frame headers. Zstandard payloads
// with a known size can be skipped without reading the entire frame.
class Headers {
    Source& input;
    std::array<BYTE,65536> buffer;
    uint64_t base{},count{};
    const uint64_t size,readAhead;
public:
    Headers(Source& file,uint64_t length,bool sequential)
        :input(file),size(length),readAhead(sequential?buffer.size():512) {}
    BYTE at(uint64_t pos) {
        if (pos-base>=count) {
            if (pos>=size) throw E_FAIL;
            base=pos-pos%readAhead;
            count=std::min(readAhead,size-base);
            input.read(base,buffer.data(),DWORD(count));
        }
        return buffer[size_t(pos-base)];
    }
    uint64_t little(uint64_t pos,unsigned bytes) {
        uint64_t value=0;
        for (unsigned i=0;i<bytes;++i) value|=uint64_t(at(pos+i))<<(8*i);
        return value;
    }
    uint32_t checksum(uint64_t bit) {
        uint64_t word=0;
        const unsigned shift=unsigned(bit%8);
        for (unsigned i=0;i<4u+(shift!=0);++i) word=(word<<8)|at(bit/8+i);
        return uint32_t(word>>((8-shift)%8));
    }
};

constexpr uint64_t blockMarker=0x314159265359, endMarker=0x177245385090;

// BZip2 blocks are bit-aligned. Expose one as a bounded virtual BZh stream
// with its own combined CRC. No decompressed block or temporary file is needed.
class BzipFrame final : public Source {
    std::shared_ptr<Source> input;
    Block block;
    std::array<BYTE,11> tail{};
public:
    BzipFrame(std::shared_ptr<Source> source,Block b):input(std::move(source)),block(b) {
        const auto bits=block.end-block.start;
        const unsigned rem=unsigned(bits%8);
        if (rem) {
            BYTE last[2]{};
            input->read(block.start/8+bits/8,last,1+DWORD(block.start%8+rem>8));
            tail[0]=BYTE(((last[0]<<8|last[1])>>(8-block.start%8)) & (0xff00>>rem));
        }
        for (unsigned i=0;i<10;++i) {
            const BYTE val=i<6?BYTE(endMarker>>(40-8*i)):BYTE(block.crc>>(72-8*i));
            tail[i]|=val>>rem;
            tail[i+1]=BYTE(val<<(8-rem));
        }
    }
    void read(uint64_t pos,void* data,DWORD size) override {
        const BYTE header[]={'B','Z','h',block.flags};
        auto* out=static_cast<BYTE*>(data);
        while (pos<4 && size) {*out++=header[pos++];--size;}
        if (!size) return;
        pos-=4;
        const auto whole=(block.end-block.start)/8;
        if (pos<whole) {
            const auto n=DWORD(std::min<uint64_t>(size,whole-pos));
            const auto base=block.start/8+pos;
            input->read(base,out,n);
            if (const auto shift=block.start%8) {
                BYTE extra{};
                input->read(base+n,&extra,1);
                for (DWORD i=0;i<n;++i) {
                    const auto next=i+1<n?out[i+1]:extra;
                    out[i]=BYTE((out[i]<<shift)|(next>>(8-shift)));
                }
            }
            pos+=n;
            size-=n;
            out+=n;
        }
        if (size) {
            if (pos-whole>tail.size() || size>tail.size()-(pos-whole)) throw E_FAIL;
            std::memcpy(out,tail.data()+(pos-whole),size);
        }
    }
};

uint64_t padded(uint64_t bytes) {return (bytes+3)&~3ull;}

// The XZ index gives unpadded lengths and unpacked lengths. Present just
// the requested block with its own small, valid index. The codec still checks
// the original compressed block, filters and integrity check.
class XzFrame final : public Source {
    std::shared_ptr<Source> input;
    uint64_t start,bytes;
    std::vector<BYTE> header{0xfd,0x37,0x7a,0x58,0x5a,0,0,0,0,0,0,0};
    std::vector<BYTE> tail;
public:
    XzFrame(std::shared_ptr<Source> source,const Block& b):input(std::move(source)),start(b.start),bytes(padded(b.end-b.start)) {
        const bool raw=b.format==Framing::lzma2;
        if (!raw) header[7]=b.flags;
        const auto crc=checksum32(header.data()+6,2);
        std::memcpy(header.data()+8,&crc,4);
        auto vli=[&](uint64_t n) {
            while (n>=128) {tail.push_back(BYTE(n|128));n>>=7;}
            tail.push_back(BYTE(n));
        };
        auto word=[&](uint32_t n) {for (int i=0;i<4;++i) tail.push_back(BYTE(n>>(8*i)));};
        auto unpadded=b.end-b.start;
        if (raw) {
            // A dictionary reset begins a self-contained raw LZMA2 stream.
            // Supply a single-filter XZ block around it, plus the end marker
            // and padding. Only the original compressed bytes come from disk.
            header.insert(header.end(),{2,0,0x21,1,b.flags,0,0,0,0,0,0,0});
            const auto blockCrc=checksum32(header.data()+12,8);
            std::memcpy(header.data()+20,&blockCrc,4);
            bytes=unpadded;
            tail.resize(size_t(padded(bytes+1)-bytes));
            unpadded+=12+1;
        }
        const auto index=tail.size();
        tail.insert(tail.end(),{0,1});
        vli(unpadded);
        vli(b.size);
        while ((tail.size()-index)%4) tail.push_back(0);
        const auto backward=uint32_t((tail.size()-index)/4);
        word(checksum32(tail.data()+index,tail.size()-index));
        const auto footer=tail.size();
        word(0);
        word(backward);
        tail.push_back(0);
        tail.push_back(header[7]);
        const auto check=checksum32(tail.data()+footer+4,6);
        std::memcpy(tail.data()+footer,&check,4);
        tail.push_back('Y');
        tail.push_back('Z');
    }
    uint64_t length() const {return header.size()+bytes+tail.size();}
    void read(uint64_t offset,void* data,DWORD size) override {
        if (offset>length() || size>length()-offset) throw E_FAIL;
        auto* dest=static_cast<BYTE*>(data);
        if (offset<header.size()) {
            const auto n=DWORD(std::min<uint64_t>(size,header.size()-offset));
            std::memcpy(dest,header.data()+offset,n);
            dest+=n;
            size-=n;
            offset+=n;
        }
        if (!size) return;
        offset-=header.size();
        if (offset<bytes) {
            const auto n=DWORD(std::min<uint64_t>(size,bytes-offset));
            input->read(start+offset,dest,n);
            dest+=n;
            size-=n;
            offset+=n;
        }
        if (size) std::memcpy(dest,tail.data()+(offset-bytes),size);
    }
};

struct Frame {InputSource source;uint64_t packed;};
Frame encoded(std::shared_ptr<Source> file,const Block& b) {
    if (b.format==Framing::xz || b.format==Framing::lzma2) {
        auto frame=std::make_unique<XzFrame>(std::move(file),b);
        const auto length=frame->length();
        return {std::move(frame),length};
    }
    const auto span=b.end-b.start;
    if (b.format==Framing::bzip) return {std::make_unique<BzipFrame>(std::move(file),b),14+(span+7)/8};
    return {std::make_unique<Slice>(std::move(file),b.start,span),span};
}

struct Scanner {
    std::shared_ptr<Source> file;
    const uint64_t packed,limit;
    std::stop_token stop;
    bool sequential;
    Headers header{*file,packed,sequential};
    std::shared_ptr<Blocks> map=std::make_shared<Blocks>();
    size_t frames{};

    void add(Block b,bool known) {
        if (++frames>200000 || stop.stop_requested()) throw E_FAIL;
        if (!known) {
            auto frame=encoded(file,b);
            b.size=measureBlock(std::move(frame.source),frame.packed,b.format==Framing::bzip,limit-map->bytes,stop);
        }
        if (b.size>limit-map->bytes) throw E_FAIL;
        if (!b.size) return;
        b.position=map->bytes;
        map->entries.push_back(b);
        map->bytes+=b.size;
    }
    void xz() {
        // Walk footers backwards (XZ also permits concatenation and padding).
        // Reading only the record tables avoids inflating the preceding blocks.
        std::vector<Block> reversed;
        uint64_t end=packed;
        while (end) {
            if (end<4 || end%4 || stop.stop_requested()) throw E_FAIL;
            if (header.little(end-4,4)==0) {end-=4;continue;}
            if (end<32 || header.little(end-2,2)!=0x5a59 || header.at(end-4)) throw E_FAIL;
            const auto flags=header.at(end-3);
            const auto indexSize=(header.little(end-8,4)+1)*4;
            if (flags>15 || indexSize<8 || indexSize>end-24 || indexSize>4u<<20) throw E_FAIL;
            const auto index=end-12-indexSize;
            std::vector<BYTE> table(size_t(indexSize-4));
            for (size_t i=0;i<table.size();++i) table[i]=header.at(index+i);
            if (table[0] || checksum32(table.data(),table.size())!=header.little(end-16,4)) throw E_FAIL;
            BYTE footer[6];
            for (unsigned i=0;i<6;++i) footer[i]=header.at(end-8+i);
            if (checksum32(footer,6)!=header.little(end-12,4)) throw E_FAIL;
            size_t p=1;
            auto vli=[&] {
                uint64_t value=0;
                for (unsigned shift=0;shift<63;shift+=7) {
                    if (p>=table.size()) throw E_FAIL;
                    const auto byte=table[p++];
                    if (shift && !byte) throw E_FAIL;
                    value|=uint64_t(byte&127)<<shift;
                    if (byte<128) return value;
                }
                throw E_FAIL;
            };
            const auto count=vli();
            if (count>200000-reversed.size()) throw E_FAIL;
            uint64_t total=0;
            const auto first=reversed.size();
            for (uint64_t i=0;i<count;++i) {
                const auto span=vli(),size=vli();
                if (span<5 || padded(span)>index-total) throw E_FAIL;
                reversed.push_back({total,total+span,0,size,0,flags,Framing::xz});
                total+=padded(span);
            }
            if (table.size()-p>3 || index-total<12) throw E_FAIL;
            while (p<table.size()) if (table[p++]) throw E_FAIL;
            end=index-total-12;
            if (header.little(end,7)!=0x005a587a37fdull || header.at(end+7)!=flags ||
                header.little(end+8,4)!=checksum32(footer+4,2)) throw E_FAIL;
            for (auto i=first;i<reversed.size();++i) {
                reversed[i].start+=end+12;
                reversed[i].end+=end+12;
            }
            std::reverse(reversed.begin()+first,reversed.end());
        }
        for (auto i=reversed.rbegin();i!=reversed.rend();++i) add(*i,true);
    }
    void zstd() {
        uint64_t pos=0;
        auto take=[&](unsigned n) {
            auto value=header.little(pos,n);
            pos+=n;
            return value;
        };
        while (pos<packed) {
            const auto start=pos;
            const auto magic=take(4);
            if ((magic&~15ull)==0x184d2a50) {
                const auto skip=take(4);
                pos+=skip;
                if (pos>packed || stop.stop_requested()) throw E_FAIL;
                continue;
            }
            if (magic!=0xfd2fb528) throw E_FAIL;
            const auto flags=take(1);
            if (flags&8) throw E_FAIL;
            const bool single=(flags&32)!=0;
            if (!single) ++pos;
            constexpr unsigned dict[]={0,1,2,4};
            pos+=dict[flags&3];
            const auto width=(flags>>6)?1u<<(flags>>6):unsigned(single);
            const auto bytes=take(width)+(width==2?256:0);
            for (;;) {
                const auto block=take(3);
                const auto type=(block>>1)&3;
                if (type==3 || (block>>3)>131072) throw E_FAIL;
                pos+=type==1?1:block>>3;
                if (block&1) break;
            }
            if (flags&4) pos+=4;
            if (pos>packed) throw E_FAIL;
            add({start,pos,0,bytes},width!=0);
        }
    }
    void bzip() {
        // The second byte of a marker has just 16 possibilities, even
        // allowing all eight alignments. Avoid bit-by-bit scans of audio.
        static constexpr auto candidates=[] {
            std::array<unsigned,256> mask{};
            for (unsigned s=0;s<8;++s)
                for (auto marker:{blockMarker,endMarker}) mask[BYTE(marker>>(32+s))]|=1u<<s;
            return mask;
        }();
        uint64_t pos=0;
        while (pos<packed) {
            if (header.little(pos,3)!=0x685a42) throw E_FAIL;
            const auto level=header.at(pos+3);
            if (level<'1' || level>'9') throw E_FAIL;
            pos+=4;
            uint64_t first=0;
            const auto streamStart=pos*8;
            uint32_t combined=0,previous=0;
            for (;;) {
                if (pos+10>packed) throw E_FAIL;
                auto mask=candidates[header.at(pos+1)];
                if (!mask) {++pos;continue;}
                uint64_t word=0;
                for (int i=0;i<7;++i) word=(word<<8)|header.at(pos+i);
                uint64_t marker=0,bit=0;
                for (;mask;mask&=mask-1) {
                    const auto s=std::countr_zero(mask);
                    marker=(word>>(8-s))&0xffffffffffffull;
                    if (marker==blockMarker || marker==endMarker) {bit=pos*8+s;break;}
                }
                if (!bit) {++pos;continue;}
                const auto crc=header.checksum(bit+48);
                if (first) {
                    add({first,bit,0,0,previous,level,Framing::bzip},false);
                    combined=std::rotl(combined,1)^previous;
                } else if (bit!=streamStart) throw E_FAIL;
                if (marker==endMarker) {
                    if (combined!=crc) throw E_FAIL;
                    pos=(bit+80+7)/8;
                    break;
                }
                first=bit;
                previous=crc;
                pos+=10;
            }
        }
    }
};

class BlockSource final : public Source {
    // Hold a single file version for this reader, even across a rename.
    std::shared_ptr<Source> file;
    std::shared_ptr<const Blocks> map;
    std::stop_token stop;
    const Block* active{};
    InputSource decoder;
public:
    BlockSource(const Path& path,const Member& member,std::stop_token token)
        :file(diskSource(path,token)),map(member.blocks),stop(token) {}
    void read(uint64_t offset,void* data,DWORD size) override {
        if (offset>map->bytes || size>map->bytes-offset) throw E_FAIL;
        auto* out=static_cast<BYTE*>(data);
        while (size) {
            if (stop.stop_requested()) throw E_ABORT;
            if (!active || offset-active->position>=active->size) {
                const auto& blocks=map->entries;
                auto it=std::upper_bound(blocks.begin(),blocks.end(),offset,
                    [](uint64_t pos,const Block& b){return pos<b.position;});
                if (it==blocks.begin()) throw E_FAIL;
                active=&*--it;
                decoder.reset();
                auto frame=encoded(file,*active);
                const auto format=active->format==Framing::lzma2?Framing::xz:active->format;
                decoder=decodeBlock(std::move(frame.source),frame.packed,format,active->size,stop);
            }
            const auto within=offset-active->position;
            const auto n=DWORD(std::min<uint64_t>(size,active->size-within));
            decoder->read(within,out,n);
            size-=n;
            offset+=n;
            out+=n;
        }
    }
};
}

InputSource slice(InputSource source,uint64_t offset,uint64_t size) {
    return std::make_unique<Slice>(std::move(source),offset,size);
}
std::shared_ptr<Blocks> indexBlocks(const Path& root,uint64_t packed,Framing format,uint64_t limit,std::stop_token stop) {
    if (packed>UINT64_MAX/8) return {};
    Scanner scanner{diskSource(root,stop),packed,limit,stop,format!=Framing::zstd};
    if (format==Framing::bzip) scanner.bzip();
    else if (format==Framing::xz) scanner.xz();
    else scanner.zstd();
    return scanner.map;
}
InputSource blockSource(const Path& root,const Member& member,std::stop_token stop) {
    auto stream=std::make_unique<BlockSource>(root,member,stop);
    if (member.solid) return slice(std::move(stream),member.blockOffset,member.bytes);
    return stream;
}

// Walk chunk headers, never search the payload for marker bytes. A state
// reset (0xa0/0xc0) alone cannot replace the preceding dictionary.
std::shared_ptr<Blocks> indexLzma2(Source& file,uint64_t start,uint64_t packed,uint64_t bytes,
                                   BYTE dictionary,size_t maxBlocks,std::stop_token stop) {
    if (!packed || packed>UINT64_MAX-start || !bytes || dictionary>28) return {};
    auto map=std::make_shared<Blocks>();
    const auto end=start+packed;
    uint64_t pos=start;
    bool needsProperties=true;
    for (size_t chunks=0;pos<end && chunks<2000000;++chunks) {
        if (stop.stop_requested()) throw E_ABORT;
        BYTE h[6]{};
        file.read(pos,h,DWORD(std::min<uint64_t>(sizeof(h),end-pos)));
        const auto control=h[0];
        if (!control) {
            if (end-pos!=1 || map->bytes!=bytes || map->entries.empty()) return {};
            map->entries.back().end=pos;
            return map;
        }
        if (control==1 || control>=0xe0) {
            if (map->entries.size()>=maxBlocks) return {};
            if (!map->entries.empty()) map->entries.back().end=pos;
            map->entries.push_back({pos,0,map->bytes,0,0,dictionary,Framing::lzma2});
            needsProperties=true;
        }
        if (map->entries.empty()) return {};
        uint64_t size=1u+(unsigned(h[1])<<8)+h[2];
        auto span=size+3;
        if (control>=0x80) {
            if (control>=0xc0) {
                // lc + lp <= 4, pb <= 4
                if (h[5]>=225 || h[5]%9+(h[5]/9)%5>4) return {};
                needsProperties=false;
            }
            if (needsProperties) return {};
            size+=uint64_t(control&31)<<16;
            span=5u+(control>=0xc0)+1u+(unsigned(h[3])<<8)+h[4];
        } else if (control>2) return {};
        if (span>=end-pos || size>bytes-map->bytes) return {};
        pos+=span;
        map->bytes+=size;
        map->entries.back().size+=size;
    }
    return {};
}
}
