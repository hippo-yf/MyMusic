#include "library.h"
#include <windows.h>
#include <algorithm>
#include <compare>
#include <numeric>
#include <random>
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

bool textLess(Text a,Text b) {
    return CompareStringOrdinal(a.data(),int(a.size()),b.data(),int(b.size()),TRUE)==CSTR_LESS_THAN;
}
}

int Playlist::sortBy(TrackSort order,int target) {
    canRestoreOrder_=false;
    const bool sameRule=sorting==order && !manualOrder;
    sorting=order;
    manualOrder=false;
    std::vector<int> indices(items.size());
    std::iota(indices.begin(),indices.end(),0);
    // Missing numbers and metadata go last in both directions. Equal keys
    // keep the previous order, including any manual ordering within a group.
    auto arrange=[&](auto less,auto missing) {
        auto compare=[&](int a,int b) {
            const bool ma=missing(a),mb=missing(b);
            if (ma!=mb) return !ma;
            return !ma && (order.descending?less(b,a):less(a,b));
        };
        if (!std::is_sorted(indices.begin(),indices.end(),compare))
            std::stable_sort(indices.begin(),indices.end(),compare);
    };
    switch (order.field) {
    case SortField::filename: {
        // Only indices move until this block ends, so no filename copies are needed.
        std::vector<Text> names;
        names.reserve(items.size());
        for (const auto& t:items) names.push_back(t.nameView());
        arrange([&](int a,int b){return textLess(names[a],names[b]);},[&](int i){return names[i].empty();});
        break;
    }
    case SortField::chapter: {
        std::vector<Key> keys;
        keys.reserve(items.size());
        for (const auto& t:items) keys.push_back(filenameKey(t.part?std::to_wstring(t.trackNumber()):t.displayName()));
        arrange([&](int a,int b){
            const auto& x=items[a].part;
            const auto& y=items[b].part;
            if (bool(x)!=bool(y)) return bool(x);
            if (x && !samePath(x->sheet,y->sheet)) return PathLess{}(x->sheet,y->sheet);
            return keys[a]<keys[b];
        },[&](int i){return keys[i].primary.empty();});
        break;
    }
    case SortField::bytes:
        arrange([&](int a,int b){return items[a].info.bytes<items[b].info.bytes;},
                [&](int i){return !items[i].info.bytes;});
        break;
    case SortField::modified:
        arrange([&](int a,int b){return items[a].modified<items[b].modified;},
                [&](int i){return !items[i].modified;});
        break;
    case SortField::artist:
        arrange([&](int a,int b){return textLess(items[a].artist,items[b].artist);},
                [&](int i){return items[i].artist.empty();});
        break;
    case SortField::album:
        arrange([&](int a,int b){return textLess(*items[a].album,*items[b].album);},
                [&](int i){return !items[i].hasAlbum();});
        break;
    case SortField::duration:
        arrange([&](int a,int b){return items[a].duration<items[b].duration;},
                [&](int i){return !(items[i].duration>0);});
        break;
    case SortField::random:
        if (size()>1) {
            static thread_local std::mt19937 generator{std::random_device{}()};
            do {
                std::shuffle(indices.begin(),indices.end(),generator);
            } while (std::is_sorted(indices.begin(),indices.end()));
        }
        break;
    }
    // Remap both cursors before consuming the permutation in place. A large
    // album needs only an index per track, not another vector of full tracks.
    auto remap=[&](int index) {
        if (!valid(index)) return index;
        return static_cast<int>(std::find(indices.begin(),indices.end(),index)-indices.begin());
    };
    // A duration correction may not change any positions. In that case
    // retain previous/next history in shuffle playback mode.
    if (!sameRule || !std::is_sorted(indices.begin(),indices.end())) resetShuffle();
    current=remap(current);
    target=remap(target);
    for (int start=0;start<size();++start) {
        if (indices[start]==start) continue;
        auto saved=std::move(items[start]);
        int dest=start;
        while (indices[dest]!=start) {
            const int src=indices[dest];
            items[dest]=std::move(items[src]);
            indices[dest]=dest;
            dest=src;
        }
        items[dest]=std::move(saved);
        indices[dest]=dest;
    }
    if (!valid(current)) current=first();
    return target;
}
