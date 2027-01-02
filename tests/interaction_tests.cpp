// Regression cases exercising the same window procedures as the portable app.
#include "app.h"
#include "test_keys.h"
#include "eq_curve.h"
#include "wave.h"
#include "cover_fixture.h"
#include <winrt/base.h>
#include <shellapi.h>
#include <mferror.h>
#include <cmath>
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>

namespace fs=std::filesystem;
using C=Control;

static void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class ViewTest {
    HWND window;
    App app;
    Library& lib=app.lib_;
    Layout& ui=app.ui_;
    int a,b;

    static Point center(Rect r) {return {r.cx(),r.cy()};}
    Point position(Row row) {
        const int index=app.rowIndex(row);
        require(index>=0,"row missing");
        auto r=ui.row(index,app.scroll_);
        return {r.left+80,r.cy()};
    }
    void mouse(UINT msg,Point p,bool floating=false) {
        const auto scale=floating?app.floating_.scale:app.scale_;
        if (floating) {p.x-=ui.panel.left;p.y-=ui.panel.top;}
        const auto pixel=MAKELPARAM(std::lround(p.x*scale),std::lround(p.y*scale));
        SendMessageW(floating?app.panelHost():window,msg,msg==WM_LBUTTONUP?0:MK_LBUTTON,pixel);
    }
    void click(Point p,bool twice=false) {
        mouse(twice?WM_LBUTTONDBLCLK:WM_LBUTTONDOWN,p);
        mouse(WM_LBUTTONUP,p);
    }
    template<class F> void wait(F done,std::source_location caller=std::source_location::current()) {
        const auto limit=GetTickCount64()+5000;
        while (!done()) {
            if (GetTickCount64()>=limit)
                throw std::runtime_error("interaction timeout at line "+std::to_string(caller.line()));
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(3);
        }
    }
    void select(int id) {
        app.activatePlaylist(id);
        app.updateRows();
    }
public:
    ViewTest(HWND hwnd,const fs::path& dir):window(hwnd),app(hwnd) {
        app.statePath_=dir/L"isolated.playlist";
        lib.volume=0;
        lib.session.showLyrics=false;
        auto album=[&](std::wstring name) {
            auto& list=lib.create(name);
            for (int i=0;i<3;++i) {
                const auto path=dir/(name+std::to_wstring(i)+L".wav");
                makeWave(path);
                auto& item=list.items.emplace_back();
                item.path=path;
                item.duration=8;
                item.cached=item.coverKnown=true;
                item.setAlbum(name);
            }
            list.select(0);
            return list.id;
        };
        a=album(L"A");b=album(L"B");
        lib.activate(a);
        lib.userPresets={{L"Alpha",presets[2].gains},{L"Beta",presets[3].gains}};
        lib.gains=lib.userPresets[0].gains;
        lib.selectedPreset=0;
        lib.find(b)->savedPlayback=PlaybackSettings{1.,lib.userPresets[1].gains,1};
        SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        SetWindowPos(window,nullptr,0,0,std::lround(856*app.scale_),std::lround(584*app.scale_),
                     SWP_NOACTIVATE|SWP_NOZORDER);
        app.updateRows();
    }
    ~ViewTest() {
        if (IsWindow(window)) SetWindowLongPtrW(window,GWLP_USERDATA,0);
    }
    void trayBehavior() {
        // Run the real window procedure off screen and keep Explorer untouched.
        static std::vector<DWORD> actions;
        actions.clear();
        app.trayNotify_=[](HWND target,HICON icon,DWORD operation) {
            require(IsWindow(target) && (operation==NIM_DELETE || icon),"valid notification icon and owner");
            actions.push_back(operation);
            return true;
        };
        SetWindowPos(window,nullptr,GetSystemMetrics(SM_XVIRTUALSCREEN)-2500,0,0,0,
                     SWP_NOZORDER|SWP_NOSIZE|SWP_NOACTIVATE|SWP_SHOWWINDOW);
        app.playGroup(a,0);
        wait([&]{return !app.opening_;});
        require(app.playing() && app.spectrumRunning_,"visuals before tray hide");
        const auto request=app.player_.requestId();
        click(center(ui[C::close]));
        require(actions==std::vector<DWORD>{NIM_ADD} && app.inTray_ && GetPropW(window,L"MyMusic.InTray") &&
                !IsWindowVisible(window) &&
                !IsIconic(window) && app.playing() && !app.clockPeriod_ && !app.spectrumRunning_,
                "close hides the window and its taskbar button without interrupting playback");
        app.click({C::close});
        app.syncSpectrum();
        require(actions.size()==1 && !app.spectrumRunning_,"repeated hide keeps one tray icon and no animation");
        SendMessageW(window,RegisterWindowMessageW(L"TaskbarCreated"),0,0);
        require(actions.back()==NIM_MODIFY && app.inTray_,"restore icon after Explorer restarts");
        SendMessageW(window,App::trayMessage,0,MAKELPARAM(NIN_SELECT,1));
        require(IsWindowVisible(window) && !app.inTray_ && !GetPropW(window,L"MyMusic.InTray") && actions.back()==NIM_DELETE &&
                app.spectrumRunning_ && app.player_.requestId()==request,"tray click restores existing playback");
        const auto count=actions.size();
        click(center(ui[C::minimize]));
        require(IsIconic(window) && IsWindowVisible(window) && !app.inTray_ && actions.size()==count,
                "minimize keeps a taskbar button and creates no tray icon");
        ShowWindow(window,SW_RESTORE);
        app.click({C::close});
        app.launches_.push_back({});
        SendMessageW(window,App::openLaunch,0,0);
        require(IsWindowVisible(window) && !app.inTray_ && app.player_.requestId()==request,
                "launching again restores a player hidden in the tray");
        app.windowMenu({12,40});
        const auto& options=app.popup_.options;
        require(options.size()>=2 && options.back().action==Action::exitPlayer &&
                options[options.size()-2].action==Action::close,"separate hide and exit menu commands");
        app.runOption(int(options.size())-2);
        require(!IsWindowVisible(window) && app.inTray_,"caption menu hides to tray");
        SendMessageW(window,App::trayMessage,0,MAKELPARAM(NIN_KEYSELECT,1));
        require(IsWindowVisible(window) && !app.inTray_,"keyboard tray activation restores window");
        app.click({C::close});
        app.openPanel(Panel::rate);
        const auto panel=app.floating_.window;
        require(panel && !IsWindowVisible(panel),"a floating panel cannot surface while hidden");
        SetWindowPos(panel,nullptr,GetSystemMetrics(SM_XVIRTUALSCREEN)-1800,0,0,0,
                     SWP_NOZORDER|SWP_NOSIZE|SWP_NOACTIVATE);
        app.restorePlayer();
        require(IsWindowVisible(panel),"restore the floating settings window");
        app.click({C::close});
        require(!IsWindowVisible(window) && !IsWindowVisible(panel),"hide owned settings with the player");
        app.restorePlayer();
        require(IsWindowVisible(panel) && app.floating_.window==panel,"preserve the original settings panel");
        SendMessageW(panel,WM_CLOSE,0,0);
        require(IsWindowVisible(window) && !app.inTray_ && !IsWindow(panel),"closing settings keeps the player visible");
        app.trayNotify_=[](HWND,HICON,DWORD) {return false;};
        app.click({C::close});
        require(IsWindowVisible(window) && IsIconic(window) && !app.inTray_ && app.playing(),
                "notification area failure leaves the player accessible");
        app.stop();
    }
    void albumFormats(const fs::path& dir) {
        const auto folder=dir/L"导入";
        fs::create_directories(folder/L"子目录");
        const auto wav=folder/L"可选.WAV",mp3=folder/L"过滤.mp3",other=folder/L"子目录"/L"另一个.wav";
        makeWave(wav);
        makeWave(other);
        std::ofstream(mp3)<<"fixture";
        auto id=lib.create(L"过滤测试").id;
        auto album=lib.find(id);
        app.updateRows();
        auto open=[&] {
            app.click({C::groupMore,app.rowIndex({id})});
            const auto& options=app.popup_.options;
            int i=0;
            while (i<int(options.size()) && options[i].action!=Action::filterFormats) ++i;
            require(i<int(options.size()),"album format command");
            app.runOption(i);
            require(app.panel_==Panel::formats,"album format panel");
        };
        auto toggle=[&](int index){app.click({C::formatChoice,index});};
        open();
        const auto host=app.floating_.window;
        const auto empty=ui.panel;
        require(host && empty.width()<620 && empty.height()<300,"empty album needs only the source and archive rows");
        auto resizePlayer=[&](int w,int h) {
            SetWindowPos(window,nullptr,0,0,std::lround(w*app.scale_),std::lround(h*app.scale_),
                         SWP_NOMOVE|SWP_NOACTIVATE|SWP_NOZORDER);
            require(host==app.floating_.window && ui.panel.width()==empty.width() && ui.panel.height()==empty.height(),
                    "resizing the player keeps the file filter at its own size");
        };
        resizePlayer(780,520);
        resizePlayer(856,584);
        require(!app.popup_.formats.blocked,"default all formats");
        toggle(7);
        require(!app.popup_.formats.blocked,"absent extensions have no filter control");
        const auto flac=dir/L"单曲.flac",ape=dir/L"单曲.ape";
        std::ofstream(flac)<<"fixture";
        std::ofstream(ape)<<"fixture";
        app.click({C::sourceAdd});
        require(app.picker_.sourcePicker(),"add source opens the music picker");
        app.finishSourcePicker({flac,ape});
        wait([&]{return !app.popup_.previewPending;});
        require(app.popup_.sources.size()==2 && !album->size(),"preview sources without changing the album");
        require(ui.panel.height()==empty.height()+72 && ui.panel.width()==empty.width(),
                "second source and detected lossless group each add one row");
        RECT native{};
        require(GetWindowRect(app.floating_.window,&native) &&
                native.bottom-native.top==std::lround(ui.panel.height()*app.floating_.scale),
                "the floating window follows the completed preview");
        toggle(1);
        require(app.popup_.formats.blocked==ImportFilter::all,"clear all formats");
        float y=ui.panel.top+48;
        while (y<ui.panel.bottom && app.formatHit({ui.panel.left+72,y})!=Hit{C::formatChoice,6}) ++y;
        require(y<ui.panel.bottom,"lossless formats appear after adding the files");
        const auto group=Point{ui.panel.left+72,y+14};
        mouse(WM_LBUTTONDOWN,group,true);
        mouse(WM_LBUTTONUP,group,true);
        require(app.popup_.formats.allows(L"a.ape") && app.popup_.formats.allows(L"a.flac"),
                "enable lossless group");
        require(!app.popup_.showFormatFocus,"mouse clicks do not draw a keyboard focus ring");
        sendTestKey(app.panelHost(),VK_RIGHT);
        require(app.popup_.showFormatFocus && app.popup_.highlight==7,"keyboard navigation starts at the clicked group");
        sendTestKey(app.panelHost(),VK_LEFT);
        require(app.popup_.showFormatFocus && app.popup_.highlight==6,"keyboard returns to the group");
        for (float x:{210.f,293.f,330.f}) {
            mouse(WM_MOUSEMOVE,{ui.panel.left+x,group.y},true);
            require(!app.popup_.showFormatFocus,"floating panel mouse navigation suppresses stale keyboard focus");
        }
        require(app.hover_==Hit{C::formatChoice,8},"floating panel hovers only the APE button");
        toggle(7);
        require(app.popup_.formats.allows(L"a.ape") && !app.popup_.formats.allows(L"a.flac"),
                "individual format inside group");
        app.click({C::sourceRemove,1});
        wait([&]{return !app.popup_.previewPending;});
        require(ui.panel.height()==empty.height()+36,"removing the second source contracts the floating window");
        app.click({C::sourceRemove,0});
        wait([&]{return !app.popup_.previewPending;});
        require(ui.panel.height()==empty.height(),"removing the last format group reclaims the remaining space");
        app.popupKey(VK_ESCAPE);
        require(!album->formats.blocked && !album->hasSources(),"cancel discards sources and filters");
        album->append({mp3,wav});
        app.updateRows();
        open();
        toggle(1);
        toggle(10);
        app.click({C::accept});
        require(album->formats.allows(wav) && !album->formats.allows(mp3) && !lib.find(a)->formats.blocked,
                "format selection belongs to one album");
        album->clear();
        app.rebuild();
        app.add({mp3},id);
        app.add({mp3},id,App::ImportSource::drop);
        require(!album->size() && !app.player_.active(),"blocked single or drop cannot start playback");
        app.choose(false,id);
        app.navigate(folder);
        wait([&]{return !app.picker_.loading;});
        require(app.picker_.entries.size()==2 && app.picker_.entries[0].folder &&
                app.picker_.entries[1].path==wav,"file picker filters files but keeps folders");
        app.cancelPopup();
        lib.recursive=true;
        app.add({folder},id);
        wait([&]{return !app.adding_.contains(id);});
        require(album->size()==2 && !app.player_.active(),"recursive folder respects filter without autoplay");
        app.add({mp3,wav},id,App::ImportSource::drop);
        require(lib.current() && lib.current()->path==wav && app.playing() && album->size()==2,
                "a rejected file before a known song does not suppress playback");
        app.stop();
        select(id);
        const auto marked=ui.trackNumber.right;
        require(album->hasFilteredFiles() && marked>0,"blocked folder files mark an active album");
        require(fs::remove(mp3),"remove the blocked fixture");
        app.refreshGroup(id);
        wait([&]{return !app.refreshing_.contains(id);});
        require(!album->hasFilteredFiles() && album->size()==2 && ui.trackNumber.right==marked,
                "removing the filter mark leaves the ordinal link in place");
        std::ofstream(mp3)<<"fixture";
        app.refreshGroup(id);
        wait([&]{return !app.refreshing_.contains(id);});
        require(album->hasFilteredFiles() && ui.trackNumber.right==marked && album->size()==2,
                "first blocked file restores the mark without shifting the ordinal link");
        open();
        require(app.popup_.formatCounts[0]==1 && app.popup_.formatCounts[5]==2,
                "album file counts include filtered folder files before their first import");
        toggle(0);
        app.popupKey(VK_RETURN);
        wait([&]{return album->size()==3;});
        require(!album->formats.blocked && !app.player_.active(),"allowing format rescans linked folders");
        select(id);
        for (int i=0;i<album->size();++i) if (album->items[i].path==mp3) album->select(i);
        app.playback_.seconds=2.;
        open();
        toggle(3);
        app.click({C::accept});
        require(album->size()==2 && lib.current() && lib.current()->path!=mp3 &&
                !app.playing() && !app.playback_.seconds,"filter out the paused song without starting playback");
        app.playGroup(id,0);
        auto current=lib.current()->path;
        const auto request=app.player_.requestId();
        open();
        toggle(0);
        app.click({C::accept});
        require(album->size()==3 && lib.current()->path==current && app.playing() &&
                request==app.player_.requestId(),"restoring hidden songs does not interrupt the current song");
        open();
        toggle(1);
        app.click({C::accept});
        require(!album->size() && !app.playing() && !lib.current() && !app.player_.active(),
                "filter all songs immediately removes them from playback");
        const auto added=folder/L"新增.wav";
        makeWave(added);
        app.refreshGroup(id);
        wait([&]{return !app.refreshing_.contains(id);});
        require(!album->size() && album->formats.blocked==ImportFilter::all,
                "disable all hides existing songs and filters new files");
        app.refreshGroup(id);
        open();
        require(app.popup_.formatCounts[0]==1 && app.popup_.formatCounts[5]==3,
                "count hidden and newly discovered files without double counting");
        toggle(10);
        app.click({C::accept});
        wait([&]{return album->size()==3 && !app.refreshing_.contains(id);});
        require(!app.player_.active() && album->fileCounts()[0]==1 && album->fileCounts()[5]==3,
                "filter change during manual refresh keeps the request");
        open();
        toggle(0);
        app.click({C::accept});
        require(album->size()==4,"all formats restores every previously included song");

        open();
        require(app.popup_.sources[0].folder && app.popup_.sources[0].songs==4,"linked folder shows song count");
        toggle(3);
        require(!app.popup_.previewPending && app.popup_.sources[0].songs==3 && album->size()==4,
                "reuse known totals to preview audio filters without a scan");
        toggle(3);
        app.click({C::sourceRecursive,0});
        wait([&]{return !app.popup_.previewPending;});
        require(app.popup_.sources[0].songs==3 && album->size()==4,"folder preview honors recursion");
        toggle(10);
        require(app.popup_.sources[0].songs==1 && !app.popup_.previewPending,"reuse the new folder totals");
        app.cancelPopup();
        require(album->folders.front().recursive && album->size()==4,"cancel keeps the original folder");
        open();
        app.click({C::sourceRecursive,-1});
        app.click({C::accept});
        wait([&]{return app.panel_==Panel::none && album->size()==3;});
        require(!album->folders.front().recursive && !app.playing(),"save pending preview without autoplay");
        open();
        app.click({C::sourceAdd});
        app.navigate(other.parent_path());
        wait([&]{return !app.picker_.loading;});
        app.pickerSelect(0,false,false);
        app.choosePaths(false);
        wait([&]{return !app.popup_.previewPending;});
        require(app.panel_==Panel::formats && app.popup_.sources.back().path==other,"select a single source");
        app.click({C::accept});
        require(album->size()==4 && !app.playing(),"adding a source in the filter keeps playback stopped");
        open();
        app.click({C::sourceEdit,int(app.popup_.sources.size())-1});
        app.finishSourcePicker({flac});
        wait([&]{return !app.popup_.previewPending;});
        require(app.popup_.formatCounts[3]==1 && app.popup_.formatCounts[5]==2,"replace source changes preview");
        app.click({C::accept});
        require(album->size()==4 && album->fileCounts()[3]==1 && fs::exists(other),"replace only the album reference");
        const auto broken=dir/L"无效.cue";
        std::ofstream(broken)<<"invalid";
        open();
        app.click({C::sourceEdit,int(app.popup_.sources.size())-1});
        app.finishSourcePicker({broken});
        app.click({C::accept});
        wait([&]{return !app.popup_.previewPending;});
        require(app.panel_==Panel::formats && !app.popup_.message.empty() && album->fileCounts()[3]==1,
                "invalid CUE replacement cannot discard an existing file");
        app.cancelPopup();
        open();
        app.click({C::sourceRemove,int(app.popup_.sources.size())-1});
        app.click({C::accept});
        wait([&]{return app.panel_==Panel::none;});
        require(album->size()==3 && !album->fileCounts()[3] && fs::exists(flac),"remove source leaves file intact");

        const auto badZip=dir/L"损坏.zip";
        std::ofstream(badZip)<<"invalid";
        open();
        app.click({C::sourceAdd});
        app.finishSourcePicker({badZip});
        wait([&]{return !app.popup_.previewPending;});
        require(app.popup_.archiveCounts.at(L"ZIP")==1 && !app.popup_.message.empty(),
                "the only archive type present is selectable even if a file is broken");
        toggle(26);
        wait([&]{return !app.popup_.previewPending;});
        require(app.popup_.message.empty() && app.popup_.archiveCounts.at(L"ZIP")==1 &&
                !app.popup_.formats.allowsArchive(badZip),"disabled ZIP remains selectable without being opened");
        toggle(25);
        toggle(26);
        require(app.popup_.formats.skipArchives && app.popup_.formats.blockedArchives.contains(L"ZIP"),
                "master switch disables individual controls without clearing choices");
        toggle(25);
        app.click({C::accept});
        wait([&]{return app.panel_==Panel::none;});
        require(!album->formats.skipArchives && !album->formats.allowsArchive(badZip) && album->size()==3,
                "archive preference saves independently of audio filters");
        open();
        require(app.popup_.archiveCounts.at(L"ZIP")==1,"saved disabled ZIP remains available to re-enable");
        app.cancelPopup();

        auto& defaults=lib.defaultAlbum();
        id=defaults.id;
        defaults.append({wav});
        app.rebuild();
        open();
        toggle(1);
        app.click({C::accept});
        require(!defaults.size() && defaults.fileCounts()[5]==1,"hidden single belongs to the default album");
        for (bool erase:{true,false}) {
            app.clearGroup(id,erase);
            require(app.popup_.message.find(L"0 首可见")!=std::wstring::npos &&
                    app.popup_.message.find(L"1 首隐藏")!=std::wstring::npos,
                    "confirmations disclose hidden songs before clearing or deleting");
            if (erase) app.cancelPopup();
            else app.acceptPopup();
        }
        require(app.rowIndex({id})>=0,"filter settings remain reachable on an empty default album");
        app.add({mp3},0);
        require(!defaults.size() && !app.player_.active(),"default album also filters loose files");
        open();
        toggle(0);
        app.popupKey(VK_RETURN);
        require(app.rowIndex({id})<0,"unfiltered empty default album hides again");
    }

    void lyricFolders(const fs::path& dir) {
        auto& picker=app.picker_;
        auto& session=lib.session;
        const auto first=dir/L"1",second=dir/L"2";
        fs::create_directories(first/L"子目录");
        fs::create_directories(second);
        const auto primary=first/L"子目录"/L"A0.lrc",fallback=second/L"A0.txt";
        std::ofstream(primary)<<"[00:00]first";
        std::ofstream(fallback)<<"second";
        std::ofstream(dir/L"A0.lrc")<<"[00:00]local";
        session.showLyrics=true;
        lib.recursive=false;
        const auto directory=session.directory;
        auto open=[&] {
            app.click({C::lyricMenu});
            require(app.panel_==Panel::commands && app.popup_.options.size()>=2 &&
                    app.popup_.options[0].action==Action::chooseLyrics &&
                    app.popup_.options[1].action==Action::lyricFolders,"folders follow the lyric file picker");
            app.runOption(1);
            require(app.panel_==Panel::picker && picker.managing(),"open lyrics folder manager");
        };
        auto add=[&] {
            app.click(app.popupHit(center(ui.currentBtn)));
            wait([&]{return !picker.loading;});
            require(picker.adding() && !ui.checkBox.width() && ui.currentBtn.width()>0,"recursive lyrics folder picker");
        };
        auto action=[&](int index,int slot,C expected) {
            const auto b=ui.browser;
            auto hit=app.popupHit({b.right-13-(slot+.5f)*48,b.top+(index+.5f)*Picker::rowHeight});
            require(hit==Hit{expected,index},"lyric folder button hit");
            app.click(hit);
        };
        open();
        add();
        require(picker.entries.size()==2 && picker.entries[0].folder && picker.entries[1].folder,
                "folder picker hides music and lyrics files");
        app.pickerSelect(0,false,false);
        app.pickerSelect(1,true,false);
        app.click({C::accept});
        require(picker.managing() && picker.lyricFolders==Paths{first,second} && session.lyricFolders.empty(),
                "multi-select is staged until save");
        add();
        app.pickerSelect(0,false,false);
        app.click({C::accept});
        require(picker.adding() && !picker.warning.empty(),"duplicate directory rejected");
        app.cancelPopup();
        action(1,2,C::lyricFolderUp);
        require(picker.lyricFolders==Paths{second,first},"move selected directory up");
        app.click({C::accept});
        wait([&]{return !app.lyricLoading_;});
        require(session.lyricFolders==Paths{second,first} && app.lyrics_.source==fallback &&
                !lib.recursive && session.directory==directory && lib.groups.size()==2 &&
                !lib.current()->lyricSettings,"new order is applied immediately without changing music imports");
        open();
        action(0,1,C::lyricFolderDown);
        action(1,0,C::removeLyricFolder);
        app.cancelPopup();
        require(session.lyricFolders==Paths{second,first} && fs::exists(fallback),"cancel preserves settings and files");
        open();
        action(0,0,C::removeLyricFolder);
        app.click({C::accept});
        wait([&]{return !app.lyricLoading_;});
        require(session.lyricFolders==Paths{first} && app.lyrics_.source==primary && fs::exists(fallback),
                "removal falls back to a nested lyric without deleting any file");
        open();
        app.popupKey(VK_DELETE);
        app.popupKey(VK_RETURN);
        wait([&]{return !app.lyricLoading_;});
        require(session.lyricFolders.empty() && app.lyrics_.source==dir/L"A0.lrc","clear folders restores sidecar");
    }

    void playbackHotkeys() {
        // Exercise real registrations without competing with a running MyMusic.
        using namespace hotkeys;
        const Bindings testKeys{{{VK_F13},{VK_F14},{VK_F15},{VK_F16},{VK_F17}}};
        app.hotkeyFile_=app.statePath_.parent_path()/L"MyMusic.hotkeys";
        auto press=[&](hotkeys::Action action) {
            const auto& key=testKeys[action];
            SendMessageW(window,WM_HOTKEY,action+1,MAKELPARAM(key.modifiers,key.key));
            wait([&]{return !app.opening_;});
        };
        require(RegisterHotKey(nullptr,1,MOD_CONTROL|MOD_ALT,VK_F15),"reserve next-track shortcut");
        app.installHotkeys(testKeys);
        press(next);
        require(app.retryHotkeys_ && lib.active()->current==0 && !app.playing(),"ignore unavailable hotkey");
        press(play);
        require(app.playing(),"available hotkeys work even with a conflict");
        require(UnregisterHotKey(nullptr,1),"release conflicting shortcut");
        SendMessageW(window,WM_ACTIVATE,WA_ACTIVE,0);
        require(!app.retryHotkeys_,"reactivation retries unavailable shortcuts");
        customizeHotkeys(testKeys);
        ShowWindow(window,SW_SHOWMINNOACTIVE);
        press(play);
        require(!app.playing(),"pause while minimized");
        press(play);
        require(app.playing(),"resume while minimized");
        press(next);
        require(lib.active()->current==1 && app.playing(),"global next track");
        press(previous);
        require(lib.active()->current==0 && app.playing(),"global previous track");
        press(volumeUp);
        require(lib.volume==.05 && !app.showWheelVolume_,"global volume up without a minimized hint");
        press(volumeDown);
        press(volumeDown);
        require(lib.volume==0,"global volume down stops at zero");
        require(IsIconic(window) && !app.spectrumRunning_,"background playback keeps visuals suspended");
        app.stop();
        lib.clear();
        app.updateRows();
        press(play);
        require(IsIconic(window) && app.panel_==Panel::none && !app.playing(),"empty library stays in the background");
    }
    void customizeHotkeys(const hotkeys::Bindings& original) {
        using namespace hotkeys;
        auto open=[&] {
            const auto p=center(ui[C::play]);
            POINT screen{std::lround(p.x*app.scale_),std::lround(p.y*app.scale_)};
            ClientToScreen(window,&screen);
            SendMessageW(window,WM_CONTEXTMENU,reinterpret_cast<WPARAM>(window),MAKELPARAM(screen.x,screen.y));
            require(app.panel_==Panel::hotkeys && app.floating_.window && app.drawFloatingPanel(),
                    "right-click play opens themed floating shortcuts");
        };
        auto clickTool=[&](Rect rect) {
            mouse(WM_LBUTTONDOWN,center(rect),true);
            mouse(WM_LBUTTONUP,center(rect),true);
        };
        auto capturing=[] {
            RAWINPUTDEVICE devices[16]{};
            UINT count=16;
            auto found=GetRegisteredRawInputDevices(devices,&count,sizeof(RAWINPUTDEVICE));
            require(found!=UINT(-1),"query keyboard capture");
            for (UINT i=0;i<found;++i) {
                const auto& d=devices[i];
                if (d.usUsagePage==1 && d.usUsage==6 && (d.dwFlags&RIDEV_NOHOTKEYS))
                    return !d.hwndTarget && !(d.dwFlags&RIDEV_INPUTSINK);
            }
            return false;
        };
        open();
        auto panel=app.panelHost();
        clickTool(ui.shortcuts[play].field);
        require(app.recordingKey_==play && capturing(),"click to record only in the foreground");
        SendMessageW(window,WM_HOTKEY,next+1,MAKELPARAM(MOD_CONTROL|MOD_ALT,VK_F15));
        require(app.hotkeyIssue_==play && lib.active()->current==0 && app.playbackHotkeys_==original,
                "duplicate reports conflict instead of skipping during recording");
        sendTestKey(panel,VK_ESCAPE);
        require(app.recordingKey_<0 && !capturing() && app.hotkeyError_.empty() && app.panel_==Panel::hotkeys,
                "escape cancels only the pending edit");
        clickTool(ui.shortcuts[volumeDown].field);
        sendTestKey(panel,'A');
        require(app.hotkeyIssue_==volumeDown && app.playbackHotkeys_==original,"do not take over plain letters");
        require(RegisterHotKey(nullptr,1,0,VK_F18),"reserve a new key in another registration");
        sendTestKey(panel,VK_F18);
        require(app.hotkeyIssue_==volumeDown && app.hotkeyRegistered_[volumeDown] && app.playbackHotkeys_==original,
                "conflicting shortcut preserves the old one");
        require(UnregisterHotKey(nullptr,1),"release new key");
        sendTestKey(panel,VK_F18);
        require(app.recordingKey_<0 && app.shortcutTip(volumeDown)==L"F18","new key and tooltip applied");
        clickTool(ui.shortcuts[volumeUp].field);
        sendTestKey(panel,VK_F18,MOD_CONTROL|MOD_SHIFT);
        require(app.hotkeyRegistered_[volumeUp] && app.shortcutTip(volumeUp)==L"Ctrl+Shift+F18",
                "different modifiers on the same key are independent");
        sendTestKey(window,VK_UP,MOD_CONTROL|MOD_ALT);
        require(lib.volume==0,"unbound Ctrl+Alt+Up does not become a local arrow key");
        SendMessageW(window,WM_HOTKEY,volumeUp+1,MAKELPARAM(MOD_CONTROL|MOD_ALT,VK_F16));
        require(lib.volume==0,"ignore stale notification after changing a shortcut");
        SendMessageW(window,WM_HOTKEY,volumeUp+1,MAKELPARAM(MOD_CONTROL|MOD_SHIFT,VK_F18));
        require(lib.volume==.05,"custom volume-up shortcut applied immediately");
        SendMessageW(window,WM_HOTKEY,volumeDown+1,MAKELPARAM(0,VK_F18));
        require(lib.volume==0,"custom volume-down shortcut applied immediately");
        app.showWheelVolume_=false;
        clickTool(ui.shortcuts[previous].toggle);
        require(!app.hotkeyRegistered_[previous] && !app.playbackHotkeys_[previous].enabled,"disable just one shortcut");
        const auto expected=app.playbackHotkeys_;
        app.releasePlaybackHotkeys();
        app.playbackHotkeys_=defaults;
        app.enablePlaybackHotkeys();
        require(expected==app.playbackHotkeys_ && !app.hotkeyRegistered_[previous] && app.hotkeyRegistered_[volumeUp],
                "portable shortcuts and enabled flags reload");
        clickTool(ui.shortcuts[previous].toggle);
        require(app.hotkeyRegistered_[previous],"reenable shortcut");
        clickTool(ui.shortcuts[play].field);
        SendMessageW(panel,WM_KILLFOCUS,0,0);
        require(app.recordingKey_<0 && !capturing(),"leaving the panel ends recording");
        {
            const auto before=app.playbackHotkeys_;
            winrt::handle locked{CreateFileW(app.hotkeyFile_.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                                            OPEN_EXISTING,0,nullptr)};
            require(locked.get()!=INVALID_HANDLE_VALUE,"lock shortcuts file");
            clickTool(ui.shortcuts[next].toggle);
            require(app.hotkeyIssue_==next && app.hotkeyRegistered_[next] && app.playbackHotkeys_==before,
                    "failed save rolls back the live key and switch");
        }
        clickTool(ui.shortcuts[play].reset);
        require(app.hotkeyRegistered_[play] && (app.playbackHotkeys_[play]==defaults[play] ||
                (app.hotkeyIssue_==play && app.playbackHotkeys_[play]==original[play])),
                "single reset uses the default or reports an occupied key");
        clickTool(ui.shortcutDefaults);
        require(app.playbackHotkeys_==defaults,"reset all shortcuts");
        app.changeHotkeys(original,-1);
        sendTestKey(panel,VK_ESCAPE);
        app.toggleMini();
        open();
        require(ui.panel.width()>=350 && ui.panel.height()>ui.height,"full controls from the mini player");
        SendMessageW(app.panelHost(),WM_CLOSE,0,0);
        app.toggleMini();
    }
    void manyFolders(const fs::path& dir) {
        // Pass the Win32 multiple-wait limit, trigger a change in the last
        // directory, then change it again to verify that its wait is rearmed.
        Library folders;
        fs::path last;
        for (int i=0;i<70;++i) {
            last=dir/(L"folder-"+std::to_wstring(i));
            require(fs::create_directory(last),"create watched folder");
            folders.create(last.filename().native()).addFolder(last,false);
        }
        Monitor monitor(window);
        monitor.follow(folders);
        std::set<int> seen;
        wait([&] {
            for (auto& snapshot:monitor.drain()) seen.insert(snapshot.id);
            return seen.size()==folders.groups.size();
        });
        auto changed=[&](const fs::path& file) {
            wait([&] {
                for (auto& snapshot:monitor.drain())
                    if (snapshot.id==folders.groups.back().id && snapshot.files.contains(file)) return true;
                return false;
            });
        };
        const auto path=last/L"added.WaV";
        makeWave(path);
        changed(path);
        const auto renamed=last/L"renamed.wav";
        fs::rename(path,renamed);
        changed(renamed);
        monitor.follow(Library{});
    }
    void catalogSettings() {
        require(navidrome::validAddress(L"https://example.org:8443/music/") &&
                !navidrome::validAddress(L"https://user@music.example/") &&
                !navidrome::validAddress(L"https://example.org/?apiKey=x") &&
                !navidrome::validAddress(L"file://test"),"server base URL validation");
        app.lib_.session.directory=app.statePath_.parent_path();
        app.openPicker(a);
        wait([&]{return !app.picker_.loading;});
        const auto local=app.picker_.folder;
        app.click({C::navOpen});
        auto& view=*app.picker_.catalog;
        require(view.settings && app.edit_ && view.field==CatalogView::address,"connection editor");
        SetWindowTextW(app.edit_,L"https://example.org/music/");
        app.popupKey(VK_TAB);
        require(app.edit_ && view.field==CatalogView::user,"edit username");
        SetWindowTextW(app.edit_,L"本机");
        app.popupKey(VK_RETURN);
        require(app.edit_ && SendMessageW(app.edit_,EM_GETPASSWORDCHAR,0,0),"masked password field");
        SetWindowTextW(app.edit_,L" test&+ \" ");
        app.click({C::navRemember});
        require(view.connection.user==L"本机" && view.connection.secret==L" test&+ \" " &&
                view.remember && !view.loading,"editing fields does not connect");
        const auto profile=app.catalogProfile();
        navidrome::Connection saved;
        require(navidrome::save(profile,view.connection) && navidrome::load(profile,saved) &&
                saved.user==view.connection.user && saved.secret==view.connection.secret &&
                saved.url==L"https://example.org/music/","encrypted connection round trip");
        app.click({C::navField,CatalogView::address});
        SetWindowTextW(app.edit_,L"invalid");
        app.click({C::navConnect});
        require(!view.loading && view.connection.secret.empty() && !view.notice.empty(),
                "changing servers clears secret and an invalid address does not connect");
        // Exercise the same click and keyboard paths without any network request.
        view.settings=false;
        view.location.library=L"test";
        auto& picker=app.picker_;
        auto exercise=[&](const std::set<int>& selected) {
            auto clickRow=[&](int i,bool check=false,UINT modifiers=0) {
                TestKeyboard keys(modifiers);
                app.cursor_={ui.browser.left+(check?16.f:88.f),ui.browser.top+(i+.5f)*Picker::rowHeight};
                const auto hit=app.popupHit(app.cursor_);
                require(hit==Hit{C::browseEntry,i},"same checkbox and label hit target");
                app.click(hit);
            };
            clickRow(0);
            clickRow(2,true);
            require(selected==std::set<int>{0,2},"checkbox toggles without clearing");
            clickRow(0,true);
            require(selected==std::set<int>{2},"uncheck a single row");
            clickRow(1);
            clickRow(3,false,MOD_CONTROL);
            require(selected==std::set<int>{1,3},"Ctrl selection");
            clickRow(5,false,MOD_SHIFT);
            require(selected==std::set<int>{3,4,5},"Shift uses last anchor");
            clickRow(0);
            {
                TestKeyboard shift(MOD_SHIFT);
                app.popupKey(VK_DOWN);
            }
            require(selected==std::set<int>{0,1},"Shift + Down extends selection");
            {
                TestKeyboard ctrl(MOD_CONTROL);
                app.popupKey('A');
                app.popupKey('A');
            }
            require(selected.size()==6,"Ctrl + A selects all even on repeat");
            clickRow(1);
            require(selected==std::set<int>{1},"plain click replaces selection");
        };
        using Kind=navidrome::Kind;
        for (auto [location,kind]:{std::pair{Kind::libraries,Kind::albums},std::pair{Kind::artists,Kind::artist},
                                   std::pair{Kind::artist,Kind::album},std::pair{Kind::albums,Kind::album},
                                   std::pair{Kind::songs,Kind::song},std::pair{Kind::album,Kind::song}}) {
            view.location.kind=location;
            view.location.library=location==Kind::libraries?L"":L"test";
            view.page.rows.assign(6,navidrome::Entry{kind});
            exercise(view.selected);
            const auto arrow=app.popupHit({ui.browser.right-32,ui.browser.top+14});
            require(arrow==Hit{kind==Kind::song?C::browseEntry:C::browseInto,0},"chevrons open all collections");
            require(app.popupHit({ui.acceptBtn.cx(),ui.acceptBtn.cy()})==Hit{C::accept},"confirm at every level");
            app.click({C::navSelect});
            require(view.selected.size()==6,"select this page");
            app.click({C::navSelect});
            require(view.selected.empty(),"clear this page");
        }
        app.click({C::navLocal});
        require(!app.picker_.catalog && app.picker_.folder==local &&
                app.picker_.destination==a && lib.find(a)->size()==3 && picker.selected.empty(),"album picker unchanged");
        picker.entries.assign(6,BrowserEntry{{},L"local",true});
        exercise(picker.selected);
        picker.entries.assign(6,BrowserEntry{{},L"track.mp3",false});
        exercise(picker.selected);
        app.openPanel(Panel::none);
    }
    void sharedCovers() {
        using namespace cover_fixture;
        const auto dir=app.statePath_.parent_path();
        const auto image=bytes(covers::thumbnail(bitmapFixture(76,160,120)));
        const auto first=dir/L"first.mp3",second=dir/L"second.mp3";
        for (int id:{a,b}) {
            const auto& path=id==a?first:second;
            std::ofstream(path,std::ios::binary)<<tag(picture(image))<<std::string(id==a?608:1024,0);
            auto& list=*lib.find(id);
            list.items.clear();
            auto& t=list.items.emplace_back();
            t.path=path;
            t.updateStamp(fileStamp(path));
            t.setAlbum(list.name);
            t.cached=true;
            list.select(0);
        }
        auto& hidden=lib.create(L"隐藏曲目");
        const int hiddenId=hidden.id;
        hidden.items.push_back(lib.find(a)->items.front());
        hidden.setFormats({ImportFilter::type(first)});
        app.rebuild(false);
        RECT area{};
        GetClientRect(window,&area);
        app.draw(area);
        require(app.pendingPreviews_==2,"discover matching embedded covers on independent songs");
        wait([&]{return !app.pendingPreviews_;});
        app.draw(area);
        const auto key=lib.find(a)->items.front().coverId;
        require(key && key==lib.find(b)->items.front().coverId && key==hidden.filteredOut.front().track.coverId &&
                app.previews_.size()==1 && app.previews_.front()->image && app.previews_.front()->image->bitmap,
                "albums and hidden aliases share one content ID and one decoded list thumbnail");
        require(lib.save(app.statePath_),"save shared references");
        Library reopened;
        require(reopened.load(app.statePath_) && reopened.groups.size()==3 &&
                reopened.groups[0].items[0].coverId==reopened.groups[1].items[0].coverId &&
                reopened.groups[0].items[0].coverId==reopened.groups[2].filteredOut[0].track.coverId,
                "restore shared references across album boundaries");
        const auto cache=dir/L"cache"/L"covers";
        require(std::distance(fs::directory_iterator(cache),fs::directory_iterator{})==1,
                "two embedded images produce a single cache file");
        lib.remove(a);
        lib.remove(b);
        require(lib.save(app.statePath_) && !covers::load(app.statePath_,*key).empty(),
                "a hidden track keeps a shared cover alive");
        lib.remove(hiddenId);
        require(lib.save(app.statePath_) && fs::is_empty(cache),"last album releases the shared file");
    }
    void coverRecovery() {
        using namespace cover_fixture;
        const auto dir=app.statePath_.parent_path();
        const auto path=dir/L"art.mp3";
        const auto front=covers::thumbnail(bitmapFixture(106,160,120));
        const auto expected=covers::thumbnail(front);
        const auto data=tag(picture("bad",4)+picture(bytes(front)));
        {
            std::ofstream out(path,std::ios::binary);
            out.write(data.data(),data.size());
            for (int i=0;i<40;++i) out<<"\xff\xfb\x90"<<std::string(414,0);
        }
        auto& t=*lib.current();
        t.path=path;
        const auto initial=fileStamp(path);
        t.updateStamp(initial);
        t.cached=true;
        t.setAlbum(L"Test");
        t.coverKnown=false;
        auto receive=[&] {
            const auto deadline=GetTickCount64()+5000;
            MSG msg{};
            while (!PeekMessageW(&msg,window,Imports::ready,Imports::ready,PM_REMOVE)) {
                require(GetTickCount64()<deadline,"cover worker timeout");
                Sleep(3);
            }
            app.imports_.deliver();
        };
        winrt::file_handle lock(CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
        require(bool(lock),"lock the temporary tag fixture");
        app.requestCover();
        receive();
        require(!t.coverKnown && t.coverKey().empty(),"a transient read failure must remain retryable");
        lock.close();
        wait([&]{return !lib.current()->coverKey().empty();});
        const auto key=lib.current()->coverKey();
        require(app.g_.encoded_==expected && covers::load(app.statePath_,key)==expected &&
                fileStamp(path)==initial,"automatic retry finds the embedded UTF-8 front without editing the file");

        lib.current()->unavailable=true;
        const std::string missingKey(64,'b');
        lib.current()->setCoverKey(missingKey);
        app.requestCover();
        receive();
        require(lib.current()->coverKey()==missingKey && !app.g_.hasCover(),"offline cache miss preserves the key");
        lib.current()->unavailable=false;
        lib.current()->coverId.reset();
        lib.current()->coverKnown=true;
        app.monitor_.follow(lib);
        app.refreshGroup(lib.activeId);
        wait([&]{return app.refreshing_.empty() && app.g_.showingCover(key);});
        require(app.g_.encoded_==expected,"manual refresh retries a negative result on an unchanged track");
        require(!lib.active()->items[1].coverKnown,"manual refresh also expires inactive negative entries");
        app.monitor_.follow(Library{});
        auto& list=*lib.active();
        list.select(1);
        auto external=list.items[1].path;
        external.replace_extension(L".jpg");
        {
            std::ofstream out(external,std::ios::binary);
            out.write(reinterpret_cast<const char*>(front.data()),front.size());
        }
        app.requestCover();
        receive();
        require(app.g_.encoded_==expected && !lib.current()->coverKnown && lib.current()->coverKey().empty(),
                "a sidecar never becomes a permanent audio-file cache entry");
        fs::remove(external);
        app.requestCover();
        receive();
        require(!app.g_.hasCover() && lib.current()->coverKnown,"removed sidecar leaves no stale image");
    }
    void cachedCovers() {
        auto& list=*lib.active();
        const auto first=coverFixture(app.statePath_,34);
        const auto second=coverFixture(app.statePath_,170);
        list.items[0].setCoverKey(first);
        list.items[1].setCoverKey(second);
        list.items[2].setCoverKey(second);
        app.updateCover();
        list.select(1);
        app.updateCover();
        wait([&]{return app.g_.showingCover(second);});
        require(app.g_.encoded_==covers::load(app.statePath_,second),"latest cover wins on rapid skips");
        const auto buffer=app.g_.encoded_.data();
        list.select(2);
        app.updateCover();
        require(app.g_.showingCover(second) && app.g_.encoded_.data()==buffer,"reuse the current album cover");
        list.select(0);
        app.updateCover();
        require(app.g_.showingCover(second),"avoid flashing the landscape while awaiting the cache");
        wait([&]{return app.g_.showingCover(first);});
        for (auto& track:list.items) track.coverId.reset();
        app.updateCover();
        require(app.g_.encoded_.empty(),"clear stale cover");
    }
    void popups() {
        const auto saved=lib.userPresets;
        require(app.saveSession(),"save initial preset references");
        app.openPanel(Panel::eq);
        require(app.floating_.window,"native EQ window");
        for (auto button:{C::eqDelete,C::eqRename,C::eqSaveAs}) {
            app.eqClick({button});
            require(app.popup_.preset && app.popup_.preset->album==a,"bind preset to original album");
            select(b);
            require(app.panel_==Panel::eq && !app.edit_,"cancel stale confirmation or name editor");
            app.handle(App::editEnter,0,0);
            require(lib.userPresets==saved && lib.selectedPreset==1,"late accept cannot change the second album");
            select(a);
            require(app.saveSession(),"save after cancelled preset action");
            Library restored;
            require(restored.load(app.statePath_) && restored.userPresets==saved && restored.selectedPreset==0,
                    "original presets survive reload");
            restored.activate(b);
            require(restored.selectedPreset==1 && restored.gains==saved[1].gains,"second album left intact");
        }
        app.eqClick({C::eqCurve});
        const auto gains=lib.gains;
        SetFocus(window);
        sendTestKey(window,VK_UP);
        require(lib.gains==gains && lib.volume==.05,"arrows follow the owner");
        sendTestKey(app.panelHost(),VK_UP);
        require(lib.gains[0]==gains[0]+1,"arrows follow the EQ");
        lib.volume=0;
        app.eqClick({C::eqSliders});
        app.setBands(Bands{});
        auto band=center(ui.sliders.at(1));
        auto wheel=[&](int ticks) {
            POINT p{std::lround(band.x*app.floating_.scale),std::lround(band.y*app.floating_.scale)};
            ClientToScreen(app.panelHost(),&p);
            SendMessageW(app.panelHost(),WM_MOUSEWHEEL,MAKEWPARAM(0,ticks),MAKELPARAM(p.x,p.y));
        };
        for (int i=0;i<7;++i) wheel(15);
        require(!lib.gains[1],"fractional EQ wheel");
        wheel(15);
        require(lib.gains[1]==1,"one notch in eight messages");
        wheel(-240);
        require(lib.gains[1]==-1,"two notches in one message");
        mouse(WM_LBUTTONDOWN,band,true);
        select(b);
        mouse(WM_MOUSEMOVE,{band.x,band.y+55},true);
        mouse(WM_LBUTTONUP,{band.x,band.y+55},true);
        require(lib.gains==saved[1].gains && !GetCapture(),"album switch cancels slider capture");
        app.clearAll();
        SetFocus(window);
        sendTestKey(window,VK_RETURN);
        require(app.panel_==Panel::confirm && lib.groups.size()==2,"owner Enter cannot clear library");
        app.cancelPopup();
    }
    void liveFir() {
        app.setRate(3);
        auto curve=presets[2].gains;
        curve.mode=EqMode::minimumPhaseFir;
        require(lib.keepPitch && app.setBands(curve) && app.player_.eqSampleRate()==44100,
                "preserving pitch keeps the source FIR rate");
        app.setRate(3,false);
        require(app.player_.eqSampleRate()==132300,"high rate FIR playback");
        app.openPanel(Panel::eq);
        app.eqClick({C::eqCurve});
        auto q=EqPlot(ui.eqPlot,curve).point(curve.frequency(3));
        mouse(WM_LBUTTONDOWN,q,true);
        require(app.eqGesture_.has_value(),"press FIR point");
        for (int i=0;i<32;++i) mouse(WM_MOUSEMOVE,{q.x+(i%2?1:-1)*float(i),q.y+float(i%7)},true);
        mouse(WM_LBUTTONUP,{q.x+24,q.y-21},true);
        const auto final=lib.gains;
        require(!app.eqGesture_ && final!=curve,"release commits last drag");
        auto close=[](auto a,auto b) {
            return std::abs(a.db-b.db)<1.e-6 && std::abs(a.degrees-b.degrees)<1.e-6;
        };
        const auto expected=EqResponse(final,132300).at(630);
        wait([&]{return close(app.player_.response(final).at(630),expected);});
        auto& player=app.player_;
        require(SUCCEEDED(player.setBands(curve,true)) && SUCCEEDED(player.setRate(1)),"rate during preview");
        auto expectedSlow=EqResponse(curve,44100).at(630);
        require(close(player.response(curve).at(630),expectedSlow),"rate change uses latest target");
        require(SUCCEEDED(player.setRate(3)) && SUCCEEDED(player.setBands(final,true)),"queue another preview");
        const auto iir=presets[1].gains;
        require(app.setBands(iir),"switch to IIR during preview");
        const auto until=GetTickCount64()+60;
        wait([&]{return GetTickCount64()>=until;});
        require(player.applyPreview()==S_FALSE && app.playing() && !app.error_,"stale FIR discarded on mode switch");
        app.setRate(1,true);
        app.openPanel(Panel::none);
    }
    void playlist() {
        select(b);
        auto header=position({b});
        mouse(WM_LBUTTONDOWN,header);
        header.x+=6;
        mouse(WM_MOUSEMOVE,header);
        mouse(WM_LBUTTONUP,header);
        require(lib.groups.front().id==a && lib.active()->expanded,"sideways slip on the playing header");
        select(a);
        const auto song=position({b,1});
        click(song);
        click(song,true);
        require(lib.activeId==b && lib.active()->current==1 && app.playing() && app.rows_==lib.rows(),
                "double-click changes playback once without reordering albums");
        auto seek=center(ui[C::seek]);
        seek.x+=ui[C::seek].width()/4;
        mouse(WM_LBUTTONDOWN,seek);
        require(app.pressed_.control==C::seek,"seek capture");
        SendMessageW(window,WM_APPCOMMAND,0,MAKELPARAM(0,APPCOMMAND_MEDIA_NEXTTRACK));
        mouse(WM_LBUTTONUP,seek);
        require(lib.active()->current==2 && app.pendingSeek_==0 && !GetCapture(),"old seek cannot move new song");
        wait([&]{return !app.opening_;});
        require(app.playing() && app.player_.state().seconds<2,"latest request starts at the beginning");
        auto previous=app.playback_.seconds;
        wait([&]{
            SendMessageW(window,WM_SIZE,SIZE_RESTORED,0);
            return app.playback_.seconds>previous+.1;
        });
        liveFir();
        app.stop();
        select(a);
        auto& group=*lib.active();
        group.items[1].path+=L".missing.wav";
        lib.setMode(Mode::order);
        app.step(1,true);
        wait([&]{return !app.opening_;});
        require(app.playing() && group.current==2,"automatic advance skips a missing file");
        app.stop();
        group.select(0);
        app.step(1);
        require(app.error_ && group.current==1,"manual selection reports the missing file");
        const auto missing=group.items[1].path;
        for (auto ext:{L".OGG",L".oga",L".OpUs"}) {
            group.items[1].path.replace_extension(ext);
            app.failure(MF_E_UNSUPPORTED_BYTESTREAM_TYPE);
            require(app.error_ && app.notice_.find(L"Web 媒体扩展")!=std::wstring::npos,"Ogg codec hint");
        }
        group.items[1].path=missing;
        app.failure(MF_E_UNSUPPORTED_BYTESTREAM_TYPE);
        require(app.notice_.find(L"Web 媒体扩展")==std::wstring::npos,"unchanged non-Ogg error");
        app.stop();
        lib.setMode(Mode::repeat);
        app.step(1,true);
        require(app.error_ && group.current==1 && !app.opening_,"repeat cannot skip the chosen track");
        app.stop();
        lib.setMode(Mode::loop);
        auto path0=group.items[0].path,path2=group.items[2].path;
        group.items[0].path+=L".missing.wav";
        group.items[2].path+=L".missing.wav";
        group.select(0);
        app.step(1,true);
        wait([&]{return !app.opening_;});
        require(app.error_ && group.current==0 && !app.playing(),"stop after one unplayable album loop");
        group.items[0].path=path0;
        group.items[2].path=path2;
        lib.setMode(Mode::order);
        app.stop();
        group.select(0);
        app.step(1,true);
        app.playGroup(b,0);
        wait([&]{return !app.opening_;});
        require(lib.activeId==b && lib.active()->current==0 && app.playing(),"stale skip ignored");
        app.stop();
        auto p=position({b,0});
        p.x=ui.list.right-24;
        click(p);
        click(p,true);
        require(lib.find(b)->size()==2,"double-click on remove removes only one item");
    }
    void sortAndClose() {
        select(a);
        auto& list=*lib.active();
        list.select(0);
        for (int i=list.size();i<12;++i) {
            auto copy=list.items.front();
            copy.path=copy.path.parent_path()/(std::to_wstring(i)+L".wav");
            list.items.push_back(std::move(copy));
        }
        for (int i=0;i<list.size();++i) list.items[i].duration=12-i;
        list.sorting={SortField::duration,false};
        app.updateRows();
        const auto width=ui[C::locateTrack].width();
        app.queueMetadataSort(list);
        app.finishMetadataSorts();
        require(list.current==11 && ui[C::locateTrack].width()>width,"sort refreshes the ordinal width");
        require(app.saveSession(),"create isolated playlist");
        winrt::handle lock{CreateFileW(app.statePath_.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                                      OPEN_EXISTING,0,nullptr)};
        require(lock.get()!=INVALID_HANDLE_VALUE,"lock temporary file");
        list.name=L"Changed";
        require(SendMessageW(window,WM_QUERYENDSESSION,0,0)==TRUE,"system shutdown never waits for a prompt");
        fs::path recovery;
        for (const auto& file:fs::directory_iterator(app.statePath_.parent_path()))
            if (file.path().filename().wstring().starts_with(L"isolated.recovery-")) recovery=file.path();
        Library copy;
        require(!recovery.empty() && copy.load(recovery) && copy.groups.front().name==list.name,
                "shutdown keeps a complete isolated recovery file when the original is locked");
        SendMessageW(window,WM_CLOSE,0,0);
        require(IsWindow(window) && !app.closing_ && app.panel_==Panel::confirm &&
                app.popup_.action==Action::discardExit,"save failure keeps window open");
        sendTestKey(window,VK_RETURN);
        require(IsWindow(window) && list.name==L"Changed","owner Enter cannot discard changes");
        Library previous;
        require(previous.load(app.statePath_) && previous.groups.front().name!=list.name,"locked original untouched");
        app.popupClick({C::retrySave});
        require(IsWindow(window) && !app.closing_,"retry under lock remains safe");
        app.popupKey(VK_ESCAPE);
        require(app.panel_==Panel::none && IsWindow(window),"cancel exit retains unsaved session");
        SendMessageW(window,WM_CLOSE,0,0);
        lock.close();
        app.popupClick({C::retrySave});
        Library saved;
        require(!IsWindow(window) && saved.load(app.statePath_) && saved.groups.front().name==L"Changed",
                "retry writes the pending changes before exit");
    }
};

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    const auto dir=fs::temp_directory_path()/(L"MyMusic-interactions-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    WNDCLASSW wc{};
    wc.style=CS_DBLCLKS;
    wc.lpfnWndProc=playerWindowProc;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=L"MyMusic.Interactions";
    int result=0;
    HWND hwnd{};
    try {
        require(RegisterClassW(&wc),"register hidden window");
        auto createWindow=[&] {
            hwnd=CreateWindowExW(WS_EX_TOOLWINDOW,wc.lpszClassName,L"",WS_POPUP,0,0,856,584,
                                 nullptr,nullptr,wc.hInstance,nullptr);
            require(hwnd,"create hidden window");
        };
        createWindow();
        ViewTest(hwnd,dir).trayBehavior();
        DestroyWindow(hwnd);
        createWindow();
        const auto catalogDir=dir/L"catalog";
        require(fs::create_directory(catalogDir),"isolated catalog directory");
        ViewTest(hwnd,catalogDir).catalogSettings();
        DestroyWindow(hwnd);
        createWindow();
        ViewTest(hwnd,dir).playbackHotkeys();
        for (int key:{VK_F13,VK_F14,VK_F15,VK_F16,VK_F17}) {
            require(RegisterHotKey(nullptr,key,MOD_CONTROL|MOD_ALT,key),"destroying player frees shortcut");
            UnregisterHotKey(nullptr,key);
        }
        DestroyWindow(hwnd);
        createWindow();
        const auto recoveryDir=dir/L"cover-recovery";
        require(fs::create_directory(recoveryDir),"isolated cover recovery directory");
        ViewTest(hwnd,recoveryDir).coverRecovery();
        DestroyWindow(hwnd);
        createWindow();
        const auto sharedDir=dir/L"shared-covers";
        require(fs::create_directory(sharedDir),"isolated shared cover directory");
        ViewTest(hwnd,sharedDir).sharedCovers();
        DestroyWindow(hwnd);
        createWindow();
        const auto lyricsDir=dir/L"lyric-folders";
        require(fs::create_directory(lyricsDir),"isolated lyric directory");
        ViewTest(hwnd,lyricsDir).lyricFolders(lyricsDir);
        DestroyWindow(hwnd);
        createWindow();
        const auto formatsDir=dir/L"album-formats";
        require(fs::create_directory(formatsDir),"isolated format directory");
        ViewTest(hwnd,formatsDir).albumFormats(formatsDir);
        DestroyWindow(hwnd);
        createWindow();
        ViewTest test(hwnd,dir);
        test.manyFolders(dir);
        test.cachedCovers();
        test.popups();
        test.playlist();
        test.sortAndClose();
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        result=1;
    } catch (const winrt::hresult_error& e) {
        std::cerr<<winrt::to_string(e.message())<<'\n';
        result=1;
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    std::error_code ec;
    fs::remove_all(dir,ec);
    winrt::uninit_apartment();
    return result;
}
