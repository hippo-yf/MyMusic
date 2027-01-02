#include "app.h"
#include "archive.h"
#include <algorithm>
#include <shobjidl.h>
#include <winrt/base.h>
#include <cmath>

namespace {
RECT visibleRect(int x,int y,int width,int height,HMONITOR monitor=nullptr) {
    RECT rc{x,y,x+width,y+height};
    MONITORINFO screen{sizeof(screen)};
    if (GetMonitorInfoW(monitor?monitor:MonitorFromRect(&rc,MONITOR_DEFAULTTONEAREST),&screen)) {
        const RECT& work=screen.rcWork;
        width=std::min<int>(width,work.right-work.left);
        height=std::min<int>(height,work.bottom-work.top);
        x=std::clamp<int>(x,work.left,std::max<LONG>(work.left,work.right-width));
        y=std::clamp<int>(y,work.top,std::max<LONG>(work.top,work.bottom-height));
    }
    return {x,y,x+width,y+height};
}
}

int App::initialShow(int show) const {
    if (restoreMax_ && !mini_ && (show==SW_SHOWNORMAL || show==SW_SHOWDEFAULT)) return SW_SHOWMAXIMIZED;
    return show;
}

void App::placeMini(int x,int y) {
    const auto width=std::lround(Layout::miniWidth*scale_);
    const auto height=std::lround(Layout::miniHeight*scale_);
    const auto pos=visibleRect(x,y,width,height);
    SetWindowPos(window_,nullptr,pos.left,pos.top,width,height,
                 SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
}

void App::togglePlaylist() {
    if (mini_ || drag_.active()) return;
    const bool wasVisible=lyricsVisible();
    if (!floating_.window) openPanel(Panel::none);
    hover_=focus_=pressed_={};
    if (GetCapture()==window_) ReleaseCapture();

    // Measure the visible player before leaving maximized mode. Windows keeps
    // separate restore bounds, which must also survive a hide/show cycle.
    auto monitor=MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST);
    const int playerWidth=std::lround(ui_.split*scale_);
    const int playerHeight=std::lround(ui_.height*scale_);
    POINT origin{};
    ClientToScreen(window_,&origin);
    const bool zoomed=IsZoomed(window_)!=FALSE;
    if (zoomed) ShowWindow(window_,SW_RESTORE);
    RECT rc{};
    GetWindowRect(window_,&rc);
    const int dpi=static_cast<int>(GetDpiForWindow(window_));
    auto& saved=lib_.session.expanded;
    const bool maximize=saved.maximized;
    RECT area{};
    if (!playlistHidden()) {
        saved={rc.right-rc.left,dpi,zoomed,rc.left,rc.top,rc.bottom-rc.top};
        area=visibleRect(origin.x,origin.y,playerWidth,playerHeight,monitor);
    } else {
        // A normal player can be moved or resized vertically while collapsed.
        int x=maximize?std::clamp(saved.x,-100000,100000):rc.left;
        int y=maximize?std::clamp(saved.y,-100000,100000):rc.top;
        int height=maximize?MulDiv(saved.height,dpi,saved.dpi):rc.bottom-rc.top;
        area=visibleRect(x,y,MulDiv(saved.width,dpi,saved.dpi),height,monitor);
        saved={};
    }
    // WM_GETMINMAXINFO must see the new state during SetWindowPos.
    SetWindowPos(window_,nullptr,area.left,area.top,area.right-area.left,area.bottom-area.top,
                 SWP_NOZORDER|SWP_NOACTIVATE);
    if (maximize) ShowWindow(window_,SW_MAXIMIZE);
    syncLyricPane(wasVisible);
}

void App::restoreSession() {
    const auto& s=lib_.session;
    lastVolume_=s.lastVolume;
    if (s.width<=0 || s.height<=0) return;
    const int dpi=std::max<int>(GetDpiForWindow(window_),96);
    const int old=std::clamp(s.dpi,72,768);
    const int minWidth=playlistHidden()?Layout::minPlayerWidth:Layout::minWidth;
    const int w=std::max(MulDiv(minWidth,dpi,96),MulDiv(std::min(s.width,20000),dpi,old));
    const int h=std::max(MulDiv(Layout::minHeight,dpi,96),MulDiv(std::min(s.height,16000),dpi,old));
    auto r=visibleRect(std::clamp(s.x,-100000,100000),std::clamp(s.y,-100000,100000),w,h);
    SetWindowPos(window_,s.pinned?HWND_TOPMOST:HWND_NOTOPMOST,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOACTIVATE);
    pinned_=s.pinned;
    restoreMax_=s.maximized;
    if (s.mini) {
        GetWindowPlacement(window_,&big_);
        big_.showCmd=s.maximized?SW_SHOWMAXIMIZED:SW_SHOWNORMAL;
        mini_=true;
        placeMini(std::clamp(s.miniX,-100000,100000),std::clamp(s.miniY,-100000,100000));
    }
}

void App::closePlayer(bool discard) {
    if (closing_) return;
    if (drag_.active()) endDrag(false);
    if (eqGesture_) finishEqGesture(true);
    if (editingFrequency()) finishFrequency(false);
    closing_=true;
    if (!discard && !saveSession()) {
        closing_=false;
        if (inTray_ || IsIconic(window_)) restorePlayer();
        // Closing may have finished pending sorts without refreshing the view.
        updateRows();
        popup_={};
        popup_.action=Action::discardExit;
        popup_.title=L"播放列表未保存";
        popup_.message=statePath_.empty()?L"原列表受保护，请另存副本。":L"文件可能正被占用，或目录不可写。";
        openPanel(Panel::confirm);
        return;
    }
    closeEditor();
    closeFloating();
    DestroyWindow(window_);
}

void App::saveCopyAndClose() {
    winrt::com_ptr<IFileSaveDialog> dialog;
    const COMDLG_FILTERSPEC filter{L"MyMusic 播放列表",L"*.playlist"};
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(dialog.put()))) ||
        FAILED(dialog->SetOptions(FOS_FORCEFILESYSTEM|FOS_STRICTFILETYPES|FOS_OVERWRITEPROMPT|FOS_PATHMUSTEXIST|FOS_NOCHANGEDIR)) ||
        FAILED(dialog->SetFileTypes(1,&filter)) || FAILED(dialog->SetDefaultExtension(L"playlist")) ||
        FAILED(dialog->SetFileName(L"MyMusic-恢复.playlist"))) {
        toast(L"无法打开另存窗口");
        return;
    }
    const auto hr=dialog->Show(panelHost());
    if (hr==HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
    winrt::com_ptr<IShellItem> result;
    PWSTR path{};
    if (FAILED(hr) || FAILED(dialog->GetResult(result.put())) ||
        FAILED(result->GetDisplayName(SIGDN_FILESYSPATH,&path))) {
        toast(L"无法选择保存位置");
        return;
    }
    const std::filesystem::path copy=path;
    CoTaskMemFree(path);
    if (_wcsicmp(copy.extension().c_str(),L".playlist")!=0) {
        toast(L"请将副本保存为 .playlist 文件");
        return;
    }
    const auto original=statePath_;
    statePath_=copy;
    if (saveSession()) closePlayer(true);
    else statePath_=original;
}

bool App::saveSession(bool endingSession) {
    if (statePath_.empty()) return false;
    if (!pendingSorts_.empty()) finishMetadataSorts();
    auto& s=lib_.session;
    WINDOWPLACEMENT place{sizeof(place)};
    if (GetWindowPlacement(window_,&place)) {
        auto normal=mini_?big_:place;
        RECT r=normal.rcNormalPosition;
        if (!mini_ && !IsZoomed(window_) && !IsIconic(window_)) GetWindowRect(window_,&r);
        s.x=r.left; s.y=r.top; s.width=r.right-r.left; s.height=r.bottom-r.top;
        s.dpi=static_cast<int>(GetDpiForWindow(window_));
        // Windows can retain the restore flag after returning to normal size.
        s.maximized=(!mini_ && inTray_ && restoreMax_) || normal.showCmd==SW_SHOWMAXIMIZED ||
                    (normal.showCmd==SW_SHOWMINIMIZED && (normal.flags&WPF_RESTORETOMAXIMIZED)!=0);
        s.mini=mini_;
        if (mini_) {
            RECT pos=place.rcNormalPosition;
            if (!IsIconic(window_)) GetWindowRect(window_,&pos);
            s.miniX=pos.left;
            s.miniY=pos.top;
        }
    }
    s.pinned=pinned_;
    s.lastVolume=lastVolume_;
    s.scroll=filter_.active()?unfilteredScroll_:scroll_;
    s.playing=playing() && lib_.current();
    s.position=rememberPosition();
    if (lib_.save(statePath_,endingSession)) return true;
    if (!closing_ && !endingSession) toast(L"无法保存列表，请检查目录写入权限");
    return false;
}

void App::requestDetails(int id,int index,bool showInfo,bool backgroundArchive) {
    auto list=lib_.find(id);
    if (!list || !list->valid(index)) return;
    auto& item=list->items[index];
    if (item.requested || !list->needsDetails(item,showInfo)) return;
    item.requested=true;
    ++pendingTags_;
    const auto path=item.path;
    const FileStamp stamp{item.modified,item.info.bytes};
    if (item.part) {
        // All virtual tracks share one file header. Keep their CUE tags and
        // individual durations even when the underlying tags arrive later.
        for (auto& other:list->items)
            if (other.part && samePath(other.path,path)) other.requested=true;
        imports_.details(path,{},[this,id,path,stamp,backgroundArchive](Details info) {
            --pendingTags_;
            if (auto group=lib_.find(id)) {
                int retry=-1;
                for (auto& track:group->items) {
                    if (!track.part || !samePath(track.path,path)) continue;
                    track.requested=false;
                    const FileStamp current{track.modified,track.info.bytes};
                    const FileStamp read{info.modified,info.info.bytes};
                    if (current.modified && current!=stamp && current!=read) {
                        retry=int(&track-group->items.data());
                        continue;
                    }
                    track.unavailable=!info.modified;
                    if (!info.modified) continue;
                    if (track.modified && track.updateStamp(read) && &track==lib_.current()) requestCover();
                    if (track.artist.empty()) track.artist=info.artist;
                    track.info=info.info;
                    track.modified=info.modified;
                    track.tagsFailed=info.incomplete;
                    track.cached=!info.incomplete;
                    if (info.seconds>0) track.duration=track.partDuration(info.seconds);
                }
                if (retry>=0) requestDetails(id,retry);
                warming_=true;
                if (!backgroundArchive || stamp!=FileStamp{info.modified,info.info.bytes} ||
                    group->sorting.field>=SortField::artist)
                    queueMetadataSort(*group);
                if (filter_.active() && !searchDirty_) {
                    searchDirty_=true;
                    SetTimer(window_,sortTimer,180,nullptr);
                }
                refresh();
            }
            warmCache();
        },backgroundArchive);
        return;
    }
    imports_.details(path,item.cached?stamp:FileStamp{},[this,id,index,path,stamp,showInfo,backgroundArchive](Details info) {
        --pendingTags_;
        if (auto group=lib_.find(id)) {
            // The index usually survives the read. Look up by path only if
            // the playlist was rearranged while this request was in flight.
            auto matches=[&](const Track& t){return !t.part && samePath(t.path,path);};
            auto it=group->valid(index) && matches(group->items[index])?
                group->items.begin()+index:
                std::find_if(group->items.begin(),group->items.end(),matches);
            if (it!=group->items.end()) {
                auto& track=*it;
                track.requested=false;
                const FileStamp current{track.modified,track.info.bytes};
                if (current!=stamp && current!=FileStamp{info.modified,info.info.bytes}) {
                    // A replacement can retain its old modification time.
                    requestDetails(id,static_cast<int>(it-group->items.begin()),showInfo);
                } else if (!info.modified) track.unavailable=true;
                else {
                    track.unavailable=false;
                    const bool replaced=track.modified && current!=FileStamp{info.modified,info.info.bytes};
                    if (!info.albumOnly) {
                        // A replacement can be detected by a tag request
                        // before the directory monitor reports the new stamp.
                        if (replaced) track.updateStamp({info.modified,info.info.bytes});
                        if (info.title.empty()) track.useFilename();
                        else track.setTitle(std::move(info.title));
                        track.artist=std::move(info.artist);
                        track.info=info.info;
                        track.modified=info.modified;
                        track.cached=!info.incomplete;
                        if (track.duration<=0) track.duration=info.seconds;
                    }
                    track.tagsFailed=info.incomplete;
                    if (!info.incomplete || !info.album.empty())
                        track.setAlbum(std::move(info.album),it==group->items.begin()?nullptr:&it[-1]);
                    if (replaced && &track==lib_.current()) requestCover();
                    if (filter_.active() && !searchDirty_) {
                        searchDirty_=true;
                        SetTimer(window_,sortTimer,180,nullptr);
                    }
                    warming_=true;
                    // Directory scans already supplied the size and modification time.
                    if ((!backgroundArchive || replaced || !stamp.modified || group->sorting.field>=SortField::artist) &&
                        (!info.albumOnly || group->sorting.field==SortField::album)) queueMetadataSort(*group);
                }
                // Tag reads complete in batches. Off-screen tracks should not
                // repaint the player or interrupt an unrelated floating tool.
                if (&track==lib_.current()) refreshSurface(false);
                else if (ui_.hasList()) {
                    const auto area=ui_.scrollArea();
                    const int first=std::max(0,ui_.rowAt(area.top,scroll_));
                    const int last=std::min(int(rows_.size()),ui_.rowAt(area.bottom,scroll_)+1);
                    const Row row{id,static_cast<int>(it-group->items.begin())};
                    for (int i=first;i<last;++i) {
                        if (rows_[i]==row) {refreshList();break;}
                    }
                }
                if (panel_==Panel::info && popup_.row.group==id && samePath(popup_.trackPath,path))
                    refreshSurface(floating_.window!=nullptr);
            }
        }
        warmCache();
    },backgroundArchive);
}

void App::warmCache(bool reset) {
    if (reset) {
        warmGroup_=warmTrack_=0;
        archiveGroup_=archiveTrack_=0;
        archiveQueued_=false;
        KillTimer(window_,archiveTagTimer);
        warming_=false;
    }
    // Keep the queue short so an explicitly selected song can always jump ahead.
    std::filesystem::path lastArchive;
    while (pendingTags_<6 && warmGroup_<lib_.groups.size()) {
        auto& list=lib_.groups[warmGroup_];
        if (warmTrack_>=list.items.size()) {++warmGroup_;warmTrack_=0;continue;}
        size_t index=warmTrack_++;
        auto& track=list.items[index];
        if (track.requested || !list.needsDetails(track)) continue;
        // Let the first paint and explicit tag sorts run before idle probes.
        const auto field=list.sorting.field;
        if ((list.manualOrder || field<SortField::artist || field>SortField::duration) &&
            archives::inside(track.path,&lastArchive)) {
            if (!archiveQueued_) {
                archiveQueued_=true;
                archiveGroup_=warmGroup_;
                archiveTrack_=index;
                if (!archiveSaveTick_) archiveSaveTick_=GetTickCount64();
                SetTimer(window_,archiveTagTimer,450,nullptr);
            }
            continue;
        }
        warming_=true;
        requestDetails(list.id,static_cast<int>(index));
    }
    if (!pendingTags_ && archiveQueued_ && !reset) SetTimer(window_,archiveTagTimer,100,nullptr);
    if (!pendingTags_ && warming_) {
        warming_=false;
        // Checkpoint long imports even when new results keep arriving sooner
        // than the usual delayed save. The next background job waits a tick.
        const auto now=GetTickCount64();
        const bool checkpoint=archiveQueued_ && now-archiveSaveTick_>=30000;
        if (checkpoint) archiveSaveTick_=now;
        SetTimer(window_,cacheTimer,checkpoint?30:1800,nullptr);
    }
    if (!pendingTags_ && (!pendingSorts_.empty() || searchDirty_)) finishMetadataSorts();
}

void App::warmArchive() {
    if (!archiveQueued_ || closing_) {KillTimer(window_,archiveTagTimer);return;}
    if (pendingTags_ || opening_ || drag_.active() || pressed_.control!=Control::none) return;
    std::filesystem::path lastArchive;
    auto probe=[&](Playlist& list,int i) {
        const auto& item=list.items[i];
        if (item.requested || !list.needsDetails(item,true) || !archives::inside(item.path,&lastArchive)) return false;
        // Only one low-priority job may be outstanding. Re-resolve rows on
        // the next tick so removals, filters and drag reorders take effect.
        KillTimer(window_,archiveTagTimer);
        requestDetails(list.id,i,true,true);
        return true;
    };
    if (!inTray_ && !IsIconic(window_) && ui_.hasList()) {
        const auto area=ui_.scrollArea();
        const auto first=std::max(0,ui_.rowAt(area.top,scroll_));
        const auto last=std::min(int(rows_.size()),ui_.rowAt(area.bottom,scroll_)+1);
        for (int i=first;i<last;++i) {
            const auto row=rows_[i];
            if (row.track<0) continue;
            auto list=lib_.find(row.group);
            if (list && list->valid(row.track) && probe(*list,row.track)) return;
        }
    }
    while (archiveGroup_<lib_.groups.size()) {
        auto& list=lib_.groups[archiveGroup_];
        if (archiveTrack_>=list.items.size()) {++archiveGroup_;archiveTrack_=0;continue;}
        if (probe(list,static_cast<int>(archiveTrack_++))) return;
    }
    archiveQueued_=false;
    archiveSaveTick_=0;
    KillTimer(window_,archiveTagTimer);
}

void App::queueMetadataSort(const Playlist& list) {
    if (list.manualOrder || !list.sorting.metadata()) return;
    if (pendingSorts_.insert(list.id).second && pendingSorts_.size()==1)
        SetTimer(window_,sortTimer,350,nullptr);
}

void App::finishMetadataSorts() {
    // Wait for the album's tags as a batch. Do not move the row under a
    // pressed mouse button or override a drag that happened during import.
    if (!closing_ && (drag_.active() || pressed_.control!=Control::none)) return;
    bool changed=false;
    for (auto it=pendingSorts_.begin();it!=pendingSorts_.end();) {
        auto list=lib_.find(*it);
        if (list && !list->manualOrder && list->sorting.metadata()) {
            if (!closing_ && pendingTags_ && std::any_of(list->items.begin(),list->items.end(),
                    [&](const Track& item){return list->needsDetails(item);})) {
                ++it;
                continue;
            }
            list->sortBy(list->sorting);
            changed=true;
        }
        it=pendingSorts_.erase(it);
    }
    if (pendingSorts_.empty()) KillTimer(window_,sortTimer);
    if (!closing_ && filter_.active() && (changed || searchDirty_)) {
        updateRows();
        refreshList();
    }
    if (changed && !closing_) {
        // A sort can change the digit count of the pinned ordinal.
        if (!filter_.active()) {
            layout();
            hover_=cursorHit();
        }
        if (focus_.control==Control::row) focus_={};
        if (!opening_) scheduleLevels();
        SetTimer(window_,cacheTimer,900,nullptr);
        refresh();
    }
}

void App::updateCaption() {
    const auto* item=lib_.current();
    const auto title=item?item->displayName()+L" - MyMusic":std::wstring(L"MyMusic");
    SetWindowTextW(window_,title.c_str());
}

void App::updateCover() {
    updateCaption();
    loadLyrics();
    if (auto item=lib_.current();item && !item->unavailable)
        requestDetails(lib_.activeId,lib_.active()->current,true);
    requestCover();
}

void App::requestCover(bool reload,bool canRetry) {
    imports_.cancelCover();
    KillTimer(window_,coverDelayTimer);
    KillTimer(window_,coverRetryTimer);
    auto item=lib_.current();
    if (!item) {
        g_.changeCover({});
        return;
    }
    const bool showing=g_.showingCover(item->coverKey());
    const auto access=item->unavailable?TrackAccess::cacheOnly:item->access;
    reload=reload && access==TrackAccess::full;
    if (showing && !reload) return;
    if (item->storedCover.length) {
        auto image=lib_.coverFor(*item);
        if (!image.empty()) {g_.changeCover(std::move(image));return;}
        item->coverKnown=false;
    }
    auto connection=item->remote() && player_.active()?playbackConnection_:nullptr;
    if (!connection && item->coverKey().empty() && (access==TrackAccess::cacheOnly || (!reload && item->coverKnown))) {
        g_.changeCover({});
        return;
    }
    // Avoid a landscape flash on a fast cache hit, but never leave the
    // previous song's picture up for the duration of a slow disk read.
    if (!showing && g_.hasCover()) SetTimer(window_,coverDelayTimer,150,nullptr);
    const auto path=item->path;
    const FileStamp stamp{item->modified,item->info.bytes};
    imports_.cover(path,statePath_,reload?std::string{}:item->coverKey(),access,
                   [this,path,id=lib_.activeId,stamp,canRetry,showing](CoverResult result) {
        auto group=lib_.active();
        auto current=lib_.current();
        if (!current || group->id!=id || !samePath(current->path,path) ||
            (stamp.modified && stamp!=FileStamp{current->modified,current->info.bytes})) return;
        KillTimer(window_,coverDelayTimer);
        const bool cached=!result.key.empty();
        if (cached && result.key!=current->coverKey()) {
            lib_.rememberCover(*current,std::move(result.key));
            SetTimer(window_,cacheTimer,1800,nullptr);
        }
        // A missing cache file on an offline drive must not erase its key.
        // Never cache a failure or a sidecar as a confirmed absence.
        current->coverKnown=!current->coverKey().empty() || (!result.failed && result.jpeg.empty());
        if (current->part && current->coverKnown && current->coverKey().empty()) {
            for (auto& track:group->items) {
                if (&track==current || !track.part || !track.coverKey().empty() || !samePath(track.path,path)) continue;
                track.coverKnown=true;
            }
        }
        if (result.failed && canRetry && !current->unavailable && current->access==TrackAccess::full && !showing)
            SetTimer(window_,coverRetryTimer,2000,nullptr);
        if (showing && result.jpeg.empty()) return;
        g_.changeCover(std::move(result.jpeg),cached?std::string_view(current->coverKey()):std::string_view{});
        refreshSurface(false);
    },std::move(connection));
}

void App::refreshGroup(int id) {
    auto group=lib_.find(id);
    if (!group || refreshing_.contains(id)) return;
    // A folder.jpg may have changed without the audio file changing.
    previews_.clear();
    if (!group->hasSources()) {
        toast(L"这张专辑还没有文件或文件夹");
        return;
    }
    refreshing_.insert(id);
    monitor_.refresh(id);
    toast(L"正在刷新「"+group->name+L"」…");
}

void App::changed() {
    bool update=false, watch=false, filterMarkChanged=false;
    for (auto& data:monitor_.drain()) {
        auto list=lib_.find(data.id);
        if (!list) continue;
        const auto previous=lib_.current();
        const bool active=previous && lib_.activeId==list->id;
        const auto oldPath=active?previous->path:std::filesystem::path{};
        const auto oldRange=active?previous->range():AudioRange{};
        const auto number=active?previous->trackNumber():0;
        const uint64_t oldTime=active?previous->modified:0;
        const auto oldBytes=active?previous->info.bytes:0;
        const bool offline=active && previous->unavailable;
        const bool resume=playing();
        const bool wasFiltered=list->hasFilteredFiles();
        const auto result=lib_.reconcile(data);
        const bool visibleChange=result.added || result.removed || result.updated || result.renamed || result.availability;
        if (result.cacheChanged || result.identity) SetTimer(window_,cacheTimer,1800,nullptr);
        if (!data.changedArchives.empty()) {
            std::erase_if(previews_,[&](const auto& entry) {
                return data.changedArchives.contains(archives::container(entry->path));
            });
        }
        if (data.manual) {
            for (auto& track:list->items) if (!track.remote() && (track.tagsFailed || track.access!=TrackAccess::full)) {
                track.tagsFailed=false;
                track.access=TrackAccess::full;
                update=true;
            }
        }
        filterMarkChanged|=wasFiltered!=list->hasFilteredFiles();
        if ((data.manual || visibleChange || result.countsChanged) && panel_==Panel::formats &&
            popup_.row.group==list->id && !popup_.sourcesEdited &&
            !popup_.previewPending && popup_.formats==list->formats) {
            loadFormats(*list);
            resizeFormats();
            refreshSurface(floating_.window!=nullptr);
        }
        watch|=result.renamed;
        const auto notice=data.archiveLibraryMissing?L"无法读取压缩包，请检查程序旁的 7z.dll":
            !data.unreadableArchives.empty()?L"部分压缩包无法读取，已保留关联":
            data.skippedMembers?L"已跳过加密或过大的文件":L"";
        if (adding_.erase(list->id)) {
            if (*notice) toast(notice);
            else if (data.inaccessible) toast(L"部分路径暂时无法访问，已保留关联");
            else if (!list->size()) toast(list->formats.active()?L"文件夹已关联，没有符合过滤条件的音频":
                                                                  L"文件夹已关联，暂未找到音频");
            else if (!result.added) toast(L"文件夹已关联，没有新增曲目");
            refresh();
        }
        if (data.manual) {
            // Recheck the rest of the album on selection, not all at once.
            for (auto& item:list->items)
                if (!item.remote() && item.coverKey().empty() && !item.storedCover.length) item.coverKnown=false;
            if (active && !visibleChange) {loadLyrics(); requestCover(true);}
            refreshing_.erase(list->id);
            watch|=!data.deleted.empty();
            auto message=L"新增 "+std::to_wstring(result.added)+L"  ·  更新 "+std::to_wstring(result.updated)+
                         L"  ·  移除 "+std::to_wstring(result.removed);
            if (*notice) message+=std::wstring(L"  ·  ")+notice;
            else if (data.inaccessible) message+=L"  ·  部分路径离线";
            toast(std::move(message));
        }
        if (!visibleChange) continue;
        update=true;
        if (active) {
            auto now=lib_.current();
            if (!now || result.selectedFiltered || number!=now->trackNumber() ||
                (!result.selectedRenamed && !samePath(now->path,oldPath))) {
                stop();
                if (!now) activatePlaylist(0);
                if (now && resume) openCurrent(true);
                else updateCover();
            } else if (oldRange!=now->range() || (oldTime && (oldTime!=now->modified || oldBytes!=now->info.bytes)) ||
                       (!data.changedArchives.empty() && data.changedArchives.contains(archives::container(now->path)))) {
                if (player_.active()) openCurrent(resume,opening_?pendingSeek_:playback_.seconds);
                else updateCover();
            } else if (offline && !now->unavailable) updateCover();
            else if (result.selectedRenamed || data.manual) {loadLyrics(); requestCover(data.manual);}
        }
    }
    if (update) {
        rebuild(watch);
        updateCaption();
        SetTimer(window_,cacheTimer,1800,nullptr);
    } else if (filterMarkChanged) refreshList();
}
