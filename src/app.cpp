#include "app.h"
#include "archive.h"
#include "pcm_reader.h"
#include "dsd_reader.h"
#include <shellapi.h>
#include <mferror.h>
#include <shlobj.h>
#include <winrt/base.h>
#include <algorithm>
#include <cmath>

namespace fs = std::filesystem;

App::App(HWND window,std::array<HICON,2> classIcons)
    : window_(window), classIcons_(classIcons), player_(window), imports_(window), monitor_(window), meter_(window) {
    // A pre-created sidecar is an opt-in portable playlist. Otherwise use the
    // user's own data directory even if the executable is in Program Files.
    std::wstring module(32768, L'\0');
    module.resize(GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size())));
    auto portable = fs::path(module).replace_extension(L".playlist");
    std::error_code ec;
    PWSTR root{};
    if (fs::is_regular_file(portable, ec)) statePath_ = portable;
    else if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &root))) {
        statePath_ = fs::path(root) / L"MyMusic" / L"playlist.txt";
        CoTaskMemFree(root);
    }
    scale_ = GetDpiForWindow(window) / 96.f;
}

App::~App() {
    removeTrayIcon();
    releasePlaybackHotkeys();
    if (searchEdit_) DestroyWindow(searchEdit_);
    if (searchFont_) DeleteObject(searchFont_);
    closeEditor();
    closeFloating();
    releaseWindowIcons();
}

void App::releaseWindowIcons() {
    for (int slot:{ICON_SMALL,ICON_BIG}) {
        if (!icons_[slot]) continue;
        if (IsWindow(window_)) {
            const int field=slot==ICON_SMALL?GCLP_HICONSM:GCLP_HICON;
            if (classIcons_[slot] && GetClassLongPtrW(window_,field)==reinterpret_cast<ULONG_PTR>(icons_[slot]))
                SetClassLongPtrW(window_,field,reinterpret_cast<LONG_PTR>(classIcons_[slot]));
            SendMessageW(window_,WM_SETICON,slot,0);
        }
        DestroyIcon(icons_[slot]);
        icons_[slot]=nullptr;
    }
}

void App::publishWindowIcons() {
    // Explorer can query either the HWND or its class. Only replace class
    // icons on the private player class, never on a shared system control.
    for (int slot:{ICON_SMALL,ICON_BIG}) {
        if (!icons_[slot]) continue;
        const int field=slot==ICON_SMALL?GCLP_HICONSM:GCLP_HICON;
        if (classIcons_[slot]) SetClassLongPtrW(window_,field,reinterpret_cast<LONG_PTR>(icons_[slot]));
        SendMessageW(window_,WM_SETICON,slot,reinterpret_cast<LPARAM>(icons_[slot]));
    }
}

void App::updateWindowIcons(UINT dpi) {
    const auto previous=icons_;
    try {
        for (int slot:{ICON_SMALL,ICON_BIG}) {
            const int size=GetSystemMetricsForDpi(slot==ICON_SMALL?SM_CXSMICON:SM_CXICON,dpi);
            if (size<=0) continue;
            if (auto icon=g_.windowIcon(size,palette().accent,onAccent())) icons_[slot]=icon;
        }
    } catch (const winrt::hresult_error&) {
        // Retain the last valid icon or the embedded fallback.
    }
    publishWindowIcons();
    if (inTray_ && !publishTrayIcon()) restorePlayer();
    for (int slot:{ICON_SMALL,ICON_BIG})
        if (previous[slot] && previous[slot]!=icons_[slot]) DestroyIcon(previous[slot]);
}

void App::selectTheme(int index) {
    lib_.theme=std::clamp(index,0,static_cast<int>(std::size(themes))-1);
    auto& s=lib_.session;
    (palette().dark()?s.darkTheme:s.lightTheme)=lib_.theme;
    if (edit_) styleInput(edit_,true);
    if (searchEdit_) styleInput(searchEdit_,true);
    updateWindowIcons(GetDpiForWindow(window_));
}

void App::start(Paths files) {
    const bool loaded=statePath_.empty() || lib_.load(statePath_);
    if (lib_.hasInlineCovers()) SetTimer(window_,cacheTimer,1800,nullptr);
    auto& s=lib_.session;
    auto valid=[](int i){ return i>=0 && i<static_cast<int>(std::size(themes)); };
    if (!valid(s.lightTheme) || themes[s.lightTheme].dark()) s.lightTheme=Session::defaultLightTheme;
    if (!valid(s.darkTheme) || !themes[s.darkTheme].dark()) s.darkTheme=Session::defaultDarkTheme;
    selectTheme(valid(lib_.theme)?lib_.theme:Session::defaultTheme);
    g_.setFonts(s.uiFonts);
    restoreSession();
    rebuild();
    const bool explicitFiles=!files.empty();
    // Restore the selection and position without opening a playback graph.
    lib_.session.playing=false;
    playback_.seconds=lib_.session.position;
    updateCover();
    if (explicitFiles) add(std::move(files),0,ImportSource::open);
    if (explicitFiles || !lib_.session.width) {
        if (auto group=lib_.active()) reveal(rowIndex({group->id,group->expanded?group->current:-1}));
    } else scrollTo(lib_.session.scroll);
    DragAcceptFiles(window_,TRUE);
    started_=true;
    if (!loaded) {
        statePath_.clear();
        toast(L"无法读取播放列表，已保护原文件，退出时可另存副本");
    }
}

std::wstring App::defaultAlbumLabel() {
    if (auto album=lib_.find(lib_.defaultId)) return L"「"+album->name+L"」";
    return L"默认专辑";
}

void App::add(Paths paths, int destination, ImportSource source) {
    if (paths.empty()) return;
    auto group=destination>0?lib_.find(destination):nullptr;
    if (destination>0 && !group) { toast(L"目标专辑已不存在"); return; }
    Paths songs, folders;
    for (const auto& path : paths) {
        if (group && !group->formats.allowsContainer(path)) continue;
        if (archives::directory(path)) {
            auto first=archives::firstPart(path);
            folders.push_back(first.empty()?path:first);
        }
        else if ((isAudio(path) || cue::isSheet(path)) && archives::regular(path))
            songs.push_back(path.lexically_normal());
    }
    if (folders.empty() && songs.empty()) { toast(L"没有找到支持的音频文件"); return; }
    // A collection ID comes only from its own +, menu, or a drop on that collection.
    if (!folders.empty() && source==ImportSource::drop) {
        if (mini_) toggleMini();
        popup_={};
        popup_.action=Action::folderChoice;
        const auto packages=std::count_if(folders.begin(),folders.end(),archives::supported);
        const std::wstring kind=!packages?L"文件夹":
            static_cast<size_t>(packages)==folders.size()?L"压缩包":L"文件夹或压缩包";
        popup_.title=L"添加"+kind;
        popup_.message=group?L"加入专辑「"+group->name+L"」":
            (songs.empty()?std::wstring{}:L"新单曲加入"+defaultAlbumLabel()+L"，")+L"每个"+kind+L"新建一张专辑。";
        popup_.dropped=std::move(paths);
        popup_.row.group=destination;
        picker_.recursive=lib_.recursive;
        openPanel(Panel::confirm);
        return;
    }
    if (group && group->formats.active()) {
        // Discard disabled sheets before they can suppress a separately
        // selected audio file. Explorer can still open existing tracks.
        std::erase_if(songs,[&](const auto& path) {
            return (source==ImportSource::picker || cue::isSheet(path)) && !group->formats.allows(path);
        });
        if (songs.empty() && folders.empty()) {toast(L"所选文件已被专辑的格式过滤设置排除");return;}
    }
    // Folder-only imports never compete with an explicit playback request.
    if (!songs.empty()) ++importSerial_;
    if (std::any_of(songs.begin(),songs.end(),[](const auto& p){
        return cue::isSheet(p) || cue::mayContainSheet(p);
    })) {
        pendingImports_.emplace(importSerial_,destination);
        imports_.readSheets(std::move(songs),group?group->formats:ImportFilter{},
                            [this,folders=std::move(folders),destination,source,
                             serial=importSerial_,request=player_.requestId()](Paths songs,std::vector<Imports::Sheet> sheets) mutable {
            if (closing_ || !pendingImports_.erase(serial)) return;
            // Only loose tracks in a top-level import go to the default album.
            // Parsed sheets and folders still have their own destinations.
            if (!destination && serial<=singlesClearedThrough_) {
                if (sheets.empty() && folders.empty()) return;
                songs.clear();
            }
            finishAdd(std::move(songs),std::move(folders),destination,source,std::move(sheets),
                      serial==importSerial_ && request==player_.requestId());
        });
    } else finishAdd(std::move(songs),std::move(folders),destination,source,{},true);
}

void App::finishAdd(Paths songs,Paths folders,int destination,ImportSource source,
                    std::vector<Imports::Sheet> sheets,bool autoplay) {
    auto group=lib_.find(destination);
    if (destination && !group) {toast(L"目标专辑已不存在");return;}
    if (sheets.empty() && songs.empty() && folders.empty()) {
        toast(L"无法读取 CUE，请检查音频文件名和分轨时间");
        return;
    }
    const int oldTarget=lib_.targetId;
    int cueAlbum=0;
    size_t cueBefore=songs.size();
    fs::path cueSheet;
    for (const auto& [before,parts]:sheets) {
        const auto& first=parts.front();
        Playlist* album=nullptr;
        auto sheet=first.part.sheet;
        const bool embedded=samePath(sheet,first.path);
        if (source!=ImportSource::picker) {
            for (auto& list:lib_.groups) {
                auto it=std::find_if(list.items.begin(),list.items.end(),[&](const Track& t) {
                    return t.part && (samePath(t.part->sheet,sheet) || (embedded && samePath(t.path,first.path)));
                });
                if (it!=list.items.end()) {album=&list;sheet=it->part->sheet;break;}
            }
        }
        if (!album) {
            album=group?group:&lib_.create(first.album);
            if (album->appendCue(parts)<0) continue;
        }
        album->expanded=true;
        if (!cueAlbum) {cueAlbum=album->id;cueSheet=std::move(sheet);cueBefore=before;}
    }
    // Reuse known files before applying the destination's filter to new
    // ones. Preserve the ordinal of the first playable selection.
    const auto matches=source==ImportSource::picker?Library::OpenMatches{}:lib_.matchOpenFiles(songs);
    const auto target=group?group:lib_.find(lib_.defaultId);
    Row song;
    size_t index=0,firstSingle=songs.size();
    std::erase_if(songs,[&](const auto& path) {
        const size_t position=index++;
        const auto match=matches.find(path);
        const Row known=match==matches.end()?Row{}:match->second;
        if (!known.group && target && !target->formats.allows(path)) return true;
        if (position<firstSingle) {firstSingle=position;song=known;}
        return known.group!=0;
    });
    if (auto album=lib_.find(song.group)) {
        const bool expand=!album->expanded;
        album->expanded=true;
        if (!cueAlbum && songs.empty() && folders.empty()) {
            if (expand) updateRows();
            if (autoplay) playGroup(song.group,song.track);
            return;
        }
    }
    if (!songs.empty()) {
        auto& tracks=group?*group:lib_.defaultAlbum();
        if (song.group==tracks.id) {
            // append() remaps its first path when new songs change the order.
            songs.insert(songs.begin(),tracks.items[song.track].path);
            song={};
        }
        const int first=tracks.append(songs);
        if (first>=0) {
            tracks.expanded=true;
            if (!song.group) song={tracks.id,first};
        }
    }
    if (auto album=lib_.find(cueAlbum);album && (!song.group || cueBefore<=firstSingle)) {
        // Sorting ordinary files into this album may have moved the first part.
        unsigned lowest=UINT_MAX;
        for (int i=0;i<album->size();++i) {
            auto& t=album->items[i];
            if (t.part && t.trackNumber()<lowest && samePath(t.part->sheet,cueSheet) &&
                (source!=ImportSource::picker || album->accepts(t))) {
                song={cueAlbum,i};
                lowest=t.trackNumber();
            }
        }
    }
    if (!song.group && folders.empty()) {
        toast(L"所选文件已被专辑的格式过滤设置排除");
        return;
    }
    if (group) group->expanded=true;
    int firstFolder=0;
    std::set<fs::path,PathLess> seen;
    for (auto folder:folders) {
        folder=folder.lexically_normal();
        if (folder!=folder.root_path() && folder.filename().empty()) folder=folder.parent_path();
        if (!seen.insert(folder).second) continue;
        auto name=archives::folderName(folder);
        if (name.empty()) name=folder.root_name().wstring();
        auto& collection=group?*group:lib_.create(name.empty()?L"音乐文件夹":name);
        if (!group) collection.folderName=true;
        collection.addFolder(folder,lib_.recursive);
        if (!firstFolder) firstFolder=collection.id;
        adding_.insert(collection.id);
    }
    lib_.targetId=autoplay?(song.group?song.group:firstFolder):oldTarget;
    rebuild();
    // Only an explicitly supplied track starts playback, even in a mixed import.
    if (song.group && autoplay) playGroup(song.group,song.track);
    else if (firstFolder && autoplay) reveal(rowIndex({firstFolder}));
    refresh();
}

void App::choose(bool folder,int destination) {
    if (mini_) toggleMini();
    openPicker(destination);
    if (folder) picker_.warning=L"选中文件夹，或进入后点击“选当前目录”";
}

void App::nameGroup(int id) {
    if (mini_) toggleMini();
    auto group=lib_.find(id);
    popup_={};
    popup_.row.group=id;
    popup_.title=id?L"重命名专辑":L"新建专辑";
    openPanel(Panel::edit);
    startEditor(group?group->name:L"新专辑 "+std::to_wstring(lib_.rows(true).size()+1));
}

void App::removeTrack(Row row) {
    auto group = lib_.find(row.group);
    if (!group || !group->valid(row.track)) return;
    const bool selected = row.group == lib_.activeId && group->current == row.track;
    const bool resume = playing();
    if (selected) stop();
    lib_.removeTrack(row);
    if (!group->size() && lib_.activeId==group->id) activatePlaylist(0);
    rebuild();
    if (selected) {
        if (resume && group->size()) openCurrent(true);
        else updateCover();
    }
}

void App::clearGroup(int id,bool erase) {
    auto group=lib_.find(id);
    if (!group) return;
    popup_={};
    popup_.row.group=id;
    popup_.action=erase?Action::erase:Action::empty;
    popup_.title=(erase?L"删除专辑「":L"清空专辑「")+group->name+L"」";
    openPanel(Panel::confirm);
}

void App::clearAll() {
    popup_={};
    popup_.action=Action::clear;
    popup_.title=L"清空播放列表？";
    popup_.message=filter_.active()?L"将移除全部专辑和单曲，包括未匹配的歌曲。":L"将移除所有单曲和专辑。";
    openPanel(Panel::confirm);
}

void App::showDetails(Row row) {
    auto group=lib_.find(row.group);
    if (!group || !group->valid(row.track)) return;
    popup_={};
    popup_.row=row;
    popup_.title=L"音频信息";
    popup_.trackPath=group->items[row.track].path;
    popup_.trackNumber=group->items[row.track].trackNumber();
    auto& track=group->items[row.track];
    if (!track.remote() && (!track.cached || !track.album)) track.access=TrackAccess::full;
    requestDetails(row.group,row.track,true);
    openPanel(Panel::info);
}

double App::duration() {
    if (playback_.duration > 0) return playback_.duration;
    auto item = lib_.current();
    return item ? item->duration : 0;
}

double App::seekTarget(float x) {
    const auto& r = ui_[Control::seek];
    return duration() * std::clamp((x - r.left) / r.width(), 0.f, 1.f);
}

double App::rememberPosition() {
    auto list=lib_.active();
    if (!list || !list->valid(list->current)) return 0;
    // The UI clock can lag, or be stopped when minimized. A decoder that
    // is still opening has not applied the pending seek yet.
    const double seconds=opening_?pendingSeek_:player_.active()?playbackState().seconds:playback_.seconds;
    if (player_.active() || seconds>0) list->resumeSeconds=seconds;
    return seconds;
}

void App::playlistSoundChanged() {
    wheelRemainder_=0;
    if (pressed_.control==Control::band || pressed_.control==Control::rateSlider) cancelPress();
    if ((panel_==Panel::confirm || panel_==Panel::edit) && popup_.presetDialog()) {
        cancelPopup();
        toast(L"已切换专辑，预设操作已取消");
    }
    eqPage_=lib_.currentPreset()?lib_.selectedPreset/ui_.eqPageSize:0;
    if (editingFrequency()) finishFrequency(false);
    if (eqGesture_) finishEqGesture(false);
    eqSelected_=std::clamp(eqSelected_,0,lib_.gains.size()-1);
    if (panel_==Panel::eq) {
        layout();
        hover_=cursorHit();
    }
    SetTimer(window_,cacheTimer,1200,nullptr);
}

void App::activatePlaylist(int id) {
    if (id==lib_.activeId) return;
    if (editingFrequency()) finishFrequency(false);
    if (eqGesture_) finishEqGesture(true);
    lib_.activate(id);
    playlistSoundChanged();
}

void App::playGroup(int id, int index) {
    auto group = lib_.find(id);
    if (!group || !group->size() || (index>=0 && !group->valid(index))) return;
    // Also capture the paused startup position from older playlists.
    rememberPosition();
    activatePlaylist(id);
    lib_.targetId=id;
    if (index<0 && group->resumeSeconds && group->valid(group->current)) {
        openCurrent(true,*group->resumeSeconds);
    } else {
        group->select(index<0?group->first():index);
        openCurrent(true);
    }
}

namespace {
bool contiguous(const Playlist& group,int index) {
    if ((group.mode!=Mode::order && group.mode!=Mode::loop) || !group.valid(index+1)) return false;
    const auto& a=group.items[index];
    const auto& b=group.items[index+1];
    return a.part && b.part && a.range().end>0 && a.range().end==b.range().start &&
           samePath(a.path,b.path) && samePath(a.part->sheet,b.part->sheet);
}
}

Player::State App::playbackState() {
    auto state=player_.state();
    if (auto item=lib_.current();item && item->part) {
        state.seconds=std::max(0.,state.seconds-cueOffset_);
        state.duration=item->partDuration(state.duration>0?state.duration+cueRun_.start:0.);
        if (state.duration>0) state.seconds=std::min(state.seconds,state.duration);
    }
    return state;
}

void App::armCueBoundary() {
    const auto item=lib_.current();
    if (!item || !item->part) return;
    const double end=item->range().end;
    player_.setBoundary(end>0 && (!cueRun_.end || end<cueRun_.end)?end-cueRun_.start:0.);
}

void App::advanceCue() {
    auto group=lib_.active();
    if (!group || !lib_.current() || !lib_.current()->part) return;
    // The user may have reordered the next song while this file was playing.
    if (!contiguous(*group,group->current)) {step(1,true);return;}
    if (pressed_.control==Control::seek) cancelPress();
    group->advance(1,true);
    auto& track=group->items[group->current];
    track.access=TrackAccess::full;
    cueOffset_=track.range().start-cueRun_.start;
    playback_=playbackState();
    if (playback_.duration>0) track.duration=playback_.duration;
    armCueBoundary();
    applyVolume();
    scheduleLevels();
    updateCover();
    layout();
    if (filter_.expanded(*group)) reveal(rowIndex({group->id,group->current}));
    refresh();
}

void App::openCurrent(bool autoplay, double position,int skipsLeft) {
    auto item = lib_.current();
    if (!item) return;
    stop(true);
    skipsLeft_=skipsLeft;
    auto group = lib_.active();
    if (!currentAlbumRow()) {
        if (drag_.active()) endDrag(false);
        const bool trackFocus=focus_.control==Control::row;
        updateRows();
        if (trackFocus) {
            const int index=rowIndex({group->id,group->current});
            if (index>=0) focus_={Control::row,index};
        }
    } else layout(); // Keep the numerator's hit area in sync as its digit count changes.
    if (filter_.expanded(*group)) reveal(rowIndex({group->id,group->current}));
    if (!item->remote() && (lib_.match.enabled || item->level.measured()) && !archives::inside(item->path))
        item->updateStamp(fileStamp(item->path));
    item->levelFailed=false;
    item->access=item->remote()?TrackAccess::cacheOnly:TrackAccess::full;
    if (item->remote() && !playbackConnection_) {
        navidrome::Connection saved;
        if (navidrome::load(catalogProfile(),saved))
            playbackConnection_=std::make_shared<navidrome::Connection>(std::move(saved));
    }
    playOnOpen_ = autoplay;
    pendingSeek_ = position;
    opening_ = true;
    const bool analyze=lib_.session.showSpectrum || (autoplay && playingMarkBounds().width()>0);
    cueRun_=item->range();
    if (item->part) {
        for (int i=group->current;contiguous(*group,i);++i) cueRun_.end=group->items[i+1].range().end;
    }
    const auto hr = player_.open(item->path,lib_.volume,analyze && !inTray_ && !IsIconic(window_),cueRun_,
                                 item->remote()?playbackConnection_:nullptr);
    updateCover();
    if (FAILED(hr)) failure(hr);
    refresh();
}

void App::stop(bool switching) {
    // Keep an unfinished reference on a quick skip, or reuse the analysis
    // already in progress for the incoming song. Cancel obsolete lookahead.
    if (!switching) {
        meter_.cancel();
        anchor_.clear();
    } else if (anchor_.empty()) meter_.cancel(lib_.current()->path);
    if (pressed_.control==Control::seek) cancelPress();
    KillTimer(window_, clockTimer);
    clockPeriod_=0;
    KillTimer(window_, spectrumTimer);
    spectrumRunning_=false;
    playingBars_={};
    spectrum_={};
    player_.close(!switching);
    playback_ = {};
    cueRun_={};
    cueOffset_=0.;
    opening_ = playOnOpen_ = error_ = waitingLevel_ = false;
    pendingSeek_ = 0;
    skipsLeft_=0;
}

void App::failure(HRESULT hr) {
    // Only skip file-specific errors during automatic transitions. A broken
    // audio device or a manual selection should report the failure in place.
    const bool fileError=hr==HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
        hr==HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND) || hr==E_ACCESSDENIED ||
        hr==MF_E_UNSUPPORTED_BYTESTREAM_TYPE || hr==MF_E_INVALID_FILE_FORMAT ||
        hr==MF_E_INVALID_POSITION || hr==MF_E_INVALIDMEDIATYPE || hr==MF_E_INVALIDSTREAMNUMBER ||
        hr==MF_E_TOPO_CODEC_NOT_FOUND || hr==MF_E_UNSUPPORTED_FORMAT || hr==MF_E_END_OF_STREAM;
    // Missing files can fail synchronously. Queue the next attempt to avoid
    // recursion, and invalidate it if a newer user request arrives first.
    if (opening_ && playOnOpen_ && skipsLeft_>0 && fileError && !(lib_.current() && lib_.current()->remote() && hr==E_ACCESSDENIED) &&
        PostMessageW(window_,skipFailed,player_.requestId(),hr)) return;
    stop();
    if (const auto list=lib_.active(); list && list->resumeSeconds) playback_.seconds=*list->resumeSeconds;
    error_ = true;
    const auto track=lib_.current();
    if (hr==HRESULT_FROM_WIN32(ERROR_NOT_CONNECTED))
        toast(L"请在“添加 → Navidrome”中连接这首歌所属的服务器和账号");
    else if (hr==HRESULT_FROM_WIN32(ERROR_BAD_NET_RESP) || (track && track->remote() && hr==E_ACCESSDENIED))
        toast(L"无法读取 Navidrome 音频，请检查连接、权限和分段读取支持");
    else if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
        toast(L"找不到音频文件，请检查路径");
    else if (hr == E_ACCESSDENIED) toast(L"没有权限读取此文件");
    else if (track && fileError && dsd::isFile(track->path)) {
        if (hr==MF_E_TOPO_CODEC_NOT_FOUND) toast(L"暂不支持 DST 压缩的 DFF 文件");
        else if (hr==MF_E_UNSUPPORTED_FORMAT) toast(L"仅支持双声道 DSD64、DSD128、DSD256");
        else toast(L"无法读取 DSD 音频，请检查文件是否完整");
    }
    else if (track &&
             (hr==MF_E_UNSUPPORTED_BYTESTREAM_TYPE || hr==MF_E_TOPO_CODEC_NOT_FOUND || hr==MF_E_UNSUPPORTED_FORMAT) &&
             isOggAudio(track->path))
        toast(L"请检查文件或安装 Web 媒体扩展");
    else toast(L"无法播放，请检查文件、解码器或音频设备");
}

void App::step(int direction, bool automatic) {
    auto group = lib_.active();
    if (group && group->advance(direction, automatic)) {
        const int skips=automatic && group->mode!=Mode::repeat?group->size()-1:0;
        openCurrent(true,0,skips);
    } else if (automatic) {
        stop();
        refresh();
    }
}

void App::toggle(bool allowPicker) {
    if (!lib_.current()) {
        auto group = lib_.find(lib_.targetId);
        if (group && group->size()) playGroup(group->id);
        else {
            auto it=std::find_if(lib_.groups.begin(),lib_.groups.end(),[](const auto& list){return list.size()>0;});
            if (it!=lib_.groups.end()) playGroup(it->id);
            else if (allowPicker) choose(false);
        }
    } else if (opening_) {
        playOnOpen_ = !playOnOpen_;
    } else if (!player_.active()) {
        openCurrent(true,playback_.seconds);
    } else {
        const auto hr = player_.play(!playback_.playing);
        if (FAILED(hr)) failure(hr);
        else {
            playback_=playbackState();
            syncSpectrum();
            scheduleLevels();
        }
    }
    refresh();
}

void App::seek(double seconds) {
    if (duration() <= 0) return;
    resetLyricPage();
    if (lyrics_.timed) lyricBrowse_=-1;
    seconds = std::clamp(seconds, 0., duration());
    if (opening_) pendingSeek_ = seconds;
    else if (!player_.active()) openCurrent(false, seconds);
    else if (FAILED(player_.seek(cueOffset_+seconds))) toast(L"当前音频不支持跳转");
    else {
        armCueBoundary();
        playback_.seconds = seconds;
        spectrum_={};
        playingBars_={};
        scheduleLevels();
    }
    refresh();
}

void App::setRate(double speed,bool keepPitch) {
    speed = std::clamp(speed, minRate, maxRate);
    const bool changed=lib_.rate!=speed || lib_.keepPitch!=keepPitch;
    if (pressed_.control==Control::rateSlider && !changed) return;
    if (player_.active() && !opening_ && FAILED(player_.setRate(speed,keepPitch)))
        toast(L"无法调整当前音频的速度");
    else if (changed) {
        lib_.rate=speed;
        lib_.keepPitch=keepPitch;
        SetTimer(window_,cacheTimer,1200,nullptr);
    }
    refresh();
}

bool App::setBands(Bands bands) {
    const bool dragging=pressed_.control==Control::band || eqGesture_.has_value();
    if (player_.active() && !opening_ && FAILED(player_.setBands(bands,dragging))) {
        toast(L"无法调整均衡器");
        return false;
    }
    const bool resize=lib_.gains.size()!=bands.size();
    const bool iconChanged=lib_.gains.neutral()!=bands.neutral();
    if (lib_.gains!=bands) {
        lib_.eqSource().reset();
        lib_.gains=bands;
        SetTimer(window_,cacheTimer,1200,nullptr);
    }
    if (resize && panel_==Panel::eq) {
        eqSelected_=std::clamp(eqSelected_,0,bands.size()-1);
        layout();
        showTip_=false;
        hover_=cursorHit();
    }
    if (floating_.window && dragging && !iconChanged && !resize)
        refreshSurface(true);
    else refresh();
    return true;
}

void App::adjustVolume(double delta) {
    if (!mini_ && !inTray_ && !IsIconic(window_) && (panel_==Panel::none || floating_.window)) {
        showTip_=false;
        KillTimer(window_,tipTimer);
        showWheelVolume_=true;
        SetTimer(window_,volumeTimer,900,nullptr);
    }
    setVolume(lib_.volume+delta);
}

void App::setVolume(double level) {
    level=std::round(std::clamp(level,0.,1.)*100.)/100.;
    if (pressed_.control==Control::volume && level==lib_.volume) return;
    lib_.volume=level;
    if (lib_.volume > 0) lastVolume_ = lib_.volume;
    applyVolume(true);
    refresh();
}

void App::toast(std::wstring text) {
    notice_ = std::move(text);
    SetTimer(window_, noticeTimer, 2600, nullptr);
    refresh();
}
