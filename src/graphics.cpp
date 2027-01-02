#include "graphics.h"
#include "lyrics.h"
#include <wincodec.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <random>

using D2D1::BitmapProperties;
using D2D1::ColorF;
using D2D1::Ellipse;
using D2D1::HwndRenderTargetProperties;
using D2D1::LinearGradientBrushProperties;
using D2D1::Matrix3x2F;
using D2D1::PixelFormat;
using D2D1::RenderTargetProperties;
using D2D1::RoundedRect;
using D2D1::SizeU;
using D2D1::StrokeStyleProperties;
using winrt::check_hresult;

Graphics::Graphics() {
    check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()));
    check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(fonts_.GetAddressOf())));
    auto style = StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                       D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    check_hresult(factory_->CreateStrokeStyle(style, nullptr, 0, &rounded_));
    style.dashStyle=D2D1_DASH_STYLE_DOT;
    check_hresult(factory_->CreateStrokeStyle(style,nullptr,0,&dotted_));
    style.dashStyle=D2D1_DASH_STYLE_CUSTOM;
    style.startCap=style.endCap=style.dashCap=D2D1_CAP_STYLE_FLAT;
    constexpr float dashes[]{4.f,2.f};
    check_hresult(factory_->CreateStrokeStyle(style,dashes,2,&dashed_));
}

bool Graphics::begin(HWND window, float scale, bool& partial) {
    RECT r{};
    GetClientRect(window, &r);
    if (r.right <= 0 || r.bottom <= 0) return false;
    auto pixels = SizeU(r.right, r.bottom);
    if (!target_) {
        partial=false;
        // Leave presentation pacing to the desktop compositor. Waiting for
        // the next refresh in EndDraw also blocks pointer input on this thread.
        constexpr auto present=static_cast<D2D1_PRESENT_OPTIONS>(
            D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS | D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        check_hresult(factory_->CreateHwndRenderTarget(RenderTargetProperties(),
            HwndRenderTargetProperties(window,pixels,present),&windowTarget_));
        target_ = windowTarget_;
        check_hresult(target_->CreateSolidColorBrush(ColorF(0), &brush_));
    }
    if (target_->GetPixelSize().width != pixels.width || target_->GetPixelSize().height != pixels.height) {
        partial=false;
        check_hresult(windowTarget_->Resize(pixels));
    }
    target_->SetDpi(96 * scale, 96 * scale);
    target_->BeginDraw();
    if (!partial) target_->Clear(ColorF(0xFFFFFF));
    return true;
}

void Graphics::end() {
    if (FAILED(target_->EndDraw())) {
        gradient_.Reset();
        glow_.Reset();
        mist_.Reset();
        cover_.Reset();
        fallback_.Reset();
        lyricRuns_={};
        for (auto& run:textRuns_) if (!run.style.runs.empty()) run={};
        brush_.Reset();
        target_.Reset();
        windowTarget_.Reset();
    }
}

Graphics::~Graphics() { releasePanel(); }

void Graphics::releasePanel() {
    panelBrush_.Reset();
    panelTarget_.Reset();
    if (panelDC_) DeleteDC(panelDC_);
    if (panelBitmap_) DeleteObject(panelBitmap_);
    panelDC_=nullptr;
    panelBitmap_=nullptr;
    panelSize_={};
}

Graphics::PanelFrame::PanelFrame(Graphics& g,HWND window,float scale,Rect panel)
    :parent_(g) {
    RECT r{};
    GetClientRect(window,&r);
    auto& target=g.panelTarget_;
    if (!target || g.panelSize_.cx!=r.right || g.panelSize_.cy!=r.bottom) {
        g.releasePanel();
        BITMAPINFO info{};
        info.bmiHeader={sizeof(BITMAPINFOHEADER),r.right,-r.bottom,1,32,BI_RGB};
        g.panelDC_=CreateCompatibleDC(nullptr);
        void* bits{};
        g.panelBitmap_=CreateDIBSection(g.panelDC_,&info,DIB_RGB_COLORS,&bits,nullptr,0);
        if (!g.panelDC_ || !g.panelBitmap_ || !SelectObject(g.panelDC_,g.panelBitmap_))
            winrt::throw_hresult(E_OUTOFMEMORY);
        const auto props=RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
        check_hresult(g.factory_->CreateDCRenderTarget(&props,&target));
        check_hresult(target->BindDC(g.panelDC_,&r));
        g.panelSize_={r.right,r.bottom};
        check_hresult(target->CreateSolidColorBrush(ColorF(0),&g.panelBrush_));
    }
    target_.Swap(g.target_);
    brush_.Swap(g.brush_);
    g.target_=target;
    g.brush_=g.panelBrush_;
    target->SetDpi(96*scale,96*scale);
    target->BeginDraw();
    target->Clear(ColorF(0u,0.f));
    target->SetTransform(Matrix3x2F::Translation(-panel.left,-panel.top));
}

Graphics::PanelFrame::~PanelFrame() {
    const auto result=parent_.panelTarget_->EndDraw();
    parent_.target_.Swap(target_);
    parent_.brush_.Swap(brush_);
    if (FAILED(result)) parent_.releasePanel();
}

bool Graphics::presentPanel(HWND window) {
    if (!panelDC_) return false;
    POINT origin{};
    BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    return UpdateLayeredWindow(window,nullptr,nullptr,&panelSize_,panelDC_,&origin,0,&blend,ULW_ALPHA)!=FALSE;
}

Graphics::ScaleScope::ScaleScope(Graphics& owner,float scale,Point pivot) {
    if (scale==1.f) return;
    target_=owner.target_.Get();
    target_->GetTransform(&previous_);
    target_->SetTransform(Matrix3x2F::Scale(scale,scale,pivot)*previous_);
}

Graphics::ScaleScope::~ScaleScope() {
    if (target_) target_->SetTransform(previous_);
}

void Graphics::clip(Rect r) { target_->PushAxisAlignedClip(r.native(), D2D1_ANTIALIAS_MODE_ALIASED); }
void Graphics::unclip() { target_->PopAxisAlignedClip(); }

ID2D1SolidColorBrush* Graphics::brush(Color c, float opacity) {
    brush_->SetColor(ColorF(c, opacity));
    return brush_.Get();
}

void Graphics::fill(Rect r, Color c, float radius, float opacity) {
    if (radius == 0) target_->FillRectangle(r.native(), brush(c, opacity));
    else target_->FillRoundedRectangle(RoundedRect(r.native(), radius, radius), brush(c, opacity));
}

void Graphics::gradient(Rect r, Color top, Color bottom, float opacity) {
    if (!gradient_ || gradientTop_!=top || gradientBottom_!=bottom || !windowTarget_) {
        D2D1_GRADIENT_STOP colors[]{{0, ColorF(top)}, {1, ColorF(bottom)}};
        Ptr<ID2D1GradientStopCollection> stops;
        check_hresult(target_->CreateGradientStopCollection(colors, 2, &stops));
        check_hresult(target_->CreateLinearGradientBrush(
            LinearGradientBrushProperties({0, r.top}, {0, r.bottom}), stops.Get(), gradient_.ReleaseAndGetAddressOf()));
        gradientTop_=top;
        gradientBottom_=bottom;
    }
    gradient_->SetStartPoint({0,r.top});
    gradient_->SetEndPoint({0,r.bottom});
    gradient_->SetOpacity(opacity);
    target_->FillRectangle(r.native(),gradient_.Get());
}

void Graphics::lyricGlow(Rect bounds,Color accent,float opacity) {
    if (bounds.width()<=0 || bounds.height()<=0) return;
    const Point center{bounds.cx(),bounds.cy()};
    if (!glow_ || glowColor_!=accent || !windowTarget_) {
        const D2D1_GRADIENT_STOP colors[]{{0,ColorF(accent)}, {.5f,ColorF(accent,.38f)}, {1,ColorF(accent,0)}};
        Ptr<ID2D1GradientStopCollection> stops;
        check_hresult(target_->CreateGradientStopCollection(colors,3,&stops));
        check_hresult(target_->CreateRadialGradientBrush(
            D2D1::RadialGradientBrushProperties(center,{0,0},1,1),stops.Get(),glow_.ReleaseAndGetAddressOf()));
        glowColor_=accent;
    }
    glow_->SetCenter(center);
    glow_->SetRadiusX(bounds.width()*.5f);
    glow_->SetRadiusY(bounds.height()*.5f);
    glow_->SetOpacity(opacity);
    target_->FillRectangle(bounds.native(),glow_.Get());
}

void Graphics::outline(Rect r, Color c, float radius, float width) {
    target_->DrawRoundedRectangle(RoundedRect(r.native(), radius, radius), brush(c), width);
}

void Graphics::circle(float x, float y, float radius, Color c, float opacity) {
    target_->FillEllipse(Ellipse({x, y}, radius, radius), brush(c, opacity));
}

void Graphics::line(Point a, Point b, Color c, float width,LineStyle style) {
    target_->DrawLine(a,b,brush(c),width,strokeStyle(style));
}

Graphics::Ptr<ID2D1PathGeometry> Graphics::geometry(std::span<const Point> points,bool closed) {
    Ptr<ID2D1PathGeometry> shape;
    Ptr<ID2D1GeometrySink> sink;
    check_hresult(factory_->CreatePathGeometry(&shape));
    check_hresult(shape->Open(&sink));
    sink->BeginFigure(points.front(),closed?D2D1_FIGURE_BEGIN_FILLED:D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLines(points.data()+1, static_cast<UINT32>(points.size()-1));
    sink->EndFigure(closed?D2D1_FIGURE_END_CLOSED:D2D1_FIGURE_END_OPEN);
    check_hresult(sink->Close());
    return shape;
}

void Graphics::fillPath(std::span<const Point> points,Color color,float opacity) {
    if (points.size()<3) return;
    target_->FillGeometry(geometry(points,true).Get(),brush(color,opacity));
}

void Graphics::path(std::span<const Point> points,Color c,float stroke,LineStyle style) {
    if (points.size()<2) return;
    if (!stroke) return fillPath(points,c,1.f);
    target_->DrawGeometry(geometry(points,false).Get(),brush(c),stroke,strokeStyle(style));
}

// The two ends are on the baseline. Direct2D closes the contour for the
// translucent fill while leaving the baseline out of the stroked ridge.
void Graphics::wave(std::span<const Point> points,Color color,float width,float opacity,bool stepped) {
    if (points.size()<2) return;
    Ptr<ID2D1PathGeometry> curve;
    Ptr<ID2D1GeometrySink> sink;
    check_hresult(factory_->CreatePathGeometry(&curve));
    check_hresult(curve->Open(&sink));
    sink->BeginFigure(points.front(),D2D1_FIGURE_BEGIN_FILLED);
    for (size_t i=1;i<points.size();++i) {
        const auto a=points[i-1],b=points[i];
        const auto middle=(a.x+b.x)*.5f;
        if (stepped) {
            // Each band occupies the entire interval between its two edges.
            const float edge=i==1?a.x:i+1==points.size()?b.x:middle;
            if (i>1) sink->AddLine({edge,a.y});
            sink->AddLine({edge,b.y});
        } else sink->AddBezier(D2D1::BezierSegment({middle,a.y},{middle,b.y},b));
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    check_hresult(sink->Close());
    target_->FillGeometry(curve.Get(),brush(color,.18f*opacity));
    target_->DrawGeometry(curve.Get(),brush(color,opacity),width,stepped?nullptr:rounded_.Get());
}

IDWriteTextFormat* Graphics::textFormat(std::wstring_view value,float size,int weight,Align align) {
    const int script=value.empty()?UiFonts::english:UiFonts::script(value.front());
    auto& format = formats_[{size, weight, align, script==UiFonts::chinese}];
    if (!format) {
        check_hresult(fonts_->CreateTextFormat(uiFonts_.family(script),
            nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight), DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &format));
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format->SetTextAlignment(align == Align::center ? DWRITE_TEXT_ALIGNMENT_CENTER :
            align == Align::right ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        Ptr<IDWriteInlineObject> ellipsis;
        fonts_->CreateEllipsisTrimmingSign(format.Get(), &ellipsis);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        format->SetTrimming(&trim, ellipsis.Get());
    }
    return format.Get();
}

Graphics::Ptr<IDWriteTextLayout> Graphics::makeLayout(std::wstring_view value,IDWriteTextFormat* format,
                                                    float width,float height) {
    Ptr<IDWriteTextLayout> layout;
    check_hresult(fonts_->CreateTextLayout(value.data(),static_cast<UINT32>(value.size()),format,width,height,&layout));
    // Only split runs when building a layout. Cache hits never scan the string.
    UiFonts::runs(value,[&](size_t begin,size_t end,int script) {
        if (script!=UiFonts::script(value.front()))
            check_hresult(layout->SetFontFamilyName(uiFonts_.family(script),
                          {static_cast<UINT32>(begin),static_cast<UINT32>(end-begin)}));
    });
    return layout;
}

namespace {
DWRITE_TEXT_RANGE localRange(const lyrics::StyleRun& run,size_t offset,size_t length) {
    const auto first=std::max(run.begin,offset);
    return {UINT32(first-offset),UINT32(std::min(run.end,offset+length)-first)};
}
void decorate(IDWriteTextLayout* layout,lyrics::Format format,size_t length) {
    for (const auto& run:format.runs) {
        auto range=localRange(run,format.offset,length);
        if (run.style.bold) check_hresult(layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD,range));
        if (run.style.italic) check_hresult(layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC,range));
        if (run.style.strike) check_hresult(layout->SetStrikethrough(TRUE,range));
    }
}
}

bool Graphics::StyledText::matches(lyrics::Format style,ID2D1SolidColorBrush* current) const {
    if (style.runs.empty()) return runs.empty();
    return owner.Get()==current && offset==style.offset && karaoke==style.karaoke &&
           std::equal(runs.begin(),runs.end(),style.runs.begin(),style.runs.end());
}

void Graphics::StyledText::set(Graphics& g,IDWriteTextLayout* layout,lyrics::Format style,std::wstring_view value) {
    if (style.runs.empty() && runs.empty()) return;
    *this={};
    if (style.runs.empty()) return;
    runs.assign(style.runs.begin(),style.runs.end());
    offset=style.offset;
    karaoke=style.karaoke;
    owner=g.brush_;
    std::vector<DWRITE_HIT_TEST_METRICS> hits;
    // The layout and its effects stay shaped between frames. Only the brush
    // colours change when rendering the two halves of the karaoke sweep.
    for (const auto& run:runs) {
        const auto& s=run.style;
        const auto range=localRange(run,offset,value.size());
        const Color normal=karaoke?s.secondary:s.primary;
        const Color sung=karaoke && s.primary!=normal?s.primary:lyrics::Style::inherit;
        size_t inkIndex=0;
        if (normal!=lyrics::Style::inherit || sung!=lyrics::Style::inherit) {
            if (inks.empty() || inks.back().normal!=normal || inks.back().sung!=sung) {
                auto& ink=inks.emplace_back(Ink{normal,sung,{}});
                check_hresult(g.target_->CreateSolidColorBrush(ColorF(0),&ink.brush));
            }
            check_hresult(layout->SetDrawingEffect(inks.back().brush.Get(),range));
            inkIndex=inks.size();
        }
        if (!s.underline) continue;
        // Underline the entire styled span, including spaces. DirectWrite may
        // split it at font or direction changes, so join touching rectangles.
        if (hits.empty()) hits.resize(1);
        UINT32 count{};
        auto measure=[&] {
            return layout->HitTestTextRange(range.startPosition,range.length,0,0,
                                            hits.data(),UINT32(hits.size()),&count);
        };
        auto hr=measure();
        if (count>hits.size()) {
            hits.resize(count);
            hr=measure();
        }
        check_hresult(hr);
        for (UINT32 i=0;i<count;++i) {
            const auto& hit=hits[i];
            if (hit.isTrimmed || !hit.isText || hit.width<=0) continue;
            const float left=hit.left,right=left+hit.width;
            if (!underlines.empty() && underlines.back().ink==inkIndex) {
                auto& last=underlines.back();
                if (left<=last.right+.01f && right>=last.left-.01f) {
                    last.left=std::min(last.left,left);
                    last.right=std::max(last.right,right);
                    continue;
                }
            }
            underlines.push_back({left,right,inkIndex});
        }
    }
    if (underlines.empty()) return;
    DWRITE_OVERHANG_METRICS bounds{};
    check_hresult(layout->GetOverhangMetrics(&bounds));
    float size{};
    check_hresult(layout->GetFontSize(0,&size));
    thickness=.8f*std::max(1.f,std::round(size*.055f));
    const float height=layout->GetMaxHeight();
    const float gap=std::max(1.f,size*.1f-1.f);
    const float top=std::ceil(height+bounds.bottom+gap);
    lineY=std::min(top,std::floor(height-thickness));
    // In a tight row, borrow only the spare space above the glyphs.
    lift=std::min(top-lineY,std::max(0.f,-bounds.top));
}

void Graphics::StyledText::draw(Graphics& g,IDWriteTextLayout* layout,Point origin,Color fallback,
                               float opacity,D2D1_DRAW_TEXT_OPTIONS options,bool sung) const {
    for (const auto& ink:inks) {
        auto color=sung?ink.sung:ink.normal;
        // Video subtitles often rely on an outline for white-on-white or
        // black-on-black text. Use the theme ink in these two extremes.
        const auto r=color>>16,green=(color>>8)&255,b=color&255;
        if (color==lyrics::Style::inherit ||
            (g.darkLyrics_?std::max({r,green,b})<64:std::min({r,green,b})>192)) color=fallback;
        ink.brush->SetColor(ColorF(color,opacity));
    }
    auto* paint=g.brush(fallback,opacity);
    g.target_->DrawTextLayout({origin.x,origin.y-lift},layout,paint,options);
    const float y=origin.y+lineY;
    for (const auto& u:underlines)
        g.target_->FillRectangle(D2D1::RectF(origin.x+u.left,y,origin.x+u.right,y+thickness),
                                 u.ink?inks[u.ink-1].brush.Get():paint);
}

TrackCount Graphics::measureTrackCount(int number,int total,float size) {
    if (number==trackCount_.number && total==trackCount_.total) return trackCount_;
    const auto ordinal=std::to_wstring(number);
    const auto text=ordinal+L"/"+std::to_wstring(total);
    auto layout=makeLayout(text,textFormat(text,size,400,Align::left),4096,64);
    const auto end=static_cast<UINT32>(ordinal.size());
    check_hresult(layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD,{0,end}));
    DWRITE_TEXT_METRICS metrics{};
    check_hresult(layout->GetMetrics(&metrics));
    float slash{},y{};
    DWRITE_HIT_TEST_METRICS hit{};
    check_hresult(layout->HitTestTextPosition(end,FALSE,&slash,&y,&hit));
    return trackCount_={number,total,metrics.width,slash};
}

void Graphics::text(std::wstring_view value, Rect r, float size, Color color, int weight, Align align,
                    bool smooth,float opacity,lyrics::Format style,bool* trimmed) {
    auto checkTrim=[&](IDWriteTextLayout* layout) {
        DWRITE_LINE_METRICS line{};
        UINT32 count{};
        *trimmed=FAILED(layout->GetLineMetrics(&line,1,&count)) || line.isTrimmed;
    };
    if (trimmed) *trimmed=!value.empty();
    if (value.empty() || r.width()<1 || r.height()<=0) return;
    const auto options=smooth?D2D1_DRAW_TEXT_OPTIONS_CLIP|D2D1_DRAW_TEXT_OPTIONS_NO_SNAP:D2D1_DRAW_TEXT_OPTIONS_CLIP;
    auto format=textFormat(value,size,weight,align);
    if (value.size()>128 && style.runs.empty()) {
        auto layout=makeLayout(value,format,r.width(),r.height());
        if (trimmed) checkTrim(layout.Get());
        target_->DrawTextLayout({r.left,r.top},layout.Get(),brush(color,opacity),options);
        return;
    }
    // DirectWrite text shaping is independent of position, DPI and ink.
    // Reuse it across slider moves, scrolling and floating panel repaints.
    const bool fit=uiFonts_.custom() && !smooth && value.size()<=20 && r.width()<size*(value.size()+1);
    auto run=std::find_if(textRuns_.begin(),textRuns_.end(),[&](const TextRun& label) {
        return label.format==format && label.width==r.width() && label.height==r.height() &&
               label.fit==fit && label.text==value && label.style.matches(style,brush_.Get());
    });
    if (run==textRuns_.end()) {
        run=textRuns_.begin()+nextRun_;
        nextRun_=(nextRun_+1)%textRuns_.size();
        // A wider family can clip short labels such as the app name or a
        // duration. Fit modest overflows once per layout, keeping long titles
        // readable with the usual ellipsis and lyric measurements unchanged.
        run->layout=makeLayout(value,format,fit?4096.f:r.width(),r.height());
        decorate(run->layout.Get(),style,value.size());
        if (fit) {
            DWRITE_TEXT_METRICS metrics{};
            check_hresult(run->layout->GetMetrics(&metrics));
            if (metrics.width>r.width() && metrics.width<=r.width()*1.35f)
                check_hresult(run->layout->SetFontSize(size*(r.width()-.5f)/metrics.width,
                                                       {0,static_cast<UINT32>(value.size())}));
            check_hresult(run->layout->SetMaxWidth(r.width()));
        }
        run->style.set(*this,run->layout.Get(),style,value);
        run->fit=fit;
        run->format=format;
        run->width=r.width();
        run->height=r.height();
        run->text=value;
    }
    if (trimmed) checkTrim(run->layout.Get());
    run->style.draw(*this,run->layout.Get(),{r.left,r.top},color,opacity,options);
}

Graphics::Ptr<IDWriteTextLayout> Graphics::infoLayout(std::wstring_view value,float width,float size,bool heading) {
    const auto format=textFormat(value,size,heading?600:400,Align::left);
    auto layout=makeLayout(value,format,width,1e6f);
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    return layout;
}

void Graphics::drawInfoLine(IDWriteTextLayout* layout,Rect r,Color color,Color highlight,
                            UINT32 start,UINT32 count) {
    if (count) {
        std::array<DWRITE_HIT_TEST_METRICS,8> boxes{};
        UINT32 n{};
        layout->HitTestTextRange(start,count,r.left,r.top,boxes.data(),static_cast<UINT32>(boxes.size()),&n);
        for (size_t i=0;i<std::min<size_t>(n,boxes.size());++i) {
            const auto& b=boxes[i];
            fill({b.left,b.top,b.left+b.width,b.top+b.height},highlight,1,.28f);
        }
    }
    target_->DrawTextLayout({r.left,r.top},layout,brush(color),D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Graphics::trackTags(Rect bounds,std::wstring_view artist,std::wstring_view album,float size,Color color) {
    // Keep the pair centered and let the longer field use space left by a
    // short one. Measure only when a tag or the font changes.
    auto measure=[&](Label& label,std::wstring_view value) {
        value=value.substr(0,256);
        if (label.layout && label.fontSize==size && label.value==value) return;
        label.value=value;
        label.fontSize=size;
        label.layout=makeLayout(value,textFormat(value,size,400,Align::left),4096,64);
        DWRITE_TEXT_METRICS metrics{};
        check_hresult(label.layout->GetMetrics(&metrics));
        label.width=std::ceil(metrics.width)+1;
    };
    measure(artistLabel_,artist);
    measure(albumLabel_,album);
    const float iconSize=size+1, lead=iconSize+4, gap=bounds.width()<240?10.f:16.f;
    const float room=bounds.width()-lead*2-gap;
    const float left=std::min(artistLabel_.width,std::max(room*.5f,room-albumLabel_.width));
    const float right=std::min(albumLabel_.width,room-left);
    float x=bounds.cx()-(left+right+lead*2+gap)*.5f;
    auto draw=[&](Label& label,Icon id,float width) {
        icon(id,x+iconSize*.5f,bounds.cy(),iconSize,color);
        auto& layout=label.layout;
        if (layout->GetMaxWidth()!=width) check_hresult(layout->SetMaxWidth(width));
        if (layout->GetMaxHeight()!=bounds.height()) check_hresult(layout->SetMaxHeight(bounds.height()));
        target_->DrawTextLayout({x+lead,bounds.top},layout.Get(),brush(color),D2D1_DRAW_TEXT_OPTIONS_CLIP);
        x+=lead+width+gap;
    };
    draw(artistLabel_,Icon::artist,left);
    draw(albumLabel_,Icon::album,right);
}

float Graphics::lyricWidth(std::wstring_view text,float size,lyrics::Format style) {
    if (text.empty()) return 0;
    DWRITE_TEXT_METRICS metrics{};
    auto layout=infoLayout(text,100000.f,size,true);
    decorate(layout.Get(),style,text.size());
    check_hresult(layout->GetMetrics(&metrics));
    return metrics.width;
}

std::vector<UINT> Graphics::lyricBreaks(std::wstring_view text,float width,float size,lyrics::Format style) {
    // DirectWrite wraps at word and glyph-cluster boundaries. Keep UTF-16
    // offsets into the original phrase so its timestamps remain unchanged.
    auto layout=infoLayout(text,std::max(1.f,width-2),size,true);
    decorate(layout.Get(),style,text.size());
    DWRITE_TEXT_METRICS metrics{};
    check_hresult(layout->GetMetrics(&metrics));
    if (metrics.lineCount<=1) return {static_cast<UINT>(text.size())};
    std::vector<DWRITE_LINE_METRICS> lines(metrics.lineCount);
    UINT count{};
    check_hresult(layout->GetLineMetrics(lines.data(),metrics.lineCount,&count));
    // Balance a short trailing fragment without increasing the number of rows.
    if (count<=5 && lines.back().length*2<lines.front().length) {
        const float tail=float(lines.back().length)/lines.front().length;
        const float target=width*(count-1+tail)/count+size;
        if (target<width-2) {
            check_hresult(layout->SetMaxWidth(target));
            check_hresult(layout->GetMetrics(&metrics));
            if (metrics.lineCount==count) check_hresult(layout->GetLineMetrics(lines.data(),count,&count));
        }
    }
    std::vector<UINT> ends;
    ends.reserve(count);
    UINT end=0;
    for (const auto& line:lines) ends.push_back(end+=line.length);
    return ends;
}

bool Graphics::lyricText(std::wstring_view value,Rect r,float size,Color base,Color accent,
                         const lyrics::Highlight& progress,float pan,float opacity,lyrics::Format style) {
    if (value.empty() || r.width()<1) return false;
    // Both the outgoing and incoming line can be highlighted while scrolling.
    // Moving a row can change its computed height by a fraction of a pixel.
    auto matches=[&](const LyricRun& run) {
        return run.layout && run.size==size && std::abs(run.height-r.height())<.001f &&
               run.value==value && run.style.matches(style,brush_.Get());
    };
    if (!matches(currentLyric())) {
        lyricIndex_^=1;
        auto& run=currentLyric();
        if (!matches(run)) {
            run.layout=makeLayout(value,textFormat(value,size,600,Align::left),100000.f,r.height());
            decorate(run.layout.Get(),style,value.size());
            run.style.set(*this,run.layout.Get(),style,value);
            DWRITE_TEXT_METRICS metrics{};
            check_hresult(run.layout->GetMetrics(&metrics));
            run.width=metrics.widthIncludingTrailingWhitespace;
            run.value=value;
            run.size=size;
            run.height=r.height();
        }
    }
    auto& run=currentLyric();
    const auto width=run.width;
    auto position=[&](size_t offset) {
        if (!offset) return 0.f;
        if (offset>=value.size()) return width;
        float x{},y{};
        DWRITE_HIT_TEST_METRICS hit{};
        check_hresult(run.layout->HitTestTextPosition(static_cast<UINT32>(offset),FALSE,&x,&y,&hit));
        return x;
    };
    const auto fill=std::lerp(position(progress.begin),position(progress.end),progress.fraction);
    const float overflow=std::max(0.f,width-r.width());
    const float offset=pan>=0?pan*overflow:std::clamp(fill-r.width()*.6f,0.f,overflow);
    const float x=overflow>0?r.left-offset:r.cx()-width*.5f;
    const float cut=fill<=0?r.left:fill>=width?r.right:std::clamp(x+fill,r.left,r.right);
    auto part=[&](float left,float right,Color color,bool sung) {
        if (right<=left) return;
        clip({left,r.top,right,r.bottom});
        run.style.draw(*this,run.layout.Get(),{x,r.top},color,opacity,D2D1_DRAW_TEXT_OPTIONS_NO_SNAP,sung);
        unclip();
    };
    part(r.left,cut,accent,true);
    part(cut,r.right,base,false);
    return overflow>0;
}

namespace {
// Use the same vector mark for the title bar, About and Windows icons.
void paintLogo(ID2D1RenderTarget* target,ID2D1SolidColorBrush* paint,Rect r,Color background,Color ink) {
    const float unit=r.width()/248;
    paint->SetColor(ColorF(background));
    target->FillRoundedRectangle(RoundedRect(r.native(),66*unit,66*unit),paint);
    paint->SetColor(ColorF(ink));
    constexpr float heights[]{64,120,176,128,72};
    for (int i=0;i<5;++i) {
        auto bar=box(r.cx()+(i-2)*38*unit,r.cy(),24*unit,heights[i]*unit);
        target->FillRoundedRectangle(RoundedRect(bar.native(),12*unit,12*unit),paint);
    }
}
}

void Graphics::logo(Rect bounds,Color background,Color ink) {
    paintLogo(target_.Get(),brush(background),bounds,background,ink);
}

HICON Graphics::windowIcon(int size,Color background,Color ink) const {
    // Render directly to premultiplied BGRA. No per-theme files or shell
    // cache writes are needed when changing theme or switching monitors.
    Ptr<IWICImagingFactory> wic;
    Ptr<IWICBitmap> image;
    Ptr<ID2D1RenderTarget> target;
    Ptr<ID2D1SolidColorBrush> paint;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&wic)));
    check_hresult(wic->CreateBitmap(size,size,GUID_WICPixelFormat32bppPBGRA,WICBitmapCacheOnLoad,&image));
    check_hresult(factory_->CreateWicBitmapRenderTarget(image.Get(),RenderTargetProperties(),&target));
    check_hresult(target->CreateSolidColorBrush(ColorF(0),&paint));
    target->SetDpi(96,96);
    target->BeginDraw();
    target->Clear(ColorF(0u,0.f));
    const float side=static_cast<float>(size);
    paintLogo(target.Get(),paint.Get(),Rect{0,0,side,side}.inset(side/64),background,ink);
    check_hresult(target->EndDraw());
    std::vector<BYTE> pixels(size*size*4);
    check_hresult(image->CopyPixels(nullptr,4*size,static_cast<UINT>(pixels.size()),pixels.data()));
    ICONINFO info{};
    info.fIcon=TRUE;
    info.hbmColor=CreateBitmap(size,size,1,32,pixels.data());
    std::fill(pixels.begin(),pixels.end(),BYTE{});
    info.hbmMask=CreateBitmap(size,size,1,1,pixels.data());
    auto icon=info.hbmColor && info.hbmMask ? CreateIconIndirect(&info) : nullptr;
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    return icon;
}

void Graphics::icon(Icon icon, float x, float y, float size, Color c) {
    Matrix3x2F base;
    target_->GetTransform(&base);
    const auto s = size / 24;
    target_->SetTransform(Matrix3x2F::Scale(s, s) * Matrix3x2F::Translation(x - 12*s, y - 12*s) * base);
    auto stroke = [&](std::initializer_list<Point> points, float w = 1.9f) { path(points, c, w); };
    switch (icon) {
    case Icon::wave:
        for (int i = 0; i < 5; ++i) {
            constexpr float h[]{3, 6, 10, 7, 3};
            line({2.f + 5*i, 12-h[i]}, {2.f + 5*i, 12+h[i]}, c, 2.8f);
        }
        break;
    case Icon::search:
        target_->DrawEllipse(Ellipse({10.2f,10.2f},7.1f,7.1f),brush(c),2.1f);
        line({15.4f,15.4f},{21,21},c,2.4f);
        break;
    case Icon::filter:
        path({{3,4},{21,4},{21,6},{14,13},{14,19},{10,21},{10,13},{3,6}},c);
        break;
    case Icon::edit:
        stroke({{3,21},{4.2f,15.8f},{16.8f,3.2f},{20.8f,7.2f},{8.2f,19.8f},{3,21}});
        stroke({{14,6},{18,10}});
        break;
    case Icon::add:
        line({4,12}, {20,12}, c, 2.2f);
        line({12,4}, {12,20}, c, 2.2f);
        break;
    case Icon::folder:
        stroke({{4,20},{2,18},{2,5},{3,4},{9,4},{12,7},{20,7},{22,9},{22,18},{20,20},{4,20}});
        break;
    case Icon::folderPlus:
        stroke({{5,20.5f},{3.5f,20.1f},{2.4f,19},{2,17.5f},{2,6.5f},{2.4f,5},{3.5f,3.9f},
                {5,3.5f},{9,3.5f},{12,6.5f},{19,6.5f},{20.5f,6.9f},{21.6f,8},{22,9.5f},
                {22,17.5f},{21.6f,19},{20.5f,20.1f},{19,20.5f},{5,20.5f}},2.1f);
        line({8.5f,13.5f},{15.5f,13.5f},c,2.1f);
        line({12,10},{12,17},c,2.1f);
        break;
    case Icon::trash:
        stroke({{8,6},{8.8f,3.6f},{9.7f,2.8f},{14.3f,2.8f},{15.2f,3.6f},{16,6}},2.1f);
        line({3,6},{21,6},c,2.2f);
        stroke({{5,6},{5.8f,18.5f},{6.3f,20},{7.4f,21},{9,21.3f},{15,21.3f},
                {16.6f,21},{17.7f,20},{18.2f,18.5f},{19,6}},2.1f);
        line({9.7f,10},{10,17.2f},c,1.9f);
        line({14.3f,10},{14,17.2f},c,1.9f);
        break;
    case Icon::more:
        for (auto a : {4.f, 12.f, 20.f}) circle(a, 12, 1.9f, c);
        break;
    case Icon::close:
        line({5,5}, {19,19}, c, 1.7f);
        line({5,19}, {19,5}, c, 1.7f);
        break;
    case Icon::minimize: line({4,12}, {20,12}, c, 1.6f); break;
    case Icon::maximize: outline({5,5,19,19}, c, 1, 1.6f); break;
    case Icon::restore:
        outline({4,8,16,20}, c, 1, 1.6f);
        stroke({{8,8},{8,4},{20,4},{20,16},{16,16}}, 1.6f);
        break;
    case Icon::play:
        path({{6,4},{7,3.3f},{8,3.3f},{20.5f,11},{21,12},{20.5f,13},
              {8,20.7f},{7,20.7f},{6,20}}, c);
        break;
    case Icon::pause:
        fill({5,4,10,20}, c, 1.4f);
        fill({14,4,19,20}, c, 1.4f);
        break;
    case Icon::previous:
    case Icon::next:
        if (icon == Icon::previous)
            target_->SetTransform(Matrix3x2F::Scale(-s, s) * Matrix3x2F::Translation(x+12*s,y-12*s) * base);
        path({{4,5},{5,4.5f},{6,4.7f},{16,11},{16.5f,12},{16,13},{6,19.3f},{5,19.5f},{4,19}}, c);
        fill({17,4.5f,20,19.5f}, c, 1);
        break;
    case Icon::unpin:
        path({{7,3},{17,3},{17,8},{21,13},{21,15},{3,15},{3,13},{7,8}},c);
        line({12,14},{12,22},c,2.4f);
        break;
    case Icon::pin:
        target_->SetTransform(Matrix3x2F::Rotation(38,{12,12}) *
            Matrix3x2F::Scale(s,s) * Matrix3x2F::Translation(x-12*s,y-12*s) * base);
        stroke({{8,3},{16,3},{16,8},{20,13},{20,14},{4,14},{4,13},{8,8},{8,3}});
        line({6,3},{18,3},c,1.9f);
        line({12,14},{12,22},c,1.9f);
        break;
    case Icon::hideList:
    case Icon::showList:
        outline({2,3.5f,22,20.5f},c,3,1.7f);
        line({9,4},{9,20},c,1.7f);
        if (icon==Icon::hideList) stroke({{17,8.5f},{13.5f,12},{17,15.5f}});
        else stroke({{13.5f,8.5f},{17,12},{13.5f,15.5f}});
        break;
    case Icon::mini:
        outline({2,4,22,20},c,2,1.8f);
        fill({11,11,19,17},c,1);
        break;
    case Icon::expand:
        stroke({{3,10},{3,4},{9,4}});
        stroke({{15,4},{21,4},{21,10}});
        stroke({{3,14},{3,20},{9,20}});
        stroke({{15,20},{21,20},{21,14}});
        break;
    case Icon::sun:
        target_->DrawEllipse(Ellipse({12,12},4.3f,4.3f),brush(c),1.9f);
        for (int i=0; i<8; ++i) {
            float a=i*.78539816f, dx=std::cos(a),dy=std::sin(a);
            line({12+7.6f*dx,12+7.6f*dy},{12+10.3f*dx,12+10.3f*dy},c,1.9f);
        }
        break;
    case Icon::moon:
        stroke({{10,3},{6,5},{3.8f,8.3f},{3,12},{3.8f,15.8f},{6.5f,19},{10,20.7f},
                {14,20.8f},{18,19},{20.8f,15},{17,15.5f},{13.6f,14.3f},{10.7f,11.4f},
                {9.5f,7.5f},{10,3}});
        break;
    case Icon::letter:
        stroke({{4,21},{11,3},{13,3},{20,21}},2.4f);
        line({7,14},{17,14},c,2.4f);
        break;
    case Icon::number:
        for (float offset:{0.f,7.f}) {
            line({10+offset,3},{7+offset,21},c,2.2f);
            line({3,8.5f+offset},{21,8.5f+offset},c,2.2f);
        }
        break;
    case Icon::fileSize:
        fill({2,14,7,21},c,1.3f);
        fill({9.5f,9,14.5f,21},c,1.3f);
        fill({17,3,22,21},c,1.3f);
        break;
    case Icon::calendar:
        outline({2.5f,5,21.5f,21},c,3,2);
        line({3,10},{21,10},c,2);
        for (float pin:{7.f,17.f}) line({pin,2},{pin,7},c,2);
        fill({6,13,10,17},c,1);
        break;
    case Icon::artist:
        target_->DrawEllipse(Ellipse({12,7},4.5f,4.5f),brush(c),2);
        stroke({{3,21},{3.8f,17.5f},{6,15},{9,14},{15,14},{18,15},{20.2f,17.5f},{21,21}},2.1f);
        break;
    case Icon::album:
        target_->DrawEllipse(Ellipse({12,12},9.6f,9.6f),brush(c),2);
        target_->DrawEllipse(Ellipse({12,12},3.1f,3.1f),brush(c),2);
        stroke({{5.6f,11},{6.3f,9},{7.6f,7.3f},{9.5f,6.1f}},1.6f);
        stroke({{18.4f,13},{17.7f,15},{16.4f,16.7f},{14.5f,17.9f}},1.6f);
        break;
    case Icon::clock:
        target_->DrawEllipse(Ellipse({12,12},9.6f,9.6f),brush(c),2);
        stroke({{12,6},{12,12},{16,14.5f}},2);
        break;
    case Icon::ascending:
    case Icon::descending: {
        const float tip=icon==Icon::ascending?3.f:21.f;
        const float tail=icon==Icon::ascending?9.f:15.f;
        line({12,3},{12,21},c,2.4f);
        stroke({{6,tail},{12,tip},{18,tail}},2.4f);
        break;
    }
    case Icon::refresh:
        stroke({{3.2f,10.3f},{4.7f,7},{7.5f,4.5f},{11,3.5f},{14.8f,3.8f},{17.8f,5.6f},{21,9}});
        stroke({{21,4},{21,9},{16,9}});
        stroke({{20.8f,13.7f},{19.3f,17},{16.5f,19.5f},{13,20.5f},{9.2f,20.2f},{6.2f,18.4f},{3,15}});
        stroke({{3,20},{3,15},{8,15}});
        break;
    case Icon::equalizer:
        for (auto pt : {Point{4,9},Point{12,15},Point{20,7}}) {
            line({pt.x,3},{pt.x,21},c,1.9f);
            circle(pt.x,pt.y,3.15f,c);
        }
        break;
    case Icon::chevron: stroke({{9,5},{16,12},{9,19}},2.3f); break;
    case Icon::down: stroke({{5,9},{12,16},{19,9}},2.3f); break;
    case Icon::reverse:
        line({3,6},{14,6},c,2);
        line({3,12},{12,12},c,2);
        line({3,18},{10,18},c,2);
        stroke({{14,9},{18,5},{22,9}});
        line({18,5},{18,20},c,2);
        break;
    case Icon::order:
        line({3,5}, {17,5}, c, 2);
        line({3,11}, {17,11}, c, 2);
        line({3,17}, {21,17}, c, 2);
        stroke({{17,13},{21,17},{17,21}});
        break;
    case Icon::repeat:
    case Icon::loop:
        stroke({{2,12},{2,9},{3,7},{5,6},{20,6}});
        stroke({{17,3},{20,6},{17,9}});
        stroke({{22,12},{22,15},{21,17},{19,18},{4,18}});
        stroke({{7,15},{4,18},{7,21}});
        if (icon == Icon::repeat) stroke({{10.7f,11},{12.5f,9.5f},{12.5f,14.5f}}, 1.6f);
        break;
    case Icon::shuffle:
        stroke({{3,6},{6,6},{8,7},{10,10}});
        stroke({{14,14},{16,17},{18,18},{22,18}});
        stroke({{3,18},{6,18},{8,17},{16,7},{18,6},{22,6}});
        stroke({{19,3},{22,6},{19,9}});
        stroke({{19,15},{22,18},{19,21}});
        break;
    case Icon::muted:
    case Icon::speaker:
        stroke({{3,9},{7,9},{12,5},{12,19},{7,15},{3,15},{3,9}});
        if (icon == Icon::muted) {
            stroke({{16,10},{21,15}});
            stroke({{21,10},{16,15}});
        } else {
            stroke({{16,9},{17,10.5f},{17,13.5f},{16,15}});
            stroke({{19,5.5f},{20.7f,8.5f},{21.2f,12},{20.7f,15.5f},{19,18.5f}});
        }
        break;
    case Icon::note:
        fill({6,5,8,18}, c);
        fill({18,3,20,16}, c);
        path({{6,5},{20,2},{20,6},{6,9}}, c);
        target_->FillEllipse(Ellipse({4.4f,18.5f}, 3.6f, 3), brush(c));
        target_->FillEllipse(Ellipse({16.4f,16.2f}, 3.6f, 3), brush(c));
        break;
    }
    target_->SetTransform(base);
}

namespace {
struct RGB {
    float r, g, b;
    Color pixel(float grain) const {
        auto ch = [grain](float v) { return static_cast<unsigned>(std::clamp(v + grain, 0.f, 255.f)); };
        return 0xFF000000u | (ch(r) << 16) | (ch(g) << 8) | ch(b);
    }
};

RGB rgb(Color c) {
    return {float((c>>16)&255),float((c>>8)&255),float(c&255)};
}

RGB mix(RGB a, RGB b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    return {a.r + t * (b.r - a.r), a.g + t * (b.g - a.g), a.b + t * (b.b - a.b)};
}

constexpr int mistWidth=MistField::viewWidth,mistHeight=MistField::viewHeight;

// Prepare the per-theme colour ramp only when the theme or density changes.
// Interpolate the two concentration fields before the 8-bit colour lookup.
void mistTints(const MistPalette& p,std::vector<Color>& tints) {
    tints.resize(mistHeight*256);
    const bool dark=p.paper<0x808080;
    const auto sky=rgb(p.sky);
    const auto dusk=mix(rgb(p.dusk),rgb(p.accent),.5f);
    const auto glow=mix(rgb(p.horizon),rgb(0xF8F8FF),.68f);
    const float strength=p.density*.01f;
    // Boost contrast only above 50% density.
    const float upper=std::max(0.f,2*strength-1);
    const float boost=upper*upper;
    const float skyWeight=strength*(dark?.08f:.24f+.14f*boost);
    for (int j=0;j<mistHeight;++j) {
        const float y=float(j)/mistHeight;
        const auto paper=mix(mix(rgb(p.top),rgb(p.bottom),y),rgb(p.paper),.52f);
        const auto base=mix(paper,sky,skyWeight*(1-.45f*y));
        const auto shade=mix(sky,dusk,.16f+.15f*y);
        const auto light=dark?mix(glow,dusk,.10f+.2f*y):rgb(0xFFFFFF);
        for (int i=0;i<256;++i) {
            const float cloud=i/255.f;
            const auto color=mix(base,shade,strength*(dark?.26f:.32f)*cloud*(1-cloud));
            // Lift wisps against dark backgrounds. Against a brighter sky,
            // preserve gradations in cloud tops that would otherwise clip to white.
            const float highlight=strength*(dark?.36f:2.25f)*cloud*cloud;
            const float amount=dark?highlight+.12f*boost*cloud:
                std::lerp(std::min(1.f,highlight),cloud*(2-cloud),boost);
            tints[j*256+i]=mix(color,light,amount).pixel(.5f);
        }
    }
}

// Original mountain-and-lake artwork, rasterized once at high resolution.
std::vector<Color> landscape(int n,const CoverPalette& palette) {
    std::vector<Color> pixels(n * n);
    std::mt19937 rng(72);
    auto noise = [&] { return float(rng() % 10001) * 0.0002f - 1; };
    constexpr float horizon = .655f;
    constexpr float sunX = .655f, sunY = .356f;
    // A few ridgelines, from the hazy far peaks to the nearer shores.
    constexpr float peaks[][11] = {
        {.45f,.42f,.49f,.44f,.49f,.465f,.52f,.48f,.435f,.46f,.4f},
        {.32f,.38f,.37f,.46f,.48f,.555f,.57f,.545f,.49f,.52f,.48f},
        {.49f,.51f,.535f,.58f,.59f,.61f,.57f,.55f,.48f,.415f,.37f},
        {.44f,.47f,.55f,.565f,.62f,.65f,.67f,.69f,.68f,.69f,.70f},
        {.76f,.74f,.72f,.70f,.69f,.66f,.645f,.592f,.56f,.52f,.46f},
        {.52f,.58f,.62f,.65f,.68f,.69f,.72f,.75f,.74f,.74f,.74f},
        {.79f,.78f,.76f,.74f,.72f,.695f,.665f,.64f,.615f,.56f,.54f}
    };
    const RGB sky=rgb(palette.sky), dusk=rgb(palette.dusk), glow=rgb(palette.horizon), sun=rgb(palette.sun);
    const RGB distant=rgb(palette.distant), middle=rgb(palette.middle), bank=rgb(palette.nearShore);
    const RGB dark=rgb(palette.foreground);
    const RGB ridges[]={distant,mix(distant,middle,.34f),mix(distant,middle,.64f),middle,
                        mix(middle,bank,.34f),mix(middle,bank,.67f),bank};
    const RGB haze=mix(middle,dusk,.59f), lake=mix(middle,dusk,.42f), deep=mix(middle,bank,.36f);
    const RGB halo=mix(glow,sun,.46f), reflection=mix(glow,dusk,.3f), glitter=mix(glow,sun,.76f);
    const RGB pines=mix(bank,dark,.52f);
    std::vector<float> ripple(n);
    for (auto& v : ripple) v = noise();
    for (int i = 0; i < n; ++i) {
        float x = float(i) / n;
        int k = static_cast<int>(x * 10);
        float top[7]{};
        for (int j = 0; j < 7; ++j) {
            float t = x*10 - k;
            top[j] = peaks[j][k] * (1-t) + peaks[j][k+1]*t +
                .007f * std::sin(x * 81 + j*5) + .003f * std::sin(x * 173 + j*8) +
                .002f * std::cos(x * 385 + j*2) + .002f * noise();
        }
        float shore = .992f - .19f*x - .05f*std::cos(6*x + .7f) - .09f*std::pow(x, 6.f);
        float pine = (.035f + x*x*.20f) * (.72f + .25f*noise());
        float trees = shore - pine * std::pow(std::abs(std::sin(109*x + std::sin(50*x))), 5.f);
        // Work front-to-back. Only visible sky and water need the costly
        // exponential shading. Keep the seeded noise sequence unchanged.
        const float bankY=.79f + .43f*x + .012f*std::sin(31*x);
        const float dx=x-sunX;
        for (int l = 0; l < n; ++l) {
            const float y=float(l)/n;
            RGB color;
            if (y>shore || y>bankY+.012f*noise()) {
                color=mix(bank,dark,(y-.78f)*4);
            } else if (y>trees && x>.69f) {
                color=pines;
            } else if (y>=horizon) {
                float depth = (y-horizon)*3;
                float sunlight = std::exp(-std::abs(dx + .033f*ripple[l])*9);
                color = mix(lake,deep,depth);
                color = mix(color,reflection,(1-depth)*sunlight);
                float wave = std::sin(x * (130 + 60*ripple[l]) + 700*ripple[l]);
                color = mix(color,glitter,std::max(0.f, wave-.4f) *
                    (sunlight + .12f) * std::max(0.f, ripple[l]+.3f));
            } else {
                int j=6;
                while (j>=0 && y<=top[j]) --j;
                if (j>=0) color=mix(ridges[j],haze,.26f*(y-top[j])/.14f);
                else {
                    const float dy=y-sunY,dist=std::sqrt(dx*dx+dy*dy);
                    color=mix(sky,dusk,y*2.15f);
                    color=mix(color,glow,(y-.23f)*3.5f);
                    color=dist<.076f?sun:mix(color,halo,.76f*std::exp(-dist*5.5f));
                }
            }
            pixels[l*n+i] = color.pixel(noise() * 4.f);
        }
    }
    return pixels;
}
}

void Graphics::lyricMist(Rect bounds,const MistPalette& palette,const MistField& field,float opacity) {
    float dpiX,dpiY;
    target_->GetDpi(&dpiX,&dpiY);
    bounds.left=std::round(bounds.left*dpiX/96)*(96/dpiX);
    if (!palette.density) {
        // Reuse the player's gradient and paper tint without preparing any
        // cloud data. Preserve their combined opacity during the header fade.
        const float paper=.52f*opacity;
        gradient(bounds,palette.top,palette.bottom,(opacity-paper)/(1-paper));
        fill(bounds,palette.paper,0,paper);
        return;
    }
    // A paused field keeps its pixels even if the render target is recreated.
    const bool recolour=mistTints_.empty() || mistPalette_!=palette;
    if (recolour) mistTints(palette,mistTints_);
    if (recolour || mistRevision_!=field.revision) {
        field.tint(mistTints_,mistPixels_);
        if (mist_) check_hresult(mist_->CopyFromMemory(nullptr,mistPixels_.data(),mistWidth*4));
        mistPalette_=palette;
        mistRevision_=field.revision;
    }
    if (!mist_) {
        const auto props=BitmapProperties(PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE));
        check_hresult(target_->CreateBitmap(SizeU(mistWidth,mistHeight),mistPixels_.data(),mistWidth*4,
                                            props,&mist_));
    }
    target_->DrawBitmap(mist_.Get(),bounds.native(),opacity,D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

Graphics::Ptr<ID2D1Bitmap> Graphics::artwork(std::vector<unsigned char>& bytes) {
    Ptr<IWICImagingFactory> wic;
    Ptr<IWICStream> stream;
    Ptr<IWICBitmapDecoder> decoder;
    Ptr<IWICBitmapFrameDecode> frame;
    Ptr<IWICFormatConverter> converted;
    Ptr<ID2D1Bitmap> bitmap;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
    check_hresult(wic->CreateStream(&stream));
    check_hresult(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size())));
    check_hresult(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder));
    check_hresult(decoder->GetFrame(0, &frame));
    UINT width{},height{};
    check_hresult(frame->GetSize(&width,&height));
    if (!width || !height) winrt::throw_hresult(E_FAIL);
    IWICBitmapSource* source=frame.Get();
    Ptr<IWICBitmapScaler> scaled;
    constexpr UINT edge=1024;
    if (std::max(width,height)>edge) {
        const auto ratio=static_cast<double>(edge)/std::max(width,height);
        check_hresult(wic->CreateBitmapScaler(&scaled));
        check_hresult(scaled->Initialize(frame.Get(),std::max(1u,static_cast<UINT>(width*ratio)),
            std::max(1u,static_cast<UINT>(height*ratio)),WICBitmapInterpolationModeLinear));
        source=scaled.Get();
    }
    check_hresult(wic->CreateFormatConverter(&converted));
    check_hresult(converted->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    check_hresult(target_->CreateBitmapFromWicBitmap(converted.Get(), &bitmap));
    return bitmap;
}

void Graphics::changeCover(std::vector<unsigned char> bytes,std::string_view key) {
    coverKey_=key;
    if (encoded_==bytes) return;
    encoded_ = std::move(bytes);
    cover_.Reset();
}

bool Graphics::drawThumbnail(Rect r,Thumbnail& thumbnail) {
    if (thumbnail.bytes.empty()) return false;
    if (!thumbnail.bitmap || thumbnail.target!=target_.Get()) {
        try {
            thumbnail.bitmap=artwork(thumbnail.bytes);
            thumbnail.target=target_.Get();
        } catch (const winrt::hresult_error& e) {
            if (e.code()!=D2DERR_RECREATE_TARGET) thumbnail.bytes.clear();
            return false;
        }
    }
    coverBitmap(r,thumbnail.bitmap.Get(),5);
    return true;
}

void Graphics::coverBitmap(Rect r,ID2D1Bitmap* bitmap,float radius) {
    Ptr<ID2D1BitmapBrush> art;
    check_hresult(target_->CreateBitmapBrush(bitmap,&art));
    const auto size=bitmap->GetSize();
    const auto edge=std::min(size.width,size.height);
    const float sx=r.width()/edge,sy=r.height()/edge;
    art->SetTransform(Matrix3x2F(sx,0,0,sy,r.cx()-size.width*sx/2,r.cy()-size.height*sy/2));
    target_->FillRoundedRectangle(RoundedRect(r.native(),radius,radius),art.Get());
}

void Graphics::cover(Rect r,const CoverPalette& palette) {
    if (!cover_ && !encoded_.empty()) {
        try { cover_ = artwork(encoded_); }
        catch (const winrt::hresult_error& e) {
            // A lost D2D target is temporary. Recreate from the same JPEG
            // when the render target is replaced on the next paint.
            if (e.code()!=D2DERR_RECREATE_TARGET) encoded_.clear();
        }
    }
    // Retain only the current landscape. Theme changes never recolor or
    // decode an embedded cover, and hidden presets cost no bitmap memory.
    if (!cover_ && (!fallback_ || fallbackPalette_!=palette)) {
        constexpr int n=640;
        auto pixels=landscape(n,palette);
        auto props=BitmapProperties(PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE));
        check_hresult(target_->CreateBitmap(SizeU(n,n),pixels.data(),n*4,props,&fallback_));
        fallbackPalette_=palette;
    }
    const auto bitmap=cover_?cover_.Get():fallback_.Get();
    Rect shadow = r;
    // The spectrum repaints independently, eight units below the cover.
    // Keep the shadow inside the gap to avoid flashing along its top edge.
    shadow.top += 4;
    shadow.bottom += 4;
    for (int j = 0; j < 10; ++j)
        fill(shadow.inset(6.f-j),palette.foreground,16 + float(j)/2,(10-j)*.004f);
    // Sample the centered crop directly into the rounded rectangle.
    // A full offscreen layer and geometry mask per repaint are unnecessary.
    coverBitmap(r,bitmap,16);
    if (!cover_) {
        for (auto p : {Point{.21f,.24f}, Point{.275f,.204f}, Point{.32f,.25f}}) {
            float x = r.left + r.width()*p.x, y = r.top + r.height()*p.y;
            float s = r.width() * (p.x > .3f ? .011f : .016f);
            path({{x-s,y-s*.4f},{x-s*.4f,y-s*.35f},{x,y},{x+s*.4f,y-s*.43f},{x+s,y-s*.6f}},
                 palette.nearShore,s*.31f);
        }
    }
}

void Graphics::emptyArt(float x, float y, Color accent, Color light) {
    circle(x, y, 54, light);
    for (auto p : {Point{x-57,y-27}, Point{x+53,y+23}, Point{x+44,y-42}}) {
        float s = p.x < x ? 5.f : 3.5f;
        path({{p.x-s,p.y},{p.x-1,p.y-1},{p.x,p.y-s},{p.x+1,p.y-1},
              {p.x+s,p.y},{p.x+1,p.y+1},{p.x,p.y+s},{p.x-1,p.y+1}}, accent);
    }
    target_->SetTransform(Matrix3x2F::Rotation(-12, {x,y}));
    fill(box(x-6,y-3,58,68), accent, 10, .37f);
    target_->SetTransform(Matrix3x2F::Rotation(10, {x,y}));
    fill(box(x+5,y+6,58,68), accent, 10, .22f);
    fill(box(x+5,y+3,58,68), 0xFFFFFF, 10);
    target_->SetTransform(Matrix3x2F::Identity());
    icon(Icon::note, x+5, y+4, 34, accent);
}
