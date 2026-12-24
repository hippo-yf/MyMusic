#include "library.h"
#include <algorithm>
#include <compare>
#include <string_view>

namespace {
using Text = std::wstring_view;

int arabic(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c-L'0';
    if (c >= L'０' && c <= L'９') return c-L'０';
    return -1;
}

int chinese(wchar_t c) {
    constexpr Text digits = L"零一二三四五六七八九〇壹贰叁肆伍陆柒捌玖";
    const auto pos = digits.find(c);
    if (pos != Text::npos) return static_cast<int>(pos%10);
    switch (c) {
    case L'两': case L'兩': case L'貳': return 2;
    case L'參': return 3;
    case L'陸': return 6;
    default: return -1;
    }
}

int unit(wchar_t c) {
    switch (c) {
    case L'十': case L'拾': return 10;
    case L'百': case L'佰': return 100;
    case L'千': case L'仟': return 1000;
    case L'万': case L'萬': return 10000;
    case L'亿': case L'億': return 100000000;
    default: return 0;
    }
}

// Keep digit strings exact, including identifiers too long for an integer.
struct Number {
    std::string digits;
    auto operator<=>(const Number& other) const {
        if (auto order=digits.size()<=>other.digits.size(); order!=0) return order;
        return digits<=>other.digits;
    }
    bool operator==(const Number&) const = default;
};

Number parseNumber(Text token) {
    if (std::none_of(token.begin(),token.end(),unit)) {
        std::string result;
        for (auto c:token) {
            int value=arabic(c);
            if (value<0) value=chinese(c);
            if (value || !result.empty()) result.push_back(static_cast<char>('0'+value));
        }
        return {result.empty() ? "0" : result};
    }

    // 小单位在当前节内累加，遇到万或亿再合并整节。十、十二等省略了开头的“一”。
    uint64_t total=0, section=0, digit=0;
    for (auto c:token) {
        const auto scale=unit(c);
        if (!scale) digit=chinese(c);
        else if (scale<10000) {
            section+=(digit ? digit : 1)*scale;
            digit=0;
        } else {
            section+=digit;
            if (scale==100000000) total=(total+section)*scale;
            else total+=section*scale;
            section=digit=0;
        }
    }
    return {std::to_string(total+section+digit)};
}

struct Key {
    std::vector<Number> primary, secondary;
    bool operator<(const Key& other) const {
        if (primary.empty()!=other.primary.empty()) return !primary.empty();
        if (auto order=primary<=>other.primary; order!=0) return order<0;
        return secondary<other.secondary;
    }
};

Key filenameKey(Text stem) {
    constexpr Text gaps=L" \t　-_—–－·.．";
    constexpr Text separators=L" \t　-_—–－·.．,，、:：|｜/()（）[]【】《》";
    constexpr Text labels=L"章集回节節卷册冊季部期讲講课課话話篇辑輯段幕曲";
    Key key;
    for (size_t i=0; i<stem.size();) {
        const size_t begin=i;
        const bool decimal=arabic(stem[i])>=0;
        if (decimal) {
            while (i<stem.size() && arabic(stem[i])>=0) ++i;
        } else {
            while (i<stem.size() && (chinese(stem[i])>=0 || unit(stem[i]))) ++i;
            if (i==begin) { ++i; continue; }
        }
        size_t left=begin, right=i;
        while (left && gaps.find(stem[left-1])!=Text::npos) --left;
        while (right<stem.size() && gaps.find(stem[right])!=Text::npos) ++right;
        const bool labeled=(left && stem[left-1]==L'第') ||
            (right<stem.size() && labels.find(stem[right])!=Text::npos);
        // Avoid treating characters inside words such as “一起” as track numbers.
        if (!decimal && !labeled &&
            ((begin && separators.find(stem[begin-1])==Text::npos) ||
             (i<stem.size() && separators.find(stem[i])==Text::npos))) continue;
        auto& numbers=labeled ? key.primary : key.secondary;
        numbers.push_back(parseNumber(stem.substr(begin,i-begin)));
    }
    // Explicit chapter/episode numbers take precedence over years or numbers in titles.
    if (key.primary.empty()) key.primary.swap(key.secondary);
    return key;
}
}

int Playlist::sortByFilename(int target) {
    manualOrder=false;
    struct Entry { Key key; int index; };
    std::vector<Entry> order;
    order.reserve(items.size());
    for (int i=0; i<size(); ++i)
        order.push_back({filenameKey(items[i].path.stem().native()),i});

    // Parse once per song and move each full record (including its cache) at most once.
    auto less=[](const Entry& a,const Entry& b){ return a.key<b.key; };
    if (!std::is_sorted(order.begin(),order.end(),less)) {
        std::stable_sort(order.begin(),order.end(),less);
        std::vector<Track> sorted;
        sorted.reserve(items.size());
        const int selected=current, requested=target;
        for (int i=0; i<size(); ++i) {
            const int original=order[i].index;
            if (original==selected) current=i;
            if (original==requested) target=i;
            sorted.push_back(std::move(items[original]));
        }
        items.swap(sorted);
    }
    if (!valid(current)) current=first();
    resetShuffle();
    return target;
}
