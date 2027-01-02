#include "dsd_reader.h"
#include "id3.h"
#include "lyrics.h"
#include <mferror.h>
#include <algorithm>
#include <cstring>

namespace dsd {
bool isFile(const std::filesystem::path& path) {
    const auto ext=path.extension();
    return !_wcsicmp(ext.c_str(),L".dsf") || !_wcsicmp(ext.c_str(),L".dff");
}

namespace {
constexpr auto invalid=MF_E_INVALID_FILE_FORMAT;
constexpr auto unsupported=MF_E_UNSUPPORTED_FORMAT;
constexpr uint8_t silence=0x69;
constexpr auto reversed=[] {
    std::array<uint8_t,256> table{};
    for (unsigned i=0;i<table.size();++i)
        for (unsigned b=0;b<8;++b) table[i]|=((i>>b)&1)<<(7-b);
    return table;
}();

bool fetch(const media_file::File& file,uint64_t pos,void* dest,DWORD size) {
    DWORD got{};
    return pos<=file.size && size<=file.size-pos &&
        media_file::readAt(file,pos,dest,size,got) && got==size;
}
uint32_t le32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v,p,4);
    return v;
}
uint64_t le64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v,p,8);
    return v;
}
bool id(const uint8_t* p,const char (&name)[5]) {return std::memcmp(p,name,4)==0;}

HRESULT dsf(const media_file::File& file,const uint8_t* h,Info& info) {
    if (le64(h+4)!=28 || !id(h+28,"fmt ") || le64(h+32)!=52 || !id(h+80,"data")) return invalid;
    if (le32(h+40)!=1 || le32(h+44)!=0 || le32(h+48)!=2 || le32(h+52)!=2 ||
        le32(h+72)!=pageSize || (le32(h+60)!=1 && le32(h+60)!=8)) return unsupported;
    info.planar=true;
    info.lsb=le32(h+60)==1;
    info.rate=le32(h+56);
    info.samples=le64(h+64);
    info.offset=92;
    const auto size=le64(h+84);
    const auto blocks=info.samples/(8*pageSize)+(info.samples%(8*pageSize)!=0);
    if (!blocks || size<12 || size-12>file.size-info.offset || blocks>(size-12)/(2*pageSize)) return invalid;
    const auto tag=le64(h+20);
    if (tag>=80+size && tag<file.size) {
        info.tag=tag;
        info.tagEnd=file.size;
    }
    return S_OK;
}

// DSDIFF chunk sizes exclude the 12-byte header and the even-byte alignment pad.
HRESULT dff(const media_file::File& file,const uint8_t* h,Info& info,std::stop_token stop) {
    const auto size=_byteswap_uint64(le64(h+4));
    if (size<4 || size>file.size-12 || !id(h+12,"DSD ")) return invalid;
    unsigned budget=4096;
    bool stereo=false,raw=false;
    auto chunks=[&](auto&& self,uint64_t pos,uint64_t end,bool props)->HRESULT {
        while (pos<end) {
            if (stop.stop_requested()) return E_ABORT;
            uint8_t header[12],data[10];
            if (!budget-- || end-pos<12 || !fetch(file,pos,header,12)) return invalid;
            pos+=12;
            const auto n=_byteswap_uint64(le64(header+4));
            if (n>end-pos || (n&1)>end-pos-n) return invalid;
            if (!props && id(header,"PROP")) {
                if (n<4 || !fetch(file,pos,data,4)) return invalid;
                if (id(data,"SND ")) {
                    const auto hr=self(self,pos+4,pos+n,true);
                    if (FAILED(hr)) return hr;
                }
            } else if (props && id(header,"FS  ")) {
                if (n!=4 || !fetch(file,pos,data,4)) return invalid;
                info.rate=_byteswap_ulong(le32(data));
            } else if (props && id(header,"CHNL")) {
                if (n<2 || !fetch(file,pos,data,2)) return invalid;
                if (data[0] || data[1]!=2) return unsupported;
                if (n<10 || !fetch(file,pos,data,10)) return invalid;
                info.swap=id(data+2,"SRGT") || id(data+2,"MRGT");
                stereo=true;
            } else if (props && id(header,"CMPR")) {
                if (n<4 || !fetch(file,pos,data,4)) return invalid;
                if (id(data,"DST ")) return MF_E_TOPO_CODEC_NOT_FOUND;
                if (!id(data,"DSD ")) return unsupported;
                raw=true;
            } else if (!props && id(header,"DSD ")) {
                if (info.offset || !n || (n&1) || n>UINT64_MAX/4) return invalid;
                info.offset=pos;
                info.samples=n*4;
            } else if (!props && id(header,"DST ")) {
                return MF_E_TOPO_CODEC_NOT_FOUND;
            } else if (!props && id(header,"DIIN")) {
                info.master=pos;
                info.masterEnd=pos+n;
            } else if (id(header,"ID3 ")) {
                info.tag=pos;
                info.tagEnd=pos+n;
            }
            pos+=n+(n&1);
        }
        return S_OK;
    };
    const auto hr=chunks(chunks,16,12+size,false);
    if (FAILED(hr)) return hr;
    return stereo && raw && info.offset?S_OK:invalid;
}
}

HRESULT inspect(const media_file::File& file,Info& info,std::stop_token stop) {
    info={};
    if (stop.stop_requested()) return E_ABORT;
    uint8_t head[92];
    if (!fetch(file,0,head,sizeof(head))) return invalid;
    const auto hr=id(head,"DSD ")?dsf(file,head,info):
                  id(head,"FRM8")?dff(file,head,info,stop):invalid;
    if (FAILED(hr)) return hr;
    if (info.rate!=2822400 && info.rate!=5644800 && info.rate!=11289600) return unsupported;
    return S_OK;
}

id3::Text tags(const media_file::File& file,const Info& info,std::stop_token stop) {
    auto result=id3::text(file,info.tag,info.tagEnd,stop);
    // Native DSDIFF edited master information can coexist with an ID3 chunk.
    // Read it only for missing fields, and never fail playback on a bad tag.
    uint64_t pos=info.master;
    for (int i=0;i<4096 && pos+12<=info.masterEnd && !stop.stop_requested();++i) {
        if (!result.title.empty() && !result.artist.empty()) break;
        uint8_t head[12];
        if (!fetch(file,pos,head,12)) break;
        pos+=12;
        const auto n=_byteswap_uint64(le64(head+4));
        if (n>info.masterEnd-pos) break;
        auto* field=id(head,"DITI")?&result.title:id(head,"DIAR")?&result.artist:nullptr;
        if (field && field->empty() && n>=4 && fetch(file,pos,head,4)) {
            const auto length=_byteswap_ulong(le32(head));
            if (length && length<=n-4 && length<=65536) {
                std::string data(length,'\0');
                if (fetch(file,pos+4,data.data(),length)) *field=lyrics::detail::decode(data,0);
            }
        }
        pos+=n+(n&1);
    }
    return result;
}

Source::Source(const std::filesystem::path& path,std::stop_token stop,const media_file::Remote& remote):file_(path,stop,remote) {
    if (!file_) winrt::throw_last_error();
    winrt::check_hresult(inspect(file_,info_,stop));
}

void Source::read(int64_t firstByte,std::span<uint8_t> left,std::span<uint8_t> right) {
    if (left.size()!=right.size()) winrt::throw_hresult(E_INVALIDARG);
    const auto bytes=info_.samples/8+(info_.samples%8!=0);
    size_t out=firstByte<0?std::min(left.size(),size_t(0)-size_t(firstByte)):0;
    std::fill_n(left.data(),out,silence);
    std::fill_n(right.data(),out,silence);
    uint64_t pos=uint64_t(std::max<int64_t>(firstByte,0));
    while (out<left.size() && pos<bytes) {
        const uint64_t block=pos/pageSize;
        auto& page=pages_[block%2];
        if (page.index!=block) {
            const DWORD n=info_.planar?pageSize:DWORD(std::min<uint64_t>(bytes-block*pageSize,pageSize));
            if (!fetch(file_,info_.offset+block*(2*pageSize),page.data.data(),2*n))
                winrt::throw_hresult(invalid);
            page.index=block;
        }
        const auto local=size_t(pos%pageSize);
        const auto n=std::min({left.size()-out,pageSize-local,size_t(bytes-pos)});
        const auto* in=page.data.data();
        auto* l=left.data()+out;
        auto* r=right.data()+out;
        if (info_.planar) {
            in+=local;
            if (info_.lsb) {
                for (size_t i=0;i<n;++i) {
                    l[i]=reversed[in[i]];
                    r[i]=reversed[in[i+pageSize]];
                }
            } else {
                std::memcpy(l,in,n);
                std::memcpy(r,in+pageSize,n);
            }
        } else {
            if (info_.swap) std::swap(l,r);
            in+=2*local;
            for (size_t i=0;i<n;++i) {
                l[i]=in[2*i];
                r[i]=in[2*i+1];
            }
        }
        out+=n;
        pos+=n;
        if (pos==bytes && info_.samples%8) {
            const auto mask=uint8_t(0xffu>>(info_.samples%8));
            for (auto* ch:{l,r}) ch[n-1]=(ch[n-1]&~mask)|(silence&mask);
        }
    }
    std::fill(left.begin()+out,left.end(),silence);
    std::fill(right.begin()+out,right.end(),silence);
}
}
