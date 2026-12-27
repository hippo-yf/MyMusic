#pragma once
#include <algorithm>
#include <array>
#include <initializer_list>
#include <memory>
#include <optional>
#include <utility>

inline constexpr double minRate = 1.0 / 3, maxRate = 3.0;
inline constexpr std::array rates{0.5, 0.75, 1., 1.25, 1.5, 1.75, 2.};

enum class EqMode { fittedIir, minimumPhaseFir, cascade };

// A curve carries its own layout, including when saved as a named preset.
class Bands {
public:
    static constexpr int minimum=3, initial=8, maximum=12;
    static constexpr int minHz=20, maxHz=20000;
    using Frequencies=std::array<int,maximum>;
    constexpr Bands()=default;
    constexpr Bands(std::initializer_list<int> values) {
        if (values.size()<minimum || values.size()>maximum) return;
        count_=static_cast<int>(values.size());
        std::copy(values.begin(),values.end(),db_.begin());
    }
    static constexpr Bands flat(int count) {
        Bands result;
        result.count_=std::clamp(count,minimum,maximum);
        return result;
    }
    constexpr int size() const { return count_; }
    constexpr int& operator[](int i) { return db_[i]; }
    constexpr int operator[](int i) const { return db_[i]; }
    auto begin() { return db_.begin(); }
    auto end() { return begin()+count_; }
    auto begin() const { return db_.begin(); }
    auto end() const { return begin()+count_; }
    bool neutral() const { return std::all_of(begin(),end(),[](int db){return db==0;}); }
    bool operator==(const Bands&) const=default;
    const Frequencies& frequencies() const;
    int frequency(int index) const { return frequencies()[index]; }
    bool customFrequencies() const { return custom_.has_value(); }
    std::pair<int,int> frequencyRange(int index) const;
    bool setFrequency(int index,int hz);
    bool setFrequencies(Frequencies hz);
    int insertFrequency(int hz);
    bool eraseFrequency(int index);
    int gapFrequency() const;
    double bandwidth() const { return std::min(10./count_,2.); }
    bool cubicSpline{};
    EqMode mode{EqMode::fittedIir};
    double gainAt(double hz) const;
    Bands resample(int count) const;
private:
    std::array<int,maximum> db_{};
    std::optional<Frequencies> custom_;
    int count_=initial;
};

// Interpolate the control gains in log frequency, independently of AudioGraph.
class GainCurve {
public:
    explicit GainCurve(const Bands& bands);
    bool cubicSpline() const { return bands_.cubicSpline; }
    double at(double hz) const;
    double between(int lower,double fraction) const;
private:
    const Bands& bands_;
    std::array<double,Bands::maximum> widths_{},second_{};
};

// Actual AudioGraph settings. The gain of each section and the common
// gain are linear amplitudes, independent of the player's volume.
struct IirSettings {
    struct Section {
        int hz{};
        double width{},gain{1};
        bool operator==(const Section&) const=default;
    };
    std::array<Section,Bands::maximum> sections{};
    double scale{1};
};
IirSettings designIir(const Bands& curve,unsigned sampleRate);

class MinimumPhaseFir;
// Response of the filter used for playback, independent of the target curve.
class EqResponse {
public:
    struct Sample { double db,degrees; };
    explicit EqResponse(const Bands& curve,unsigned sampleRate);
    explicit EqResponse(std::shared_ptr<const MinimumPhaseFir> applied):radians_(0),fir_(std::move(applied)) {}
    Sample at(double hz) const;
    double db(double hz) const { return at(hz).db; }
private:
    struct Filter { double cosine,alpha,gain; };
    std::array<Filter,Bands::maximum> filters_{};
    int count_{};
    double radians_,scale_{1};
    std::shared_ptr<const MinimumPhaseFir> fir_;
};

struct Preset { const wchar_t* name; Bands gains; };
inline constexpr Preset presets[] = {
    {L"原声", {}},
    {L"流行", {1,3,2,0,2,3,2,1}},
    {L"人声", {-5,-4,-1,1,3,4,1,-1}},
    {L"低音", {4,6,4,1,0,0,-1,-1}},
    {L"摇滚", {3,5,1,-2,1,4,4,2}},
    {L"古典", {2,3,1,0,0,2,3,3}},
    {L"电子", {5,4,-1,-1,1,3,5,4}},
    {L"轻柔", {1,2,2,1,0,-2,-3,-4}}
};
