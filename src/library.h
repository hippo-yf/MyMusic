#pragma once
#include "sound.h"
#include "cue.h"
#include "spectrum.h"
#include "levels.h"
#include "playlist_binary.h"
#include "ui_fonts.h"
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <set>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

using Paths = std::vector<std::filesystem::path>;
using ImageBytes = std::vector<unsigned char>;
struct PathLess {
    bool operator()(const std::filesystem::path& a,const std::filesystem::path& b) const;
};
bool samePath(const std::filesystem::path& a,const std::filesystem::path& b);
struct ImportFilter {
    // Each position is a persistent bit in the playlist. Append new types
    // at the end so old exclusions never change meaning.
    static constexpr std::wstring_view extensions[]{
        L".mp3",L".aac",L".wma",L".flac",L".ape",L".wav",L".aif",L".aiff",
        L".m4a",L".m4b",L".ogg",L".oga",L".opus",L".dsf",L".dff",L".cue"
    };
    static constexpr uint32_t all=(1u<<std::size(extensions))-1;
    static constexpr uint32_t sheet=1u<<15;
    using Counts=std::array<uint32_t,std::size(extensions)>;
    uint32_t blocked{};
    static uint32_t type(const std::filesystem::path& path);
    bool allows(const std::filesystem::path& path) const {return (type(path)&~blocked)!=0;}
    bool allows(const std::filesystem::path& path,const cue::Part& part) const {
        return allows(path) && (!(blocked&sheet) || !cue::isSheet(part.sheet));
    }
};
bool isAudio(const std::filesystem::path& path);
Paths collectAudio(const Paths& input, bool recursive = true, std::stop_token stop = {});

enum class Mode { order, loop, repeat, shuffle, reverse };
inline constexpr std::array modeNames{L"顺序播放", L"专辑循环", L"单曲循环", L"随机播放", L"逆序播放"};

// Menu order. The playlist format keeps its own stable field codes.
enum class SortField : uint8_t { filename, chapter, bytes, modified, artist, album, duration, random };
inline constexpr std::array sortNames{L"文件名（字符）",L"文件名（数字章节）",L"文件大小",L"修改时间",L"艺术家",L"专辑名",L"时长",L"随机"};
struct TrackSort {
    constexpr TrackSort(SortField key=SortField::chapter,bool reverse=false)
        :field(key),descending(key!=SortField::random && reverse) {}
    SortField field;
    bool descending;
    bool operator==(const TrackSort&) const = default;
    bool metadata() const { return field>=SortField::bytes && field<=SortField::duration; }
};

struct AudioInfo {
    uintmax_t bytes{};
    unsigned long bitrate{}, sampleRate{}, channels{}, bits{};
};

struct FileStamp {
    uint64_t modified{}, bytes{};
    bool operator==(const FileStamp&) const = default;
};

struct CoverRef {
    int64_t offset{};
    size_t length{};
};

struct LyricSettings {
    std::filesystem::path file;
    int delay{}; // Positive values display lyrics later, in milliseconds.
};

struct Track {
    std::filesystem::path path;
    std::wstring title;
    std::wstring artist;
    double duration{};
    AudioInfo info{};
    uint64_t modified{};
    AudioLevel level{};
    bool requested{}, cached{}, coverKnown{}, unavailable{}, levelFailed{}, filenameTitle{};
    // Adjacent tracks commonly share the same cover. Keep the same immutable
    // key when decoding a run of references in the portable playlist.
    std::shared_ptr<const std::string> coverId;
    const std::string& coverKey() const {
        static const std::string empty;
        return coverId?*coverId:empty;
    }
    void setCoverKey(std::string key,const Track* previous=nullptr);
    uint64_t fileId{};
    CoverRef storedCover{};
    std::shared_ptr<const LyricSettings> lyricSettings;
    std::shared_ptr<const cue::Part> part;
    unsigned trackNumber() const {return part?part->number:0;}
    AudioRange range() const {return part?part->range:AudioRange{};}
    double partDuration(double full) const {
        if (!part) return full;
        const auto [start,end]=range();
        const auto limit=end>0 && (full<=0 || end<full)?end:full;
        return limit>start?limit-start:0.;
    }
    void assignPart(const cue::Song& song);
    // Null means an old cache without album metadata. A known empty tag is
    // distinct, so a file without an album is never scanned on every launch.
    std::shared_ptr<const std::wstring> album;
    bool hasAlbum() const { return album && !album->empty(); }
    void setAlbum(std::wstring name,const Track* previous=nullptr);
    bool updateStamp(FileStamp stamp);
    std::wstring_view nameView() const {
        if (part || path.empty()) return title;
        std::wstring_view name=path.native();
        name.remove_prefix(name.find_last_of(L"\\/")+1);
        const auto dot=name.rfind(L'.');
        return dot && name!=L".."?name.substr(0,dot):name;
    }
    std::wstring displayName() const {return std::wstring(nameView());}
    // Preserve the distinction between an empty tag and a title derived
    // from the path, without allocating a second copy of every filename.
    std::wstring_view titleView() const {
        if (filenameTitle && title.empty()) return nameView();
        return title;
    }
    void useFilename() {
        std::wstring{}.swap(title);
        filenameTitle=true;
    }
    void setTitle(std::wstring value) {
        if (!part && !value.empty() && value==nameView()) useFilename();
        else { title=std::move(value); filenameTitle=false; }
    }
};

FileStamp fileStamp(const std::filesystem::path& path);
struct FolderSource {
    std::filesystem::path root;
    bool recursive{};
    uint64_t fileId{};
    bool contains(const std::filesystem::path& path) const;
};
struct SourceName {
    std::filesystem::path path;
    uint64_t fileId{};
};
struct Snapshot {
    int id{};
    bool manual{};
    int inaccessible{};
    bool archiveLibraryMissing{},skippedMembers{};
    std::set<std::filesystem::path,PathLess> unreadableArchives;
    std::vector<FolderSource> scanned;
    std::map<std::filesystem::path,SourceName,PathLess> names;
    std::set<std::filesystem::path,PathLess> deleted;
    using FileMap=std::map<std::filesystem::path,FileStamp,PathLess>;
    FileMap files;
    std::set<std::filesystem::path,PathLess> sheets;
    std::map<std::filesystem::path,cue::Songs,PathLess> parts;
    void readCues(std::stop_token stop={},FileMap* withoutSheet=nullptr,ImportFilter filter={});
    void scanFolder(const std::filesystem::path& root,bool recursive,std::stop_token stop);
    void checkSingle(const std::filesystem::path& file);
};

struct Changes {
    int added{}, updated{}, removed{};
    bool availability{},renamed{},identity{},selectedRenamed{},selectedFiltered{};
    explicit operator bool() const { return added || updated || removed || availability || renamed || identity; }
};

struct PlaybackSettings {
    double rate=1.;
    Bands gains{};
    int selectedPreset=-1;
    bool keepPitch=true;
    bool operator==(const PlaybackSettings&) const = default;
};

class Playlist {
public:
    int id{};
    std::wstring name;
    bool expanded = true;
    bool manualOrder{},folderName{};
    TrackSort sorting{};
    ImportFilter formats;
    std::vector<FolderSource> folders;
    std::set<std::filesystem::path,PathLess> excluded;
    std::vector<Track> items;
    // Only items participates in playback, counts, search and sorting.
    // Keep filtered tracks once, with their position among visible tracks.
    struct FilteredTrack {int before; Track track;};
    std::vector<FilteredTrack> filteredOut;
    int current = -1;
    // Belongs to the track at current. Zero is a real bookmark, distinct
    // from an unplayed or finished album which starts at first().
    std::optional<double> resumeSeconds;
    // Inactive albums retain their own curve, even if a shared preset is
    // later edited or deleted. The active settings live in Library.
    std::optional<PlaybackSettings> savedPlayback;
    // Original control points for a reversible band-count preview.
    std::optional<Bands> eqSource;
    Mode mode = Mode::order;

    int size() const { return static_cast<int>(items.size()); }
    bool hasSources() const { return !items.empty() || !filteredOut.empty() || !folders.empty(); }
    bool valid(int index) const { return index >= 0 && index < size(); }
    bool needsDetails(const Track& item,bool showInfo=false) const {
        const bool needAlbum=showInfo || (!manualOrder && sorting.field==SortField::album);
        return !item.unavailable && (!item.cached || (needAlbum && !item.album));
    }
    int append(const Paths& paths);
    int appendCue(const cue::Songs& songs);
    bool conflictsWithImage(const Track& track) const;
    bool accepts(const Track& track) const {
        return !formats.blocked || (track.part?formats.allows(track.path,*track.part):formats.allows(track.path));
    }
    Changes setFormats(ImportFilter filter);
    ImportFilter::Counts fileCounts() const;
    bool hasFilteredFiles() const;
    template<class F> void visitStored(F visit) {
        int i=0;
        for (auto& hidden:filteredOut) {
            while (i<size() && i<hidden.before) visit(items[i++]);
            visit(hidden.track);
        }
        while (i<size()) visit(items[i++]);
    }
    // Keep the selected track and return the new position of an optional second track.
    int sortBy(TrackSort order,int target=-1);
    int sortByFilename(int target=-1) { return sortBy({},target); }
    void select(int index);
    Track remove(int index,bool reordering=false);
    void clear();
    void setMode(Mode next);
    bool advance(int direction, bool automatic = false);
    void addFolder(std::filesystem::path root,bool recursive);
    bool linked(const std::filesystem::path& path) const;
    Changes reconcile(const Snapshot& snapshot);
    int first() const { return items.empty() ? -1 : mode == Mode::reverse ? size()-1 : 0; }
private:
    friend class Library;
    // Linked files discovered while their format was disabled need no Track.
    ImportFilter::Counts unlistedFiles_{};
    // Hidden slots preserve an existing filename order until a new sort,
    // insertion or rename changes the order relative to those slots.
    bool canRestoreOrder_{};
    void refreshNames(const Snapshot& snapshot,Changes& changes);
    int applyOrder(int target=-1);
    std::vector<int> bag_, history_, forward_;
    void resetShuffle();
};

struct Row {
    int group{}, track{-1};
    bool operator==(const Row&) const = default;
};

// A search is a temporary view. All Row indices still refer to the original
// queues, and folding a search result never changes a saved album.
struct PlaylistFilter {
    std::wstring query;
    std::set<int> collapsed;
    std::map<int,int> counts;
    int total{};
    bool active() const { return !query.empty(); }
    bool expanded(const Playlist& list) const {
        return !active() ? list.expanded : !collapsed.contains(list.id);
    }
};

// Group 0 is an insertion gap between albums. Tracks always belong to an album.
struct DropSlot {
    int group{}, index=-1;
    bool valid() const { return index>=0; }
};

struct UserPreset {
    std::wstring name;
    Bands gains{};
    bool operator==(const UserPreset&) const = default;
};

struct Session {
    int x{},y{},width{},height{},dpi{96},miniX{},miniY{};
    bool maximized{},mini{},pinned{},playing{};
    // Keep the two-pane restore bounds independent of the player and mini windows.
    struct ExpandedWindow {
        int width{},dpi{96};
        bool maximized{};
        int x{},y{},height{};
    } expanded;
    bool playlistHidden() const { return expanded.width>0; }
    double position{},lastVolume{.65};
    static constexpr float defaultSplit=.45f;
    float split{defaultSplit},scroll{};
    std::filesystem::path directory;
    Paths lyricFolders;
    static constexpr int defaultLightTheme=1; // 湖水蓝
    static constexpr int defaultDarkTheme=11; // 石墨黑
    static constexpr int defaultTheme=defaultLightTheme;
    int lightTheme{defaultLightTheme}, darkTheme{defaultDarkTheme};
    UiFonts uiFonts;
    int spectrumBands{spectrum::initial};
    spectrum::Style spectrumStyle{spectrum::Style::mirror};
    bool showSpectrum{true},showLyrics{true},flatSpectrum{};
    static constexpr int minLyricSize=12,defaultLyricSize=16,maxLyricSize=30;
    static constexpr int minLyricSpacing=0,defaultLyricSpacing=4,maxLyricSpacing=20;
    int lyricSize{defaultLyricSize},lyricSpacing{defaultLyricSpacing};
    bool lyricsPane{},lyricsByLine{};
    static constexpr int defaultSideSize=22,maxSideSize=64,defaultSideSpacing=12,maxSideSpacing=48;
    int sideLyricSize{defaultSideSize},sideLyricSpacing{defaultSideSpacing};
    static constexpr int defaultMistDensity=70,maxMistDensity=100,mistDensityStep=5;
    static constexpr int defaultMistSpeed=30,maxMistSpeed=50; // tenths of normal speed
    int mistDensity{defaultMistDensity},mistSpeed{defaultMistSpeed};
    bool customMist() const {return mistDensity!=defaultMistDensity || mistSpeed!=defaultMistSpeed;}
    int& lyricSetting(bool side,bool spacing) {
        return side?(spacing?sideLyricSpacing:sideLyricSize):(spacing?lyricSpacing:lyricSize);
    }
    static constexpr int lyricLimit(bool side,bool spacing) {
        return side?(spacing?maxSideSpacing:maxSideSize):(spacing?maxLyricSpacing:maxLyricSize);
    }
    bool customSidebar() const {
        return lyricsPane || sideLyricSize!=defaultSideSize || sideLyricSpacing!=defaultSideSpacing || customMist();
    }
    float coverSplit{}; // Bottom edge as a fraction of the client height, zero for automatic layout.
    bool customLayout() const { return coverSplit!=0 || lyricSpacing!=defaultLyricSpacing; }
    int spectrumHeight{spectrum::mainHeight.initial};
    int miniSpectrumHeight{spectrum::miniHeight.initial};
    int spectrumWidth{spectrum::widthPercent.initial},miniSpectrumWidth{spectrum::widthPercent.initial};
};

class Library {
public:
    std::vector<Playlist> groups;
    // The default album keeps its identity through a rename or reorder.
    int activeId{}, targetId{}, defaultId{};
    Mode mode = Mode::order;
    double rate = 1., volume = .65;
    bool keepPitch=true;
    VolumeMatch match;
    int theme{Session::defaultTheme};
    bool recursive = true;
    Bands gains{}; // Live EQ, independent of the last saved value of a preset.
    std::vector<UserPreset> userPresets;
    int selectedPreset=-1;
    const UserPreset* currentPreset() const;
    bool presetNameAvailable(const std::wstring& name,int except=-1) const;
    Session session;

    Playlist& create(std::wstring name);
    // Only committed file imports and drops may create the default album.
    Playlist& defaultAlbum();
    // An empty row means the requested file is new to the library.
    using OpenMatches=std::map<std::filesystem::path,Row,PathLess>;
    OpenMatches matchOpenFiles(const Paths& paths) const;
    void restoreSingles(Playlist singles,size_t preceding);
    Playlist* find(int id);
    Playlist* active() { return find(activeId); }
    void activate(int id);
    std::optional<Bands>& eqSource();
    Track* current();
    void remove(int id);
    void clearAlbum(int id);
    void clear();
    void setMode(Mode value);
    std::vector<Row> rows(bool foldGroups=false,PlaylistFilter* filter=nullptr) const;
    Row move(Row source,DropSlot slot);
    void removeTrack(Row row);
    Changes reconcile(const Snapshot& snapshot);
    ImageBytes coverFor(const Track& track) const;
    bool hasSavedPitch() const;
    bool hasCue() const;
    bool hasFormatFilters() const;
    bool hasInlineCovers() const { return hasInline_; }
    bool load(const std::filesystem::path& file);
    bool save(const std::filesystem::path& file,bool keepRecovery=false);
private:
    Playlist& insertDefault(Playlist list,size_t preceding);
    void releaseAlbumData(int id);
    std::set<std::string> removedCovers_;
    bool loadText(std::istream& in,const std::filesystem::path& file);
    enum class PlaylistEncoding { original, customCenters, spline, flatSpectrum, eqFilter, pitch, playerLayout, sidebar, mist, fonts, assOrFastMist, lineLyrics, cueTracks, lyricFolders, albumFormats };
    PlaylistEncoding playlistEncoding() const;
    int nextId_ = 1;
    std::optional<Bands> initialEqSource_;
    std::filesystem::path legacyFile_,backupFile_,coverFile_,protectedFile_;
    FileStamp coverStamp_{};
    playlist_file::Fingerprints savedBlocks_;
    bool hasInline_{};
    std::optional<PlaylistEncoding> loadedEncoding_;
};
