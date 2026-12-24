#include "sound.h"
#include <cmath>

int Bands::frequency(int index) const {
    // Nominal centres in Hz. Keep the original eight-band layout exactly.
    static constexpr int centers[][maximum]{
        {80,1000,10000},
        {63,400,2500,12500},
        {63,250,1000,4000,16000},
        {50,160,500,1600,5000,16000},
        {40,100,315,800,2000,5000,16000},
        {31,80,200,500,1250,3150,8000,16000},
        {31,63,160,315,800,1600,3150,8000,16000},
        {31,63,125,250,500,1000,2000,4000,8000,16000},
        {31,63,100,200,400,630,1250,2500,5000,8000,16000},
        {31,50,100,160,315,500,1000,1600,3150,5000,10000,16000}
    };
    static_assert(std::size(centers)==maximum-minimum+1);
    return centers[count_-minimum][index];
}

Bands Bands::resample(int count) const {
    auto result=flat(count);
    if (result.size()==count_) return *this;
    // Interpolate in dB on a logarithmic frequency axis. Outside the
    // original range retain the gain of the nearest endpoint.
    int hi=0;
    for (int i=0;i<result.size();++i) {
        const int hz=result.frequency(i);
        while (hi<count_ && frequency(hi)<hz) ++hi;
        if (!hi || hi==count_) result[i]=db_[hi?count_-1:0];
        else if (frequency(hi)==hz) result[i]=db_[hi];
        else {
            const double low=frequency(hi-1);
            const double weight=std::log(hz/low)/std::log(frequency(hi)/low);
            result[i]=static_cast<int>(std::lround(std::lerp(double(db_[hi-1]),double(db_[hi]),weight)));
        }
    }
    return result;
}
