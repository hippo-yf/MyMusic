#include "library.h"
#include <algorithm>

// The playback queues stay independent. A group header can be placed between
// any two ungrouped songs without putting the group's tracks into that queue.
std::vector<Row> Library::rows(bool foldGroups) const {
    std::vector<Row> result;
    size_t count=singles.items.size()+groups.size();
    if (!foldGroups) for (const auto& group:groups) if (group.expanded) count+=group.items.size();
    result.reserve(count);
    int track=0;
    for (const auto& group:groups) {
        int before=group.singlesBefore<0?singles.size():std::min(group.singlesBefore,singles.size());
        while (track<before) result.push_back({singlesId,track++});
        result.push_back({group.id});
        if (!foldGroups && group.expanded)
            for (int i=0;i<group.size();++i) result.push_back({group.id,i});
    }
    while (track<singles.size()) result.push_back({singlesId,track++});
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
        auto item=from->remove(source.track);
        if (from!=to) item.requested=false; // Pending tag callbacks belong to the old list.
        to->excluded.erase(item.path);
        to->items.insert(to->items.begin()+insertion,std::move(item));
        if (active || (from==to && selected) || to->current<0) to->current=insertion;
        else if (to->current>=insertion) ++to->current;
        if (active) activeId=to->id;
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
