// Regression cases exercising the same window procedures as the portable app.
#include "app.h"
#include "eq_curve.h"
#include "wave.h"
#include "cover_fixture.h"
#include <winrt/base.h>
#include <mferror.h>
#include <cmath>
#include <iostream>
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
    template<class F> void wait(F done) {
        const auto limit=GetTickCount64()+5000;
        while (!done()) {
            require(GetTickCount64()<limit,"playback timeout");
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
        SendMessageW(panel,WM_KEYDOWN,VK_ESCAPE,0);
        require(app.recordingKey_<0 && !capturing() && app.hotkeyError_.empty() && app.panel_==Panel::hotkeys,
                "escape cancels only the pending edit");
        clickTool(ui.shortcuts[volumeDown].field);
        SendMessageW(panel,WM_KEYDOWN,'A',0);
        require(app.hotkeyIssue_==volumeDown && app.playbackHotkeys_==original,"do not take over plain letters");
        require(RegisterHotKey(nullptr,1,0,VK_F18),"reserve a new key in another registration");
        SendMessageW(panel,WM_KEYDOWN,VK_F18,0);
        require(app.hotkeyIssue_==volumeDown && app.hotkeyRegistered_[volumeDown] && app.playbackHotkeys_==original,
                "conflicting shortcut preserves the old one");
        require(UnregisterHotKey(nullptr,1),"release new key");
        SendMessageW(panel,WM_KEYDOWN,VK_F18,0);
        require(app.recordingKey_<0 && app.shortcutTip(volumeDown)==L"F18","new key and tooltip applied");
        clickTool(ui.shortcuts[volumeUp].field);
        // Only this test thread's keyboard state changes. Send no desktop input.
        BYTE saved[256]{},simulated[256]{};
        require(GetKeyboardState(saved),"read thread keyboard state");
        simulated[VK_CONTROL]=simulated[VK_SHIFT]=0x80;
        require(SetKeyboardState(simulated),"simulate local modifiers");
        SendMessageW(panel,WM_KEYDOWN,VK_F18,0);
        require(SetKeyboardState(saved),"restore thread keyboard state");
        require(app.hotkeyRegistered_[volumeUp] && app.shortcutTip(volumeUp)==L"Ctrl+Shift+F18",
                "different modifiers on the same key are independent");
        simulated[VK_SHIFT]=0;
        simulated[VK_MENU]=0x80;
        require(SetKeyboardState(simulated),"simulate Ctrl+Alt");
        SendMessageW(window,WM_KEYDOWN,VK_UP,0);
        require(SetKeyboardState(saved),"restore thread modifiers");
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
        SendMessageW(panel,WM_KEYDOWN,VK_ESCAPE,0);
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
        SendMessageW(window,WM_KEYDOWN,VK_UP,0);
        require(lib.gains==gains && lib.volume==.05,"arrows follow the owner");
        SendMessageW(app.panelHost(),WM_KEYDOWN,VK_UP,0);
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
        SendMessageW(window,WM_KEYDOWN,VK_RETURN,0);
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
        SendMessageW(window,WM_KEYDOWN,VK_RETURN,0);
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
        ViewTest(hwnd,dir).playbackHotkeys();
        for (int key:{VK_F13,VK_F14,VK_F15,VK_F16,VK_F17}) {
            require(RegisterHotKey(nullptr,key,MOD_CONTROL|MOD_ALT,key),"destroying player frees shortcut");
            UnregisterHotKey(nullptr,key);
        }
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
