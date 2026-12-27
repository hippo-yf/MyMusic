#pragma once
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
using Point = D2D1_POINT_2F;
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
enum class LineStyle { solid, dashed, dotted };
enum class TextFace { automatic, yaHei };
enum class Icon {
    wave, search, edit, add, folder, folderPlus, trash, more, close, minimize, maximize, restore,
    play, pause, previous, next, order, loop, repeat, shuffle, speaker, muted, note,
    reverse, pin, unpin, mini, expand, hideList, showList, equalizer, sun, moon, refresh, chevron, down,
    letter, number, fileSize, calendar, artist, album, clock, ascending, descending
};

namespace lyrics { struct Highlight; }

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
        ScaleScope(Graphics& owner,float scale);
        ~ScaleScope();
        ScaleScope(const ScaleScope&)=delete;
        ScaleScope& operator=(const ScaleScope&)=delete;
    };
    bool presentPanel(HWND window);
    void releasePanel();
    void clip(Rect r);
    void unclip();
    void fill(Rect r, Color c, float radius = 0, float opacity = 1);
    void gradient(Rect r, Color top, Color bottom);
    void outline(Rect r, Color c, float radius, float width = 1);
    void circle(float x, float y, float radius, Color c, float opacity = 1);
    void line(Point a, Point b, Color c, float width = 1.6f,LineStyle style=LineStyle::solid);
    void path(std::span<const Point> points, Color c, float stroke,LineStyle style=LineStyle::solid);
    void fillPath(std::span<const Point> points,Color color,float opacity);
    void path(std::initializer_list<Point> points, Color c, float stroke = 0) {
        path(std::span<const Point>(points),c,stroke);
    }
    void wave(std::span<const Point> points,Color color,float width,float opacity,bool stepped);
    void text(std::wstring_view value, Rect r, float size, Color color,
              int weight = 400, Align align = Align::left, TextFace face = TextFace::automatic);
    Microsoft::WRL::ComPtr<IDWriteTextLayout> infoLayout(std::wstring_view value,float width,
                                                         float size,bool heading);
    void drawInfoLine(IDWriteTextLayout* layout,Rect r,Color color,Color highlight,
                      UINT32 start,UINT32 count);
    void trackTags(Rect bounds,std::wstring_view artist,std::wstring_view album,float size,Color color);
    bool lyricText(std::wstring_view value,Rect r,float size,Color base,Color accent,
                   const lyrics::Highlight& progress,float pan=-1);
    void icon(Icon icon, float x, float y, float size, Color color);
    void logo(Rect bounds,Color background,Color ink);
    HICON windowIcon(int size,Color background,Color ink) const;
    void cover(Rect r,const CoverPalette& palette);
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
    IDWriteTextFormat* textFormat(std::wstring_view value,float size,int weight,Align align,
                                  TextFace face=TextFace::automatic);
    Ptr<ID2D1Bitmap> artwork();
    Ptr<ID2D1Factory> factory_;
    Ptr<IDWriteFactory> fonts_;
    struct Label {
        Ptr<IDWriteTextLayout> layout;
        std::wstring value;
        float fontSize{},width{};
    };
    Label artistLabel_,albumLabel_;
    Ptr<IDWriteTextLayout> lyricLayout_;
    std::wstring lyricValue_;
    float lyricSize_{},lyricHeight_{};
    Ptr<ID2D1HwndRenderTarget> windowTarget_;
    Ptr<ID2D1DCRenderTarget> panelTarget_;
    HDC panelDC_{};
    HBITMAP panelBitmap_{};
    SIZE panelSize_{};
    Ptr<ID2D1SolidColorBrush> panelBrush_;
    Ptr<ID2D1RenderTarget> target_;
    Ptr<ID2D1SolidColorBrush> brush_;
    Ptr<ID2D1LinearGradientBrush> gradient_;
    Color gradientTop_{},gradientBottom_{};
    Ptr<ID2D1StrokeStyle> rounded_,dashed_,dotted_;
    Ptr<ID2D1Bitmap> cover_, fallback_;
    CoverPalette fallbackPalette_{};
    std::vector<unsigned char> encoded_;
    std::string coverKey_;
    using Key = std::tuple<float, int, Align, bool>;
    std::map<Key, Ptr<IDWriteTextFormat>> formats_;
    struct TextRun {
        Ptr<IDWriteTextLayout> layout;
        IDWriteTextFormat* format{}; // owned by formats_
        float width{},height{};
        std::wstring text;
    };
    // Bounded by visible controls, independent of library length.
    std::array<TextRun,80> textRuns_{};
    size_t nextRun_{};
};
