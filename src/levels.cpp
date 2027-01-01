#include "levels.h"
#include "pcm_reader.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

double VolumeMatch::gain(AudioLevel source,double master) const {
    master=std::clamp(master,0.,1.);
    if (!enabled || !source.audible() || reference<=0) return master;
    // The peak is an estimate on long tracks. Reserve 1 dB when boosting
    // sampled material without reducing a user's unchanged manual level.
    double ceiling=1./source.peak;
    constexpr double headroom=.891250938; // -1 dB
    if (source.sampled) ceiling=std::max(master,headroom/source.peak);
    return std::min(master*reference/source.rms,ceiling);
}

void VolumeMatch::remember(AudioLevel source,double master,double applied) {
    if (enabled && source.audible() && master>0 && applied>0)
        reference=source.rms*applied/master;
}

namespace {
constexpr unsigned segments=12;
constexpr unsigned segmentSeconds=3;
constexpr uintmax_t largeFile=5ull*1024*1024;
constexpr double longTrack=3*60.;
constexpr double silencePower=1e-6; // -60 dBFS (RMS 0.001)

// Gate each channel in 20 ms blocks. Quiet passages and empty channels
// are excluded, but normal zero crossings inside audible blocks still count.
class Average {
public:
    Average(unsigned channels,unsigned rate):energy_(channels),blockFrames_(std::max(1u,rate/50)) {}

    void add(std::span<const float> data) {
        received_=true;
        const auto channels=energy_.size();
        for (size_t i=0;i<data.size();i+=channels) {
            for (size_t c=0;c<channels;++c) {
                const double value=data[i+c];
                energy_[c]+=value*value;
                peak_=std::max(peak_,std::abs(value));
            }
            if (++pending_==blockFrames_) finishBlock();
        }
    }

    // Keep partial blocks across decoder reads, never across a seek.
    void finishBlock() {
        if (!pending_) return;
        for (auto& energy:energy_) {
            if (!std::isfinite(energy)) valid_=false;
            if (energy>silencePower*pending_) {
                squared_+=energy;
                samples_+=pending_;
            }
            energy=0;
        }
        pending_=0;
    }

    AudioLevel result(bool sampled) const {
        if (!received_ || !valid_) return {};
        // A successfully decoded silent file is cached without becoming a reference.
        const double rms=samples_?std::sqrt(squared_/static_cast<double>(samples_)):0.;
        return {std::min(peak_,rms),peak_,sampled};
    }

private:
    std::vector<double> energy_;
    unsigned blockFrames_,pending_{};
    uint64_t samples_{};
    double squared_{},peak_{};
    bool received_{},valid_{true};
};
}

AudioLevel measureFile(const std::filesystem::path& path,std::stop_token stop,AudioRange range) {
    if (stop.stop_requested()) return {};
    try {
        PcmSlice reader(path,stop,range);
        std::array<float,PcmReader::blockBytes/sizeof(float)> block;
        const auto channels=reader.channels();
        const auto rate=reader.rate();
        const double seconds=reader.duration();
        std::error_code ec;
        const auto bytes=std::filesystem::file_size(path,ec);
        const bool sampled=seconds>longTrack || (!ec && bytes>=largeFile);

        // Include both ends. Short high-bitrate files get shorter, disjoint
        // segments. Unknown duration gets one bounded prefix instead.
        const unsigned windows=sampled && seconds>0?segments:1;
        const uint64_t budget=uint64_t(rate)*segmentSeconds*segments;
        const uint64_t windowFrames=windows==1?budget:
            std::clamp<uint64_t>(static_cast<uint64_t>(seconds*rate/segments),1,budget/segments);
        const double span=static_cast<double>(windowFrames)/rate;
        Average average(channels,rate);
        for (unsigned i=0;i<windows && !stop.stop_requested();++i) {
            if (i) {
                try { reader.seek((seconds-span)*i/(windows-1)); }
                catch (...) { break; } // A non-seekable file retains the initial sample.
            }
            uint64_t left=windowFrames;
            while (!stop.stop_requested() && (!sampled || left)) {
                size_t frames=block.size()/channels;
                if (sampled) frames=std::min<uint64_t>(left,frames);
                auto count=reader.read(std::span(block).first(frames*channels),stop);
                if (!count) break;
                average.add(std::span(block).first(count));
                if (sampled) left-=count/channels;
            }
            average.finishBlock();
        }
        if (!stop.stop_requested() && (sampled || reader.atEnd())) return average.result(sampled);
    } catch (...) {
        // A failed or interrupted measurement must not overwrite a valid reference.
    }
    return {};
}
