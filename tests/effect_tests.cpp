#include <windows.h>
#include <memorybuffer.h>
#include "effect.h"
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.MediaProperties.h>
#include <winrt/Windows.Media.Render.h>
#include "pcm_reader.h"
#include "audio_frames.h"
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace winrt::Windows::Media;
using namespace winrt::Windows::Media::Audio;
namespace fs = std::filesystem;

static void tone(const fs::path& path,double frequency) {
    std::ofstream f(path, std::ios::binary);
    auto put = [&f](unsigned v, int n) {
        for (int i = 0; i < n; ++i) f.put(static_cast<char>(v >> (8*i)));
    };
    constexpr int frames = 44100 * 6;
    f << "RIFF"; put(36+frames*2,4); f << "WAVEfmt "; put(16,4);
    put(1,2); put(1,2); put(44100,4); put(88200,4); put(2,2); put(16,2);
    f << "data"; put(frames*2,4);
    for (int i=0; i<frames; ++i)
        put(static_cast<int>(3000*std::sin(2*3.14159265359*frequency*i/44100)),2);
}

// Inspect the unmuted memory sink. The clock's device branch has zero gain.
static double level(const AudioFrameOutputNode& output,double* frequency=nullptr) {
    Sleep(160);
    output.GetFrame().Close();
    Sleep(200);
    auto frame = output.GetFrame();
    auto buffer = frame.LockBuffer(AudioBufferAccessMode::Read);
    auto ref = buffer.CreateReference();
    BYTE* data{};
    UINT32 capacity{};
    winrt::check_hresult(ref.as<::Windows::Foundation::IMemoryBufferByteAccess>()->GetBuffer(&data, &capacity));
    auto n = buffer.Length() / sizeof(float);
    if (!n) return 0;
    double energy{};
    auto samples = reinterpret_cast<const float*>(data);
    for (size_t i=0; i<n; ++i) energy += samples[i]*samples[i];
    if (frequency) {
        const auto format=output.EncodingProperties();
        const auto channels=format.ChannelCount();
        unsigned crossings=0;
        for (size_t i=channels;i<n;i+=channels)
            if (samples[i-channels]<0 && samples[i]>=0) ++crossings;
        *frequency=static_cast<double>(crossings)*channels*format.SampleRate()/n;
    }
    return std::sqrt(energy/n);
}

static bool checkGain(const fs::path& path,int count,int index) {
    PcmReader file(path);
    AudioGraphSettings settings(Render::AudioRenderCategory::Media);
    settings.MaxPlaybackSpeedFactor(maxRate);
    auto graph = AudioGraph::CreateAsync(settings).get().Graph();
    if (!graph) return false;
    auto input = frames::createInput(graph,file.rate(),file.channels());
    if (!input) return false;
    auto sink = graph.CreateFrameOutputNode();
    auto device = graph.CreateDeviceOutputNodeAsync().get().DeviceOutputNode();
    if (!device) return false;
    auto eq = effects::attach(graph, input);
    input.AddOutgoingConnection(sink);
    input.AddOutgoingConnection(device, 0.0);
    // Validate the same PCM copy, format and EQ path used by the player.
    // Three seconds suffice for the real-time measurements below.
    std::array<float,4410> block;
    for (int i=0;i<30;++i) {
        if (file.read(block,{})!=block.size()) return false;
        input.AddFrame(frames::makeFrame(block));
    }
    graph.Start();
    const double flat = level(sink);
    auto bands=Bands::flat(count);
    const double hz=bands.frequency(index);
    bands[index]=6;
    effects::adjust(eq, bands);
    const double high = level(sink);
    bands[index]=-6;
    effects::adjust(eq, bands);
    const double low = level(sink);
    // Shrink a live high-frequency boost/cut to a neutral partial effect.
    // The removed filters must not reappear on the next larger layout.
    effects::adjust(eq,Bands::flat(Bands::minimum));
    for (const auto& effect:eq.eq)
        for (auto band:effect.Bands())
            if (std::abs(band.Gain()-1.)>1e-5) return false;
    effects::adjust(eq, {});
    double normalHz{},doubleHz{};
    const double reset = level(sink,&normalHz);
    input.PlaybackSpeedFactor(2.);
    level(sink,&doubleHz);
    std::cout << "measured frequency at 1x=" << normalHz << " Hz and 2x=" << doubleHz << " Hz\n";
    graph.Stop();
    graph.Close();
    std::cout << count << " bands, " << hz << " Hz RMS: flat=" << flat << " +6dB=" << high << " -6dB=" << low << " reset=" << reset << '\n';
    const bool pitch=hz>=8000 || (std::abs(normalHz-hz)<9 && std::abs(doubleHz-2*hz)<12);
    return pitch && flat > .001 && high/flat > 1.75 && high/flat < 2.25 && low/flat < .62 &&
           low/flat > .40 && std::abs(reset/flat-1) < .1;
}

int main() {
    winrt::init_apartment();
    const auto path = fs::temp_directory_path() / (L"MyMusic-tone-" + std::to_wstring(GetCurrentProcessId()) + L".wav");
    if (fs::exists(path)) return 2;
    bool ok = false;
    try {
        ok = true;
        auto check=[&](int count,int index) {
            tone(path,Bands::flat(count).frequency(index));
            ok=checkGain(path,count,index) && ok;
        };
        for (int i=0;i<Bands::initial;++i) check(Bands::initial,i);
        for (int i=0;i<Bands::minimum;++i) check(Bands::minimum,i);
        check(7,4);
        check(9,8);
        check(12,9);
        check(12,10);
        check(12,11);
    } catch (const winrt::hresult_error& e) {
        ok = false;
        std::cerr << std::hex << e.code().value << '\n';
    }
    std::error_code ec;
    fs::remove(path,ec);
    winrt::uninit_apartment();
    return ok ? 0 : 1;
}
