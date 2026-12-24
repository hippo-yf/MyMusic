#pragma once
#include <windows.h>
#include <memorybuffer.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.Audio.h>
#include <winrt/Windows.Media.MediaProperties.h>
#include <cstring>
#include <span>

namespace frames {
using namespace winrt::Windows::Media;
using namespace winrt::Windows::Media::Audio;

inline AudioFrameInputNode createInput(const AudioGraph& graph,unsigned rate,unsigned channels) {
    using namespace winrt::Windows::Media::MediaProperties;
    auto format=AudioEncodingProperties::CreatePcm(rate,channels,32);
    format.Subtype(MediaEncodingSubtypes::Float());
    return graph.CreateFrameInputNode(format);
}

inline AudioFrame makeFrame(std::span<const float> samples) {
    auto length=static_cast<UINT32>(samples.size_bytes());
    AudioFrame frame(length);
    {
        auto buffer=frame.LockBuffer(AudioBufferAccessMode::Write);
        auto ref=buffer.CreateReference();
        BYTE* data{};
        UINT32 capacity{};
        winrt::check_hresult(ref.as<::Windows::Foundation::IMemoryBufferByteAccess>()->GetBuffer(&data,&capacity));
        if (length>capacity) winrt::throw_hresult(E_BOUNDS);
        std::memcpy(data,samples.data(),length);
        buffer.Length(length);
    }
    return frame;
}
}
