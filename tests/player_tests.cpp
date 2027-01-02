#include "library.h"
#include "player.h"
#include <winrt/base.h>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

static void expect(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

static void check(HRESULT hr, const char* message) {
    if (FAILED(hr)) {
        std::cerr << "HRESULT 0x" << std::hex << static_cast<unsigned long>(hr) << '\n';
        throw std::runtime_error(message);
    }
}

#include "wave.h"
#include "cover_fixture.h"

// Legacy fixtures must stay textual even when the production writer changes.
static void legacyTrack(std::ostream& out,const fs::path& path,double duration=0,
                        const std::string& key={},bool early=false) {
    out<<"T "<<std::quoted(winrt::to_string(path.native()))<<" \"\" \"\" "<<duration
       <<" 250 0 0 0 0 12345 1 1 0 0.15 0.75 0";
    if (!early) out<<" 0 "<<std::quoted(key)<<" 1";
    out<<'\n';
}

static void testList(const fs::path& dir) {
    fs::create_directories(dir / "sub");
    auto first = dir / L"歌曲 #1.wav";
    makeWave(first);
    makeWave(dir / L"sub" / L"test.WAV");
    std::ofstream(dir / "ignore.txt");
    Playlist q;
    {
        Playlist filtered;
        Paths all;
        for (auto ext:ImportFilter::extensions) all.emplace_back(dir/(L"file"+std::wstring(ext)));
        expect(!filtered.formats.blocked && filtered.append(all)>=0 &&
               filtered.size()==int(all.size())-1 && !isAudio(all.back()),"allow all supported audio by default");
        for (size_t i=0;i<all.size();++i) {
            filtered.clear();
            filtered.formats.blocked=ImportFilter::all^(1u<<i);
            const auto index=filtered.append(all);
            if (all[i].extension()==L".cue") expect(index==-1 && !filtered.size(),"a cue sheet alone is not audio");
            else expect(index==0 && filtered.size()==1 && filtered.items[0].path==all[i],"independent extension filter");
        }
        Library albums;
        auto from=albums.create(L"from").id;
        auto to=albums.create(L"to").id;
        albums.find(from)->append({first});
        albums.find(to)->formats.blocked=ImportFilter::type(L"file.WAV");
        expect(!albums.move({from,0},{to,0}).group && albums.find(from)->size()==1 &&
               !albums.find(to)->size(),"rejected move preserves the source");
        albums.find(to)->formats.blocked=0;
        expect(albums.move({from,0},{to,0}).group==to,"accept move after enabling format");
        auto& list=*albums.find(to);
        const fs::path mp3=dir/L"filtered.mp3",last=dir/L"last.wav";
        list.append({mp3,last});
        list.addFolder(dir,false);
        list.setFormats({ImportFilter::type(L"absent.ogg")});
        expect(!list.hasFilteredFiles(),"an unused format rule has no album indicator");
        list.setFormats({ImportFilter::type(mp3)});
        expect(list.hasFilteredFiles(),"hidden songs set the album indicator");
        list.remove(0);
        Snapshot snapshot;
        snapshot.scanned.push_back({dir,false});
        for (const auto& path:{first,mp3,last}) snapshot.files[path]={1,99};
        list.reconcile(snapshot);
        expect(list.fileCounts()[5]==1 && list.fileCounts()[0]==1 && list.size()==1,
               "manual removals stay excluded from file counts");
        list.setFormats({});
        expect(!list.hasFilteredFiles() && list.size()==2 && list.items[0].path==mp3 && list.items[1].path==last,
               "manual order after removing a visible song before a hidden song");
        list.setFormats({ImportFilter::type(mp3)});
        snapshot.files.erase(mp3);
        list.reconcile(snapshot);
        expect(!list.hasFilteredFiles(),"deleting the last hidden file clears the indicator");
        snapshot.files[mp3]={2,33};
        list.reconcile(snapshot);
        expect(list.size()==1 && list.hasFilteredFiles(),"blocked files first discovered by a scan show the indicator");
        snapshot.files.erase(mp3);
        snapshot.sheets.insert(dir/L"unused.cue");
        list.reconcile(snapshot);
        expect(!list.hasFilteredFiles(),"an unused but enabled CUE is not a filtered file");
        list.setFormats({ImportFilter::sheet});
        expect(list.hasFilteredFiles(),"a filtered external CUE also counts");
        list.setFormats({});
        expect(list.size()==1 && !list.fileCounts()[0],"deleted hidden files are not restored");
    }
    {
        Playlist ordered;
        const auto one=dir/L"01.wav",two=dir/L"02.flac",three=dir/L"03.wav",four=dir/L"04.wav";
        ordered.append({three,two,one});
        ordered.select(2);
        ordered.setFormats({ImportFilter::type(two)});
        ordered.setFormats({});
        expect(ordered.size()==3 && ordered.items[1].path==two && ordered.current==2,
               "restoring a hidden track keeps the original order and selection");
        ordered.setFormats({ImportFilter::type(two)});
        ordered.sortBy({SortField::chapter,true});
        ordered.append({four});
        ordered.setFormats({});
        expect(ordered.size()==4 && ordered.items[0].path==four && ordered.items[2].path==two &&
               ordered.current==1 && ordered.items[1].path==three,
               "restoring a hidden track honors a new order and newly added tracks");
    }
    expect(isAudio(L"track.FLaC") && isAudio(L"music.aIfF") && isAudio(L".track.Mp3") &&
           !isAudio(L".mp3") && !isAudio(dir/L".FLAC") && !isAudio(dir/L"broken.wav.txt"),
           "audio suffixes and extensionless dotfiles");
    const FolderSource direct{dir/L"sub",false},nested{dir/L"sub",true},root{dir.root_path(),true};
    expect(direct.contains(dir/L"SUB"/L"a.wav") && !direct.contains(dir/L"sub"/L"more"/L"a.wav") &&
           nested.contains(dir/L"sub"/L"more"/L"a.wav") && !nested.contains(dir/L"subset"/L"a.wav") &&
           root.contains(first),"folder boundaries, recursion, case and drive roots");
    auto batch = collectAudio({dir});
    expect(batch.size() == 2, "scan nested directories and filter");
    expect(collectAudio({dir},false).size() == 1, "exclude subfolders");
    q.append(batch);
    q.append({first, dir / "sub" / "TEST.wav", dir / "three.mp3"});
    expect(q.size() == 3 && q.current == 0, "deduplicate and select");
    expect(q.advance(-1) && q.current == 2, "manual previous wraps");
    expect(!q.advance(1, true) && q.current == 2, "stop after last track");
    q.setMode(Mode::loop);
    expect(q.advance(1, true) && q.current == 0, "loop playlist");
    q.setMode(Mode::repeat);
    expect(q.advance(1, true) && q.current == 0, "repeat track");
    expect(q.advance(1) && q.current == 1, "manual next in repeat mode");
    q.setMode(Mode::shuffle);
    int a = q.current;
    q.advance(1, true);
    int b = q.current;
    q.advance(1, true);
    int c = q.current;
    expect(std::set<int>{a, b, c}.size() == 3, "shuffle cycle");
    expect(q.advance(-1) && q.current == b, "shuffle history");
    expect(q.advance(1) && q.current == c, "shuffle forward");
    q.setMode(Mode::reverse);
    q.select(q.first());
    expect(q.current == 2 && q.advance(1,true) && q.current == 1, "reverse starts at end");
    expect(q.advance(1,true) && q.current == 0 && !q.advance(1,true), "reverse stops at first");
    q.setMode(Mode::shuffle);
    Library lib;
    lib.setMode(Mode::reverse);
    lib.volume = 0.37;
    lib.rate = 1.37;
    lib.gains = {2,-4,7,0};
    lib.theme = 2;
    lib.recursive = false;
    auto& firstGroup = lib.create(L"收藏 音乐");
    firstGroup.sortBy({SortField::chapter});
    firstGroup.append(batch);
    expect(firstGroup.items.front().path==first && firstGroup.items.back().path.filename()==L"test.WAV",
           "numbered file before the unnumbered one irrespective of directory order");
    firstGroup.expanded = false;
    lib.activeId = firstGroup.id;
    auto& second = lib.create(L"另一张专辑");
    second.append({first});
    expect(lib.rows().size() == 3 && lib.active()->size() == 2, "collapse independent of playback");
    expect(!second.advance(1,true) && lib.active()->current == 1, "stay inside collection");
    auto state = dir / "state";
    auto song=lib.current();
    song->title=L"夜色 \"漫步\"";
    song->artist=L"一\\二 & 三";
    song->duration=147.5;
    song->info={987654,320000,48000,2,24};
    song->modified=12345;
    song->setCoverKey(coverFixture(state,18));
    song->level={.15,.75,true};
    song->coverKnown=song->cached=true;
    lib.session.directory=dir;
    lib.session.lightTheme=2;
    lib.session.darkTheme=11;
    lib.session.pinned=lib.session.maximized=lib.session.mini=true;
    lib.session.x=-900;
    lib.session.y=152;
    lib.session.width=1800;
    lib.session.height=1000;
    lib.session.miniX=1024;
    lib.session.miniY=-150;
    lib.save(state);
    Library restored;
    restored.load(state);
    expect(restored.groups.size() == 2 && restored.current() && restored.current()->path == song->path &&
        restored.active()->name == L"收藏 音乐" && !restored.active()->expanded &&
        restored.mode == lib.mode && restored.targetId != restored.activeId && restored.rate == lib.rate &&
        restored.volume == lib.volume && restored.theme == 2 && restored.gains == lib.gains &&
        !restored.recursive, "restore multiple playlists and settings");
    auto item=restored.current();
    auto& session=restored.session;
    expect(session.x==-900 && session.y==152 && session.width==1800 && session.height==1000 &&
           session.pinned && session.mini && session.maximized && session.miniX==1024 && session.miniY==-150 &&
           session.directory==dir && session.lightTheme==2 && session.darkTheme==11,"restore placements and theme pairs");
    expect(item->title==song->title && item->artist==song->artist && item->duration==song->duration &&
           item->info.bytes==987654 && item->info.bitrate==320000 && item->info.sampleRate==48000 &&
           item->info.channels==2 && item->info.bits==24 && item->cached && item->modified==12345 &&
           item->coverKnown && item->coverKey()==song->coverKey() && !restored.coverFor(*item).empty() &&
           item->level==song->level,"cache audio properties and binary cover");
    // An existing 3.9 playlist has an RMS from the five-second sampling plan.
    const auto previousPlan=dir/L"old-levels.playlist";
    {
        std::ofstream output(previousPlan,std::ios::binary);
        output<<"MyMusic3 -2 -2 0 1 0.37 2 0\nV 1 0.15 2\nU 0 0\n";
        legacyTrack(output,song->path,song->duration,song->coverKey());
    }
    Library upgraded;
    upgraded.load(previousPlan);
    expect(upgraded.match.enabled && !upgraded.match.reference && upgraded.current() &&
           !upgraded.current()->level.measured() && upgraded.current()->coverKey()==song->coverKey() &&
           upgraded.volume==lib.volume,"invalidate only old levels and reference");
    // 3.10.0 cached a duration estimate for raw AAC and could sample
    // different regions on long AAC and FLAC tracks. Other tags stay valid.
    const auto previousSeek=dir/L"old-seek.playlist";
    {
        Library source;
        source.defaultAlbum().append({dir/L"1.AAC",dir/L"2.flac",dir/L"3.m4a"});
        for (auto& track:source.defaultAlbum().items) {
            track.duration=9.964;
            track.cached=true;
            track.modified=12345;
            track.level={.15,.75,true};
        }
        const auto saved=dir/L"current-seek.playlist";
        expect(source.save(saved),"save cached durations");
        Library current;
        current.load(saved);
        expect(current.defaultAlbum().size()==3 && current.defaultAlbum().items[0].cached &&
               current.defaultAlbum().items[0].duration>9 && current.defaultAlbum().items[1].level.measured(),
               "preserve current timing cache");
        std::ofstream output(previousSeek,std::ios::binary);
        output<<"MyMusic3 -2 -2 0 1 0.37 2 0\nV 1 0.15 3\nU 0 0\n";
        for (const auto& t:source.defaultAlbum().items) legacyTrack(output,t.path,t.duration);
    }
    Library timing;
    timing.load(previousSeek);
    const auto& cached=timing.defaultAlbum().items;
    expect(cached.size()==3 && !cached[0].cached && !cached[0].duration && !cached[0].level.measured() &&
           !cached[1].cached && !cached[1].duration && !cached[1].level.measured() &&
           cached[2].cached && cached[2].level.measured() && timing.match.reference==.15,
           "refresh only pre-index AAC/FLAC durations and sampled levels");
    restored.find(restored.targetId)->clear();
    expect(restored.groups.size() == 2 && restored.active()->size() == 2, "clear only target");
    restored.remove(restored.targetId);
    expect(restored.active() && restored.groups.size() == 1, "delete only target");
    restored.clear();
    expect(!restored.current() && fs::exists(first), "clearing all leaves files alone");
    std::ofstream(state) << "0 1 3 73\n" << winrt::to_string(first.native()) << '\n';
    Library migrated;
    migrated.load(state);
    expect(migrated.current() && migrated.current()->path == first && migrated.rate == 1.25 &&
        migrated.mode == Mode::loop && migrated.volume == .73, "legacy list migration");
    std::ofstream(state) << "MyMusic2 0 0 0 1 0.37 2 0 4 5 6 7\nG 1 0 "
                         <<winrt::to_string(dir.filename().native())<<'\n'<<winrt::to_string(first.native())<<'\n';
    Library previous;
    previous.load(state);
    expect(previous.current() && previous.active()->folders.size()==1 &&
           previous.active()->folders[0].root==dir && !previous.active()->folders[0].recursive &&
           previous.gains==Bands{0,4,0,5,0,6,7,0} &&
           !previous.current()->cached,"migrate previous linked folder and EQ");
    expect(previous.save(state) && previous.save(state),"cache migrated list and update");
    Library backup;
    backup.load(state.native()+L".bak");
    expect(backup.current() && backup.current()->path==first && backup.gains[6]==7,"preserve pre-upgrade backup");
    q.select(1);
    q.remove(0);
    expect(q.current == 0 && q.size() == 2, "remove earlier item");
    q.remove(1);
    expect(q.advance(1) && q.current == 0, "single item shuffle");
    q.remove(0);
    expect(q.current == -1 && !q.advance(1), "empty playlist");
}

static void testSortRules(const fs::path& dir) {
    const auto one=dir/L"Z"/L"A10.flac",two=dir/L"A"/L"a2.wav",three=dir/L"C3.mp3",unknown=dir/L"D.mp3";
    Playlist list;
    list.items={{one,L"tag 2",L"Charlie",2.5},{two,L"tag 9",L"alpha",1.3},
                {three,L"tag 1",L"Beta",2.6},{unknown}};
    list.items[0].setAlbum(L"Acoustic");
    list.items[1].setAlbum(L"现场版");
    list.items[2].setAlbum(L"acoustic");
    list.items[3].setAlbum(L"");
    for (int i=0;i<3;++i) {
        list.items[i].info.bytes=uint64_t(3-i)<<33;
        list.items[i].modified=uint64_t((i+1)%3+1)<<40;
    }
    list.select(1);
    list.resumeSeconds=.75;
    list.items[1].lyricSettings=std::make_shared<LyricSettings>(dir/L"other.lrc",-300);
    auto paths=[&] {
        Paths result;
        for (const auto& track:list.items) result.push_back(track.path);
        return result;
    };
    auto checkOrder=[&](SortField field,Paths forward,Paths backward) {
        for (bool desc:{false,true}) {
            const auto target=list.items[0].path;
            const int index=list.sortBy({field,desc},0);
            expect(paths()==(desc?backward:forward) && list.items[index].path==target,
                   "sort order, missing data and import cursor");
            const auto& selected=list.items[list.current];
            expect(selected.path==two && list.resumeSeconds==.75 && selected.lyricSettings->delay==-300,
                   "sort preserves current track, resume position and lyrics");
        }
    };
    checkOrder(SortField::filename,{one,two,three,unknown},{unknown,three,two,one});
    checkOrder(SortField::chapter,{two,three,one,unknown},{one,three,two,unknown});
    checkOrder(SortField::bytes,{three,two,one,unknown},{one,two,three,unknown});
    checkOrder(SortField::modified,{three,one,two,unknown},{two,one,three,unknown});
    checkOrder(SortField::artist,{two,three,one,unknown},{one,three,two,unknown});
    checkOrder(SortField::album,{one,three,two,unknown},{two,one,three,unknown});
    checkOrder(SortField::duration,{two,one,three,unknown},{three,one,two,unknown});
    for (int i=0;i<64;++i) {
        const auto last=paths();
        list.sortBy({SortField::random,i%2!=0});
        expect(!list.sorting.descending,"legacy shuffle direction is ignored");
        expect(paths()!=last && list.items[list.current].path==two && list.resumeSeconds==.75,
               "another shuffle never repeats the previous order");
    }
    auto previous=paths();
    previous.push_back(dir/L"01.wav");
    list.append({previous.back()});
    expect(paths()==previous,"adding does not reshuffle");
    list.sortBy({SortField::chapter,true});
    const auto next=dir/L"99.wav";
    expect(list.append({next})==0 && list.items.front().path==next && list.items[list.current].path==two,
           "subsequent imports honor album sort and track selection");
    Playlist pair;
    pair.append({one,two});
    for (int i=0;i<12;++i) {
        const auto first=pair.items[0].path;
        pair.sortBy({SortField::random,i%2==0});
        expect(pair.items[1].path==first,"two-song shuffle changes on every click");
    }
    pair.sortBy({SortField::bytes,true});
    Snapshot scan;
    scan.files[one]={1,100};
    scan.files[two]={2,200};
    pair.reconcile(scan);
    expect(pair.items.front().path==two,"scan applies file sizes to the selected order");
    scan.files[one]={3,300};
    pair.reconcile(scan);
    expect(pair.items.front().path==one,"size-only change reorders existing files");
}

static void testFilenameOrder(const fs::path& dir) {
    testSortRules(dir);
    Playlist alpha;
    const auto targetIndex=alpha.append({dir/L"B.wav",dir/L"a2.mp3",dir/L"A10.flac"});
    expect(alpha.sorting==TrackSort{SortField::filename} && !alpha.manualOrder && targetIndex==2 &&
           alpha.items[0].nameView()==L"A10" && alpha.items[1].nameView()==L"a2" &&
           alpha.items[2].nameView()==L"B","default filename order ignores case and compares digits as text");
    auto ordered=[](const Paths& input, const Paths& expected) {
        Playlist list;
        list.sortBy({SortField::chapter});
        list.append(input);
        Paths result;
        for (const auto& item:list.items) result.push_back(item.path);
        expect(result==expected, "numeric filename order");
    };
    ordered({L"第10章｜第1集｜结尾.wav", L"第3章｜第10集｜尾声.mp3", L"第3章（外篇）｜第2集｜标题99.flac",
             L"第3章｜第1集｜.mp3", L"第二章｜第十二集.m4a", L"第3章.mp3"},
            {L"第二章｜第十二集.m4a", L"第3章.mp3", L"第3章｜第1集｜.mp3", L"第3章（外篇）｜第2集｜标题99.flac",
             L"第3章｜第10集｜尾声.mp3", L"第10章｜第1集｜结尾.wav"});
    ordered({L"第一百八十二集.mp3", L"第00010集.wav", L"第1-集.mp3", L"第十一集.flac", L"第０２集.wav",
             L"第两千零二集.mp3", L"第183集.wav", L"第零集.mp3", L"第壹佰捌拾壹集.aac", L"第二〇一集.mp3"},
            {L"第零集.mp3",L"第1-集.mp3",L"第０２集.wav",L"第00010集.wav",L"第十一集.flac",L"第壹佰捌拾壹集.aac",
             L"第一百八十二集.mp3",L"第183集.wav",L"第二〇一集.mp3",L"第两千零二集.mp3"});
    ordered({L"一起出发.mp3",L"S02E10.mp3",L"S02E2.wav",L"S1E20.mp3",L"序言.m4a",L"03_001_11.wav",L"3_1_2.mp3"},
            {L"S1E20.mp3",L"S02E2.wav",L"S02E10.mp3",L"3_1_2.mp3",L"03_001_11.wav",L"一起出发.mp3",L"序言.m4a"});
    ordered({L"旧版1990-第10集.wav",L"新版2025-第2集.wav",L"第十集-2.wav",L"第十集-1.wav"},
            {L"新版2025-第2集.wav",L"第十集-1.wav",L"第十集-2.wav",L"旧版1990-第10集.wav"});
    ordered({L"第十集.mp3",L"10.wav",L"010.flac",L"100000000000000000000000.wav",L"99999999999999999999999.wav"},
            {L"第十集.mp3",L"10.wav",L"010.flac",L"99999999999999999999999.wav",L"100000000000000000000000.wav"});

    const auto a=dir/L"第1-集.wav", b=dir/L"第二集.mp3", c=dir/L"第十集.wav";
    Library lib;
    auto& group=lib.create(L"按文件名播放");
    group.sortBy({SortField::chapter});
    lib.activeId=group.id;
    group.append({c});
    group.items[0].title=L"第一集"; // A tag must not override the filename.
    group.items[0].cached=true;
    group.items[0].duration=37.5;
    const auto key=coverFixture(dir/L"numbered.playlist",37);
    group.items[0].setCoverKey(key);
    group.items[0].coverKnown=true;
    int target=group.append({b,a});
    expect(target==1 && group.current==2 && lib.current()->path==c && lib.current()->cached,
           "remap requested and playing songs on insertion");
    expect(group.advance(-1) && lib.current()->path==b && group.advance(1) && lib.current()->path==c,
           "transport follows numeric order");
    // Recreate an older cached playlist whose selection precedes the new order.
    auto state=dir/L"numbered.playlist";
    {
        std::ofstream out(state,std::ios::binary);
        out<<"MyMusic3 0 0 0 1 0.37 2 0\nW 0 0 0 0 96 0 0 0 0 0 0.45 0 0 17.5 0.65 \"\"\n"
           <<"V 0 0 3 1\nG 1 0 0 \"test\" \"\"\n";
        legacyTrack(out,c,37.5,key);
        legacyTrack(out,b);
        legacyTrack(out,a);
    }
    Library restored;
    restored.load(state);
    expect(restored.active() && restored.active()->current==2 && restored.current()->path==c &&
           restored.current()->coverKey()==key && !restored.coverFor(*restored.current()).empty() && restored.current()->duration==37.5 &&
           restored.session.position==17.5,"sort cached playlist retaining metadata and selected file");
    std::ofstream(state)<<"MyMusic2 0 0 0 1 0.37 2 0 0 0 0 0\nG 1 0 old\n"
                        <<winrt::to_string(c.native())<<'\n'<<winrt::to_string(b.native())<<'\n';
    restored.load(state);
    expect(restored.active() && restored.active()->current==1 && restored.current()->path==c,
           "remap selected file in legacy list");
}

static void testMoves(const fs::path& dir) {
    Library lib;
    const int loose=lib.defaultAlbum().id;
    auto book=dir/L"有声书";
    fs::create_directory(book);
    const auto a=book/L"第10集.wav",b=book/L"第11集.wav",newer=book/L"第1集.wav";
    const auto song=dir/L"2.wav";
    makeWave(a);
    makeWave(b);
    makeWave(song);
    lib.defaultAlbum().sortBy({SortField::chapter});
    lib.defaultAlbum().append({dir/L"1.wav",song,dir/L"10.wav"});
    lib.defaultAlbum().select(1);
    lib.activeId=loose;
    lib.current()->cached=true;
    const auto key=coverFixture(dir/L"moves.playlist",55);
    lib.current()->setCoverKey(key);
    int x=lib.create(L"甲").id;
    int y=lib.create(L"乙").id;
    lib.find(x)->addFolder(book,true);
    lib.find(x)->append({b,a});
    expect(!lib.move({x},{y,0}).group && !lib.move({x,2},{0,0}).group &&
           !lib.move({x,0},{x,1}).group && !lib.find(x)->manualOrder,"invalid and unchanged drops");
    expect(lib.move({loose,1},{loose,3})==Row{loose,2} && lib.current()->path==song &&
           lib.defaultAlbum().manualOrder,"manual order within default album");
    expect(lib.move({y},{0,1})==Row{y} &&
           lib.rows(true)==std::vector<Row>{{loose},{y},{x}},
           "default album takes one header slot");
    expect(lib.move({loose,2},{x,1})==Row{x,1} && lib.activeId==x && lib.current()->path==song &&
           lib.current()->cached && lib.current()->coverKey()==key,"move active song with cached tags");
    expect(lib.move({x,2},{x,0})==Row{x,0} && lib.current()->path==song &&
           lib.active()->current==2 && lib.active()->excluded.empty(),"reorder around selection");
    expect(lib.move({x,1},{y,0})==Row{y,0} && lib.current()->path==song &&
           lib.active()->excluded.contains(a),"exclude linked file after transfer");
    lib.find(y)->append({dir/L"2.WAV"});
    expect(!lib.move({x,1},{y,1}).group && lib.activeId==x && lib.find(y)->size()==2 &&
           lib.current()->path==song,"case-insensitive duplicate preserves both lists");
    makeWave(newer);
    Snapshot snapshot{x};
    snapshot.scanFolder(book,true,{});
    lib.reconcile(snapshot);
    auto& items=lib.active()->items; // The moved file stays outside the folder's queue.
    expect(items.size()==3 && items[0].path==b && items[1].path==song && items[2].path==newer,
           "rescan appends new file without restoring moved track");
    auto state=dir/L"moved.playlist";
    expect(lib.save(state),"save manual orders");
    Library copy;
    copy.load(state);
    int first=copy.groups.at(1).id,second=copy.groups.at(2).id;
    expect(copy.rows(true)==std::vector<Row>{{copy.defaultId},{first},{second}} &&
           copy.groups[1].name==L"乙" && copy.groups[2].name==L"甲" && copy.activeId==second &&
           copy.current()->path==song && copy.active()->items.front().path==b &&
           copy.active()->excluded.contains(a) && copy.active()->manualOrder && copy.defaultAlbum().manualOrder,
           "restore order, active track and folder exclusions after restart");
    expect(copy.active()->advance(1,true) && copy.current()->path==newer &&
           copy.active()->advance(-1) && copy.current()->path==song,"playback follows manual order");
    copy.active()->sortBy({SortField::chapter});
    expect(!copy.active()->manualOrder && copy.active()->items.front().path==newer &&
           copy.current()->path==song,"restore numeric order without losing selection");
    expect(copy.move({first,0},{second,0})==Row{second,0} && !copy.active()->excluded.contains(a) &&
           copy.current()->path==song,"return file to linked folder");
    copy.removeTrack({copy.defaultId,0});
    expect(copy.rows(true)==std::vector<Row>{{copy.defaultId},{first},{second}},"keep album order after deletion");
    expect(!copy.move({second,copy.active()->current},{0,1}).group,"tracks cannot be moved outside albums");
    expect(copy.move({second,copy.active()->current},{copy.defaultId,1})==Row{copy.defaultId,1} &&
           copy.activeId==copy.defaultId && copy.current()->path==song,"move song back into default album");
    Snapshot missing{copy.defaultId};
    missing.manual=true;
    missing.deleted.insert(dir/L"10.wav");
    copy.reconcile(missing);
    expect(copy.rows(true)==std::vector<Row>{{copy.defaultId},{first},{second}} &&
           copy.current()->path==song,"manual refresh of missing loose files preserves order");

    // A 3.3 file has no manual-order fields on U and G lines.
    auto old=dir/L"old.playlist";
    {
        std::ofstream out(old,std::ios::binary);
        out<<"MyMusic3 1 1 0 1 0.37 2 0\nU 0\n";
        for (const auto& t:lib.defaultAlbum().items) legacyTrack(out,t.path,0,{},true);
        for (const auto& group:lib.groups) {
            if (group.id==lib.defaultId) continue;
            const auto root=group.folders.empty()?std::string{}:winrt::to_string(group.folders[0].root.native());
            out<<"G 1 "<<group.current<<" 1 "<<std::quoted(winrt::to_string(group.name))<<' '
               <<std::quoted(root)<<'\n';
            for (const auto& t:group.items) legacyTrack(out,t.path,0,{},true);
        }
    }
    copy.load(old);
    expect(!copy.defaultAlbum().manualOrder && !copy.groups.at(1).manualOrder &&
           copy.groups[0].name==L"默认专辑" && copy.rows(true).at(0)==Row{copy.defaultId} &&
           copy.current() && copy.current()->path==song && copy.active()->items.front().path==newer,
           "keep default layout, automatic order and selection when upgrading 3.3");
}

static void testPresetStorage(const fs::path& dir) {
    const auto state=dir/L"preset.playlist";
    std::ofstream(state)<<"MyMusic3 -1 -1 0 1.25 0.25 4 1 -5 -4 -3 -1 0 1 3 5 3 1 0 -1\n"
                        <<"G 1 -1 0 \"My first album\" \"\" 0 -1\n";
    Library lib;
    lib.load(state);
    expect(lib.gains==presets[2].gains && lib.groups.size()==1 && lib.groups[0].name==L"My first album" &&
           !lib.currentPreset() && lib.rate==1.25,"convert twelve-band voice preset and keep album");
    lib.gains={-12,-11,-6,-3,0,2,8,12};
    lib.userPresets={{L"午后 \"Jazz\" \\ A",presets[6].gains},{L"语音 · 01",lib.gains},{L"Room B",lib.gains}};
    lib.selectedPreset=1;
    expect(!lib.presetNameAvailable(L"room b") && !lib.presetNameAvailable(L"人声") &&
           lib.presetNameAvailable(L"语音 · 01",1),"preset name uniqueness and rename exception");
    lib.gains[1]=3;
    expect(lib.save(state),"save eight-band EQ");
    Library copy;
    copy.load(state);
    expect(copy.gains==lib.gains && copy.selectedPreset==1 && copy.userPresets==lib.userPresets &&
           copy.currentPreset() && copy.currentPreset()->gains[1]==-11,
           "round-trip Unicode, quotes, duplicate curves and unsaved adjustment");
    copy.clear();
    expect(copy.userPresets==lib.userPresets && copy.currentPreset() && copy.groups.empty(),
           "clearing albums does not erase EQ presets");
    {
        std::ofstream out(state);
        out<<"MyMusic3 -1 -1 0 1.25 0.25 4 1\n";
        for (const auto& preset:lib.userPresets) {
            out<<"P "<<(&preset==lib.currentPreset())<<' '<<std::quoted(winrt::to_string(preset.name));
            for (int db:preset.gains) out<<' '<<db;
            out<<'\n';
        }
        out<<"P 1 \"Incomplete\" 0 1 2\n"
           <<"P 1 \"ROOM B\" 0 0 0 0 0 0 0 0\n"
           <<"P 0 \"clipped\" -88 -12 -10 -9 2 8 12 14\n";
    }
    copy.load(state);
    expect(copy.userPresets.size()==4 && copy.selectedPreset==1 &&
           copy.userPresets.back().gains==Bands{-12,-12,-10,-9,2,8,12,12},
           "skip invalid and duplicate presets, clamp gain and keep selection");

    lib.userPresets.clear();
    lib.session.spectrumBands=23;
    Bands custom;
    expect(!custom.setFrequency(-1,20) && !custom.setFrequency(8,20000) &&
           !custom.setFrequency(0,19) && !custom.setFrequency(7,20001) &&
           !custom.setFrequency(2,80) && !custom.setFrequency(2,500) && custom==Bands{},
           "out-of-range and non-increasing EQ centres leave the curve untouched");
    expect(custom.setFrequency(0,20) && custom.setFrequency(7,20000) &&
           custom.setFrequency(2,81) && custom.setFrequency(2,499) &&
           custom.neutral() && custom.customFrequencies() && custom.resample(8)==custom,
           "inclusive Hz endpoints and neighbours one Hz apart work on neutral curves");
    const auto original=custom;
    auto invalid=custom.frequencies();
    invalid[3]=invalid[2];
    expect(!custom.setFrequencies(invalid) && custom==original,"reject invalid stored layouts atomically");
    expect(custom.setFrequency(2,200) && custom.setFrequency(0,31) && custom.setFrequency(7,16000) &&
           !custom.customFrequencies() && custom==Bands{},"restoring the defaults recovers canonical identity");
    Bands sampled{0,12,0};
    expect(sampled.setFrequency(1,500) && sampled.resample(8)[3]==12,
           "resampling interpolates at edited centres");
    expect(sampled.gainAt(20)==0 && sampled.gainAt(500)==12 && sampled.gainAt(20000)==0 &&
           std::abs(sampled.gainAt(200)-6)<1e-6 && sampled.resample(8)[2]==6,
           "gain follows slider interpolation at the log midpoint, centres and endpoints");
    Bands smooth{0,10,0};
    expect(smooth.setFrequencies({100,400,1600}) && !smooth.cubicSpline &&
           std::abs(smooth.gainAt(200)-5)<1e-6,"linear remains the default");
    smooth.cubicSpline=true;
    // With equally spaced log centres the natural spline at each midpoint
    // is 11/16 of the peak, while linear interpolation is 1/2.
    expect(std::abs(smooth.gainAt(200)-6.875)<1e-6 && std::abs(smooth.gainAt(800)-6.875)<1e-6 &&
           smooth.gainAt(20)==0 && smooth.gainAt(400)==10 && smooth.gainAt(20000)==0 &&
           smooth.resample(8).cubicSpline && smooth.resample(8)[2]==7,"natural spline on a log frequency scale");
    expect(smooth.insertFrequency(200)==1 && smooth[1]==7 && smooth[2]==10 && smooth.eraseFrequency(1),
           "insert on the spline without moving existing controls");
    expect(smooth.setFrequencies({20,21,20000}) && smooth.gainAt(1000)==12,
           "limit spline overshoot with tightly spaced controls to slider range");
    auto points=sampled;
    expect(!points.eraseFrequency(0) && points.insertFrequency(500)<0 && points.insertFrequency(19)<0 &&
           points.insertFrequency(20001)<0 && points==sampled,"enforce anchor limits without mutating the curve");
    expect(points.insertFrequency(200)==1 && points[1]==sampled.resample(8)[2] &&
           points.frequency(2)==500 && points[2]==12 &&
           points.eraseFrequency(1) && points==sampled,"insert and remove an anchor without resampling");
    while (points.size()<Bands::maximum)
        expect(points.insertFrequency(points.gapFrequency())>=0,"insert a point into an unoccupied log interval");
    expect(points.insertFrequency(20)<0 && points.size()==12,"enforce the filter count limit");
    auto cascade=[](Bands curve) {
        curve.mode=EqMode::cascade;
        return EqResponse(curve,48000);
    };
    const auto boost=cascade({0,6,0}),cut=cascade({0,-6,0});
    expect(std::abs(boost.db(1000)-6)<1e-6 && std::abs(cut.db(1000)+6)<1e-6 &&
           std::abs(boost.db(4000)-4.065)<.01 && std::abs(cut.db(4000)+2.142)<.01 &&
           std::abs(EqResponse({},44100).db(20))<1e-6,"centre and off-centre responses match the Windows filters");
    expect(EqResponse({},44100).at(20000).degrees==0 && std::abs(boost.at(1000).degrees)<1e-6 &&
           boost.at(500).degrees>0 && boost.at(4000).degrees<0 &&
           cut.at(500).degrees<0 && cut.at(4000).degrees>0,
           "the phase of an isolated boost or cut changes sign at its centre");
    const auto together=cascade({6,-4,0}).at(240);
    const auto left=cascade({6,0,0}).at(240),right=cascade({0,-4,0}).at(240);
    expect(std::abs(together.db-left.db-right.db)<1e-6 &&
           std::abs(together.degrees-left.degrees-right.degrees)<1e-6,"cascaded dB and phase add independently");
    for (int n=Bands::minimum;n<=Bands::maximum;++n) {
        auto curve=Bands::flat(n);
        int previous=0;
        for (int i=0;i<n;++i) {
            expect(curve.frequency(i)>previous && curve.frequency(i)<=16000,"increasing EQ frequencies");
            previous=curve.frequency(i);
            curve[i]=(i*11+n)%25-12;
        }
        expect(curve.resample(n)==curve && Bands::flat(n).neutral(),"exact EQ identity and flat response");
        lib.gains=curve;
        lib.userPresets.push_back({L"试听 "+std::to_wstring(n),curve});
        lib.selectedPreset=n-Bands::minimum;
        lib.gains[n-1]=curve[n-1]==12?-12:12;
        expect(lib.save(state),"save mixed-size presets");
        copy.load(state);
        expect(copy.gains==lib.gains && copy.session.spectrumBands==23 &&
               copy.userPresets==lib.userPresets && copy.currentPreset() &&
               copy.currentPreset()->gains==curve,"preserve exact size, draft, saved curve and spectrum");
    }
    std::ofstream(state)<<"MyMusic3 -1 -1 0 1 0.5 0 1 0 0 0 0 0 0 0 0 0 0 0 0 EQ 99 1 2 3\n"
                        <<"P 0 \"short\" 1 2 3 4 5 6 7 8 EQ 3 3 2\n"
                        <<"P 1 \"bounded\" 0 0 0 0 0 0 0 0 EQ 3 -35 4 35\n";
    copy.load(state);
    expect(copy.gains==Bands{} && copy.userPresets.size()==2 &&
           copy.userPresets[0].gains==Bands{1,2,3,4,5,6,7,8} &&
           copy.currentPreset() && copy.currentPreset()->gains==Bands{-12,4,12},
           "broken EQ extension falls back to the legacy curve, out-of-range gains are clamped");
}

static void testAudio(const fs::path& file) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    expect(hwnd != nullptr, "message window");
    Player p(hwnd);
    auto pump = [&](std::chrono::milliseconds timeout, UINT target = 0) {
        const auto limit = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < limit) {
            MSG m{};
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                if (m.hwnd == hwnd && m.message >= Player::opened && m.message <= Player::failed) {
                    if (!p.accepts(m.wParam)) continue;
                    if (target == m.message) return;
                    if (m.message == Player::failed) {
                        check(static_cast<HRESULT>(m.lParam), "Windows decoder error");
                        throw std::runtime_error("unexpected MediaFailed");
                    }
                } else {
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
            }
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        }
        expect(target == 0, "timeout waiting for media event");
    };
    expect(FAILED(p.open(file.native() + L".missing", 0)), "missing file");
    check(p.open(file, 0), "open");
    check(p.open(file, 0), "switch before asynchronous open completes");
    pump(8s, Player::opened);
    auto start = p.state();
    std::cout << "duration=" << start.duration << " seekable=" << start.canSeek << std::endl;
    expect(std::abs(start.duration - 8) < 0.1 && start.canSeek, "duration and seekability");
    check(p.play(true), "play");
    pump(750ms);
    auto playing = p.state();
    std::cout << "playing=" << playing.playing << " position=" << playing.seconds << std::endl;
    expect(playing.playing && playing.seconds > 0.1, "playback clock");
    check(p.play(false), "pause");
    pump(200ms);
    auto paused = p.state();
    pump(250ms);
    expect(!paused.playing && std::abs(paused.seconds - p.state().seconds) < 0.05, "paused position");
    check(p.seek(2), "seek");
    pump(250ms);
    expect(std::abs(p.state().seconds - 2) < 0.15, "seek result");
    auto fir=presets[3].gains;
    fir.mode=EqMode::minimumPhaseFir;
    check(p.setBands(fir),"apply FIR to a paused prefilled queue");
    expect(p.eqSampleRate()==44100 && std::abs(p.state().seconds-2)<.05 && p.state().gain==0,
           "FIR uses source rate and retains playhead and volume");
    check(p.setRate(1.5), "set playback speed");
    expect(p.eqSampleRate()==66150,"FIR tracks the pitch-changing playback rate");
    check(p.play(true), "resume");
    pump(900ms);
    auto sped = p.state();
    std::cout << "rate=" << sped.rate << " position=" << sped.seconds << std::endl;
    expect(std::abs(sped.rate - 1.5) < 0.01 && sped.seconds > 3, "speed and resume");
    fir.cubicSpline=true;
    check(p.setBands(fir),"update FIR on a playing stream");
    for (double rate : {minRate, 1.37, maxRate}) {
        check(p.setRate(rate), "change speed while playing");
        pump(150ms);
        auto before = p.state();
        pump(500ms);
        auto after = p.state();
        auto delta = after.seconds - before.seconds;
        std::cout << "rate=" << after.rate << " progress in 500ms=" << delta << std::endl;
        expect(std::abs(after.rate - rate) < .001 && std::abs(delta-rate*.5) < .18, "continuous speed");
    }
    auto cascade=fir;
    cascade.mode=EqMode::cascade;
    const auto beforeSwitch=p.state().seconds;
    check(p.setBands(cascade),"return to native cascade while playing");
    check(p.setBands({4,-2,3,0}), "apply fitted IIR while playing");
    check(p.setBands(fir),"return to FIR while playing");
    expect(std::abs(p.state().seconds-beforeSwitch)<.2 && p.state().gain==0,
           "switch paths without a time jump or volume change");
    const auto mark=p.state().seconds;
    check(p.setRate(maxRate,true),"keep pitch during playback");
    expect(p.eqSampleRate()==44100 && p.state().keepPitch && std::abs(p.state().seconds-mark)<.12,
           "enabling pitch preservation keeps source position and restores the native FIR rate");
    check(p.seek(.25),"seek during time stretching");
    for (const auto rate:{maxRate,1.37,minRate}) {
        check(p.setRate(rate,true),"stretch while playing");
        pump(100ms);
        const auto initial=p.state();
        pump(500ms);
        const auto current=p.state();
        const double delta=current.seconds-initial.seconds;
        std::cout<<"pitch held at "<<current.rate<<"x, progress in 500ms="<<delta<<std::endl;
        expect(current.keepPitch && current.rate==rate && std::abs(delta-.5*rate)<.15 &&
               current.queuedBytes<=Player::maxQueueBytes,"source clock and bounded buffering during stretch");
    }
    const auto dragStart=p.state().seconds;
    double previous=dragStart;
    for (int i=0;i<48;++i) {
        check(p.setRate(1.1+.025*i,true),"continuous pitch-preserving slider");
        pump(6ms);
        const auto now=p.state();
        expect(now.seconds>=previous && now.seconds-previous<.16 && now.keepPitch,
               "queued grains retain their original timing during a live rate change");
        previous=now.seconds;
    }
    expect(previous-dragStart>.25,"slider drag doesn't stall playback");
    check(p.play(false),"pause time stretching");
    const auto stopped=p.state().seconds;
    check(p.setRate(1.5,true),"new tempo while paused");
    pump(150ms);
    expect(std::abs(p.state().seconds-stopped)<.01,"changing tempo while paused keeps position");
    check(p.setRate(1.5,false),"restore variable pitch");
    expect(!p.state().keepPitch && p.eqSampleRate()==66150 && std::abs(p.state().seconds-stopped)<.01,
           "restore variable-pitch FIR and original playback clock");
    check(p.setRate(.5,true),"slow final grains");
    check(p.play(true),"resume time stretching");
    check(p.seek(7.5), "seek near end");
    pump(5s, Player::ended);
    expect(std::abs(p.state().seconds-8.)<.01 && p.state().queuedBytes==0,"drain the stretched tail");
    p.close();
    expect(!p.active(), "release player");
    DestroyWindow(hwnd);
}

int main(int argc, char** argv) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    auto dir = fs::temp_directory_path() / (L"MyMusic-test-" + std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    int result = 0;
    try {
        if (argc == 1) testList(dir);
        else if (std::string_view(argv[1])=="--presets") testPresetStorage(dir);
        else if (std::string_view(argv[1])=="--moves") testMoves(dir);
        else if (std::string_view(argv[1])=="--filenames") testFilenameOrder(dir);
        else {
            auto file = dir / L"静音 # 100% 测试.wav";
            makeWave(file);
            testAudio(file);
        }
        std::cout << "OK\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    fs::remove_all(dir);
    winrt::uninit_apartment();
    return result;
}
