#include "pcm_reader.h"
#include "archive.h"
#include "navidrome.h"
#include "ape_reader.h"
#include "dsd_decoder.h"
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

bool isOggAudio(const std::filesystem::path& path) {
    const auto ext=path.extension();
    return !_wcsicmp(ext.c_str(),L".ogg") || !_wcsicmp(ext.c_str(),L".oga") || !_wcsicmp(ext.c_str(),L".opus");
}

namespace {
constexpr LONGLONG second=10000000;
constexpr DWORD audio=static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

HRESULT openSource(const std::filesystem::path& path,IMFSourceReader** reader,std::stop_token stop,const media_file::Remote& remote) {
    if (!remote && !archives::inside(path)) return MFCreateSourceReaderFromURL(path.c_str(),nullptr,reader);
    ComPtr<IMFByteStream> bytes;
    openMediaStream(path,stop,&bytes,remote);
    return MFCreateSourceReaderFromByteStream(bytes.Get(),nullptr,reader);
}

// The URL reader does not enable packaged byte-stream handlers by default.
// Opt in only for Ogg audio that the normal reader could not open.
ComPtr<IMFSourceReader> openOgg(const std::filesystem::path& path,std::stop_token stop,const media_file::Remote& remote) {
    ComPtr<IMFSourceResolver> resolver;
    check_hresult(MFCreateSourceResolver(&resolver));
    MF_OBJECT_TYPE kind=MF_OBJECT_INVALID;
    ComPtr<IUnknown> object;
    constexpr auto flags=MF_RESOLUTION_MEDIASOURCE|MF_RESOLUTION_ENABLE_STORE_PLUGINS;
    if (remote || archives::inside(path)) {
        ComPtr<IMFByteStream> bytes;
        openMediaStream(path,stop,&bytes,remote);
        ComPtr<IMFAttributes> attrs;
        check_hresult(bytes.As(&attrs));
        check_hresult(attrs->SetString(MF_BYTESTREAM_CONTENT_TYPE,L"audio/ogg"));
        check_hresult(resolver->CreateObjectFromByteStream(bytes.Get(),remote?L"remote.ogg":path.c_str(),flags,nullptr,&kind,&object));
    } else check_hresult(resolver->CreateObjectFromURL(path.c_str(),flags,nullptr,&kind,&object));
    if (kind!=MF_OBJECT_MEDIASOURCE || !object) winrt::throw_hresult(MF_E_UNSUPPORTED_BYTESTREAM_TYPE);
    ComPtr<IMFMediaSource> source;
    check_hresult(object.As(&source));
    ComPtr<IMFSourceReader> reader;
    const auto hr=MFCreateSourceReaderFromMediaSource(source.Get(),nullptr,&reader);
    if (FAILED(hr)) {
        source->Shutdown(); // A successfully created reader owns shutdown.
        winrt::throw_hresult(hr);
    }
    return reader;
}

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
    bool floating{},end{},sliced{},ogg{};
    std::shared_ptr<const SeekIndex> seekIndex;
    std::filesystem::path path;
    std::stop_token stop;
    media_file::Remote remote;
    LONGLONG skipTo{};
    uint64_t discard{};
    LONGLONG oggOrigin{};
    double oggLimit=-1;
    uint64_t remaining=UINT64_MAX; // Interleaved samples left before Opus end padding.

    LONGLONG nextSample() {
        sample.Reset();
        DWORD flags{};
        LONGLONG pts{};
        check_hresult(reader->ReadSample(audio,0,nullptr,&flags,&pts,&sample));
        if (flags & (MF_SOURCE_READERF_ERROR|MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED))
            winrt::throw_hresult(MF_E_INVALIDMEDIATYPE);
        end=(flags&MF_SOURCE_READERF_ENDOFSTREAM)!=0;
        index=buffers=0;
        if (sample) check_hresult(sample->GetBufferCount(&buffers));
        return pts;
    }

    void replaceReader(ComPtr<IMFSourceReader> next,unsigned rate,unsigned channels) {
        unsigned newRate{},newChannels{};
        bool newFloating{};
        configure(next.Get(),newFloating,newRate,newChannels);
        if (newRate!=rate || newChannels!=channels) winrt::throw_hresult(MF_E_INVALIDMEDIATYPE);
        reader=std::move(next);
        floating=newFloating;
    }

    Decoder() {check_hresult(MFStartup(MF_VERSION,MFSTARTUP_LITE));}
    ~Decoder() {
        buffer.Reset();
        sample.Reset();
        reader.Reset();
        MFShutdown();
    }
};

PcmReader::PcmReader(const std::filesystem::path& path,std::stop_token stop,const media_file::Remote& remote) {
    if (navidrome::remote(path) && !remote) winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_NOT_CONNECTED));
    if (ape::isFile(path)) {
        ape_=std::make_unique<ape::Decoder>(path,stop,remote);
        rate_=ape_->rate();
        channels_=ape_->channels();
        duration_=ape_->duration();
        return;
    }
    if (dsd::isFile(path)) {
        dsd_=std::make_unique<dsd::Decoder>(path,stop,remote);
        duration_=dsd_->duration();
        rate_=dsd::pcmRate;
        channels_=2;
        return;
    }
    decoder_=std::make_unique<Decoder>();
    auto& d=*decoder_;
    d.stop=stop;
    d.remote=remote;
    auto& reader=d.reader;
    const auto hr=openSource(path,&reader,stop,remote);
    if (hr==MF_E_UNSUPPORTED_BYTESTREAM_TYPE && isOggAudio(path)) {
        reader=openOgg(path,stop,remote);
        d.ogg=true;
        d.path=path;
    } else check_hresult(hr);
    configure(reader.Get(),d.floating,rate_,channels_);
    d.seekIndex=SeekIndex::open(path,stop,remote);
    if (d.seekIndex && d.seekIndex->supports(rate_)) {
        duration_=d.seekIndex->duration();
        d.path=path;
        return;
    }
    d.seekIndex.reset();
    PROPVARIANT duration{};
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
            MF_PD_DURATION,&duration)) && duration.vt==VT_UI8)
        duration_=static_cast<double>(duration.uhVal.QuadPart)/second;
    PropVariantClear(&duration);
    if (d.ogg) {
        // The extension has already trimmed Opus pre-skip from the PCM,
        // but includes it in the duration and timestamps the first packet
        // before zero. Keep that packet and use its actual offset on seeks.
        while (!d.buffers && !d.end && !stop.stop_requested()) d.oggOrigin=d.nextSample();
        // Very short Vorbis streams can instead begin after timestamp zero.
        const double origin=static_cast<double>(d.oggOrigin)/second;
        // Only accept offsets within an Opus pre-skip or a Vorbis block.
        if (origin>=-65535./48000 && origin*rate_<=4096 && duration_>std::abs(origin)) {
            duration_-=std::abs(origin);
            if (origin<0) d.remaining=static_cast<uint64_t>(std::llround(duration_*rate_))*channels_;
        } else d.oggOrigin=0;
    }
}

PcmReader::~PcmReader()=default;

void PcmReader::seek(double seconds) {
    if (!std::isfinite(seconds)) winrt::throw_hresult(E_INVALIDARG);
    if (dsd_) return dsd_->seek(seconds);
    if (ape_) return ape_->seek(seconds);
    auto& d=*decoder_;
    d.sample.Reset();
    d.buffer.Reset();
    d.offset=d.index=d.buffers=0;
    d.end=false;
    d.discard=0;
    d.skipTo=0;
    seconds=std::max(0.,seconds);
    if ((d.seekIndex || d.ogg) && duration_>0 && seconds>=duration_) {
        d.end=true;
        return;
    }
    if (d.seekIndex) {
        const auto frame=static_cast<uint64_t>(std::llround(seconds*rate_));
        try {
            ComPtr<IMFSourceReader> fromFrame;
            auto skip=d.seekIndex->openAt(frame,rate_,&fromFrame,d.stop);
            d.replaceReader(std::move(fromFrame),rate_,channels_);
            d.sliced=true;
            d.discard=skip*channels_;
            return;
        } catch (const winrt::hresult_error&) {
            // If this Windows source cannot open a range, seek on the full
            // file, never relative to a previously opened range.
            if (d.sliced) {
                ComPtr<IMFSourceReader> full;
                check_hresult(openSource(d.path,&full,d.stop,d.remote));
                d.replaceReader(std::move(full),rate_,channels_);
                d.sliced=false;
            }
        }
    }
    PROPVARIANT target{};
    target.vt=VT_I8;
    d.skipTo=target.hVal.QuadPart=std::llround(seconds*second);
    if (d.ogg) {
        if (d.oggOrigin<0)
            d.remaining=static_cast<uint64_t>(std::llround(duration_*rate_)-std::llround(seconds*rate_))*channels_;
        // Allow the decoder to warm up. On the last Ogg page the extension
        // can stamp the requested time onto PCM from the start of the page.
        const double preroll=std::max(.2,-static_cast<double>(d.oggOrigin)/second);
        if (d.oggLimit<0 && seconds>preroll && duration_>0)
            d.oggLimit=oggSeekLimit(d.path,duration_,rate_,d.stop,d.remote);
        const auto start=d.oggLimit<0?seconds:std::min(seconds,d.oggLimit);
        target.hVal.QuadPart=std::llround(std::max(0.,start-preroll)*second);
        if (target.hVal.QuadPart==0) {
            d.discard=static_cast<uint64_t>(std::llround(seconds*rate_))*channels_;
            d.skipTo=0;
            if (d.oggOrigin>0) {
                // Seeking to zero on a single-page Vorbis stream can skip
                // the first short block. Start with a fresh source instead.
                d.replaceReader(openOgg(d.path,d.stop,d.remote),rate_,channels_);
                return;
            }
        } else d.skipTo+=d.oggOrigin;
        // Cancel queued requests before repositioning the extension, even
        // when a rapid second jump interrupts the previous read-ahead.
        check_hresult(d.reader->Flush(audio));
    }
    check_hresult(d.reader->SetCurrentPosition(GUID_NULL,target));
}

bool PcmReader::atEnd() const {
    if (dsd_) return dsd_->atEnd();
    if (ape_) return ape_->atEnd();
    auto& d=*decoder_;
    return d.end && !d.buffer && d.index==d.buffers;
}

size_t PcmReader::read(std::span<float> out,std::stop_token stop) {
    const auto capacity=std::min(out.size(),blockBytes/sizeof(float));
    if (dsd_) return dsd_->read(out.first(capacity),stop);
    if (ape_) return ape_->read(out.first(capacity),stop);
    auto& d=*decoder_;
    const unsigned width=d.floating?4:2;
    const auto limit=std::min<uint64_t>(capacity-capacity%channels_,d.remaining);
    size_t written=0;
    while (written<limit && !stop.stop_requested()) {
        if (!d.buffer && d.index==d.buffers) {
            if (d.end) break;
            const auto pts=d.nextSample();
            if (!d.buffers) continue;
            if (d.skipTo>0) {
                // A compressed source may begin at a key point before the requested time.
                if (pts<d.skipTo) d.discard=static_cast<uint64_t>(
                    std::llround((static_cast<double>(d.skipTo)-pts)*rate_/second))*channels_;
                d.skipTo=0;
            }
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
    if (d.remaining!=UINT64_MAX) d.remaining-=written;
    if (!d.remaining) {
        // Never play packet padding beyond the final Opus granule.
        d.buffer.Reset();
        d.sample.Reset();
        d.index=d.buffers=0;
        d.end=true;
    }
    return written-written%channels_;
}

PcmSlice::PcmSlice(const std::filesystem::path& path,std::stop_token stop,AudioRange range,const media_file::Remote& remote)
    :source_(path,stop,remote),duration_(source_.duration()) {
    if (range==AudioRange{}) return;
    if (!std::isfinite(range.start) || !std::isfinite(range.end) || range.start<0 ||
        range.start>1.e10 || range.end>1.e10 || (range.end && range.end<=range.start) ||
        (duration_>0 && range.start>=duration_)) winrt::throw_hresult(MF_E_INVALID_POSITION);
    first_=cursor_=std::llround(range.start*rate());
    if (range.end) {
        end_=std::llround((duration_>0?std::min(range.end,duration_):range.end)*rate());
        if (end_<=first_) winrt::throw_hresult(MF_E_INVALID_POSITION);
        duration_=double(end_-first_)/rate();
    } else duration_=std::max(0.,duration_-double(first_)/rate());
    if (first_) source_.seek(double(first_)/rate());
}

void PcmSlice::seek(double seconds) {
    if (!std::isfinite(seconds)) winrt::throw_hresult(E_INVALIDARG);
    cursor_=first_+std::llround(std::clamp(seconds,0.,duration_)*rate());
    if (cursor_<end_) source_.seek(double(cursor_)/rate());
}

size_t PcmSlice::read(std::span<float> out,std::stop_token stop) {
    if (cursor_>=end_) return 0;
    auto frames=std::min<uint64_t>(out.size()/channels(),end_-cursor_);
    const auto n=source_.read(out.first(frames*channels()),stop);
    cursor_+=n/channels();
    return n;
}
