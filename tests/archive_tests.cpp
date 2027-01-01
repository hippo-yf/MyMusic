#include "app.h"
#include "archive.h"
#include "ape_reader.h"
#include "media_file.h"
#include "pcm_reader.h"
#include "cover_fixture.h"
#include "wave.h"
#include <shlobj.h>
#include <All.h>
#include <MACLib.h>
#include <iostream>
#include <cmath>

namespace fs=std::filesystem;
using namespace cover_fixture;
static void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}
static std::string contents(const fs::path& path) {
    std::ifstream in(path,std::ios::binary);
    return {std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};
}
static uint32_t crc(std::string_view data) {
    uint32_t sum=~0u;
    for (unsigned char c:data) {
        sum^=c;
        for (int i=0;i<8;++i) sum=(sum>>1)^(sum&1?0xEDB88320u:0u);
    }
    return ~sum;
}
static std::string le(size_t n,int count=4) {return number(n,count,true);}
struct Entry {std::string name,data;bool encrypted=false;};
// Generate a stored UTF-8 ZIP with precisely controlled names and duplicate
// entries. No archiver or external audio files are required to run the tests.
static void zip(const fs::path& path,std::initializer_list<Entry> entries) {
    std::string files,index;
    for (const auto& [name,data,encrypted]:entries) {
        auto fields=le(20,2)+le(0x800+encrypted,2)+le(0,6)+le(crc(data))+le(data.size())+
            le(data.size())+le(name.size(),2)+le(0,2);
        index+="PK\x01\x02"+le(20,2)+fields+le(0,8)+le(0,2)+le(files.size())+name;
        files+="PK\x03\x04"+fields+name+data;
    }
    std::ofstream out(path,std::ios::binary);
    out<<files<<index<<"PK\x05\x06"<<le(0)<<le(entries.size(),2)<<le(entries.size(),2)
       <<le(index.size())<<le(files.size())<<le(0,2);
    require(out.good(),"write ZIP");
}
static void decode(const fs::path& file,bool fixture=true) {
    PcmReader reader(file);
    if (fixture) require(reader.channels()==1 && reader.rate()==44100 && std::abs(reader.duration()-8)<.001,"audio format");
    else require(reader.channels() && reader.rate() && reader.duration()>0,"extra audio format");
    std::array<float,512> samples{};
    require(reader.read(samples,{})==samples.size(),"decode");
    reader.seek(reader.duration()/2);
    require(reader.read(samples,{})==samples.size(),"seek");
    reader.seek(0);
    require(reader.read(samples,{})==samples.size(),"rewind");
}
// Standard 512-byte ustar records and a gzip wrapper containing stored
// DEFLATE blocks. This also exercises gzip streams without an original name.
static std::string tarEntry(std::string_view name,const std::string& data) {
    std::string header(512,0);
    header.replace(0,name.size(),name);
    auto octal=[&](int end,size_t n,int digits) {
        while (digits--) {header[end--]=char('0'+(n&7));n>>=3;}
    };
    octal(106,0644,7);
    octal(134,data.size(),11);
    header.replace(148,8,8,' ');
    header[156]='0';
    header.replace(257,5,"ustar");
    header.replace(263,2,"00");
    unsigned sum=0;
    for (unsigned char c:header) sum+=c;
    octal(153,sum,6);
    header[154]=0;
    return header+data+std::string((512-data.size()%512)%512,0);
}
static std::string gzip(const std::string& data) {
    std::string result("\x1f\x8b\x08",3);
    result.append(7,0);
    for (size_t i=0;i<data.size();i+=65535) {
        auto n=std::min<size_t>(65535,data.size()-i);
        result+=char(i+n==data.size());
        result+=le(n,2)+le(n^65535,2);
        result.append(data,i,n);
    }
    return result+le(crc(data))+le(data.size());
}
static void tarTests(const fs::path& root,const std::string& wave) {
    const auto tar=tarEntry("./CD 1/one.wav",wave)+tarEntry("./CD 2/two.wav",wave)+std::string(1024,0);
    const auto packed=gzip(tar);
    for (auto ext:{L".tar",L".tar.gz",L".TGZ"}) {
        const auto path=root/(L"Collection"+std::wstring(ext));
        std::ofstream(path,std::ios::binary)<<(ext==std::wstring_view(L".tar")?tar:packed);
        require(archives::folderName(path)==L"Collection" && collectAudio({path}).size()==2 &&
                collectAudio({path},false).empty(),"tar album and subfolders");
        decode(path/L"CD 1"/L"one.wav");
        decode(path/L"CD 2"/L"two.wav");
    }
    const auto gz=root/L"单曲.wav.gz";
    std::ofstream(gz,std::ios::binary)<<gzip(wave);
    require(collectAudio({gz})==Paths{gz/L"单曲.wav"},"standalone gzip without FNAME");
    decode(gz/L"单曲.wav");
    auto bad=packed;
    bad[bad.size()-8]^=1;
    const auto corrupt=root/L"bad.tar.gz";
    std::ofstream(corrupt,std::ios::binary)<<bad;
    require(!archives::list(corrupt),"bad gzip checksum");
}
static void checks(const fs::path& root,const fs::path& archive,const std::string& wave) {
    const auto song=archive/L"光盘 1"/L"曲目.wav";
    for (auto ext:{L".ZIP",L".7z",L".Rar",L".CbZ",L".CB7",L".cbr"})
        require(archives::supported(L"album"+std::wstring(ext)),"supported extensions");
    require(!archives::supported(L"file.rar.bak") && archives::directory(archive) &&
            archives::directory(song.parent_path()) && !archives::directory(song),"folders");
    require(archives::regular(song) && archives::inside(song) && fileStamp(song).bytes==wave.size(),"member size");
    require(collectAudio({archive},false).size()==1 && collectAudio({archive}).size()==2 &&
            collectAudio({song.parent_path()},false)==Paths{song},"recursive and single folder scans");
    require(collectAudio({archive.parent_path()},false).empty() &&
            collectAudio({archive.parent_path()}).size()==2,"discover archives during folder scan");
    media_file::File a(song),b(song);
    require(a && a.memory && a.memory==b.memory && !a.handle,"shared extraction");
    decode(song);
    decode(archive/L"disc.ape");
    require(lyrics::load(song).source==song.parent_path()/L"曲目.lrc","archived lyrics");
    require(!covers::adjacent(song,{}).jpeg.empty(),"archived artwork");
    require(cue::read(archive/L"escape.cue").empty(),"unsafe CUE reference");
    Snapshot snapshot;
    snapshot.scanFolder(archive,true,{});
    snapshot.readCues();
    Library lib;
    auto& list=lib.create(L"Demo");
    list.addFolder(archive,true);
    require(list.reconcile(snapshot).added==3 && list.size()==3,"CUE parts and song");
    list.setFormats({ImportFilter::type(song)});
    require(list.hasFilteredFiles() && list.size()==2,"album filter");
    list.setFormats({});
    require(list.size()==3,"restore filtered track");
    auto saved=root/L"test.playlist";
    list.select(1);
    lib.activate(list.id);
    require(lib.save(saved),"save");
    Library loaded;
    require(loaded.load(saved) && loaded.active() && loaded.active()->size()==3 &&
            loaded.active()->folders.front().root==archive && loaded.current()->path==lib.current()->path,
            "playlist round trip");
    list.remove(0);
    list.reconcile(snapshot);
    require(list.size()==2,"exclusions survive refresh");
    auto dir=root/L"real.zip";
    fs::create_directory(dir);
    makeWave(dir/L"real.wav");
    require(!archives::inside(dir/L"real.wav") && collectAudio({dir}).size()==1,"real folder");
    auto bad=root/L"broken.zip";
    std::ofstream(bad)<<"invalid";
    Snapshot missing;
    missing.scanFolder(bad,true,{});
    require(missing.unreadableArchives.contains(bad) && missing.inaccessible && missing.scanned.empty(),"unreadable archive");
    Playlist mixed;
    mixed.addFolder(root,true);
    mixed.append({bad/L"cached.wav",root/L"deleted.wav"});
    Snapshot partial;
    partial.scanFolder(root,true,{});
    mixed.reconcile(partial);
    require(std::any_of(mixed.items.begin(),mixed.items.end(),[&](const Track& t){
                return t.path==bad/L"cached.wav" && t.unavailable;}) &&
            std::none_of(mixed.items.begin(),mixed.items.end(),[&](const Track& t){
                return t.path==root/L"deleted.wav";}),"bad archives do not mask unrelated deletions");
    auto dup=root/L"duplicate.cbz";
    zip(dup,{{"a.wav","1"},{"A.WAV","2"},{"secret.wav","3",true}});
    auto index=archives::list(dup);
    require(index && index->encrypted && index->files.size()==2 &&
            index->files.contains(L"a (2).wav"),"duplicate and encrypted members");
    std::stop_source stop;
    stop.request_stop();
    require(!media_file::File(dup/L"a.wav",stop.get_token()),"cancelled extraction");
}

class ViewTest {
    template<class F> static void wait(F done,const char* why) {
        const auto limit=GetTickCount64()+8000;
        while (!done()) {
            require(GetTickCount64()<limit,why);
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(3);
        }
    }
    static void drop(App& app,const fs::path& path,int id=0) {
        POINT point{};
        if (id) {
            auto rect=app.ui_.row(app.rowIndex({id}),app.scroll_);
            point={std::lround((rect.left+80)*app.scale_),std::lround(rect.cy()*app.scale_)};
        }
        auto handle=GlobalAlloc(GHND,sizeof(DROPFILES)+(path.native().size()+2)*sizeof(wchar_t));
        require(handle!=nullptr,"drop handle");
        auto info=static_cast<DROPFILES*>(GlobalLock(handle));
        info->pFiles=sizeof(DROPFILES);
        info->pt=point;
        info->fWide=TRUE;
        memcpy(info+1,path.c_str(),path.native().size()*sizeof(wchar_t));
        GlobalUnlock(handle);
        SendMessageW(app.window_,WM_DROPFILES,reinterpret_cast<WPARAM>(handle),0);
        require(app.panel_==Panel::confirm && app.popup_.action==Action::folderChoice &&
                app.popup_.row.group==id,"drop target");
        app.acceptPopup();
    }
public:
    static void run(HWND hwnd,const fs::path& root,const fs::path& archive,const std::string& wave) {
        App app(hwnd);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        app.statePath_=root/L"ui.playlist";
        auto& lib=app.lib_;
        lib.volume=0;
        SetWindowPos(hwnd,nullptr,0,0,std::lround(856*app.scale_),std::lround(584*app.scale_),
                     SWP_NOACTIVATE|SWP_NOZORDER);
        app.updateRows();
        drop(app,archive);
        wait([&]{return lib.groups.size()==1 && lib.groups.front().size()==3;},"create album by drop");
        const int first=lib.groups.front().id;
        require(!app.player_.active() && !app.pendingTags_ && lib.groups.front().name==archive.stem().wstring(),
                "archive imports never autoplay or queue all songs");
        auto other=root/L"第二张.zip";
        zip(other,{{"extra.wav",wave}});
        drop(app,other,first);
        wait([&]{return lib.find(first)->size()==4;},"add to existing album by drop");
        require(lib.groups.size()==1 && !app.player_.active(),"add to existing without autoplay");
        app.openPicker(0);
        app.navigate(archive.parent_path());
        auto entry=[&](const fs::path& path,bool folder) {
            wait([&]{return !app.picker_.loading;},"browser load");
            int i=0;
            for (const auto& e:app.picker_.entries) {
                if (e.path==path && e.folder==folder) return i;
                ++i;
            }
            throw std::runtime_error("browser entry");
        };
        app.pickerSelect(entry(archive,true),false,false);
        app.choosePaths();
        wait([&]{return lib.groups.size()==2 && lib.groups.back().size()==3;},"picker creates album");
        const auto second=lib.groups.back().id;
        require(!app.player_.active(),"picker imports never autoplay");
        app.openPicker(second);
        app.navigate(archive);
        const auto folder=archive/L"光盘 1";
        entry(folder,true);
        app.navigate(folder);
        app.pickerSelect(entry(folder/L"曲目.wav",false),false,false);
        app.choosePaths();
        wait([&]{return !app.opening_ && app.playback_.playing;},"single member playback");
        require(lib.activeId==second && lib.current()->path==folder/L"曲目.wav" &&
                lib.active()->size()==3,"explicit single starts in selected album");
        auto request=app.player_.requestId();
        app.openPicker(second);
        app.navigate(root);
        app.pickerSelect(entry(other,true),false,false);
        app.choosePaths();
        wait([&]{return lib.find(second)->size()==4;},"picker appends archive");
        require(app.player_.requestId()==request && app.playing(),"append preserves playback");
        app.stop();
        auto renamed=root/L"rename.zip";
        fs::rename(other,renamed);
        wait([&]{return lib.find(first)->folders.back().root==renamed &&
                        lib.find(second)->folders.back().root==renamed;},"archive rename");
        zip(renamed,{{"new.wav",wave},{"new2.wav",wave}});
        app.refreshGroup(first);
        wait([&]{return app.refreshing_.empty() && lib.find(first)->size()==5;},"repack and refresh");
        require(!app.player_.active(),"refresh never autoplays");
        const auto package=root/L"Collection.tar.gz";
        drop(app,package);
        wait([&]{return lib.groups.size()==3 && lib.groups.back().size()==2;},"drop tar.gz");
        const auto third=lib.groups.back().id;
        require(lib.find(third)->name==L"Collection" && !app.player_.active(),"tar.gz title and no autoplay");
        app.add({package/L"CD 2"});
        const auto fourth=lib.groups.back().id;
        const auto solo=lib.create(L"独立曲目").id;
        lib.find(solo)->append({package/L"CD 1"/L"one.wav"});
        app.rebuild();
        wait([&]{return lib.find(fourth)->size()==1 && lib.find(fourth)->folders.front().fileId &&
                        lib.find(solo)->items[0].fileId;},"archive source identities");
        const auto change=root/L"Moved.tar.gz";
        fs::rename(package,change);
        wait([&]{return lib.find(third)->name==L"Moved" && lib.find(fourth)->folders.front().root==change/L"CD 2" &&
                        lib.find(solo)->items[0].path==change/L"CD 1"/L"one.wav";},"subfolder and single rename");
        require(lib.find(fourth)->name==L"CD 2" && !lib.find(solo)->items.front().unavailable,
                "subfolder label and available single");
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
    }
};

int wmain(int argc,wchar_t** argv) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    auto root=fs::temp_directory_path()/(L"MyMusic-archives-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(root)) return 2;
    HWND hwnd{};
    int result=1;
    try {
        auto wav=root/L"sample.wav",apeFile=root/L"disc.ape";
        makeWave(wav);
        require(!CompressFileW(wav.c_str(),apeFile.c_str(),APE_COMPRESSION_LEVEL_FAST),"create APE");
        const auto wave=contents(wav);
        auto archive=root/L"albums"/L"测试 专辑.ZIP";
        fs::create_directory(archive.parent_path());
        zip(archive,{{"光盘 1/曲目.wav",wave},{"光盘 1/曲目.lrc","[00:00.00]Test\n"},
                     {"光盘 1/cover.jpg",bytes(covers::thumbnail(bitmapFixture(1,64,64)))},
                     {"disc.ape",contents(apeFile)},{"index.cue","FILE \"disc.ape\" WAVE\n"
                        "TRACK 01 AUDIO\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nINDEX 01 00:02:00\n"},
                     {"escape.cue","FILE \"../../sample.wav\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"},
                     {"../outside.wav",wave},{"notes.txt","Notes"},{"nested.zip","ignored"}});
        checks(root,archive,wave);
        tarTests(root,wave);
        for (int i=1;i<argc;++i) {
            auto files=collectAudio({argv[i]});
            require(!files.empty(),"extra archive contents");
            for (const auto& file:files) {
                std::cout<<winrt::to_string(file.native())<<std::endl;
                decode(file,false);
            }
        }
        WNDCLASSW wc{};
        wc.lpfnWndProc=playerWindowProc;
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"MyMusic.ArchiveTests";
        require(RegisterClassW(&wc)!=0,"register window");
        hwnd=CreateWindowExW(WS_EX_TOOLWINDOW,wc.lpszClassName,L"",WS_POPUP,0,0,856,584,
                             nullptr,nullptr,wc.hInstance,nullptr);
        require(hwnd!=nullptr,"hidden window");
        ViewTest::run(hwnd,root,archive,wave);
        result=0;
    } catch (const std::exception& e) {std::cerr<<e.what()<<'\n';}
      catch (const winrt::hresult_error& e) {std::cerr<<winrt::to_string(e.message())<<'\n';}
    if (hwnd) {
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        DestroyWindow(hwnd);
    }
    std::error_code ec;
    fs::remove_all(root,ec);
    winrt::uninit_apartment();
    return result;
}
