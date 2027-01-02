#include "app.h"
#include <algorithm>

namespace {
using navidrome::Kind;
using navidrome::Location;
using navidrome::pageSize;
using enum Control;
constexpr Kind sections[]{Kind::libraries,Kind::albums,Kind::artists,Kind::songs};
constexpr auto sectionNames=std::to_array<const wchar_t*>({L"音乐库",L"专辑",L"歌手",L"全部单曲"});
constexpr Icon sectionIcons[]{Icon::folder,Icon::album,Icon::artist,Icon::note};
constexpr int jumps[]{-2,-1,0,1,2};
constexpr int lastOffset(int total) {return std::max(0,(total-1)/pageSize)*pageSize;}
bool forgetProfile(const std::filesystem::path& file,CatalogView& view) {
    std::error_code ec;
    std::filesystem::remove(file,ec);
    if (ec) return false;
    view.saved=view.remember=false;
    return true;
}
bool canTurn(const CatalogView& view,int step) {
    if (!view.location.paged() || view.loading) return false;
    if (step<0) return view.location.offset>0;
    if (step==2) return view.page.more && view.page.total>0;
    return step==0 || view.page.more;
}

struct CatalogLayout {
    Rect r;
    Rect settings() const {return box(r.right-102,r.top+27,88,30);}
    Rect local() const {return box(r.left+83,r.bottom-40,126,35);}
    Rect connect() const {return box(r.cx()+150,r.top+427,112,37);}
    Rect remember() const {return box(r.cx()-139,r.top+425,142,35);}
    Rect forget() const {return box(r.cx()+161,r.top+85,93,28);}
    Rect back() const {return box(r.left+36,r.top+75,34,34);}
    Rect reload() const {return box(r.right-277,r.top+75,34,34);}
    Rect section(int i) const {return box(r.left+83,r.top+129+i*43.f,126,37);}
    Rect select() const {return box(r.left+83,r.bottom-122,126,34);}
    Rect clearSelection() const {return box(r.left+83,r.bottom-164,126,34);}
    Rect jump(int i) const {
        const float center=r.cx()-31;
        if (i==-2 || i==2) return box(center+i*70,r.bottom-40,48,31);
        if (!i) return box(center,r.bottom-40,92,31);
        return box(center+i*81,r.bottom-40,62,31);
    }
    Rect field(int i) const {
        if (i==CatalogView::pageNumber) return jump(0);
        if (i==CatalogView::search) return box(r.right-138,r.top+75,232,35);
        return box(r.cx(),r.top+182+i*78.f,416,37);
    }
};
}

Rect App::catalogButton() const {
    return box(ui_.panel.right-81,ui_.panel.top+76,118,36);
}

std::filesystem::path App::catalogProfile() const {
    if (statePath_.empty()) return {};
    return statePath_.parent_path()/L"MyMusic.navidrome";
}

void App::importCatalog(bool currentAlbum) {
    if (!picker_.catalog) return;
    auto& view=*picker_.catalog;
    if (view.settings || view.loading || !view.selectable()) return;
    endCatalogEdit(false);
    if (currentAlbum) {
        if (view.location.kind==Kind::album) {
            const auto& loc=view.location;
            const auto server=navidrome::origin(view.connection);
            std::vector<navidrome::Collection> current(1);
            current.front().name=loc.name;
            current.front().key=navidrome::collectionKey(server,Kind::album,loc.library,loc.id);
            current.front().append(server,view.page.rows);
            addCatalogTracks(std::move(current),true);
        }
        return;
    }
    if (!view.selectedCount()) {
        view.notice=L"请先勾选要添加的项目";
        refresh();
        return;
    }
    std::vector<navidrome::Entry> selected;
    selected.reserve(view.selectedCount());
    const auto split=view.otherPages.lower_bound(view.location.offset);
    for (auto it=view.otherPages.begin();it!=split;++it)
        selected.insert(selected.end(),it->second.begin(),it->second.end());
    for (int index:view.selected) selected.push_back(view.page.rows[index]);
    for (auto it=split;it!=view.otherPages.end();++it)
        selected.insert(selected.end(),it->second.begin(),it->second.end());
    if (selected.front().target==Kind::song) {
        std::vector<navidrome::Collection> songs(1);
        songs.front().append(navidrome::origin(view.connection),std::move(selected));
        addCatalogTracks(std::move(songs),false);
        return;
    }

    // Resolve collections in the background. Make a single change to the
    // playlist only after every lookup succeeds and this picker is still open.
    const auto request=++browseId_;
    view.importing=0;
    view.importTotal=0;
    view.loading=true;
    view.notice.clear();
    imports_.catalogCollections(view.connection,view.location.library,std::move(selected),[this,request](int count,int total) {
        if (request!=browseId_ || panel_!=Panel::picker || !picker_.catalog) return;
        picker_.catalog->importing=count;
        picker_.catalog->importTotal=total;
        refreshSurface(floating_.window!=nullptr);
    },[this,request](navidrome::CollectionBatch batch) {
        if (request!=browseId_ || panel_!=Panel::picker || !picker_.catalog) return;
        auto& v=*picker_.catalog;
        v.importing=-1;
        v.loading=false;
        if (!batch.error.empty()) {
            v.notice=std::move(batch.error);
            refresh();
            return;
        }
        addCatalogTracks(std::move(batch.collections),true);
    });
    refresh();
}

void App::addCatalogTracks(std::vector<navidrome::Collection> selections,bool grouped) {
    auto& view=*picker_.catalog;
    auto warn=[&](const wchar_t* text) {view.notice=text;refresh();};
    auto* destination=lib_.find(picker_.destination);
    if (picker_.destination && !destination) return warn(L"目标专辑已不存在");
    if (!destination && !grouped) destination=lib_.find(lib_.defaultId);
    const bool separate=grouped && !destination;
    const bool albums=view.location.kind==Kind::album || view.location.kind==Kind::albums ||
                      view.location.kind==Kind::artist;
    int skipped=0,added=0;
    Row first;
    auto append=[&](Playlist& list,std::vector<Track> tracks) {
        const int before=list.size();
        const int index=list.appendRemote(std::move(tracks));
        if (index<0) return;
        list.expanded=true;
        added+=list.size()-before;
        if (!first.group) first={list.id,index};
    };
    std::vector<Track> merged;
    if (!separate && selections.size()>1) {
        size_t total=0;
        for (const auto& selection:selections) total+=selection.tracks.size();
        merged.reserve(total);
    }
    for (auto& selection:selections) {
        skipped+=selection.skipped;
        auto& tracks=selection.tracks;
        if (tracks.empty()) continue;
        if (!separate) {
            if (destination && destination->formats.active())
                skipped+=int(std::erase_if(tracks,[&](const Track& t){return !destination->formats.allows(t.path);}));
            if (selections.size()==1) merged=std::move(tracks);
            else merged.insert(merged.end(),std::make_move_iterator(tracks.begin()),std::make_move_iterator(tracks.end()));
            continue;
        }
        // Only albums imported by older versions lack a collection key. Never
        // conflate a self-titled album with the artist or library containing it.
        auto match=std::find_if(lib_.groups.begin(),lib_.groups.end(),[&](const Playlist& list) {
            return !selection.key.empty() && list.catalogKey==selection.key;
        });
        Playlist* target=match==lib_.groups.end()?nullptr:&*match;
        if (!target && albums) for (auto& list:lib_.groups) {
            if (!list.catalogKey.empty() || list.name!=selection.name || list.id==lib_.defaultId) continue;
            auto matches=[&](const Track& song){return song.path==tracks.front().path;};
            if (std::any_of(list.items.begin(),list.items.end(),matches) ||
                std::any_of(list.filteredOut.begin(),list.filteredOut.end(),[&](const auto& h){return matches(h.track);})) {
                target=&list;
                break;
            }
        }
        if (!target) target=&lib_.create(std::move(selection.name));
        target->catalogKey=std::move(selection.key);
        append(*target,std::move(tracks));
    }
    // Merge a batch for an existing destination in one sort and deduplication pass.
    if (!merged.empty()) append(destination?*destination:lib_.defaultAlbum(),std::move(merged));
    if (!first.group) return warn(L"没有支持且符合过滤条件的单曲");
    lib_.targetId=first.group;
    ++importSerial_;
    openPanel(Panel::none);
    rebuild();
    if (grouped) reveal(rowIndex({first.group}));
    else playGroup(first.group,first.track);
    if (grouped || skipped) {
        auto text=added?L"已添加 "+std::to_wstring(added)+L" 首单曲":std::wstring(L"单曲已在专辑中");
        if (skipped) text+=L"，跳过 "+std::to_wstring(skipped)+L" 首";
        toast(text);
    }
    SetTimer(window_,cacheTimer,900,nullptr);
    refresh();
}

void App::loadCatalog(Location target,bool push) {
    auto& view=*picker_.catalog;
    endCatalogEdit(false);
    const auto& old=view.location;
    const bool sameList=!push && target.paged() && target.kind==old.kind &&
        target.library==old.library && target.query==old.query;
    if (!sameList) view.otherPages.clear();
    else if (!view.selected.empty()) {
        auto& keep=view.otherPages[old.offset];
        for (int index:view.selected) keep.push_back(std::move(view.page.rows[index]));
    }
    if (push) {
        view.location.scroll=picker_.scroll;
        view.history.push_back(std::move(view.location));
    }
    view.location=std::move(target);
    view.selected.clear();
    view.anchor=-1;
    view.page={};
    view.notice.clear();
    view.loading=true;
    picker_.scroll=0;
    imports_.catalog(view.connection,view.location,[this,id=++browseId_](navidrome::Page page) {
        if (panel_!=Panel::picker || !picker_.catalog || id!=browseId_) return;
        auto& v=*picker_.catalog;
        v.loading=false;
        if (v.settings && page.error.empty()) {
            v.settings=false;
            if (v.remember) {
                if (navidrome::save(catalogProfile(),v.connection)) v.saved=true;
                else v.notice=L"已连接，无法保存登录信息";
            } else if (v.saved && !forgetProfile(catalogProfile(),v))
                v.notice=L"已连接，无法移除旧登录信息";
        }
        if (page.error.empty()) playbackConnection_=std::make_shared<navidrome::Connection>(v.connection);
        v.page=std::move(page);
        if (v.page.error.empty()) {
            v.location.total=v.page.total;
            // Row numbers may shift after a server rescan. Never transfer a
            // check mark to a different album or song in the same slot.
            auto saved=v.otherPages.extract(v.location.offset);
            if (saved) {
                std::set<std::wstring> ids;
                for (auto& entry:saved.mapped()) ids.insert(std::move(entry.id));
                for (int i=0;i<int(v.page.rows.size());++i)
                    if (ids.erase(v.page.rows[i].id)) v.selected.insert(i);
                if (!ids.empty()) v.notice=L"目录已变化，部分选项已失效";
            }
        }
        if (v.location.cursor>=int(v.page.rows.size())) v.location.cursor=-1;
        picker_.scroll=std::clamp(v.location.scroll,0.f,picker_.range(ui_.browser));
        hover_=cursorHit();
        refreshSurface(floating_.window!=nullptr);
    });
    refresh();
}

void App::catalogEdit(int index) {
    auto& view=*picker_.catalog;
    if (view.loading) return;
    if (view.field==index && edit_) {SetFocus(edit_);return;}
    endCatalogEdit(true);
    const auto& c=view.connection;
    view.field=index;
    view.notice.clear();
    ui_.editBox=CatalogLayout{ui_.panel}.field(index);
    startEditor(index==CatalogView::address?c.url:index==CatalogView::user?c.user:
        index==CatalogView::secret?c.secret:index==CatalogView::search?view.location.query:
        std::to_wstring(1+view.location.offset/pageSize));
    refresh();
}

void App::endCatalogEdit(bool apply) {
    auto& v=*picker_.catalog;
    const auto field=v.field;
    if (!edit_) {v.field=-1;return;}
    // editorText preserves spaces and quotes in the password.
    if (apply && field>=0) {
        auto value=editorText();
        if (field==CatalogView::address || field==CatalogView::user) {
            auto& old=field==CatalogView::address?v.connection.url:v.connection.user;
            if (old!=value) {
                v.connection.secret.clear();
                old=std::move(value);
            }
        } else if (field==CatalogView::secret) v.connection.secret=std::move(value);
    }
    v.field=-1;
    closeEditor();
    SetFocus(panelHost());
}

void App::catalogClick(Hit hit) {
    if (hit.control==navOpen && picker_.mode==Picker::Mode::music && !picker_.catalog) {
        closeEditor();
        ++browseId_;
        imports_.cancelBrowse();
        auto& v=picker_.catalog.emplace();
        v.localScroll=picker_.scroll;
        picker_.scroll=0;
        v.saved=navidrome::load(catalogProfile(),v.connection);
        v.remember=v.saved;
        if (!v.saved && playbackConnection_) v.connection=*playbackConnection_;
        v.settings=!v.saved && !playbackConnection_;
        positionPopup();
        if (v.settings) {
            v.connection.url=L"http://127.0.0.1:4533";
            catalogEdit(CatalogView::address);
        } else loadCatalog({});
        return;
    }
    if (!picker_.catalog) return;
    auto& v=*picker_.catalog;
    auto& loc=v.location;
    if (v.importing>=0) return;
    if (hit.control==navLocal) {
        endCatalogEdit(false);
        ++browseId_;
        imports_.cancelBrowse();
        picker_.scroll=v.localScroll;
        picker_.catalog.reset();
        positionPopup();
        if (picker_.loading) navigate(picker_.folder);
        hover_=cursorHit();
        refresh();
        return;
    }
    if (hit.control==navField) {catalogEdit(hit.index);return;}
    endCatalogEdit(true);
    if (hit.control==navSettings) {
        ++browseId_;
        imports_.cancelBrowse();
        v.loading=false;
        v.history.clear();
        v.location={};
        v.selected.clear();
        v.otherPages.clear();
        v.anchor=-1;
        v.page={};
        v.notice.clear();
        v.settings=true;
        picker_.scroll=0;
        refresh();
        return;
    }
    if (v.settings) {
        if (v.loading) return;
        if (hit.control==navConnect) {
            if (!navidrome::validAddress(v.connection.url)) v.notice=L"请输入完整的 http:// 或 https:// 服务器地址";
            else if (v.connection.secret.empty()) v.notice=L"请输入密码或 API Key";
            else loadCatalog({});
        } else if (hit.control==navRemember) v.remember=!v.remember;
        else if (hit.control==navForget) {
            if (!forgetProfile(catalogProfile(),v)) v.notice=L"无法移除已保存的连接";
            else {
                playbackConnection_.reset();
                v.connection.secret.clear();
                v.notice.clear();
                v.page={};
            }
        }
        refresh();
        return;
    }
    if (hit.control==navSelect || hit.control==navClearSelection) {
        if (hit.control==navClearSelection) {
            v.otherPages.clear();
            v.selected.clear();
            v.anchor=-1;
        } else if (v.selected.size()==v.page.rows.size()) v.selected.clear();
        else pickerSelectAll();
        v.notice.clear();
        refresh();
    } else if (hit.control==navBack && !v.history.empty()) {
        auto target=std::move(v.history.back());
        v.history.pop_back();
        loadCatalog(std::move(target));
    } else if (hit.control==navReload) {
        loc.total=-1;
        loc.scroll=picker_.scroll;
        loadCatalog(loc);
    } else if (hit.control==navSection || hit.control==navClear) {
        const auto kind=hit.control==navClear?Kind::songs:sections[hit.index];
        Location target;
        if (kind!=Kind::libraries) {
            if (loc.library.empty()) return;
            target.library=loc.library;
            target.libraryName=loc.libraryName;
        }
        target.kind=kind;
        v.history.clear();
        if (kind!=Kind::libraries) v.history.emplace_back();
        loadCatalog(std::move(target));
    } else if (hit.control==browseInto && hit.index>=0 && hit.index<int(v.page.rows.size())) {
        const auto& entry=v.page.rows[hit.index];
        if (entry.target==Kind::song) return;
        loc.cursor=hit.index;
        Location target;
        target.kind=entry.target;
        if (entry.target==Kind::albums) {
            target.library=entry.id;
            target.libraryName=entry.title;
        } else {
            target.id=entry.id;
            target.name=entry.title;
            target.library=loc.library;
            target.libraryName=loc.libraryName;
        }
        loadCatalog(std::move(target),true);
    } else if (hit.control==navPage && canTurn(v,hit.index)) {
        if (!hit.index) {catalogEdit(CatalogView::pageNumber);return;}
        auto target=loc;
        target.offset=hit.index==-2?0:hit.index==2?lastOffset(v.page.total):loc.offset+hit.index*pageSize;
        target.scroll=0;
        target.cursor=-1;
        loadCatalog(std::move(target));
    }
}

void App::catalogKey(UINT code) {
    auto& v=*picker_.catalog;
    auto& loc=v.location;
    if (v.importing>=0) {
        if (code==VK_ESCAPE) cancelPopup();
        return;
    }
    if (code==VK_ESCAPE) {
        if (edit_) {endCatalogEdit(false);refresh();}
        else if (v.settings || v.history.empty()) catalogClick({navLocal});
        else catalogClick({navBack});
        return;
    }
    if (code==VK_TAB && v.settings) {
        int next=v.field<0?0:(v.field+(GetKeyState(VK_SHIFT)<0?2:1))%3;
        catalogEdit(next);
        return;
    }
    if (v.settings) {
        if (code==VK_RETURN) {
            if (v.field==CatalogView::address || v.field==CatalogView::user) catalogEdit(v.field+1);
            else catalogClick({navConnect});
        }
        return;
    }
    if (code==VK_RETURN && edit_) {
        const int field=v.field;
        auto value=editorText();
        endCatalogEdit(false);
        if (field==CatalogView::search) {
            Location target;
            target.kind=Kind::songs;
            target.library=loc.library;
            target.libraryName=loc.libraryName;
            target.query=std::move(value);
            const bool replace=!loc.query.empty();
            loadCatalog(std::move(target),!replace);
        } else if (field==CatalogView::pageNumber) {
            const auto number=wcstoul(value.c_str(),nullptr,10);
            if (value.find_first_not_of(L"0123456789")!=value.npos || number<1 ||
                number>unsigned(INT_MAX/pageSize) ||
                (loc.total>=0 && number>unsigned(1+lastOffset(loc.total)/pageSize))) {
                v.notice=L"页码超出范围";
                refresh();
                return;
            }
            auto target=loc;
            target.offset=(int(number)-1)*pageSize;
            target.scroll=0;
            target.cursor=-1;
            loadCatalog(std::move(target));
        }
    } else if (code==VK_BACK || code==VK_LEFT) catalogClick({navBack});
    else if (code==VK_F5) catalogClick({navReload});
    else if (code=='F' && GetKeyState(VK_CONTROL)<0 && !loc.library.empty()) catalogEdit(CatalogView::search);
    else if (code=='A' && GetKeyState(VK_CONTROL)<0 && !edit_) {pickerSelectAll();refresh();}
    else if (code==VK_RETURN && v.selectable()) {
        if (v.otherPages.empty() && v.selected.size()==1 && v.page.rows[*v.selected.begin()].target!=Kind::song)
            catalogClick({browseInto,*v.selected.begin()});
        else choosePaths();
    } else if (code==VK_RETURN || code==VK_RIGHT) catalogClick({browseInto,loc.cursor});
    else if (code==VK_PRIOR || code==VK_NEXT) catalogClick({navPage,code==VK_PRIOR?-1:1});
    else if ((code==VK_UP || code==VK_DOWN || code==VK_HOME || code==VK_END) && !v.page.rows.empty()) {
        int last=int(v.page.rows.size())-1;
        loc.cursor=code==VK_HOME?0:code==VK_END?last:std::clamp(loc.cursor+(code==VK_DOWN?1:-1),0,last);
        if (v.selectable()) pickerSelect(loc.cursor,GetKeyState(VK_SHIFT)<0,false);
        auto top=loc.cursor*Picker::rowHeight;
        picker_.scroll=std::clamp(picker_.scroll,top+Picker::rowHeight-ui_.browser.height(),top);
        refresh();
    }
}

Hit App::catalogHit(Point p) const {
    const auto& v=*picker_.catalog;
    const CatalogLayout ui{ui_.panel};
    if (!v.settings && ui_.cancelBtn.contains(p)) return {cancel};
    if (v.importing>=0) return {panelBody};
    if (ui.local().contains(p)) return {navLocal};
    if (v.settings) {
        if (!v.loading) {
            for (int i=0;i<3;++i) if (ui.field(i).contains(p)) return {navField,i};
            if (ui.remember().contains(p)) return {navRemember};
            if (ui.connect().contains(p)) return {navConnect};
            if (v.saved && ui.forget().contains(p)) return {navForget};
        }
        return {panelBody};
    }
    if (ui.settings().contains(p)) return {navSettings};
    if (v.selectable()) {
        if (!v.otherPages.empty() && ui.clearSelection().contains(p)) return {navClearSelection};
        if (ui.select().contains(p)) return {navSelect};
        if (ui_.acceptBtn.contains(p)) return {accept};
        if (v.location.kind==Kind::album && ui_.currentBtn.contains(p)) return {browseCurrent};
    }
    if (!v.history.empty() && ui.back().contains(p)) return {navBack};
    if (!v.loading && ui.reload().contains(p)) return {navReload};
    if (!v.loading && !v.location.library.empty() && ui.field(CatalogView::search).contains(p)) {
        if (!v.location.query.empty() && !edit_ && p.x>ui.field(CatalogView::search).right-32)
            return {navClear};
        return {navField,CatalogView::search};
    }
    for (int i=0;i<4;++i)
        if ((!i || !v.location.library.empty()) && ui.section(i).contains(p)) return {navSection,i};
    for (auto step:jumps) if (ui.jump(step).contains(p) && canTurn(v,step)) return {navPage,step};
    const auto b=ui_.browser;
    if (b.contains(p)) {
        if (p.x>b.right-13 && picker_.range(b)>0) return {browseScroll};
        int index=int((p.y-b.top+picker_.scroll)/Picker::rowHeight);
        if (index>=0 && index<int(v.page.rows.size())) {
            if (v.page.rows[index].target!=Kind::song && p.x>b.right-55)
                return {browseInto,index};
            return {browseEntry,index};
        }
    }
    return {panelBody};
}

void App::drawCatalog() {
    const auto& t=palette();
    const auto& v=*picker_.catalog;
    const auto& loc=v.location;
    const auto& c=v.connection;
    const auto r=ui_.panel,b=ui_.browser;
    const CatalogLayout ui{r};
    const auto center=Align::center,right=Align::right;
    auto button=[&](Rect a,Hit hit,std::wstring_view label,bool enabled=true) {
        const bool hot=enabled && hover_==hit;
        if (hot || enabled) g_.fill(a,hot?t.light:t.hover,8);
        g_.text(label,a,13,!enabled?t.rail:hot?t.accent:t.ink,500,center);
    };
    button(ui.local(),{navLocal},L"返回本地文件",v.importing<0);
    auto badge=box(r.left+149,r.top+28,44,22);
    g_.fill(badge,t.light,6);
    g_.text(L"云端",badge,12,t.accent,600,center);
    if (v.settings) {
        const auto& note=!v.notice.empty()?v.notice:v.page.error;
        const auto first=ui.field(0);
        g_.text(L"连接音乐库",{first.left,r.top+71,first.right,r.top+106},21,t.ink,600);
        g_.text(L"输入用户名和密码，使用 API Key 时留空用户名",
            {first.left,r.top+105,ui.forget().left,r.top+137},13,t.secondary);
        if (v.saved) button(ui.forget(),{navForget},L"忘记连接");
        const std::wstring_view labels[]{L"服务器地址",L"用户名",L"密码或 API Key"};
        for (int i=0;i<3;++i) {
            auto rect=ui.field(i);
            g_.text(labels[i],{rect.left,rect.top-23,rect.right,rect.top-1},13,t.ink,500);
            g_.fill(rect,t.hover,8);
            if (v.field==i || hover_==Hit{navField,i}) g_.outline(rect,t.accent,8);
            if (v.field!=i) {
                std::wstring value=i==0?c.url:i==1?c.user:c.secret.empty()?L"":L"••••••••";
                g_.text(value,rect.inset(8),14,t.ink);
            }
        }
        auto hint=Rect{first.left,r.top+361,first.right,r.top+397};
        if (!note.empty()) g_.text(note,hint,13,t.error());
        else g_.text(L"添加后在线播放，连接远程服务器请使用 HTTPS。",hint,13,t.secondary);
        auto check=ui.remember(),mark=box(check.left+9,check.cy(),16,16);
        if (v.remember) {
            g_.fill(mark,t.accent,4);
            g_.path({{mark.cx()-4,mark.cy()},{mark.cx()-1,mark.cy()+3},{mark.cx()+4,mark.cy()-3}},onAccent(),1.7f);
        } else g_.outline(mark,hover_.control==navRemember?t.accent:t.secondary,4,1.3f);
        g_.text(L"记住连接",{check.left+25,check.top,check.right,check.bottom},13,t.ink);
        auto confirm=ui.connect();
        g_.fill(confirm,v.loading?t.rail:hover_.control==navConnect?t.hot:t.accent,9);
        g_.text(v.loading?L"正在连接…":L"连接",confirm,14,onAccent(),600,center);
        return;
    }
    button(ui.settings(),{navSettings},L"连接设置",v.importing<0);
    g_.text(c.url,{badge.right+12,r.top+10,ui.settings().left-8,r.top+46},13,t.secondary);
    auto back=ui.back();
    if (hover_.control==navBack) g_.fill(back,t.light,7);
    g_.path({{back.cx()+3,back.cy()-6},{back.cx()-3,back.cy()},{back.cx()+3,back.cy()+6}},
            v.history.empty()?t.rail:t.ink,1.8f);
    auto reload=ui.reload();
    if (hover_.control==navReload) g_.fill(reload,t.hover,7);
    g_.icon(Icon::refresh,reload.cx(),reload.cy(),17,t.secondary);
    std::wstring path=loc.library.empty()?L"选择音乐库":loc.libraryName;
    if (loc.kind==Kind::artist) path+=L"  /  歌手";
    if (loc.kind==Kind::album) path+=L"  /  专辑";
    if (!loc.name.empty()) path+=L"  /  "+loc.name;
    if (!loc.query.empty()) path+=L"  /  搜索结果";
    g_.text(path,{back.right+8,back.top,reload.left-5,back.bottom},15,t.ink,600);
    if (!loc.library.empty()) {
        auto search=ui.field(CatalogView::search);
        g_.fill(search,t.hover,8);
        if (v.field==CatalogView::search) g_.outline(search,t.accent,8);
        else {
            g_.icon(Icon::search,search.left+17,search.cy(),15,t.secondary);
            g_.text(loc.query.empty()?L"搜索库中单曲":loc.query,
                {search.left+33,search.top,search.right-32,search.bottom},13,loc.query.empty()?t.secondary:t.ink);
            if (!loc.query.empty()) g_.icon(Icon::close,search.right-16,search.cy(),14,t.secondary);
        }
    }
    const bool byArtist=loc.kind==Kind::artist || loc.kind==Kind::artists ||
        (loc.kind==Kind::album && !v.history.empty() && v.history.back().kind==Kind::artist);
    const int section=loc.library.empty()?0:loc.kind==Kind::songs?3:byArtist?2:1;
    for (int i=0;i<4;++i) {
        auto a=ui.section(i);
        const bool selected=i==section;
        const auto ink=i && loc.library.empty()?t.rail:selected?t.accent:t.ink;
        if (selected || hover_==Hit{navSection,i}) g_.fill(a,selected?t.light:t.hover,8);
        g_.icon(sectionIcons[i],a.left+18,a.cy(),17,ink);
        g_.text(sectionNames[i],{a.left+36,a.top,a.right-6,a.bottom},14,ink,selected?600:500);
    }
    g_.line({b.left-8,b.top+3},{b.left-8,b.bottom-3},t.rail,1);
    const auto& rows=v.page.rows;
    const bool selecting=v.selectable(),importing=v.importing>=0;
    const bool songs=loc.kind==Kind::songs || loc.kind==Kind::album;
    const auto unit=loc.kind==Kind::libraries?L" 个音乐库":loc.kind==Kind::artists?L" 位歌手":
                    songs?L" 首单曲":L" 张专辑";
    if (selecting) {
        const auto all=ui.select();
        const auto hint=loc.kind==Kind::libraries?L"双击音乐库进入":loc.kind==Kind::artists?L"双击歌手进入":
                        songs?L"双击单曲播放":L"双击专辑进入";
        if (!v.otherPages.empty()) button(ui.clearSelection(),{navClearSelection},L"清空已选",!importing);
        else g_.text(hint,{all.left,all.top-36,all.right,all.top-8},12,t.secondary,400,center);
        button(all,{navSelect},v.selected.size()==rows.size()?L"取消本页全选":L"全选本页",!importing);
        if (loc.kind==Kind::album) {
            if (hover_.control==browseCurrent) g_.fill(ui_.currentBtn,t.light,8);
            g_.text(L"选当前专辑",ui_.currentBtn,13,t.accent,600,center);
        }
    }
    drawPopupButtons(importing?L"读取中…":L"确认选择",false,selecting && !importing);
    if (rows.empty()) {
        const auto msg=v.loading?L"正在读取目录…":!v.page.error.empty()?v.page.error:
            loc.offset?L"本页没有曲目，可返回首页":!loc.query.empty()?L"没有找到匹配的单曲":L"此目录为空";
        g_.text(msg,b,14,v.page.error.empty()?t.secondary:t.error(),400,center);
    }
    g_.clip(b);
    for (int i=int(picker_.scroll/Picker::rowHeight);i<int(rows.size());++i) {
        float y=b.top+(i+.5f)*Picker::rowHeight-picker_.scroll;
        if (y-Picker::rowHeight/2>=b.bottom) break;
        auto row=box(b.cx()-6,y,b.width()-14,Picker::rowHeight-2);
        const auto& item=rows[i];
        const bool song=item.target==Kind::song,selected=v.selected.contains(i);
        if (selected || hover_==Hit{browseEntry,i} || hover_==Hit{browseInto,i})
            g_.fill(row,selected?t.light:t.hover,7);
        drawPickerCheck(row,selected);
        const float x=row.left;
        if (song) {
            g_.text(std::to_wstring(loc.offset+i+1),{x+29,row.top,x+76,row.bottom},12,t.secondary,400,right);
            g_.text(item.title,{x+87,row.top,x+262,row.bottom},13,selected?t.accent:t.ink,500);
            g_.text(item.artist,{x+270,row.top,x+376,row.bottom},13,t.secondary);
            g_.text(item.album,{x+383,row.top,row.right-65,row.bottom},13,t.secondary);
        } else {
            auto icon=item.target==Kind::albums?Icon::folder:item.target==Kind::artist?Icon::artist:Icon::album;
            const float iconX=x+42;
            g_.icon(icon,iconX,y,17,t.accent);
            g_.text(item.title,{iconX+16,row.top,item.artist.empty()?row.right-130:x+300,row.bottom},
                    14,selected?t.accent:t.ink,500);
            g_.text(item.artist,{x+311,row.top,row.right-125,row.bottom},13,t.secondary);
            g_.icon(Icon::chevron,row.right-18,y,15,hover_==Hit{browseInto,i}?t.accent:t.secondary);
        }
        const float end=row.right-(song?9.f:32.f);
        g_.text(item.info,{end-93,row.top,end,row.bottom},12,t.secondary,400,right);
    }
    g_.unclip();
    if (picker_.range(b)>0) {
        auto thumb=picker_.thumb(b);
        g_.fill(box(thumb.cx(),thumb.cy(),5,thumb.height()),t.rail,3);
    }
    std::wstring status=v.notice;
    if (importing) {
        status=v.importTotal?L"正在读取专辑  "+std::to_wstring(v.importing)+L" / "+std::to_wstring(v.importTotal):
                             L"正在查找专辑…  已找到 "+std::to_wstring(v.importing)+L" 张";
        status+=L"    取消后不会添加曲目";
    }
    if (status.empty() && !v.loading && v.page.error.empty()) {
        if (v.page.total>=0) status=L"共 "+std::to_wstring(v.page.total)+unit;
        else if (!rows.empty()) status=L"第 "+std::to_wstring(loc.offset+1)+L" – "+std::to_wstring(loc.offset+rows.size())+unit;
    }
    if (selecting && !importing && v.notice.empty()) {
        if (auto count=v.selectedCount()) {
            status+=v.otherPages.empty()?L"   ·   已选 ":L"   ·   跨页已选 ";
            status+=std::to_wstring(count)+unit;
        }
        const auto* dest=lib_.find(picker_.destination);
        if (dest) status+=L"   ·   作为单曲加入「"+dest->name+L"」";
        else if (loc.kind==Kind::libraries) status+=L"   ·   每个音乐库建一个集合";
        else if (loc.kind==Kind::artists) status+=L"   ·   每位歌手建一个集合";
        else if (!songs) status+=L"   ·   每张专辑单独添加";
        else status+=L"   ·   单曲加入"+defaultAlbumLabel();
    }
    g_.text(status,{b.left+6,b.bottom+1,b.right,r.bottom-60},13,
            !v.notice.empty()?t.error():importing?t.accent:t.secondary);
    if (loc.paged()) {
        for (auto step:jumps) {
            if (step) {
                auto label=step==-2?L"首页":step==-1?L"上一页":step==1?L"下一页":L"末页";
                button(ui.jump(step),{navPage,step},label,canTurn(v,step));
            } else if (v.field!=CatalogView::pageNumber) {
                auto text=std::to_wstring(loc.offset/pageSize+1);
                if (loc.total>0) text+=L" / "+std::to_wstring(lastOffset(loc.total)/pageSize+1);
                else text=L"第 "+text+L" 页";
                g_.text(text,ui.jump(0),13,t.accent,600,center);
            } else g_.fill(ui.jump(0),t.hover,7);
        }
    }
}
