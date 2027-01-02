#pragma once
#include "ui_fonts.h"
#include "lyrics.h"
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <array>
#include <map>
#include <string>
#include <string_view>
#include <span>
#include <tuple>
#include <vector>

using Color = unsigned;
struct CoverPalette {
    Color sky, dusk, horizon, sun, distant, middle, nearShore, foreground;
    bool operator==(const CoverPalette&) const = default;
};
struct MistPalette {
    Color top,bottom,paper,accent,sky,dusk,horizon;
    int density;
    bool operator==(const MistPalette&) const = default;
};
using Point = D2D1_POINT_2F;
struct MistField {
    // Simulate beyond every edge. Only the centre is uploaded to Direct2D.
    static constexpr int viewWidth=144,viewHeight=192,margin=16;
    static constexpr int width=viewWidth+2*margin,height=viewHeight+2*margin;
    static constexpr float step=.125f;
    std::vector<float> current,next;
    DWORD seed=GetTickCount()^GetCurrentProcessId();
    ULONGLONG frame{},revision{};
    float blend{};
    struct LyricWind {
        static_assert(width%2==0 && height%2==0);
        static constexpr int cols=width/2,rows=height/2;
        static constexpr float maxSpeed=112.f; // density cells per second
        bool lastUp{};
        std::vector<float> velocity,scratch,shifted,shiftedNext;
        void clear() { velocity.clear(); }
        void push(float y,float span,float font,float distance);
        void transport(float dt,MistField& clouds);
        void advance(float seconds,MistField& clouds);
    } lyricWind;
    void advance(float seconds,float speed=1.f);
    void tint(const std::vector<Color>& tints,std::vector<Color>& pixels) const;
};
struct Rect {
    float left{}, top{}, right{}, bottom{};
    float width() const { return right - left; }
    float height() const { return bottom - top; }
    float cx() const { return (left + right) / 2; }
    float cy() const { return (top + bottom) / 2; }
    bool contains(Point p) const {
        return p.x >= left && p.x < right && p.y >= top && p.y < bottom;
    }
    Rect inset(float n) const { return {left + n, top + n, right - n, bottom - n}; }
    Rect scaled(float s) const { return {left*s,top*s,right*s,bottom*s}; }
    D2D1_RECT_F native() const { return {left, top, right, bottom}; }
};
inline Rect box(float x, float y, float w, float h) {
    return {x - w / 2, y - h / 2, x + w / 2, y + h / 2};
}

enum class Align { left, center, right };
struct TrackCount {
    int number{},total{};
    float width{},numerator{};
};
enum class LineStyle { solid, dashed, dotted };
struct FontChoice {
    std::wstring family,label;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> preview;
};
using FontLists=std::array<std::vector<FontChoice>,2>;
enum class Icon {
    wave, search, edit, add, folder, folderPlus, trash, more, close, minimize, maximize, restore,
    play, pause, previous, next, order, loop, repeat, shuffle, speaker, muted, note,
    reverse, pin, unpin, mini, expand, hideList, showList, equalizer, sun, moon, refresh, chevron, down,
    letter, number, fileSize, calendar, artist, album, clock, ascending, descending, filter
};

class Graphics {
public:
    Graphics();
    ~Graphics();
    bool begin(HWND window, float scale, bool& partial);
    void end();
    // Draw into a reusable premultiplied surface for the layered tool window.
    class PanelFrame {
        Graphics& parent_;
        Microsoft::WRL::ComPtr<ID2D1RenderTarget> target_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    public:
        PanelFrame(Graphics& owner,HWND window,float scale,Rect panel);
        ~PanelFrame();
        PanelFrame(const PanelFrame&)=delete;
    };
    class ScaleScope {
        ID2D1RenderTarget* target_{};
        D2D1::Matrix3x2F previous_;
    public:
        ScaleScope(Graphics& owner,float scale,Point pivot={});
        ~ScaleScope();
        ScaleScope(const ScaleScope&)=delete;
        ScaleScope& operator=(const ScaleScope&)=delete;
    };
    bool presentPanel(HWND window);
    void releasePanel();
    void clip(Rect r);
    void unclip();
    void fill(Rect r, Color c, float radius = 0, float opacity = 1);
    void gradient(Rect r, Color top, Color bottom, float opacity = 1);
    void lyricGlow(Rect bounds, Color accent, float opacity);
    void lyricMist(Rect bounds,const MistPalette& palette,const MistField& field,float opacity);
    bool occluded() const {
        return windowTarget_ && (windowTarget_->CheckWindowState()&D2D1_WINDOW_STATE_OCCLUDED);
    }
    void outline(Rect r, Color c, float radius, float width = 1);
    void circle(float x, float y, float radius, Color c, float opacity = 1);
    void line(Point a, Point b, Color c, float width = 1.6f,LineStyle style=LineStyle::solid);
    void path(std::span<const Point> points, Color c, float stroke,LineStyle style=LineStyle::solid);
    void fillPath(std::span<const Point> points,Color color,float opacity);
    void path(std::initializer_list<Point> points, Color c, float stroke = 0) {
        path(std::span<const Point>(points),c,stroke);
    }
    void wave(std::span<const Point> points,Color color,float width,float opacity,bool stepped);
    void setFonts(UiFonts fonts,bool refreshInstalled=false);
    const UiFonts& uiFonts() const { return uiFonts_; }
    FontLists fontChoices();
    void fontPreview(FontChoice& choice,int script,Rect rect,Color color);
    void text(std::wstring_view value, Rect r, float size, Color color,
              int weight = 400, Align align = Align::left,
              bool smooth = false, float opacity = 1,lyrics::Format style={},bool* trimmed=nullptr);
    Microsoft::WRL::ComPtr<IDWriteTextLayout> infoLayout(std::wstring_view value,float width,
                                                         float size,bool heading);
    void drawInfoLine(IDWriteTextLayout* layout,Rect r,Color color,Color highlight,
                      UINT32 start,UINT32 count);
    void trackTags(Rect bounds,std::wstring_view artist,std::wstring_view album,float size,Color color);
    TrackCount measureTrackCount(int number,int total,float size);
    void setLyricBackground(bool dark) { darkLyrics_=dark; }
    bool lyricText(std::wstring_view value,Rect r,float size,Color base,Color accent,
                   const lyrics::Highlight& progress,float pan=-1,float opacity=1,lyrics::Format style={});
    std::vector<UINT> lyricBreaks(std::wstring_view text,float width,float size,lyrics::Format style={});
    float lyricWidth(std::wstring_view text,float size,lyrics::Format style={});
    void icon(Icon icon, float x, float y, float size, Color color);
    void logo(Rect bounds,Color background,Color ink);
    HICON windowIcon(int size,Color background,Color ink) const;
    void cover(Rect r,const CoverPalette& palette);
    struct Thumbnail {
        std::vector<unsigned char> bytes;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
        ID2D1RenderTarget* target{};
    };
    bool drawThumbnail(Rect r,Thumbnail& thumbnail);
    bool hasCover() const {return !encoded_.empty();}
    bool showingCover(std::string_view key) const {
        return !key.empty() && !encoded_.empty() && key==coverKey_;
    }
    void changeCover(std::vector<unsigned char> bytes,std::string_view key={});
    void emptyArt(float x, float y, Color accent, Color light);

private:
    friend class ViewTest;
    template<typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
    ID2D1SolidColorBrush* brush(Color c, float opacity = 1);
    Ptr<ID2D1PathGeometry> geometry(std::span<const Point> points,bool closed);
    ID2D1StrokeStyle* strokeStyle(LineStyle style) const {
        if (style==LineStyle::dashed) return dashed_.Get();
        if (style==LineStyle::dotted) return dotted_.Get();
        return rounded_.Get();
    }
    IDWriteTextFormat* textFormat(std::wstring_view value,float size,int weight,Align align);
    Ptr<IDWriteTextLayout> makeLayout(std::wstring_view value,IDWriteTextFormat* format,float width,float height);
    UiFonts uiFonts_;
    Ptr<ID2D1Bitmap> artwork(std::vector<unsigned char>& bytes);
    void coverBitmap(Rect r,ID2D1Bitmap* bitmap,float radius);
    Ptr<ID2D1Factory> factory_;
    Ptr<IDWriteFactory> fonts_;
    struct Label {
        Ptr<IDWriteTextLayout> layout;
        std::wstring value;
        float fontSize{},width{};
    };
    Label artistLabel_,albumLabel_;
    TrackCount trackCount_;
    struct StyledText {
        std::vector<lyrics::StyleRun> runs;
        size_t offset{};
        struct Ink {
            Color normal,sung;
            Ptr<ID2D1SolidColorBrush> brush;
        };
        std::vector<Ink> inks;
        struct Underline {
            float left,right;
            size_t ink; // 0 uses the text brush, otherwise a 1-based index into inks.
        };
        std::vector<Underline> underlines;
        float lineY{},thickness{},lift{};
        Ptr<ID2D1SolidColorBrush> owner;
        bool karaoke{};
        bool matches(lyrics::Format style,ID2D1SolidColorBrush* current) const;
        void set(Graphics& g,IDWriteTextLayout* layout,lyrics::Format style,std::wstring_view value);
        void draw(Graphics& g,IDWriteTextLayout* layout,Point origin,Color fallback,float opacity,
                  D2D1_DRAW_TEXT_OPTIONS options,bool sung=false) const;
    };
    bool darkLyrics_{};
    struct LyricRun {
        Ptr<IDWriteTextLayout> layout;
        std::wstring value;
        float size{},height{},width{};
        StyledText style;
    };
    std::array<LyricRun,2> lyricRuns_{};
    unsigned lyricIndex_{};
    LyricRun& currentLyric() { return lyricRuns_[lyricIndex_]; }
    Ptr<ID2D1HwndRenderTarget> windowTarget_;
    Ptr<ID2D1DCRenderTarget> panelTarget_;
    HDC panelDC_{};
    HBITMAP panelBitmap_{};
    SIZE panelSize_{};
    Ptr<ID2D1SolidColorBrush> panelBrush_;
    Ptr<ID2D1RenderTarget> target_;
    Ptr<ID2D1SolidColorBrush> brush_;
    Ptr<ID2D1LinearGradientBrush> gradient_;
    Ptr<ID2D1RadialGradientBrush> glow_;
    Color glowColor_{};
    Color gradientTop_{},gradientBottom_{};
    Ptr<ID2D1StrokeStyle> rounded_,dashed_,dotted_;
    Ptr<ID2D1Bitmap> cover_, fallback_;
    Ptr<ID2D1Bitmap> mist_;
    MistPalette mistPalette_{};
    ULONGLONG mistRevision_{};
    std::vector<Color> mistPixels_,mistTints_;
    CoverPalette fallbackPalette_{};
    std::vector<unsigned char> encoded_;
    std::string coverKey_;
    using Key = std::tuple<float, int, Align, bool>;
    std::map<Key, Ptr<IDWriteTextFormat>> formats_;
    struct TextRun {
        Ptr<IDWriteTextLayout> layout;
        IDWriteTextFormat* format{}; // owned by formats_
        float width{},height{};
        bool fit{};
        std::wstring text;
        StyledText style;
    };
    // Bounded by visible controls, independent of library length.
    std::array<TextRun,80> textRuns_{};
    size_t nextRun_{};
};
