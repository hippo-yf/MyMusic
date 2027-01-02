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
    require(lib.load(file) && lib.volume==0 && lib.keepPitch && lib.save(file) && lib.load(file) &&
            lib.keepPitch && !fs::exists(backup),
            "empty portable marker and binary without backup");
    lib.defaultAlbum().append({L"relative file.mp3",L"relative file 2.flac"});
    require(lib.save(file) && lib.load(file) && lib.defaultAlbum().size()==2 &&
            lib.defaultAlbum().items[0].path.is_absolute() && lib.defaultAlbum().items[1].path.is_absolute(),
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
    require(lib.load(file) && lib.current() && lib.defaultAlbum().current==1,"migrate text order");
    require(lib.save(file) && lib.save(file),"upgrade v3 in place");
    require(contents(backup)=="earlier backup" && contents(backup+L".1")==text.str() &&
            !fs::exists(backup+L".2"),"keep original backups and upgrade once");
    Library check;
    require(check.load(file) && check.session.showLyrics && check.session.lyricSize==Session::defaultLyricSize &&
            !check.session.customSidebar() && !check.session.uiFonts.custom() && check.keepPitch &&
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

void migrateBinary(const fs::path& dir) {
    // Written by the previous 1.3.0 serializer. One album precedes two
    // manually ordered loose tracks. A different, empty album is targeted.
    const auto file=dir/L"legacy.playlist";
    const auto original=contents(fs::path(__FILE__).parent_path()/L"legacy_playlist.bin");
    require(original.starts_with(playlist_file::magic),"original binary fixture");
    store(file,original);
    Library lib;
    require(lib.load(file) && !lib.session.flatSpectrum && !lib.session.customLayout() &&
            !lib.session.customSidebar() && !lib.session.uiFonts.custom() &&
            lib.groups.size()==3 && lib.defaultId==lib.groups[1].id &&
            lib.targetId==lib.groups[2].id && lib.activeId==lib.defaultId &&
            lib.active()->manualOrder && lib.active()->name==L"默认专辑" &&
            lib.active()->size()==2 && lib.active()->current==1 && lib.current()->path==L"C:\\test\\曲目二.wav",
            "legacy loose queue, placement and album selection");
    require(lib.session.position==8.75 && lib.rate==1.75 && lib.gains==Bands{3,4,5} &&
            lib.groups[0].resumeSeconds==12.5 &&
            !lib.keepPitch && lib.groups[0].savedPlayback==PlaybackSettings{.75,Bands{2,0,-1},-1,false},
            "legacy position and album sound");
    lib.defaultAlbum().name=L"重命名";
    lib.groups[2].name=L"默认专辑";
    require(lib.move({lib.defaultId},{0,3}).group==lib.defaultId && lib.save(file) &&
            contents(file.native()+L".bak")==original,"preserve the exact pre-migration file");
    Library restored;
    require(restored.load(file) && restored.groups.size()==3 && restored.defaultId==restored.groups[2].id &&
            restored.activeId==restored.defaultId && restored.defaultAlbum().name==L"重命名" &&
            restored.targetId==restored.defaultId && restored.save(file) && !fs::exists(file.native()+L".bak.1"),
            "renaming, moving and saving again keep the default album identity");
    restored.remove(restored.defaultId);
    require(!restored.defaultId && !restored.activeId && restored.groups.size()==2 &&
            restored.rows(true).size()==2,"deleting the default leaves ordinary empty albums visible");
    const int other=restored.groups[1].id;
    auto& fresh=restored.defaultAlbum();
    fresh.append({dir/L"single.wav"});
    require(restored.move({fresh.id,0},{other,0})==Row{other,0} &&
            restored.rows(true).size()==2 && restored.rows().front().group!=fresh.id,
            "moving out the last single hides only the default album");
    fresh.addFolder(dir,false);
    require(restored.rows(true).size()==3 && restored.rows().front()==Row{fresh.id},
            "an empty linked folder remains accessible for management");
}

void large(const fs::path& dir) {
    const auto file=dir/L"large.playlist";
    Library lib;
    lib.defaultAlbum().append({dir/L"字幕 🎧.mp3"});
    lib.defaultAlbum().items[0].title=std::wstring(90000,L'长')+L"\r\n跨块标题 🎵";
    // Exercise raw fallback with high-entropy UTF-16 code units spanning a
    // full block. The storage layer preserves all code units verbatim.
    std::mt19937 random(7821);
    for (int i=0;i<80000;++i) lib.defaultAlbum().items[0].artist.push_back(static_cast<wchar_t>(random()));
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
        if (i%7) t.setCoverKey(std::string(64,i%23?'d':'1'));
        if (i%5==0) t.level={.12,.58,i%2!=0};
    }
    group.select(65536);
    require(lib.save(file),"write large binary");
    auto data=contents(file);
    require(data.starts_with(playlist_file::magic) && data.size()<count*60,"compressed metadata");
    Library copy;
    require(copy.load(file) && copy.groups.size()==3 && copy.groups[1].items.empty() &&
            copy.defaultId==copy.groups.front().id &&
            copy.defaultAlbum().size()==1 && copy.defaultAlbum().items[0].title==lib.defaultAlbum().items[0].title &&
            copy.defaultAlbum().items[0].artist==lib.defaultAlbum().items[0].artist &&
            copy.session.position==lib.session.position && copy.session.directory==dir &&
            !copy.session.showLyrics && copy.session.lyricSize==23 && copy.session.showSpectrum &&
            copy.session.spectrumWidth==55 && copy.session.miniSpectrumWidth==83 &&
            copy.session.playlistHidden() && copy.session.expanded.width==1197 && copy.session.expanded.dpi==144 &&
            copy.session.expanded.maximized && copy.session.expanded.x==-1080 &&
            copy.session.expanded.y==32 && copy.session.expanded.height==780 &&
            copy.targetId==copy.groups[1].id && copy.activeId==copy.groups[2].id && copy.current() &&
            copy.current()->path==lib.current()->path,"cross-block Unicode and ID remapping");
    const auto& restored=*copy.active();
    require(restored.size()==count && restored.name==group.name && restored.manualOrder && !restored.expanded &&
            restored.folderName && restored.excluded==group.excluded &&
            restored.folders.size()==2 && restored.folders[0].recursive && !restored.folders[1].recursive &&
            restored.folders[0].fileId==999999999999ULL && restored.folders[1].root==group.folders[1].root,
            "folder links, ordering, exclusions and collapse");
    for (int i=0;i<count;++i) {
        const auto& a=group.items[i];
        const auto& b=restored.items[i];
        require(a.path==b.path && a.title==b.titleView() && a.artist==b.artist && a.duration==b.duration &&
                bool(a.album)==bool(b.album) && (!a.album || *a.album==*b.album) &&
                b.info.bytes==a.info.bytes && b.info.bitrate==a.info.bitrate && b.info.sampleRate==a.info.sampleRate &&
                b.info.channels==2 && b.info.bits==24 && a.fileId==b.fileId && a.modified==b.modified &&
                b.cached && b.coverKnown==!a.coverKey().empty() && a.unavailable==b.unavailable && a.coverKey()==b.coverKey() && a.level==b.level,
                "all metadata across compression blocks");
    }
    require(restored.items[2].album==restored.items[3].album && restored.items[2].hasAlbum(),
            "adjacent album tags share one cached name");
    require(restored.items[2].coverId && restored.items[2].coverId==restored.items[3].coverId,
            "adjacent covers share one cache key");
    require(restored.items[2].title.empty() && restored.items[2].titleView()==restored.items[2].nameView(),
            "filename titles are derived on demand");
    require(copy.save(file) && contents(file)==data,"identical round trip");
    {
        winrt::handle lock{CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr)};
        require(lock && copy.save(file) && contents(file)==data,"unchanged save does not replace the file");
        copy.active()->items.back().duration+=1;
        require(!copy.save(file) && contents(file)==data,"changed final block requires a real write");
    }
    Library again;
    require(copy.save(file) && again.load(file) && again.active() &&
            again.active()->items.back().duration==group.items.back().duration+1,
            "failed write does not mark a modified list as saved");
    std::cout<<count<<" tracks, "<<data.size()<<" bytes\n";
}

void customFrequencies(const fs::path& dir) {
    const auto path=dir/L"frequencies.playlist";
    const auto backup=path.native()+L".bak";
    Library plain,lib,copy;
    const int a=plain.create(L"A").id;
    plain.create(L"B");
    plain.activate(a);
    plain.keepPitch=false; // Start with the pre-pitch layout for the upgrade checks below.
    require(plain.save(path) && lib.load(path) && !lib.gains.customFrequencies(),"read standard EQ layout");
    const auto before=contents(path);
    // Both first and second centres have moved past the old second centre.
    auto curve=lib.gains;
    require(curve.setFrequency(1,150) && curve.setFrequency(0,110) && curve.setFrequency(7,19001),
            "custom curve crosses nominal neighbours");
    lib.userPresets.push_back({L"自选",curve});
    lib.gains=curve;
    lib.activate(lib.groups[1].id);
    require(lib.keepPitch,"an unplayed album defaults to preserving pitch even if the previous one opted out");
    lib.keepPitch=false;
    lib.eqSource()=curve;
    lib.gains=curve.resample(3);
    require(lib.gains.setFrequency(1,1234) && lib.save(path) && copy.load(path),"store custom curves");
    require(copy.gains==lib.gains && copy.eqSource()==curve && copy.userPresets==lib.userPresets &&
            copy.groups[0].savedPlayback && copy.groups[0].savedPlayback->gains==curve,
            "live, inactive, preset and pre-resampling centres survive a restart");
    require(contents(backup)==before && copy.save(path) && !fs::exists(backup+L".1"),
            "keep the pre-extension playlist only once");
    const auto linear=contents(path);
    require(!copy.gains.cubicSpline && !copy.userPresets.front().gains.cubicSpline,
            "custom frequencies from older playlists use linear interpolation");
    copy.gains.cubicSpline=copy.userPresets.front().gains.cubicSpline=true;
    copy.eqSource()->cubicSpline=copy.groups[0].savedPlayback->gains.cubicSpline=true;
    Library restored;
    require(copy.save(path) && restored.load(path) && restored.gains==copy.gains &&
            restored.eqSource()==copy.eqSource() && restored.userPresets==copy.userPresets &&
            restored.groups[0].savedPlayback==copy.groups[0].savedPlayback,
            "spline mode survives a restart on presets, albums and previews");
    require(contents(backup+L".1")==linear && restored.save(path) && !fs::exists(backup+L".2"),
            "preserve the last linear-only playlist once before using splines");
    const auto prior=contents(path);
    require(restored.gains.mode==EqMode::fittedIir && restored.eqSource()->mode==EqMode::fittedIir &&
            restored.userPresets.front().gains.mode==EqMode::fittedIir,"unmarked EQ curves default to fitted IIR");
    restored.gains.mode=restored.eqSource()->mode=EqMode::minimumPhaseFir;
    restored.groups[0].savedPlayback->gains.mode=restored.userPresets.front().gains.mode=EqMode::cascade;
    restored.session.flatSpectrum=true;
    require(restored.save(path) && copy.load(path) && copy.gains==restored.gains && copy.session.flatSpectrum &&
            copy.eqSource()==restored.eqSource() && copy.userPresets==restored.userPresets &&
            copy.groups[0].savedPlayback==restored.groups[0].savedPlayback,
            "independent filters, spline and frequencies survive a restart together");
    require(contents(backup+L".2")==prior && copy.save(path) && !fs::exists(backup+L".3"),
            "preserve a compatible copy before saving filter choices");
    const auto filters=contents(path);
    require(!copy.keepPitch && !copy.groups[0].savedPlayback->keepPitch,"original speed mode for old playlists");
    copy.keepPitch=true;
    require(copy.save(path) && restored.load(path) && restored.keepPitch &&
            !restored.groups[0].savedPlayback->keepPitch && contents(backup+L".3")==filters,
            "remember active pitch option and back up the old playlist on the first upgrade");
    restored.keepPitch=false;
    require(restored.save(path) && contents(path)==filters,"disabling pitch preservation restores the original format");
}

void spectrumShape(const fs::path& dir) {
    const auto file=dir/L"spectrum.playlist";
    const auto backup=file.native()+L".bak";
    Library original,flat,copy;
    original.keepPitch=false; // Exercise the older spectrum-only format.
    original.session.spectrumStyle=spectrum::Style::wave;
    original.session.spectrumWidth=64;
    require(original.save(file) && flat.load(file) && !flat.session.flatSpectrum,"default rounded spectrum");
    const auto before=contents(file);
    flat.session.flatSpectrum=true;
    require(flat.save(file) && copy.load(file) && copy.session.flatSpectrum &&
            copy.session.spectrumStyle==spectrum::Style::wave && copy.session.spectrumWidth==64,
            "spectrum corners, animation and width are independent");
    require(contents(backup)==before && copy.save(file) && !fs::exists(backup+L".1"),
            "first use of flat spectrum preserves the previous playlist once");
    copy.session.flatSpectrum=false;
    require(copy.save(file) && contents(file)==before,"round corners restore the earlier binary encoding");
}

void playerLayout(const fs::path& dir) {
    const auto file=dir/L"layout.playlist";
    Library original,changed,restored;
    require(original.save(file) && changed.load(file) && !changed.session.coverSplit &&
            changed.session.lyricSpacing==Session::defaultLyricSpacing,"automatic cover and default spacing for old playlists");
    const auto before=contents(file);
    changed.session.coverSplit=.37f;
    changed.session.lyricSize=30;
    changed.session.lyricSpacing=Session::maxLyricSpacing;
    require(changed.save(file) && restored.load(file) && restored.session.coverSplit==.37f &&
            restored.session.lyricSize==30 && restored.session.lyricSpacing==Session::maxLyricSpacing &&
            contents(file.native()+L".bak")==before,"cover split, large font, spacing and upgrade backup");
    restored.session=original.session;
    require(restored.save(file) && contents(file)==before,"resetting player layout restores the previous format");
    Library sidebar,again;
    require(sidebar.load(file) && !sidebar.session.lyricsPane,"older playlists open on the list tab");
    sidebar.session.lyricsPane=true;
    sidebar.session.sideLyricSize=Session::maxSideSize;
    sidebar.session.sideLyricSpacing=Session::maxSideSpacing;
    require(sidebar.save(file) && again.load(file) && again.session.lyricsPane &&
            again.session.sideLyricSize==Session::maxSideSize && again.session.sideLyricSpacing==Session::maxSideSpacing &&
            again.session.lyricSize==Session::defaultLyricSize && contents(file.native()+L".bak.1")==before,
            "right-side lyrics have independent settings and keep an upgrade backup");
    const auto previous=contents(file);
    require(again.session.mistDensity==70 && again.session.mistSpeed==30,
            "older sidebar playlists without mist settings use 70% density and 3x speed");
    again.session.lyricsPane=false;
    again.session.mistDensity=Session::maxMistDensity;
    again.session.mistSpeed=0;
    Library mist;
    require(again.save(file) && contents(file.native()+L".bak.2")==previous && mist.load(file) &&
            !mist.session.lyricsPane && mist.session.mistDensity==Session::maxMistDensity &&
            !mist.session.mistSpeed && mist.session.sideLyricSize==Session::maxSideSize,
            "mist preferences survive a switch to the playlist and keep the older sidebar backup");
    mist.session=original.session;
    mist.session.mistDensity=0;
    mist.session.mistSpeed=30; // Highest speed accepted by 1.5.0.
    require(mist.save(file) && again.load(file) && !again.session.mistDensity &&
            again.session.mistSpeed==30,"hidden mist at the 1.5.0 speed limit");
    require(!again.session.uiFonts.custom(),"older sessions use the default UI fonts");
    const auto beforeFonts=contents(file);
    again.session.uiFonts.names={L"思源宋体",L"Georgia"};
    require(again.save(file) && mist.load(file) && mist.session.uiFonts==again.session.uiFonts &&
            !mist.session.mistDensity && mist.session.mistSpeed==30 &&
            contents(file.native()+L".bak.3")==beforeFonts,
            "font settings preserve the mist configuration and back up the previous format");
    mist.session=original.session;
    mist.session.uiFonts.names[UiFonts::english]=L"Arial";
    require(mist.save(file) && again.load(file) && again.session.uiFonts==mist.session.uiFonts &&
            !again.session.customSidebar(),"one custom UI font with default sidebar settings");
    again.session=original.session;
    require(again.save(file) && contents(file)==before,"default sidebar uses the compatible layout");
    Library fontOnly;
    require(fontOnly.load(file),"reload the 1.4.1-compatible playlist");
    fontOnly.session.uiFonts.names[UiFonts::english]=L"Georgia";
    require(fontOnly.save(file) && contents(file.native()+L".bak.4")==before &&
            fontOnly.save(file) && !fs::exists(file.native()+L".bak.5"),
            "a font-only upgrade backs up the old playlist exactly once");
    const auto compatible=contents(file);
    require(again.load(file),"reload a playlist compatible with 1.5.0");
    again.session.mistSpeed=31;
    require(again.save(file) && contents(file.native()+L".bak.5")==compatible &&
            mist.load(file) && mist.session.mistSpeed==31,"speed above 3x preserves the 1.5.0 playlist");
    mist.session.mistSpeed=50;
    require(mist.save(file) && again.load(file) && again.session.mistSpeed==50 &&
            !fs::exists(file.native()+L".bak.6"),"5x speed persists without another upgrade backup");
    const auto byWord=contents(file);
    require(!again.session.lyricsByLine,"existing playlists default to word highlighting");
    again.session.lyricsByLine=true;
    require(again.save(file) && contents(file.native()+L".bak.6")==byWord && mist.load(file) &&
            mist.session.lyricsByLine && !mist.session.lyricsPane && mist.session.mistSpeed==50 &&
            mist.session.uiFonts==again.session.uiFonts,"line highlighting persists independently of the sidebar");
    mist.session.lyricsByLine=false;
    require(mist.save(file) && contents(file)==byWord && !fs::exists(file.native()+L".bak.7"),
            "switching back to word highlighting restores the previous format");
    require(mist.session.lyricFolders.empty(),"legacy playlist has no custom lyric folder");
    mist.session.lyricFolders={file.parent_path()/L"优先歌词",file.parent_path()/L"第二目录"};
    require(mist.save(file) && contents(file.native()+L".bak.7")==byWord && again.load(file) &&
            again.session.lyricFolders==mist.session.lyricFolders,"ordered lyric directories persist with backup");
    std::reverse(again.session.lyricFolders.begin(),again.session.lyricFolders.end());
    require(again.save(file) && mist.load(file) && mist.session.lyricFolders==again.session.lyricFolders &&
            !fs::exists(file.native()+L".bak.8"),"reordering folders saves without extra migration");
    mist.session.lyricFolders.clear();
    require(mist.save(file) && contents(file)==byWord,"empty folder list restores the compatible format");
    {
        auto saved=file.parent_path()/L"album-sources.playlist";
        Library sourceLibrary,reopened;
        auto& list=sourceLibrary.create(L"Sources");
        const auto root=file.parent_path()/L"music";
        const auto single=root/L"also-single.wav",other=root/L"folder-only.wav";
        list.addFolder(root,true);
        Snapshot snapshot;
        snapshot.files[single]={1,100};
        snapshot.files[other]={2,100};
        list.reconcile(snapshot);
        auto draft=list.sources();
        require(draft.size()==1 && draft.front().songs==2,"folder-only sources with visible song count");
        ImportFilter options;
        options.skipArchives=true;
        options.blockedArchives={L"7Z",L"TAR.GZ"};
        options.blocked=ImportFilter::type(single);
        list.setFormats(options);
        draft.push_back({single,false,false,0,true});
        list.editSources(draft);
        list.setFormats(options);
        require(!list.size() && list.filteredOut.size()==2 && list.sources().size()==2,
                "adding an already filtered single keeps just one track");
        require(sourceLibrary.save(saved) && reopened.load(saved),"save overlapping sources");
        auto& album=reopened.groups.front();
        draft=album.sources();
        require(album.formats==options && draft.size()==2 && draft[0].recursive && draft[1].path==single,
                "preserve standalone files inside a folder and disabled archive choices");
        draft.erase(draft.begin());
        album.editSources(draft);
        album.setFormats({});
        require(album.size()==1 && album.items.front().path==single && album.folders.empty(),
                "removing the folder only drops folder-only tracks, including hidden ones");
        album.editSources({});
        require(!album.hasSources(),"remove final source");
    }
    auto filtered=file.parent_path()/L"format-options.playlist";
    Library albums;
    albums.create(L"全部");
    albums.create(L"只收 FLAC");
    require(albums.save(filtered) && again.load(filtered) && !again.hasFormatFilters(),"all formats in older playlists");
    const auto unfilteredBytes=contents(filtered);
    again.groups[1].formats.blocked=ImportFilter::all^ImportFilter::type(L"audio.flac");
    require(again.save(filtered) && contents(filtered.native()+L".bak")==unfilteredBytes &&
            albums.load(filtered) && !albums.groups[0].formats.blocked &&
            albums.groups[1].formats.allows(L"f.FLAC") && !albums.groups[1].formats.allows(L"f.mp3") &&
            !albums.groups[1].formats.allows(L"f.cue"),"independent saved album filters and upgrade backup");
    albums.groups[1].formats.blocked=0;
    require(albums.save(filtered) && contents(filtered)==unfilteredBytes,"all selected restores earlier schema");
    {
        Library displayLibrary;
        const auto settingsPath=file.parent_path()/L"list-display.playlist";
        require(albums.save(settingsPath) && displayLibrary.load(settingsPath) && displayLibrary.session.display==PlaylistDisplay{},
                "an older playlist retains the default display");
        const auto legacyDisplayBytes=contents(settingsPath);
        auto& d=displayLibrary.session.display;
        d={FilenameTip::truncated,false,false,true,true,24,20};
        displayLibrary.groups[1].formats.blocked=ImportFilter::type(L"audio.mp3");
        Library custom;
        require(displayLibrary.save(settingsPath) && contents(settingsPath.native()+L".bak")==legacyDisplayBytes &&
                custom.load(settingsPath) && custom.session.display==d && custom.groups[1].formats.blocked,
                "custom playlist display and album filters round trip with an upgrade backup");
        const auto autoHeightBytes=contents(settingsPath);
        custom.session.display.height=PlaylistDisplay::minHeight;
        Library manualHeight;
        require(custom.save(settingsPath) && contents(settingsPath.native()+L".bak.1")==autoHeightBytes &&
                manualHeight.load(settingsPath) && manualHeight.session.display==custom.session.display &&
                manualHeight.session.display.rowHeight()>PlaylistDisplay::minHeight && manualHeight.groups[1].formats.blocked,
                "manual row height persists separately from the larger height needed to fit text");
        manualHeight.session.display.height=0;
        require(manualHeight.save(settingsPath) && contents(settingsPath)==autoHeightBytes && custom.load(settingsPath),
                "resetting row height restores the original automatic display format");
        custom.session.display={FilenameTip::never,true,false,false,false,12,0};
        require(custom.save(settingsPath) && displayLibrary.load(settingsPath) && displayLibrary.session.display==custom.session.display,
                "minimum font, zero spacing and disabled filename tips round trip");
        displayLibrary.session.display={FilenameTip::always,true,true,false,false};
        require(displayLibrary.save(settingsPath) && custom.load(settingsPath) &&
                custom.session.display==displayLibrary.session.display,
                "explicitly hidden covers and always-on tips override the new defaults");
        displayLibrary.session.display={};
        displayLibrary.groups[1].formats.blocked=0;
        displayLibrary.session.display.height=PlaylistDisplay::maxHeight;
        require(displayLibrary.save(settingsPath) && custom.load(settingsPath) &&
                custom.session.display==displayLibrary.session.display,"row height can be customized by itself");
        custom.session.display={FilenameTip::truncated,false,false,false,true,14,0,24};
        require(custom.save(settingsPath) && displayLibrary.load(settingsPath) &&
                displayLibrary.session.display==custom.session.display && displayLibrary.session.display.rowHeight()==24,
                "a compact single-line playlist retains its height and covers");
        displayLibrary.session.display.artist=true;
        require(displayLibrary.save(settingsPath) && custom.load(settingsPath) &&
                custom.session.display.height==24 && custom.session.display.rowHeight()>=PlaylistDisplay::minHeight,
                "showing a second line keeps the compact preference while reserving enough height");
        displayLibrary.session.display={};
        require(displayLibrary.save(settingsPath) && contents(settingsPath)==legacyDisplayBytes,
                "reset restores compatible playlist bytes");
    }
    {
        Library stored,loaded;
        const auto root=fs::absolute(file).parent_path();
        const Paths tracks{root/L"3.mp3",root/L"5.wav",root/L"4.flac",root/L"1.WAV",root/L"2.mp3"};
        auto& group=stored.create(L"手动排序");
        group.manualOrder=true;
        group.append(tracks);
        group.select(3);
        group.resumeSeconds=14.;
        group.items[0].lyricSettings=std::make_shared<LyricSettings>(LyricSettings{root/L"3.lrc",125});
        stored.activate(group.id);
        stored.session.position=14.;
        const auto wavOnly=ImportFilter::all^ImportFilter::type(tracks[1]);
        group.setFormats({wavOnly});
        require(group.size()==2 && group.current==1 && group.resumeSeconds==14. &&
                group.fileCounts()[0]==2 && group.fileCounts()[5]==2 && group.fileCounts()[3]==1,
                "hidden singles keep their positions and the visible track bookmark");
        require(stored.save(filtered) && loaded.load(filtered) && loaded.current() &&
                loaded.current()->path==tracks[3] && loaded.active()->size()==2 &&
                loaded.active()->current==1 && loaded.active()->resumeSeconds==14.,
                "filtered queue and playback cursor survive restart");
        auto& roundtrip=*loaded.active();
        roundtrip.setFormats({ImportFilter::type(tracks[0])});
        require(roundtrip.size()==3 && roundtrip.current==2 && roundtrip.items[1].path==tracks[2],
                "changing one extension restores its original slot");
        roundtrip.setFormats({});
        require(roundtrip.size()==5 && roundtrip.current==3 && roundtrip.items[0].lyricSettings &&
                roundtrip.items[0].lyricSettings->delay==125,"restore hidden track preferences");
        for (size_t i=0;i<tracks.size();++i)
            require(roundtrip.items[i].path==tracks[i],"restored manual order");
        // The original schema 8 writer saved all tracks even if the
        // selected song no longer matched the import settings.
        roundtrip.formats.blocked=ImportFilter::type(tracks[3]);
        require(loaded.save(filtered) && stored.load(filtered) && stored.current() &&
                stored.current()->path==tracks[4] && !stored.session.position && !stored.active()->resumeSeconds,
                "legacy filter applies to existing tracks on load without carrying over an unrelated bookmark");
    }
}

void previousRelease(const fs::path& dir) {
    // A synthetic playlist written by the actual 1.4.1 tag, not our current writer.
    const auto original=contents(fs::path(__FILE__).parent_path()/L"playlist_1_4_1.bin");
    const auto path=dir/L"1.4.1.playlist";
    const auto backup=path.native()+L".bak";
    store(path,original);
    Library lib;
    auto& s=lib.session;
    auto customize=[&] {
        s.lyricsPane=true;
        s.lyricsByLine=true;
        s.sideLyricSize=38;
        s.sideLyricSpacing=0;
        s.mistDensity=0;
        s.mistSpeed=0;
        s.uiFonts.names[UiFonts::english]=L"Georgia";
    };
    customize();
    require(original.starts_with(playlist_file::magic) && lib.load(path),"read the 1.4.1 fixture");
    require(!s.lyricsPane && !s.lyricsByLine && s.sideLyricSize==Session::defaultSideSize &&
            s.sideLyricSpacing==Session::defaultSideSpacing && s.mistDensity==Session::defaultMistDensity &&
            s.mistSpeed==Session::defaultMistSpeed && !s.uiFonts.custom(),
            "absent fields use installation defaults, not preferences from an earlier load");
    require(!s.showLyrics && !s.showSpectrum && s.spectrumBands==12 && s.lyricSize==28 &&
            s.lyricSpacing==7 && s.coverSplit==.375f && lib.theme==4 && !lib.recursive &&
            lib.volume==0 && lib.mode==Mode::reverse && lib.rate==1.25 && !lib.keepPitch,
            "preserve recorded values including mute, disabled switches and left lyric settings");
    require(lib.groups.size()==2 && lib.active()==&lib.groups.back() && lib.targetId==lib.defaultId &&
            lib.active()->name==L"旧版专辑" && lib.active()->manualOrder && lib.active()->current==1 &&
            lib.current() && lib.current()->title==L"回声" && lib.current()->lyricSettings &&
            lib.current()->lyricSettings->delay==-300 && s.position==48.5 &&
            lib.groups.front().resumeSeconds==12.5 &&
            lib.groups.front().savedPlayback==PlaybackSettings{.75,Bands{2,0,-1},-1,true},
            "keep albums, track order, bookmarks, lyric offset and separate album sound");
    require(lib.save(path) && contents(path)==original && !fs::exists(backup),
            "opening an old list with default settings does not migrate or rewrite it");
    const auto previous=s;
    customize();
    require(lib.save(path) && contents(backup)==original && lib.load(path) && s.lyricsPane && s.lyricsByLine &&
            s.sideLyricSize==38 && !s.sideLyricSpacing && !s.mistSpeed && !s.mistDensity &&
            s.uiFonts.names[UiFonts::english]==L"Georgia","explicit new settings survive an upgrade");
    s=previous;
    require(lib.save(path) && contents(path)==original,"resetting new settings restores the exact 1.4.1 file");
}

void albumSortDefaults(const fs::path& dir) {
    const auto path=dir/L"sort.playlist";
    const auto two=dir/L"A2.wav",ten=dir/L"A10.wav",eleven=dir/L"A11.wav";
    Library lib,copy;
    lib.defaultAlbum().append({two,ten});
    auto& numbered=lib.create(L"数字章节");
    require(numbered.sorting==TrackSort{SortField::filename},"new named albums use alphabetical order");
    numbered.sortBy({SortField::chapter});
    numbered.append({ten,two});
    require(lib.save(path) && copy.load(path) && copy.groups.size()==2,"save both filename rules");
    auto& alpha=copy.defaultAlbum();
    auto& numeric=copy.groups.back();
    require(alpha.sorting==TrackSort{SortField::filename} && alpha.items.front().path==ten &&
            numeric.sorting==TrackSort{SortField::chapter} && numeric.items.front().path==two,
            "new alphabetical and legacy implicit numeric orders survive restart");
    require(alpha.append({eleven})==1 && numeric.append({eleven})==2,
            "new tracks follow each album's stored sort rule");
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
    require(lib.keepPitch,"the first album preserves pitch by default");
    lib.gains={-12,4,12};
    lib.activate(b);
    lib.rate=maxRate;
    lib.keepPitch=false;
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
    require(copy.active()==&first && copy.rate==maxRate && !copy.keepPitch && copy.gains.size()==12,
            "active settings follow the correct identically named album");
    copy.activate(second.id);
    require(copy.rate==minRate && copy.keepPitch && copy.gains==Bands{-12,4,12},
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
    require(copy.rate==maxRate && !copy.keepPitch && copy.gains.size()==12,"settings survive the end of playback");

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
    live.groups[0].items[1].setCoverKey("invalid");
    require(!live.save(path) && contents(path)==good,"failed write preserves last valid file");
}
}
int main() {
    winrt::init_apartment();
    auto dir=fs::temp_directory_path()/(L"MyMusic-storage-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    int result=0;
    try { upgrade(dir); migrateBinary(dir); previousRelease(dir); large(dir); customFrequencies(dir); spectrumShape(dir); playerLayout(dir); albumSortDefaults(dir); albumBookmarks(dir); damage(dir); }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; result=1; }
    fs::remove_all(dir);
    winrt::uninit_apartment();
    return result;
}
