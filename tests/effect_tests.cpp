#include <windows.h>
#include <memorybuffer.h>
#include "effect.h"
#include "fir.h"
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.MediaProperties.h>
#include <winrt/Windows.Media.Render.h>
#include "pcm_reader.h"
#include "audio_frames.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>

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

struct TonePhase {
    double hz;
    size_t offset{};
    double degrees{};
};

// Inspect the unmuted memory sink. The clock's device branch has zero gain.
static double level(const AudioFrameOutputNode& output,double* frequency=nullptr,TonePhase* phase=nullptr) {
    Sleep(160);
    auto settling=output.GetFrame();
    if (phase) phase->offset+=settling.LockBuffer(AudioBufferAccessMode::Read).Length()/sizeof(float);
    settling.Close();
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
    if (phase) {
        // Keep a common sample clock across the flat and filtered captures.
        const auto format=output.EncodingProperties();
        const auto channels=format.ChannelCount();
        const double step=2*std::numbers::pi*phase->hz/format.SampleRate();
        double sine=0,cosine=0;
        for (size_t i=0;i<n;i+=channels) {
            const double angle=step*((phase->offset+i)/channels);
            sine+=samples[i]*std::sin(angle);
            cosine+=samples[i]*std::cos(angle);
        }
        phase->offset+=n;
        phase->degrees=std::atan2(cosine,sine)*180/std::numbers::pi;
    }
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

static bool checkGain(const fs::path& path,int count,int index,int customHz=0) {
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
    if (count==8 && index==0) {
        // Updating frequencies alone must reach even bypassed four-band blocks.
        Bands limits;
        limits.mode=EqMode::cascade;
        if (!limits.setFrequency(0,20) || !limits.setFrequency(7,20000)) return false;
        effects::adjust(eq,limits);
        if (eq.eq[0].Bands().GetAt(0).FrequencyCenter()!=20 ||
            eq.eq[1].Bands().GetAt(3).FrequencyCenter()!=20000) return false;
        limits[7]=3;
        effects::adjust(eq,limits);
        if (eq.eq[1].Bands().GetAt(3).FrequencyCenter()!=20000) return false;
        effects::adjust(eq,{});
    }
    input.AddOutgoingConnection(sink);
    input.AddOutgoingConnection(device, 0.0);
    // Validate the same PCM copy, format and EQ path used by the player.
    // Four seconds suffice for the real-time measurements below.
    std::array<float,4410> block;
    for (int i=0;i<40;++i) {
        if (file.read(block,{})!=block.size()) return false;
        input.AddFrame(frames::makeFrame(block));
    }
    graph.Start();
    auto bands=Bands::flat(count);
    bands.mode=EqMode::cascade;
    if (customHz && !bands.setFrequency(index,customHz)) return false;
    const double hz=bands.frequency(index);
    TonePhase tonePhase{hz};
    auto phase=count==8 && index==3?&tonePhase:nullptr;
    const double flat=level(sink,nullptr,phase);
    const double reference=tonePhase.degrees;
    bands[index]=6;
    effects::adjust(eq, bands);
    const double high=level(sink,nullptr,phase);
    if (phase) {
        // Check overlapping sections across two effect blocks.
        Bands combined{-4,3,-2,4,3,-1,0,0};
        combined.mode=EqMode::cascade;
        if (!combined.setFrequency(3,620)) return false;
        effects::adjust(eq,combined);
        const auto measured=20*std::log10(level(sink,nullptr,phase)/flat);
        const auto degrees=std::remainder(phase->degrees-reference,360.);
        const auto shown=EqResponse(combined,graph.EncodingProperties().SampleRate()).at(hz);
        std::cout<<"combined response: "<<measured<<" dB, "<<degrees<<" deg, displayed: "
                 <<shown.db<<" dB, "<<shown.degrees<<" deg\n";
        if (!std::isfinite(measured) || std::abs(measured-shown.db)>.25 ||
            std::abs(std::remainder(degrees-shown.degrees,360.))>2.) return false;
    }
    if (phase) {
        Bands target{-4,3,-2,4,3,-1,0,0};
        target.cubicSpline=true;
        if (!target.setFrequency(3,620)) return false;
        effects::adjust(eq,target);
        const auto measured=20*std::log10(level(sink,nullptr,phase)/flat);
        const auto degrees=std::remainder(phase->degrees-reference,360.);
        const auto shown=EqResponse(target,graph.EncodingProperties().SampleRate()).at(hz);
        std::cout<<"fitted IIR: "<<measured<<" dB, "<<degrees<<" deg, displayed: "
                 <<shown.db<<" dB, "<<shown.degrees<<" deg\n";
        if (!std::isfinite(measured) || std::abs(measured-shown.db)>.25 ||
            std::abs(std::remainder(degrees-shown.degrees,360.))>2.) return false;
    }
    if (count==3 && index==1 && !customHz) {
        // Move a live boost away from the 1 kHz test tone without changing gain.
        auto shifted=bands;
        if (!shifted.setFrequency(index,4000)) return false;
        effects::adjust(eq,shifted);
        const auto moved=level(sink);
        const auto response=EqResponse(shifted,graph.EncodingProperties().SampleRate());
        std::cout << "1 kHz RMS: flat=" << flat << " peak=" << high << " shifted to "
                  << eq.eq[0].Bands().GetAt(index).FrequencyCenter() << " Hz=" << moved << std::endl;
        // The broad three-band filter still boosts 1 kHz off centre. Compare
        // with its measured peak rather than assuming a particular roll-off.
        if (eq.eq[0].Bands().GetAt(index).FrequencyCenter()!=4000 ||
            moved<flat*.9 || moved>high*.9 ||
            std::abs(20*std::log10(moved/flat)-response.db(hz))>.2) return false;
    }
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

static bool checkFir(const fs::path& path,double hz) {
    PcmReader file(path);
    AudioGraphSettings settings(Render::AudioRenderCategory::Media);
    auto graph=AudioGraph::CreateAsync(settings).get().Graph();
    auto input=frames::createInput(graph,file.rate(),file.channels());
    auto sink=graph.CreateFrameOutputNode();
    auto device=graph.CreateDeviceOutputNodeAsync().get().DeviceOutputNode();
    auto eq=effects::attach(graph,input);
    // Exercise the native chain's bypass, including its common gain.
    effects::adjust(eq,{3,3,3});
    Bands target{-4,3,-2,4,3,-1,0,0};
    target.cubicSpline=true;
    target.mode=EqMode::minimumPhaseFir;
    if (!target.setFrequency(3,620)) return false;
    effects::adjust(eq,target);
    input.AddOutgoingConnection(sink);
    input.AddOutgoingConnection(device,0.);
    const auto kernel=designFir(target,file.rate());
    FirConvolver filter;
    std::array<float,4410> pcm;
    for (int i=0;i<25;++i) {
        if (file.read(pcm,{})!=pcm.size()) return false;
        // One continuous tone, with a dry first second as phase reference.
        if (i>=10) filter.process(pcm,file.channels(),kernel);
        input.AddFrame(frames::makeFrame(pcm));
    }
    graph.Start();
    TonePhase phase{hz};
    const auto dry=level(sink,nullptr,&phase);
    const auto reference=phase.degrees;
    Sleep(750);
    const double measured=20*std::log10(level(sink,nullptr,&phase)/dry);
    const double degrees=std::remainder(phase.degrees-reference,360.);
    const auto shown=EqResponse(target,file.rate()).at(hz);
    graph.Stop();
    graph.Close();
    std::cout<<"FIR: "<<measured<<" dB, "<<degrees<<" deg, displayed: "
             <<shown.db<<" dB, "<<shown.degrees<<" deg\n";
    return std::isfinite(measured) && std::abs(measured-shown.db)<.1 &&
           std::abs(std::remainder(degrees-shown.degrees,360.))<1.;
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
        tone(path,4000);
        ok=checkGain(path,3,1,4000) && ok;
        check(7,4);
        check(9,8);
        check(12,9);
        check(12,10);
        check(12,11);
        tone(path,500);
        ok=checkFir(path,500) && ok;
    } catch (const winrt::hresult_error& e) {
        ok = false;
        std::cerr << std::hex << e.code().value << '\n';
    }
    std::error_code ec;
    fs::remove(path,ec);
    winrt::uninit_apartment();
    return ok ? 0 : 1;
}
