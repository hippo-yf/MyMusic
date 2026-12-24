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
    require(check.load(file) && check.session.showLyrics && check.current() && check.current()->path.filename()==L"第20章.m4b" &&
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
            !copy.session.showLyrics && copy.session.showSpectrum &&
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
                b.info.bytes==a.info.bytes && b.info.bitrate==a.info.bitrate && b.info.sampleRate==a.info.sampleRate &&
                b.info.channels==2 && b.info.bits==24 && a.fileId==b.fileId && a.modified==b.modified &&
                b.cached && b.coverKnown && a.unavailable==b.unavailable && a.coverKey==b.coverKey && a.level==b.level,
                "all metadata across compression blocks");
    }
    require(copy.save(file) && contents(file)==data,"identical round trip");
    std::cout<<count<<" tracks, "<<data.size()<<" bytes\n";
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
    try { upgrade(dir); large(dir); damage(dir); }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; result=1; }
    fs::remove_all(dir);
    winrt::uninit_apartment();
    return result;
}
