#include "app.h"
#include <shellapi.h>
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
    for (int slot:{ICON_SMALL,ICON_BIG})
        if (previous[slot] && previous[slot]!=icons_[slot]) DestroyIcon(previous[slot]);
}

void App::selectTheme(int index) {
    lib_.theme=std::clamp(index,0,static_cast<int>(std::size(themes))-1);
    auto& s=lib_.session;
    (palette().dark()?s.darkTheme:s.lightTheme)=lib_.theme;
    if (edit_) InvalidateRect(edit_,nullptr,TRUE);
    if (searchEdit_) InvalidateRect(searchEdit_,nullptr,TRUE);
    updateWindowIcons(GetDpiForWindow(window_));
}

void App::start(Paths files) {
    const bool loaded=statePath_.empty() || lib_.load(statePath_);
    if (lib_.hasInlineCovers()) SetTimer(window_,cacheTimer,1800,nullptr);
    auto& s=lib_.session;
    auto valid=[](int i){ return i>=0 && i<static_cast<int>(std::size(themes)); };
    if (!valid(s.lightTheme) || themes[s.lightTheme].dark()) s.lightTheme=0;
    if (!valid(s.darkTheme) || !themes[s.darkTheme].dark()) s.darkTheme=Session::defaultTheme;
    selectTheme(valid(lib_.theme)?lib_.theme:Session::defaultTheme);
    restoreSession();
    rebuild();
    const bool explicitFiles=!files.empty();
    // Restore the selection and position without opening a playback graph.
    lib_.session.playing=false;
    playback_.seconds=lib_.session.position;
    updateCover();
    if (explicitFiles) add(std::move(files),false,true,0,true);
    if (explicitFiles || !lib_.session.width) {
        if (auto group=lib_.active()) reveal(rowIndex({group->id,group->expanded?group->current:-1}));
    } else scrollTo(lib_.session.scroll);
    DragAcceptFiles(window_,TRUE);
    if (!loaded) {
        statePath_.clear();
        toast(L"无法读取播放列表，已保留原文件，本次更改不会保存");
    }
}

void App::add(Paths paths, bool startPlaying, bool askFolders, int destination, bool startup) {
    if (paths.empty()) return;
    Paths songs, folders;
    for (const auto& path : paths) {
        std::error_code ec;
        if (fs::is_directory(path,ec)) folders.push_back(path);
        else if (isAudio(path)) songs.push_back(path);
    }
    if (folders.empty() && songs.empty()) { toast(L"没有找到支持的音频文件"); return; }
    // A collection ID comes only from its own +, menu, or a drop on that collection.
    // The toolbar always targets the top level, independent of playback or selection.
    auto group=destination>0?lib_.find(destination):nullptr;
    if (destination>0 && !group) { toast(L"目标专辑已不存在"); return; }
    if (!folders.empty() && askFolders) {
        if (mini_) toggleMini();
        popup_={};
        popup_.action=Action::folderChoice;
        popup_.title=L"添加文件夹";
        popup_.message=group?L"加入专辑「"+group->name+L"」":L"单曲直接加入列表，每个文件夹新建一张专辑。";
        popup_.dropped=std::move(paths);
        popup_.autoplay=startPlaying;
        popup_.startup=startup;
        popup_.row.group=destination;
        picker_.recursive=lib_.recursive;
        openPanel(Panel::confirm);
        return;
    }
    auto& tracks=group?*group:lib_.singles;
    const int trackList=tracks.id;
    const int before=tracks.size();
    const int first=songs.empty()?-1:tracks.append(songs);
    if (group) group->expanded=true;
    int firstFolder=0;
    std::set<fs::path,PathLess> seen;
    for (auto folder:folders) {
        folder=folder.lexically_normal();
        if (folder!=folder.root_path() && folder.filename().empty()) folder=folder.parent_path();
        if (!seen.insert(folder).second) continue;
        auto name=folder.filename().wstring();
        if (name.empty()) name=folder.root_name().wstring();
        auto& collection=group?*group:lib_.create(name.empty()?L"音乐文件夹":name);
        if (!group) collection.folderName=true;
        collection.addFolder(folder,lib_.recursive);
        if (!firstFolder) firstFolder=collection.id;
        auto& policy=adding_[collection.id];
        if (startup) policy=ImportPlay::paused;
        else if (startPlaying && songs.empty() && collection.id==firstFolder) policy=ImportPlay::always;
    }
    lib_.targetId=first>=0?trackList:firstFolder;
    rebuild();
    if (first>=0 && startup) selectPaused(trackList,first);
    else if (first>=0 && (!lib_.current() || startPlaying)) {
        auto list=lib_.find(trackList);
        playGroup(trackList,before?first:list->first());
    } else if (first>=0) {
        reveal(rowIndex({trackList,first}));
        if (folders.empty() && before==lib_.find(trackList)->size())
            toast(group?L"这些单曲已在专辑中":L"这些单曲已在列表中");
    } else if (firstFolder) reveal(rowIndex({firstFolder}));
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
    startEditor(group?group->name:L"新专辑 "+std::to_wstring(lib_.groups.size()+1));
}

void App::removeTrack(Row row) {
    auto group = lib_.find(row.group);
    if (!group || !group->valid(row.track)) return;
    const bool selected = row.group == lib_.activeId && group->current == row.track;
    const bool resume = playing();
    if (selected) stop();
    lib_.removeTrack(row);
    if (!group->size() && lib_.activeId==group->id) activatePlaylist(0);
    if (!group->size() && group->id==Library::singlesId && lib_.targetId==Library::singlesId)
        lib_.targetId=lib_.groups.empty()?0:lib_.groups.front().id;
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
    popup_.title=erase?L"删除专辑":L"清空专辑";
    popup_.message=L"「"+group->name+L"」  ·  "+std::to_wstring(group->size())+L" 首";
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
    const double seconds=opening_?pendingSeek_:player_.active()?player_.state().seconds:playback_.seconds;
    if (list->id>0 && (player_.active() || seconds>0)) list->resumeSeconds=seconds;
    return seconds;
}

void App::playlistSoundChanged() {
    eqPage_=lib_.currentPreset()?lib_.selectedPreset/ui_.eqPageSize:0;
    if (panel_==Panel::eq) {
        layout();
        hover_=cursorHit();
    }
    SetTimer(window_,cacheTimer,1200,nullptr);
}

void App::activatePlaylist(int id) {
    if (id==lib_.activeId) return;
    lib_.activate(id);
    playlistSoundChanged();
}

void App::selectPaused(int id,int index) {
    auto list=lib_.find(id);
    if (!list || !list->valid(index) || player_.active()) return;
    bool same=lib_.activeId==id && list->current==index;
    if (id!=lib_.activeId) rememberPosition();
    activatePlaylist(id);
    lib_.targetId=id;
    if (!same) {
        list->select(index);
        playback_={};
    }
    updateCover();
    reveal(rowIndex({id,filter_.expanded(*list)?index:-1}));
    refresh();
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

void App::openCurrent(bool autoplay, double position) {
    auto item = lib_.current();
    if (!item) return;
    stop(true);
    auto group = lib_.active();
    if (group->id>0 && (!filter_.expanded(*group) || group->current==0)) reveal(rowIndex({group->id}));
    if (filter_.expanded(*group)) reveal(rowIndex({group->id,group->current}));
    if (lib_.match.enabled || item->level.measured()) item->updateStamp(fileStamp(item->path));
    item->levelFailed=false;
    updateCover();
    playOnOpen_ = autoplay;
    pendingSeek_ = position;
    opening_ = true;
    const bool analyze=lib_.session.showSpectrum || (autoplay && playingMarkBounds().width()>0);
    const auto hr = player_.open(item->path,lib_.volume,analyze && !IsIconic(window_));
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
    KillTimer(window_, clockTimer);
    KillTimer(window_, spectrumTimer);
    spectrumRunning_=false;
    playingBars_={};
    spectrum_={};
    player_.close();
    playback_ = {};
    opening_ = playOnOpen_ = error_ = waitingLevel_ = false;
    pendingSeek_ = 0;
}

void App::failure(HRESULT hr) {
    stop();
    if (const auto list=lib_.active(); list && list->resumeSeconds) playback_.seconds=*list->resumeSeconds;
    error_ = true;
    if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
        toast(L"找不到音频文件，请检查路径");
    else if (hr == E_ACCESSDENIED) toast(L"没有权限读取此文件");
    else toast(L"无法播放，请检查文件、解码器或音频设备");
}

void App::step(int direction, bool automatic) {
    auto group = lib_.active();
    if (group && group->advance(direction, automatic)) {
        openCurrent(true);
    } else if (automatic) {
        stop();
        refresh();
    }
}

void App::toggle() {
    if (!lib_.current()) {
        auto group = lib_.find(lib_.targetId);
        if (group && group->size()) playGroup(group->id);
        else if (lib_.singles.size()) playGroup(Library::singlesId);
        else {
            auto it=std::find_if(lib_.groups.begin(),lib_.groups.end(),[](const auto& list){return list.size()>0;});
            if (it!=lib_.groups.end()) playGroup(it->id);
            else choose(false);
        }
    } else if (opening_) {
        playOnOpen_ = !playOnOpen_;
    } else if (!player_.active()) {
        openCurrent(true,playback_.seconds);
    } else {
        const auto hr = player_.play(!playback_.playing);
        if (FAILED(hr)) failure(hr);
        else {
            playback_=player_.state();
            syncSpectrum();
            scheduleLevels();
        }
    }
    refresh();
}

void App::seek(double seconds) {
    if (duration() <= 0) return;
    if (lyrics_.timed) lyricBrowse_=-1;
    seconds = std::clamp(seconds, 0., duration());
    if (opening_) pendingSeek_ = seconds;
    else if (!player_.active()) openCurrent(false, seconds);
    else if (FAILED(player_.seek(seconds))) toast(L"当前音频不支持跳转");
    else {
        playback_.seconds = seconds;
        spectrum_={};
        playingBars_={};
        scheduleLevels();
    }
    refresh();
}

void App::setRate(double speed) {
    speed = std::clamp(speed, minRate, maxRate);
    if (pressed_.control==Control::rateSlider && speed==lib_.rate) return;
    if (player_.active() && !opening_ && FAILED(player_.setRate(speed)))
        toast(L"无法调整当前音频的速度");
    else if (lib_.rate!=speed) {
        lib_.rate=speed;
        SetTimer(window_,cacheTimer,1200,nullptr);
    }
    refresh();
}

bool App::setBands(Bands bands) {
    if (player_.active() && !opening_ && FAILED(player_.setBands(bands))) {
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
        layout();
        showTip_=false;
        hover_=cursorHit();
    }
    if (floating_.window && pressed_.control==Control::band && !iconChanged && !resize)
        refreshSurface(true);
    else refresh();
    return true;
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
