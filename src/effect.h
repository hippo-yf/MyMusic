#pragma once
#include "sound.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Audio.h>
#include <winrt/Windows.Media.Effects.h>
#include <cmath>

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
};

inline void configure(Chain& chain,const Bands& db,bool force) {
    const bool resize=force || db.size()!=chain.current.size();
    // The Windows equalizer accepts at most two octaves per band.
    const double width=std::min(10./db.size(),2.);
    for (int block=0;block<Chain::blocks;++block) {
        const int first=block*Chain::perBlock;
        const auto& effect=chain.eq[block];
        const auto used=[first](const Bands& curve){
            for (int i=first;i<std::min(first+Chain::perBlock,curve.size());++i)
                if (curve[i]) return true;
            return false;
        };
        const bool active=used(db), wasActive=used(chain.current);
        if (!force && !active && !wasActive && !resize) continue;
        if (!active && (wasActive || force)) chain.input.DisableEffectsByDefinition(effect);
        if (first>=db.size() && first>=chain.current.size() && !force) continue;
        auto bands=effect.Bands();
        for (int j=0;j<Chain::perBlock;++j) {
            const int i=first+j;
            if (!resize && (i>=db.size() || db[i]==chain.current[i])) continue;
            auto band=bands.GetAt(j);
            if (resize && i<db.size()) {
                band.FrequencyCenter(db.frequency(i));
                band.Bandwidth(width);
            }
            // In a partial block the remaining filters must be neutral.
            band.Gain(i<db.size() ? std::pow(10.,db[i]/20.) : 1.);
        }
        if (active && (!wasActive || force)) chain.input.EnableEffectsByDefinition(effect);
    }
    chain.current=db;
}

inline void adjust(Chain& chain,const Bands& db) {
    if (chain.current==db) return;
    try { configure(chain,db,false); }
    catch (const winrt::hresult_error&) {
        // The UI keeps the previous curve if a property change fails.
        configure(chain,chain.current,true);
        throw;
    }
}

inline Chain attach(const AudioGraph& graph,const AudioFrameInputNode& input) {
    Chain chain;
    chain.input=input;
    for (auto& eq:chain.eq) {
        eq=EqualizerEffectDefinition(graph);
        input.EffectDefinitions().Append(eq);
    }
    configure(chain,{},true);
    return chain;
}
}
