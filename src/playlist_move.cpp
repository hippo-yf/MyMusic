#include "library.h"
#include <algorithm>
#include <windows.h>

namespace {
using Text=std::wstring_view;
struct SearchWord {
    Text value;
    // Common chapter numbers and Chinese keywords need no case conversion.
    bool literal=std::all_of(value.begin(),value.end(),[](wchar_t c) {
        return (c>=L'0' && c<=L'9') || (c>=0x4E00 && c<=0x9FFF);
    });
    bool in(Text text) const {
        if (text.size()<value.size()) return false;
        if (literal) return text.find(value)!=Text::npos;
        return FindStringOrdinal(FIND_FROMSTART,text.data(),static_cast<int>(text.size()),
                                 value.data(),static_cast<int>(value.size()),TRUE)>=0;
    }
};

bool matches(const Track& track,const std::vector<SearchWord>& words) {
    Text name=track.path.native();
    name.remove_prefix(name.find_last_of(L"\\/")+1);
    for (const auto& word:words) {
        if (word.in(name) || (!track.title.empty() && !name.starts_with(track.title) && word.in(track.title))
            || word.in(track.artist)
            || (track.hasAlbum() && word.in(*track.album))) continue;
        return false;
    }
    return true;
}
}

std::vector<Row> Library::rows(bool foldGroups,PlaylistFilter* filter) const {
    std::vector<Row> result;
    const bool searching=filter && filter->active();
    std::vector<SearchWord> words,remaining;
    if (filter) {
        filter->total=0;
        filter->counts.clear();
        Text query=filter->query;
        constexpr Text spaces=L" \t\r\n　";
        for (auto i=query.find_first_not_of(spaces);i!=Text::npos;) {
            auto end=query.find_first_of(spaces,i);
            words.push_back({query.substr(i,end-i)});
            i=query.find_first_not_of(spaces,end);
        }
    }
    size_t count=groups.size();
    if (!foldGroups && !searching) for (const auto& group:groups) if (group.expanded) count+=group.items.size();
    result.reserve(count);
    for (const auto& group:groups) {
        // Keep the name, position and sound of an emptied default album for
        // the next import. Linked folders still need a header while empty.
        if (group.id==defaultId && !group.hasSources()) continue;
        if (searching) {
            // Test the album name once, even for albums with thousands of songs.
            remaining.clear();
            for (const auto& word:words) if (!word.in(group.name)) remaining.push_back(word);
            const bool show=!foldGroups && filter->expanded(group);
            int hits=0;
            for (int i=0;i<group.size();++i) {
                if (!remaining.empty() && !matches(group.items[i],remaining)) continue;
                if (hits==0) result.push_back({group.id});
                ++hits;
                if (show) result.push_back({group.id,i});
            }
            if (hits) filter->counts.emplace(group.id,hits);
            // Retain the current header even without hits, at its own position.
            else if (group.id==activeId && group.valid(group.current)) result.push_back({group.id});
            filter->total+=hits;
            continue;
        }
        result.push_back({group.id});
        if (!foldGroups && group.expanded)
            for (int i=0;i<group.size();++i) result.push_back({group.id,i});
    }
    return result;
}

void Library::removeTrack(Row row) {
    auto list=find(row.group);
    if (!list || !list->valid(row.track)) return;
    list->remove(row.track);
}

Changes Library::reconcile(const Snapshot& snapshot) {
    auto list=find(snapshot.id);
    if (!list) return {};
    return list->reconcile(snapshot);
}

Row Library::move(Row source,DropSlot slot) {
    auto from=find(source.group);
    if (!from || !slot.valid()) return {};
    int insertion=slot.index;
    if (source.track==-1) {
        if (slot.group || insertion>static_cast<int>(groups.size())) return {};
        auto begin=groups.begin();
        const auto previous=from-groups.data();
        if (insertion>previous) --insertion;
        if (insertion==previous) return {};
        if (previous<insertion)
            std::rotate(begin+previous,begin+previous+1,begin+insertion+1);
        else std::rotate(begin+insertion,begin+previous,begin+previous+1);
        targetId=source.group;
        return source;
    }

    auto to=find(slot.group);
    if (!from->valid(source.track) || !to || insertion>to->size()) return {};
    if (from==to) {
        if (insertion>source.track) --insertion;
        if (insertion==source.track) return {};
    } else {
        const auto& path=from->items[source.track].path;
        if (std::any_of(to->items.begin(),to->items.end(),
                        [&](const Track& item){return samePath(item.path,path);})) return {};
    }
    const bool selected=from->current==source.track;
    const bool active=selected && activeId==source.group;
    const auto resume=from->resumeSeconds;
    auto item=from->remove(source.track);
    if (from!=to) item.requested=false; // Pending tag callbacks belong to the old list.
    to->excluded.erase(item.path);
    to->items.insert(to->items.begin()+insertion,std::move(item));
    if (active || (from==to && selected)) {
        to->current=insertion;
        to->resumeSeconds=resume;
    } else if (to->current<0) to->current=insertion;
    else if (to->current>=insertion) ++to->current;
    if (active) activate(to->id);
    to->manualOrder=true;
    to->resetShuffle();
    targetId=to->id;
    return {to->id,insertion};
}
