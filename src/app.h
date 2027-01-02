#pragma once
#include "graphics.h"
#include "hotkeys.h"
#include "imports.h"
#include "player.h"
#include "monitor.h"
#include "meter.h"
#include "updates.h"
#include <chrono>
#include <deque>
#include <optional>

LRESULT CALLBACK playerWindowProc(HWND,UINT,WPARAM,LPARAM);

enum class Control {
    none, sound, mute, volume, matchVolume, splitter, coverGrip, seek, spectrumToggle, lyricToggle, visualizer, mode, previous, play, next, speed,
    search, searchClear, searchBox, add, newGroup, clearAll, about, theme, appearance, equalizer, details, playlist, pin, mini, minimize, maximize, close,
    listTab, lyricsTab,
    lyricMenu, lyric, scrollbar, locateTrack, row, remove, group, groupPlay, groupSort, groupMore, groupAdd,
    panelBody, dismiss, rateSlider, ratePreset, keepPitch, spectrumSlider, spectrumHeight, spectrumWidth, spectrumPreset, spectrumStyle, spectrumShape,
    band, eqCount, eqFrequency, eqSliders, eqCurve, eqInterpolation, eqFilter, eqPoint, eqInsert, eqLeft, eqRight,
    eqPreset, eqUser, eqPrev, eqNext, eqRename, eqDelete, eqSaveAs, eqSave,
    color, themePage, fontPage, fontChinese, fontEnglish, fontScroll, fontDefaults, fontSearch, fontClear,
    hotkeyField, hotkeySwitch, hotkeyReset, hotkeyDefaults, listSetting,
    choice, sortAsc, sortDesc, lyricSize, lyricSpacing, lyricTiming, lyricMode, mistDensity, mistSpeed,
    projectLink, checkUpdate, accept, cancel, retrySave, saveCopy, recursive, browseUp, browsePath,
    browseEntry, browseInto, browsePlace, browseScroll, browseCurrent, infoLine,
    addLyricFolder, lyricFolderRow, lyricFolderUp, lyricFolderDown, removeLyricFolder, formatChoice,
    sourceAdd, sourceEdit, sourceRemove, sourceRecursive, formatScroll,
    navOpen, navLocal, navSettings, navConnect, navRemember, navForget, navField,
    navBack, navReload, navSection, navPage, navClear, navSelect, navClearSelection
};
enum class Panel { none, rate, eq, colors, fonts, volume, spectrum, hotkeys, listSettings, commands, confirm, info, about, edit, picker, formats };
inline constexpr std::array sortIcons{Icon::letter,Icon::number,Icon::fileSize,Icon::calendar,Icon::artist,Icon::album,Icon::clock,Icon::shuffle};
static_assert(sortIcons.size()==sortNames.size());
std::wstring sortLabel(TrackSort order);
enum class Action { start, details, sortNumbers, sortAlbum, refreshAlbum, filterFormats, remove, add, create, rename, empty, erase, clear, folderChoice, changeMode,
                    togglePin, togglePlaylist, toggleMini, minimize, maximize, close, exitPlayer, savePreset, newPreset, renamePreset, deletePreset, discardExit,
                    chooseLyrics, automaticLyrics, reloadLyrics, lyricFolders, lyricSize, lyricSpacing, lyricTiming, lyricMode, mistDensity, mistSpeed };
struct Option { std::wstring label; Action action; bool checked{},danger{}; };
struct Popup {
    static constexpr float sortHeader=42;
    Row row{};
    Point anchor{};
    std::filesystem::path trackPath;
    unsigned trackNumber{};
    bool matches(const Track& t) const {return trackNumber==t.trackNumber() && samePath(trackPath,t.path);}
    bool matchesCurrent(Library& library) const {
        const auto track=library.current();
        return row.group==library.activeId && track && matches(*track);
    }
    std::vector<Option> options;
    int highlight=-1;
    Action action{};
    std::wstring title, message;
    Paths dropped;
    ImportFilter formats;
    ImportFilter::Counts formatCounts{};
    bool showFormatFocus{};
    std::map<std::wstring,uint32_t> archiveCounts;
    std::vector<AlbumSource> sources;
    std::vector<FolderTotals> folderTotals;
    cue::Songs sourceParts;
    bool sourcesEdited{},sourceRecursive{},previewPending{},savePending{};
    int replaceSource=-1;
    float sourceScroll{},formatScroll{},formatGrab{};
    Point formatSize() const;
    bool descending{};
    struct PresetTarget {
        int album{},index{};
        std::wstring name;
        Bands gains;
    };
    std::optional<PresetTarget> preset;
    bool presetDialog() const {
        return action==Action::newPreset || action==Action::renamePreset || action==Action::deletePreset;
    }
};
struct CatalogView {
    enum Field { address, user, secret, search, pageNumber };
    navidrome::Connection connection;
    navidrome::Location location;
    std::vector<navidrome::Location> history;
    navidrome::Page page;
    std::set<int> selected;
    // Paging keeps only checked entries from other pages in this directory.
    std::map<int,std::vector<navidrome::Entry>> otherPages;
    int anchor=-1;
    std::wstring notice;
    int field=-1;
    int importing=-1,importTotal{};
    bool settings{},remember{},saved{},loading{};
    float localScroll{};
    bool selectable() const {return !page.rows.empty();}
    size_t selectedCount() const {
        size_t count=selected.size();
        for (const auto& pageSelection:otherPages) count+=pageSelection.second.size();
        return count;
    }
};
struct Picker {
    enum class Mode { music, lyricFile, lyricFolders, addFolder, albumSource };
    Mode mode=Mode::music;
    Paths lyricFolders;
    bool managing() const {return mode==Mode::lyricFolders;}
    float stride(Rect list) const {return managing() && list.width()<300?50.f:rowHeight;}
    bool adding() const {return mode==Mode::addFolder;}
    bool sourcePicker() const {return mode==Mode::albumSource;}
    bool singleFile() const {return mode==Mode::lyricFile;}
    static constexpr float rowHeight=35;
    int destination{},anchor=-1,cursor=-1;
    bool loading{},recursive{};
    float scroll{},grab{};
    std::filesystem::path folder;
    std::vector<BrowserEntry> entries,places;
    std::optional<CatalogView> catalog;
    std::set<int> selected;
    std::wstring warning;
    float range(Rect list) const;
    Rect thumb(Rect list) const;
};

struct Hit {
    Control control = Control::none;
    int index = -1;
    bool operator==(const Hit&) const = default;
};

struct EqEdit {
    int index,album;
    Bands before;
    std::optional<Bands> source;
    bool invalid{};
};

struct EqGesture {
    EqEdit start;
    Bands base;
    Point origin,grab;
    bool moved{},outside{};
};

struct InfoText {
    struct Line {
        Rect bounds;
        Color ink;
        UINT32 start,length;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    };
    std::vector<Line> lines;
    std::wstring text;
    Rect viewport{};
    float scroll{},limit{};
    UINT32 anchor{},caret{};
    UINT32 position(Point point) const;
    std::wstring_view selection() const;
};

struct DropTarget {
    DropSlot slot;
    int header=-1;
    float line=-1;
    bool topBar{};
};
struct ListDrag {
    Point origin{};
    Row source{};
    DropTarget target{};
    std::optional<float> initialDropY;
    float scroll{};
    float scrollSpeed{};
    std::chrono::steady_clock::time_point lastScroll{};
    bool active() const {return source.group!=0;}
};

struct Theme {
    const wchar_t* name;
    Color accent, hot, light, top, bottom, paper, ink, secondary, rail, hover;
    CoverPalette landscape;
    constexpr bool dark() const { return paper<0x808080; }
    constexpr Color error() const { return dark()?0xFF92A1:0xBC4054; }
};
inline constexpr Theme themes[] = {
    {L"鸢尾紫",0x6055DA,0x5046C8,0xEFEEFF,0xF0F1FC,0xF8F8FD,0xFFFFFF,0x21223B,0x6E728C,0xDBDDEC,0xF5F5FA,
     {0x6567D6,0xFCB8BE,0xFFD1A9,0xFFF6D0,0xD494B6,0x685EAC,0x273277,0x111649}},
    {L"湖水蓝",0x216EC2,0x125999,0xE4F1FF,0xE6F3FF,0xF5FAFF,0xFFFFFF,0x172D46,0x5A718A,0xCCDFF2,0xF1F7FF,
     {0x3C83CC,0xA7DDFC,0xFFE6BB,0xFFFBE5,0x82B8DC,0x4380B9,0x17497C,0x0C2754}},
    {L"松石绿",0x087F72,0x05675B,0xDFF5EF,0xE2F5EE,0xF4FBF8,0xFFFFFF,0x193833,0x58736E,0xCAE1DB,0xEFF8F4,
     {0x298D9B,0xBAE6D5,0xFFE1A4,0xFFFADD,0x85C8B8,0x35958E,0x115464,0x07353E}},
    {L"落日橙",0xC3532B,0xA04325,0xFCEBE3,0xFDEEE6,0xFFFAF6,0xFFFEFC,0x42291E,0x826859,0xECDACD,0xFCF4EE,
     {0xBF554D,0xFFAB72,0xFFD394,0xFFF3D0,0xE39164,0xB05038,0x752E2D,0x3E1724}},
    {L"深夜蓝",0x9790FF,0xADA7FF,0x333352,0x202338,0x191C2D,0x151827,0xF2F3FF,0xACB1C9,0x404660,0x24283C,
     {0x181B4B,0x807AD3,0xF8AED9,0xECE8FF,0x756CB0,0x434489,0x232858,0x0A112F}},
    {L"樱花粉",0xBD4772,0xA93760,0xFCE5EE,0xFDEBF2,0xFFF9FC,0xFFFDFE,0x432231,0x895E73,0xEDD1DE,0xFBF1F6,
     {0xB45594,0xFFBAD0,0xFFD8B9,0xFFF2DC,0xE299B5,0xAC547E,0x693361,0x321735}},
    {L"青瓷",0x33764A,0x266338,0xE3F2DE,0xEAF4E1,0xFAFCF5,0xFFFFFC,0x203A24,0x61775F,0xD8E7CD,0xF1F6EC,
     {0x78A885,0xD7E9C5,0xFFE2A2,0xFFFAD6,0xA7BF90,0x598C64,0x265647,0x102F31}},
    {L"琥珀",0x9B660A,0x885606,0xF9EDCE,0xFFF2D9,0xFFFCF4,0xFFFEFA,0x392E1E,0x806F53,0xECDFC0,0xFAF5E9,
     {0xBA7525,0xF5C66C,0xFFE6A8,0xFFFBE4,0xD6A357,0x9E662D,0x633E24,0x392324}},
    {L"薄雾灰",0x495C73,0x2D4157,0xE1E8F0,0xE9EFF4,0xFAFBFC,0xFFFFFF,0x222E38,0x667686,0xD1DDE6,0xF0F3F6,
     {0x637D99,0xC5CED8,0xF1D8C2,0xFFF8E8,0x9AABB9,0x637D97,0x374D69,0x182537}},
    {L"夜森林",0x65D5B0,0x87E4C5,0x23443B,0x1A302C,0x142723,0x10201F,0xE7FAF4,0x9ABBB1,0x38564E,0x1D3431,
     {0x0D3840,0x4EA69A,0xB3E4BD,0xFFFBD0,0x529D89,0x257164,0x0F4446,0x071F2D}},
    {L"暮色莓",0xF6A2C6,0xFFBFDC,0x492F43,0x332336,0x281C2A,0x201622,0xFFF1FA,0xC9A6BE,0x583B51,0x382636,
     {0x421C48,0xBA6091,0xFFA7BA,0xFFE8DB,0xA65584,0x6C345F,0x421F4D,0x1B112B}},
    {L"石墨黑",0xF0C37D,0xFCD59D,0x433829,0x252529,0x1D1D20,0x151517,0xF8F7F3,0xB1B1B6,0x49494F,0x28282C,
     {0x353647,0xD9844D,0xF8C37F,0xFFF1C9,0xBC7B53,0x80513D,0x442E2D,0x1D1921}},
    {L"冰川蓝",0x70D6FF,0x9FE5FF,0x1B435D,0x192F45,0x112337,0x0C1A2B,0xE8F7FF,0xA1BDCF,0x314E65,0x183147,
     {0x0D224D,0x398EC1,0xA8E7F9,0xECFDFF,0x5EA8CE,0x276C9A,0x123D65,0x081C39}},
    {L"余烬红",0xFF937B,0xFFB09E,0x562F2A,0x382321,0x2A1B1C,0x211618,0xFFF1EA,0xD3ADA4,0x5E3D38,0x3D2626,
     {0x401E37,0xC55345,0xFEAE68,0xFFF0B9,0xC9694D,0x883D3E,0x522435,0x261425}},
    {L"星云紫",0xCCA3FF,0xDEBFFF,0x43305F,0x2B2240,0x211A31,0x191427,0xF6EEFF,0xBCAED1,0x4B3B63,0x302542,
     {0x29194F,0x8852C4,0xED9EDD,0xFFF0FA,0xA16ABC,0x643D99,0x392261,0x1B1139}},
    {L"苔原绿",0xBCDB82,0xD1EB9F,0x394928,0x293322,0x1E291C,0x161F16,0xF1F8E7,0xB1C3A4,0x425538,0x293725,
     {0x203C38,0x829F55,0xE4CF7F,0xFFF7CA,0x96AD67,0x597E45,0x2C5135,0x132E25}}
};
inline constexpr std::array speedChoices{minRate, .5, .75, 1., 1.25, 1.5, 1.75, 2., maxRate};
std::wstring timeLabel(double seconds,bool hours=false);
std::wstring rateLabel(double value);
std::wstring gainLabel(int db);
std::wstring decimalLabel(double value,int places,bool sign=false);
std::wstring kiloLabel(unsigned value);
enum class InfoLevel { compact, row, player, encoding };
std::wstring formatInfo(const Track& item, InfoLevel level = InfoLevel::player);

// Only the album headers need an index. Song rows all have the same stride.
struct AlbumRows {
    std::vector<int> indices;
    float top(int index,float song,float album) const;
    int at(float offset,float song,float album) const;
    float remap(float offset,bool pinned,const PlaylistDisplay& before,const PlaylistDisplay& after) const;
};

struct Layout {
    AlbumRows albums;
    float rowHeight=48,albumHeight=48;
    float rowTop(int index) const { return albums.top(index,rowHeight,albumHeight); }
    static constexpr int defaultWidth=856,defaultHeight=640;
    static constexpr int miniWidth=414,miniHeight=132;
    static constexpr float spectrumPanelWidth=318,spectrumPanelHeight=244;
    static constexpr int minPlayerWidth=224, minListWidth=208;
    static constexpr int minWidth=minPlayerWidth+minListWidth, minHeight=400;
    // Logical pixels before Windows display scaling, including manual cover resizing.
    static constexpr float maxPlayerScale=1.6f, maxCoverSize=480.f, maxPlayerGap=32.f;
    static float clampSplit(float width,float x);
    bool hasList() const { return list.width()>0; }
    bool hasSidebar() const { return sideLyrics || hasList(); }
    bool sideLyrics{};
    Rect lyricHeader() const {return {split,0,width,headerY+30};}
    bool stackedRows() const { return list.width()<260; }
    float trackMarkX() const { return list.left+(stackedRows()?18.f:34.f); }
    bool singleLyric{};
    float width{}, height{}, split{}, artY{}, headerY{}, emptyY{};
    // Hit testing and invalidation use window DIPs. Draw the player in its
    // own units so a resize doesn't create new text formats for every pixel.
    float coverScale=1,playerScale=1;
    float minCoverBottom{},maxCoverBottom{};
    Rect playerRect(Control c) const { return (*this)[c].scaled(1.f/playerScale); }
    float lyricFont{},lyricContextFont{};
    Rect art, title, artist, list, panel, panelClose, rateBar;
    struct ShortcutRow { Rect field, toggle, reset; };
    std::array<ShortcutRow,hotkeys::count> shortcuts{};
    Rect shortcutDefaults;
    // Three filename choices, four switches and two minus/reset/plus rows.
    std::array<Rect,13> listSettings{};
    std::array<Rect,2> aboutLinks{};
    Rect updateBtn;
    Rect acceptBtn,cancelBtn,retryBtn,saveCopyBtn,editBox,browser,places,upBtn,currentBtn,checkBox;
    static constexpr std::wstring_view pitchLabel=L"保持音调";
    static constexpr float checkTextOffset=26,checkFontSize=13;
    Rect checkMark() const { return box(checkBox.left+9,checkBox.cy(),17,17); }
    Rect checkText() const { return {checkBox.left+checkTextOffset,checkBox.top,checkBox.right,checkBox.bottom}; }
    std::array<Rect, speedChoices.size()> speeds{};
    Rect spectrumBar, spectrumHeightBar, spectrumWidthBar;
    float miniPlotHeight{},plotScale=1;
    std::array<Rect,spectrum::styleNames.size()> spectrumStyles{};
    std::array<Rect,2> spectrumShapes{};
    std::array<Rect,spectrum::choices.size()> spectrumChoices{};
    std::vector<Rect> sliders;
    Rect frequencyBox(int index) const;
    Rect eqModes[2],eqInterpolationTabs[2],eqFilterTabs[3],eqPlot,eqBack,eqForward;
    bool wideCurve() const { return panel.width()>=420; }
    std::array<Rect,Bands::maximum-Bands::minimum+1> eqCounts{};
    std::array<Rect, std::size(presets)> eqChoices{};
    int eqPageSize=5;
    std::array<Rect,5> eqTags{};
    Rect eqSaveBtn,eqSaveAsBtn,eqRenameBtn,eqDeleteBtn,eqPrevBtn,eqNextBtn;
    std::array<Rect, std::size(themes)> colors{};
    Rect themePage,fontPage,fontDefaults,fontSearch;
    std::array<Rect,2> fontLists{};
    std::array<float,2> themeHeadings{};
    std::array<Rect, static_cast<size_t>(Control::row)> bounds{};
    Rect& operator[](Control c) { return bounds[static_cast<size_t>(c)]; }
    const Rect& operator[](Control c) const { return bounds[static_cast<size_t>(c)]; }
    // The playing header stays in the album order. Only its screen position
    // sticks to the top edge once it would otherwise be scrolled out.
    int playingRow=-1, frozenRow=-1;
    bool stackedHeaders{};
    Rect trackNumber{};
    float scrollLimit(int count) const;
    void positionRows(float offset);
    Rect scrollArea() const;
    int rowAt(float y,float offset) const;
    Rect row(int index, float offset) const;
    static float countSize(int total) { return total>=100000?10.f:total>=10000?12.f:14.f; }
    static constexpr float filterMarkSpace=16;
    float countRight() const;
    Rect groupButton(Control control,int index,float offset) const;
    Rect spectrumPlot(int bands,bool compact) const;
    void arrange(float width, float height, int count, bool mini, Panel open, const Session& session,
                 int eqBands=Bands::initial,int presetCount=0,int lyricRows=0,bool searching=false,
                 TrackCount playingCount={},bool curveMode=false,bool detached=false);
    void arrangeTools(Panel open,int eqBands,int presetCount,bool curveMode,bool detached);
};

class App {
public:
    explicit App(HWND window,std::array<HICON,2> classIcons={});
    ~App();
    int initialShow(int show) const;
    void hideToTray();
    void start(Paths files);
    void enablePlaybackHotkeys();
    bool nextMessage(MSG& msg,HANDLE frameTimer);
    static constexpr ULONG_PTR launchTag=0x4D4D4F50; // MMOP
    bool isMini() const { return mini_; }
    bool playlistHidden() const { return lib_.session.playlistHidden(); }
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam, HWND source=nullptr);

private:
    friend class ViewTest;
    friend class SessionTest;
    friend class MatchTest;
    HWND window_;
    std::array<HICON,2> classIcons_{}; // Borrowed from the dedicated main window class.
    std::array<HICON,2> icons_{};
    void updateWindowIcons(UINT dpi);
    void publishWindowIcons();
    void releaseWindowIcons();
    static constexpr UINT trayMessage=WM_APP+17;
    static bool notifyTray(HWND window,HICON icon,DWORD action);
    decltype(&notifyTray) trayNotify_=notifyTray;
    bool inTray_{};
    bool publishTrayIcon();
    void removeTrayIcon();
    void restorePlayer();
    void trayEvent(WPARAM position,LPARAM event);
    hotkeys::Bindings playbackHotkeys_=hotkeys::defaults;
    std::array<bool,hotkeys::count> hotkeyRegistered_{};
    std::filesystem::path hotkeyFile_;
    bool retryHotkeys_{};
    int recordingKey_=-1, hotkeyIssue_=-1;
    std::wstring hotkeyError_;
    void installHotkeys(const hotkeys::Bindings& keys);
    void retryPlaybackHotkeys();
    void releasePlaybackHotkeys();
    void playbackHotkey(WPARAM id,LPARAM chord);
    void changeHotkeys(hotkeys::Bindings keys,int index);
    void hotkeyClick(Hit target);
    void recordHotkey(UINT key,UINT modifiers);
    void cancelRecording();
    void drawHotkeys();
    std::wstring shortcutTip(hotkeys::Action action) const;
    Graphics g_;
    int listSettingFocus_=-1;
    bool showNameTip_{};
    void drawListSettings();
    void changeListSetting(int index,int steps=1);
    struct TrackPreview {
        std::filesystem::path path;
        FileStamp stamp;
        std::shared_ptr<const std::string> coverId;
        std::shared_ptr<Graphics::Thumbnail> image;
    };
    std::deque<std::shared_ptr<TrackPreview>> previews_;
    int pendingPreviews_{};
    void finishTrackCover(Row row,const std::shared_ptr<TrackPreview>& entry,CoverResult result);
    void drawTrackCover(Row row,const Track& track,Rect area);
    Player player_;
    Imports imports_;
    std::shared_ptr<const navidrome::Connection> playbackConnection_;
    Monitor monitor_;
    Meter meter_;
    Library lib_;
    Popup popup_;
    InfoText info_;
    std::shared_ptr<updates::Check> update_;
    bool linkFailed_{};
    Picker picker_;
    HWND edit_{};
    HFONT editFont_{};
    HWND textInput(HWND parent,const wchar_t* text,DWORD style);
    void styleInput(HWND input,bool theme);
    HWND searchEdit_{};
    HFONT searchFont_{};
    int searchFontHeight_{};
    float unfilteredScroll_{};
    AlbumRows unfilteredAlbums_;
    bool unfilteredPinned_{};
    PlaylistFilter filter_;
    bool searchDirty_{};
    int browseId_{}, pendingTags_{}, eqPage_{};
    bool eqCurveMode_{};
    int eqSelected_{};
    std::optional<EqEdit> frequencyEdit_;
    std::optional<EqGesture> eqGesture_;
    bool started_{},closing_{},restoreMax_{};
    static constexpr UINT openLaunch=WM_APP+11,skipFailed=WM_APP+12;
    std::deque<Paths> launches_;
    uint64_t importSerial_{},singlesClearedThrough_{};
    std::map<uint64_t,int> pendingImports_; // Request to destination album, 0 for top-level imports.
    size_t warmGroup_{}, warmTrack_{};
    bool warming_{};
    size_t archiveGroup_{},archiveTrack_{};
    bool archiveQueued_{};
    ULONGLONG archiveSaveTick_{};
    std::vector<Row> rows_;
    std::filesystem::path statePath_;
    Player::State playback_;
    AudioRange cueRun_{};
    double cueOffset_{};
    Player::State playbackState();
    void armCueBoundary();
    void advanceCue();
    spectrum::Display spectrum_;
    spectrum::Marker playingBars_{},paintedBars_{};
    bool spectrumRunning_{};
    UINT clockPeriod_{};
    ULONGLONG spectrumTick_{},clockTick_{};
    void syncPlaybackTimers(bool minimized);
    void syncSpectrum();
    void toggleSpectrum();
    void setSpectrumHeight(int height);
    void setSpectrumWidth(int percent);
    void setSpectrum(int bands);
    void selectSpectrumStyle(int index);
    void updateSpectrum();
    RECT pixelBounds(Rect r) const;
    Rect progressBounds() const;
    void drawProgress();
    bool progressChanged();
    int progressSecond_=-1;
    double progressPosition_=-1;
    Rect playingMarkBounds();
    void drawPlayingMark(Rect r);
    void drawTick(bool progress,bool visualizer,bool lyricFrame=false);
    void drawSpectrum();
    void drawSpectrumPanel();
    bool opening_{}, playOnOpen_{}, error_{};
    int skipsLeft_{};
    double pendingSeek_{}, lastVolume_{0.65};
    Hit wheelTarget_;
    int wheelRemainder_{};
    bool wheelTiming_{};
    bool showWheelVolume_{};
    std::set<int> adding_;
    std::filesystem::path anchor_;
    AudioRange anchorRange_{};
    bool waitingLevel_{};
    void toggleMatch();
    void scheduleLevels();
    void levelReady();
    void finishOpen();
    void applyVolume(bool manual=false);
    void updateCaption();
    std::set<int> refreshing_;
    std::set<int> pendingSorts_;
    float scale_ = 1, scroll_{}, scrollGrab_{},coverGrab_{};
    void setCoverSplit(float fraction);
    Layout ui_;
    Hit hover_, pressed_, focus_;
    ListDrag drag_;
    Point cursor_{-1,-1};
    std::wstring notice_;
    bool showTip_{}, pinned_{}, mini_{};
    WINDOWPLACEMENT big_{sizeof(WINDOWPLACEMENT)};
    Panel panel_ = Panel::none;
    struct FloatingPanel {
        HWND window{},dragSource{},editWindow{};
        POINT start{};
        Point grip{};
        float scale=1;
        bool adjusting{},cursorInside{};
    } floating_;
    static LRESULT CALLBACK floatingProc(HWND,UINT,WPARAM,LPARAM);
    bool movablePanel() const;
    bool panelTitle(Point point,Hit target) const;
    Point inputPoint(HWND source,POINT pixel) const;
    HWND panelHost() const { return floating_.window?floating_.window:window_; }
    HWND editorParent();
    void beginPanelDrag(HWND source,POINT pixel,Point point);
    void movePanel(HWND source,POINT pixel);
    void endPanelDrag();
    void openFloating();
    bool detachPanel(POINT screen);
    bool drawFloatingPanel();
    void placePanel(const POINT* pointer=nullptr,bool keepOrigin=false);
    void closeFloating();
    void positionEditor(bool moveOnly=false);
    static constexpr UINT_PTR clockTimer = 1, tipTimer = 2, noticeTimer = 3, cacheTimer=4, dragTimer=5, spectrumTimer=6,
                              lyricTimer=7,sortTimer=8,volumeTimer=9,lyricHeaderTimer=11,mistTimer=12,
                              coverDelayTimer=13,coverRetryTimer=14,archiveTagTimer=15;

    void refresh() {
        InvalidateRect(window_,nullptr,FALSE);
        if (floating_.window) InvalidateRect(floating_.window,nullptr,FALSE);
    }
    void refreshSurface(bool detached) {
        InvalidateRect(detached?panelHost():window_,nullptr,FALSE);
    }
    void refreshList();
    const Theme& palette() const { return themes[lib_.theme]; }
    Color onAccent() const { return palette().dark() ? palette().paper : 0xFFFFFF; }
    void selectTheme(int index);
    struct FontPanel {
        static constexpr float rowHeight=29;
        FontLists lists;
        std::array<std::vector<int>,2> matches;
        std::wstring query;
        std::array<float,2> scroll{};
        int active=UiFonts::chinese;
        float grab{};
        float limit(Rect rect,int script) const;
        Rect thumb(Rect rect,int script) const;
    } fontPanel_;
    void openFonts();
    void filterFonts(std::wstring query);
    void drawFonts();
    Hit fontHit(Point p) const;
    void scrollFonts(int script,float position);
    void chooseFont(int script,int index);
    void fontKey(UINT key);
    void applyFonts(const UiFonts& fonts,bool refreshInstalled=false);
    void drawSwatch(Point point, const Theme& theme, Color background, float radius, bool checked=false);
    bool playing() const { return opening_ ? playOnOpen_ : playback_.playing; }
    double duration();
    double seekTarget(float x);
    void layout();
    void rebuild(bool watch=true);
    void updateRows();
    bool emptyResults() const { return filter_.active()?!filter_.total:rows_.empty(); }
    const Playlist* currentAlbumRow();
    TrackCount currentCount();
    void locateCurrentTrack();
    void openSearch();
    void closeSearch();
    void updateSearch();
    void positionSearch();
    static LRESULT CALLBACK searchProc(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);
    void draw(const RECT& dirty);
    bool canDrawPartial(bool listOnly=false,bool mistOnly=false) const;
    void compose(bool listOnly=false,bool mistOnly=false);
    Rect listBounds() const { return {ui_.split+4,0,ui_.width,ui_.height}; }
    void drawPlayer();
    void drawList();
    void drawSidebarTabs();
    void drawTopControls();
    void drawLyricBackground(float opacity=1);
    RECT mistBounds() const;
    void drawAlbumRow(int index,const Playlist& album);
    void drawDrag();
    DropTarget dropTarget(Point p);
    bool moveDrag(Point p);
    void scrollDrag();
    void endDrag(bool commit);
    void drawOverlay(bool onFloating=false);
    void drawCover();
    void drawPanel();
    void drawCheckBox(std::wstring_view label,bool checked,bool hot);
    void drawMini();
    void drawSlider(Rect r, double value, bool large, bool hot);
    void drawFocus();
    void requestDetails(int id,int index,bool showInfo=false,bool backgroundArchive=false);
    void warmCache(bool reset=false);
    void warmArchive();
    void queueMetadataSort(const Playlist& list);
    void finishMetadataSorts();
    void changed();
    void refreshGroup(int id);
    bool saveSession(bool endingSession=false);
    void closePlayer(bool discard=false);
    void saveCopyAndClose();
    void restoreSession();
    void drawPopup();
    Hit formatHit(Point p) const;
    void drawFormats();
    void formatKey(UINT code);
    void formatScroll(Point p,float delta,bool grab=false);
    void sourceAction(Hit hit);
    void finishSourcePicker(Paths paths={});
    void previewSources();
    void loadFormats(Playlist& list);
    void resizeFormats();
    void saveFormats();
    void toggleFormat(int index);
    void prepareInfo();
    void drawInfo();
    void copySelection();
    void drawPicker();
    void drawPickerCheck(Rect row,bool selected);
    void drawPopupButtons(std::wstring_view text,bool danger,bool enabled=true);
    Rect catalogButton() const;
    std::filesystem::path catalogProfile() const;
    void drawCatalog();
    Hit catalogHit(Point point) const;
    void catalogClick(Hit hit);
    void importCatalog(bool currentAlbum);
    void addCatalogTracks(std::vector<navidrome::Collection> selections,bool grouped);
    void catalogKey(UINT code);
    void catalogEdit(int index);
    void endCatalogEdit(bool apply);
    void loadCatalog(navidrome::Location target,bool push=false);
    void drawVertical(Rect r,double value, bool hot, bool bipolar=false);
    void positionPopup();
    Hit popupHit(Point point);
    void runOption(int index,bool descending=false);
    void acceptPopup();
    void cancelPopup();
    void closeEditor();
    void startEditor(std::wstring text);
    std::wstring editorText() const;
    void navigate(std::filesystem::path path);
    void pickerSelect(int index,bool extend,bool toggle);
    void pickerSelectAll();
    void choosePaths(bool currentFolder=false);
    void popupKey(UINT code);
    void openPicker(int destination,Picker::Mode mode=Picker::Mode::music);
    void showLyricFolders(Paths folders,int selected=0);
    void changeLyricFolder(Hit hit);
    Hit lyricFolderHit(Point point) const;
    void drawLyricFolders();
    void popupClick(Hit hit);
    static constexpr UINT editEnter=WM_APP+6,editEsc=WM_APP+7,editBlur=WM_APP+15;
    void updateCover();
    void requestCover(bool reload=false,bool canRetry=true);
    lyrics::Sheet lyrics_;
    std::filesystem::path lyricTrack_;
    int lyricAlbum_{};
    unsigned lyricNumber_{};
    int lyricBrowse_=-1,lyricDelay_{};
    bool lyricLoading_{};
    int64_t lyricPaintTime_{};
    bool lyricOverflow_{};
    struct LyricRow {
        int line,part;
        UINT begin,end;
    };
    struct LyricPage {
        struct Slide {
            static constexpr std::chrono::milliseconds duration{320};
            static constexpr int frameCount=32;
            static constexpr auto frame=std::chrono::microseconds{duration}/frameCount;
            std::vector<LyricRow> rows;
            std::chrono::steady_clock::time_point start,nextFrame;
            float fromTop{},toTop{},fromFocus{},progress{},windSpan{};
            bool active() const {return !rows.empty();}
        } slide;
        std::vector<LyricRow> rows;
        std::vector<UINT> centerBreaks;
        int center=-1,part=-1,capacity{};
        float width{},height{},step{},font{},top{},focusY{};
        const auto& visibleRows() const {return slide.active()?slide.rows:rows;}
        float displayedTop() const;
        float displayedFocus() const;
        int rowAt(float y) const;
    } lyricPage_;
    int lyricBrowsePart_{};
    struct MistMotion {
        MistField field;
        std::chrono::steady_clock::time_point last{};
        UINT period{};
    } mist_;
    bool canAnimateMist() const {
        return ui_.sideLyrics && !closing_ && lib_.session.mistDensity>0 && lib_.session.mistSpeed>0;
    }
    void syncMist(bool visible);
    void updateMist();
    ULONGLONG lyricHeaderDeadline_{};
    float headerOpacity_{1};
    static bool headerControl(Control id);
    float lyricHeaderOpacity() const;
    void revealLyricHeader();
    void stopLyricHeader();
    void fadeLyricHeader(ULONGLONG now);
    bool lyricsVisible() const;
    void showLyricsPane(bool right);
    bool sideMenuVisible() const;
    void syncLyricPane(bool wasVisible);
    enum class LyricPaint { rows,word,mist };
    void drawSideLyrics(LyricPaint paint=LyricPaint::rows);
    bool arrangeLyricPage(int center,float position,int64_t time);
    void resetLyricPage();
    void advanceLyricSlide(std::chrono::steady_clock::time_point now);
    int lyricRowAt(Point point) const;
    int lyricRows();
    void toggleLyrics();
    void loadLyrics(std::optional<std::filesystem::path> selected=std::nullopt,bool refreshIndex=false);
    void saveLyrics(std::filesystem::path path,int delay);
    void drawLyrics();
    bool lyricsChanged();
    void adjustLyrics(int delay);
    int64_t lyricTime();
    double lyricOrigin();
    lyrics::Highlight lyricProgress(int index,int64_t time);
    int lyricCenter(int64_t time) const;
    void scrollLyrics(int steps);
    void clickLyrics();
    void lyricOptions();
    void adjustLyricSetting(Control setting,int delta);
    void lyricAction(Action action);
    enum class ImportSource { picker, drop, open };
    void add(Paths paths, int destination = 0, ImportSource source = ImportSource::picker);
    void finishAdd(Paths songs,Paths folders,int destination,ImportSource source,
                   std::vector<Imports::Sheet> sheets,bool autoplay);
    std::wstring defaultAlbumLabel();
    void choose(bool folder, int destination = 0);
    void nameGroup(int id = 0);
    void removeTrack(Row row);
    void clearGroup(int id, bool erase);
    void clearAll();
    void showDetails(Row row);
    double rememberPosition();
    void activatePlaylist(int id);
    void playlistSoundChanged();
    void openCurrent(bool autoplay, double position = 0,int skipsLeft=0);
    void playGroup(int id, int index = -1);
    void stop(bool switching=false);
    void failure(HRESULT hr);
    void step(int direction, bool automatic = false);
    void toggle(bool allowPicker=true);
    void seek(double seconds);
    void setRate(double speed,bool keepPitch);
    void setRate(double speed) { setRate(speed,lib_.keepPitch); }
    bool setBands(Bands bands);
    void changeEqCount(int count);
    void drawEqualizer();
    Hit eqHit(Point p) const;
    void eqClick(Hit button);
    bool editingFrequency() const { return frequencyEdit_.has_value(); }
    bool invalidFrequency() const { return editingFrequency() && frequencyEdit_->invalid; }
    void updateFrequency();
    void finishFrequency(bool cancel);
    void restoreEqEdit(const EqEdit& edit);
    void drawEqSliders();
    void drawEqCurve();
    Hit curveHit(Point p) const;
    bool insertEqPoint(int hz);
    void removeEqPoint();
    void beginEqGesture(Hit target,Point p);
    void moveEqGesture(Point p);
    void finishEqGesture(bool cancel);
    int lastEqPage() const;
    void changeEqPage(int delta);
    void commitPreset(Action action);
    void setVolume(double level);
    void adjustVolume(double delta);
    void toast(std::wstring text);
    void scrollTo(float offset);
    int rowIndex(Row row) const;
    void reveal(int index);
    float maxScroll() const;
    Rect scrollThumb() const;
    Hit hoverHit(Point point,bool onFloating=false);
    Hit hit(Point point,bool onFloating=false);
    Hit cursorHit() { return hoverHit(cursor_,floating_.cursorInside); }
    void cancelPress();
    void mouseMove(Point point,bool onFloating=false);
    void click(Hit button);
    void menu(Hit button, Point position);
    void windowMenu(Point position);
    void openPanel(Panel panel);
    void toggleMini();
    void togglePlaylist();
    void placeMini(int x,int y);
    void key(UINT code, bool repeat,HWND source=nullptr);
    void changeFocus(int direction);
    LRESULT nonClient(LPARAM coordinates);
};
