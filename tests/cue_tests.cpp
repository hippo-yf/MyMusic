#include "app.h"
#include "ape_reader.h"
#include "pcm_reader.h"
#include "cover_fixture.h"
#include "wave.h"
#include <winrt/base.h>
#include <All.h>
#include <MACLib.h>
#include <IAPETag.h>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace fs=std::filesystem;
using namespace cover_fixture;
static void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}
static bool closeTo(double a,double b) {return std::abs(a-b)<.00001;}

static void makeDisc(const fs::path& dir) {
    auto wav=dir/L"disc.wav",apeFile=dir/L"disc.ape";
    makeWave(wav);
    {
        // Known, non-musical PCM values on either side of the track boundary.
        std::fstream f(wav,std::ios::binary|std::ios::out|std::ios::in);
        f.seekp(44);
        for (int i=0;i<8*44100;++i) {
            const int16_t x=i<44100?8192:i==44100?-16384:2048;
            f.write(reinterpret_cast<const char*>(&x),2);
        }
    }
    require(CompressFileW(wav.c_str(),apeFile.c_str(),APE_COMPRESSION_LEVEL_FAST)==APE_ERROR_SUCCESS,
            "encode APE fixture");
    fs::remove(wav);
    std::unique_ptr<APE::IAPETag> tag(CreateIAPETagFromFilename(apeFile.c_str(),true));
    require(tag && !tag->SetFieldString(L"Title",L"整轨标题") &&
            !tag->SetFieldString(L"Album",L"Album") && !tag->SetFieldString(L"Artist",L"Artist"),"tag strings");
    auto cover=std::string("front.jpg\0",10)+bytes(covers::thumbnail(bitmapFixture(23,96,64)));
    require(!tag->SetFieldBinary(L"Cover Art (Front)",cover.data(),int(cover.size()),2),"tag artwork");
    require(!tag->SetFieldString(L"CUESHEET",L"TITLE \"Embedded\"\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"
        L"TRACK 02 AUDIO\nINDEX 01 00:02:00\n") && !tag->Save(),"save APEv2");
    tag.reset();
    std::ofstream(dir/L"专辑.cue",std::ios::binary)
        <<"PERFORMER \"演奏者\"\r\nTITLE \"外置分轨\"\r\nFILE \"disc.wav\" WAVE\r\n"
          "  TRACK 01 AUDIO\r\n    TITLE \"序曲\"\r\n    INDEX 01 00:00:00\r\n"
          "  TRACK 02 AUDIO\r\n    TITLE \"次曲\"\r\n    PERFORMER \"乙\"\r\n"
          "    INDEX 00 00:00:74\r\n    INDEX 01 00:01:00\r\n";
}

static void decode(const fs::path& path) {
    require(isAudio(path),"APE audio filter");
    auto info=ape::metadata(path);
    require(info.title==L"整轨标题" && info.artist==L"Artist" && info.album==L"Album" &&
            info.bits==16 && info.channels==1 && info.rate==44100 && closeTo(info.seconds,8),"APE metadata");
    require(!ape::picture(path,{}).empty(),"APE front cover");
    const auto embedded=cue::read(path);
    require(embedded.size()==2 && embedded[0].album==L"Embedded" && embedded[1].part.range.start==2,
            "embedded APE CUESHEET");
    std::array<float,8192> block{};
    PcmReader reader(path);
    require(reader.read(block,{})==block.size() && block.front()==.25f,"APE decode");
    reader.seek(1.);
    require(reader.read(block,{})==block.size() && block.front()==-.5f && block[1]==.0625f,"APE exact seek");
    reader.seek(0.);
    require(reader.read(block,{})==block.size() && block.front()==.25f,"APE rewind");
    PcmSlice first(path,{},{0,1});
    size_t samples=0;
    while (auto n=first.read(block,{})) {
        require(block[0]==.25f && block[n-1]==.25f,"no bleed across end");
        samples+=n;
    }
    require(samples==44100 && first.atEnd() && closeTo(first.duration(),1.),"exact slice length");
    PcmSlice second(path,{},{1,0});
    require(closeTo(second.duration(),7.) && second.read(block,{}) && block[0]==-.5f,"start at INDEX 01");
    second.seek(6.99);
    require(second.read(block,{})==441 && second.atEnd(),"seek relative to slice");
    auto loud=measureFile(path,{},{0,1}),quiet=measureFile(path,{},{1,0});
    require(loud.audible() && quiet.audible() && loud.rms>quiet.rms*3,"per-track volume measurements");
}

static void stereo(const fs::path& dir) {
    for (int bits:{8,16,24,32}) {
        auto wav=dir/L"stereo.wav",file=dir/L"stereo.ape";
        const int width=bits/8,bytesPerFrame=2*width,frames=4096;
        std::string frame=number(bits==8?160:1u<<(bits-3),width,true)+
                          number(bits==8?96:0u-(1u<<(bits-3)),width,true);
        {
            std::ofstream out(wav,std::ios::binary);
            out<<"RIFF"<<number(36+frames*bytesPerFrame,4,true)<<"WAVEfmt "<<number(16,4,true)
               <<number(1,2,true)<<number(2,2,true)<<number(48000,4,true)<<number(48000*bytesPerFrame,4,true)
               <<number(bytesPerFrame,2,true)<<number(bits,2,true)<<"data"<<number(frames*bytesPerFrame,4,true);
            for (int i=0;i<frames;++i) out<<frame;
        }
        require(!CompressFileW(wav.c_str(),file.c_str(),APE_COMPRESSION_LEVEL_FAST),"encode stereo APE");
        {
            PcmReader reader(file);
            std::array<float,128> block{};
            require(reader.channels()==2 && reader.rate()==48000 && reader.read(block,{})==block.size() &&
                    block[0]==.25f && block[1]==-.25f,"stereo samples and bit depth");
        }
        fs::remove(file);
        fs::remove(wav);
    }
}

static void indexes(const fs::path& dir) {
    const auto sheet=dir/L"专辑.cue",file=dir/L"disc.ape";
    auto songs=cue::read(sheet);
    require(songs.size()==2 && songs[0].path==file && songs[0].artist==L"演奏者" &&
            songs[1].artist==L"乙" && songs[1].title==L"次曲" && songs[0].part.range==AudioRange{0,1},
            "external CUE, filename fallback and performer");
    Library lib;
    auto& list=lib.create(L"外置分轨");
    list.addFolder(dir,false);
    Snapshot snapshot;
    snapshot.id=list.id;
    snapshot.scanFolder(dir,false,{});
    snapshot.readCues();
    Playlist filtered;
    filtered.addFolder(dir,false);
    filtered.formats.blocked=ImportFilter::type(file);
    require(filtered.appendCue(songs)<0 && !filtered.reconcile(snapshot) && !filtered.size(),
            "CUE cannot bypass a disabled source format");
    filtered.formats.blocked=ImportFilter::sheet;
    require(filtered.appendCue(songs)<0 && filtered.reconcile(snapshot).added==1 &&
            filtered.size()==1 && !filtered.items[0].part,"disabled external cues keep the audio file");
    filtered.formats.blocked=0;
    filtered.reconcile(snapshot);
    require(filtered.size()==2 && filtered.items[1].trackNumber()==2,"re-enabled CUE expands the retained image");
    require(filtered.fileCounts()[4]==1 && filtered.fileCounts()[15]==1,
            "two CUE tracks count as one APE file and one external cue sheet");
    filtered.setFormats({ImportFilter::all});
    require(!filtered.reconcile(snapshot) && !filtered.size() && filtered.fileCounts()[4]==1 &&
            filtered.fileCounts()[15]==1,"new restrictions remove all tracks while keeping the file counts");
    filtered.setFormats({ImportFilter::sheet});
    filtered.reconcile(snapshot);
    require(filtered.size()==1 && !filtered.items.front().part && filtered.fileCounts()[4]==1 &&
            filtered.fileCounts()[15]==1,"folder falls back to a single audio file when CUE is filtered");
    filtered.setFormats({});
    require(filtered.size()==2 && filtered.items.front().part && filtered.items.back().part &&
            !filtered.reconcile(snapshot),"restoring CUE replaces the fallback without duplicates");
    require(list.reconcile(snapshot).added==2 && list.size()==2 && list.items[1].trackNumber()==2,
            "folder imports only external parts");
    {
        Library moves;
        const auto split=moves.create(L"分轨").id,whole=moves.create(L"整轨").id;
        moves.find(split)->appendCue(songs);
        moves.find(whole)->append({file});
        for (int position:{0,1}) {
            require(!moves.move({split,1},{whole,position}).group &&
                    !moves.move({whole,0},{split,position}).group &&
                    moves.find(split)->size()==2 && moves.find(whole)->size()==1 &&
                    !moves.find(whole)->items.front().part,"moving a slice cannot replace a whole image or vice versa");
        }
        moves.find(split)->setFormats({ImportFilter::sheet});
        require(!moves.move({whole,0},{split,0}).group,"hidden slices still protect their source");
    }
    {
        auto stale=list;
        Snapshot missing;
        missing.files=snapshot.files;
        missing.inaccessible=1;
        stale.reconcile(missing);
        require(stale.size()==2 && stale.fileCounts()[15]==1,"offline directory preserves external indexes");
        missing.inaccessible=0;
        missing.scanned=snapshot.scanned;
        stale.setFormats({ImportFilter::sheet});
        stale.reconcile(missing);
        stale.setFormats({});
        require(stale.size()==1 && !stale.items[0].part && !stale.fileCounts()[15] && stale.filteredOut.empty(),
                "confirmed deletion also retires a filtered external sheet");
    }
    list.select(1);
    list.resumeSeconds=.75;
    lib.activate(list.id);
    require(!list.reconcile(snapshot) && list.current==1,"refresh retains current track");
    require(list.appendCue(songs)==0 && list.size()==2,"no duplicate virtual tracks");
    list.sortBy({SortField::chapter,true});
    require(list.current==0 && list.items[0].trackNumber()==2,"sort preserves selected virtual track");
    list.sortBy({});
    auto saved=dir/L"test.playlist";
    lib.session.lyricFolders={dir/L"lyrics",dir/L"外置歌词"};
    require(lib.save(saved),"save indexed playlist");
    Library restored;
    require(restored.load(saved) && restored.session.lyricFolders==lib.session.lyricFolders &&
            restored.current() && restored.current()->trackNumber()==2 &&
            restored.current()->nameView()==L"次曲" && restored.current()->range()==AudioRange{1,0} &&
            restored.current()->part->sheet==sheet && restored.active()->resumeSeconds==.75,"playlist round trip");
    list.remove(0);
    list.reconcile(snapshot);
    require(list.size()==1 && list.items.front().trackNumber()==2,"removed part stays removed");
    auto other=dir/L"other.wav";
    makeWave(other);
    {
        PcmSlice wav(other,{},{1.+1./75,2.+2./75});
        std::array<float,1024> block{};
        size_t got=0;
        while (auto n=wav.read(block,{})) got+=n;
        require(got==44100+588 && wav.atEnd(),"WAV slice with fractional indexes");
    }
    std::ofstream(sheet)<<"FILE \"disc.ape\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"
        "FILE \"other.wav\" WAVE\nTRACK 02 AUDIO\nINDEX 01 00:00:12\n";
    songs=cue::read(sheet);
    require(songs.size()==2 && !songs[0].part.range.end && closeTo(songs[1].part.range.start,.16) &&
            songs[1].path==other,"multi-file sheet with 75 fps indexes");
    std::ofstream(sheet)<<"FILE \"disc.ape\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:01:00\n"
        "TRACK 02 AUDIO\nINDEX 01 00:00:75\n";
    require(cue::read(sheet).empty(),"invalid frame rejected");
}

static void flac(const fs::path& path) {
    std::string info(34,0),data(396,0);
    info.replace(10,8,number((44100ULL<<44)|88200,8));
    data[395]=3;
    for (int i=0;i<3;++i) {
        data+=number(44100*i,8)+char(i==2?170:i+1)+std::string(26,0)+char(i==2?0:1);
        if (i<2) data+=number(i*588,8)+char(1)+std::string(3,0);
    }
    std::ofstream(path,std::ios::binary)<<"fLaC"<<number(34)<<info<<'\x85'<<number(data.size(),3)<<data;
    const auto songs=cue::read(path);
    require(songs.size()==2 && closeTo(songs[0].part.range.end,1.+1./75) &&
            songs[1].part.range.end==2,"native FLAC track offsets, indexes, lead-out");
    std::string comment="CUESHEET=TITLE \"Text\"\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"
                        "TRACK 02 AUDIO\nINDEX 01 00:00:37\n";
    auto block=number(0)+number(1,4,true)+number(comment.size(),4,true)+comment;
    std::ofstream(path,std::ios::binary)<<"fLaC"<<number(34)<<info<<'\x84'<<number(block.size(),3)<<block;
    const auto text=cue::read(path);
    require(text.size()==2 && text.front().album==L"Text" && closeTo(text.back().part.range.start,37./75),
            "Vorbis comment CUESHEET");
}

class ViewTest {
    template<typename F> static void wait(F ready) {
        const auto limit=GetTickCount64()+7000;
        while (!ready()) {
            require(GetTickCount64()<limit,"offscreen playback timeout");
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(3);
        }
    }
    static void cachedScans(const fs::path& dir) {
        const auto folder=dir/L"stamps";
        fs::create_directory(folder);
        const auto image=folder/L"disc.ape",embedded=folder/L"embedded.ape";
        const auto single=folder/L"single.wav",sheet=folder/L"disc.cue";
        fs::copy_file(dir/L"disc.ape",image);
        fs::copy_file(dir/L"disc.ape",embedded);
        makeWave(single);
        auto write=[&](std::string title) {
            std::ofstream(sheet)<<"FILE \"disc.ape\" WAVE\nTRACK 01 AUDIO\nTITLE \""<<title<<"\"\nINDEX 01 00:00:00\n";
        };
        write("Original");
        Library saved;
        auto& album=saved.create(L"本地文件");
        album.addFolder(folder,false);
        Snapshot first;
        first.scanFolder(folder,false,{});
        first.readCues();
        album.reconcile(first);
        const auto file=dir/L"stamps.playlist";
        Library lib;
        require(album.size()==4 && album.sheetStamps.at(sheet)==fileStamp(sheet) &&
                saved.save(file) && lib.load(file),"store external CUE stamp beside local and embedded tracks");
        auto& list=lib.groups.at(0);
        require(std::all_of(list.items.begin(),list.items.end(),[&](const Track& item) {
            return item.access==TrackAccess::sidecars && !list.needsDetails(item,true);
        }),"restored tracks do not start automatic tag or embedded-cover reads");
        Monitor observer(nullptr);
        observer.follow(lib);
        auto scan=[&] {
            std::vector<Snapshot> snapshots;
            wait([&]{snapshots=observer.drain();return !snapshots.empty();});
            return std::move(snapshots.back());
        };
        auto startup=scan();
        require(startup.unchangedSheets.contains(sheet) && startup.parts.empty() &&
                !lib.reconcile(startup).updated && list.size()==4,"reuse external and embedded CUEs on startup");
        std::ofstream(folder/L"unrelated.txt")<<"test";
        auto untouched=scan();
        require(untouched.unchangedSheets.contains(sheet) && untouched.parts.empty() && !lib.reconcile(untouched),
                "unrelated notifications produce no updates");
        const auto time=fs::last_write_time(sheet);
        write("SameSize");
        fs::last_write_time(sheet,time);
        auto same=scan();
        require(same.unchangedSheets.contains(sheet) && same.parts.empty() && !lib.reconcile(same),
                "matching size and timestamp reuse the saved CUE without inspecting its contents");
        write("New title");
        fs::last_write_time(sheet,time);
        auto changed=scan();
        require(changed.parts.size()==1 && changed.parts.at(image).front().title==L"New title" &&
                lib.reconcile(changed).updated==1,"size alone refreshes only the changed CUE");
        fs::last_write_time(embedded,fs::last_write_time(embedded)+std::chrono::seconds(3));
        auto touched=scan();
        require(touched.parts.size()==1 && touched.parts.contains(embedded) &&
                lib.reconcile(touched).updated==2,"time alone refreshes only the changed APE");
        const auto wavTime=fs::last_write_time(single);
        std::ofstream(single,std::ios::binary|std::ios::app)<<"00";
        fs::last_write_time(single,wavTime);
        auto larger=scan();
        require(larger.parts.empty() && lib.reconcile(larger).updated==1 &&
                std::any_of(list.items.begin(),list.items.end(),[&](const Track& t){
                    return t.path==single && t.access==TrackAccess::full && t.info.bytes==fs::file_size(single);
                }),"audio size changes invalidate only the affected song");
        fs::rename(sheet,folder/L"removed.txt");
        auto removed=scan();
        require(removed.parts.contains(image) && lib.reconcile(removed).removed==1 && list.size()==5,
                "removing the sheet reactivates the embedded index");
    }
    static void importCases(App& app,const fs::path& dir) {
        auto& lib=app.lib_;
        auto clear=[&] {app.clearAll();app.acceptPopup();};
        auto started=[&]{return !app.opening_ && app.playback_.playing;};
        auto drain=[&](const fs::path& file) {
            // A normal tag request runs after urgent sheet reads. Pump their
            // completions even if clearing the album removed all requests.
            bool done=false;
            app.imports_.details(file,{},[&](Details){done=true;});
            wait([&]{return done;});
        };
        clear();
        auto makeSheet=[&](const char* name) {
            const auto folder=dir/name;
            fs::create_directories(folder);
            makeWave(folder/L"image.wav");
            const auto path=folder/L"index.cue";
            std::ofstream(path)<<"FILE \"image.wav\" WAVE\nTRACK 01 AUDIO\n TITLE \"First\"\n INDEX 01 00:00:00\n"
                                 "TRACK 02 AUDIO\n TITLE \"Second\"\n INDEX 01 00:04:00\n";
            return path;
        };
        const auto first=makeSheet("one"),second=makeSheet("two"),plain=dir/L"ordinary.wav";
        makeWave(plain);
        const int album=lib.create(L"导入").id;
        app.add({first},album);
        app.clearGroup(album,false);
        app.acceptPopup();
        drain(plain);
        require(!lib.find(album)->size() && !app.playing(),"pending import cannot refill a cleared album");
        app.add({first});
        clear();
        drain(plain);
        require(lib.groups.empty() && !app.playing(),"pending import cannot recreate a cleared library");

        const int defaults=lib.defaultAlbum().id;
        lib.find(defaults)->append({plain});
        app.rebuild();
        app.add({plain,first});
        app.clearGroup(defaults,false);
        app.acceptPopup();
        drain(plain);
        require(!lib.find(defaults)->size() && lib.groups.size()==2 && lib.current() && lib.current()->part &&
                lib.current()->part->sheet==first,"clearing loose songs keeps a separately imported CUE album");
        clear();

        const int mixed=lib.create(L"混合").id;
        app.add({plain,first},mixed);
        wait(started);
        require(lib.current()->path==plain && lib.active()->size()==3,"first ordinary song plays before a different CUE");
        app.add({first,plain},mixed);
        wait([&]{return app.pendingImports_.empty() && started();});
        require(lib.current()->trackNumber()==1,"first CUE plays before an ordinary song");
        clear();
        app.add({first},0,App::ImportSource::open);
        app.add({second},0,App::ImportSource::open);
        wait([&]{return app.pendingImports_.empty() && started();});
        require(lib.groups.size()==2 && lib.current()->part && lib.current()->part->sheet==second &&
                lib.targetId==lib.activeId,"both imports finish but only the latest open controls playback");
        clear();

        const int linked=lib.create(L"关联目录").id;
        app.add({first.parent_path()},linked);
        wait([&]{return lib.find(linked)->size()==2;});
        fs::rename(first,first.parent_path()/L"old.txt");
        app.refreshGroup(linked);
        wait([&]{return app.refreshing_.empty();});
        const auto& result=*lib.find(linked);
        require(result.size()==1 && !result.items.front().part && !result.fileCounts()[15],
                "manual refresh falls back to the whole image when a linked CUE is gone");

        const auto lyrics=dir/L"per-track";
        fs::create_directory(lyrics);
        std::ofstream(lyrics/L"First.lrc")<<"[00:00.00]first\n";
        std::ofstream(lyrics/L"Second.lrc")<<"[00:00.00]second\n";
        lib.session.showLyrics=true;
        lib.session.lyricFolders={lyrics};
        const int a=lib.create(L"A").id,b=lib.create(L"B").id;
        for (int id:{a,b}) lib.find(id)->appendCue(cue::read(second));
        app.rebuild();
        app.playGroup(a,0);
        wait([&]{return started() && !app.lyricLoading_;});
        require(app.lyrics_.source==lyrics/L"First.lrc","first slice has its own lyrics");
        app.playGroup(a,1);
        require(app.lyricLoading_ && app.lyrics_.lines.empty(),"old slice lyrics disappear before the next read");
        wait([&]{return started() && !app.lyricLoading_;});
        require(app.lyrics_.source==lyrics/L"Second.lrc","second slice receives its own lyrics");
        app.openPicker(0,Picker::Mode::lyricFile);
        app.playGroup(b,1);
        app.navigate(lyrics/L"First.lrc");
        wait([&]{return started() && !app.lyricLoading_;});
        require(!lib.current()->lyricSettings && app.lyrics_.source==lyrics/L"Second.lrc" &&
                app.notice_==L"当前曲目已切换","lyric picker also checks the album for identical files and slices");
        clear();
    }
public:
    static void run(HWND hwnd,const fs::path& dir) {
        App app(hwnd);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        app.statePath_=dir/L"isolated.playlist";
        auto& lib=app.lib_;
        lib.volume=0;
        app.updateRows();
        app.add({dir/L"专辑.cue",dir/L"disc.ape"},0,App::ImportSource::open);
        wait([&]{return app.playback_.playing && !app.opening_;});
        require(lib.groups.size()==1 && lib.active()->size()==2 && lib.current()->nameView()==L"序曲" &&
                closeTo(app.duration(),1.),"open sheet and source once");
        const auto request=app.player_.requestId();
        wait([&]{return lib.current() && lib.current()->trackNumber()==2;});
        require(app.player_.requestId()==request && app.playback_.playing && app.playback_.seconds<.5 &&
                closeTo(app.duration(),7.) && lib.current()->nameView()==L"次曲","continuous boundary and relative time");
        app.toggle(false);
        app.seek(2.25);
        require(closeTo(app.playbackState().seconds,2.25) && closeTo(app.player_.state().seconds,3.25),
                "seek in virtual track");
        require(app.lyricTime()==3250,"automatic lyrics use the source timeline");
        app.add({dir/L"专辑.cue"},0,App::ImportSource::drop);
        wait([&]{return app.playback_.playing && !app.opening_ && lib.current()->trackNumber()==1;});
        require(lib.groups.size()==1 && lib.active()->size()==2,"reopening reuses album");
        const auto album=lib.activeId;
        lib.setMode(Mode::repeat);
        app.playGroup(album,0);
        wait([&]{return !app.opening_ && app.playback_.playing;});
        const auto repeat=app.player_.requestId();
        require(closeTo(app.player_.state().duration,1.),"repeat graph bounded at the first index");
        app.seek(.92);
        wait([&]{return app.player_.requestId()!=repeat && !app.opening_ && app.playback_.playing;});
        require(lib.current()->trackNumber()==1,"single-track repeat stays on same part");
        app.step(1,false);
        wait([&]{return !app.opening_ && app.playback_.playing;});
        require(lib.current()->trackNumber()==2 && closeTo(app.duration(),7.),"manual next starts second slice");
        app.step(-1,false);
        wait([&]{return !app.opening_ && app.playback_.playing;});
        require(lib.current()->trackNumber()==1,"manual previous");
        app.stop();
        app.add({dir});
        wait([&]{return lib.groups.size()==2 && lib.groups.back().size()==2;});
        require(!app.player_.active() && !app.playing() && lib.groups.back().items[0].nameView()==L"序曲",
                "adding a CUE directory does not autoplay");
        app.add({dir/L"disc.ape"},0,App::ImportSource::open);
        wait([&]{return !app.opening_ && app.playback_.playing;});
        require(lib.activeId==album && lib.groups.size()==2 && lib.current()->nameView()==L"序曲",
                "opening the source reuses the first external sheet");
        const auto next=dir/L"fallback"/L"next.wav";
        fs::create_directories(next.parent_path());
        makeWave(next);
        lib.active()->append({next});
        app.rebuild();
        app.popup_={};
        app.popup_.row.group=album;
        app.popup_.formats.blocked=ImportFilter::type(dir/L"disc.ape");
        app.openPanel(Panel::formats);
        app.acceptPopup();
        wait([&]{return !app.opening_ && app.playback_.playing;});
        require(lib.activeId==album && lib.active()->size()==1 && lib.current()->path==next,
                "filtering the playing CUE source continues with the remaining song in the same album");
        app.stop();
        importCases(app,dir/L"imports");
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        cachedScans(dir);
    }
};

int main() {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    const auto dir=fs::temp_directory_path()/(L"MyMusic-cue-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    HWND hwnd{};
    int result=1;
    try {
        makeDisc(dir);
        decode(dir/L"disc.ape");
        WNDCLASSW wc{};
        wc.lpfnWndProc=playerWindowProc;
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"MyMusic.CueTests";
        require(RegisterClassW(&wc),"register test window");
        hwnd=CreateWindowExW(WS_EX_TOOLWINDOW,wc.lpszClassName,L"",WS_POPUP,0,0,856,584,
                             nullptr,nullptr,wc.hInstance,nullptr);
        require(hwnd,"hidden test window");
        ViewTest::run(hwnd,dir);
        indexes(dir);
        stereo(dir);
        flac(dir/L"embedded.flac");
        result=0;
    } catch (const std::exception& e) {std::cerr<<e.what()<<'\n';}
      catch (const winrt::hresult_error& e) {std::cerr<<winrt::to_string(e.message())<<'\n';}
    if (hwnd) {
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        DestroyWindow(hwnd);
    }
    std::error_code ec;
    fs::remove_all(dir,ec);
    winrt::uninit_apartment();
    return result;
}
