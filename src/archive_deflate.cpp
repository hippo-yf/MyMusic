#include "archive_source.h"
#include "../third_party/zlib/zlib.h"
#include <algorithm>

namespace archives {
uint32_t checksum32(const BYTE* data,size_t size,uint32_t previous) {
    // Initialize zlib's dynamic CRC tables once, before concurrent use.
    static const auto table=get_crc_table();
    (void)table;
    return crc32_z(previous,data,size);
}

namespace {
// A DEFLATE block boundary is resumable with the previous 32 KiB and any
// unconsumed bits in the preceding byte. Never serialize zlib's internal state.
class Inflater final : public Source {
    InputSource input;
    std::shared_ptr<Deflate> stream;
    const uint64_t length,spacing;
    std::stop_token stop;
    z_stream z{};
    std::array<BYTE,65536> buffer;
    Window scratch;
    uint64_t loaded{},position{},lastPoint{};
    uint32_t crc{};
    bool wrapped{},ended{};

    void restart(const Checkpoint& point) {
        wrapped=stream->gzip && !point.position;
        if (inflateReset2(&z,wrapped?31:-15)!=Z_OK) throw E_FAIL;
        z.avail_in=0;
        z.next_in=nullptr;
        position=lastPoint=point.position;
        loaded=point.packed;
        crc=point.crc;
        ended=false;
        if (!position) return;
        if (point.bits) {
            BYTE byte{};
            input->read(loaded-1,&byte,1);
            if (inflatePrime(&z,point.bits,byte>>(8-point.bits))!=Z_OK) throw E_FAIL;
        }
        if (inflateSetDictionary(&z,scratch.data(),static_cast<uInt>(scratch.size()))!=Z_OK) throw E_FAIL;
    }

    void advance(uint64_t target,BYTE* dest) {
        while (!ended && (position<target || target==length)) {
            if (stop.stop_requested()) throw E_ABORT;
            if (!z.avail_in && loaded<stream->packed) {
                const DWORD n=DWORD(std::min<uint64_t>(buffer.size(),stream->packed-loaded));
                input->read(loaded,buffer.data(),n);
                loaded+=n;
                z.next_in=buffer.data();
                z.avail_in=n;
            }
            // At the declared end, allow only a trailer and no more output.
            const auto capacity=uInt(std::min<uint64_t>(scratch.size(),target-position));
            auto* output=dest && capacity?dest:scratch.data();
            z.next_out=output;
            z.avail_out=capacity?capacity:1;
            const auto available=z.avail_in;
            const auto result=inflate(&z,Z_BLOCK);
            if (result!=Z_OK && result!=Z_STREAM_END) throw E_FAIL;
            const auto count=static_cast<uInt>(z.next_out-output);
            if (count>capacity) throw E_FAIL;
            if (wrapped) crc=z.adler;
            else crc=crc32(crc,output,count);
            position+=count;
            if (dest) dest+=count;
            const auto consumed=loaded-z.avail_in;
            if (result==Z_STREAM_END) {
                // After a raw restart zlib does not consume the gzip trailer.
                const auto trailer=stream->gzip && !wrapped?8u:0u;
                if (position!=length || consumed+trailer!=stream->packed || crc!=stream->crc) throw E_FAIL;
                ended=true;
            } else if ((z.data_type&192)==128 && position-lastPoint>=spacing && position<length) {
                uInt bytes{};
                if (inflateGetDictionary(&z,scratch.data(),&bytes)!=Z_OK || bytes!=scratch.size()) throw E_FAIL;
                remember(stream,{consumed,position,crc,unsigned(z.data_type&7)},scratch);
                lastPoint=position;
            } else if (!count && available==z.avail_in && !(z.data_type&128)) throw E_FAIL;
        }
        if (position!=target) throw E_FAIL;
    }
public:
    Inflater(InputSource source,const Member& member,std::stop_token token)
        :input(std::move(source)),stream(member.deflate),length(member.bytes),
         spacing(std::max<uint64_t>(1u<<20,length/256)),stop(token),wrapped(stream->gzip) {
        checksum32(nullptr,0);
        if (inflateInit2(&z,wrapped?31:-15)!=Z_OK) throw E_OUTOFMEMORY;
    }
    ~Inflater() {inflateEnd(&z);}
    void read(uint64_t offset,void* data,DWORD size) override {
        if (offset>length || size>length-offset) throw E_INVALIDARG;
        if (offset!=position) {
            if (offset<position || offset-position>=spacing) {
                const auto point=nearest(*stream,offset,scratch);
                if (offset<position || point.position>position) restart(point);
            }
            advance(offset,nullptr);
        }
        advance(offset+size,static_cast<BYTE*>(data));
    }
};
}

InputSource inflateSource(InputSource source,const Member& member,std::stop_token stop) {
    return std::make_unique<Inflater>(std::move(source),member,stop);
}
}
