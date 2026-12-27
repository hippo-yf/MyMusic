#include "pcm_reader.h"
#include "seek_index.h"
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Keep only the first 2,048 frames at each probe. This also works on long
// files and checks the very first output after seeking, before the UI clock
// or an imprecise reported timestamp could mask an offset.
void exercise(const std::filesystem::path& path) {
    PcmReader reader(path);
    const auto rate=reader.rate(),channels=reader.channels();
    const auto total=static_cast<uint64_t>(std::llround(reader.duration()*rate));
    require(total>2117 && channels<=8,"clip too short or unsupported channel count");
    if (!isOggAudio(path)) {
        require(total>rate*4,"expected at least four seconds");
        auto index=SeekIndex::open(path);
        require(index && index->supports(rate) && index->duration()==reader.duration(),"missing frame index");
    }
    std::array<float,PcmReader::blockBytes/sizeof(float)> block;
    const uint64_t step=block.size()/channels;

    struct Probe {
        uint64_t frame;
        std::vector<float> pcm{};
    };
    const auto unit=std::min<uint64_t>(rate,total/4);
    Probe probes[]={{unit*4},{1},{total-1},{total/8},{total/2+37},{unit/3},
                    {total-2117},{total/3},{unit*2},{total-1-unit/2},{0},{total},
                    {total*5/8},{unit*4},{total*7/8+3},{total-37},{total-unit/4},{0}};

    // Sequential decoding is the independent reference for every position.
    uint64_t count=0;
    while (auto n=reader.read(block,{})) {
        auto end=count+n/channels;
        for (auto& probe:probes) {
            auto from=std::max(count,probe.frame);
            auto to=std::min(end,probe.frame+2048);
            if (from<to) probe.pcm.insert(probe.pcm.end(),
                block.data()+(from-count)*channels,block.data()+(to-count)*channels);
        }
        count=end;
    }
    require(reader.atEnd() && total==count,"reported duration differs from decoded frames");

    double worst=0.;
    for (const auto& probe:probes) {
        const double time=static_cast<double>(probe.frame)/rate;
        reader.seek(time);
        auto samples=reader.read(std::span(block).first(2048*channels),{});
        if (samples!=probe.pcm.size()) std::cerr<<"target="<<time<<" samples="<<samples<<" expected="<<probe.pcm.size()<<'\n';
        require(samples==probe.pcm.size(),"short read or extra tail after seek");
        double energy=0.,difference=0.;
        for (size_t i=0;i<samples;++i) {
            double delta=block[i]-probe.pcm[i];
            energy+=double(probe.pcm[i])*probe.pcm[i];
            difference+=delta*delta;
        }
        // AAC noise substitution can change a few low-order bits.
        double error=std::sqrt(difference/std::max(energy,1.e-6*samples+1.e-12));
        if (!(error<.02)) std::cerr<<"target="<<time<<" relative error="<<error<<'\n';
        require(error<.02,"PCM after seek differs from sequential reference");
        worst=std::max(worst,error);

        if (total-probe.frame<=rate*10ull) {
            uint64_t remaining=samples/channels;
            while (auto n=reader.read(std::span(block).first(step*channels),{})) remaining+=n/channels;
            require(reader.atEnd() && remaining==total-probe.frame,"wrong number of frames after seek");
        }
    }
    std::cout<<rate<<" Hz, "<<channels<<" ch, "<<total<<" frames, "<<std::size(probes)
             <<" seek checks, max relative PCM error="<<worst<<'\n';
}
}

int wmain(int argc,wchar_t** argv) {
    if (argc<2) return 2;
    winrt::init_apartment();
    int failed=0;
    for (int i=1;i<argc;++i) {
        const auto path=std::filesystem::absolute(argv[i]);
        std::cout<<winrt::to_string(path.filename().wstring())<<": "<<std::flush;
        try {exercise(path);}
        catch (const winrt::hresult_error& e) {
            std::cerr<<"HRESULT 0x"<<std::hex<<e.code().value<<std::dec<<'\n';
            ++failed;
        }
        catch (const std::exception& e) {std::cerr<<e.what()<<'\n';++failed;}
    }
    winrt::uninit_apartment();
    return failed?1:0;
}
