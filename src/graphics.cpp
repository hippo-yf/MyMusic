#include "graphics.h"
#include <wincodec.h>
#include <winrt/base.h>
#include <algorithm>
#include <cmath>
#include <random>

using D2D1::BitmapProperties;
using D2D1::ColorF;
using D2D1::Ellipse;
using D2D1::HwndRenderTargetProperties;
using D2D1::LayerParameters;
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
}

bool Graphics::begin(HWND window, float scale, bool& partial) {
    RECT r{};
    GetClientRect(window, &r);
    if (r.right <= 0 || r.bottom <= 0) return false;
    auto pixels = SizeU(r.right, r.bottom);
    if (!target_) {
        partial=false;
        check_hresult(factory_->CreateHwndRenderTarget(RenderTargetProperties(),
            HwndRenderTargetProperties(window, pixels, D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS), &windowTarget_));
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
        cover_.Reset();
        fallback_.Reset();
        brush_.Reset();
        target_.Reset();
        windowTarget_.Reset();
    }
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

void Graphics::gradient(Rect r, Color top, Color bottom) {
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
    target_->FillRectangle(r.native(),gradient_.Get());
}

void Graphics::outline(Rect r, Color c, float radius, float width) {
    target_->DrawRoundedRectangle(RoundedRect(r.native(), radius, radius), brush(c), width);
}

void Graphics::circle(float x, float y, float radius, Color c, float opacity) {
    target_->FillEllipse(Ellipse({x, y}, radius, radius), brush(c, opacity));
}

void Graphics::line(Point a, Point b, Color c, float width) {
    target_->DrawLine(a, b, brush(c), width, rounded_.Get());
}

void Graphics::path(std::initializer_list<Point> points, Color c, float stroke) {
    Ptr<ID2D1PathGeometry> shape;
    Ptr<ID2D1GeometrySink> sink;
    check_hresult(factory_->CreatePathGeometry(&shape));
    check_hresult(shape->Open(&sink));
    sink->BeginFigure(*points.begin(), stroke ? D2D1_FIGURE_BEGIN_HOLLOW : D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(points.begin() + 1, static_cast<UINT32>(points.size() - 1));
    sink->EndFigure(stroke ? D2D1_FIGURE_END_OPEN : D2D1_FIGURE_END_CLOSED);
    check_hresult(sink->Close());
    if (stroke) target_->DrawGeometry(shape.Get(), brush(c), stroke, rounded_.Get());
    else target_->FillGeometry(shape.Get(), brush(c));
}

// The two ends are on the baseline. Direct2D closes the contour for the
// translucent fill while leaving the baseline out of the stroked ridge.
void Graphics::wave(std::span<const Point> points,Color color,float width,float opacity) {
    if (points.size()<2) return;
    Ptr<ID2D1PathGeometry> curve;
    Ptr<ID2D1GeometrySink> sink;
    check_hresult(factory_->CreatePathGeometry(&curve));
    check_hresult(curve->Open(&sink));
    sink->BeginFigure(points.front(),D2D1_FIGURE_BEGIN_FILLED);
    for (size_t i=1;i<points.size();++i) {
        const auto a=points[i-1],b=points[i];
        const auto middle=(a.x+b.x)*.5f;
        sink->AddBezier(D2D1::BezierSegment({middle,a.y},{middle,b.y},b));
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    check_hresult(sink->Close());
    target_->FillGeometry(curve.Get(),brush(color,.18f*opacity));
    target_->DrawGeometry(curve.Get(),brush(color,opacity),width,rounded_.Get());
}

IDWriteTextFormat* Graphics::textFormat(std::wstring_view value,float size,int weight,Align align) {
    const bool chinese = std::any_of(value.begin(), value.end(), [](wchar_t ch) { return ch >= 0x3000; });
    auto& format = formats_[{size, weight, align, chinese}];
    if (!format) {
        check_hresult(fonts_->CreateTextFormat(chinese ? L"Microsoft YaHei UI" : L"Segoe UI",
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

void Graphics::text(std::wstring_view value, Rect r, float size, Color color, int weight, Align align) {
    if (value.empty() || r.width() < 1) return;
    target_->DrawText(value.data(),static_cast<UINT32>(value.size()),textFormat(value,size,weight,align),r.native(),
                      brush(color), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

bool Graphics::lyricText(std::wstring_view value,Rect r,float size,Color base,Color accent,
                         size_t highlighted,float progress) {
    if (value.empty() || r.width()<1) return false;
    Ptr<IDWriteTextLayout> layout;
    check_hresult(fonts_->CreateTextLayout(value.data(),static_cast<UINT32>(value.size()),
        textFormat(value,size,600,Align::left),100000.f,r.height(),&layout));
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    const float overflow=metrics.width-r.width();
    float x=overflow>0?r.left-overflow*progress:r.cx()-metrics.width*.5f;
    if (highlighted && highlighted<value.size()) {
        Ptr<ID2D1SolidColorBrush> active;
        check_hresult(target_->CreateSolidColorBrush(ColorF(accent),&active));
        layout->SetDrawingEffect(active.Get(),{0,static_cast<UINT32>(highlighted)});
        if (overflow>0) {
            float caret{},top{};
            DWRITE_HIT_TEST_METRICS hit{};
            layout->HitTestTextPosition(static_cast<UINT32>(highlighted),FALSE,&caret,&top,&hit);
            x=r.left-std::clamp(caret-r.width()*.66f,0.f,overflow);
        }
    }
    clip(r);
    target_->DrawTextLayout({x,r.top},layout.Get(),brush(highlighted==value.size()?accent:base));
    unclip();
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
    const auto s = size / 24;
    target_->SetTransform(Matrix3x2F::Scale(s, s) * Matrix3x2F::Translation(x - 12*s, y - 12*s));
    auto stroke = [&](std::initializer_list<Point> points, float w = 1.9f) { path(points, c, w); };
    switch (icon) {
    case Icon::wave:
        for (int i = 0; i < 5; ++i) {
            constexpr float h[]{3, 6, 10, 7, 3};
            line({2.f + 5*i, 12-h[i]}, {2.f + 5*i, 12+h[i]}, c, 2.8f);
        }
        break;
    case Icon::add:
        line({4,12}, {20,12}, c, 2.2f);
        line({12,4}, {12,20}, c, 2.2f);
        break;
    case Icon::folder:
        stroke({{4,20},{2,18},{2,5},{3,4},{9,4},{12,7},{20,7},{22,9},{22,18},{20,20},{4,20}});
        break;
    case Icon::trash:
        line({3,6},{21,6},c,1.8f);
        stroke({{9,6},{9,3},{15,3},{15,6}},1.8f);
        stroke({{5,6},{6,20},{7.2f,21},{16.8f,21},{18,20},{19,6}},1.8f);
        line({10,10},{10.25f,17},c,1.7f);
        line({14,10},{13.75f,17},c,1.7f);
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
            target_->SetTransform(Matrix3x2F::Scale(-s, s) * Matrix3x2F::Translation(x+12*s,y-12*s));
        path({{4,5},{5,4.5f},{6,4.7f},{16,11},{16.5f,12},{16,13},{6,19.3f},{5,19.5f},{4,19}}, c);
        fill({17,4.5f,20,19.5f}, c, 1);
        break;
    case Icon::unpin:
        path({{7,3},{17,3},{17,8},{21,13},{21,15},{3,15},{3,13},{7,8}},c);
        line({12,14},{12,22},c,2.4f);
        break;
    case Icon::pin:
        target_->SetTransform(Matrix3x2F::Rotation(38,{12,12}) *
            Matrix3x2F::Scale(s,s) * Matrix3x2F::Translation(x-12*s,y-12*s));
        stroke({{8,3},{16,3},{16,8},{20,13},{20,14},{4,14},{4,13},{8,8},{8,3}});
        line({6,3},{18,3},c,1.9f);
        line({12,14},{12,22},c,1.9f);
        break;
    case Icon::hideList:
    case Icon::showList:
        outline({2,3.5f,22,20.5f},c,3,1.7f);
        line({15,4},{15,20},c,1.7f);
        if (icon==Icon::hideList) stroke({{7,8.5f},{10.5f,12},{7,15.5f}});
        else stroke({{10.5f,8.5f},{7,12},{10.5f,15.5f}});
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
    target_->SetTransform(Matrix3x2F::Identity());
}

namespace {
// Original mountain-and-lake artwork, rasterized once at high resolution.
struct RGB {
    float r, g, b;
    Color pixel(float grain) const {
        auto ch = [grain](float v) { return static_cast<unsigned>(std::clamp(v + grain, 0.f, 255.f)); };
        return 0xFF000000u | (ch(r) << 16) | (ch(g) << 8) | ch(b);
    }
};

RGB mix(RGB a, RGB b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    return {a.r + t * (b.r - a.r), a.g + t * (b.g - a.g), a.b + t * (b.b - a.b)};
}

std::vector<Color> landscape(int n) {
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
    constexpr RGB ridges[] = {{212,148,182},{173,130,189},{145,112,182},{104,94,172},
                              {81,76,161},{58,64,149},{39,50,119}};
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
        for (int l = 0; l < n; ++l) {
            float y = float(l) / n, dx = x-sunX, dy = y-sunY;
            float dist = std::sqrt(dx*dx + dy*dy);
            RGB color = mix({101,103,214}, {252,184,190}, y*2.15f);
            color = mix(color, {255,209,169}, (y - .23f)*3.5f);
            color = mix(color, {255,231,179}, .76f*std::exp(-dist*5.5f));
            if (dist < .076f) color = {255,246,208};
            if (y < horizon) {
                for (int j = 0; j < 7; ++j) {
                    if (y > top[j])
                        color = mix(ridges[j], {197,159,213}, .26f*(y-top[j])/.14f);
                }
            } else {
                float depth = (y-horizon)*3;
                float sunlight = std::exp(-std::abs(dx + .033f*ripple[l])*9);
                color = mix({159,143,217}, {72,76,171}, depth);
                color = mix(color, {255,201,179}, (1-depth)*sunlight);
                float wave = std::sin(x * (130 + 60*ripple[l]) + 700*ripple[l]);
                color = mix(color, {255,230,209}, std::max(0.f, wave-.4f) *
                    (sunlight + .12f) * std::max(0.f, ripple[l]+.3f));
            }
            if (y > trees && x > .69f) color = {26,33,94};
            if (y > shore || y > .79f + .43f*x + .012f*std::sin(31*x) + .012f*noise())
                color = mix({37,42,111}, {17,22,73}, (y-.78f)*4);
            pixels[l*n+i] = color.pixel(noise() * 4.f);
        }
    }
    return pixels;
}
}

Graphics::Ptr<ID2D1Bitmap> Graphics::artwork() {
    if (encoded_.empty()) {
        if (!fallback_) {
            constexpr int n = 640;
            auto pixels = landscape(n);
            auto props = BitmapProperties(PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            check_hresult(target_->CreateBitmap(SizeU(n, n), pixels.data(), n * 4, props, &fallback_));
        }
        return fallback_;
    }
    Ptr<IWICImagingFactory> wic;
    Ptr<IWICStream> stream;
    Ptr<IWICBitmapDecoder> decoder;
    Ptr<IWICBitmapFrameDecode> frame;
    Ptr<IWICFormatConverter> converted;
    Ptr<ID2D1Bitmap> bitmap;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
    check_hresult(wic->CreateStream(&stream));
    check_hresult(stream->InitializeFromMemory(encoded_.data(), static_cast<DWORD>(encoded_.size())));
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

void Graphics::changeCover(std::vector<unsigned char> bytes) {
    if (encoded_==bytes) return;
    encoded_ = std::move(bytes);
    cover_.Reset();
}

void Graphics::cover(Rect r) {
    if (!cover_) {
        try { cover_ = artwork(); }
        catch (const winrt::hresult_error&) {
            encoded_.clear();
            cover_ = artwork();
        }
    }
    Rect shadow = r;
    // The spectrum repaints independently, eight units below the cover.
    // Keep the shadow inside the gap to avoid flashing along its top edge.
    shadow.top += 4;
    shadow.bottom += 4;
    for (int j = 0; j < 10; ++j)
        fill(shadow.inset(6.f-j), 0x373270, 16 + float(j)/2, (10-j)*.004f);
    Ptr<ID2D1RoundedRectangleGeometry> mask;
    check_hresult(factory_->CreateRoundedRectangleGeometry(RoundedRect(r.native(), 16, 16), &mask));
    Ptr<ID2D1Layer> layer;
    check_hresult(target_->CreateLayer(&layer));
    target_->PushLayer(LayerParameters(r.native(), mask.Get()), layer.Get());
    auto size = cover_->GetSize();
    auto edge = std::min(size.width, size.height);
    auto crop = box(size.width/2, size.height/2, edge, edge);
    target_->DrawBitmap(cover_.Get(), r.native(), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, crop.native());
    if (encoded_.empty()) {
        for (auto p : {Point{.21f,.24f}, Point{.275f,.204f}, Point{.32f,.25f}}) {
            float x = r.left + r.width()*p.x, y = r.top + r.height()*p.y;
            float s = r.width() * (p.x > .3f ? .011f : .016f);
            path({{x-s,y-s*.4f},{x-s*.4f,y-s*.35f},{x,y},{x+s*.4f,y-s*.43f},{x+s,y-s*.6f}},
                 0x4C448D, s*.31f);
        }
    }
    target_->PopLayer();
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
