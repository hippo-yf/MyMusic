#include "playlist_binary.h"
#include "archive.h"
#include "navidrome.h"
#include "lyrics.h"
#include "cover_cache.h"
#include <windows.h>
#include <compressapi.h>
#include <bcrypt.h>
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
constexpr uint32_t schema=1,sidebarSchema=2,mistSchema=3,fontSchema=4,lyricModeSchema=5,cueSchema=6;
constexpr uint32_t lyricFolderSchema=7,formatSchema=8,displaySchema=9,heightSchema=10,compactSchema=11,sourceSchema=12;
constexpr uint32_t scanSchema=13,remoteSchema=14,collectionSchema=15;
constexpr uint32_t maxText=1024*1024, maxPath=32767, maxRecords=10000000;
// Append new fields here. The original codes for duration (5) and shuffle
// (6) must not change when items move in the sort menu.
constexpr std::array storedSortFields{SortField::filename,SortField::chapter,SortField::bytes,
    SortField::modified,SortField::artist,SortField::duration,SortField::random,SortField::album};
static_assert(storedSortFields.size()==sortNames.size());
// An omitted rule has always meant ascending chapter numbers on disk.
// Keep that encoding stable even when the default for new albums changes.
constexpr TrackSort implicitOrder{SortField::chapter};
struct Invalid {};
void check(bool ok) { if (!ok) throw Invalid{}; }

// CRC covers the block lengths as well as the stored bytes. Validate before
// asking Windows to decompress. A block that does not shrink is stored raw.
uint32_t crc32(const void* data,size_t length,uint32_t crc=0) {
    // Slicing by four preserves the original CRC on disk and permits
    // independent table lookups for four consecutive bytes.
    static const auto table=[] {
        std::array<std::array<uint32_t,256>,4> values{};
        for (uint32_t i=0;i<256;++i) {
            uint32_t x=i;
            for (auto& slice:values) {
                for (int j=0;j<8;++j) x=(x>>1)^((x&1)?0xedb88320u:0u);
                slice[i]=x;
            }
        }
        return values;
    }();
    auto p=static_cast<const uint8_t*>(data);
    crc=~crc;
    while (length>=4) {
        uint32_t word;
        std::memcpy(&word,p,sizeof(word));
        word^=crc;
        crc=table[3][word&255]^table[2][(word>>8)&255]^table[1][(word>>16)&255]^table[0][word>>24];
        p+=4;
        length-=4;
    }
    while (length--) crc=(crc>>8)^table[0][(crc^*p++)&255];
    return ~crc;
}

struct Block {
    std::unique_ptr<uint8_t[]> raw{new uint8_t[blockSize]},packed{new uint8_t[blockSize]};
    uint32_t lengths[2]{},checksum{};
    uint32_t crc() const { return crc32(packed.get(),lengths[1],crc32(lengths,sizeof(lengths))); }
    size_t pos{};
    bool recording=true;
    bool fingerprint(size_t n,Fingerprints::value_type& hash) const {
        return BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,raw.get(),static_cast<ULONG>(n),
                          hash.data(),static_cast<ULONG>(hash.size()))>=0;
    }
    void remember(Fingerprints& blocks,size_t n) {
        // Keep the optimization bounded even for an unusually large file.
        // Invalidate the whole cache rather than accepting a partial match.
        if (!recording) return;
        if (blocks.size()>=4096 || !fingerprint(n,blocks.emplace_back())) {
            blocks.clear();
            recording=false;
        }
    }
};

class Output : private Block {
    std::ostream* file{};
    covers::Writer* artwork{};
    COMPRESSOR_HANDLE codec{};
    Fingerprints* saved{};
    const Fingerprints* compare{};
    size_t checked{};
public:
    Output(std::ostream& out,covers::Writer& writer,Fingerprints& blocks):file(&out),artwork(&writer),saved(&blocks) {
        check(CreateCompressor(algorithm,nullptr,&codec)!=FALSE);
        file->write(magic.data(),magic.size());
    }
    explicit Output(const Fingerprints& blocks):compare(&blocks) {}
    ~Output() { if (codec) CloseCompressor(codec); }
    bool complete() const {return compare?checked==compare->size():file->good();}
    std::string_view cover(Track& t) {
        if (compare) {
            check(!t.storedCover.length);
            return t.coverKey();
        }
        const auto key=artwork->keyFor(*file,t);
        check(file->good());
        return key;
    }
    void flush() {
        if (!pos) return;
        if (compare) {
            Fingerprints::value_type hash;
            check(checked<compare->size() && fingerprint(pos,hash) && hash==(*compare)[checked]);
            ++checked;
            pos=0;
            return;
        }
        remember(*saved,pos);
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
        file->write(reinterpret_cast<const char*>(lengths),sizeof(lengths));
        file->write(reinterpret_cast<const char*>(&checksum),sizeof(checksum));
        file->write(reinterpret_cast<const char*>(packed.get()),size);
        check(file->good());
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
    Fingerprints& blocks;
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
        remember(blocks,lengths[0]);
        pos=0;
    }
public:
    Input(std::istream& in,Fingerprints& cache):file(in),blocks(cache) {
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

// The low nibble holds the band count (3..12). Older headers have both
// filter bits clear, selecting the default fitted IIR without a migration.
constexpr uint8_t customCenters=0x80,cubicSpline=0x40,minimumPhase=0x10,cascade=0x20;
void writeCurve(Output& out,const Bands& curve) {
    const int filter=curve.mode==EqMode::minimumPhaseFir?minimumPhase:curve.mode==EqMode::cascade?cascade:0;
    out.value(static_cast<uint8_t>(curve.size() | filter | (curve.customFrequencies()?customCenters:0) |
                                   (curve.cubicSpline?cubicSpline:0)));
    for (int db:curve) {
        check(db>=-12 && db<=12);
        out.value(static_cast<int8_t>(db));
    }
    if (curve.customFrequencies())
        for (int i=0;i<curve.size();++i) out.value(static_cast<uint16_t>(curve.frequency(i)));
}
Bands readCurve(Input& in) {
    const auto header=in.value<uint8_t>();
    const int n=header & 0x0f;
    check(!(header&minimumPhase) || !(header&cascade));
    check(n>=Bands::minimum && n<=Bands::maximum);
    auto curve=Bands::flat(n);
    curve.cubicSpline=(header&cubicSpline)!=0;
    if (header&minimumPhase) curve.mode=EqMode::minimumPhaseFir;
    if (header&cascade) curve.mode=EqMode::cascade;
    for (int& db:curve) {
        db=in.value<int8_t>();
        check(db>=-12 && db<=12);
    }
    if (header & customCenters) {
        Bands::Frequencies hz{};
        for (int i=0;i<n;++i) hz[i]=in.value<uint16_t>();
        check(curve.setFrequencies(hz));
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
    const auto absolute=t.path.is_absolute() || t.remote()?fs::path{}:fs::absolute(t.path,ec);
    const auto& file=absolute.empty()?t.path:absolute;
    const auto& path=file.native();
    check(!ec && (t.remote()?navidrome::validReference(file):file.is_absolute()) && path.size()<=maxPath && path.find(L'\0')==path.npos && isAudio(file));
    const std::wstring_view last=prev && (prev->path.is_absolute() || prev->remote())?std::wstring_view(prev->path.native()):std::wstring_view{};
    const auto prefix=last.empty()?0:std::mismatch(path.begin(),path.end(),last.begin(),last.end()).first-path.begin();
    const uint8_t flags=(t.cached?cached:0) | (!key.empty()?coverKnown:0) |
        (t.unavailable?unavailable:0) | (t.level.measured()?measured:0) | (t.level.sampled?sampled:0) |
        (!t.part && !t.remote() && ((t.filenameTitle && t.title.empty()) || (!t.title.empty() && t.title==t.nameView()))?stemTitle:0) |
        (prev && t.artist==prev->artist?sameArtist:0) |
        (prev && key==prev->coverKey() && !prev->storedCover.length?sameKey:0);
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

// Revision 1 already has accurate AAC/FLAC durations, but a cached archive
// entry could mean an ID3-only probe, even for FLAC or MP4. Reuse the same
// cache revision field so the on-disk record layout stays compatible.
constexpr unsigned archiveTagRevision=2;
struct Revisions { bool levels,seek,archiveTags; uint32_t schema; };
void readTrack(Input& in,Track& t,const Track* prev,Revisions current) {
    auto flags=in.value<uint8_t>();
    const auto packed=in.value<uint16_t>();
    const auto prefix=static_cast<uint16_t>(packed & ~albumChange);
    const std::wstring_view last=prev?std::wstring_view(prev->path.native()):std::wstring_view{};
    check(prefix<=maxPath && prefix<=last.size() && (prev || !(flags&(sameArtist|sameKey))));
    t.path=in.path(last.substr(0,prefix));
    check((t.path.is_absolute() || (current.schema>=remoteSchema && !(flags&stemTitle) &&
           navidrome::validReference(t.path))) && isAudio(t.path));
    if (flags&stemTitle) t.useFilename();
    else t.title=in.text();
    t.artist=(flags&sameArtist)?prev->artist:in.text();
    if (packed&albumChange) {
        const auto known=in.value<uint8_t>();
        check(known<=1);
        if (known) t.setAlbum(in.text());
    } else if (prev) t.album=prev->album;
    if (flags&sameKey) t.coverId=prev->coverId;
    else {
        const auto n=in.value<uint8_t>();
        if (n) {
            check(n==64);
            std::string key(n,'\0');
            in.bytes(key.data(),n);
            check(covers::validKey(key));
            t.setCoverKey(std::move(key));
        }
    }
    auto& a=t.info;
    in.fields(t.duration,a.bytes,a.bitrate,a.sampleRate,a.channels,a.bits,t.modified,t.fileId);
    t.cached=(flags&cached)!=0;
    // A negative result is session-local. Reprobe old empty entries lazily.
    t.coverKnown=!t.coverKey().empty();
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

// The old "singles before this header" field was -1 or nonnegative.
// Older readers treat any negative value as an ordinary album at the end.
constexpr int defaultAlbumMarker=-2;
bool validPart(const cue::Part& part,const Track& track) {
    const auto [start,end]=part.range;
    return part.sheet.is_absolute() && (cue::isSheet(part.sheet) || samePath(part.sheet,track.path)) &&
           part.number>0 && part.number<=999 && std::isfinite(start) && start>=0 &&
           std::isfinite(end) && (!end || end>start) && start<=1.e10 && end<=1.e10;
}
void writeList(Output& out,Playlist& list,size_t presetCount,uint32_t version,
               int placement=-1) {
    // Schema 8 already stores a complete album and its filter. Interleave
    // hidden tracks without copying them or changing the playing queue.
    std::vector<Track*> stored;
    int current=list.current;
    if (!list.filteredOut.empty()) {
        check(version>=formatSchema && list.formats.active());
        const auto selected=list.valid(current)?&list.items[current]:nullptr;
        stored.reserve(list.items.size()+list.filteredOut.size());
        list.visitStored([&](Track& t) {
            if (&t==selected) current=static_cast<int>(stored.size());
            stored.push_back(&t);
        });
    }
    const auto count=stored.empty()?list.items.size():stored.size();
    auto at=[&](size_t i)->Track& {return stored.empty()?list.items[i]:*stored[i];};
    // Keep the normal record layout unchanged. Only customized tracks need a
    // path and a delay, and the text itself never belongs in the playlist.
    std::vector<uint32_t> customized;
    for (uint32_t i=0;i<count;++i)
        if (at(i).lyricSettings) customized.push_back(i);
    const bool bookmark=list.id>0 && list.valid(list.current) && list.resumeSeconds.has_value();
    const bool customOrder=list.sorting!=implicitOrder;
    const uint8_t flags=int(list.expanded) | (list.manualOrder<<1) | (list.folderName<<2) |
                        (!customized.empty()<<3) | (bookmark<<4) | (customOrder<<5) |
                        (list.savedPlayback.has_value()<<6) | (list.eqSource.has_value()<<7);
    out.fields(flags,current,placement);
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
    out.count(count);
    const Track* prev=nullptr;
    uint32_t parts=0;
    for (uint32_t i=0;i<count;++i) {
        auto& t=at(i);
        if (t.part) ++parts;
        writeTrack(out,t,prev,out.cover(t));
        prev=&t;
    }
    if (!customized.empty()) {
        out.count(customized.size());
        for (auto i:customized) {
            const auto& prefs=*at(i).lyricSettings;
            out.fields(i,prefs.delay);
            out.text(prefs.file.native(),maxPath);
        }
    }
    if (version>=cueSchema) {
        out.count(parts);
        for (uint32_t i=0;parts && i<count;++i) {
            const auto& t=at(i);
            if (!t.part) continue;
            check(validPart(*t.part,t));
            out.fields(i,t.part->number,t.part->range.start,t.part->range.end);
            out.text(t.part->sheet.native(),maxPath);
        }
    }
    if (version>=formatSchema) {
        check(!(list.formats.blocked&~ImportFilter::all));
        out.value(list.formats.blocked);
    }
    if (version>=sourceSchema) {
        out.value(uint8_t(list.formats.skipArchives));
        out.count(list.formats.blockedArchives.size());
        for (const auto& suffix:list.formats.blockedArchives) out.text(suffix,72);
        std::vector<uint32_t> shared;
        if (!list.folders.empty()) for (uint32_t i=0;i<count;++i)
            if (at(i).direct && list.linked(at(i).path)) shared.push_back(i);
        out.count(shared.size());
        for (auto index:shared) out.value(index);
    }
    if (version>=scanSchema) {
        out.count(list.archiveCache.size());
        for (const auto& [disk,state]:list.archiveCache) {
            out.text(disk.native(),maxPath);
            out.fields(state.file.modified,state.file.bytes);
            out.count(state.volumes.size(),4096);
            for (const auto& [path,stamp]:state.volumes) {
                out.text(path.filename().native(),maxPath);
                out.fields(stamp.modified,stamp.bytes);
            }
            out.count(state.unlisted.size());
            for (auto n:state.unlisted) out.value(n);
        }
        out.count(list.sheetStamps.size());
        for (const auto& [path,stamp]:list.sheetStamps) {
            out.text(path.native(),maxPath);
            out.fields(stamp.modified,stamp.bytes);
        }
    }
    if (version>=collectionSchema) out.text(list.catalogKey,64);
}
int readList(Input& in,Playlist& list,Revisions current,size_t presetCount) {
    uint8_t flags;
    int placement;
    in.fields(flags,list.current,placement);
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
    } else list.sorting=implicitOrder;
    if (flags&64) {
        auto& settings=list.savedPlayback.emplace();
        // MyMusic4 omits the per-album pitch byte when all saved albums have it off.
        settings.keepPitch=false;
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
    fs::path lastArchive;
    for (uint32_t i=0;i<count;++i) {
        auto& track=list.items.emplace_back();
        readTrack(in,track,i?&list.items[i-1]:nullptr,current);
        if (track.remote()) {
            track.access=TrackAccess::cacheOnly;
            track.coverKnown=true;
        } else if (archives::inside(track.path,&lastArchive)) {
            track.access=TrackAccess::cacheOnly;
            if (!current.archiveTags) track.cached=false;
            // Older lists recorded the package time on every member. Upgrade
            // that hint to a full file stamp on the next directory check.
            if (current.schema<scanSchema && track.modified && !track.unavailable)
                list.archiveCache.try_emplace(lastArchive,ArchiveState{{track.modified,UINT64_MAX}});
        } else if (track.modified) track.access=TrackAccess::sidecars;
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
    if (current.schema>=cueSchema) {
        for (auto n=in.count(count);n;--n) {
            uint32_t index;
            cue::Part part;
            in.fields(index,part.number,part.range.start,part.range.end);
            part.sheet=in.path();
            check(index<count && !list.items[index].remote() && !list.items[index].part && validPart(part,list.items[index]));
            list.items[index].part=std::make_shared<cue::Part>(std::move(part));
        }
    }
    if (current.schema>=formatSchema) {
        list.formats.blocked=in.value<uint32_t>();
        check(!(list.formats.blocked&~ImportFilter::all));
    }
    if (current.schema>=sourceSchema) {
        const auto skip=in.value<uint8_t>();
        check(skip<=1);
        list.formats.skipArchives=skip!=0;
        for (auto n=in.count(4096);n;--n) {
            auto suffix=in.text(72);
            check(!suffix.empty() && suffix.find_first_of(L"/\\:")==suffix.npos &&
                  list.formats.blockedArchives.insert(std::move(suffix)).second);
        }
        for (auto n=in.count(count);n;--n) {
            const auto i=in.value<uint32_t>();
            check(i<count && !list.items[i].direct);
            list.items[i].direct=true;
        }
    }
    if (current.schema>=scanSchema) {
        for (auto n=in.count();n;--n) {
            const auto disk=in.path();
            // A portable player may currently lack a handler for this format.
            check(disk.is_absolute() && disk.has_filename());
            auto [it,inserted]=list.archiveCache.try_emplace(disk);
            check(inserted);
            auto& state=it->second;
            in.fields(state.file.modified,state.file.bytes);
            check(state.file.modified!=0);
            for (auto v=in.count(4096);v;--v) {
                const auto filename=in.path();
                check(!filename.empty() && filename==filename.filename() && filename!=L"." &&
                      filename!=L".." && filename.native().find(L':')==std::wstring::npos);
                FileStamp stamp;
                in.fields(stamp.modified,stamp.bytes);
                check(state.volumes.emplace(disk.parent_path()/filename,stamp).second);
            }
            const auto types=in.count(static_cast<uint32_t>(state.unlisted.size()));
            for (uint32_t i=0;i<types;++i) state.unlisted[i]=in.count();
        }
        for (auto n=in.count();n;--n) {
            auto path=in.path();
            FileStamp stamp;
            in.fields(stamp.modified,stamp.bytes);
            check(stamp.modified && path.is_absolute() && cue::isSheet(path) &&
                  list.sheetStamps.emplace(std::move(path),stamp).second);
        }
    }
    if (current.schema>=collectionSchema) {
        list.catalogKey=in.text(64);
        check(list.catalogKey.empty() || (list.catalogKey.size()==64 &&
              list.catalogKey.find_first_not_of(L"0123456789abcdef")==std::wstring::npos));
    }
    for (auto& item:list.items) if (!list.linked(item.path)) item.direct=true;
    // Both natural and drag-sorted lists are already in display order. Do
    // not rebuild filename number keys on startup or disturb the selection.
    if (!list.valid(list.current)) {
        list.current=list.first();
        list.resumeSeconds.reset();
    }
    return placement;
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
Session readSession(Input& in,uint32_t version,uint8_t libraryFlags) {
    // Start with the same defaults as a new installation. Only overlay
    // fields present in this schema, including explicit zero/false values.
    Session s{};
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
    if (flags&32) {
        in.fields(e.width,e.dpi);
        check(e.width>0 && e.width<=20000 && e.dpi>=72 && e.dpi<=768);
        e.maximized=(flags&64)!=0;
        if (e.maximized) {
            in.fields(e.x,e.y,e.height);
            check(e.height>0 && e.height<=16000);
        }
    }
    if (version>=sidebarSchema) {
        const auto lyricFlags=in.value<uint8_t>();
        s.sideLyricSize=in.value<uint8_t>();
        s.sideLyricSpacing=in.value<uint8_t>();
        check(lyricFlags<=(version>=lyricModeSchema?3:1) &&
              s.sideLyricSize>=Session::minLyricSize && s.sideLyricSize<=Session::maxSideSize &&
              s.sideLyricSpacing<=Session::maxSideSpacing);
        s.lyricsPane=(lyricFlags&1)!=0;
        s.lyricsByLine=(lyricFlags&2)!=0;
        if (version>=mistSchema) {
            s.mistDensity=in.value<uint8_t>();
            s.mistSpeed=in.value<uint8_t>();
            check(s.mistDensity<=Session::maxMistDensity && s.mistSpeed<=Session::maxMistSpeed);
        }
        if (version>=fontSchema)
            for (auto& family:s.uiFonts.names) family=in.text(UiFonts::maxName);
        if (version>=lyricFolderSchema) {
            std::set<std::filesystem::path,PathLess> seen;
            for (auto n=in.count();n;--n) {
                auto folder=in.path();
                check(folder.is_absolute() && seen.insert(folder).second);
                s.lyricFolders.push_back(std::move(folder));
            }
        }
    }
    if (version>=displaySchema) {
        const auto display=in.value<uint8_t>();
        s.display.size=in.value<uint8_t>();
        s.display.spacing=in.value<uint8_t>();
        if (version>=heightSchema) s.display.height=in.value<uint8_t>();
        s.display.tip=static_cast<FilenameTip>(display&3);
        check(display<64 && s.display.valid() && (version>=compactSchema || !s.display.compactHeight()));
        s.display.fileInfo=(display&4)!=0;
        s.display.artist=(display&8)!=0;
        s.display.album=(display&16)!=0;
        s.display.cover=(display&32)!=0;
    }
    s.flatSpectrum=(libraryFlags&16)!=0;
    if (libraryFlags&4) {
        s.lyricSize=in.value<uint8_t>();
        check(s.lyricSize>=Session::minLyricSize && s.lyricSize<=Session::maxLyricSize);
    }
    if (libraryFlags&8) {
        for (int* width:{&s.spectrumWidth,&s.miniSpectrumWidth}) {
            *width=in.value<uint8_t>();
            check(*width>=spectrum::widthPercent.low && *width<=spectrum::widthPercent.high);
        }
    }
    if (libraryFlags&128) {
        s.coverSplit=in.value<float>();
        s.lyricSpacing=in.value<uint8_t>();
        check(s.coverSplit>=0 && s.coverSplit<1 && s.lyricSpacing<=Session::maxLyricSpacing);
    }
    return s;
}
}

static bool hasArchiveTags(const Library& lib) {
    // Keep ordinary playlists byte-for-byte compatible. Test each parent
    // directory at most once in a run of adjacent cached tracks.
    std::wstring_view lastFolder;
    auto archived=[&](const Track& t) {
        if (!t.cached) return false;
        const std::wstring_view name=t.path.native();
        const auto folder=name.substr(0,name.find_last_of(L"\\/")+1);
        if (folder==lastFolder) return false;
        lastFolder=folder;
        return archives::inside(t.path);
    };
    for (const auto& list:lib.groups) {
        for (const auto& t:list.items) if (archived(t)) return true;
        for (const auto& hidden:list.filteredOut) if (archived(hidden.track)) return true;
    }
    return false;
}

static bool serialize(Output& out,Library& lib) {
    const bool sidebar=lib.session.customSidebar();
    const auto version=lib.hasRemoteCollections()?collectionSchema:lib.hasRemote()?remoteSchema:
                       lib.hasScanCache()?scanSchema:lib.hasSourceOptions()?sourceSchema:
                       lib.session.display.compactHeight()?compactSchema:lib.session.display.height?heightSchema:
                       lib.session.display!=PlaylistDisplay{}?displaySchema:
                       lib.hasFormatFilters()?formatSchema:!lib.session.lyricFolders.empty()?lyricFolderSchema:lib.hasCue()?cueSchema:
                       lib.session.lyricsByLine?lyricModeSchema:lib.session.uiFonts.custom()?fontSchema:
                       lib.session.customMist()?mistSchema:sidebar?sidebarSchema:schema;
    out.fields(version,AudioLevel::revision,hasArchiveTags(lib)?archiveTagRevision:seekRevision);
    const bool customSize=lib.session.lyricSize!=Session::defaultLyricSize;
    const auto widths=spectrum::widthPercent;
    const bool customWidth=lib.session.spectrumWidth!=widths.initial || lib.session.miniSpectrumWidth!=widths.initial;
    // Only extend album records when a saved album uses pitch preservation.
    const bool savedPitch=lib.hasSavedPitch();
    const uint8_t flags=int(lib.recursive) | (lib.match.enabled<<1) | (customSize<<2) | (customWidth<<3)
                        | (lib.session.flatSpectrum<<4) | (lib.keepPitch<<5) | (savedPitch<<6) | (lib.session.customLayout()<<7);
    out.fields(flags,static_cast<uint8_t>(lib.mode),lib.rate,lib.volume,lib.theme,lib.match.reference);
    writeSession(out,lib.session);
    if (version>=sidebarSchema) {
        const auto& s=lib.session;
        check(s.sideLyricSize>=Session::minLyricSize && s.sideLyricSize<=Session::maxSideSize &&
              s.sideLyricSpacing>=0 && s.sideLyricSpacing<=Session::maxSideSpacing);
        const uint8_t lyricFlags=int(s.lyricsPane) | (s.lyricsByLine<<1);
        out.fields(lyricFlags,uint8_t(s.sideLyricSize),uint8_t(s.sideLyricSpacing));
        if (version>=mistSchema) {
            check(s.mistDensity>=0 && s.mistDensity<=Session::maxMistDensity &&
                  s.mistSpeed>=0 && s.mistSpeed<=Session::maxMistSpeed);
            out.fields(uint8_t(s.mistDensity),uint8_t(s.mistSpeed));
        }
        if (version>=fontSchema)
            for (const auto& family:s.uiFonts.names) out.text(family,UiFonts::maxName);
        if (version>=lyricFolderSchema) {
            out.count(s.lyricFolders.size());
            std::set<std::filesystem::path,PathLess> seen;
            for (const auto& folder:s.lyricFolders) {
                check(folder.is_absolute() && seen.insert(folder).second);
                out.text(folder.native(),maxPath);
            }
        }
    }
    if (version>=displaySchema) {
        const auto& d=lib.session.display;
        check(d.valid());
        out.fields(uint8_t(uint8_t(d.tip) | (d.fileInfo<<2) | (d.artist<<3) | (d.album<<4) | (d.cover<<5)),
                   uint8_t(d.size),uint8_t(d.spacing));
        if (version>=heightSchema) out.value(uint8_t(d.height));
    }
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
    if (lib.session.customLayout()) {
        const auto& s=lib.session;
        check(s.coverSplit>=0 && s.coverSplit<1 && s.lyricSpacing>=Session::minLyricSpacing &&
              s.lyricSpacing<=Session::maxLyricSpacing);
        out.fields(s.coverSplit,static_cast<uint8_t>(s.lyricSpacing));
    }
    writeCurve(out,lib.gains);
    out.value(lib.currentPreset()?lib.selectedPreset:-1);
    out.count(lib.userPresets.size());
    for (const auto& p:lib.userPresets) {
        out.text(p.name);
        writeCurve(out,p.gains);
    }
    // IDs are process-local. Store 1-based album ordinals, 0 for none.
    auto ordinal=[&](int id) {
        for (size_t i=0;i<lib.groups.size();++i)
            if (lib.groups[i].id==id) return static_cast<int>(i)+1;
        return 0;
    };
    out.fields(ordinal(lib.activeId),ordinal(lib.targetId));
    out.count(lib.groups.size());
    // Preserve the MyMusic4 record layout, including its now empty loose queue.
    Playlist empty;
    empty.sorting=implicitOrder;
    writeList(out,empty,lib.userPresets.size(),version);
    for (auto& group:lib.groups) {
        out.text(group.name);
        writeList(out,group,lib.userPresets.size(),version,group.id==lib.defaultId?defaultAlbumMarker:-1);
        if (savedPitch && group.savedPlayback) out.value(static_cast<uint8_t>(group.savedPlayback->keepPitch));
    }
    out.flush();
    return out.complete();
}

bool unchanged(Library& lib,const Fingerprints& blocks) try {
    if (blocks.empty()) return false;
    // Comparison stops at the first differing block, normally the session
    // header. No output file, compression or artwork migration is needed.
    Output out(blocks);
    return serialize(out,lib);
} catch (const Invalid&) { return false; }
  catch (const std::bad_alloc&) { return false; }

bool write(std::ostream& file,Library& lib,covers::Writer& artwork,Fingerprints& blocks) try {
    Output out(file,artwork,blocks);
    return serialize(out,lib);
} catch (const Invalid&) { return false; }
  catch (const std::bad_alloc&) { return false; }

bool read(std::istream& file,Library& lib,Fingerprints& blocks) try {
    Input in(file,blocks);
    const auto version=in.value<uint32_t>();
    check(version>=schema && version<=collectionSchema);
    const auto levels=in.value<unsigned>(),metadata=in.value<unsigned>();
    Revisions current{levels==AudioLevel::revision,metadata==seekRevision || metadata==archiveTagRevision,
                      metadata==archiveTagRevision,version};
    uint8_t flags,mode;
    in.fields(flags,mode,lib.rate,lib.volume,lib.theme,lib.match.reference);
    check(mode<modeNames.size());
    lib.keepPitch=(flags&32)!=0;
    lib.recursive=(flags&1)!=0;
    lib.match.enabled=(flags&2)!=0;
    if (!current.levels || lib.match.reference<0) lib.match.reference=0;
    lib.rate=std::clamp(lib.rate,minRate,maxRate);
    lib.volume=std::clamp(lib.volume,0.,1.);
    lib.setMode(static_cast<Mode>(mode));
    lib.session=readSession(in,version,flags);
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
    Playlist singles;
    singles.mode=lib.mode;
    readList(in,singles,current,lib.userPresets.size());
    size_t preceding=0;
    for (uint32_t i=0;i<count;++i) {
        auto& group=lib.create(in.text());
        int placement=readList(in,group,current,lib.userPresets.size());
        if ((flags&64) && group.savedPlayback) {
            const auto pitch=in.value<uint8_t>();
            check(pitch<=1);
            group.savedPlayback->keepPitch=pitch!=0;
        }
        if (placement==defaultAlbumMarker) lib.defaultId=group.id;
        if (placement==0) ++preceding;
    }
    // Resolve ordinals before inserting the migrated album. -1 selected the
    // loose queue in previous versions.
    auto id=[&](int ordinal) {
        check(ordinal>=-1 && ordinal<=static_cast<int>(count));
        return ordinal>0?lib.groups[ordinal-1].id:0;
    };
    lib.activeId=id(active);
    lib.targetId=id(target);
    lib.restoreSingles(std::move(singles),preceding);
    if (active==-1) lib.activeId=lib.defaultId;
    if (target==-1) lib.targetId=lib.defaultId;
    if (auto playing=lib.active()) playing->savedPlayback.reset();
    for (auto& list:lib.groups) if (list.formats.active()) {
        const auto changes=list.setFormats(list.formats);
        if (list.id==lib.activeId && changes.selectedFiltered) {
            lib.session.position=0;
            lib.session.playing=false;
            if (!list.size()) lib.activate(0);
        }
    }
    return in.finished();
} catch (const Invalid&) { return false; }
  catch (const std::bad_alloc&) { return false; }
}
