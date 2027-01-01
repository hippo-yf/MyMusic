#include "ape_reader.h"
#include "cover_cache.h"
#include <All.h>
#include <MACLib.h>
#include <IAPETag.h>
#include <winrt/base.h>
#include <mferror.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace ape {
namespace {
using File=std::unique_ptr<APE::IAPEDecompress>;
using Info=APE::IAPEInfo;
File open(const std::filesystem::path& path) {
    int error{};
    File file(CreateIAPEDecompress(path.c_str(),&error,true,false,false));
    if (!file || error) winrt::throw_hresult(MF_E_INVALID_FILE_FORMAT);
    return file;
}
std::wstring text(APE::IAPETag* tag,const wchar_t* name) {
    const auto field=tag?tag->GetTagField(name):nullptr;
    if (!field || field->GetFieldValueSize()<=0 || field->GetFieldValueSize()>1024*1024) return {};
    int n=field->GetFieldValueSize()+1;
    std::wstring value(n,0);
    if (tag->GetFieldString(name,value.data(),&n)!=APE_ERROR_SUCCESS) return {};
    value.resize(wcsnlen(value.data(),value.size()));
    return value;
}
}

bool isFile(const std::filesystem::path& path) {return !_wcsicmp(path.extension().c_str(),L".ape");}

Metadata metadata(const std::filesystem::path& path) try {
    auto file=open(path);
    auto tag=file->GetTag();
    Metadata result;
    result.title=text(tag,L"Title");
    result.artist=text(tag,L"Artist");
    result.album=text(tag,L"Album");
    result.rate=unsigned(file->GetInfo(Info::APE_INFO_SAMPLE_RATE));
    result.bits=unsigned(file->GetInfo(Info::APE_INFO_BITS_PER_SAMPLE));
    result.channels=unsigned(file->GetInfo(Info::APE_INFO_CHANNELS));
    result.bitrate=unsigned(file->GetInfo(Info::APE_INFO_AVERAGE_BITRATE))*1000;
    if (result.rate) result.seconds=double(file->GetInfo(Info::APE_DECOMPRESS_TOTAL_BLOCKS))/result.rate;
    return result;
} catch (...) {return {};}

std::wstring cueSheet(const std::filesystem::path& path) try {
    auto file=open(path);
    return text(file->GetTag(),L"CUESHEET");
} catch (...) {return {};}

std::vector<unsigned char> picture(const std::filesystem::path& path,std::stop_token stop) {
    auto file=open(path);
    auto tag=file->GetTag();
    if (!tag) return {};
    for (const auto name:{L"Cover Art (Front)",L"Cover Art (Other)",L"Cover Art (Back)",L"Cover Art"}) {
        auto field=tag->GetTagField(name);
        if (!field || field->GetFieldValueSize()<=0) continue;
        std::string_view b(field->GetFieldValue(),field->GetFieldValueSize());
        const auto nameEnd=b.find('\0');
        if (nameEnd==b.npos) continue;
        b.remove_prefix(nameEnd+1);
        if (stop.stop_requested()) break;
        if (b.size()>covers::maxImage) continue;
        auto jpeg=covers::thumbnail({reinterpret_cast<const unsigned char*>(b.data()),b.size()});
        if (!jpeg.empty()) return jpeg;
    }
    return {};
}

Decoder::Decoder(const std::filesystem::path& path):file_(open(path)) {
    rate_=unsigned(file_->GetInfo(Info::APE_INFO_SAMPLE_RATE));
    bits_=unsigned(file_->GetInfo(Info::APE_INFO_BITS_PER_SAMPLE));
    channels_=unsigned(file_->GetInfo(Info::APE_INFO_CHANNELS));
    total_=file_->GetInfo(Info::APE_DECOMPRESS_TOTAL_BLOCKS);
    floating_=(file_->GetInfo(Info::APE_INFO_FORMAT_FLAGS)&APE_FORMAT_FLAG_FLOATING_POINT)!=0;
    if (!channels_ || channels_>32 || !rate_ || rate_>1536000 || total_<=0 ||
        (bits_!=8 && bits_!=16 && bits_!=24 && bits_!=32) || (floating_ && bits_!=32) ||
        file_->GetInfo(Info::APE_INFO_BLOCK_ALIGN)!=channels_*(bits_/8))
        winrt::throw_hresult(MF_E_INVALID_FILE_FORMAT);
}
Decoder::~Decoder()=default;

void Decoder::seek(double seconds) {
    const auto target=std::clamp<int64_t>(std::llround(std::clamp(seconds,0.,duration())*rate_),0,total_);
    if (position_!=target && target<total_ && file_->Seek(target)!=APE_ERROR_SUCCESS)
        winrt::throw_hresult(MF_E_INVALIDREQUEST);
    position_=target;
}

size_t Decoder::read(std::span<float> out,std::stop_token stop) {
    const auto wanted=std::min<int64_t>(total_-position_,out.size()/channels_);
    if (!wanted || stop.stop_requested()) return 0;
    const unsigned width=bits_/8;
    buffer_.resize(size_t(wanted)*channels_*width);
    APE::int64 got{};
    if (file_->GetData(buffer_.data(),wanted,&got)!=APE_ERROR_SUCCESS || got<=0 || got>wanted)
        winrt::throw_hresult(MF_E_INVALID_FILE_FORMAT);
    position_+=got;
    const size_t samples=size_t(got)*channels_;
    // MACLib's playback defaults produce little-endian PCM, unsigned
    // 8-bit samples and unpacked IEEE float for floating-point masters.
    for (size_t i=0;i<samples;++i) {
        const auto p=buffer_.data()+i*width;
        if (width==1) out[i]=(int(p[0])-128)/128.f;
        else if (width==2) {int16_t x;std::memcpy(&x,p,2);out[i]=x/32768.f;}
        else if (width==3) out[i]=(int(p[0])+(int(p[1])<<8)+int(int8_t(p[2]))*65536)/8388608.f;
        else if (floating_) {
            float x;std::memcpy(&x,p,4);
            out[i]=std::isfinite(x)?x:0.f;
        } else {int32_t x;std::memcpy(&x,p,4);out[i]=float(x/2147483648.);}
    }
    return samples;
}
}
