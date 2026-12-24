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

class Playlist {
public:
    int id{};
    std::wstring name;
    bool expanded = true;
    bool manualOrder{},folderName{};
    // Number of top-level songs before this header. -1 follows all singles.
    int singlesBefore=-1;
    std::vector<FolderSource> folders;
    std::set<std::filesystem::path,PathLess> excluded;
    std::vector<Track> items;
    int current = -1;
    Mode mode = Mode::order;

    int size() const { return static_cast<int>(items.size()); }
    bool valid(int index) const { return index >= 0 && index < size(); }
    int append(const Paths& paths);
    // Keep the selected track and return the new position of an optional second track.
    int sortByFilename(int target = -1);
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
    int lightTheme{}, darkTheme{4};
    int spectrumBands{spectrum::initial};
    spectrum::Style spectrumStyle{spectrum::Style::prism};
    bool showSpectrum{true},showLyrics{true};
    int spectrumHeight{spectrum::mainHeight.initial};
    int miniSpectrumHeight{spectrum::miniHeight.initial};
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
    int theme{};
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
    Track* current();
    void remove(int id);
    void clear();
    void setMode(Mode value);
    std::vector<Row> rows(bool foldGroups=false) const;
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
    std::filesystem::path legacyFile_,backupFile_,coverFile_,protectedFile_;
    FileStamp coverStamp_{};
    bool hasInline_{};
};
