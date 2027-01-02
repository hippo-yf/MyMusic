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
    if (track.remote()) name=track.title;
    for (const auto& word:words) {
        if (word.in(name) || (!track.title.empty() && !name.starts_with(track.title) && word.in(track.title))
            || word.in(track.artist)
            || (track.hasAlbum() && word.in(*track.album))) continue;
        return false;
    }
    return true;
}
}

std::vector<Row> Library::rows(bool foldGroups,PlaylistFilter* filter,std::vector<int>* albumRows) const {
    std::vector<Row> result;
    if (albumRows) albumRows->clear();
    auto addAlbum=[&](int id) {
        if (albumRows) albumRows->push_back(static_cast<int>(result.size()));
        result.push_back({id});
    };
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
        // An empty default album with a filter still needs an accessible
        // menu, especially when every extension has been turned off.
        if (group.id==defaultId && !group.hasSources() && !group.formats.active()) continue;
        if (searching) {
            // Test the album name once, even for albums with thousands of songs.
            remaining.clear();
            for (const auto& word:words) if (!word.in(group.name)) remaining.push_back(word);
            const bool show=!foldGroups && filter->expanded(group);
            int hits=0;
            for (int i=0;i<group.size();++i) {
                if (!remaining.empty() && !matches(group.items[i],remaining)) continue;
                if (hits==0) addAlbum(group.id);
                ++hits;
                if (show) result.push_back({group.id,i});
            }
            if (hits) filter->counts.emplace(group.id,hits);
            // Retain the current header even without hits, at its own position.
            else if (group.id==activeId && group.valid(group.current)) addAlbum(group.id);
            filter->total+=hits;
            continue;
        }
        addAlbum(group.id);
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
    const auto changes=list->reconcile(snapshot);
    if (!changes.added || groups.size()<2 || snapshot.packages.empty()) return changes;

    // An archive can appear as its own album and under a linked parent.
    // Keep a temporary index of missing records only. Neither album owns
    // the other's play position, lyric settings or volume analysis.
    auto byTrack=[](const Track* a,const Track* b) {
        if (samePath(a->path,b->path)) return a->trackNumber()<b->trackNumber();
        return PathLess{}(a->path,b->path);
    };
    std::set<Track*,decltype(byTrack)> missing;
    bool reused=false;
    for (auto& other:groups) {
        if (&other==list || !std::any_of(other.packages_.begin(),other.packages_.end(),
                [&](const auto& path){return snapshot.packages.contains(path);})) continue;
        if (missing.empty()) {
            for (auto& t:list->items)
                if (!t.cached && !t.requested && !t.unavailable && t.modified) missing.insert(&t);
            if (missing.empty()) break;
        }
        other.visitStored([&](Track& src) {
            if (!src.cached || !src.album || src.unavailable || src.tagsFailed || missing.empty()) return;
            auto hit=missing.find(&src);
            if (hit==missing.end()) return;
            auto& t=**hit;
            if (src.modified!=t.modified || src.info.bytes!=t.info.bytes) return;
            if (t.part) {
                if (!src.part || *src.part!=*t.part) return;
                if (t.artist.empty()) t.artist=src.artist;
            } else {
                t.title=src.title;
                t.filenameTitle=src.filenameTitle;
                t.artist=src.artist;
                t.album=src.album;
            }
            t.info=src.info;
            t.duration=src.duration;
            t.tagsFailed=false;
            t.cached=true;
            reused=true;
            missing.erase(hit);
        });
        if (missing.empty()) break;
    }
    if (reused && !list->manualOrder && list->sorting.metadata()) list->sortBy(list->sorting);
    return changes;
}

bool Playlist::conflictsWithImage(const Track& track) const {
    // Mixing a whole file and a slice makes the next scan depend on row
    // order. Check retained rows too, since the filter can be lifted later.
    const auto conflict=[&](const Track& other) {
        return bool(other.part)!=bool(track.part) && samePath(other.path,track.path);
    };
    return std::any_of(items.begin(),items.end(),conflict) ||
           std::any_of(filteredOut.begin(),filteredOut.end(),[&](const auto& entry){return conflict(entry.track);});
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
        const auto& track=from->items[source.track];
        const auto& path=track.path;
        if (!to->accepts(track) || to->conflictsWithImage(track)) return {};
        if (std::any_of(to->items.begin(),to->items.end(),
                        [&](const Track& item){return samePath(item.path,path) &&
                            item.trackNumber()==from->items[source.track].trackNumber();})) return {};
    }
    const bool selected=from->current==source.track;
    const bool active=selected && activeId==source.group;
    const auto resume=from->resumeSeconds;
    const bool excluded=from==to && from->excluded.contains(from->items[source.track].path);
    auto item=from->remove(source.track,from==to);
    if (from!=to) {
        item.direct=true;
        item.requested=false; // Pending tag callbacks belong to the old list.
        for (auto& entry:to->filteredOut) if (entry.before>insertion) ++entry.before;
    }
    if (!excluded) to->excluded.erase(item.path);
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
