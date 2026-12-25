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
        if (word.in(name) || word.in(track.title) || word.in(track.artist)
            || (track.hasAlbum() && word.in(*track.album))) continue;
        return false;
    }
    return true;
}
}

// The playback queues stay independent. A group header can be placed between
// any two ungrouped songs without putting the group's tracks into that queue.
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
    size_t count=singles.items.size()+groups.size();
    if (!foldGroups && !searching) for (const auto& group:groups) if (group.expanded) count+=group.items.size();
    result.reserve(count);
    int track=0;
    auto appendSingles=[&](int end) {
        for (;track<end;++track) {
            if (searching && !matches(singles.items[track],words)) continue;
            result.push_back({singlesId,track});
            if (searching) ++filter->total;
        }
    };
    for (const auto& group:groups) {
        int before=group.singlesBefore<0?singles.size():std::min(group.singlesBefore,singles.size());
        appendSingles(before);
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
            filter->total+=hits;
            continue;
        }
        result.push_back({group.id});
        if (!foldGroups && group.expanded)
            for (int i=0;i<group.size();++i) result.push_back({group.id,i});
    }
    appendSingles(singles.size());
    return result;
}

void Library::singleRemoved(int index) {
    for (auto& group:groups)
        if (group.singlesBefore>index) --group.singlesBefore;
}

void Library::removeTrack(Row row) {
    auto list=find(row.group);
    if (!list || !list->valid(row.track)) return;
    if (row.group==singlesId) singleRemoved(row.track);
    list->remove(row.track);
}

Changes Library::reconcile(const Snapshot& snapshot) {
    auto list=find(snapshot.id);
    if (!list) return {};
    if (snapshot.id==singlesId && !snapshot.deleted.empty()) {
        for (int i=singles.size()-1;i>=0;--i)
            if (snapshot.deleted.contains(singles.items[i].path)) singleRemoved(i);
    }
    return list->reconcile(snapshot);
}

Row Library::move(Row source,DropSlot slot) {
    auto from=find(source.group);
    const bool header=source.track==-1 && source.group>0;
    if (!from || !slot.valid() || (!header && !from->valid(source.track))) return {};
    if (slot.group<0 || (header && slot.group)) return {};
    auto to=slot.group?find(slot.group):&singles;
    if (!to || (slot.group && slot.index>to->size())) return {};

    // Calculate all insertion gaps before touching a track or its exclusions.
    const bool outer=header || from==&singles || to==&singles;
    auto top=outer?rows(true):std::vector<Row>{};
    if (!slot.group && slot.index>static_cast<int>(top.size())) return {};
    if (header || from==&singles) {
        auto it=std::find(top.begin(),top.end(),source);
        if (it==top.end()) return {};
        const int old=static_cast<int>(it-top.begin());
        if (!slot.group) {
            if (slot.index>old) --slot.index;
            if (slot.index==old) return {};
        }
        top.erase(it);
    }

    int insertion=slot.index;
    if (!slot.group) {
        const auto pos=top.begin()+slot.index;
        const int songs=static_cast<int>(std::count_if(top.begin(),pos,[](Row row){return row.track>=0;}));
        insertion=header?slot.index-songs:songs;
        top.insert(pos,header?source:Row{singlesId,0});
    } else if (from==to) {
        if (insertion>source.track) --insertion;
        if (insertion==source.track) return {};
    }

    Row placed=source;
    if (header) {
        auto begin=groups.begin();
        const auto previous=from-groups.data();
        if (previous<insertion)
            std::rotate(begin+previous,begin+previous+1,begin+insertion+1);
        else if (previous>insertion)
            std::rotate(begin+insertion,begin+previous,begin+previous+1);
    } else {
        const auto& path=from->items[source.track].path;
        if (from!=to && std::any_of(to->items.begin(),to->items.end(),
                    [&](const Track& item){return samePath(item.path,path);})) return {};
        const bool selected=from->current==source.track;
        const bool active=selected && activeId==source.group;
        const auto resume=from->resumeSeconds;
        auto item=from->remove(source.track);
        if (from!=to) item.requested=false; // Pending tag callbacks belong to the old list.
        to->excluded.erase(item.path);
        to->items.insert(to->items.begin()+insertion,std::move(item));
        if (active || (from==to && selected)) {
            to->current=insertion;
            to->resumeSeconds=to->id>0?resume:std::nullopt;
        } else if (to->current<0) to->current=insertion;
        else if (to->current>=insertion) ++to->current;
        if (active) activate(to->id);
        to->manualOrder=true;
        to->resetShuffle();
        placed={to->id,insertion};
    }
    if (outer) {
        int songs=0;
        size_t index=0;
        for (const auto& row:top) {
            if (row.track>=0) ++songs;
            else groups[index++].singlesBefore=songs==singles.size()?-1:songs;
        }
    }
    targetId=placed.group;
    return placed;
}
