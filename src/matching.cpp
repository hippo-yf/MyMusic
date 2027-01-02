#include "app.h"
#include <algorithm>

namespace {
bool needsScan(const Track& item) {
    return !item.remote() && !item.level.measured() && !item.levelFailed;
}
FileStamp stamp(const Track& item) {return {item.modified,item.info.bytes};}
}

void App::applyVolume(bool manual) {
    auto* item=lib_.current();
    double gain=lib_.volume;
    if (item) gain=lib_.match.gain(item->level,lib_.volume);
    if (!opening_ && player_.active() && FAILED(player_.setVolume(gain))) {
        toast(L"无法调节音量");
        return;
    }
    // The master is stable across tracks. Rebase on the actual output after
    // a user adjustment, including a track whose peak limited the requested gain.
    if (manual && item && !opening_ && anchor_.empty())
        lib_.match.remember(item->level,lib_.volume,gain);
}

void App::toggleMatch() {
    auto& match=lib_.match;
    match={ !match.enabled,0. };
    meter_.cancel();
    anchor_.clear();
    if (match.enabled) {
        if (auto* item=lib_.current()) {
            item->levelFailed=false;
            if (item->level.audible()) match.reference=item->level.rms;
            else if (needsScan(*item)) {
                anchor_=item->path;
                anchorRange_=item->range();
                meter_.request(item->path,stamp(*item),item->range());
            }
        }
    }
    if (waitingLevel_) finishOpen();
    else {applyVolume();scheduleLevels();}
    SetTimer(window_,cacheTimer,1000,nullptr);
    refresh();
}

void App::scheduleLevels() {
    auto list=lib_.active();
    if (!lib_.match.enabled || !anchor_.empty() || !player_.active() || !lib_.current()) return;
    const auto& item=*lib_.current();
    if (needsScan(item)) {
        if (!lib_.match.reference) {anchor_=item.path;anchorRange_=item.range();}
        meter_.request(item.path,stamp(item),item.range());
        return;
    }
    // Use the decoder's actual end of stream, independent of estimated duration,
    // playback speed or a previous seek. A paused graph does not need lookahead.
    const auto state=playbackState();
    if (opening_ || !state.playing || (!state.lastBlock && !item.part)) {
        meter_.cancel();
        return;
    }
    // Only predecode a predictable successor. Random playback is measured
    // when the player chooses a song, without changing its shuffle history.
    int next=list->current+(list->mode==Mode::reverse?-1:1);
    if (list->mode==Mode::loop && next>=list->size()) next=0;
    if (list->mode!=Mode::repeat && list->mode!=Mode::shuffle && list->valid(next)) {
        const auto& track=list->items[next];
        if (needsScan(track) && !track.unavailable) {
            meter_.request(track.path,stamp(track),track.range());
            return;
        }
    }
    meter_.cancel();
}

void App::finishOpen() {
    auto* item=lib_.current();
    if (!opening_ || !player_.active() || !item) return;
    auto& match=lib_.match;
    if (match.enabled) {
        if (!anchor_.empty() && (!samePath(anchor_,item->path) || anchorRange_!=item->range())) {
            // A quick skip must not replace the reference while it is being read.
            waitingLevel_=true;
            refresh();
            return;
        }
        if (needsScan(*item)) {
            // Only the reference track can start before its own measurement ends.
            if (!match.reference) {anchor_=item->path;anchorRange_=item->range();}
            meter_.request(item->path,stamp(*item),item->range());
            if (match.reference>0) {
                waitingLevel_=true;
                refresh();
                return;
            }
        } else if (item->levelFailed) {
            toast(L"音量分析失败，沿用手动音量");
        } else if (!match.reference && item->level.audible()) match.reference=item->level.rms;
    }
    opening_=waitingLevel_=false;
    setRate(lib_.rate);
    applyVolume();
    setBands(lib_.gains);
    playback_=playbackState();
    armCueBoundary();
    if (playback_.duration>0 && playback_.duration!=item->duration) {
        item->duration=playback_.duration;
        if (lib_.active()->sorting.field==SortField::duration) queueMetadataSort(*lib_.active());
    }
    if (pendingSeek_>0) seek(pendingSeek_);
    if (playOnOpen_) {
        auto hr=player_.play(true);
        if (FAILED(hr)) {failure(hr);return;}
        playback_.playing=true;
    }
    syncSpectrum();
    scheduleLevels();
    refresh();
}

void App::levelReady() {
    const auto result=meter_.take();
    if (!result || !lib_.match.enabled) return;
    bool reference=!anchor_.empty() && samePath(anchor_,result->path) && anchorRange_==result->range;
    if (result->changed) {
        // Never apply a partial measurement if the file was rewritten mid-scan.
        if (reference) meter_.request(result->path,{},result->range);
        else scheduleLevels();
        return;
    }
    auto store=[&](Playlist& list) {
        for (auto& track:list.items) {
            if (!samePath(track.path,result->path) || track.range()!=result->range) continue;
            if (track.modified && stamp(track)!=result->stamp) {
                // Discard late results from a replaced file, even if its
                // original decode had finished before the UI received it.
                if (fileStamp(track.path)!=result->stamp) continue;
                if (track.updateStamp(result->stamp)) {
                    requestDetails(list.id,static_cast<int>(&track-list.items.data()));
                    if (&track==lib_.current()) requestCover();
                }
            }
            track.level=result->level;
            track.levelFailed=!result->level.measured();
            if (!track.modified && result->stamp.modified) {
                track.modified=result->stamp.modified;
                track.info.bytes=result->stamp.bytes;
                if (list.sorting.field==SortField::bytes || list.sorting.field==SortField::modified)
                    queueMetadataSort(list);
            }
        }
    };
    for (auto& list:lib_.groups) store(list);
    if (reference) {
        anchor_.clear();
        if (result->level.audible()) lib_.match.reference=result->level.rms;
        else if (!result->level.measured()) toast(L"音量分析失败，将以下一首有效曲目为基准");
    }
    // No gain change on a running graph. Corrections are set before Play().
    if (waitingLevel_) finishOpen();
    else scheduleLevels();
    SetTimer(window_,cacheTimer,1800,nullptr);
    refresh();
}
