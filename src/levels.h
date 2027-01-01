#pragma once
#include "cue.h"
#include <filesystem>
#include <stop_token>

struct AudioLevel {
    // Cache revision covers both the sampling plan and silence handling.
    static constexpr unsigned revision=3;
    double rms=-1, peak{};
    bool sampled{};
    bool measured() const { return rms>=0; }
    bool audible() const { return rms>1e-7 && peak>=rms; }
    bool operator==(const AudioLevel&) const = default;
};

struct VolumeMatch {
    bool enabled{};
    // Target RMS at a 100% master setting. Muting never destroys this reference.
    double reference{};
    double gain(AudioLevel source,double master) const;
    void remember(AudioLevel source,double master,double applied);
};

AudioLevel measureFile(const std::filesystem::path& path,std::stop_token stop={},AudioRange range={});
