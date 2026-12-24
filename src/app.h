#pragma once
#include "graphics.h"
#include "imports.h"
#include "player.h"
#include "monitor.h"
#include "meter.h"
#include "updates.h"
#include <optional>

LRESULT CALLBACK playerWindowProc(HWND,UINT,WPARAM,LPARAM);

enum class Control {
    none, sound, mute, volume, matchVolume, splitter, seek, spectrumToggle, lyricToggle, visualizer, mode, previous, play, next, speed,
    add, newGroup, clearAll, about, theme, appearance, equalizer, details, playlist, pin, mini, minimize, maximize, close,
    lyricMenu, lyric, scrollbar, row, remove, group, groupPlay, groupRefresh, groupMore, groupAdd,
    panelBody, dismiss, rateSlider, ratePreset, spectrumSlider, spectrumHeight, spectrumPreset, spectrumStyle,
    band, eqCount, eqPreset, eqUser, eqPrev, eqNext, eqRename, eqDelete, eqSaveAs, eqSave,
    color, choice, projectLink, checkUpdate, accept, cancel, recursive, browseUp, browsePath,
    browseEntry, browseInto, browsePlace, browseScroll, browseCurrent
};
enum class Panel { none, rate, eq, colors, volume, spectrum, commands, confirm, info, about, edit, picker };
enum class Action { start, details, sortNumbers, remove, add, create, rename, empty, erase, clear, folderChoice, changeMode,
                    togglePin, togglePlaylist, toggleMini, minimize, maximize, close, savePreset, newPreset, renamePreset, deletePreset,
                    chooseLyrics, automaticLyrics, reloadLyrics, earlierLyrics, laterLyrics, resetLyrics };
struct Option { std::wstring label; Action action; bool checked{},danger{}; };
struct Popup {
    Row row{};
    Point anchor{};
    std::filesystem::path trackPath;
    std::vector<Option> options;
    int highlight=-1;
    Action action{};
    std::wstring title, message;
    Paths dropped;
    bool autoplay{},startup{};
    bool presetDialog() const {
        return action==Action::newPreset || action==Action::renamePreset || action==Action::deletePreset;
    }
};
struct Picker {
    static constexpr float rowHeight=35;
    int destination{},anchor=-1,cursor=-1;
    bool loading{},recursive{},lyricsOnly{};
    float scroll{},grab{};
    std::filesystem::path folder;
    std::vector<BrowserEntry> entries,places;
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
    float scroll{};
    bool active() const {return source.group!=0;}
};

struct Theme {
    const wchar_t* name;
    Color accent, hot, light, top, bottom, paper, ink, secondary, rail, hover;
    constexpr bool dark() const { return paper<0x808080; }
};
inline constexpr Theme themes[] = {
    {L"鸢尾紫",0x6055DA,0x5046C8,0xEFEEFF,0xF0F1FC,0xF8F8FD,0xFFFFFF,0x21223B,0x6E728C,0xDBDDEC,0xF5F5FA},
    {L"湖水蓝",0x216EC2,0x125999,0xE4F1FF,0xE6F3FF,0xF5FAFF,0xFFFFFF,0x172D46,0x5A718A,0xCCDFF2,0xF1F7FF},
    {L"松石绿",0x087F72,0x05675B,0xDFF5EF,0xE2F5EE,0xF4FBF8,0xFFFFFF,0x193833,0x58736E,0xCAE1DB,0xEFF8F4},
    {L"落日橙",0xC3532B,0xA04325,0xFCEBE3,0xFDEEE6,0xFFFAF6,0xFFFEFC,0x42291E,0x826859,0xECDACD,0xFCF4EE},
    {L"深夜蓝",0x9790FF,0xADA7FF,0x333352,0x202338,0x191C2D,0x151827,0xF2F3FF,0xACB1C9,0x404660,0x24283C},
    {L"樱花粉",0xBD4772,0xA93760,0xFCE5EE,0xFDEBF2,0xFFF9FC,0xFFFDFE,0x432231,0x895E73,0xEDD1DE,0xFBF1F6},
    {L"青瓷",0x33764A,0x266338,0xE3F2DE,0xEAF4E1,0xFAFCF5,0xFFFFFC,0x203A24,0x61775F,0xD8E7CD,0xF1F6EC},
    {L"琥珀",0x9B660A,0x885606,0xF9EDCE,0xFFF2D9,0xFFFCF4,0xFFFEFA,0x392E1E,0x806F53,0xECDFC0,0xFAF5E9},
    {L"薄雾灰",0x495C73,0x2D4157,0xE1E8F0,0xE9EFF4,0xFAFBFC,0xFFFFFF,0x222E38,0x667686,0xD1DDE6,0xF0F3F6},
    {L"夜森林",0x65D5B0,0x87E4C5,0x23443B,0x1A302C,0x142723,0x10201F,0xE7FAF4,0x9ABBB1,0x38564E,0x1D3431},
    {L"暮色莓",0xF6A2C6,0xFFBFDC,0x492F43,0x332336,0x281C2A,0x201622,0xFFF1FA,0xC9A6BE,0x583B51,0x382636},
    {L"石墨黑",0xF0C37D,0xFCD59D,0x433829,0x252529,0x1D1D20,0x151517,0xF8F7F3,0xB1B1B6,0x49494F,0x28282C}
};
inline constexpr std::array speedChoices{minRate, .5, .75, 1., 1.25, 1.5, 1.75, 2., maxRate};
std::wstring timeLabel(double seconds,bool hours=false);
std::wstring rateLabel(double value);
enum class InfoLevel { row, player };
std::wstring formatInfo(const Track& item, InfoLevel level = InfoLevel::player);

struct Layout {
    static constexpr float rowHeight = 54;
    static constexpr int miniWidth=414,miniHeight=132;
    static constexpr int minWidth=728, minHeight=510, minPlayerWidth=300;
    bool hasList() const { return list.width()>0; }
    float width{}, height{}, split{}, artY{}, headerY{}, emptyY{};
    Rect art, title, artist, list, panel, panelClose, rateBar;
    std::array<Rect,2> aboutLinks{};
    Rect updateBtn;
    Rect acceptBtn,cancelBtn,editBox,browser,places,upBtn,currentBtn,checkBox;
    std::array<Rect, speedChoices.size()> speeds{};
    Rect spectrumBar, spectrumHeightBar;
    std::array<Rect,spectrum::styleNames.size()> spectrumStyles{};
    std::array<Rect,spectrum::choices.size()> spectrumChoices{};
    std::vector<Rect> sliders;
    std::array<Rect,Bands::maximum-Bands::minimum+1> eqCounts{};
    std::array<Rect, std::size(presets)> eqChoices{};
    int eqPageSize=5;
    std::array<Rect,5> eqTags{};
    Rect eqSaveBtn,eqSaveAsBtn,eqRenameBtn,eqDeleteBtn,eqPrevBtn,eqNextBtn;
    std::array<Rect, std::size(themes)> colors{};
    std::array<Rect, static_cast<size_t>(Control::row)> bounds{};
    Rect& operator[](Control c) { return bounds[static_cast<size_t>(c)]; }
    const Rect& operator[](Control c) const { return bounds[static_cast<size_t>(c)]; }
    Rect row(int index, float offset) const;
    Rect groupButton(Control control,int index,float offset) const;
    Rect spectrumPlot(int bands,bool compact) const;
    void arrange(float width, float height, int count, bool mini, Panel open, const Session& session,
                 int eqBands=Bands::initial,int presetCount=0,int lyricRows=0);
};

class App {
public:
    explicit App(HWND window);
    ~App();
    int initialShow(int show) const;
    void start(Paths files);
    bool isMini() const { return mini_; }
    bool playlistHidden() const { return lib_.session.playlistHidden(); }
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);

private:
    friend class ViewTest;
    friend class SessionTest;
    friend class MatchTest;
    HWND window_;
    std::array<HICON,2> icons_{};
    void updateWindowIcons(UINT dpi);
    Graphics g_;
    Player player_;
    Imports imports_;
    Monitor monitor_;
    Meter meter_;
    Library lib_;
    Popup popup_;
    std::shared_ptr<updates::Check> update_;
    bool linkFailed_{};
    Picker picker_;
    HWND edit_{};
    HBRUSH editBrush_{};
    HFONT editFont_{};
    int browseId_{}, pendingTags_{}, eqPage_{};
    std::optional<Bands> eqSource_;
    bool closing_{},restoreMax_{};
    size_t warmGroup_{}, warmTrack_{};
    bool warming_{};
    std::vector<Row> rows_;
    std::filesystem::path statePath_;
    Player::State playback_;
    spectrum::Display spectrum_;
    ULONGLONG spectrumTick_{};
    void syncPlaybackTimers(bool minimized);
    void syncSpectrum();
    void toggleSpectrum();
    void setSpectrumHeight(int height);
    void setSpectrum(int bands);
    void selectSpectrumStyle(int index);
    void updateSpectrum();
    RECT pixelBounds(Rect r) const;
    Rect progressBounds() const;
    void drawProgress();
    void drawPlayingMark(Rect r);
    void drawTick(bool progress,bool visualizer);
    void drawSpectrum();
    void drawSpectrumPanel();
    bool opening_{}, playOnOpen_{}, error_{};
    double pendingSeek_{}, lastVolume_{0.65};
    enum class ImportPlay { ifEmpty, always, paused };
    std::map<int,ImportPlay> adding_;
    std::filesystem::path anchor_;
    bool waitingLevel_{};
    void toggleMatch();
    void scheduleLevels();
    void levelReady();
    void finishOpen();
    void applyVolume(bool manual=false);
    void updateCaption();
    void selectPaused(int id,int index);
    std::set<int> refreshing_;
    float scale_ = 1, scroll_{}, scrollGrab_{};
    Layout ui_;
    Hit hover_, pressed_, focus_;
    ListDrag drag_;
    Point cursor_{-1,-1};
    std::wstring notice_;
    bool showTip_{}, pinned_{}, mini_{};
    WINDOWPLACEMENT big_{sizeof(WINDOWPLACEMENT)};
    Panel panel_ = Panel::none;
    static constexpr UINT_PTR clockTimer = 1, tipTimer = 2, noticeTimer = 3, cacheTimer=4, dragTimer=5, spectrumTimer=6,
                              lyricTimer=7;

    void refresh() { InvalidateRect(window_, nullptr, FALSE); }
    const Theme& palette() const { return themes[lib_.theme]; }
    Color onAccent() const { return palette().dark() ? palette().paper : 0xFFFFFF; }
    void selectTheme(int index);
    void drawSwatch(Point point, const Theme& theme, Color background, float radius, bool checked=false);
    bool playing() const { return opening_ ? playOnOpen_ : playback_.playing; }
    double duration();
    double seekTarget(float x);
    void layout();
    void rebuild(bool watch=true);
    void draw(const RECT& dirty);
    void compose();
    void drawPlayer();
    void drawList();
    void drawDrag();
    DropTarget dropTarget(Point p);
    bool moveDrag(Point p);
    void scrollDrag();
    void endDrag(bool commit);
    void drawOverlay();
    void drawPanel();
    void drawMini();
    void drawSlider(Rect r, double value, bool large, bool hot);
    void drawFocus();
    void requestDetails(int id, int index);
    void warmCache(bool reset=false);
    void changed();
    void refreshGroup(int id);
    bool saveSession();
    void restoreSession();
    void drawPopup();
    void drawPicker();
    void drawVertical(Rect r,double value, bool hot, bool bipolar=false);
    void positionPopup();
    Hit popupHit(Point point);
    void runOption(int index);
    void acceptPopup();
    void cancelPopup();
    void closeEditor();
    void startEditor(std::wstring text);
    std::wstring editorText() const;
    void navigate(std::filesystem::path path);
    void pickerSelect(int index,bool extend,bool toggle);
    void choosePaths(bool currentFolder=false);
    void popupKey(UINT code);
    void openPicker(int destination,bool lyricsOnly=false);
    void popupClick(Hit hit);
    static constexpr UINT editEnter=WM_APP+6,editEsc=WM_APP+7;
    void updateCover();
    lyrics::Sheet lyrics_;
    std::filesystem::path lyricTrack_;
    int lyricBrowse_=-1,lyricDelay_{};
    bool lyricLoading_{},lyricScrolling_{};
    int64_t lyricPaintTime_{};
    int lyricRows();
    void toggleLyrics();
    void loadLyrics(std::optional<std::filesystem::path> selected=std::nullopt);
    void saveLyrics(std::filesystem::path path,int delay);
    void drawLyrics();
    bool lyricsChanged();
    void adjustLyrics(int delay);
    int64_t lyricTime();
    int lyricCenter(int64_t time) const;
    void scrollLyrics(int steps);
    void clickLyrics();
    void lyricOptions();
    void lyricAction(Action action);
    void add(Paths paths, bool startPlaying, bool askFolders = true, int destination = 0, bool startup = false);
    void choose(bool folder, int destination = 0);
    void nameGroup(int id = 0);
    void removeTrack(Row row);
    void clearGroup(int id, bool erase);
    void clearAll();
    void showDetails(Row row);
    void openCurrent(bool autoplay, double position = 0);
    void playGroup(int id, int index = -1);
    void stop(bool switching=false);
    void failure(HRESULT hr);
    void step(int direction, bool automatic = false);
    void toggle();
    void seek(double seconds);
    void setRate(double speed);
    bool setBands(Bands bands);
    void changeEqCount(int count);
    void drawEqualizer();
    Hit eqHit(Point p) const;
    void eqClick(Hit button);
    int lastEqPage() const;
    void changeEqPage(int delta);
    void commitPreset(Action action);
    void setVolume(double level);
    void toast(std::wstring text);
    void scrollTo(float offset);
    int rowIndex(Row row) const;
    void reveal(int index);
    float maxScroll() const;
    Rect scrollThumb() const;
    Hit hit(Point point);
    void mouseMove(Point point);
    void click(Hit button);
    void menu(Hit button, Point position);
    void windowMenu(Point position);
    void openPanel(Panel panel);
    void toggleMini();
    void togglePlaylist();
    void placeMini(int x,int y);
    void key(UINT code, bool repeat);
    void changeFocus(int direction);
    LRESULT nonClient(LPARAM coordinates);
};
