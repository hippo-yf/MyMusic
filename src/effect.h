#pragma once
#include "sound.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Audio.h>
#include <winrt/Windows.Media.Effects.h>
#include <winrt/Windows.Media.MediaProperties.h>

namespace effects {
using namespace winrt::Windows::Media::Audio;

// AudioGraph provides four filters per effect. Keep the graph and its
// queued audio alive while changing curves, bypassing unused blocks.
struct Chain {
    static constexpr int perBlock=4;
    static constexpr int blocks=Bands::maximum/perBlock;
    static_assert(blocks*perBlock==Bands::maximum);
    AudioFrameInputNode input{nullptr};
    std::array<EqualizerEffectDefinition,blocks> eq{nullptr,nullptr,nullptr};
    Bands current{};
    IirSettings settings;
    unsigned sampleRate{};
    double volume{1};
};

inline void setVolume(Chain& chain,double volume) {
    chain.input.OutgoingGain(volume*chain.settings.scale);
    chain.volume=volume;
}

inline void configure(Chain& chain,const IirSettings& next,bool force) {
    for (int block=0;block<Chain::blocks;++block) {
        const int first=block*Chain::perBlock;
        const auto& effect=chain.eq[block];
        const auto used=[first](const IirSettings& settings) {
            for (int i=first;i<first+Chain::perBlock;++i)
                if (settings.sections[i].gain!=1) return true;
            return false;
        };
        const bool active=used(next),wasActive=used(chain.settings);
        if (!active && (wasActive || force)) chain.input.DisableEffectsByDefinition(effect);
        for (int i=first;i<first+Chain::perBlock;++i) {
            const auto& s=next.sections[i];
            const auto& old=chain.settings.sections[i];
            if (!force && s==old) continue;
            auto band=effect.Bands().GetAt(i-first);
            if (s.hz && (force || s.hz!=old.hz)) band.FrequencyCenter(s.hz);
            if (s.hz && (force || s.width!=old.width)) band.Bandwidth(s.width);
            // Unused slots, including all slots in FIR mode, stay at unity.
            if (force || s.gain!=old.gain) band.Gain(s.gain);
        }
        if (active && (!wasActive || force)) chain.input.EnableEffectsByDefinition(effect);
    }
    if (force || next.scale!=chain.settings.scale) chain.input.OutgoingGain(chain.volume*next.scale);
    chain.settings=next;
}

inline void adjust(Chain& chain,const Bands& db) {
    if (chain.current==db) return;
    try {
        configure(chain,designIir(db,chain.sampleRate),false);
        chain.current=db;
    }
    catch (const winrt::hresult_error&) {
        // The UI keeps the previous curve if a property change fails.
        configure(chain,chain.settings,true);
        throw;
    }
}

inline Chain attach(const AudioGraph& graph,const AudioFrameInputNode& input) {
    Chain chain;
    chain.input=input;
    chain.sampleRate=graph.EncodingProperties().SampleRate();
    chain.volume=input.OutgoingGain();
    for (auto& eq:chain.eq) {
        eq=EqualizerEffectDefinition(graph);
        input.EffectDefinitions().Append(eq);
    }
    configure(chain,designIir({},chain.sampleRate),true);
    return chain;
}
}
