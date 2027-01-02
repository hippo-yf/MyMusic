#include "seek_index.h"
#include "media_file.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl.h>
#include <winrt/base.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <mutex>

using Microsoft::WRL::ComPtr;
using winrt::check_hresult;
namespace {
using Header=std::array<BYTE,42>;
constexpr size_t blockSize=64*1024;

using media_file::File;
using media_file::readAt;

// Refill only when the next header crosses a window boundary.
class Window {
    const File& file_;
    uint64_t size_,begin_{};
    DWORD used_{};
    std::unique_ptr<BYTE[]> data_=std::make_unique_for_overwrite<BYTE[]>(blockSize);
public:
    Window(const File& file,uint64_t size):file_(file),size_(size) {}
    const BYTE* get(uint64_t pos,unsigned count) {
        if (count>blockSize || pos>size_ || size_-pos<count) return nullptr;
        if (pos<begin_ || pos+count>begin_+used_) {
            begin_=pos;
            auto n=static_cast<DWORD>(std::min<uint64_t>(blockSize,size_-pos));
            if (!readAt(file_,pos,data_.get(),n,used_) || used_<count) return nullptr;
        }
        return data_.get()+(pos-begin_);
    }
};

uint32_t be(const BYTE* p,int count) {
    uint32_t value=0;
    while (count--) value=value<<8 | *p++;
    return value;
}

uint64_t skipId3(Window& bytes) {
    auto p=bytes.get(0,10);
    if (!p || std::memcmp(p,"ID3",3)) return 0;
    uint64_t length=0;
    for (int i=6;i<10;++i) length=length*128+(p[i]&127);
    return length+10+(p[3]==4 && (p[5]&16)?10:0);
}

// Expose a read-only view starting at a complete compressed frame. The FLAC
// decoder also needs a STREAMINFO block before the first frame in the view.
class FrameStream final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,IStream> {
    File file_;
    Header header_;
    uint64_t begin_,length_,prefix_,pos_{};
    std::mutex lock_;
public:
    FrameStream(File file,uint64_t size,uint64_t start,const Header& header)
        :file_(std::move(file)),header_(header),begin_(start),length_(size-start),
         prefix_(header[0]?header.size():0) {
        length_+=prefix_;
    }

    HRESULT STDMETHODCALLTYPE Read(void* dest,ULONG count,ULONG* done) override {
        std::lock_guard guard(lock_);
        ULONG copied=0;
        if (done) *done=0;
        if (!dest && count) return STG_E_INVALIDPOINTER;
        if (pos_<prefix_ && count) {
            copied=static_cast<ULONG>(std::min<uint64_t>(count,prefix_-pos_));
            memcpy(dest,header_.data()+pos_,copied);
            pos_+=copied;
        }
        if (copied<count && pos_<length_) {
            const auto offset=begin_+(pos_-prefix_);
            DWORD got=0;
            const auto bytes=static_cast<DWORD>(std::min<uint64_t>(count-copied,length_-pos_));
            if (!readAt(file_,offset,static_cast<BYTE*>(dest)+copied,bytes,got))
                return HRESULT_FROM_WIN32(GetLastError());
            pos_+=got;
            copied+=got;
        }
        if (done) *done=copied;
        return copied==count?S_OK:S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER delta,DWORD origin,ULARGE_INTEGER* position) override {
        std::lock_guard guard(lock_);
        if (origin>STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        auto base=origin==STREAM_SEEK_SET?0:origin==STREAM_SEEK_CUR?pos_:length_;
        auto next=base+static_cast<uint64_t>(delta.QuadPart);
        if (next>INT64_MAX) return STG_E_INVALIDFUNCTION;
        pos_=next;
        if (position) position->QuadPart=pos_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat,DWORD) override {
        if (!stat) return STG_E_INVALIDPOINTER;
        *stat={};
        stat->type=STGTY_STREAM;
        stat->cbSize.QuadPart=length_;
        stat->grfMode=STGM_READ;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*,ULONG,ULONG*) override {return STG_E_ACCESSDENIED;}
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override {return STG_E_ACCESSDENIED;}
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*,ULARGE_INTEGER,ULARGE_INTEGER*,ULARGE_INTEGER*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Revert() override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER,ULARGE_INTEGER,DWORD) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER,ULARGE_INTEGER,DWORD) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override {return E_NOTIMPL;}
};

ComPtr<IMFByteStream> mediaStream(const std::filesystem::path& path,File file,uint64_t offset,const Header& header) {
    if (!file) winrt::throw_last_error();
    const auto size=file.size;
    auto stream=Microsoft::WRL::Make<FrameStream>(std::move(file),size,offset,header);
    if (!stream) winrt::throw_hresult(E_OUTOFMEMORY);
    ComPtr<IMFByteStream> bytes;
    check_hresult(MFCreateMFByteStreamOnStream(stream.Get(),&bytes));
    ComPtr<IMFAttributes> attrs;
    check_hresult(bytes.As(&attrs));
    check_hresult(attrs->SetString(MF_BYTESTREAM_ORIGIN_NAME,path.c_str()));
    return bytes;
}

// A FLAC sync word alone may occur in compressed data. Validate its coded
// frame/sample number and all optional fields against the header CRC-8.
uint64_t flacSample(const BYTE* p,unsigned block) {
    if (p[0]!=0xff || (p[1]&0xfe)!=0xf8 || !(p[2]>>4) || (p[2]&15)==15 ||
        (p[3]>>4)>10 || (p[3]&1) || (p[3]&14)==6) return UINT64_MAX;
    const int length=std::countl_one(p[4]);
    if (length==1 || length>7) return UINT64_MAX;
    uint64_t number=p[4]&(0x7f>>length);
    int end=5;
    for (int i=1;i<length;++i) {
        if ((p[end]&0xc0)!=0x80) return UINT64_MAX;
        number=number<<6 | (p[end++]&63);
    }
    const auto sizeCode=p[2]>>4,rateCode=p[2]&15;
    if (sizeCode==6 || sizeCode==7) end+=sizeCode-5;
    if (rateCode>=12) end+=rateCode==12?1:2;
    unsigned crc=0;
    for (int i=0;i<end;++i) {
        crc^=p[i];
        for (int bit=0;bit<8;++bit) crc=((crc<<1)^(crc&128?7:0))&255;
    }
    if (crc!=p[end]) return UINT64_MAX;
    return (p[1]&1)?number:number*block;
}
}

void openMediaStream(const std::filesystem::path& path,std::stop_token stop,IMFByteStream** result,const media_file::Remote& remote) {
    *result=mediaStream(remote?std::filesystem::path(L"remote"+path.extension().native()):path,File(path,stop,remote),0,{}).Detach();
}

double oggSeekLimit(const std::filesystem::path& path,double duration,unsigned rate,std::stop_token stop,const media_file::Remote& remote) {
    // Web Media Extensions can timestamp the final page relative to the
    // requested position. Find its real start from two adjacent granules.
    // Each page fits in one 64 KiB window, regardless of track length.
    if (!rate || duration<=0) return 0;
    File file(path,stop,remote);
    Window bytes(file,file.size);
    struct Page {uint64_t granule; uint32_t serial,sequence;};
    uint64_t end=file.size;
    auto previous=[&](Page& page,bool last) {
        const auto size=static_cast<unsigned>(std::min<uint64_t>(end,blockSize));
        if (size<27) return false;
        const auto data=bytes.get(end-size,size);
        if (!data) return false;
        for (unsigned i=size-26;i--;) {
            const auto p=data+i;
            // Ignore the continuation bit. The last page must have EOS.
            if (*p!='O' || std::memcmp(p,"OggS",4) || p[4] || (p[5]&0xfe)!=(last?4:0)) continue;
            unsigned length=27+p[26];
            if (length>size-i) continue;
            for (unsigned j=0;j<p[26];++j) length+=p[27+j];
            if (length!=size-i) continue;
            // Little-endian fields, possibly unaligned.
            std::memcpy(&page.granule,p+6,8);
            std::memcpy(&page.serial,p+14,4);
            std::memcpy(&page.sequence,p+18,4);
            end-=length;
            return true;
        }
        return false;
    };
    Page last{},prior{};
    if (!previous(last,true) || !previous(prior,false) || last.serial!=prior.serial ||
        last.sequence!=prior.sequence+1 || last.granule<=prior.granule ||
        std::abs(static_cast<double>(last.granule)-duration*rate)>65536 ||
        last.granule-prior.granule>255ull*std::max(4096u,rate/8))
        return std::max(0.,duration-2.); // Unknown layout or inconsistent timestamps.
    const double tail=static_cast<double>(last.granule-prior.granule)/rate;
    return std::max(0.,duration-tail);
}

namespace {
std::mutex seekMutex;
std::shared_ptr<const SeekIndex> last;
}
std::filesystem::path SeekIndex::cachedPath() {
    std::lock_guard guard(seekMutex);
    return last?last->path_:std::filesystem::path{};
}
void SeekIndex::discard(const std::filesystem::path& path) {
    std::lock_guard guard(seekMutex);
    if (last && last->path_==path) last.reset();
}

std::shared_ptr<const SeekIndex> SeekIndex::open(const std::filesystem::path& path,std::stop_token stop,const media_file::Remote& remote) {
    const auto ext=path.extension();
    const bool adts=_wcsicmp(ext.c_str(),L".aac")==0;
    if ((remote && adts) || (!adts && _wcsicmp(ext.c_str(),L".flac")) || stop.stop_requested()) return {};
    File file(path,stop,remote);
    if (!file.size) return {};
    // Reuse the most recent ADTS scan for metadata, metering and playback.
    // No file handle or audio data survives in this cache.
    if (adts && file.modified) {
        std::lock_guard guard(seekMutex);
        if (last && last->path_==path && last->size_==file.size && last->modified_==file.modified) return last;
    }
    auto index=std::make_shared<SeekIndex>();
    index->path_=path;
    index->remote_=remote;
    index->size_=file.size;
    index->modified_=file.modified;
    if (adts) {
        if (!index->readAdts(file,stop)) return {};
        std::lock_guard guard(seekMutex);
        last=index;
    } else if (!index->readFlac(file,stop)) return {};
    return index;
}

bool SeekIndex::readAdts(const File& file,std::stop_token stop) {
    constexpr unsigned rates[]={96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
    Window bytes(file,size_);
    uint64_t pos=skipId3(bytes);
    // ADTS has variable packet sizes and no duration field. Count raw data
    // blocks without decoding them. Thin the index for very long recordings.
    constexpr size_t maxPoints=8192;
    uint64_t stride=16;
    for (uint64_t packet=0;pos<size_;++packet) {
        if (stop.stop_requested()) return false;
        auto p=bytes.get(pos,7);
        if (!p) return false;
        if (size_-pos==128 && !std::memcmp(p,"TAG",3)) break;
        if (p[0]!=0xff || (p[1]&0xf6)!=0xf0) return false;
        const unsigned code=(p[2]>>2)&15;
        if (code>=std::size(rates) || (rate_ && rate_!=rates[code])) return false;
        rate_=rates[code];
        const unsigned length=((p[3]&3)<<11) | (p[4]<<3) | (p[5]>>5);
        if (length<=(p[1]&1?7u:9u) || length>size_-pos) return false;
        if (packet%stride==0) {
            if (points_.size()==maxPoints) {
                for (size_t i=0;i<maxPoints/2;++i) points_[i]=points_[i*2];
                points_.resize(maxPoints/2);
                stride*=2;
            }
            points_.push_back({samples_,pos});
        }
        pos+=length;
        samples_+=1024*((p[6]&3)+1);
    }
    return samples_>0;
}

bool SeekIndex::readFlac(const File& file,std::stop_token stop) {
    Window bytes(file,size_);
    auto pos=skipId3(bytes);
    auto p=bytes.get(pos,42);
    if (!p || std::memcmp(p,"fLaC",4) || (p[4]&127)!=0 || be(p+5,3)!=34) return false;
    std::copy_n(p,header_.size(),header_.begin());
    rate_=be(p+18,3)>>4;
    samples_=uint64_t(p[21]&15)<<32 | be(p+22,4);
    if (!rate_ || !samples_ || !be(p+10,2)) return false;
    pos+=4;
    for (;;) {
        p=bytes.get(pos,4);
        if (!p || stop.stop_requested()) return false;
        pos+=4+be(p+1,3);
        if (p[0]&128) break;
    }
    audioStart_=pos;
    return pos<size_;
}

// Search compressed bytes, then use a verified frame number, never a byte
// ratio, as the origin of the PCM clock. No whole-track FLAC scan is needed.
SeekIndex::Point SeekIndex::findFlac(const File& file,uint64_t target) const {
    Window bytes(file,size_);
    Point lo{0,audioStart_};
    auto hi=size_;
    const unsigned block=be(header_.data()+10,2);
    while (hi>lo.offset+1 && target-lo.sample>rate_/4) {
        const auto mid=lo.offset+(hi-lo.offset)/2;
        auto pos=mid;
        for (;pos<hi;++pos) {
            // Even the largest FLAC frame length field is only 24 bits.
            if (pos-mid>0xffffff) winrt::throw_hresult(MF_E_INVALID_FILE_FORMAT);
            auto p=bytes.get(pos,16);
            if (!p) break;
            if (*p!=0xff) continue;
            auto sample=flacSample(p,block);
            if (sample<=lo.sample || sample>=samples_) continue;
            if (sample<=target) lo={sample,pos};
            break;
        }
        if (lo.offset<mid) hi=mid;
    }
    return lo;
}

uint64_t SeekIndex::openAt(uint64_t target,unsigned rate,IMFSourceReader** reader,std::stop_token stop) const {
    if (!reader || !supports(rate)) winrt::throw_hresult(E_INVALIDARG);
    File file(path_,stop,remote_);
    if (file.size!=size_ || file.modified!=modified_) winrt::throw_hresult(MF_E_INVALID_FILE_FORMAT);
    auto header=header_;
    auto scale=rate/rate_;
    auto sample=target/scale;
    Point start{};
    if (header[0]) {
        start=findFlac(file,sample-std::min<uint64_t>(sample,rate_/4));
        // Omit tags, obsolete seek tables and the original whole-file MD5.
        header[4]=0x80;
        auto left=samples_-start.sample;
        header[21]=static_cast<BYTE>((header[21]&0xf0) | (left>>32));
        for (unsigned i=0;i<4;++i) header[25-i]=static_cast<BYTE>(left>>(8*i));
        std::fill(header.begin()+26,header.end(),BYTE{});
    } else {
        // AAC overlaps adjacent transforms. Give the decoder an uninterrupted
        // run of packets before using the first audible frame.
        sample-=std::min<uint64_t>(sample,8192);
        auto next=std::upper_bound(points_.begin(),points_.end(),sample,
            [](uint64_t wanted,const Point& point){return wanted<point.sample;});
        start=*std::prev(next);
    }
    auto bytes=mediaStream(remote_?std::filesystem::path(L"remote.flac"):path_,std::move(file),start.offset,header);
    check_hresult(MFCreateSourceReaderFromByteStream(bytes.Get(),nullptr,reader));
    return target-start.sample*scale;
}
