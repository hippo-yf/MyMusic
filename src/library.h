#pragma once
#include "sound.h"
#include "spectrum.h"
#include "levels.h"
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
    bool requested{};
    AudioInfo info{};
    uint64_t modified{};
    bool cached{}, coverKnown{}, unavailable{};
    std::string coverKey;
    AudioLevel level{};
    bool levelFailed{};
    uint64_t fileId{};
    CoverRef storedCover{};
    std::shared_ptr<const LyricSettings> lyricSettings;
    // Null means an old cache without album metadata. A known empty tag is
    // distinct, so a file without an album is never scanned on every launch.
    std::shared_ptr<const std::wstring> album;
    bool hasAlbum() const { return album && !album->empty(); }
    void setAlbum(std::wstring name,const Track* previous=nullptr);
    bool updateStamp(FileStamp stamp);
    std::wstring displayName() const {return path.empty()?title:path.stem().wstring();}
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
    std::vector<FolderSource> scanned;
    std::map<std::filesystem::path,SourceName,PathLess> names;
    std::set<std::filesystem::path,PathLess> deleted;
    std::map<std::filesystem::path,FileStamp,PathLess> files;
    void scanFolder(const std::filesystem::path& root,bool recursive,std::stop_token stop);
    void checkSingle(const std::filesystem::path& file);
};

struct Changes {
    int added{}, updated{}, removed{};
    bool availability{},renamed{},identity{},selectedRenamed{};
    explicit operator bool() const { return added || updated || removed || availability || renamed || identity; }
};

struct PlaybackSettings {
    double rate=1.;
    Bands gains{};
    int selectedPreset=-1;
    bool operator==(const PlaybackSettings&) const = default;
};

class Playlist {
public:
    int id{};
    std::wstring name;
    bool expanded = true;
    bool manualOrder{},folderName{};
    TrackSort sorting{};
    // Number of top-level songs before this header. -1 follows all singles.
    int singlesBefore=-1;
    std::vector<FolderSource> folders;
    std::set<std::filesystem::path,PathLess> excluded;
    std::vector<Track> items;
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
    bool valid(int index) const { return index >= 0 && index < size(); }
    bool needsDetails(const Track& item,bool showInfo=false) const {
        const bool needAlbum=showInfo || (!manualOrder && sorting.field==SortField::album);
        return !item.unavailable && (!item.cached || (needAlbum && !item.album));
    }
    int append(const Paths& paths);
    // Keep the selected track and return the new position of an optional second track.
    int sortBy(TrackSort order,int target=-1);
    int sortByFilename(int target=-1) { return sortBy({},target); }
    void select(int index);
    Track remove(int index);
    void clear();
    void setMode(Mode next);
    bool advance(int direction, bool automatic = false);
    void addFolder(std::filesystem::path root,bool recursive);
    bool linked(const std::filesystem::path& path) const;
    Changes reconcile(const Snapshot& snapshot);
    int first() const { return items.empty() ? -1 : mode == Mode::reverse ? size()-1 : 0; }
private:
    friend class Library;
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

// An insertion gap in the top-level rows (group 0) or a named collection.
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
    float split{.45f},scroll{};
    std::filesystem::path directory;
    static constexpr int defaultTheme=11; // 石墨黑, using the saved palette index
    int lightTheme{}, darkTheme{defaultTheme};
    int spectrumBands{spectrum::initial};
    spectrum::Style spectrumStyle{spectrum::Style::mirror};
    bool showSpectrum{true},showLyrics{true};
    static constexpr int minLyricSize=12,defaultLyricSize=16,maxLyricSize=24;
    int lyricSize{defaultLyricSize};
    int spectrumHeight{spectrum::mainHeight.initial};
    int miniSpectrumHeight{spectrum::miniHeight.initial};
    int spectrumWidth{spectrum::widthPercent.initial},miniSpectrumWidth{spectrum::widthPercent.initial};
};

class Library {
public:
    // Zero means no active playback, positive IDs identify named collections.
    static constexpr int singlesId=-1;
    Library();
    Playlist singles;
    std::vector<Playlist> groups;
    // Selecting or collapsing a header never changes playback.
    int activeId{}, targetId{};
    Mode mode = Mode::order;
    double rate = 1., volume = .65;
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
    Playlist* find(int id);
    Playlist* active() { return find(activeId); }
    void activate(int id);
    std::optional<Bands>& eqSource();
    Track* current();
    void remove(int id);
    void clear();
    void setMode(Mode value);
    std::vector<Row> rows(bool foldGroups=false,PlaylistFilter* filter=nullptr) const;
    Row move(Row source,DropSlot slot);
    void removeTrack(Row row);
    Changes reconcile(const Snapshot& snapshot);
    ImageBytes coverFor(const Track& track) const;
    bool hasInlineCovers() const { return hasInline_; }
    bool load(const std::filesystem::path& file);
    bool save(const std::filesystem::path& file);
private:
    void singleRemoved(int index);
    bool loadText(std::istream& in,const std::filesystem::path& file);
    int nextId_ = 1;
    std::optional<Bands> initialEqSource_;
    std::filesystem::path legacyFile_,backupFile_,coverFile_,protectedFile_;
    FileStamp coverStamp_{};
    bool hasInline_{};
};
