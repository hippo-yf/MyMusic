#pragma once
#include <algorithm>
#include <array>
#include <initializer_list>

inline constexpr double minRate = 1.0 / 3, maxRate = 3.0;
inline constexpr std::array rates{0.5, 0.75, 1., 1.25, 1.5, 1.75, 2.};

// A curve carries its own layout, including when saved as a named preset.
class Bands {
public:
    static constexpr int minimum=3, initial=8, maximum=12;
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
    int frequency(int index) const;
    Bands resample(int count) const;
private:
    std::array<int,maximum> db_{};
    int count_=initial;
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
