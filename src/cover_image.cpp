#include "cover_cache.h"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <algorithm>
#include <cmath>

using Microsoft::WRL::ComPtr;
using winrt::check_hresult;

namespace covers {
// Decode only the first image and let WIC scale while reading. Never enlarge
// a small cover. No container metadata is copied to the normalized JPEG.
ImageBytes thumbnail(std::span<const unsigned char> original,unsigned edge) {
    if (original.empty() || original.size()>maxImage) return {};
    try {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> input;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)));
        check_hresult(factory->CreateStream(&input));
        // WIC takes a mutable pointer even when the stream is only decoded.
        check_hresult(input->InitializeFromMemory(const_cast<BYTE*>(original.data()),static_cast<DWORD>(original.size())));
        check_hresult(factory->CreateDecoderFromStream(input.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&decoder));
        check_hresult(decoder->GetFrame(0,&frame));
        UINT w{},h{};
        check_hresult(frame->GetSize(&w,&h));
        if (!w || !h || w>32768 || h>32768 || uint64_t(w)*h>100000000) return {};
        IWICBitmapSource* source=frame.Get();
        ComPtr<IWICBitmapScaler> scaler;
        if (std::max(w,h)>edge) {
            const double ratio=static_cast<double>(edge)/std::max(w,h);
            w=std::max(1u,static_cast<UINT>(std::lround(w*ratio)));
            h=std::max(1u,static_cast<UINT>(std::lround(h*ratio)));
            check_hresult(factory->CreateBitmapScaler(&scaler));
            check_hresult(scaler->Initialize(source,w,h,WICBitmapInterpolationModeFant));
            source=scaler.Get();
        }
        ComPtr<IWICFormatConverter> pixels;
        check_hresult(factory->CreateFormatConverter(&pixels));
        check_hresult(pixels->Initialize(source,GUID_WICPixelFormat24bppBGR,WICBitmapDitherTypeNone,
                                         nullptr,0,WICBitmapPaletteTypeCustom));

        ComPtr<IStream> output;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> target;
        ComPtr<IPropertyBag2> options;
        check_hresult(CreateStreamOnHGlobal(nullptr,TRUE,&output));
        check_hresult(factory->CreateEncoder(GUID_ContainerFormatJpeg,nullptr,&encoder));
        check_hresult(encoder->Initialize(output.Get(),WICBitmapEncoderNoCache));
        check_hresult(encoder->CreateNewFrame(&target,&options));
        PROPBAG2 quality{};
        wchar_t name[]=L"ImageQuality";
        quality.pstrName=name;
        VARIANT value{};
        value.vt=VT_R4;
        value.fltVal=.85f;
        check_hresult(options->Write(1,&quality,&value));
        check_hresult(target->Initialize(options.Get()));
        check_hresult(target->SetSize(w,h));
        auto format=GUID_WICPixelFormat24bppBGR;
        check_hresult(target->SetPixelFormat(&format));
        check_hresult(target->WriteSource(pixels.Get(),nullptr));
        check_hresult(target->Commit());
        check_hresult(encoder->Commit());
        STATSTG stat{};
        check_hresult(output->Stat(&stat,STATFLAG_NONAME));
        if (!stat.cbSize.QuadPart || stat.cbSize.QuadPart>maxJpeg) return {};
        ImageBytes jpeg(stat.cbSize.LowPart);
        check_hresult(output->Seek({},STREAM_SEEK_SET,nullptr));
        ULONG read{};
        check_hresult(output->Read(jpeg.data(),stat.cbSize.LowPart,&read));
        if (read!=jpeg.size()) return {};
        return jpeg;
    } catch (const winrt::hresult_error&) {return {};}
}
}
