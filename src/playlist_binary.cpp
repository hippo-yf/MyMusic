#include "playlist_binary.h"
#include "lyrics.h"
#include "cover_cache.h"
#include <windows.h>
#include <compressapi.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <istream>
#include <memory>
#include <ostream>
#include <type_traits>

namespace fs=std::filesystem;
namespace playlist_file {
namespace {
// MyMusic4: little-endian scalars and length-prefixed UTF-16 strings, with
// no ABI padding, STL objects, handles, transient flags or pointers on disk.
static_assert(std::endian::native==std::endian::little && sizeof(wchar_t)==2 &&
              sizeof(int)==4 && sizeof(unsigned long)==4 && sizeof(uintmax_t)==8 &&
              sizeof(float)==4 && sizeof(double)==8);
constexpr uint32_t blockSize=64*1024;
constexpr DWORD algorithm=COMPRESS_ALGORITHM_XPRESS_HUFF | COMPRESS_RAW;
constexpr uint32_t schema=1;
constexpr uint32_t maxText=1024*1024, maxPath=32767, maxRecords=10000000;
// Append new fields here. The original codes for duration (5) and shuffle
// (6) must not change when items move in the sort menu.
constexpr std::array storedSortFields{SortField::filename,SortField::chapter,SortField::bytes,
    SortField::modified,SortField::artist,SortField::duration,SortField::random,SortField::album};
static_assert(storedSortFields.size()==sortNames.size());
struct Invalid {};
void check(bool ok) { if (!ok) throw Invalid{}; }

// CRC covers the block lengths as well as the stored bytes. Validate before
// asking Windows to decompress. A block that does not shrink is stored raw.
uint32_t crc32(const void* data,size_t length,uint32_t crc=0) {
    static constexpr auto table=[] {
        std::array<uint32_t,256> values{};
        for (uint32_t i=0;i<values.size();++i) {
            uint32_t x=i;
            for (int j=0;j<8;++j) x=(x>>1)^((x&1)?0xedb88320u:0u);
            values[i]=x;
        }
        return values;
    }();
    auto p=static_cast<const uint8_t*>(data);
    crc=~crc;
    while (length--) crc=(crc>>8)^table[(crc^*p++)&255];
    return ~crc;
}

struct Block {
    std::unique_ptr<uint8_t[]> raw{new uint8_t[blockSize]},packed{new uint8_t[blockSize]};
    uint32_t lengths[2]{},checksum{};
    uint32_t crc() const { return crc32(packed.get(),lengths[1],crc32(lengths,sizeof(lengths))); }
    size_t pos{};
};

class Output : private Block {
    std::ostream& file;
    COMPRESSOR_HANDLE codec{};
public:
    explicit Output(std::ostream& out):file(out) {
        check(CreateCompressor(algorithm,nullptr,&codec)!=FALSE);
        file.write(magic.data(),magic.size());
    }
    ~Output() { CloseCompressor(codec); }
    void flush() {
        if (!pos) return;
        SIZE_T size{};
        if (!Compress(codec,raw.get(),pos,packed.get(),blockSize,&size)) {
            check(GetLastError()==ERROR_INSUFFICIENT_BUFFER);
            size=pos;
        }
        if (!size || size>=pos) {
            size=pos;
            std::memcpy(packed.get(),raw.get(),pos);
        }
        lengths[0]=static_cast<uint32_t>(pos);
        lengths[1]=static_cast<uint32_t>(size);
        checksum=crc();
        file.write(reinterpret_cast<const char*>(lengths),sizeof(lengths));
        file.write(reinterpret_cast<const char*>(&checksum),sizeof(checksum));
        file.write(reinterpret_cast<const char*>(packed.get()),size);
        check(file.good());
        pos=0;
    }
    void bytes(const void* src,size_t n) {
        auto p=static_cast<const uint8_t*>(src);
        while (n) {
            if (pos==blockSize) flush();
            const auto part=std::min(n,blockSize-pos);
            std::memcpy(raw.get()+pos,p,part);
            pos+=part;
            p+=part;
            n-=part;
        }
    }
    template<class T> void value(T v) {
        static_assert(std::is_arithmetic_v<T> && !std::is_same_v<T,bool>);
        if constexpr (std::is_floating_point_v<T>) check(std::isfinite(v));
        if (pos+sizeof(T)>blockSize) return bytes(&v,sizeof(v));
        std::memcpy(raw.get()+pos,&v,sizeof(v));
        pos+=sizeof(v);
    }
    template<class... T> void fields(T... values) { (value(values),...); }
    void count(size_t n,uint32_t limit=maxRecords) {
        check(n<=limit);
        value(static_cast<uint32_t>(n));
    }
    void text(std::wstring_view s,uint32_t limit=maxText) {
        count(s.size(),limit);
        bytes(s.data(),s.size()*sizeof(wchar_t));
    }
};

class Input : private Block {
    std::istream& file;
    DECOMPRESSOR_HANDLE codec{};
    void next() {
        file.read(reinterpret_cast<char*>(lengths),sizeof(lengths));
        file.read(reinterpret_cast<char*>(&checksum),sizeof(checksum));
        check(file.good() && lengths[0]<=blockSize && lengths[1] && lengths[1]<=lengths[0]);
        file.read(reinterpret_cast<char*>(packed.get()),lengths[1]);
        check(file.good() && checksum==crc());
        if (lengths[0]==lengths[1]) raw.swap(packed);
        else {
            SIZE_T n{};
            check(Decompress(codec,packed.get(),lengths[1],raw.get(),lengths[0],&n) && n==lengths[0]);
        }
        pos=0;
    }
public:
    explicit Input(std::istream& in):file(in) {
        check(CreateDecompressor(algorithm,nullptr,&codec)!=FALSE);
    }
    ~Input() { CloseDecompressor(codec); }
    bool finished() const {
        return pos==lengths[0] && file.peek()==std::char_traits<char>::eof() && !file.bad();
    }
    void bytes(void* dest,size_t n) {
        auto p=static_cast<uint8_t*>(dest);
        while (n) {
            if (pos==lengths[0]) next();
            const auto part=std::min(n,lengths[0]-pos);
            std::memcpy(p,raw.get()+pos,part);
            pos+=part;
            p+=part;
            n-=part;
        }
    }
    template<class T> T value() {
        static_assert(std::is_arithmetic_v<T> && !std::is_same_v<T,bool>);
        T v;
        if (pos+sizeof(T)>lengths[0]) bytes(&v,sizeof(v));
        else {
            std::memcpy(&v,raw.get()+pos,sizeof(v));
            pos+=sizeof(v);
        }
        if constexpr (std::is_floating_point_v<T>) check(std::isfinite(v));
        return v;
    }
    template<class... T> void fields(T&... values) { ((values=value<T>()),...); }
    uint32_t count(uint32_t limit=maxRecords) {
        auto n=value<uint32_t>();
        check(n<=limit);
        return n;
    }
    std::wstring text(uint32_t limit=maxText,std::wstring_view prefix={}) {
        const auto n=count(limit-static_cast<uint32_t>(prefix.size()));
        std::wstring s;
        s.resize(prefix.size()+n);
        if (!prefix.empty()) std::memcpy(s.data(),prefix.data(),prefix.size()*sizeof(wchar_t));
        bytes(s.data()+prefix.size(),n*sizeof(wchar_t));
        return s;
    }
    fs::path path(std::wstring_view prefix={}) {
        auto s=text(maxPath,prefix);
        check(s.find(L'\0')==s.npos);
        return fs::path(std::move(s));
    }
};

void writeCurve(Output& out,const Bands& curve) {
    out.value(static_cast<uint8_t>(curve.size()));
    for (int db:curve) {
        check(db>=-12 && db<=12);
        out.value(static_cast<int8_t>(db));
    }
}
Bands readCurve(Input& in) {
    const int n=in.value<uint8_t>();
    check(n>=Bands::minimum && n<=Bands::maximum);
    auto curve=Bands::flat(n);
    for (int& db:curve) {
        db=in.value<int8_t>();
        check(db>=-12 && db<=12);
    }
    return curve;
}

enum TrackFlag : uint8_t {
    cached=1,coverKnown=2,unavailable=4,measured=8,sampled=16,
    stemTitle=32,sameArtist=64,sameKey=128
};

// The path prefix fits in 15 bits. Its high bit marks a change in the
// album tag. Older records have it clear and begin with an unknown album.
constexpr uint16_t albumChange=0x8000;
static_assert(maxPath<albumChange);

void writeTrack(Output& out,const Track& t,const Track* prev,std::string_view key) {
    // Resolve relative input only when writing, so restoring the same file
    // from another working directory never changes which song it refers to.
    std::error_code ec;
    const auto absolute=t.path.is_absolute()?fs::path{}:fs::absolute(t.path,ec);
    const auto& file=absolute.empty()?t.path:absolute;
    const auto& path=file.native();
    check(!ec && file.is_absolute() && path.size()<=maxPath && path.find(L'\0')==path.npos && isAudio(file));
    const std::wstring_view last=prev && prev->path.is_absolute()?std::wstring_view(prev->path.native()):std::wstring_view{};
    const auto prefix=last.empty()?0:std::mismatch(path.begin(),path.end(),last.begin(),last.end()).first-path.begin();
    const uint8_t flags=(t.cached?cached:0) | (t.coverKnown || !key.empty()?coverKnown:0) |
        (t.unavailable?unavailable:0) | (t.level.measured()?measured:0) | (t.level.sampled?sampled:0) |
        (!t.title.empty() && t.title==file.stem().native()?stemTitle:0) |
        (prev && t.artist==prev->artist?sameArtist:0) |
        (prev && key==prev->coverKey && !prev->storedCover.length?sameKey:0);
    const auto* lastAlbum=prev?prev->album.get():nullptr;
    const bool changed=t.album.get()!=lastAlbum && (!t.album || !lastAlbum || *t.album!=*lastAlbum);
    out.fields(flags,static_cast<uint16_t>(prefix | (changed?albumChange:0)));
    out.text(std::wstring_view(path).substr(prefix),maxPath);
    if (!(flags&stemTitle)) out.text(t.title);
    if (!(flags&sameArtist)) out.text(t.artist);
    if (changed) {
        out.value(static_cast<uint8_t>(bool(t.album)));
        if (t.album) out.text(*t.album);
    }
    if (!(flags&sameKey)) {
        check(key.empty() || covers::validKey(key));
        out.value(static_cast<uint8_t>(key.size()));
        out.bytes(key.data(),key.size());
    }
    const auto& a=t.info;
    out.fields(t.duration,a.bytes,a.bitrate,a.sampleRate,a.channels,a.bits,t.modified,t.fileId);
    if (flags&measured) out.fields(t.level.rms,t.level.peak);
}

struct Revisions { bool levels,seek; };
void readTrack(Input& in,Track& t,const Track* prev,Revisions current) {
    auto flags=in.value<uint8_t>();
    const auto packed=in.value<uint16_t>();
    const auto prefix=static_cast<uint16_t>(packed & ~albumChange);
    const std::wstring_view last=prev?std::wstring_view(prev->path.native()):std::wstring_view{};
    check(prefix<=maxPath && prefix<=last.size() && (prev || !(flags&(sameArtist|sameKey))));
    t.path=in.path(last.substr(0,prefix));
    check(t.path.is_absolute() && isAudio(t.path));
    t.title=(flags&stemTitle)?t.path.stem().wstring():in.text();
    t.artist=(flags&sameArtist)?prev->artist:in.text();
    if (packed&albumChange) {
        const auto known=in.value<uint8_t>();
        check(known<=1);
        if (known) t.setAlbum(in.text());
    } else if (prev) t.album=prev->album;
    if (flags&sameKey) t.coverKey=prev->coverKey;
    else {
        const auto n=in.value<uint8_t>();
        if (n) {
            check(n==64);
            t.coverKey.resize(n);
            in.bytes(t.coverKey.data(),n);
            check(covers::validKey(t.coverKey));
        }
    }
    auto& a=t.info;
    in.fields(t.duration,a.bytes,a.bitrate,a.sampleRate,a.channels,a.bits,t.modified,t.fileId);
    t.cached=(flags&cached)!=0;
    t.coverKnown=(flags&coverKnown)!=0;
    t.unavailable=(flags&unavailable)!=0;
    if (flags&measured) {
        AudioLevel level;
        in.fields(level.rms,level.peak);
        level.sampled=(flags&sampled)!=0;
        if (current.levels && t.modified && level.rms>=0 && level.peak>=level.rms) t.level=level;
    }
    if (!current.seek) {
        const auto ext=t.path.extension();
        if (!_wcsicmp(ext.c_str(),L".aac") || !_wcsicmp(ext.c_str(),L".flac")) {
            t.cached=false;
            t.duration=0;
            if (t.level.sampled) t.level={};
        }
    }
}

void writeList(Output& out,Playlist& list,covers::Writer& artwork,std::ostream& file,size_t presetCount) {
    // Keep the normal record layout unchanged. Only customized tracks need a
    // path and a delay, and the text itself never belongs in the playlist.
    std::vector<uint32_t> customized;
    for (uint32_t i=0;i<list.items.size();++i)
        if (list.items[i].lyricSettings) customized.push_back(i);
    const bool bookmark=list.id>0 && list.valid(list.current) && list.resumeSeconds.has_value();
    const bool customOrder=list.sorting!=TrackSort{};
    const uint8_t flags=int(list.expanded) | (list.manualOrder<<1) | (list.folderName<<2) |
                        (!customized.empty()<<3) | (bookmark<<4) | (customOrder<<5) |
                        (list.savedPlayback.has_value()<<6) | (list.eqSource.has_value()<<7);
    out.fields(flags,list.current,list.singlesBefore);
    if (bookmark) {
        check(std::isfinite(*list.resumeSeconds) && *list.resumeSeconds>=0);
        out.value(*list.resumeSeconds);
    }
    if (customOrder) {
        const auto field=std::find(storedSortFields.begin(),storedSortFields.end(),list.sorting.field);
        check(field!=storedSortFields.end());
        out.value(static_cast<uint8_t>(2*(field-storedSortFields.begin())+list.sorting.descending));
    }
    if (list.savedPlayback) {
        const auto& settings=*list.savedPlayback;
        check(std::isfinite(settings.rate) && settings.rate>=minRate && settings.rate<=maxRate);
        check(settings.selectedPreset==-1 || static_cast<size_t>(settings.selectedPreset)<presetCount);
        out.fields(settings.rate,settings.selectedPreset);
        writeCurve(out,settings.gains);
    }
    if (list.eqSource) writeCurve(out,*list.eqSource);
    out.count(list.folders.size());
    for (const auto& folder:list.folders) {
        out.text(folder.root.native(),maxPath);
        out.fields(static_cast<uint8_t>(folder.recursive),folder.fileId);
    }
    out.count(list.excluded.size());
    for (const auto& path:list.excluded) out.text(path.native(),maxPath);
    out.count(list.items.size());
    const Track* prev=nullptr;
    for (auto& t:list.items) {
        const auto key=artwork.keyFor(file,t);
        check(file.good());
        writeTrack(out,t,prev,key);
        prev=&t;
    }
    if (!customized.empty()) {
        out.count(customized.size());
        for (auto i:customized) {
            const auto& prefs=*list.items[i].lyricSettings;
            out.fields(i,prefs.delay);
            out.text(prefs.file.native(),maxPath);
        }
    }
}
void readList(Input& in,Playlist& list,Revisions current,size_t presetCount) {
    uint8_t flags;
    in.fields(flags,list.current,list.singlesBefore);
    list.expanded=(flags&1)!=0;
    list.manualOrder=(flags&2)!=0;
    list.folderName=(flags&4)!=0;
    if (flags&16) {
        list.resumeSeconds=in.value<double>();
        check(list.id>0 && *list.resumeSeconds>=0);
    }
    if (flags&32) {
        const auto order=in.value<uint8_t>();
        check(order/2<storedSortFields.size());
        list.sorting={storedSortFields[order/2],(order&1)!=0};
    }
    if (flags&64) {
        auto& settings=list.savedPlayback.emplace();
        in.fields(settings.rate,settings.selectedPreset);
        check(settings.rate>=minRate && settings.rate<=maxRate);
        check(settings.selectedPreset==-1 || static_cast<size_t>(settings.selectedPreset)<presetCount);
        settings.gains=readCurve(in);
    }
    if (flags&128) list.eqSource=readCurve(in);
    for (auto n=in.count();n;--n) {
        auto root=in.path();
        auto recursive=in.value<uint8_t>();
        check(root.is_absolute() && recursive<=1);
        list.folders.push_back({std::move(root),recursive!=0,in.value<uint64_t>()});
    }
    for (auto n=in.count();n;--n) list.excluded.emplace_hint(list.excluded.end(),in.path());
    const auto count=in.count();
    // Don't allocate millions of objects on the strength of one count alone.
    list.items.reserve(std::min(count,65536u));
    for (uint32_t i=0;i<count;++i) {
        auto& track=list.items.emplace_back();
        readTrack(in,track,i?&list.items[i-1]:nullptr,current);
    }
    if (flags&8) {
        auto n=in.count(count);
        while (n--) {
            uint32_t index;
            LyricSettings prefs;
            in.fields(index,prefs.delay);
            prefs.file=in.path();
            check(index<count && !list.items[index].lyricSettings &&
                  prefs.delay>=-lyrics::maxDelay && prefs.delay<=lyrics::maxDelay &&
                  (prefs.file.empty() || (prefs.file.is_absolute() && lyrics::supported(prefs.file))));
            list.items[index].lyricSettings=std::make_shared<LyricSettings>(std::move(prefs));
        }
    }
    // Both natural and drag-sorted lists are already in display order. Do
    // not rebuild filename number keys on startup or disturb the selection.
    if (!list.valid(list.current)) {
        list.current=list.first();
        list.resumeSeconds.reset();
    }
}

void writeSession(Output& out,const Session& s) {
    // Store "hidden" so sessions written before the switch still show lyrics.
    const uint8_t flags=int(s.maximized) | (s.mini<<1) | (s.pinned<<2) | (s.playing<<3) | (s.showSpectrum<<4)
                        | (s.playlistHidden()<<5) | ((s.playlistHidden() && s.expanded.maximized)<<6)
                        | (s.showLyrics?0:128);
    out.fields(flags,s.x,s.y,s.width,s.height,s.dpi,s.miniX,s.miniY,s.position,s.lastVolume,s.split,s.scroll,
               s.lightTheme,s.darkTheme,s.spectrumBands,static_cast<int>(s.spectrumStyle),
               s.spectrumHeight,s.miniSpectrumHeight);
    out.text(s.directory.native(),maxPath);
    // Keep the original session layout for every two-pane save.
    if (s.playlistHidden()) {
        const auto& e=s.expanded;
        out.fields(e.width,e.dpi);
        if (e.maximized) out.fields(e.x,e.y,e.height);
    }
}
void readSession(Input& in,Session& s) {
    uint8_t flags;
    int style;
    in.fields(flags,s.x,s.y,s.width,s.height,s.dpi,s.miniX,s.miniY,s.position,s.lastVolume,s.split,s.scroll,
              s.lightTheme,s.darkTheme,s.spectrumBands,style,s.spectrumHeight,s.miniSpectrumHeight);
    check((!(flags&64) || (flags&32)) && style>=0 && style<static_cast<int>(spectrum::styleNames.size()));
    s.maximized=(flags&1)!=0;
    s.mini=(flags&2)!=0;
    s.pinned=(flags&4)!=0;
    s.playing=(flags&8)!=0;
    s.showSpectrum=(flags&16)!=0;
    s.showLyrics=(flags&128)==0;
    s.position=std::max(s.position,0.);
    s.lastVolume=std::clamp(s.lastVolume,.01,1.);
    s.split=std::clamp(s.split,.05f,.95f);
    s.spectrumStyle=static_cast<spectrum::Style>(style);
    s.spectrumBands=std::clamp(s.spectrumBands,spectrum::minimum,spectrum::maximum);
    s.spectrumHeight=std::clamp(s.spectrumHeight,spectrum::mainHeight.low,spectrum::mainHeight.high);
    s.miniSpectrumHeight=std::clamp(s.miniSpectrumHeight,spectrum::miniHeight.low,spectrum::miniHeight.high);
    s.directory=in.path();
    auto& e=s.expanded;
    e={};
    if (flags&32) {
        in.fields(e.width,e.dpi);
        check(e.width>0 && e.width<=20000 && e.dpi>=72 && e.dpi<=768);
        e.maximized=(flags&64)!=0;
        if (e.maximized) {
            in.fields(e.x,e.y,e.height);
            check(e.height>0 && e.height<=16000);
        }
    }
}
}

bool write(std::ostream& file,Library& lib,covers::Writer& artwork) try {
    Output out(file);
    out.fields(schema,AudioLevel::revision,seekRevision);
    const bool customSize=lib.session.lyricSize!=Session::defaultLyricSize;
    const auto widths=spectrum::widthPercent;
    const bool customWidth=lib.session.spectrumWidth!=widths.initial || lib.session.miniSpectrumWidth!=widths.initial;
    const uint8_t flags=int(lib.recursive) | (lib.match.enabled<<1) | (customSize<<2) | (customWidth<<3);
    out.fields(flags,static_cast<uint8_t>(lib.mode),lib.rate,lib.volume,lib.theme,lib.match.reference);
    writeSession(out,lib.session);
    if (customSize) {
        check(lib.session.lyricSize>=Session::minLyricSize && lib.session.lyricSize<=Session::maxLyricSize);
        out.value(static_cast<uint8_t>(lib.session.lyricSize));
    }
    if (customWidth) {
        for (int width:{lib.session.spectrumWidth,lib.session.miniSpectrumWidth}) {
            check(width>=widths.low && width<=widths.high);
            out.value(static_cast<uint8_t>(width));
        }
    }
    writeCurve(out,lib.gains);
    out.value(lib.currentPreset()?lib.selectedPreset:-1);
    out.count(lib.userPresets.size());
    for (const auto& p:lib.userPresets) {
        out.text(p.name);
        writeCurve(out,p.gains);
    }
    // IDs are process-local. Store 1-based group ordinals, 0 for none and
    // -1 for singles, so deleted or rearranged groups cannot shift selection.
    auto ordinal=[&](int id) {
        if (id==Library::singlesId) return id;
        for (size_t i=0;i<lib.groups.size();++i)
            if (lib.groups[i].id==id) return static_cast<int>(i)+1;
        return 0;
    };
    out.fields(ordinal(lib.activeId),ordinal(lib.targetId));
    out.count(lib.groups.size());
    writeList(out,lib.singles,artwork,file,lib.userPresets.size());
    for (auto& group:lib.groups) {
        out.text(group.name);
        writeList(out,group,artwork,file,lib.userPresets.size());
    }
    out.flush();
    return file.good();
} catch (const Invalid&) { return false; }
  catch (const std::bad_alloc&) { return false; }

bool read(std::istream& file,Library& lib) try {
    Input in(file);
    check(in.value<uint32_t>()==schema);
    Revisions current{in.value<unsigned>()==AudioLevel::revision,in.value<unsigned>()==seekRevision};
    uint8_t flags,mode;
    in.fields(flags,mode,lib.rate,lib.volume,lib.theme,lib.match.reference);
    check(flags<16 && mode<modeNames.size());
    lib.recursive=(flags&1)!=0;
    lib.match.enabled=(flags&2)!=0;
    if (!current.levels || lib.match.reference<0) lib.match.reference=0;
    lib.rate=std::clamp(lib.rate,minRate,maxRate);
    lib.volume=std::clamp(lib.volume,0.,1.);
    lib.setMode(static_cast<Mode>(mode));
    readSession(in,lib.session);
    if (flags&4) {
        lib.session.lyricSize=in.value<uint8_t>();
        check(lib.session.lyricSize>=Session::minLyricSize && lib.session.lyricSize<=Session::maxLyricSize);
    }
    if (flags&8) {
        for (int* width:{&lib.session.spectrumWidth,&lib.session.miniSpectrumWidth}) {
            *width=in.value<uint8_t>();
            check(*width>=spectrum::widthPercent.low && *width<=spectrum::widthPercent.high);
        }
    }
    lib.gains=readCurve(in);
    lib.selectedPreset=in.value<int>();
    for (auto n=in.count();n;--n) {
        auto name=in.text();
        check(lib.presetNameAvailable(name));
        lib.userPresets.push_back({std::move(name),readCurve(in)});
    }
    check(lib.selectedPreset==-1 || lib.currentPreset());
    int active,target;
    in.fields(active,target);
    const auto count=in.count();
    lib.groups.reserve(std::min(count,4096u));
    readList(in,lib.singles,current,lib.userPresets.size());
    for (uint32_t i=0;i<count;++i) readList(in,lib.create(in.text()),current,lib.userPresets.size());
    auto id=[&](int ordinal) {
        check(ordinal>=Library::singlesId && ordinal<=static_cast<int>(count));
        return ordinal>0?lib.groups[ordinal-1].id:ordinal;
    };
    lib.activeId=id(active);
    // The active album uses the original header, including on older files.
    if (auto playing=lib.active()) playing->savedPlayback.reset();
    lib.targetId=id(target);
    return in.finished();
} catch (const Invalid&) { return false; }
  catch (const std::bad_alloc&) { return false; }
}
