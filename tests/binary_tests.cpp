#include "library.h"
#include "playlist_binary.h"
#include <windows.h>
#include <winrt/base.h>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <random>
#include <sstream>
#include <stdexcept>

namespace fs=std::filesystem;
namespace {
void require(bool ok,const char* why) {
    if (!ok) throw std::runtime_error(why);
}
std::string contents(const fs::path& file) {
    std::ifstream in(file,std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in),{});
}
void store(const fs::path& file,const std::string& data) {
    std::ofstream out(file,std::ios::binary);
    out.write(data.data(),data.size());
    out.close();
    require(out.good(),"write fixture");
}

void upgrade(const fs::path& dir) {
    const auto file=dir/L"portable.playlist";
    const auto backup=file.native()+L".bak";
    Library lib;
    lib.volume=0;
    require(lib.load(file) && lib.volume==0,"absent state respects caller mute");
    store(file,{});
    require(lib.load(file) && lib.volume==0 && lib.save(file) && lib.load(file) && !fs::exists(backup),
            "empty portable marker and binary without backup");
    lib.singles.append({L"relative file.mp3",L"relative file 2.flac"});
    require(lib.save(file) && lib.load(file) && lib.singles.size()==2 &&
            lib.singles.items[0].path.is_absolute() && lib.singles.items[1].path.is_absolute(),
            "relative inputs survive a change of working directory");
    std::ostringstream text;
    text<<"\xEF\xBB\xBFMyMusic3 -2 -2 4 1.5 0.65 5 1 0 0 0 0 0 0 0 0 0 0 0 0 EQ 3 1 -2 3\r\n"
        <<"V 1 0.12 3 1\r\nP 1 \"custom\" 0 0 0 0 0 0 0 0 EQ 5 2 4 6 -1 -4\r\nU 0 0\r\n";
    for (int number:{20,3}) {
        const auto path=dir/(L"第"+std::to_wstring(number)+L"章.m4b");
        text<<"T "<<std::quoted(winrt::to_string(path.native()))
            <<" \"Title\" \"Artist\" 40.25 123 128000 44100 2 16 77 1 1 0 0.125 0.5 123 0 \"\" 1\r\n";
    }
    store(backup,"earlier backup");
    store(file,text.str());
    require(lib.load(file) && lib.current() && lib.singles.current==1,"migrate text order");
    require(lib.save(file) && lib.save(file),"upgrade v3 in place");
    require(contents(backup)=="earlier backup" && contents(backup+L".1")==text.str() &&
            !fs::exists(backup+L".2"),"keep original backups and upgrade once");
    Library check;
    require(check.load(file) && check.session.showLyrics && check.session.lyricSize==Session::defaultLyricSize &&
            check.session.spectrumWidth==100 && check.session.miniSpectrumWidth==100 &&
            check.current() && check.current()->path.filename()==L"第20章.m4b" &&
            check.current()->level==AudioLevel{.125,.5,true} && check.match.reference==.12 &&
            check.mode==Mode::reverse && check.gains==Bands{1,-2,3} && check.currentPreset() &&
            check.currentPreset()->gains==Bands{2,4,6,-1,-4},"migration preserves cache, active track and EQ");
    store(file,text.str());
    require(check.load(file),"reload before external change");
    const auto changed=text.str()+"G 1 -1 0 \"recent\" \"\"\r\n";
    store(file,changed);
    require(!check.save(file) && contents(file)==changed,"do not upgrade over a newer text file");
}

void large(const fs::path& dir) {
    const auto file=dir/L"large.playlist";
    Library lib;
    lib.singles.append({dir/L"字幕 🎧.mp3"});
    lib.singles.items[0].title=std::wstring(90000,L'长')+L"\r\n跨块标题 🎵";
    // Exercise raw fallback with high-entropy UTF-16 code units spanning a
    // full block. The storage layer preserves all code units verbatim.
    std::mt19937 random(7821);
    for (int i=0;i<80000;++i) lib.singles.items[0].artist.push_back(static_cast<wchar_t>(random()));
    int removed=lib.create(L"删除").id;
    int first=lib.create(L"空专辑").id;
    lib.remove(removed);
    auto& group=lib.create(L"测试 🎵");
    lib.activeId=group.id;
    lib.targetId=first;
    lib.session.position=57.625;
    lib.session.directory=dir;
    lib.session.expanded={1197,144,true,-1080,32,780};
    lib.session.showLyrics=false;
    lib.session.lyricSize=23;
    lib.session.spectrumWidth=55;
    lib.session.miniSpectrumWidth=83;
    group.folders={{dir/L"声音",true,999999999999ULL},{dir/L"子目录",false,57}};
    group.excluded.insert(dir/L"声音"/L"跳过.wav");
    group.folderName=group.manualOrder=true;
    group.singlesBefore=0;
    group.expanded=false;
    constexpr int count=70003; // cross both compression and vector growth boundaries
    group.items.reserve(count);
    for (int i=0;i<count;++i) {
        auto& t=group.items.emplace_back();
        t.path=dir/L"声音"/(L"第"+std::to_wstring(count-i)+L"集.flac");
        if (i%3) t.title=t.path.stem().wstring();
        else if (i%5) t.title=L"有声书\r\n章节 "+std::to_wstring(i);
        t.artist=i%11?L"现场录音":L"🎧";
        if (i%31) t.setAlbum(i%31==1?L"":L"第"+std::to_wstring(i/31)+L"卷 🎧");
        t.duration=20.125+i;
        t.info={9000000000ULL+i,1411200,96000,2,24};
        t.modified=133123456789012345ULL+i;
        t.cached=t.coverKnown=true;
        t.unavailable=i%13==0;
        t.fileId=1000000000000ULL+i;
        if (i%7) t.coverKey=std::string(64,i%23?'d':'1');
        if (i%5==0) t.level={.12,.58,i%2!=0};
    }
    group.select(65536);
    require(lib.save(file),"write large binary");
    auto data=contents(file);
    require(data.starts_with(playlist_file::magic) && data.size()<count*60,"compressed metadata");
    Library copy;
    require(copy.load(file) && copy.groups.size()==2 && copy.groups[0].items.empty() &&
            copy.singles.size()==1 && copy.singles.items[0].title==lib.singles.items[0].title &&
            copy.singles.items[0].artist==lib.singles.items[0].artist &&
            copy.session.position==lib.session.position && copy.session.directory==dir &&
            !copy.session.showLyrics && copy.session.lyricSize==23 && copy.session.showSpectrum &&
            copy.session.spectrumWidth==55 && copy.session.miniSpectrumWidth==83 &&
            copy.session.playlistHidden() && copy.session.expanded.width==1197 && copy.session.expanded.dpi==144 &&
            copy.session.expanded.maximized && copy.session.expanded.x==-1080 &&
            copy.session.expanded.y==32 && copy.session.expanded.height==780 &&
            copy.targetId==copy.groups[0].id && copy.activeId==copy.groups[1].id && copy.current() &&
            copy.current()->path==lib.current()->path,"cross-block Unicode and ID remapping");
    const auto& restored=*copy.active();
    require(restored.size()==count && restored.name==group.name && restored.manualOrder && !restored.expanded &&
            restored.singlesBefore==0 && restored.folderName && restored.excluded==group.excluded &&
            restored.folders.size()==2 && restored.folders[0].recursive && !restored.folders[1].recursive &&
            restored.folders[0].fileId==999999999999ULL && restored.folders[1].root==group.folders[1].root,
            "folder links, ordering, exclusions and collapse");
    for (int i=0;i<count;++i) {
        const auto& a=group.items[i];
        const auto& b=restored.items[i];
        require(a.path==b.path && a.title==b.title && a.artist==b.artist && a.duration==b.duration &&
                bool(a.album)==bool(b.album) && (!a.album || *a.album==*b.album) &&
                b.info.bytes==a.info.bytes && b.info.bitrate==a.info.bitrate && b.info.sampleRate==a.info.sampleRate &&
                b.info.channels==2 && b.info.bits==24 && a.fileId==b.fileId && a.modified==b.modified &&
                b.cached && b.coverKnown && a.unavailable==b.unavailable && a.coverKey==b.coverKey && a.level==b.level,
                "all metadata across compression blocks");
    }
    require(restored.items[2].album==restored.items[3].album && restored.items[2].hasAlbum(),
            "adjacent album tags share one cached name");
    require(copy.save(file) && contents(file)==data,"identical round trip");
    std::cout<<count<<" tracks, "<<data.size()<<" bytes\n";
}

void albumBookmarks(const fs::path& dir) {
    Library lib;
    const auto one=dir/L"01.wav",two=dir/L"02.wav",three=dir/L"03.wav";
    const int a=lib.create(L"同名").id,b=lib.create(L"同名").id;
    for (auto id:{a,b}) {
        auto list=lib.find(id);
        list->append({two,three});
        list->select(1);
        list->resumeSeconds=id==a?36.125:0.;
    }
    require(lib.move({a,1},{a,0})==Row{a,0} && lib.find(a)->resumeSeconds==36.125,
            "dragging the bookmarked song keeps its time");
    lib.activate(a);
    lib.rate=minRate;
    lib.gains={-12,4,12};
    lib.activate(b);
    lib.rate=maxRate;
    lib.gains={1,2,3,4,5,6,7,8,9,10,11,12};
    lib.find(a)->sortByFilename();
    lib.find(a)->append({one});
    lib.removeTrack({a,0});
    require(lib.move({b},{0,0})==Row{b},"reorder identically named albums");
    const auto path=dir/L"albums.playlist";
    Library copy;
    require(lib.save(path) && copy.load(path) && copy.groups.size()==2,"save album bookmarks");
    auto& first=copy.groups[0];
    auto& second=copy.groups[1];
    require(copy.active()==&first && copy.rate==maxRate && copy.gains.size()==12,
            "active settings follow the correct identically named album");
    copy.activate(second.id);
    require(copy.rate==minRate && copy.gains==Bands{-12,4,12},
            "an inactive album keeps exact speed limits and EQ gains");
    require(first.current==1 && first.resumeSeconds==0. && second.current==1 &&
            second.items[1].path==three && second.resumeSeconds==36.125,
            "zero and nonzero bookmarks follow album and track through reordering");
    Snapshot scan{second.id};
    scan.names[three]={one,100};
    scan.files[one]={42,1000};
    scan.files[two]={43,2000};
    require(copy.reconcile(scan).selectedRenamed && second.current==0 &&
            second.items[0].path==one && second.resumeSeconds==36.125,
            "renaming and sorting a bookmarked track keep the position");
    scan.names.clear();
    scan.files.erase(one);
    scan.deleted.insert(one);
    require(copy.reconcile(scan).removed==1 && !second.resumeSeconds && second.current==0,
            "removed file never passes its time to the replacement");
    copy.removeTrack({first.id,first.current});
    require(!first.resumeSeconds,"removing a bookmarked song clears its time");
    first.resumeSeconds=8;
    require(!first.advance(1,true) && !first.resumeSeconds,"finishing an album clears its bookmark");
    second.resumeSeconds=4;
    second.clear();
    require(!second.resumeSeconds,"clearing an album discards its position");
    copy.activate(first.id);
    require(copy.rate==maxRate && copy.gains.size()==12,"settings survive the end of playback");

    first.append({two,three});
    first.sortBy({SortField::artist,true});
    require(copy.move({first.id,0},{first.id,2}).track==1,"manual edit of artist order");
    second.append({one,two,three});
    second.sortBy({SortField::random,false});
    second.sorting.descending=true; // Simulate a playlist written with the old reverse shuffle option.
    Library reloaded;
    require(copy.save(path) && reloaded.load(path),"read custom album orders");
    const auto& manual=reloaded.groups[0];
    const auto& random=reloaded.groups[1];
    require(manual.manualOrder && manual.sorting==TrackSort{SortField::artist,true} &&
            manual.items[0].path==first.items[0].path,"remember manual indicator and previous sort");
    require(!random.manualOrder && random.sorting==TrackSort{SortField::random,false} &&
            random.items[0].path==second.items[0].path && random.items[1].path==second.items[1].path,
            "opening an old reversed shuffle drops the direction without rearranging its songs");
}

void damage(const fs::path& dir) {
    Library source;
    auto& group=source.create(L"保留");
    group.append({dir/L"1.mp3",dir/L"2.flac"});
    group.items[1].artist=std::wstring(70000,L'音');
    const auto path=dir/L"damage.playlist";
    require(source.save(path),"prepare damage test");
    const auto good=contents(path);
    Library live;
    require(live.load(path),"read before damage");
    auto reject=[&](std::string data) {
        store(path,data);
        require(!live.load(path) && live.groups.size()==1 && live.groups[0].name==L"保留" &&
                live.groups[0].size()==2 && !live.save(path) && contents(path)==data,
                "failed read preserves library and blocks autosave");
    };
    reject("MyMusic5 unsupported\n");
    reject("1 2 3 4 "+std::string(100000,'0'));
    reject("MyMusic3 invalid header\n");
    reject(good.substr(0,4));
    reject(good.substr(0,8));
    reject(good.substr(0,18));
    reject(good.substr(0,good.size()/2));
    reject(good.substr(0,good.size()-1));
    reject(good+"extra");
    for (size_t index:std::array<size_t,7>{0,8,12,16,23,good.size()/2,good.size()-1}) {
        auto damaged=good;
        damaged[index]^=0x40;
        reject(damaged);
    }
    store(path,good);
    require(live.load(path) && live.save(path),"successful retry unlocks save");
    live.groups[0].items[1].coverKey="invalid";
    require(!live.save(path) && contents(path)==good,"failed write preserves last valid file");
}
}
int main() {
    winrt::init_apartment();
    auto dir=fs::temp_directory_path()/(L"MyMusic-storage-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    int result=0;
    try { upgrade(dir); large(dir); albumBookmarks(dir); damage(dir); }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; result=1; }
    fs::remove_all(dir);
    winrt::uninit_apartment();
    return result;
}
