#include "pcm_reader.h"
#include "seek_index.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;
using winrt::check_hresult;
namespace {
constexpr DWORD audio=static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

bool requestFormat(IMFSourceReader* reader,bool floating) {
    ComPtr<IMFMediaType> type;
    if (FAILED(MFCreateMediaType(&type)) ||
        FAILED(type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio)) ||
        FAILED(type->SetGUID(MF_MT_SUBTYPE,floating?MFAudioFormat_Float:MFAudioFormat_PCM))) return false;
    if (!floating && FAILED(type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16))) return false;
    if (FAILED(reader->SetCurrentMediaType(audio,nullptr,type.Get()))) return false;
    ComPtr<IMFMediaType> actual;
    UINT32 bits{};
    GUID subtype{};
    return SUCCEEDED(reader->GetCurrentMediaType(audio,&actual)) &&
           SUCCEEDED(actual->GetGUID(MF_MT_SUBTYPE,&subtype)) &&
           subtype==(floating?MFAudioFormat_Float:MFAudioFormat_PCM) &&
           SUCCEEDED(actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,&bits)) && bits==(floating?32u:16u);
}

void configure(IMFSourceReader* reader,bool& floating,unsigned& rate,unsigned& channels) {
    check_hresult(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS),FALSE));
    check_hresult(reader->SetStreamSelection(audio,TRUE));
    floating=requestFormat(reader,true);
    if (!floating && !requestFormat(reader,false)) winrt::throw_hresult(MF_E_INVALIDMEDIATYPE);

    ComPtr<IMFMediaType> actual;
    check_hresult(reader->GetCurrentMediaType(audio,&actual));
    check_hresult(actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS,&channels));
    check_hresult(actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,&rate));
    if (!channels || channels>32 || !rate) winrt::throw_hresult(MF_E_INVALIDMEDIATYPE);
}
}

struct PcmReader::Decoder {
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;
    DWORD index{},buffers{},offset{};
    bool floating{},end{},sliced{};
    std::shared_ptr<const SeekIndex> seekIndex;
    std::filesystem::path path;
    LONGLONG skipTo{};
    uint64_t discard{};

    Decoder() {check_hresult(MFStartup(MF_VERSION,MFSTARTUP_LITE));}
    ~Decoder() {
        buffer.Reset();
        sample.Reset();
        reader.Reset();
        MFShutdown();
    }
};

PcmReader::PcmReader(const std::filesystem::path& path,std::stop_token stop):decoder_(std::make_unique<Decoder>()) {
    auto& d=*decoder_;
    auto& reader=d.reader;
    check_hresult(MFCreateSourceReaderFromURL(path.c_str(),nullptr,&reader));
    configure(reader.Get(),d.floating,rate_,channels_);
    d.seekIndex=SeekIndex::open(path,stop);
    if (d.seekIndex && d.seekIndex->supports(rate_)) {
        duration_=d.seekIndex->duration();
        d.path=path;
        return;
    }
    d.seekIndex.reset();
    PROPVARIANT duration{};
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
            MF_PD_DURATION,&duration)) && duration.vt==VT_UI8)
        duration_=static_cast<double>(duration.uhVal.QuadPart)/10000000.;
    PropVariantClear(&duration);
}

PcmReader::~PcmReader()=default;

void PcmReader::seek(double seconds) {
    if (!std::isfinite(seconds)) winrt::throw_hresult(E_INVALIDARG);
    auto& d=*decoder_;
    d.sample.Reset();
    d.buffer.Reset();
    d.offset=d.index=d.buffers=0;
    d.end=false;
    d.discard=0;
    d.skipTo=0;
    seconds=std::max(0.,seconds);
    if (d.seekIndex) {
        if (seconds>=duration_) {
            d.end=true;
            return;
        }
        const auto frame=static_cast<uint64_t>(std::llround(seconds*rate_));
        try {
            ComPtr<IMFSourceReader> fromFrame;
            auto skip=d.seekIndex->openAt(frame,rate_,&fromFrame);
            unsigned rate{},channels{};
            bool floating{};
            configure(fromFrame.Get(),floating,rate,channels);
            if (rate!=rate_ || channels!=channels_) winrt::throw_hresult(MF_E_INVALIDMEDIATYPE);
            d.reader=std::move(fromFrame);
            d.sliced=true;
            d.floating=floating;
            d.discard=skip*channels_;
            return;
        } catch (const winrt::hresult_error&) {
            // If this Windows source cannot open a range, seek on the full
            // file, never relative to a previously opened range.
            if (d.sliced) {
                ComPtr<IMFSourceReader> full;
                check_hresult(MFCreateSourceReaderFromURL(d.path.c_str(),nullptr,&full));
                unsigned rate{},channels{};
                configure(full.Get(),d.floating,rate,channels);
                if (rate!=rate_ || channels!=channels_) winrt::throw_hresult(MF_E_INVALIDMEDIATYPE);
                d.reader=std::move(full);
                d.sliced=false;
            }
        }
    }
    PROPVARIANT target{};
    target.vt=VT_I8;
    d.skipTo=target.hVal.QuadPart=std::llround(seconds*10000000.);
    check_hresult(d.reader->SetCurrentPosition(GUID_NULL,target));
}

bool PcmReader::atEnd() const {
    auto& d=*decoder_;
    return d.end && !d.buffer && d.index==d.buffers;
}

size_t PcmReader::read(std::span<float> out,std::stop_token stop) {
    auto& d=*decoder_;
    const unsigned width=d.floating?4:2;
    const auto capacity=std::min(out.size(),blockBytes/sizeof(float));
    const auto limit=capacity-capacity%channels_;
    size_t written=0;
    while (written<limit && !stop.stop_requested()) {
        if (!d.buffer && d.index==d.buffers) {
            if (d.end) break;
            d.sample.Reset();
            DWORD flags{};
            LONGLONG pts{};
            check_hresult(d.reader->ReadSample(audio,0,nullptr,&flags,&pts,&d.sample));
            if (flags & (MF_SOURCE_READERF_ERROR|MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED))
                winrt::throw_hresult(MF_E_INVALIDMEDIATYPE);
            d.end=(flags&MF_SOURCE_READERF_ENDOFSTREAM)!=0;
            if (!d.sample) continue;
            if (d.skipTo>0) {
                // A compressed source may begin at a key point before the requested time.
                if (pts<d.skipTo) d.discard=static_cast<uint64_t>(
                    std::llround(static_cast<double>(d.skipTo-pts)*rate_/10000000.))*channels_;
                d.skipTo=0;
            }
            d.index=0;
            check_hresult(d.sample->GetBufferCount(&d.buffers));
            if (!d.buffers) continue;
        }
        // Process each native buffer in place. Never concatenate media buffers
        // or retain an entire decoded file, even for long recordings.
        if (!d.buffer) {
            check_hresult(d.sample->GetBufferByIndex(d.index++,&d.buffer));
            d.offset=0;
        }
        BYTE* data{};
        DWORD bytes{};
        check_hresult(d.buffer->Lock(&data,nullptr,&bytes));
        const DWORD samples=bytes/width;
        DWORD skip=static_cast<DWORD>(std::min<uint64_t>(samples-d.offset,d.discard));
        d.offset+=skip;
        d.discard-=skip;
        auto count=std::min<size_t>(limit-written,samples-d.offset);
        if (count) {
            if (d.floating) std::memcpy(out.data()+written,data+d.offset*width,count*width);
            else {
                auto src=reinterpret_cast<const int16_t*>(data)+d.offset;
                for (size_t i=0;i<count;++i) out[written+i]=src[i]/32768.f;
            }
            d.offset+=static_cast<DWORD>(count);
            written+=count;
        }
        check_hresult(d.buffer->Unlock());
        if (d.offset==samples) {
            d.buffer.Reset();
            if (d.index==d.buffers) d.sample.Reset();
        }
    }
    return written-written%channels_;
}
