#include "app.h"
#include "archive.h"
#include "archive_source.h"
#include "archive_formats.h"
#include "ape_reader.h"
#include "media_file.h"
#include "media_tags.h"
#include "playlist_binary.h"
#include "pcm_reader.h"
#include "cover_fixture.h"
#include "wave.h"
#include <shlobj.h>
#include <wincrypt.h>
#include <compressapi.h>
#include "../third_party/7zip/CPP/7zip/Archive/IArchive.h"
#include <All.h>
#include <MACLib.h>
#include <iostream>
#include <cmath>
#include <bit>
#include <sstream>
#include <thread>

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
static std::string gzip(const std::string& data);
struct Entry {std::string name,data;bool encrypted=false,deflated=false;};
// Generate a stored UTF-8 ZIP with precisely controlled names and duplicate
// entries. No archiver or external audio files are required to run the tests.
static void zip(const fs::path& path,std::initializer_list<Entry> entries) {
    std::string files,index;
    for (const auto& [name,data,encrypted,deflated]:entries) {
        std::string packed;
        if (deflated) {
            auto wrapped=gzip(data);
            packed=wrapped.substr(10,wrapped.size()-18);
        }
        const auto& payload=deflated?packed:data;
        auto fields=le(20,2)+le(0x800+encrypted,2)+le(deflated?8:0,6)+le(crc(data))+le(payload.size())+
            le(data.size())+le(name.size(),2)+le(0,2);
        index+="PK\x01\x02"+le(20,2)+fields+le(0,8)+le(0,2)+le(files.size())+name;
        files+="PK\x03\x04"+fields+name+payload;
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
// One Zstandard frame with uncompressed blocks.
static std::string zstd(const std::string& data) {
    std::string result("\x28\xb5\x2f\xfd\xa0",5);
    result+=le(data.size());
    for (size_t i=0;i<data.size();i+=131072) {
        auto n=std::min<size_t>(131072,data.size()-i);
        result+=le(n*8+(i+n==data.size()),3);
        result.append(data,i,n);
    }
    return result;
}
static void tarTests(const fs::path& root,const std::string& wave) {
    const auto tar=tarEntry("./CD 1/one.wav",wave)+tarEntry("./CD 2/two.wav",wave)+std::string(1024,0);
    const auto packed=gzip(tar);
    const auto zst=zstd(tar);
    for (auto ext:{L".tar",L".tar.gz",L".TGZ",L".tar.zst",L".TZST"}) {
        const auto path=root/(L"Collection"+std::wstring(ext));
        std::wstring_view suffix(ext);
        std::ofstream(path,std::ios::binary)<<(suffix==L".tar"?tar:suffix==L".tar.zst" || suffix==L".TZST"?zst:packed);
        require(archives::folderName(path)==L"Collection" && collectAudio({path}).size()==2 &&
                collectAudio({path},false).empty(),"tar album and subfolders");
        if (suffix==L".tar") {
            const auto index=archives::list(path);
            require(index->files.at(L"CD 1\\one.wav").offset==512 &&
                    index->files.at(L"CD 2\\two.wav").offset==1024+(wave.size()+511)/512*512,
                    "absolute TAR offsets including padding");
        }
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
    const auto concatenated=root/L"multi.tar.gz";
    std::ofstream(concatenated,std::ios::binary)<<gzip(tar.substr(0,12345))<<gzip(tar.substr(12345));
    require(collectAudio({concatenated}).size()==2,"concatenated gzip TAR fallback");
    decode(concatenated/L"CD 2"/L"two.wav");
}
static void formatTests(const fs::path& root) {
    // Check every extension against its own reader in the bundled DLL,
    // including shared suffixes. Merely recognizing the filename isn't enough.
    using namespace NArchive::NHandlerPropID;
    require(archives::supported(L"disc.7z"),"load archive readers");
    const auto dll=GetModuleHandleW(L"7z.dll");
    require(dll!=nullptr,"7z.dll");
    const auto count=std::bit_cast<Func_GetNumberOfFormats>(GetProcAddress(dll,"GetNumberOfFormats"));
    const auto get=std::bit_cast<Func_GetHandlerProperty2>(GetProcAddress(dll,"GetHandlerProperty2"));
    UInt32 formats{};
    require(count && get && count(&formats)==S_OK && formats,"format count");
    for (UInt32 i=0;i<formats;++i) {
        PROPVARIANT v{};
        require(get(i,kClassID,&v)==S_OK && v.vt==VT_BSTR && SysStringByteLen(v.bstrVal)==sizeof(GUID),"reader id");
        GUID cls;
        memcpy(&cls,v.bstrVal,sizeof(cls));
        PropVariantClear(&v);
        require(get(i,kExtension,&v)==S_OK && v.vt==VT_BSTR && v.bstrVal,"reader extensions");
        std::wistringstream extensions(v.bstrVal);
        PropVariantClear(&v);
        bool created=false;
        for (std::wstring ext;extensions>>ext;) {
            const auto& readers=archives::formats::candidates(L"."+ext);
            const auto found=std::find_if(readers.begin(),readers.end(),[&](const auto& r){return r.cls==cls;});
            require(found!=readers.end(),"missing reader");
            if (!created) {
                try {archives::formats::create(*found)->Release();}
                catch (HRESULT) {throw std::runtime_error("cannot create archive reader");}
                created=true;
            }
            const auto path=root/(L"album."+ext);
            require(archives::supported(path) && archives::container(path/L"01.wav")==path,"missing archive suffix");
        }
        require(created,"reader has no registered suffix");
    }
    for (auto ext:{L".mp3",L".lrc",L".cue",L".bak",L".txt"})
        require(!archives::supported(L"file"+std::wstring(ext)),"non-archive extension");
    const auto dir=root/L"folder.LZMA86";
    fs::create_directory(dir);
    require(archives::directory(dir) && !archives::inside(dir/L"test.wav"),"physical directory with archive suffix");
}
static void wrapperTests(const fs::path& root,const std::string& wave) {
    const auto apk=root/L"mobile.APK";
    zip(apk,{{"Disc/track.wav",wave}});
    require(collectAudio({apk})==Paths{apk/L"Disc"/L"track.wav"},"APK uses ZIP reader");
    decode(apk/L"Disc"/L"track.wav");
    // An inert prefix only, no executable code. Open it as data.
    const auto sfx=root/L"sample.exe";
    std::ofstream(sfx,std::ios::binary)<<"MZ"<<std::string(4094,0)<<contents(apk);
    require(collectAudio({sfx})==Paths{sfx/L"Disc"/L"track.wav"},"ZIP behind SFX stub");
    decode(sfx/L"Disc"/L"track.wav");
    const auto split=root/L"album.zip.001";
    auto bytes=contents(apk);
    const auto half=bytes.size()/2;
    std::ofstream(split,std::ios::binary)<<bytes.substr(0,half);
    std::ofstream(root/L"album.zip.002",std::ios::binary)<<bytes.substr(half);
    require(archives::folderName(split)==L"album" && collectAudio({split})==Paths{split/L"Disc"/L"track.wav"},
            "split ZIP");
    decode(split/L"Disc"/L"track.wav");
    const auto first=root/L"sample.wav.001",second=root/L"sample.wav.002",song=first/L"sample.wav";
    std::ofstream(first,std::ios::binary)<<wave.substr(0,wave.size()/2);
    require(fileStamp(song).bytes==wave.size()/2,"split file first part");
    std::ofstream(second,std::ios::binary)<<wave.substr(wave.size()/2);
    require(fileStamp(song).bytes==wave.size(),"new split part invalidates index");
    decode(song);
    fs::rename(second,root/L"removed.002");
    require(fileStamp(song).bytes==wave.size()/2,"missing split part invalidates index");
    const auto dir=root/L"volumes";
    fs::create_directory(dir);
    const auto z=dir/L"disc.zip",part=dir/L"disc.z01";
    // Native split ZIP. Local header on disk 0 after the spanning marker,
    // central directory and end record on disk 1. Offsets are disk-relative.
    auto spanned="PK\x07\x08"+bytes;
    const auto central=spanned.rfind("PK\x01\x02"),end=spanned.rfind("PK\x05\x06");
    spanned.replace(central+42,4,le(4));
    spanned.replace(end+4,4,le(1,2)+le(1,2));
    spanned.replace(end+16,4,le(central-half));
    std::ofstream(part,std::ios::binary)<<spanned.substr(0,half);
    std::ofstream(z,std::ios::binary)<<spanned.substr(half);
    require(archives::firstPart(part)==z && collectAudio({dir})==Paths{z/L"Disc"/L"track.wav"},"one album per set");
    decode(z/L"Disc"/L"track.wav");
    decode(part/L"Disc"/L"track.wav");
    const auto rar=dir/L"cd.part01.rar",extra=dir/L"cd.part02.rar";
    std::ofstream(extra)<<"part";
    require(archives::firstPart(extra).empty(),"don't skip standalone volume");
    std::ofstream(rar)<<"first";
    require(archives::firstPart(extra)==rar && archives::firstPart(rar).empty(),"numbered RAR volumes");

    DWORD size{};
    auto encode=[&](char* out) {
        return CryptBinaryToStringA(reinterpret_cast<const BYTE*>(wave.data()),DWORD(wave.size()),CRYPT_STRING_BASE64,out,&size);
    };
    require(encode(nullptr),"Base64 size");
    std::string encoded(size,0);
    require(encode(encoded.data()),"Base64 encoding");
    const auto b64=root/L"audio.wav.b64";
    std::ofstream(b64,std::ios::binary).write(encoded.data(),size);
    require(collectAudio({b64})==Paths{b64/L"audio.wav"},"Base64 audio");
    decode(b64/L"audio.wav");
}
static void checks(const fs::path& root,const fs::path& archive,const std::string& wave) {
    const auto song=archive/L"光盘 1"/L"曲目.wav";
    for (auto ext:{L".ZIP",L".7z",L".Rar",L".CbZ",L".CB7",L".cbr"})
        require(archives::supported(L"album"+std::wstring(ext)),"supported extensions");
    require(!archives::supported(L"file.rar.bak") && archives::directory(archive) &&
            archives::directory(song.parent_path()) && !archives::directory(song),"folders");
    require(archives::regular(song) && archives::inside(song) && fileStamp(song).bytes==wave.size(),"member size");
    const auto stored=archives::list(archive)->files.at(L"光盘 1\\曲目.wav");
    require(stored.offset==0 && stored.zipCrc==crc(wave),"stored ZIP local header and CRC");
    require(collectAudio({archive},false).size()==1 && collectAudio({archive}).size()==2 &&
            collectAudio({song.parent_path()},false)==Paths{song},"recursive and single folder scans");
    require(collectAudio({archive.parent_path()},false).empty() &&
            collectAudio({archive.parent_path()}).size()==2,"discover archives during folder scan");
    media_file::File a(song),b(song);
    require(a && b && a.archive && b.archive && !a.handle,"open archived stream");
    char header[4];
    DWORD got{};
    require(media_file::readAt(a,0,header,4,got) && got==4 && !memcmp(header,"RIFF",4),"archived header");
    const auto first=archives::cacheInfo();
    require(media_file::readAt(b,8,header,4,got) && got==4 && !memcmp(header,"WAVE",4) &&
            archives::cacheInfo().hits>first.hits && archives::cacheInfo().loaded==first.loaded,"shared archive page");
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
    std::vector<FolderTotals> totals;
    require(list.sources(&totals).front().songs==3 && totals.front().selected(0)==3 &&
            totals.front().selected(ImportFilter::sheet)==2 &&
            totals.front().selected(ImportFilter::type(song))==2,"preview archived songs, CUE and whole-file counts");
    list.setFormats({ImportFilter::type(song)});
    require(list.hasFilteredFiles() && list.size()==2,"album filter");
    list.setFormats({});
    require(list.size()==3,"restore filtered track");
    ImportFilter disabled;
    disabled.skipArchives=true;
    list.setFormats(disabled);
    Snapshot skipped;
    skipped.scanFolder(archive,true,{},disabled);
    skipped.readCues({},nullptr,disabled);
    list.reconcile(skipped);
    require(list.size()==0 && list.hasFilteredFiles() && list.archiveCounts().at(L"ZIP")==1 &&
            list.filteredOut.size()==3 && skipped.files.empty() && skipped.sheets.empty(),
            "skip entire archive while retaining hidden tracks and archive type");
    require(list.fileCounts()==ImportFilter::Counts{},"skipped archive contributes no inner format choices");
    ImportFilter noZip;
    noZip.blockedArchives.insert(L"ZIP");
    list.setFormats(noZip);
    require(!list.size() && ImportFilter::archiveType(L"example.TaR.gz")==L"TAR.GZ" &&
            ImportFilter::archiveType(L"example.tar.zip")==L"TAR.ZIP","archive suffixes are independent");
    const auto blockedFile=root/L"blocked.playlist";
    Library filtered;
    require(lib.save(blockedFile) && filtered.load(blockedFile) && filtered.find(list.id) &&
            filtered.find(list.id)->formats==noZip && !filtered.find(list.id)->size(),"save per-format archive filter");
    filtered.find(list.id)->setFormats({});
    require(filtered.find(list.id)->size()==3,"restore archived CUE after restart");
    list.setFormats({});
    require(list.size()==3,"re-enable archived tracks");
    auto saved=root/L"test.playlist";
    list.select(1);
    lib.activate(list.id);
    require(lib.save(saved),"save");
    Library loaded;
    require(loaded.load(saved) && loaded.active() && loaded.active()->size()==3 &&
            loaded.active()->folders.front().root==archive && loaded.current()->path==lib.current()->path,
            "playlist round trip");
    Snapshot legacy;
    legacy.archiveCache=loaded.active()->archiveCache;
    require(legacy.archiveCache.at(archive).file.bytes==UINT64_MAX,"legacy playlist has no outer size");
    legacy.scanFolder(archive,true,{});
    legacy.readCues();
    loaded.active()->reconcile(legacy);
    require(legacy.unchangedArchives.contains(archive) && legacy.files.empty() && legacy.sheets.empty() &&
            loaded.active()->archiveCache.at(archive).file==fileStamp(archive) && loaded.active()->size()==3,
            "reuse a pre-cache playlist by timestamp and add its missing outer size");
    const auto original=contents(saved);
    require(loaded.save(saved) && contents(saved.native()+L".bak")==original,
            "back up the legacy playlist before recording package stamps");
    list.remove(0);
    list.reconcile(snapshot);
    require(list.size()==2,"exclusions survive refresh");
    auto dir=root/L"real.zip";
    fs::create_directory(dir);
    makeWave(dir/L"real.wav");
    require(!archives::inside(dir/L"real.wav") && collectAudio({dir}).size()==1,"real folder");
    auto bad=root/L"broken.zip";
    std::ofstream(bad)<<"invalid";
    Snapshot bypass;
    bypass.scanFolder(bad,true,{},noZip);
    require(!bypass.inaccessible && bypass.unreadableArchives.empty() && bypass.skippedArchives.contains(bad),
            "disabled ZIP is skipped before opening even an invalid archive");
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
    Snapshot selective;
    selective.scanFolder(root,true,{},noZip);
    require(!selective.files.contains(song) && selective.files.contains(dup/L"a.wav") &&
            selective.files.contains(dir/L"real.wav") && selective.skippedArchives.contains(archive) &&
            selective.skippedArchives.contains(bad) && selective.unreadableArchives.empty(),
            "scan permitted packages and real folders named .zip without opening disabled packages");
    std::stop_source stop;
    stop.request_stop();
    require(!media_file::File(dup/L"a.wav",stop.get_token()),"cancelled extraction");
    const auto external=root/L"loose.cue";
    zip(root/L"images.zip",{{"image.wav",wave}});
    std::ofstream(external)<<"FILE \"images.zip\\image.wav\" WAVE\n TRACK 01 AUDIO\n INDEX 01 00:00:00\n";
    require(cue::read(external).size()==1 && cue::read(external,{},&noZip).empty(),
            "external CUE also honors the archive filter");
    const auto image=root/L"images.zip";
    Library blocked;
    auto& hidden=blocked.create(L"Only filtered members");
    hidden.addFolder(image,true);
    hidden.setFormats({ImportFilter::type(song)});
    Snapshot initial;
    initial.scanFolder(image,true,{},hidden.formats);
    initial.readCues({},nullptr,hidden.formats);
    hidden.reconcile(initial);
    const auto file=root/L"hidden.playlist";
    const auto counts=hidden.fileCounts();
    Library restored;
    require(hidden.hasFilteredFiles() && !hidden.size() && blocked.save(file) && restored.load(file),
            "save archive with no visible tracks");
    archives::discard(image);
    auto& restoredList=restored.groups.at(0);
    Snapshot next;
    next.archiveCache=restoredList.archiveCache;
    next.scanFolder(image,true,{},restoredList.formats);
    next.sheets.insert(external);
    next.readCues({},nullptr,restoredList.formats);
    restoredList.reconcile(next);
    const auto roots=archives::cachedRoots();
    require(next.unchangedArchives.contains(image) && restoredList.fileCounts()==counts &&
            restoredList.hasFilteredFiles() && std::find(roots.begin(),roots.end(),image)==roots.end(),
            "preserve filtered counts and skip loose CUE references into cached archives");
}

// A few KiB of Zstandard RLE blocks produce hundreds of MiB of identifiable
// PCM data. Neither the test generator nor the player needs a full-size file.
static fs::path largeStream(const fs::path& root,const wchar_t* name,size_t mib,unsigned seed) {
    const auto bytes=mib<<20;
    auto header="RIFF"+le(bytes+36)+"WAVEfmt "+le(16)+le(1,2)+le(1,2)+le(44100)+le(88200)+
                le(2,2)+le(16,2)+"data"+le(bytes);
    const auto path=root/(std::wstring(name)+L".zst");
    std::ofstream out(path,std::ios::binary);
    // 128 KiB window, raw WAV header, then 128 KiB runs.
    out<<"\x28\xb5\x2f\xfd\x80\x38"<<le(bytes+header.size())<<le(header.size()*8,3)<<header;
    for (size_t i=0;i<mib*8;++i)
        out<<le(131072*8+2+(i+1==mib*8),3)<<char((i+seed)%251);
    require(out.good(),"generate large audio stream");
    return path/name;
}
static bool checkRange(media_file::File& file,uint64_t pos,unsigned seed) {
    BYTE data[73]{};
    DWORD got{};
    if (!media_file::readAt(file,pos,data,sizeof(data),got) ||
        got!=std::min<uint64_t>(sizeof(data),file.size-pos)) return false;
    for (DWORD i=0;i<got;++i) if (data[i]!=((pos+i-44)/131072+seed)%251) return false;
    return true;
}
static void replacedArchive(const fs::path& root) {
    const auto package=root/L"version.zip",song=package/L"x.wav";
    zip(package,{{"x.wav","old"}});
    media_file::File old(song);
    DWORD n{};
    char value{};
    auto first=[&](media_file::File& file,char expected) {
        return media_file::readAt(file,0,&value,1,n) && n==1 && value==expected;
    };
    require(first(old,'o'),"first version");
    fs::rename(package,root/L"older.zip");
    zip(package,{{"x.wav","new version"}});
    media_file::File current(song);
    require(first(current,'n') && first(old,'o'),"cache distinguishes replaced archive from open version");
    const auto broken=root/L"incorrect.zip";
    zip(broken,{{"x.wav","ABC"}});
    {
        std::fstream data(broken,std::ios::binary|std::ios::in|std::ios::out);
        data.seekp(30+5);
        data.put('X');
    }
    media_file::File invalid(broken/L"x.wav");
    require(invalid && !media_file::readAt(invalid,0,&value,1,n) &&
            !media_file::readAt(invalid,0,&value,1,n),"bad CRC is not cached or accepted on retry");
}
static void directReadTests(const fs::path& root) {
    // A bounded cache alone would still pass if the implementation discarded
    // an entire prefix. Check the actual process I/O for a cold tail read.
    std::string data(8u<<20,'x');
    data.back()='y';
    const auto stored=root/L"direct.zip",tar=root/L"direct.tar";
    zip(stored,{{"item.wav",data}});
    std::ofstream(tar,std::ios::binary)<<tarEntry("item.wav",data)<<std::string(1024,0);
    for (const auto& path:{stored,tar}) {
        media_file::File file(path/L"item.wav");
        IO_COUNTERS before{},after{};
        DWORD got{};
        char last{};
        require(file.size==data.size() && GetProcessIoCounters(GetCurrentProcess(),&before),"start direct read");
        require(media_file::readAt(file,file.size-1,&last,1,got) && got==1 && last=='y',"read correct tail");
        require(GetProcessIoCounters(GetCurrentProcess(),&after) &&
                after.ReadTransferCount-before.ReadTransferCount<2u*1024*1024,"direct read skips archive prefix");
    }
}
static constexpr uint64_t mib=1u<<20;
static uint64_t transferred() {
    IO_COUNTERS io{};
    require(GetProcessIoCounters(GetCurrentProcess(),&io),"I/O counters");
    return io.ReadTransferCount;
}
static void markerTests(const fs::path& fixtures) {
    // Repeated 13-byte pattern, compressed with bzip2 level 9, concatenated
    // 512 KiB XZ streams, and gzip with a Z_BLOCK flush every 128 KiB. The
    // last one requires real back-references and non-byte-aligned restarts.
    for (const auto ext:{"bz2","xz","gz"}) {
        const auto root=fixtures/(std::string("marker.wav.")+ext);
        const auto index=archives::list(root);
        require(index && index->files.size()==1,"marker stream index");
        const auto& item=index->files.begin()->second;
        require(item.bytes==5*mib+551,"marker stream size");
        if (root.extension()==".bz2") require(item.blocks && item.blocks->entries.size()==6,"BZip2 bit offsets");
        if (root.extension()==".xz") require(item.blocks && item.blocks->entries.size()==11,"concatenated XZ stream indexes");
        if (root.extension()==".gz") require(item.deflate && !archives::cacheInfo().checkpointBytes,"lazy gzip");
        for (const auto pos:{item.bytes-81,3*mib+777,2*mib-18,mib-31,0ull,item.bytes-74}) {
            media_file::File file(root/L"marker.wav");
            char out[73];
            DWORD got{};
            require(media_file::readAt(file,pos,out,sizeof(out),got) && got==sizeof(out),"read marker");
            for (unsigned i=0;i<got;++i) require(out[i]=="0123456789XYZ"[(pos+i)%13],"marker contents");
        }
        if (root.extension()==".gz") require(archives::cacheInfo().checkpointBytes>=4*32768,"gzip dictionaries");
        archives::discard(root);
    }
}
static void removalTests(const fs::path& root,const fs::path& package) {
    const auto state=root/L"cache-test.playlist";
    Library lib;
    require(lib.load(state),"new library");
    const auto shared=covers::store(state,covers::thumbnail(bitmapFixture(18,64,64)));
    const auto exclusive=covers::store(state,covers::thumbnail(bitmapFixture(216,64,64)));
    const auto other=covers::store(state,covers::thumbnail(bitmapFixture(99,64,64)));
    require(!shared.empty() && !exclusive.empty() && shared!=exclusive && other!=exclusive,"cover fixtures");
    const auto path=package/L"item.wav",local=root/L"original.wav";
    std::ofstream(local)<<"unmodified";
    const int first=lib.create(L"first").id;
    auto& group=*lib.find(first);
    group.addFolder(package,true);
    group.append({path,local});
    group.items.at(0).setCoverKey(shared);
    group.items.at(1).setCoverKey(exclusive);
    auto& copy=lib.create(L"shared");
    const int second=copy.id;
    copy.append({path});
    copy.items.at(0).setCoverKey(shared);
    copy.setFormats(ImportFilter{ImportFilter::type(path)});
    require(!copy.filteredOut.empty() && lib.save(state),"save filtered album");
    const auto index=archives::list(package);
    media_file::File reader(path);
    char last{};
    DWORD got{};
    require(media_file::readAt(reader,reader.size-1,&last,1,got) && got==1 && last=='y' &&
            archives::cacheInfo().checkpointBytes,"live indexed archive");
    lib.remove(first);
    require(archives::list(package)==index && !index->retired,"keep filtered album index");
    require(!lib.save(local/L"fail") && !covers::load(state,exclusive).empty(),"failed save protects old covers");
    require(lib.save(state) && covers::load(state,exclusive).empty() &&
            !covers::load(state,shared).empty(),"only unreferenced covers removed");
    lib.clearAlbum(second);
    require(index->retired && !archives::cacheInfo().bytes && lib.find(second)->size()==0,"empty album releases index");
    require(lib.save(state) && covers::load(state,shared).empty() && !covers::load(state,other).empty(),
            "last cover reference removed");
    require(contents(local)=="unmodified" && fs::is_regular_file(package),"preserve originals");
    const auto reloaded=archives::list(package);
    require(reloaded && reloaded!=index,"new scan after removal");
    lib.find(second)->addFolder(package,true);
    lib.clear();
    require(reloaded->retired && lib.groups.empty(),"clear all albums releases folder-only index");
}

// One 7z folder with raw LZMA2 chunks. The first reset skips an unrelated
// file, the second cuts across the MP3 at a non-page-aligned position.
static std::string solidAlbum(const std::string& lyric,const std::string& song) {
    auto number=[](size_t n){return "\xff"+le(n,8);};
    std::string packed;
    auto segment=[&](std::string_view s) {
        char control=1;
        while (!s.empty()) {
            const auto n=std::min<size_t>(s.size(),65536);
            packed+=control;
            packed+=char((n-1)>>8);
            packed+=char(n-1);
            packed+=s.substr(0,n);
            s.remove_prefix(n);
            control=2;
        }
    };
    const std::string ignored(4*mib,'x');
    segment(ignored);
    segment(lyric+song.substr(0,390123));
    segment(std::string_view(song).substr(390123));
    packed+=char(0);
    std::string names(1,0);
    for (auto s:{"image.dat","item.lrc","item.mp3"}) {
        for (auto c:std::string_view(s)) names+=le(c,2);
        names+=le(0,2);
    }
    const auto unpacked=ignored.size()+lyric.size()+song.size();
    // PackInfo, UnpackInfo (one LZMA2 coder), substream sizes/CRCs, names.
    std::string header=std::string("\x01\x04\x06\0\x01\x09",6)+number(packed.size())+
        std::string("\0\x07\x0b\x01\0\x01\x21\x21\x01\x10\x0c",11)+number(unpacked)+
        std::string("\0\x08\x0d\x03\x09",5)+number(ignored.size())+number(lyric.size())+
        "\x0a\x01"+le(crc(ignored))+le(crc(lyric))+le(crc(song))+
        std::string("\0\0\x05\x03\x11",5)+number(names.size())+names+le(0,2);
    const auto start=le(packed.size(),8)+le(header.size(),8)+le(crc(header));
    return std::string("7z\xbc\xaf\x27\x1c\0\x04",8)+le(crc(start))+start+packed+header;
}

static void solidTests(const fs::path& root) {
    const auto pack=root/L"resets.7z";
    const auto path=pack/L"item.mp3",side=pack/L"item.lrc";
    const std::string lyric="[00:00.00]first line\n[00:01.00]next line";
    std::string song(2*mib+713,' ');
    for (size_t i=0;i<song.size();++i) song[i]=char(i*29+(i>>16));
    auto bytes=solidAlbum(lyric,song);
    std::ofstream(pack,std::ios::binary)<<bytes;
    const auto scan=transferred();
    const auto index=archives::list(pack);
    require(index && index->files.size()==2 && index->blockCount==3,"LZMA2 reset directory");
    const auto& item=index->files.at(L"item.mp3");
    require(item.solid && item.solid==index->files.at(L"item.lrc").solid &&
            item.solid->prefix==lyric.size() && item.blocks->entries[1].position==4*mib &&
            transferred()-scan<mib,"7z scan skips payload and pairs sidecar");
    {
        std::stop_source cancel;
        media_file::File audio(path),lrc(side,cancel.get_token());
        char buf[128]{};
        DWORD n{};
        const auto before=transferred();
        require(media_file::readAt(lrc,0,buf,sizeof(buf),n) && std::string_view(buf,n)==lyric &&
                transferred()-before<2*mib,"lyric starts from dictionary reset");
        cancel.request_stop();
        const auto cached=archives::cacheInfo();
        require(media_file::readAt(audio,0,buf,sizeof(buf),n) && n==sizeof(buf) &&
                !memcmp(song.data(),buf,n) && archives::cacheInfo().loaded==cached.loaded,
                "independent token and shared first page");
        require(!media_file::readAt(lrc,0,buf,1,n),"cancelled lyric reader");
        require(media_file::readAt(audio,song.size()-2,buf,3,n) && n==2 &&
                !memcmp(song.data()+song.size()-2,buf,2),"tail probe spans resets and stops at EOF");
        std::string decoded(song.size(),0);
        const auto loaded=archives::cacheInfo().loaded;
        require(media_file::readAt(audio,0,decoded.data(),DWORD(decoded.size()),n) && decoded==song &&
                archives::cacheInfo().loaded==loaded,"MP3 return to head reuses traversed pages");
        require(archives::cacheInfo().bytes<=archives::cacheLimit,"7z shared cache budget");
    }
    require(!archives::cacheInfo().bytes && item.solid->cursor.expired(),"close 7z cursor when idle");
    {
        media_file::File audio(path),lrc(side);
        const auto loaded=archives::cacheInfo().loaded;
        char value{};
        DWORD n{};
        require(media_file::readAt(audio,song.size()-1,&value,1,n) && value==song.back() &&
                archives::cacheInfo().loaded-loaded<=256*1024,"cold tail does not cache skipped prefix");
        bool matched=false;
        std::jthread parallel([&] {
            char text[64]{};
            DWORD got{};
            matched=media_file::readAt(lrc,0,text,sizeof(text),got) && std::string_view(text,got)==lyric;
        });
        const auto ok=media_file::readAt(audio,0,&value,1,n);
        parallel.join();
        require(ok && value==song.front() && matched,"concurrent 7z audio and lyric");
        archives::discard(pack);
        require(index->retired && !archives::cacheInfo().bytes,"discard solid pages");
    }
    const auto damaged=root/L"bad-lyric.7z";
    bytes.at(size_t(item.blocks->entries[1].start)+3)^=1;
    std::ofstream(damaged,std::ios::binary)<<bytes;
    {
        media_file::File audio(damaged/L"item.mp3"),lrc(damaged/L"item.lrc");
        char value{};
        DWORD n{};
        require(!media_file::readAt(lrc,0,&value,1,n) && !media_file::readAt(lrc,0,&value,1,n) &&
                media_file::readAt(audio,0,&value,1,n) && value==song.front(),"independent sidecar CRC");
    }
    bytes.at(size_t(item.blocks->entries[2].start)+3)^=1;
    const auto corrupt=root/L"bad-audio.7z";
    std::ofstream(corrupt,std::ios::binary)<<bytes;
    {
        media_file::File audio(corrupt/L"item.mp3");
        char value{};
        DWORD n{};
        require(media_file::readAt(audio,0,&value,1,n) &&
                !media_file::readAt(audio,song.size()-1,&value,1,n) &&
                !media_file::readAt(audio,song.size()-1,&value,1,n),"reject corrupt 7z member on retry");
    }
    const auto invalid=root/L"bad-marker.7z";
    {
        media_file::File retry(corrupt/L"item.mp3");
        char value{};
        DWORD n{};
        require(!media_file::readAt(retry,0,&value,1,n),"corrupt member stays rejected after reopen");
    }
    bytes.at(size_t(item.blocks->entries[1].start))=3;
    std::ofstream(invalid,std::ios::binary)<<bytes;
    const auto fallback=archives::list(invalid);
    require(fallback && !fallback->files.at(L"item.mp3").solid,"invalid control falls back to SDK");
}

static void indexTests(const fs::path& root,const fs::path& fixtures) {
    markerTests(fixtures);
    solidTests(root);
    {
        // Three groups of 4, 4 and 2 files. Damaging the first group's
        // payload must not affect the last group's independent decoder.
        const auto file=root/L"groups.7z";
        auto source=contents(fixtures/L"groups.7z");
        source.at(50)^=127;
        std::ofstream(file,std::ios::binary)<<source;
        const auto catalog=archives::list(file);
        require(catalog && catalog->files.size()==10,"solid group directory");
        const auto& last=catalog->files.at(L"10.wav");
        require(last.blockFirst==8 && last.blockOffset==300000,"last group and offset");
        media_file::File a(file/L"10.wav"),b(file/L"09.wav"),c(file/L"05.wav");
        char value{};
        DWORD n{};
        for (auto [reader,expected]:{std::pair{&a,10},std::pair{&b,9},std::pair{&c,5},std::pair{&a,10}})
            require(media_file::readAt(*reader,0,&value,1,n) && n==1 && value==expected,"solid block cache positions");
        archives::discard(file);
    }
    std::string data(8*mib,'x');
    data.back()='y';
    const auto tar=tarEntry("item.wav",data)+tarEntry("last.wav","last")+std::string(1024,0);
    const auto plain=root/L"store.tar.zip",packed=root/L"packed.tar.zip",gzipTar=root/L"packed.tar.gz";
    const auto single=root/L"single.zip",frames=root/L"frames.tar.zst";
    zip(plain,{{"album.tar",tar}});
    zip(packed,{{"album.tar",tar,false,true}});
    zip(single,{{"item.wav",data,false,true}});
    std::ofstream(gzipTar,std::ios::binary)<<gzip(tar);
    {
        std::ofstream out(frames,std::ios::binary);
        for (size_t i=0;i<tar.size();i+=mib) out<<zstd(tar.substr(i,mib));
    }
    for (const auto& package:{plain,packed,gzipTar,frames,single}) {
        const auto begin=transferred();
        const auto directory=archives::list(package);
        const auto scan=transferred()-begin;
        std::cout<<package.filename().string()<<" scan "<<scan<<" B"<<std::endl;
        require(directory && directory->files.contains(L"item.wav"),"indexed TAR and ZIP");
        const bool lazy=package==single;
        const bool sequential=package==packed || package==gzipTar;
        const auto& member=directory->files.at(L"item.wav");
        if (!lazy) require(directory->tar && member.offset==512,"TAR member offset through outer stream");
        if (package==frames) require(directory->tar->blocks && directory->tar->blocks->entries.size()==9,"Zstandard frames");
        if (sequential) require(archives::cacheInfo().checkpointBytes>=7*32768 && scan<10*mib,
                                "build checkpoints in same TAR scan");
        else require(!archives::cacheInfo().checkpointBytes && scan<2*mib,"metadata scan skips payload");
        if (lazy) {
            require(member.deflate!=nullptr,"ZIP deflate position");
            media_file::File file(package/L"item.wav");
            char c{};
            DWORD n{};
            require(media_file::readAt(file,file.size-1,&c,1,n) && n==1 && c=='y' &&
                    archives::cacheInfo().checkpointBytes>=7*32768,"learn ZIP checkpoints on seek");
        }
        auto before=transferred();
        {
            media_file::File file(package/L"item.wav");
            char value{};
            DWORD n{};
            require(media_file::readAt(file,file.size-1,&value,1,n) && n==1 && value=='y',"cold page tail");
            const auto read=transferred()-before;
            std::cout<<"tail "<<read<<" B"<<std::endl;
            require(read<2*mib,"jump near end skips prefix");
            require(media_file::readAt(file,4*mib+123,&value,1,n) && n==1 && value=='x',"backward jump");
        }
        if (!lazy) {
            media_file::File last(package/L"last.wav");
            char value[4]{};
            DWORD n{};
            require(media_file::readAt(last,0,value,4,n) && n==4 && !memcmp(value,"last",4),"jump to last song");
        }
        if (lazy) removalTests(root,package);
        else archives::discard(package);
        require(!archives::cacheInfo().bytes,"release index dictionaries");
    }
}
static void cacheTests(const fs::path& root) {
    replacedArchive(root);
    directReadTests(root);
    const auto a=largeStream(root,L"first.wav",80,1);
    const auto b=largeStream(root,L"second.wav",520,37);
    const auto before=archives::cacheInfo();
    {
        media_file::File first(a),other(a),second(b);
        require(first.size==80*mib+44 && second.size==520*mib+44,"stream beyond old 512 MiB size limit");
        require(archives::cacheInfo().loaded==before.loaded,"no extraction on opening a file");
        bool success{};
        std::jthread concurrent([&]{success=checkRange(other,44,1);});
        auto ok=checkRange(first,44,1);
        concurrent.join();
        const auto page=archives::cacheInfo();
        require(ok && success && page.loaded-before.loaded==256*1024 && page.hits>before.hits,
                "two simultaneous consumers share one page");
        require(checkRange(first,256*1024-31,1) && checkRange(first,first.size-19,1),"cross a page and seek near EOF");
        require(archives::cacheInfo().loaded-before.loaded<mib,"large forward seek does not cache skipped bytes");
        require(checkRange(second,second.size-55,37) && checkRange(second,4096,37),"seek beyond 512 MiB and back");
        for (size_t i=0;i<80*mib;i+=256*1024) {
            require(checkRange(first,i+44,1),"stream through the cache limit");
            require(archives::cacheInfo().bytes<=64*mib,"archive cache hard limit");
        }
        const auto full=archives::cacheInfo();
        require(full.bytes==64*mib && full.evictions>before.evictions,"evict least recently used pages");
        require(checkRange(first,45,1) && checkRange(second,8192,37),"reload evicted data from either stream");
        DWORD got=1;
        BYTE byte{};
        require(media_file::readAt(first,first.size,&byte,1,got) && !got,"EOF");
        std::stop_source cancel;
        media_file::File interrupted(a,cancel.get_token());
        require(checkRange(interrupted,48*mib+44,1),"read before cancellation");
        cancel.request_stop();
        require(!media_file::readAt(interrupted,44,&byte,1,got) && !got && GetLastError()==ERROR_CANCELLED,
                "cancel even on cache hit");
        require(checkRange(other,44,1),"cancelled reader leaves other users intact");
        std::cout<<"Peak archive data "<<full.bytes/mib<<" MiB, "<<full.evictions-before.evictions
                 <<" evictions, "<<full.hits-before.hits<<" hits\n";
    }
    require(!archives::cacheInfo().bytes,"release cached data when idle");
    decode(a,false);
    require(!archives::cacheInfo().bytes,"release playback pages");
}

static void tagFormats(const fs::path& root) {
    const auto file=root/L"formats-with-tags.zip";
    auto atom=[](const char* name,const std::string& data) {return number(8+data.size())+name+data;};
    auto field=[&](const char* name,const std::string& text) {
        return atom(name,atom("data",number(1)+number(0)+text));
    };
    const auto mp4=atom("ftyp","M4A ")+atom("moov",atom("udta",atom("meta",number(0)+atom("ilst",
        field("\xa9nam","曲名")+field("\xa9" "ART","歌手")+field("\xa9" "alb","专辑")))));
    auto ogg=[](std::string head) {
        for (std::string s:{"TITLE=曲名","ARTIST=歌手","ALBUM=专辑"}) head+=le(s.size())+s;
        return "OggS"+std::string(22,0)+"\2\1"+char(head.size())+"A"+head;
    };
    auto id=[](const char* name,std::string text) {return name+number(text.size()+1)+std::string(2,0)+"\3"+text;};
    const auto mp3=tag(id("TIT2","曲名")+id("TPE1","歌手")+id("TALB","专辑"));
    const auto frame=number(0xfffb9000)+std::string(32,0);
    const auto xing=frame+"Xing"+number(1)+number(10)+std::string(4500,0);
    const auto vbri=frame+"VBRI"+std::string(10,0)+number(10)+std::string(4500,0);
    auto wide=[](const std::wstring& s){return std::string(reinterpret_cast<const char*>(s.c_str()),2*s.size()+2);};
    auto key=wide(L"WM/AlbumTitle"),album=wide(L"专辑"),title=wide(L"曲名"),artist=wide(L"歌手");
    const auto content=le(title.size(),2)+le(artist.size(),2)+le(0,6)+title+artist;
    const auto description=le(1,2)+le(key.size(),2)+key+le(0,2)+le(album.size(),2)+album;
    const auto fields=std::string("\x33\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c",16)+
        le(content.size()+24,8)+content+std::string("\x40\xa4\xd0\xd2\x07\xe3\xd2\x11\x97\xf0\x00\xa0\xc9\x5e\xa8\x50",16)+
        le(description.size()+24,8)+description;
    const auto asf="\x30\x26\xb2\x75\x8e\x66\xcf\x11"+le(0,8)+le(30+fields.size(),8)+le(2)+"\1\2"+fields;
    zip(file,{{"a.m4a",mp4},{"a.ogg",ogg("\3vorbis"+le(0)+le(3))},{"a.opus",ogg("OpusTags"+le(0)+le(3))},
              {"a.mp3",mp3+xing},{"a.wma",asf},{"b.mp3",vbri},{"c.mp3",frame+std::string(500,0)}});
    for (const char* song:{"a.m4a","a.ogg","a.opus","a.mp3","a.wma"}) {
        media_file::File source(file/song);
        Details info;
        media_tags::details(source,{},info);
        require(!info.incomplete && info.title==L"曲名" && info.artist==L"歌手" && info.album==L"专辑",song);
    }
    for (const char* song:{"a.mp3","b.mp3","c.mp3"}) {
        media_file::File source(file/song);
        Details info;
        media_tags::details(source,{},info);
        if (*song=='c') require(!info.seconds,"no duration guess from one MP3 frame");
        else require(info.info.sampleRate==44100 && info.info.channels==2 && info.seconds==11520./44100,
                     "MP3 duration from Xing or VBRI");
    }
}

static void checkPreviousCache(const fs::path& file) {
    // Recreate the previous cache revision in the small one-block playlist.
    auto data=contents(file);
    size_t pos=playlist_file::magic.size();
    uint32_t sizes[2]{};
    require(data.size()>=pos+12,"playlist block");
    memcpy(sizes,data.data()+pos,sizeof(sizes));
    pos+=12;
    require(data.size()==pos+sizes[1] && sizes[0]>=12 && sizes[0]<=65536,"single playlist block");
    std::string raw(sizes[0],0);
    if (sizes[0]==sizes[1]) raw=data.substr(pos);
    else {
        DECOMPRESSOR_HANDLE decoder{};
        require(CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF|COMPRESS_RAW,nullptr,&decoder),"cache decoder");
        SIZE_T size{};
        const auto ok=Decompress(decoder,data.data()+pos,sizes[1],raw.data(),raw.size(),&size);
        CloseDecompressor(decoder);
        require(ok && size==raw.size(),"decode playlist fixture");
    }
    raw.replace(8,4,le(playlist_file::seekRevision));
    const auto lengths=le(raw.size())+le(raw.size());
    std::istringstream stream(lengths+le(crc(lengths+raw))+raw);
    Library lib;
    playlist_file::Fingerprints blocks;
    require(playlist_file::read(stream,lib,blocks) && lib.groups.size()==1 && lib.groups[0].size()==2 &&
            !lib.groups[0].items[0].cached && !lib.groups[0].items[1].cached &&
            lib.groups[0].items[1].duration==2,"reprobe older archive tags without losing seek durations");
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
    static bool indexed(const fs::path& path) {
        const auto roots=archives::cachedRoots();
        return std::any_of(roots.begin(),roots.end(),[&](const auto& p){return samePath(p,path);});
    }
    static void coldStart(App& app,const fs::path& root,const fs::path& archive) {
        const auto tar=root/L"Collection.tar.gz";
        const auto split=root/L"volumes"/L"disc.zip";
        const auto song=archive/L"光盘 1"/L"曲目.wav";
        Library saved;
        saved.volume=0;
        saved.session.showLyrics=true;
        auto& album=saved.create(L"上次播放");
        album.addFolder(archive.parent_path(),true);
        album.addFolder(tar/L"CD 2",true);
        album.addFolder(split,true);
        album.append({tar/L"CD 1"/L"one.wav"});
        Snapshot first;
        for (const auto& folder:album.folders) first.scanFolder(folder.root,true,{});
        first.checkSingle(album.items.at(0).path);
        first.readCues();
        album.reconcile(first);
        require(album.size()==6 && album.archiveCache.size()==3 &&
                !album.archiveCache.at(split).volumes.empty(),"collect archive stamps and split siblings");
        const auto counts=album.fileCounts();
        for (int i=0;i<album.size();++i) if (album.items[i].path==song) album.select(i);
        saved.activate(album.id);
        require(saved.current() && saved.current()->path==song && saved.save(app.statePath_),"save partially tagged selection");
        for (const auto& disk:{archive,tar,split}) archives::discard(disk);
        const auto loaded=archives::cacheInfo().loaded;
        app.start({});
        auto& lib=app.lib_;
        require(lib.current() && lib.current()->path==song && lib.active()->archiveCache==album.archiveCache,
                "restore selection, package sizes and volume stamps");
        RECT area{};
        GetClientRect(app.window_,&area);
        app.draw(area);
        Monitor observer(nullptr);
        observer.follow(lib);
        auto check=[&] {
            std::vector<Snapshot> snapshots;
            wait([&]{snapshots=observer.drain();return !snapshots.empty();},"observe directory scan");
            for (const auto& data:snapshots) {
                require(data.unchangedArchives.size()==3 && data.files.empty() && data.sheets.empty() &&
                        !data.inaccessible && !data.manual,"unchanged packages skip directory and CUE reads");
                lib.reconcile(data);
            }
            wait([&]{return !app.lyricLoading_ && !app.pendingPreviews_;},"finish cached display");
            require(lib.active()->size()==6 && lib.current()->path==song && !lib.current()->unavailable &&
                    lib.active()->fileCounts()==counts &&
                    std::count_if(lib.active()->items.begin(),lib.active()->items.end(),
                                  [](const Track& t){return t.part && t.access==TrackAccess::cacheOnly;})==2,
                    "preserve virtual tracks and unlisted file counts");
            require(!app.pendingTags_ && !app.archiveQueued_ && !indexed(archive) && !indexed(tar) && !indexed(split) &&
                    archives::cacheInfo().loaded==loaded,"startup and automatic refresh read no archive contents");
        };
        check();
        std::ofstream(archive.parent_path()/L"unrelated.txt")<<"change";
        check();
        const auto part=split.parent_path()/L"disc.z01";
        fs::last_write_time(part,fs::last_write_time(part)+std::chrono::seconds(3));
        wait([&]{return indexed(split);},"refresh when a secondary volume changes");
        require(!indexed(tar) && !indexed(archive),"reload only the changed package");
        lib.clear();
        app.rebuild();
        app.updateCover();
    }
    static void metadata(App& app,const fs::path& root,const std::string& wave) {
        const auto package=root/L"标签.zip";
        auto taggedWave=[&](std::string artist) {
            auto chunk=[](std::string id,std::string data) {
                return id+le(data.size())+data+std::string(data.size()%2,'\0');
            };
            auto info=chunk("LIST","INFO"+chunk("IART",artist)+chunk("INAM","Wave title")+chunk("IPRD","Album"));
            auto result=wave;
            result.insert(36,info);
            result.replace(4,4,le(result.size()-8));
            return result;
        };
        // A STREAMINFO and Vorbis Comment fixture. Probing it needs no decoder or audio frames.
        auto comment=[](std::string text){return le(text.size())+text;};
        const auto fields=le(0)+le(3)+comment("TITLE=Track")+comment("ARTIST=歌手")+comment("ALBUM=专辑");
        const auto stream=std::string(10,0)+number((48000ull<<44)|(1ull<<41)|(23ull<<36)|96000,8)+std::string(16,0);
        const auto flac="fLaC"+number(34)+stream+'\x84'+number(fields.size(),3)+fields;
        auto pack=[&](std::string artist) {zip(package,{{"a.wav",taggedWave(artist),false,true},{"b.flac",flac}});};
        pack("Original");
        auto& lib=app.lib_;
        auto loaded=archives::cacheInfo().loaded;
        app.add({package});
        wait([&]{return lib.groups.size()==1 && lib.groups.front().size()==2;},"discover archived metadata fixtures");
        require(!app.pendingTags_ && !app.player_.active() && archives::cacheInfo().loaded==loaded,
                "listing the album does not wait for archived metadata");
        auto complete=[&] {
            return !app.pendingTags_ && !app.archiveQueued_ &&
                std::all_of(lib.groups.front().items.begin(),lib.groups.front().items.end(),
                            [](const Track& t){return t.cached && !t.requested;});
        };
        wait(complete,"warm unplayed archive members in the background");
        auto verify=[&](std::wstring artist) {
            const auto& a=lib.groups.front().items[0];
            const auto& b=lib.groups.front().items[1];
            require(!app.player_.active() && a.title==L"Wave title" && a.artist==artist && a.album && *a.album==L"Album" &&
                    a.duration==8 && a.info.sampleRate==44100 && a.info.channels==1 &&
                    a.info.bits==16 && a.info.bitrate==705600,"cache RIFF tags and format without autoplay");
            require(b.title==L"Track" && b.artist==L"歌手" && b.album && *b.album==L"专辑" && b.duration==2 &&
                    b.info.sampleRate==48000 && b.info.channels==2 && b.info.bits==24,"cache FLAC tags and STREAMINFO");
        };
        verify(L"Original");
        require(archives::cacheInfo().loaded-loaded<wave.size(),"read headers without loading the entire member");
        require(app.saveSession(),"persist archived tags");
        checkPreviousCache(app.statePath_);
        lib.clear();
        app.rebuild();
        loaded=archives::cacheInfo().loaded;
        require(lib.load(app.statePath_),"reopen playlist after discarding in-memory archive data");
        app.rebuild();
        const int id=lib.groups.front().id;
        require(!indexed(package) && lib.groups.front().items[0].access==TrackAccess::cacheOnly,"restore archive tags without a directory");
        app.refreshGroup(id);
        wait([&]{return !app.refreshing_.contains(id);},"revalidate cached member stamps");
        require(indexed(package) && lib.groups.front().items[0].access==TrackAccess::full,"manual refresh opens the package");
        app.requestDetails(id,0,true);
        require(complete() && archives::cacheInfo().loaded==loaded,"reopening and showing details reuse saved tags");
        verify(L"Original");
        auto& second=lib.create(L"同一压缩包");
        const int copyId=second.id;
        second.addFolder(package,true);
        app.rebuild();
        app.refreshGroup(copyId);
        wait([&]{return !app.refreshing_.contains(copyId);},"scan same package into a second album");
        const auto copy=lib.find(copyId);
        require(copy && copy->size()==2 && copy->items[0].cached && copy->items[1].cached &&
                copy->items[0].artist==L"Original" && copy->items[1].info.bits==24 &&
                !app.pendingTags_ && !app.archiveQueued_ && archives::cacheInfo().loaded==loaded,
                "reuse matching archive stamps across albums without another probe");
        lib.remove(copyId);
        app.rebuild();
        pack("Replacement");
        wait([&]{return complete() && lib.groups.front().items[0].artist==L"Replacement";},
             "automatic refresh of a repacked archive invalidates saved tags");
        verify(L"Replacement");
        lib.clear();
        app.rebuild();

        const auto broken=root/L"unreadable.zip";
        zip(broken,{{"broken.dsf",std::string(4096,0)}});
        app.add({broken});
        auto failed=[&] {
            return !app.pendingTags_ && !app.archiveQueued_ && lib.groups.size()==1 && lib.groups[0].size()==1 &&
                lib.groups[0].items[0].tagsFailed && !lib.groups[0].items[0].cached;
        };
        wait(failed,"failed probes are not cached as successful");
        app.rebuild();
        require(failed(),"no retry loop on malformed entries");
        const auto brokenId=lib.groups[0].id;
        app.refreshGroup(brokenId);
        wait([&]{return !app.refreshing_.contains(brokenId);},"manual refresh after a failed probe");
        require(app.archiveQueued_,"explicit refresh schedules one retry");
        wait(failed,"retry completes");
        lib.clear();
        app.rebuild();
    }
    static void drop(App& app,const fs::path& path,int id=0) {
        POINT point{};
        if (id) {
            app.reveal(app.rowIndex({id}));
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
        tagFormats(root);
        coldStart(app,root,archive);
        metadata(app,root,wave);
        drop(app,archive);
        wait([&]{return lib.groups.size()==1 && lib.groups.front().size()==3;},"create album by drop");
        const int first=lib.groups.front().id;
        RECT area{};
        GetClientRect(hwnd,&area);
        app.draw(area);
        require(!app.player_.active() && !app.pendingTags_ && lib.groups.front().name==archive.stem().wstring(),
                "archive import and first paint never autoplay or eagerly probe visible songs");
        wait([&]{return !app.archiveQueued_ && !app.pendingTags_ && !app.pendingPreviews_;},
             "cache CUE and WAV details after the first paint");
        const auto& tracks=lib.groups.front().items;
        require(std::any_of(tracks.begin(),tracks.end(),[&](const Track& t){
            return t.path.filename()==L"曲目.wav" && !covers::load(app.statePath_,t.coverKey()).empty();
        }),"remember first-paint archived artwork for startup without a playback request");
        for (const auto& t:lib.groups.front().items)
            require(t.cached && t.info.sampleRate==44100 && (!t.part || t.duration==(t.trackNumber()==1?2.:6.)),
                    "cached physical metadata keeps virtual CUE durations");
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
        const auto before=lib.groups.size();
        const auto volumes=root/L"volumes";
        app.add({volumes/L"disc.z01",volumes/L"disc.zip"});
        wait([&]{return lib.groups.size()==before+1 && lib.groups.back().size()==1;},"one album for two selected parts");
        require(lib.groups.back().folders.front().root==volumes/L"disc.zip" && !app.player_.active(),"primary ZIP volume");
        drop(app,root/L"Collection.TZST",first);
        wait([&]{return lib.find(first)->size()==7;},"drop compressed TAR into existing album");
        require(!app.player_.active(),"compressed TAR drop never autoplays");
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
    }
};

static int checkFixtures(int argc,wchar_t** argv) {
    int errors=0;
    int start=1;
    size_t expected=0;
    if (std::wstring_view(argv[1])==L"--expect") {
        if (argc<4 || !(expected=_wtoi(argv[2]))) return 2;
        start=3;
    }
    for (int i=start;i<argc;++i) {
        const auto file=fs::absolute(argv[i]);
        std::cout<<winrt::to_string(file.filename().native())<<" "<<std::flush;
        try {
            const auto files=collectAudio({file});
            require(!files.empty(),"no audio discovered");
            if (expected && file.extension()==L".rar") {
                auto catalog=archives::list(file);
                require(catalog && catalog->files.begin()->second.blockFirst==0,"RAR initial group");
            }
            if (expected && files.size()!=expected) {
                std::cerr<<"expected "<<expected<<", found "<<files.size()<<std::endl;
                ++errors;
                continue;
            }
            for (const auto& song:files) decode(song,expected && !_wcsicmp(song.extension().c_str(),L".wav"));
            std::cout<<files.size()<<" OK"<<std::endl;
        } catch (const std::exception& e) {std::cerr<<e.what()<<std::endl;++errors;}
          catch (const winrt::hresult_error& e) {std::cerr<<winrt::to_string(e.message())<<std::endl;++errors;}
    }
    return errors?1:0;
}

int wmain(int argc,wchar_t** argv) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    const bool cacheOnly=argc==2 && std::wstring_view(argv[1])==L"--cache";
    const bool indexOnly=argc==3 && std::wstring_view(argv[1])==L"--index";
    if (argc>1 && !cacheOnly && !indexOnly) {
        auto result=checkFixtures(argc,argv);
        winrt::uninit_apartment();
        return result;
    }
    auto root=fs::temp_directory_path()/(L"MyMusic-archives-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(root)) return 2;
    HWND hwnd{};
    int result=1;
    try {
        if (indexOnly) indexTests(root,argv[2]);
        else if (cacheOnly) cacheTests(root);
        else {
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
            formatTests(root);
            wrapperTests(root,wave);
            WNDCLASSW wc{};
            wc.lpfnWndProc=playerWindowProc;
            wc.hInstance=GetModuleHandleW(nullptr);
            wc.lpszClassName=L"MyMusic.ArchiveTests";
            require(RegisterClassW(&wc)!=0,"register window");
            hwnd=CreateWindowExW(WS_EX_TOOLWINDOW,wc.lpszClassName,L"",WS_POPUP,0,0,856,584,
                                 nullptr,nullptr,wc.hInstance,nullptr);
            require(hwnd!=nullptr,"hidden window");
            ViewTest::run(hwnd,root,archive,wave);
        }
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
