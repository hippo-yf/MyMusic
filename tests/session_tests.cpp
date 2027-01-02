#include "app.h"
#include "test_keys.h"
#include "wave.h"
#include "pcm_reader.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.MediaProperties.h>
#include <winrt/Windows.Media.Transcoding.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.FileProperties.h>
#include <iostream>
#include <algorithm>
#include <map>
#include <cmath>

namespace fs=std::filesystem;
using namespace winrt::Windows::Media;
using namespace winrt::Windows::Media::MediaProperties;
using namespace winrt::Windows::Storage;

static void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

using Durations=std::map<fs::path,double>;
static Durations fixtures(const fs::path& folder) {
    fs::create_directories(folder / L"唱片" / L"子目录");
    auto wave=folder/L"唱片"/L"01.wav";
    makeWave(wave);
    Durations durations{{wave,8.}};
    const auto src=StorageFile::GetFileFromPathAsync(wave.native()).get();
    auto encode=[&](const fs::path& file,const MediaEncodingProfile& profile) {
        std::ofstream out(file,std::ios::binary);
        out.close();
        auto dest=StorageFile::GetFileFromPathAsync(file.native()).get();
        Transcoding::MediaTranscoder encoder;
        auto job=encoder.PrepareFileTranscodeAsync(src,dest,profile).get();
        require(job.CanTranscode(),"Windows audio encoder unavailable");
        job.TranscodeAsync().get();
        auto props=dest.Properties().GetMusicPropertiesAsync().get();
        if (file.extension()==L".flac") {
            // The shell returns 7 whole seconds for a file one sample shy
            // of 8 seconds. Count the decoded samples independently.
            PcmReader track(file);
            std::array<float,PcmReader::blockBytes/sizeof(float)> samples;
            auto remaining=[&] {
                uint64_t total=0;
                while (auto n=track.read(samples,{})) total+=n/track.channels();
                require(track.atEnd(),"read FLAC to end");
                return total;
            };
            const auto decoded=remaining();
            durations[file]=static_cast<double>(decoded)/track.rate();
            std::cout<<"FLAC sequential frames="<<decoded<<" at "<<track.rate()
                     <<" Hz, reported duration="<<track.duration()<<std::endl;
            require(std::abs(durations[file]-8.)<.001 &&
                    std::abs(track.duration()*track.rate()-decoded)<.5,"FLAC sample-accurate duration");
            require(timeLabel(track.duration())==L"00:08" && timeLabel(track.duration(),true)==L"0:00:08",
                    "consistent FLAC time display at a whole-second boundary");
            auto tail=track.rate()/2;
            track.seek(static_cast<double>(decoded-tail)/track.rate());
            require(remaining()==tail,"Windows-encoded FLAC seek to final half second");
        } else durations[file]=std::chrono::duration<double>(props.Duration()).count();
        std::cout << "encoded " << file.extension().string() << " bytes=" << fs::file_size(file)
                  << " duration=" << props.Duration().count()/10000000. << std::endl;
    };
    encode(folder/L"唱片"/L"02.mp3",MediaEncodingProfile::CreateMp3(AudioEncodingQuality::High));
    encode(folder/L"唱片"/L"03.m4a",MediaEncodingProfile::CreateM4a(AudioEncodingQuality::High));
    encode(folder/L"唱片"/L"子目录"/L"04.flac",MediaEncodingProfile::CreateFlac(AudioEncodingQuality::High));
    return durations;
}

class SessionTest {
    App app;
    template<typename Predicate>
    void wait(Predicate satisfied,const char* why) {
        auto deadline=GetTickCount64()+6000;
        while (GetTickCount64()<deadline) {
            MSG m{};
            while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
                if (m.hwnd==app.window_ && (m.message>=WM_APP || m.message==WM_TIMER))
                    app.handle(m.message,m.wParam,m.lParam);
                else DispatchMessageW(&m);
            }
            require(!app.error_,"AudioGraph playback failed");
            if (satisfied()) return;
            MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
        }
        throw std::runtime_error(why);
    }
public:
    explicit SessionTest(HWND window):app(window){}
    void run(const fs::path& dir,const Durations& durations) {
        app.statePath_=dir/L"state";
        app.lib_.volume=0;
        app.lib_.setMode(Mode::reverse);
        app.lib_.rate=2.33;
        require(app.lib_.keepPitch,"preserve pitch by default before opening the first track");
        app.lib_.gains=presets[2].gains;
        app.add({dir/L"唱片"});
        wait([&]{return app.adding_.empty();},"scan the first folder");
        require(!app.playing() && !app.opening_ && !app.player_.active(),"a folder alone must stay idle");
        app.toggle();
        wait([&]{return !app.opening_ && app.playing();},"play the imported album on request");
        auto& lib=app.lib_;
        require(lib.active() && lib.active()->name==L"唱片" && lib.active()->size()==4,"one collection per folder");
        const int id=lib.activeId;
        lib.create(L"下一张专辑").append({dir/L"唱片"/L"01.wav"});
        app.rebuild();
        app.click({Control::group,0});
        require(!lib.active()->expanded,"collapse active group");
        for (int i=3;i>=0;--i) {
            wait([&]{return lib.active()->current==i && !app.opening_ && app.player_.state().seconds>.15;},
                 "automatic reverse step");
            auto state=app.player_.state();
            std::cout << lib.current()->path.extension().string() << " duration=" << state.duration
                      << " speed=" << state.rate << std::endl;
            auto expected=durations.at(lib.current()->path);
            require(lib.activeId==id && expected>0 && std::abs(state.duration-expected)<.12 &&
                    std::abs(state.rate-2.33)<.001 && state.keepPitch && !lib.active()->expanded,"preserve state across songs");
            app.seek(state.duration-.45);
        }
        wait([&]{return !app.player_.active();},"reverse ends at first track");
        require(lib.activeId==id && lib.active()->current==0,"do not jump into another collection");
        app.playGroup(id,1);
        wait([&]{return !app.opening_ && app.playing();},"manual playback");
        app.toggle();
        require(!app.playing(),"pause MP3");
        app.step(1);
        wait([&]{return !app.opening_ && app.playing();},"manual reverse next");
        require(lib.active()->current==0,"next in reverse");
        app.step(-1);
        wait([&]{return !app.opening_ && app.playing();},"previous in reverse");
        require(lib.active()->current==1,"previous in reverse");
        app.removeTrack({id,1});
        wait([&]{return !app.opening_ && app.playing();},"continue after removing playing track");
        require(lib.active()->size()==3 && fs::exists(dir/L"唱片"/L"02.mp3"),"remove only playlist reference");
        const auto playingPath=lib.current()->path;
        app.setRate(1.);
        require(app.player_.state().keepPitch && lib.keepPitch,"retain pitch option at normal speed");
        app.click({Control::keepPitch});
        require(!app.player_.state().keepPitch && !lib.keepPitch,"checkbox updates the live player");
        app.seek(1.);
        wait([&]{return app.player_.state().seconds>=.95;},"position before EQ switch");
        app.click({Control::equalizer});
        lib.userPresets.push_back({L"试听",presets[4].gains});
        app.click({Control::eqUser,0});
        require(lib.currentPreset() && lib.gains==presets[4].gains,"switch custom EQ during playback");
        const auto savedCurve=lib.gains;
        for (int count:{3,4,5,6,7,8,9,10,11,12,3,12,8}) {
            app.click({Control::eqCount,count});
            require(lib.gains==savedCurve.resample(count) && app.playing() && !app.opening_ &&
                    lib.current()->path==playingPath && app.player_.state().seconds>=.95,
                    "resize EQ live without losing the original curve or restarting playback");
        }
        auto curve=lib.gains;
        curve[1]=3;
        app.setBands(curve);
        app.click({Control::eqSave});
        app.click({Control::eqPreset,0});
        app.click({Control::eqUser,0});
        app.click({Control::dismiss});
        require(app.playing() && !app.opening_ && lib.current()->path==playingPath &&
                app.player_.state().seconds>=.95 && lib.currentPreset() && lib.gains==curve,
                "save and reapply EQ without restarting song");
        // Alphabetical order puts 0010 before 01, numeric order would put it last.
        auto extra=dir/L"唱片"/L"子目录"/L"0010.wav";
        makeWave(extra);
        auto cachedSize=[&](uintmax_t bytes){
            for (auto& t:lib.active()->items)
                if (t.path==extra) return t.cached && t.info.bytes==bytes;
            return false;
        };
        wait([&]{return lib.active()->size()==4 && cachedSize(fs::file_size(extra));},"detect new file in subfolder");
        require(lib.active()->items.front().path==extra && lib.current()->path==playingPath &&
                app.playing() && app.player_.state().seconds>=1.,"sorted insertion preserves actual playback");
        app.stop();
        std::ofstream(extra,std::ios::app|std::ios::binary)<<"ab";
        wait([&]{return cachedSize(fs::file_size(extra));},"refresh modified file metadata");
        fs::remove(extra);
        wait([&]{return lib.active()->size()==3 && !app.pendingTags_ && lib.current()->cached;},"detect deletion");
        require(lib.active()->excluded.contains(dir/L"唱片"/L"02.mp3"),"preserve user exclusion");
        lib.theme=9;
        lib.session.split=.57f;
        app.playback_.seconds=2.5;
        app.saveSession();
    }
    void albumPositions(const fs::path& dir,bool restore) {
        app.statePath_=dir/L"albums.playlist";
        auto& lib=app.lib_;
        const Bands spoken{2,-4,6,1,-2};
        const auto music=presets[4].gains.resample(12);
        auto settings=[&](double rate,const Bands& gains,int preset) {
            require(lib.rate==rate && lib.gains==gains && lib.selectedPreset==preset,
                    "album restores speed, band count, live curve and selected preset together");
        };
        if (restore) {
            app.start({});
            require(!app.playing() && !app.player_.active() && lib.groups.size()==2,
                    "restoring multiple positions does not start playback");
            settings(.5,spoken.resample(3),0);
            app.changeEqCount(spoken.size());
            settings(.5,spoken,0);
            require(lib.currentPreset() && lib.currentPreset()->gains!=lib.gains,
                    "restoring a draft does not overwrite its named preset");
        } else {
            lib.volume=0;
            lib.rate=.5;
            lib.userPresets.push_back({L"朗读",Bands{2,-4,1,1,-2}});
            const Paths songs{dir/L"唱片"/L"01.wav",dir/L"唱片"/L"02.mp3"};
            lib.create(L"甲").append(songs);
            lib.create(L"乙").append(songs);
            app.rebuild();
        }
        const int a=lib.groups[0].id,b=lib.groups[1].id;
        auto press=[&](int id) { app.click({Control::groupPlay,app.rowIndex({id})}); };
        auto playingAt=[&](int id,int track,double seconds) {
            require(lib.activeId==id && lib.active()->current==track && app.opening_ &&
                    std::abs(app.pendingSeek_-seconds)<.002,"album opens the expected song at the saved time");
            wait([&]{return !app.opening_ && app.playing();},"album decoder ready");
            require(std::abs(app.player_.state().seconds-seconds)<.4,"album decoder seeks to bookmark");
            wait([&]{return std::abs(app.player_.state().rate-lib.rate)<.001;},
                 "Windows graph uses the restored speed");
        };
        if (!restore) {
            app.click({Control::row,app.rowIndex({a,1})});
            playingAt(a,1,0);
            app.click({Control::eqUser,0});
            app.setBands(spoken);
            settings(.5,spoken,0);
            press(a);
            require(!app.playing(),"active header still pauses");
            app.seek(2.625);
            app.click({Control::group,app.rowIndex({a})});
            settings(.5,spoken,0);
            press(b);
            settings(1.,Bands{},-1);
            playingAt(b,0,0);
            press(b);
            app.setRate(1.75);
            app.changeEqCount(12);
            app.click({Control::eqPreset,4});
            settings(1.75,music,-1);
            app.seek(4.25);
            press(a);
            playingAt(a,1,2.625);
            settings(.5,spoken,0);
            require(!lib.active()->expanded,"resuming keeps the album collapsed");
            // Leave a playing track after a seek, and switch again before
            // Windows finishes opening the second decoder.
            app.seek(3.5);
            press(b);
            require(app.opening_ && std::abs(app.pendingSeek_-4.25)<.002,"independent second position");
            settings(1.75,music,-1);
            app.setBands({-5,3,1,-6,6,-2,4,-6,7,0,2,3});
            app.changeEqCount(3);
            app.setRate(1.37);
            app.seek(5.125);
            press(a);
            const auto position=app.pendingSeek_;
            require(std::abs(position-3.5)<.25,"use live playback time, not the last UI tick");
            playingAt(a,1,position);
            settings(.5,spoken,0);
            press(a);
            app.seek(3.5);
            app.changeEqCount(3);
            require(app.saveSession(),"save two albums");
        } else {
            require(lib.activeId==a && lib.active()->current==1 && std::abs(app.playback_.seconds-3.5)<.002,
                    "restore last active album paused");
            press(a);
            playingAt(a,1,3.5);
            press(b);
            playingAt(b,0,5.125);
            const Bands custom{-5,3,1,-6,6,-2,4,-6,7,0,2,3};
            settings(1.37,custom.resample(3),-1);
            app.changeEqCount(12);
            settings(1.37,custom,-1);
            app.click({Control::groupMore,app.rowIndex({a})});
            app.runOption(0);
            playingAt(a,0,0);
            settings(.5,spoken,0);
            app.click({Control::row,app.rowIndex({b,0})});
            playingAt(b,0,0);
            settings(1.37,custom,-1);
        }
        app.stop();
    }
    void albumTags(const fs::path& dir,bool restore) {
        app.statePath_=dir/L"album-tags.playlist";
        auto& lib=app.lib_;
        const auto folder=dir/L"文件夹与专辑标签不同";
        const auto a=folder/L"01.mp3",b=folder/L"02.mp3",blank=folder/L"03.wav",extra=folder/L"04.mp3";
        if (restore) {
            app.start({});
            const auto& list=lib.groups.at(1);
            require(!app.pendingTags_,"restore tags without re-reading");
            require(list.sorting==TrackSort{SortField::album,true} && list.items.at(0).path==extra &&
                    list.items[1].path==b && list.items[2].path==a && list.items[3].path==blank,
                    "restore descending order by album name");
            require(list.items[3].album && !list.items[3].hasAlbum() && list.items[2].hasAlbum() &&
                    *list.items[2].album==L"Acoustic","restore known missing and present album names");
            require(lib.defaultAlbum().items.at(0).hasAlbum() && *lib.defaultAlbum().items[0].album==L"Acoustic" &&
                    !lib.defaultAlbum().items.at(1).album,"only a changed file refreshes its copy among the singles");
            app.showDetails({lib.defaultId,1});
            wait([&]{return !app.pendingTags_;},"read one missing tag from the details panel");
            require(lib.defaultAlbum().items[1].hasAlbum() && *lib.defaultAlbum().items[1].album==L"Morning",
                    "details can fill an old cache without sorting");
            return;
        }
        fs::create_directories(folder);
        auto tag=[&](const fs::path& path,const wchar_t* name) {
            if (!fs::exists(path)) fs::copy_file(dir/L"唱片"/L"02.mp3",path);
            auto file=StorageFile::GetFileFromPathAsync(path.native()).get();
            auto props=file.Properties().GetMusicPropertiesAsync().get();
            props.Album(name);
            props.SavePropertiesAsync().get();
        };
        tag(a,L"蓝色时光");
        tag(b,L"Morning");
        fs::copy_file(dir/L"唱片"/L"01.wav",blank);
        lib.defaultAlbum().append({a,b});
        auto& list=lib.create(L"我的混合歌单");
        list.append({a,b,blank});
        // Simulate an older cache. Only the requested collection should
        // fetch the missing tag, even for a file also listed as a single.
        for (auto group:{&list,&lib.defaultAlbum()}) for (auto& t:group->items) {
            t.updateStamp(fileStamp(t.path));
            t.cached=true;
            t.artist=L"已缓存";
            t.duration=8.125;
        }
        app.rebuild();
        require(!app.pendingTags_,"opening an old library does not rescan cached tracks");
        auto sort=[&](bool reverse) {
            app.click({Control::groupSort,app.rowIndex({list.id})});
            app.click({reverse?Control::sortDesc:Control::sortAsc,static_cast<int>(SortField::album)});
        };
        auto done=[&] {return !app.pendingTags_ && app.pendingSorts_.empty() && app.refreshing_.empty();};
        sort(false);
        wait(done,"read embedded album tags");
        require(list.items[0].path==b && list.items[1].path==a && list.items[2].path==blank &&
                list.items[1].hasAlbum() && *list.items[1].album==L"蓝色时光" &&
                list.items[0].artist==L"已缓存" && list.items[0].duration==8.125 &&
                list.items[2].album && !list.items[2].hasAlbum() && !lib.defaultAlbum().items[0].album,
                "sort by embedded album, keeping old metadata and missing tags last");
        sort(true);
        require(done() && list.items[0].path==a && list.items[2].path==blank,"reverse from cache");
        tag(extra,L"远方");
        list.append({extra});
        app.rebuild();
        wait(done,"read album from a new import");
        require(list.items.front().path==extra && list.items.front().hasAlbum() &&
                *list.items.front().album==L"远方","new tracks join the saved album order");
        tag(a,L"Acoustic");
        fs::last_write_time(a,fs::last_write_time(a)+std::chrono::seconds(2));
        app.refreshGroup(list.id);
        app.refreshGroup(lib.defaultId);
        wait(done,"refresh after changing just the album tag");
        require(list.items[1].path==b && list.items[2].path==a &&
                list.items[2].hasAlbum() && *list.items[2].album==L"Acoustic" &&
                list.items.back().path==blank && app.saveSession(),"re-sort after tag change and save");
    }
    void mixedPicker(const fs::path& dir) {
        app.statePath_=dir/L"picker-state";
        auto& lib=app.lib_;
        lib.volume=0;
        lib.session.directory=dir/L"唱片";
        int id=lib.create(L"选中的专辑").id;
        app.choose(false,id);
        wait([&]{return !app.picker_.loading;},"browse directory");
        auto& picker=app.picker_;
        require(picker.entries.size()==4 && picker.entries.front().folder,"folders first in picker");
        app.choosePaths();
        require(app.panel_==Panel::picker && !picker.warning.empty(),"reject implicit directory import");
        app.pickerSelect(0,false,false);
        app.pickerSelect(1,false,true);
        app.click({Control::recursive});
        app.click({Control::accept});
        wait([&]{return app.adding_.empty() && !app.pendingTags_ && !app.opening_ && app.playing();},"mixed file and folder import");
        require(lib.groups.size()==1 && lib.activeId==id && lib.find(id)->size()==2 &&
                lib.current()->path.filename()==L"01.wav" && lib.active()->folders.size()==1 &&
                !lib.active()->folders[0].recursive,"mixed file/folder selection joins the target collection");
        app.stop();
        const auto manual=lib.current()->path;
        auto old=lib.current()->info.bytes;
        std::ofstream(manual,std::ios::app|std::ios::binary)<<"ab";
        wait([&]{return lib.current()->cached && lib.current()->info.bytes==old+2;},"track standalone file changes");
        auto renamed=manual.parent_path()/L"新名称.wav";
        fs::rename(manual,renamed);
        wait([&]{return lib.current()->path==renamed && lib.current()->displayName()==L"新名称" &&
                      !lib.current()->unavailable;},"update renamed standalone file");
        fs::rename(renamed,manual);
        wait([&]{return lib.current()->path==manual && !lib.current()->unavailable;},"restore original filename");

        const auto second=dir/L"第二个来源";
        const auto sub=second/L"下层";
        fs::create_directories(sub);
        makeWave(second/L"01.wav");
        makeWave(sub/L"02.wav");
        auto original=lib.active()->folders.front().root;
        fs::create_directories(original/L"不递归");
        makeWave(original/L"不递归"/L"不应出现.wav");
        lib.recursive=true;
        app.add({second,second,sub/L"02.wav"},id);
        wait([&]{return app.adding_.empty() && !app.pendingTags_ && lib.active()->size()==4;},"merge overlapping inputs");
        require(lib.groups.size()==1 && lib.active()->folders.size()==2 && lib.active()->folders[1].recursive &&
                !lib.active()->folders[0].recursive && lib.current()->path==sub/L"02.wav","mixed import starts the selected file");
        wait([&]{return !app.opening_ && app.playing();},"selected track starts");
        app.seek(2.);
        wait([&]{return app.player_.state().seconds>=1.95;},"seek before adding a folder to the active album");
        app.add({second},id);
        wait([&]{return app.adding_.empty();},"rescan the existing folder");
        require(!app.opening_ && app.playing() && lib.current()->path==sub/L"02.wav" &&
                app.player_.state().seconds>=1.95,"adding a folder keeps the playing track and position");
        app.add({second/L"01.wav"},id);
        wait([&]{return !app.opening_ && app.playing() && lib.current()->path==second/L"01.wav";},
             "explicitly adding an existing track to its album plays that track");
        app.stop();
        app.saveSession();
        Library copy;
        copy.load(app.statePath_);
        require(copy.active() && copy.active()->folders.size()==2 && copy.active()->folders[0].root==original &&
                copy.active()->folders[1].root==second && copy.active()->folders[1].recursive &&
                !copy.active()->folders[0].recursive,"persist multiple folders");

        auto refresh=[&] {
            app.click({Control::groupMore,0});
            const auto& options=app.popup_.options;
            auto refresh=std::find_if(options.begin(),options.end(),[](const auto& o){return o.action==Action::refreshAlbum;});
            require(refresh!=options.end(),"refresh in album menu");
            app.runOption(static_cast<int>(refresh-options.begin()));
            require(app.refreshing_.contains(id),"refresh submitted");
            wait([&]{return app.refreshing_.empty() && !app.pendingTags_;},"manual refresh completion");
        };
        auto present=[&](const fs::path& p) {
            const auto& items=lib.active()->items;
            return std::any_of(items.begin(),items.end(),[&](auto& song){return song.path==p;});
        };
        fs::rename(sub/L"02.wav",sub/L"第十集.wav");
        fs::remove(manual);
        std::ofstream(second/L"01.wav",std::ios::app|std::ios::binary)<<"cd";
        refresh();
        require(lib.active()->size()==3 && !present(manual) && present(second/L"01.wav") &&
                !present(sub/L"02.wav") && present(sub/L"第十集.wav") &&
                lib.active()->items.front().info.bytes==fs::file_size(second/L"01.wav"),
                "refresh handles exact path, deletion, rename and size change");

        fs::rename(second/L"01.wav",second/L"01.WAV");
        refresh();
        require(present(second/L"01.WAV") && lib.current()->path==second/L"01.WAV",
                "adopt filename case without losing current selection");
        fs::rename(original,dir/L"暂时离线");
        fs::remove(sub/L"第十集.wav");
        refresh();
        require(lib.active()->size()==2 && !present(sub/L"第十集.wav") && present(original/L"04.flac"),
                "an offline folder does not prevent refreshing another source");
        fs::rename(dir/L"暂时离线",original);
        refresh();
        require(!lib.active()->items.back().unavailable,"recover an offline folder");
        app.clearGroup(id,false);
        app.acceptPopup();
        require(lib.groups.size()==1 && !lib.find(id)->size() && lib.find(id)->folders.empty(),"clear linked folders");
    }
    void addRoutes(const fs::path& dir) {
        app.statePath_=dir/L"routes-state";
        const auto root=dir/L"混选";
        auto a=root/L"故事甲", b=root/L"故事乙";
        fs::create_directories(a);
        fs::create_directories(b);
        for (auto file:{root/L"10.wav",root/L"1.wav",a/L"2.wav",b/L"3.wav"}) makeWave(file);
        auto& lib=app.lib_;
        lib.volume=0;
        lib.session.directory=root;
        const auto existing=lib.create(L"已有专辑").id;
        app.add({dir/L"唱片"/L"03.m4a"},existing);
        wait([&]{return app.playing() && !app.opening_;},"existing group playback");
        app.click({Control::add});
        wait([&]{return !app.picker_.loading;},"global picker");
        require(!app.picker_.destination && app.picker_.entries.size()==4,"main + ignores current selection");
        for (int i=0;i<4;++i) app.pickerSelect(i,false,true);
        const auto selected=app.picker_.entries[2].path;
        app.click({Control::accept});
        wait([&]{return app.adding_.empty() && !app.pendingTags_ && !app.opening_ && app.playing();},"global mixed import");
        require(lib.defaultAlbum().size()==2 && lib.defaultAlbum().items.front().path==root/L"1.wav" &&
                lib.groups.size()==4 && lib.find(existing)->size()==1 &&
                lib.groups[2].folders.size()==1 && lib.groups[3].folders.size()==1 &&
                lib.groups[2].folders.front().root!=lib.groups[3].folders.front().root &&
                lib.groups[2].size()==1 && lib.groups[3].size()==1 && lib.current()->path==selected &&
                lib.activeId==lib.defaultId && lib.active()->name==L"默认专辑",
                "one album per folder, selected file plays in default album");
        for (int i:{2,3}) require(lib.groups[i].name==lib.groups[i].folders[0].root.filename(),
                                  "folder collection name");

        const auto groupIndex=app.rowIndex({existing});
        require(groupIndex==3 && app.rows_.front()==Row{lib.defaultId},"top-level rows");
        app.click({Control::groupSort,groupIndex});
        app.click({Control::sortDesc,static_cast<int>(SortField::bytes)});
        require(lib.find(existing)->sorting==TrackSort{SortField::bytes,true},"choose size before importing");
        lib.targetId=lib.groups.back().id;
        app.click({Control::groupAdd,groupIndex});
        wait([&]{return !app.picker_.loading;},"collection picker");
        require(app.picker_.destination==existing,"collection + uses clicked row even if another group is selected");
        for (int i=0;i<4;++i) app.pickerSelect(i,false,true);
        app.click({Control::accept});
        wait([&]{return app.adding_.empty() && !app.pendingTags_ && !app.opening_ && app.playing();},"collection mixed import");
        require(lib.groups.size()==4 && lib.find(existing)->size()==5 && lib.find(existing)->folders.size()==2 &&
                lib.defaultAlbum().size()==2 && lib.activeId==existing && lib.current()->path==selected,"collection + keeps all inputs in one collection");
        const auto& tracks=lib.find(existing)->items;
        require(app.pendingSorts_.empty() && app.playing() &&
                std::is_sorted(tracks.begin(),tracks.end(),[](const auto& a,const auto& b){
                    return a.info.bytes>b.info.bytes;
                }),"async metadata completes the clicked album's size sort without interrupting playback");
        require(app.rowIndex({existing})==groupIndex && app.rows_==lib.rows() && lib.groups.front().id==lib.defaultId,
                "switching playback preserves the displayed and saved album order");
        app.click({Control::group,app.rowIndex({existing})});
        require(!lib.find(existing)->expanded && app.rows_[2]==Row{lib.defaultId,1},"collapse independent of singles");
        app.click({Control::row,app.rowIndex({lib.defaultId,0})});
        wait([&]{return app.playing() && !app.opening_ && lib.activeId==lib.defaultId;},"play default album song");
        app.step(1);
        wait([&]{return app.playing() && !app.opening_ && lib.current()->path==root/L"10.wav";},"step among loose tracks");
        app.toggle();
        app.seek(2.);
        wait([&]{return app.player_.state().seconds>1.9;},"seek top-level track");
        app.saveSession();
        app.stop();
    }
    void restoreRoutes(const fs::path& dir) {
        app.statePath_=dir/L"routes-state";
        auto& lib=app.lib_;
        app.start({});
        require(lib.defaultAlbum().size()==2 && lib.groups.size()==4 && !lib.groups[1].expanded &&
                lib.activeId==lib.defaultId && lib.current()->path.filename()==L"10.wav" &&
                lib.current()->cached && lib.current()->info.bytes && app.playback_.seconds>1.9 &&
                !app.playing() && !app.pendingTags_, "restore loose tracks, position and existing groups");
        require(!lib.active()->advance(1,true),"end top-level playback without entering groups");
        app.removeTrack({lib.defaultId,0});
        require(lib.defaultAlbum().size()==1 && lib.groups[1].size()==5 && lib.current()->path.filename()==L"10.wav",
                "separate removal of a shared file");
        app.click({Control::clearAll});
        app.click({Control::accept});
        require(!lib.defaultId && lib.groups.empty() && lib.rows().empty() &&
                fs::exists(dir/L"混选"/L"10.wav"),"clear all keeps audio on disk");
        app.add({dir/L"混选"/L"1.wav"});
        wait([&]{return app.playing() && !app.opening_;},"first single starts");
        require(lib.groups.size()==1 && lib.defaultAlbum().size()==1 && lib.activeId==lib.defaultId,"first single creates default album");
        app.saveSession();
        app.stop();
        Library onlySingles;
        onlySingles.load(app.statePath_);
        require(onlySingles.groups.size()==1 && onlySingles.activeId==onlySingles.defaultId && onlySingles.current() &&
                onlySingles.current()->path==dir/L"混选"/L"1.wav" && onlySingles.rows().size()==2,
                "save and restore just the default album");
        const auto root=dir/L"混选";
        const auto empty=dir/L"空文件夹";
        fs::create_directory(empty);
        app.add({empty,root/L"故事甲",root/L"故事乙"},0,App::ImportSource::drop);
        require(app.panel_==Panel::confirm,"folder drop asks about subfolders");
        app.acceptPopup();
        wait([&]{return app.adding_.empty();},"scan all dropped folders");
        require(lib.groups.size()==4 && !lib.groups[1].size() && lib.groups[2].size()==1 && lib.groups[3].size()==1 &&
                !app.playing() && !app.opening_ && !app.player_.active() && lib.current()->path==root/L"1.wav",
                "dropping empty and populated folders leaves playback stopped");
        app.add({root/L"故事乙"});
        app.add({root/L"1.wav"});
        wait([&]{return app.adding_.empty() && app.playing() && !app.opening_;},"finish superseded import");
        require(lib.activeId==lib.defaultId && lib.active()->size()==1 && lib.current()->path==root/L"1.wav",
                "later explicit file wins over a pending folder scan");
        app.toggle();
        app.seek(2.);
        wait([&]{return app.player_.state().seconds>1.9;},"pause before repeat open");
        app.add({root/L"1.wav"});
        wait([&]{return !app.opening_ && app.playing();},"opening the paused file again starts playback");
        require(lib.active()->size()==1 && app.player_.state().seconds<1.5,"duplicate starts from the beginning");
        app.stop();
    }
    void openFromExplorer(const fs::path& dir) {
        const auto root=dir/L"关联打开";
        fs::create_directories(root/L"同名");
        const auto shared=root/L"03.wav",different=root/L"同名"/L"03.wav";
        const auto a=root/L"01.wav",b=root/L"02.wav";
        for (auto file:{shared,different,a,b}) makeWave(file);
        app.statePath_=dir/L"open-state";
        Library seed;
        seed.volume=0;
        seed.create(L"不同文件").append({different});
        auto& first=seed.create(L"第一张");
        first.append({different,shared});
        first.expanded=false;
        first.resumeSeconds=3.;
        first.savedPlayback=PlaybackSettings{1.25,Bands{2,0,-1},-1};
        seed.create(L"第二张").append({shared});
        seed.activeId=seed.groups.back().id;
        require(seed.save(app.statePath_),"save overlapping albums");

        auto& lib=app.lib_;
        app.start({root/L"同名"/L".."/L"03.WAV"});
        wait([&]{return !app.opening_ && app.playing();},"cold open of an existing track");
        const int one=lib.groups[1].id,two=lib.groups[2].id;
        require(!lib.defaultId && lib.activeId==one && lib.targetId==one && lib.active()->expanded &&
                lib.current()->path==shared && lib.rate==1.25 && app.player_.state().seconds<2.,
                "match full paths in album order, expand the album and play from the start");
        app.seek(2.);
        wait([&]{return app.player_.state().seconds>=1.95;},"seek before locating");
        app.click({Control::group,app.rowIndex({one})});
        require(!lib.active()->expanded && app.ui_[Control::locateTrack].width()>0,"folded album keeps its ordinal");
        app.click({Control::locateTrack});
        require(lib.active()->expanded && !app.opening_ && app.playing() && app.player_.state().seconds>=1.95 &&
                lib.current()->path==shared,"locating a track keeps the live decoder and position");

        require(lib.move({two},{0,0})==Row{two},"reorder the albums");
        lib.find(two)->expanded=false;
        app.rebuild(false);
        require(app.rowIndex({two})==0 && app.rowIndex({one})>0 && lib.groups.front().id==two,
                "the first displayed album agrees with the order used for file associations");
        app.add({root/L"同名"/L".."/L"03.WAV"},0,App::ImportSource::drop);
        wait([&]{return !app.opening_ && app.playing();},"play a dropped file from the first matching album");
        require(!lib.defaultId && lib.activeId==two && lib.active()->expanded && lib.current()->path==shared &&
                lib.active()->size()==1,"dropping an existing file respects saved order without creating an album");
        app.add({shared,b},0,App::ImportSource::open);
        require(lib.activeId==two && app.rowIndex({lib.defaultId})==0 && app.rowIndex({two})<app.rowIndex({one}) &&
                lib.current()->path==shared && lib.defaultAlbum().size()==1 &&
                lib.defaultAlbum().items.front().path==b,"honor the new order and import only the unknown file");
        app.add({b,a,shared},0,App::ImportSource::open);
        require(lib.activeId==lib.defaultId && lib.current()->path==b && lib.active()->current==1 &&
                lib.active()->size()==2,"keep the first requested file selected after sorting new arrivals");
        app.add({shared});
        require(lib.activeId==lib.defaultId && lib.active()->size()==3 && lib.find(one)->size()==2 &&
                lib.find(two)->size()==1,"manual addition can put the same file into another album");

        const auto earlier=root/L"00.wav",later=root/L"04.wav";
        makeWave(earlier);
        makeWave(later);
        app.add({b,later},two,App::ImportSource::drop);
        require(lib.activeId==lib.defaultId && lib.current()->path==b && lib.find(two)->size()==2 &&
                lib.find(two)->items.back().path==later,"only unknown dropped files go to the target album");
        app.add({later,b,earlier},two,App::ImportSource::drop);
        require(lib.activeId==two && lib.current()->path==later && lib.active()->current==2 &&
                lib.active()->size()==3,"keep the first dropped track selected when the target album sorts");
        app.add({a,root/L"同名"},two,App::ImportSource::drop);
        require(app.panel_==Panel::confirm && lib.activeId==two,"mixed drops wait for folder confirmation");
        app.acceptPopup();
        wait([&]{return app.adding_.empty() && !app.opening_ && app.playing();},"finish mixed drop");
        require(lib.activeId==lib.defaultId && lib.current()->path==a && lib.find(two)->size()==4 &&
                lib.find(two)->linked(different),"folder confirmation preserves lookup for dropped singles");
        app.stop();
    }
    void defaultAlbumLifecycle(const fs::path& dir) {
        app.statePath_=dir/L"default-state";
        auto& lib=app.lib_;
        lib.volume=0;
        app.start({});
        const auto folder=dir/L"默认专辑测试";
        fs::create_directory(folder);
        const auto first=folder/L"01.wav",second=folder/L"02.wav";
        makeWave(first);
        makeWave(second);
        app.add({folder/L"missing.wav"});
        require(app.defaultAlbumLabel()==L"默认专辑" && !lib.defaultId && lib.groups.empty() && app.rows_.empty(),
                "startup, display hints and invalid paths leave the default album absent");
        app.add({folder});
        wait([&]{return app.adding_.empty();},"import a folder without activating it");
        const int other=lib.targetId;
        require(lib.find(other) && lib.find(other)->size()==2 && !lib.activeId && !app.playing() && !app.opening_,
                "a folder creates an album without starting a track");
        app.add({first},other);
        wait([&]{return !app.opening_ && app.playing();},"play an explicit single in the chosen album");
        require(!lib.defaultId && lib.groups.size()==1 && lib.activeId==other && lib.current()->path==first,
                "a folder or explicit destination needs no default album");
        app.toggle();
        app.seek(2.);
        wait([&]{return app.player_.state().seconds>=1.95;},"pause in the target album");
        const auto extra=dir/L"拖入专辑";
        fs::create_directory(extra);
        makeWave(extra/L"00.wav");
        app.add({extra},other,App::ImportSource::drop);
        app.acceptPopup();
        wait([&]{return app.adding_.empty() && lib.find(other)->size()==3;},"scan a folder dropped on the album");
        require(!app.opening_ && !app.playing() && lib.activeId==other && lib.current()->path==first &&
                app.player_.state().seconds>=1.95,"new tracks sorted before a paused song do not start or rewind it");
        app.add({first,second});
        wait([&]{return !app.opening_ && !app.pendingTags_ && app.playing();},"default album playback");
        const int id=lib.defaultId;
        require(id && lib.activeId==id && lib.groups.size()==2,"first loose files create one album");
        auto command=[&](Action action) {
            const int header=app.rowIndex({id});
            require(header>=0,"default album header accessible");
            app.click({Control::groupMore,header});
            const auto& options=app.popup_.options;
            auto it=std::find_if(options.begin(),options.end(),[&](const auto& option){return option.action==action;});
            require(it!=options.end(),"standard album command available");
            app.runOption(static_cast<int>(it-options.begin()));
        };
        command(Action::rename);
        SetWindowTextW(app.edit_,L"我的收藏");
        app.acceptPopup();
        app.click({Control::groupSort,app.rowIndex({id})});
        app.click({Control::sortDesc,static_cast<int>(SortField::chapter)});
        require(app.defaultAlbumLabel()==L"「我的收藏」" && lib.active()->items.front().path==second &&
                lib.current()->path==first,"rename and sort the playing default album");
        command(Action::empty);
        app.acceptPopup();
        require(app.rowIndex({id})<0 && lib.targetId==other && app.saveSession(),"hide an emptied default album");
        Library copy;
        require(copy.load(app.statePath_) && copy.rows(true).size()==1 && copy.find(copy.defaultId) &&
                copy.find(copy.defaultId)->name==L"我的收藏","hidden default album keeps its name across restarts");
        app.add({first});
        require(lib.activeId==id && app.rowIndex({id})>=0 && lib.active()->name==L"我的收藏",
                "next single restores the edited album");
        app.removeTrack({id,0});
        require(app.rowIndex({id})<0,"removing the last song hides the header");
        app.add({second});
        command(Action::erase);
        app.acceptPopup();
        require(!lib.defaultId && !lib.find(id) && lib.groups.size()==1 && app.saveSession() &&
                copy.load(app.statePath_) && !copy.defaultId,"delete without recreating on save or load");
        app.add({first});
        require(lib.defaultId && lib.defaultId!=id && lib.active()->name==L"默认专辑" &&
                lib.active()->size()==1,"next import after deletion starts a fresh album");
        app.stop();
    }
    void dragLists(const fs::path& dir) {
        app.statePath_=dir/L"drag-state";
        auto& lib=app.lib_;
        lib.volume=0;
        const auto song=dir/L"2.wav";
        makeWave(song);
        makeWave(dir/L"1.wav");
        makeWave(dir/L"3.wav");
        const int loose=lib.defaultAlbum().id;
        lib.defaultAlbum().append({dir/L"1.wav",song});
        int x=lib.create(L"自选").id,y=lib.create(L"珍藏").id;
        lib.find(x)->append({dir/L"3.wav"});
        app.rebuild();
        auto mouse=[&](UINT msg,Point p){
            app.handle(msg,msg==WM_LBUTTONUP?0:MK_LBUTTON,
                MAKELPARAM(std::lround(p.x*app.scale_),std::lround(p.y*app.scale_)));
        };
        auto at=[&](Row row){
            const int index=app.rowIndex(row);
            require(index>=0,"drag row exists");
            const auto rect=app.ui_.row(index,app.scroll_);
            return Point{rect.left+68,rect.cy()};
        };
        auto drag=[&](Row from,Point to){
            mouse(WM_LBUTTONDOWN,at(from));
            mouse(WM_MOUSEMOVE,to);
            require(app.drag_.active() && app.drag_.source==from,"drag activates");
            mouse(WM_LBUTTONUP,to);
            require(!app.drag_.active(),"drag finishes");
        };
        auto point=at({loose,1});
        mouse(WM_LBUTTONDOWN,point);
        point.x+=2;
        mouse(WM_MOUSEMOVE,point);
        require(!app.drag_.active(),"click tolerance");
        mouse(WM_LBUTTONUP,point);
        wait([&]{return !app.opening_ && app.playing() && lib.current() && lib.current()->cached;},
             "play loose track by ordinary click");
        app.toggleSpectrum();
        require(!lib.session.showSpectrum && app.spectrumRunning_ && !app.clockPeriod_ && app.playingMarkBounds().width()>0,
                "visible track keeps its own meter when the large graph is hidden");
        app.syncPlaybackTimers(true);
        require(!app.spectrumRunning_ && !app.clockPeriod_,"minimizing stops both playback timers");
        app.syncPlaybackTimers(false);
        app.setRate(1.25);
        app.setBands({1,-3,5});
        require(lib.rate==1.25 && lib.gains==Bands{1,-3,5},"adjust the playing single");
        app.seek(2.);
        wait([&]{return app.player_.state().seconds>=1.95;},"position before dragging");
        auto uninterrupted=[&]{
            require(!app.opening_ && app.playing() && app.player_.state().seconds>=1.95 &&
                    lib.current() && lib.current()->path==song && lib.current()->cached,
                    "playing track remains open and keeps position and cache");
        };
        auto graphRate=[&](double expected){
            // AudioGraph exposes the new speed on the next audio quantum.
            wait([&]{return std::abs(app.player_.state().rate-expected)<.001;},
                 "moving switches the actual playback speed");
        };
        graphRate(1.25);
        drag({loose,1},at({x}));
        require(lib.defaultAlbum().savedPlayback==PlaybackSettings{1.25,Bands{1,-3,5},-1},
                "moving out of singles retains their settings");
        require(lib.activeId==x && lib.active()->current==1 && lib.defaultAlbum().size()==1,"drop on header");
        require(lib.gains==Bands{} && lib.rate==1.,
                "moving the playing single applies the destination album's settings in place");
        graphRate(1.);
        app.setRate(.75);
        app.setBands({-6,2,4,-1});
        graphRate(.75);
        uninterrupted();
        drag({x,1},at({x,0}));
        require(lib.active()->current==0,"drag playing song before its neighbour");
        app.menu({Control::group,app.rowIndex({x})},at({x}));
        require(app.popup_.options.at(2).action==Action::sortNumbers,"menu offers automatic sorting");
        app.runOption(2);
        require(!lib.find(x)->manualOrder && lib.find(x)->sorting==TrackSort{SortField::chapter},
                "restore numeric order still chooses ascending chapter sorting");
        uninterrupted();
        for (bool desc:{true,false}) {
            app.click({Control::groupSort,app.rowIndex({x})});
            app.click({desc?Control::sortDesc:Control::sortAsc,static_cast<int>(SortField::chapter)});
            require(lib.active()->current==(desc?1:0),"current track moves with chapter direction");
            uninterrupted();
        }
        lib.find(y)->expanded=false;
        app.rebuild(false);
        drag({x,0},at({y}));
        require(lib.activeId==y && !lib.active()->expanded && lib.find(x)->size()==1,"drop into folded collection");
        require(!app.spectrumRunning_ && app.clockPeriod_ && !app.playingMarkBounds().width(),
                "no FFT refresh when neither graph nor playing row is visible");
        graphRate(1.);
        uninterrupted();
        auto header=at({y});
        mouse(WM_LBUTTONDOWN,header);
        mouse(WM_LBUTTONUP,header);
        require(lib.active()->expanded,"click on header unfolds");
        app.reveal(app.rowIndex({y,0}));
        require(app.spectrumRunning_,"revealing the playing track restarts the four bars");
        app.toggleSpectrum();
        drag({y,0},{app.ui_.list.cx(),app.ui_.headerY});
        require(lib.activeId==loose && lib.defaultAlbum().current==0 && !lib.find(y)->size(),"move to outer area");
        require(lib.gains==Bands{1,-3,5} && lib.rate==1.25,"ungrouped tracks keep a separate speed and EQ");
        graphRate(1.25);
        uninterrupted();
        drag({loose,0},at({loose,1}));
        require(lib.defaultAlbum().current==1,"reorder outer tracks");
        drag({loose,1},{app.ui_.list.left-40,app.ui_.headerY});
        require(lib.defaultAlbum().current==1 && lib.defaultAlbum().size()==2,"release outside cancels");
        header=at({x});
        mouse(WM_LBUTTONDOWN,header);
        mouse(WM_MOUSEMOVE,{header.x+9,header.y});
        require(app.rows_==lib.rows(true) && app.drag_.active(),"fold temporarily during group drag");
        mouse(WM_LBUTTONUP,at({y}));
        require(lib.groups[1].id==y && lib.groups[2].id==x && app.rowIndex({x,0})>=0,
                "move whole collection and keep expansion");
        uninterrupted();
        app.saveSession();
        Library restored;
        restored.load(app.statePath_);
        require(restored.groups[1].name==L"珍藏" && restored.current() && restored.current()->path==song &&
                restored.session.playing && restored.session.position>=1.9,"save playback after moves");
        restored.activate(restored.groups[2].id);
        require(restored.rate==.75 && restored.gains==Bands{-6,2,4,-1},"settings follow a reordered album");
        // The visible headers are below two expanded tracks. Releasing at
        // the previous header must not accidentally select the end gap.
        drag({x},at({y}));
        require(lib.groups[1].id==x && lib.groups[2].id==y && app.rowIndex({x})<app.rowIndex({y}),
                "dragging one visible album up across expanded rows moves it above its neighbour");
        drag({loose},at({x}));
        require(lib.groups[0].id==x && lib.groups[1].id==loose && app.rows_==lib.rows() &&
                app.ui_.playingRow==app.rowIndex({loose}) && app.ui_.frozenRow<0,
                "a dragged playing album stays in its new position on release");
        require(app.saveSession(),"save the moved playing album");
        Library reordered;
        reordered.load(app.statePath_);
        require(reordered.groups.size()==3 && reordered.groups[0].name==L"自选" &&
                reordered.groups[1].id==reordered.activeId && reordered.activeId==reordered.defaultId &&
                reordered.current() && reordered.current()->path==song,
                "reload preserves the displayed album order and the playing song");
        drag({x},at({loose}));
        require(lib.groups.front().id==loose && app.ui_.frozenRow==0 && app.rows_==lib.rows(),
                "moving another album across the playing album updates its sticky position");
        uninterrupted();
        for (int i=0;i<14;++i) lib.create(std::to_wstring(i));
        app.rebuild(false);
        drag({y},at({x}));
        require(lib.groups[1].id==y && lib.groups[2].id==x && app.rows_==lib.rows(),
                "a long folded list keeps the destination under the pointer");
        const auto beforeDragDisplay=lib.session.display;
        lib.session.display.size=17;
        lib.session.display.spacing=9;
        lib.session.display.height=66;
        app.layout();
        require(app.ui_.rowHeight==66,"use the manual row height for sticky album moves");
        const int next=lib.groups[3].id;
        app.scrollTo(5*app.ui_.rowHeight);
        require(app.ui_.frozenRow==0 && app.rowIndex({next})==6,"scroll past the playing album");
        drag({loose},at({next}));
        require(lib.groups[2].id==next && lib.groups[3].id==loose && app.ui_.frozenRow<0 &&
                app.ui_.row(app.rowIndex({next}),app.scroll_).top==app.ui_.list.top,
                "dropping a sticky album reveals its new neighbour and natural position");
        app.scrollTo(6*app.ui_.rowHeight);
        require(app.ui_.frozenRow==app.rowIndex({loose}) && app.ui_.frozenRow>0,"pin the moved album");
        header=at({loose});
        mouse(WM_LBUTTONDOWN,header);
        header.x+=8;
        mouse(WM_MOUSEMOVE,header);
        mouse(WM_LBUTTONUP,header);
        require(lib.groups[3].id==loose && lib.active()->expanded && app.scroll_==6*app.ui_.rowHeight,
                "a horizontal slip on a later pinned header leaves it in place");
        drag({loose},{app.ui_.list.cx(),app.ui_.headerY});
        require(lib.groups.front().id==loose && app.scroll_==0 && app.rows_==lib.rows(),
                "the top drop area moves a later pinned album to the start");
        lib.session.display={FilenameTip::always,false,false,false,true,14,0};
        app.layout();
        require(app.ui_.rowHeight==24 && app.ui_.albumHeight==40,"compact tracks and album controls use different heights");
        uninterrupted();
        mouse(WM_LBUTTONDOWN,at({loose,0}));
        mouse(WM_MOUSEMOVE,{app.ui_.list.cx(),app.ui_.list.bottom-3});
        app.handle(WM_TIMER,App::dragTimer,0);
        require(app.scroll_>0,"drag at edge scrolls automatically");
        {
            TestKeyboard keyboard;
            app.key(VK_ESCAPE,false);
        }
        require(app.scroll_==0 && !app.drag_.active() && lib.defaultAlbum().size()==2,"escape restores scroll");
        // Start below expanded songs, scroll the folded albums to both ends
        // and release on the first insertion line without using the top bar.
        header=at({y});
        mouse(WM_LBUTTONDOWN,header);
        mouse(WM_MOUSEMOVE,{header.x,header.y-8});
        const auto list=app.ui_.list;
        require(app.drag_.active() && app.ui_.row(0,app.scroll_).top==list.top &&
                app.maxScroll()>0,"long folded list starts flush with the top");
        auto scrollEdge=[&](Point p) {
            mouse(WM_MOUSEMOVE,p);
            for (int i=0;i<24 && app.drag_.scrollSpeed;++i) {
                app.drag_.lastScroll-=std::chrono::milliseconds(60);
                app.handle(WM_TIMER,App::dragTimer,0);
            }
            require(!app.drag_.scrollSpeed,"album edge scrolling stops at the content boundary");
        };
        scrollEdge({list.cx(),list.bottom-2});
        const int last=static_cast<int>(app.rows_.size())-1;
        require(app.scroll_==app.maxScroll() && std::abs(app.ui_.row(last,app.scroll_).bottom+2-list.bottom)<.1f,
                "last album reaches the bottom without extra scroll space");
        const Point top{list.cx(),list.top+2};
        scrollEdge(top);
        require(app.scroll_==0 && app.ui_.row(0,app.scroll_).top==list.top &&
                app.drag_.target.slot.index==0 && app.drag_.target.line<=list.top,
                "scrolling back to the top keeps the first insertion line on the first album");
        mouse(WM_LBUTTONUP,top);
        require(lib.groups.front().id==y && app.rows_==lib.rows() && app.scroll_==0,
                "releasing at the top moves the album to the first position");
        lib.session.display=beforeDragDisplay;
        app.layout();
        uninterrupted();
        app.stop();
        std::cout<<"drag, fold, sort and transfer during continuous playback OK"<<std::endl;
    }
    void resume(const fs::path& dir,bool play) {
        app.statePath_=dir/L"state";
        app.start({});
        auto& lib=app.lib_;
        require(lib.current() && lib.current()->cached && !app.pendingTags_ && lib.active()->size()==3,
                "load cached metadata without reading all tags");
        require(lib.theme==9 && lib.session.split==.57f && !lib.active()->expanded &&
                lib.active()->excluded.size()==1,"restore view, group and exclusions");
        require(!app.playing() && !app.opening_ && !app.player_.active() && lib.session.position>=2.49,
                "launch is silent even after closing during playback");
        require(lib.currentPreset() && lib.currentPreset()->name==L"试听" &&
                lib.gains[1]==3 && lib.gains==lib.currentPreset()->gains,"restore custom EQ with playlist");
        require(app.playback_.seconds==lib.session.position && (play || app.playback_.seconds==2.5),
                "remember saved position without opening decoder");
        app.toggle();
        wait([&]{return app.playing() && !app.opening_ && app.player_.state().seconds>2.51;},"continue playback at saved time");
        app.saveSession();
        app.stop();
    }
};

int main() {
    auto dir=fs::temp_directory_path()/(L"MyMusic-session-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    auto hwnd=CreateWindowExW(0,L"STATIC",L"",0,0,0,856,584,HWND_MESSAGE,nullptr,nullptr,nullptr);
    if (!hwnd) return 2;
    winrt::init_apartment();
    int result=0;
    try {
        const auto durations=fixtures(dir);
        for (const auto& [audio,seconds]:durations) {
            auto level=measureFile(audio);
            std::cout<<audio.extension().string()<<" full level "<<level.rms<<std::endl;
            require(level.measured() && seconds>0,"Windows full-file decoding");
        }
        SessionTest(hwnd).run(dir,durations);
        SessionTest(hwnd).resume(dir,false);
        SessionTest(hwnd).resume(dir,true);
        SessionTest(hwnd).albumPositions(dir,false);
        SessionTest(hwnd).albumPositions(dir,true);
        SessionTest(hwnd).albumTags(dir,false);
        SessionTest(hwnd).albumTags(dir,true);
        SessionTest(hwnd).mixedPicker(dir);
        SessionTest(hwnd).addRoutes(dir);
        SessionTest(hwnd).restoreRoutes(dir);
        SessionTest(hwnd).openFromExplorer(dir);
        SessionTest(hwnd).defaultAlbumLifecycle(dir);
        SessionTest(hwnd).dragLists(dir);
    } catch (const winrt::hresult_error& e) {
        std::cerr << "error " << std::hex << e.code().value << ' ' << winrt::to_string(e.message()) << '\n';
        result=1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        result=1;
    }
    DestroyWindow(hwnd);
    winrt::uninit_apartment();
    std::error_code ec;
    fs::remove_all(dir,ec);
    return result;
}
