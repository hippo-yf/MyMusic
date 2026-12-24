#include "app.h"
#include "wave.h"
#include <wincodec.h>
#include <winrt/base.h>
#include <iostream>
#include <fstream>
#include <cmath>

using winrt::check_hresult;
using Microsoft::WRL::ComPtr;

static void require(bool value,const char* what) {
    if (!value) throw std::runtime_error(what);
}

class ViewTest {
    ComPtr<IWICImagingFactory> factory;
    App app;
    ComPtr<IWICBitmap> render(const wchar_t* output, int w=856, int h=584, Panel panel=Panel::none, int theme=0) {
        app.mini_=h==Layout::miniHeight;
        app.lib_.theme=theme;
        app.panel_=panel;
        app.ui_.arrange(static_cast<float>(w),static_cast<float>(h),static_cast<int>(app.rows_.size()),
                        app.mini_,panel,app.lib_.session,app.lib_.gains.size(),static_cast<int>(app.lib_.userPresets.size()),
                        app.lyricRows());
        if (panel>=Panel::commands) app.positionPopup();
        auto& g=app.g_;
        g.brush_.Reset();
        g.target_.Reset();
        g.cover_.Reset();
        g.fallback_.Reset();
        ComPtr<IWICBitmap> bitmap;
        check_hresult(factory->CreateBitmap(w,h,GUID_WICPixelFormat32bppPBGRA,WICBitmapCacheOnLoad,&bitmap));
        check_hresult(g.factory_->CreateWicBitmapRenderTarget(bitmap.Get(),D2D1::RenderTargetProperties(),&g.target_));
        g.target_->SetDpi(96,96);
        check_hresult(g.target_->CreateSolidColorBrush(D2D1::ColorF(0),&g.brush_));
        g.target_->BeginDraw();
        app.compose();
        check_hresult(g.target_->EndDraw());
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        check_hresult(factory->CreateStream(&stream));
        check_hresult(stream->InitializeFromFilename(output,GENERIC_WRITE));
        check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder));
        check_hresult(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache));
        check_hresult(encoder->CreateNewFrame(&frame,nullptr));
        check_hresult(frame->Initialize(nullptr));
        check_hresult(frame->WriteSource(bitmap.Get(),nullptr));
        check_hresult(frame->Commit());
        check_hresult(encoder->Commit());
        return bitmap;
    }

    void checkWindowIcons() {
        for (int slot:{ICON_SMALL,ICON_BIG}) {
            const auto hwnd=app.window_;
            const auto icon=reinterpret_cast<HICON>(SendMessageW(hwnd,WM_GETICON,slot,0));
            ICONINFO data{};
            require(icon && icon==app.icons_[slot] && GetIconInfo(icon,&data),"window uses the generated theme icon");
            BITMAP image{};
            GetObjectW(data.hbmColor,sizeof(image),&image);
            const int side=GetSystemMetricsForDpi(slot==ICON_SMALL?SM_CXSMICON:SM_CXICON,GetDpiForWindow(hwnd));
            BITMAPINFO info{};
            info.bmiHeader={sizeof(BITMAPINFOHEADER),side,-side,1,32,BI_RGB};
            std::vector<DWORD> pixels(side*side);
            const auto dc=GetDC(hwnd);
            const auto lines=GetDIBits(dc,data.hbmColor,0,side,pixels.data(),&info,DIB_RGB_COLORS);
            ReleaseDC(hwnd,dc);
            DeleteObject(data.hbmColor);
            DeleteObject(data.hbmMask);
            require(image.bmWidth==side && image.bmHeight==side && lines==side,"DPI-sized icon bitmap");
            auto contains=[&](Color expected) {
                return std::any_of(pixels.begin(),pixels.end(),[=](DWORD pixel){
                    return (pixel&0xffffff)==expected;
                });
            };
            require(contains(app.palette().accent) && contains(app.onAccent()),"window icon matches theme and contrast");
        }
    }

    void checkSpectrumBackground(const ComPtr<IWICBitmap>& bitmap) {
        const auto area=app.ui_[Control::visualizer];
        auto pixel=[&](int x) {
            WICRect crop{x,static_cast<int>(area.cy()),1,1};
            std::array<BYTE,4> bgra{};
            check_hresult(bitmap->CopyPixels(&crop,4,4,bgra.data()));
            return bgra;
        };
        // The gradient runs vertically. On this row the empty margins
        // inside the graph must match the adjacent player background.
        const auto outside=pixel(static_cast<int>(area.left)-2);
        require(pixel(static_cast<int>(area.left)+2)==outside &&
                pixel(static_cast<int>(area.right)-3)==outside,"spectrum blends into player background");
    }

    void checkClockRepaint(ComPtr<IWICBitmap> bitmap) {
        auto& g=app.g_;
        const auto before=app.playback_;
        app.playback_.playing=false; // make the row marker deterministic
        UINT width{},height{};
        check_hresult(bitmap->GetSize(&width,&height));
        const UINT length=4*width*height;
        auto draw=[&](bool partial) {
            g.target_->BeginDraw();
            if (partial) app.drawTick(true,app.lib_.session.showSpectrum);
            else app.compose();
            check_hresult(g.target_->EndDraw());
            std::vector<BYTE> pixels(length);
            check_hresult(bitmap->CopyPixels(nullptr,4*width,length,pixels.data()));
            return pixels;
        };
        app.playback_.seconds=0;
        draw(false);
        for (const double position:{123.,2.,51.2,51.8,52.2,53.1,188.,0.}) {
            app.playback_.seconds=position;
            const auto tick=draw(true);
            const auto full=draw(false);
            require(tick==full,"clock repaint must match full composition");
        }
        // Both play and pause should blend directly into the background.
        for (bool playing:{false,true}) {
            app.playback_.playing=playing;
            const auto pixels=draw(false);
            const auto button=app.ui_[Control::play];
            const auto y=static_cast<UINT>(std::ceil(button.bottom))+1;
            const auto x=static_cast<UINT>(button.cx());
            const auto offset=4*(y*width+x);
            const auto ref=offset+4*static_cast<UINT>(button.width()*.65f);
            require(ref+4<=length && std::equal(pixels.begin()+offset,pixels.begin()+offset+4,
                    pixels.begin()+ref),"play button background has no offset shadow");
        }
        app.playback_=before;
    }

    void spectrumPreview() {
        // Generate a chord and overtones for screenshots through the real
        // analyzer. The test does not need a running audio device.
        constexpr double hz[]{47,117,220,330,523,784,1472,2977,4040,7200,11100,15260};
        constexpr double amp[]{.03,.14,.24,.09,.19,.052,.012,.024,.005,.007,.002,.001};
        std::vector<float> audio(7200);
        for (size_t i=0;i<audio.size();++i)
            for (size_t k=0;k<std::size(hz);++k)
                audio[i]+=static_cast<float>(amp[k]*std::sin(6.283185307179586*hz[k]*i/48000.));
        spectrum::Analyzer analyzer(48000,1);
        spectrum::Timeline timeline;
        timeline.add(analyzer.push(audio,true));
        app.spectrum_={};
        app.spectrum_.update(timeline.at(3400,app.lib_.session.spectrumBands),.12f);
    }

    void spectrumWindowControls() {
        using enum Control;
        app.layout();
        auto& s=app.lib_.session;
        auto& ui=app.ui_;
        auto mouse=[&](UINT message,float x,float y) {
            SendMessageW(app.window_,message,0,MAKELPARAM(std::lround(x*app.scale_),std::lround(y*app.scale_)));
        };
        auto tap=[&](Rect r) {
            mouse(WM_LBUTTONDOWN,r.cx(),r.cy());
            mouse(WM_LBUTTONUP,r.cx(),r.cy());
        };
        auto windowRect=[&] {
            RECT rc{};
            GetWindowRect(app.window_,&rc);
            return rc;
        };
        const auto original=ui[spectrumToggle];
        const float art=ui.art.height();
        require((original.cx()+ui[lyricToggle].cx())/2==ui[seek].cx() && original.right<ui[lyricToggle].left &&
                original.top>=ui[seek].bottom && original.bottom<ui[play].top,"switches centered below the progress bar");
        tap(ui[lyricToggle]);
        require(!s.showLyrics && s.showSpectrum && ui[lyricToggle].width()>0,"toggle lyrics even without a track");
        tap(ui[lyricToggle]);
        require(s.showLyrics && s.showSpectrum,"restore lyrics independently of the spectrum");
        tap(original);
        require(!s.showSpectrum && !ui[visualizer].width() && ui.art.height()>art &&
                app.hit({original.cx(),original.cy()})==Hit{spectrumToggle},"hidden chart leaves switch in place");
        tap(original);
        tap(ui[visualizer]);
        require(app.panel_==Panel::spectrum && s.showSpectrum,"chart opens settings without hiding");
        const auto bar=ui.spectrumHeightBar;
        mouse(WM_LBUTTONDOWN,bar.left,bar.cy());
        require(s.spectrumHeight==spectrum::mainHeight.low && ui[visualizer].height()==s.spectrumHeight+8,
                "low spectrum height");
        const auto low=ui;
        mouse(WM_LBUTTONUP,bar.right,bar.cy());
        require(s.spectrumHeight==spectrum::mainHeight.high && bar.cy()==ui.spectrumHeightBar.cy() &&
                ui[visualizer].height()==s.spectrumHeight+8,"height updates without moving slider");
        require(ui[visualizer].cy()==low[visualizer].cy() && ui.art.height()<low.art.height() &&
                ui.title.height()<low.title.height() && ui[play].width()<low[play].width() &&
                ui[play].cy()==low[play].cy() && ui[seek].cy()-ui.title.cy()<low[seek].cy()-low.title.cy(),
                "spectrum grows equally into the cover and track controls");
        tap(ui[spectrumToggle]);
        require(!s.showSpectrum && app.panel_==Panel::none,"switch closes spectrum and open settings");
        tap(original);
        app.toggleMini();
        const auto fixed=windowRect();
        auto sameWindow=[&] {
            const auto now=windowRect();
            return EqualRect(&fixed,&now)!=FALSE;
        };
        require(fixed.right-fixed.left==std::lround(Layout::miniWidth*app.scale_) &&
                fixed.bottom-fixed.top==std::lround(Layout::miniHeight*app.scale_),"fixed mini size");
        tap(ui[visualizer]);
        tap(ui.spectrumChoices.front());
        require(s.spectrumBands==4 && sameWindow(),"preset keeps mini window fixed");
        const auto slider=ui.spectrumBar;
        mouse(WM_LBUTTONDOWN,slider.cx(),slider.cy());
        require(sameWindow(),"mini width remains steady during drag");
        mouse(WM_LBUTTONUP,slider.right,slider.cy());
        require(sameWindow() && s.spectrumBands==32,"mini width remains steady after drag");
        float span=0,step=100;
        for (int n=spectrum::minimum;n<=spectrum::maximum;++n) {
            app.setSpectrum(n);
            const auto plot=ui.spectrumPlot(s.spectrumBands,true);
            require(plot.width()>span && plot.width()/n<step && plot.width()/n>=3.9f &&
                    plot.left>ui[next].right && plot.right<ui[sound].left && sameWindow(),
                    "plot widens while band spacing shrinks inside the fixed mini window");
            span=plot.width();
            step=span/n;
        }
        const auto miniBar=ui.spectrumHeightBar;
        mouse(WM_LBUTTONDOWN,miniBar.left,miniBar.cy());
        mouse(WM_LBUTTONUP,miniBar.left,miniBar.cy());
        require(s.miniSpectrumHeight==spectrum::miniHeight.low && s.spectrumHeight==spectrum::mainHeight.high &&
                ui[visualizer].height()==s.miniSpectrumHeight+8,"independent mini height");
        tap(ui.panelClose);
        tap(ui[spectrumToggle]);
        require(!s.showSpectrum && !ui[visualizer].width() && sameWindow(),"hide without resizing mini");
        tap(ui[spectrumToggle]);
        require(s.showSpectrum && sameWindow(),"reopen spectrum without resizing mini");
        tap(ui[lyricToggle]);
        require(!s.showLyrics && s.showSpectrum && sameWindow(),"hide lyrics without resizing mini");
        tap(ui[lyricToggle]);
        require(s.showLyrics && sameWindow(),"restore lyrics in mini");
        app.setSpectrum(spectrum::initial);
        app.setSpectrumHeight(spectrum::miniHeight.initial);
        app.toggleMini();
        app.setSpectrumHeight(spectrum::mainHeight.initial);
        app.mouseMove({-1,-1});
    }

    void playlistWindow(const std::filesystem::path& state) {
        using enum Control;
        const auto hwnd=app.window_;
        const auto& ui=app.ui_;
        auto& s=app.lib_.session;
        const auto savedRatio=s.split;
        s.split=.52f;
        app.layout();
        auto bounds=[&] {
            RECT r{};
            GetWindowRect(hwnd,&r);
            return r;
        };
        auto toggle=[&] {
            const auto p=ui[playlist];
            require(p.width()>0 && app.hit({p.cx(),p.cy()})==Hit{playlist},"playlist toggle reachable");
            auto point=MAKELPARAM(std::lround(p.cx()*app.scale_),std::lround(p.cy()*app.scale_));
            SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,point);
            SendMessageW(hwnd,WM_LBUTTONUP,0,point);
        };
        const auto original=bounds();
        const auto playerWidth=std::lround(ui.split*app.scale_);
        toggle();
        const auto narrow=bounds();
        require(!app.isMini() && app.playlistHidden() && !ui.hasList() &&
                narrow.right-narrow.left==playerWidth && narrow.top==original.top && narrow.bottom==original.bottom &&
                narrow.left==original.left && s.expanded.width==original.right-original.left && s.split==.52f,
                "collapse keeps the left pane, splitter ratio and height");
        require(app.saveSession(),"save collapsed window");
        toggle();
        auto restored=bounds();
        require(ui.hasList() && EqualRect(&original,&restored),"restore both panes");
        require(app.lib_.load(state),"read collapsed state");
        app.restoreSession();
        restored=bounds();
        require(!ui.hasList() && EqualRect(&narrow,&restored),"restart with the playlist collapsed");
        app.toggleMini();
        require(!ui[playlist].width() && app.saveSession(),"remember mini over collapsed");
        app.toggleMini();
        toggle();
        require(app.lib_.load(state),"read mini over collapsed");
        app.restoreSession();
        require(app.isMini() && app.playlistHidden(),"restore independent mini and playlist settings");
        app.big_.showCmd=SW_HIDE;
        app.toggleMini();
        require(!ui.hasList() && !app.isMini(),"return to the collapsed player from mini");
        toggle();
        restored=bounds();
        require(ui.hasList() && restored.right-restored.left==original.right-original.left &&
                s.split==.52f && std::lround(ui.split*app.scale_)==playerWidth,
                "restore original expanded width and split after restart");
        app.click({maximize});
        const auto fullHeight=std::lround(ui.height*app.scale_);
        const auto fullPlayer=std::lround(ui.split*app.scale_);
        require(IsZoomed(hwnd),"maximize player");
        toggle();
        auto tall=bounds();
        require(!IsZoomed(hwnd) && !ui.hasList() && tall.bottom-tall.top==fullHeight &&
                tall.right-tall.left==fullPlayer,"collapse just the right pane from maximized");
        toggle();
        require(IsZoomed(hwnd) && ui.hasList(),"re-expand maximized");
        app.click({maximize});
        auto normal=bounds();
        require(EqualRect(&normal,&restored),"preserve normal bounds through maximized playlist toggle");
        s.split=savedRatio;
        app.layout();
        app.mouseMove({-1,-1});
    }

    void playlistLayout() {
        using enum Control;
        auto& lib=app.lib_;
        const auto& ui=app.ui_;
        auto now=lib.current();
        const double seconds=app.playback_.seconds;
        app.click({playlist});
        render(L"solo.png",385,584,Panel::none,3);
        require(app.playing() && lib.current()==now && app.playback_.seconds==seconds &&
                !ui.hasList() && !ui[splitter].width() && !ui[add].width() && !ui[clearAll].width(),
                "hiding the playlist keeps the current playback");
        render(L"solo-min.png",300,510);
        for (auto c:{play,next,previous,mode,speed,sound,seek,visualizer,spectrumToggle,lyricToggle,theme,
                     appearance,equalizer,about,playlist,pin,mini,minimize,maximize,close}) {
            const auto b=ui[c];
            require(b.width()>0 && b.left>=0 && b.right<=ui.width && b.top>=0 && b.bottom<=ui.height &&
                    app.hit({b.cx(),b.cy()})==Hit{c},"full player controls at minimum width");
        }
        const auto gains=lib.gains;
        lib.gains=gains.resample(12);
        lib.gains[0]=-12;
        lib.gains[1]=12;
        render(L"solo-eq.png",300,510,Panel::eq);
        require(ui.eqCounts.front().left>=ui.panel.left && ui.eqCounts.back().right<=ui.panel.right &&
                ui.sliders.size()==12,"12-band equalizer fits");
        lib.gains=gains;
        render(L"solo-colors.png",300,510,Panel::colors);
        for (auto b:ui.colors)
            require(b.left>=ui.panel.left && b.right<=ui.panel.right && b.top>=ui.panel.top &&
                    b.bottom<=ui.panel.bottom,"all theme choices fit");
        render(L"solo-picker.png",300,510,Panel::picker);
        require(ui.browser.left>=ui.panel.left && ui.checkBox.right<ui.currentBtn.left &&
                ui.currentBtn.bottom<ui.acceptBtn.top,"file picker actions fit");
        render(L"solo-spectrum.png",300,510,Panel::spectrum);
        require(ui.panel.left>=0 && ui.panel.right<=ui.width && ui.panel.top>=0,"spectrum options fit");
        app.openPanel(Panel::none);
        app.click({playlist});
        require(!app.playlistHidden() && app.playing() && lib.current()==now && app.playback_.seconds==seconds,
                "show the playlist without changing playback");
    }

    void lyricControls(const std::filesystem::path& file) {
        using enum Control;
        auto& ui=app.ui_;
        auto& settings=app.lib_.session;
        const auto before=settings;
        const auto sample=std::filesystem::path(file.native()+L".lrc");
        require(!std::filesystem::exists(sample),"isolated test lyrics");
        std::ofstream(sample,std::ios::binary)<<"[00:45]序章  ·  沿海公路\n"
                "[00:51]<00:51>第一章<00:51.6>　南方<00:53>的小镇\n[00:55]第二章　海上日落";
        auto waitForLyrics=[&] {
            for (int i=0;i<250 && app.lyricLoading_;++i) {
                Sleep(10);
                app.imports_.deliver();
            }
            require(!app.lyricLoading_,"lyric load completed");
        };
        app.click({lyricToggle});
        app.loadLyrics(sample);
        waitForLyrics();
        require(settings.showLyrics && app.lyrics_.lines.size()==3 && app.lyrics_.timed &&
                app.lib_.current()->lyricSettings->file==sample,"async manual lyrics");
        auto frame=render(L"lyrics.png",856,640);
        auto hit=[&](Rect r){return app.hit({r.cx(),r.cy()});};
        require(app.g_.fallback_ && ui.art.bottom<ui[lyric].top && ui[lyric].bottom<=ui[visualizer].top &&
                hit(ui[lyric])==Hit{lyric} && hit(ui[lyricMenu])==Hit{lyricMenu},"lyrics below fallback cover");
        checkClockRepaint(frame);
        const float coverSize=ui.art.height();
        const auto switchBefore=ui[lyricToggle];
        const float seekY=ui[seek].cy();
        app.click(hit(ui[lyricToggle]));
        checkClockRepaint(render(L"lyrics-off.png",856,640));
        require(!settings.showLyrics && settings.showSpectrum && !ui[lyric].width() && !ui[lyricMenu].width() &&
                ui.art.height()>coverSize && hit(switchBefore)==Hit{lyricToggle} &&
                ui[lyricToggle].cy()==switchBefore.cy() && ui[seek].cy()==seekY &&
                app.playing() && app.playback_.seconds==52,"hidden lyrics release their space without affecting playback");
        app.loadLyrics();
        require(!app.lyricLoading_ && app.lyrics_.lines.empty(),"skip automatic loading while hidden");
        app.key('L',false);
        waitForLyrics();
        require(settings.showLyrics && app.lyrics_.source==sample && app.lyricCenter(app.lyricTime())==1,
                "shortcut restores the chosen file at the current position");
        app.scrollLyrics(1);
        require(app.lyricCenter(app.lyricTime())==2,"preview next line");
        app.handle(WM_TIMER,App::lyricTimer,0);
        require(app.lyricCenter(app.lyricTime())==1,"return to timed position");
        app.click({lyricMenu});
        require(app.panel_==Panel::commands && app.popup_.options.size()==6,"lyric options");
        render(L"lyrics-menu.png",856,640,Panel::commands,4);
        app.runOption(4);
        require(app.lyricDelay_==100 && app.lib_.current()->lyricSettings->delay==100,"per-track timing");
        app.opening_=true;
        app.pendingSeek_=52;
        app.cursor_={ui[lyric].cx(),ui[lyric].bottom-4};
        app.click({lyric});
        require(std::abs(app.pendingSeek_-55.1)<.001,"seek to the next line including its local delay");
        app.opening_=false;
        app.pendingSeek_=0;
        app.cursor_={-1,-1};
        app.picker_.lyricsOnly=true;
        app.picker_.entries={{L"folder",L"字幕",true},{sample,L"测试.lrc",false},{L"test.srt",L"第一章.srt",false}};
        app.pickerSelect(1,false,false);
        app.pickerSelect(2,true,true);
        app.popup_.title=L"选择歌词文件";
        render(L"lyrics-picker.png",856,640,Panel::picker,3);
        require(!ui.checkBox.width() && !ui.currentBtn.width() && app.picker_.selected==std::set<int>{2},
                "single file lyric picker");
        app.picker_={};
        app.panel_=Panel::none;
        app.notice_.clear();
        settings.expanded.width=856;
        settings.spectrumHeight=spectrum::mainHeight.high;
        auto narrowFrame=render(L"lyrics-solo.png",300,510,Panel::none,4);
        require(ui.art.top>=86 && ui.art.bottom<ui[lyric].top && ui[lyric].bottom<=ui[visualizer].top &&
                ui[visualizer].bottom<ui.title.top && ui[play].bottom<ui.height,"lyrics and tallest graph fit");
        checkClockRepaint(narrowFrame);
        require(hit(ui[lyricToggle])==Hit{lyricToggle} && hit(ui[spectrumToggle])==Hit{spectrumToggle},
                "both switches usable in the narrowest player");
        settings.showSpectrum=false;
        checkClockRepaint(render(L"lyrics-no-graph.png",385,584,Panel::none,3));
        settings=before;
        settings.miniSpectrumHeight=spectrum::miniHeight.high;
        auto compact=render(L"lyrics-mini.png",Layout::miniWidth,Layout::miniHeight,Panel::none,3);
        require(ui.art.bottom<ui[lyric].top && ui[visualizer].top>ui[pin].bottom &&
                ui[visualizer].bottom<ui[lyric].top &&
                ui[lyric].bottom<ui[seek].top,"mini lyrics fit below the cover");
        checkClockRepaint(compact);
        require(hit(ui[lyricToggle])==Hit{lyricToggle} && ui[spectrumToggle].right<ui[lyricToggle].left &&
                ui[lyricToggle].right<ui[seek].left,"mini switches leave the slider available");
        const auto miniSwitch=ui[lyricToggle];
        app.click(hit(ui[lyricToggle]));
        checkClockRepaint(render(L"lyrics-mini-off.png",Layout::miniWidth,Layout::miniHeight,Panel::none,3));
        require(!settings.showLyrics && !ui[lyric].width() && hit(miniSwitch)==Hit{lyricToggle} &&
                miniSwitch.cy()==ui[lyricToggle].cy(),
                "mini switch stays available without lyrics");
        app.click(hit(ui[lyricToggle]));
        waitForLyrics();
        require(app.lyricDelay_==100 && app.lyrics_.source==sample,"restored lyrics keep their offset");
        std::filesystem::remove(sample);
        app.mini_=false;
        settings=before;
        app.saveLyrics({},0);
        app.lyrics_={};
        app.hover_={};
        app.popup_={};
    }

    void spectrumControls() {
        using enum Control;
        auto& s=app.lib_.session;
        auto hitCenter=[&](Rect r){return app.hit({r.cx(),r.cy()});};
        auto button=app.ui_[visualizer];
        const auto eq=app.lib_.gains;
        require(s.spectrumBands==8 && hitCenter(button)==Hit{visualizer} &&
                button.top>app.ui_.art.bottom && button.bottom<=app.ui_.artY+10,"spectrum below cover");
        app.click(hitCenter(app.ui_[spectrumToggle]));
        checkClockRepaint(render(L"spectrum-off.png"));
        require(!s.showSpectrum && app.playing() && !app.ui_[visualizer].width() &&
                hitCenter(app.ui_[spectrumToggle])==Hit{spectrumToggle},"disable display while playing");
        app.click(hitCenter(app.ui_[spectrumToggle]));
        spectrumPreview();
        app.setSpectrumHeight(spectrum::mainHeight.low);
        checkSpectrumBackground(render(L"spectrum-low.png"));
        app.setSpectrumHeight(spectrum::mainHeight.high);
        app.hover_={visualizer};
        checkSpectrumBackground(render(L"spectrum-high.png"));
        app.hover_={};
        auto tall=render(L"spectrum-height.png",728,510,Panel::none,4);
        checkSpectrumBackground(tall);
        checkClockRepaint(tall);
        require(app.ui_.art.top>=50 && app.ui_[visualizer].top>app.ui_.art.bottom &&
                app.ui_[visualizer].bottom<app.ui_.title.top && app.ui_.artist.bottom<app.ui_[details].top &&
                app.ui_[details].bottom<app.ui_[seek].top && app.ui_[spectrumToggle].bottom<app.ui_[play].top &&
                app.ui_[play].bottom<app.ui_.height,"large spectrum in shortest window");
        app.setSpectrumHeight(spectrum::mainHeight.initial);
        checkSpectrumBackground(render(L"spectrum-on.png"));
        app.click(hitCenter(button));
        require(app.panel_==Panel::spectrum,"open spectrum panel");
        render(L"spectrum-panel.png",856,584,Panel::spectrum,0);
        auto preset=hitCenter(app.ui_.spectrumChoices[3]);
        require(preset==Hit{spectrumPreset,3},"preset button");
        app.click(preset);
        require(s.spectrumBands==24,"switch spectrum preset");
        auto slider=app.ui_.spectrumBar;
        app.pressed_=hitCenter(slider);
        require(app.pressed_.control==spectrumSlider,"spectrum slider");
        app.mouseMove({slider.left-3,slider.cy()});
        require(s.spectrumBands==4,"minimum spectrum count");
        slider=app.ui_.spectrumBar;
        app.mouseMove({slider.right+4,slider.cy()});
        app.pressed_={};
        require(s.spectrumBands==32,"maximum spectrum count");
        app.key(VK_LEFT,false);
        require(s.spectrumBands==31,"single step with arrow key");
        app.key(VK_ESCAPE,false);
        spectrumPreview();
        render(L"spectrum-dark.png",728,510,Panel::none,4);
        require(app.ui_[visualizer].right<app.ui_.split && app.ui_[play].bottom<app.ui_.height,
                "narrow window spectrum layout");
        app.click({visualizer});
        app.click(hitCenter(app.ui_.spectrumChoices[1]));
        spectrumPreview();
        const auto prior=app.spectrum_;
        constexpr std::array previews{L"spectrum-flow.png",L"spectrum-fall.png",L"spectrum-classic.png",
                                      L"spectrum-mirror.png",L"spectrum-wave.png",L"spectrum-dots.png"};
        for (int index=0;index<static_cast<int>(spectrum::styleNames.size());++index) {
            app.panel_=Panel::spectrum;
            app.ui_.arrange(728,510,static_cast<int>(app.rows_.size()),false,app.panel_,s);
            const auto card=app.ui_.spectrumStyles[index];
            auto presetHit=hitCenter(card);
            require(presetHit==Hit{spectrumStyle,index} && app.ui_.panel.top>=9 &&
                    (app.ui_.panel.bottom<app.ui_[visualizer].top || app.ui_.panel.left>app.ui_[visualizer].right),
                    "visible style preview button");
            app.click(presetHit);
            require(static_cast<int>(s.spectrumStyle)==index && s.spectrumBands==8 &&
                    app.spectrum_.bars==prior.bars && app.spectrum_.peaks==prior.peaks &&
                    app.spectrum_.phase==prior.phase,"style preserves spectrum");
            if (index==1) app.spectrum_.update({},.19f);
            render(previews[index],856,584,Panel::none,index%2?4:0);
            app.spectrum_=prior;
        }
        app.selectSpectrumStyle(0);
        render(L"spectrum-panel-narrow.png",728,510,Panel::spectrum,4);
        app.key(VK_ESCAPE,false);
        app.playback_.playing=false;
        app.spectrum_={};
        render(L"spectrum-paused.png");
        require(hitCenter(app.ui_[visualizer])==Hit{visualizer},"paused spectrum is always a button");
        app.playback_.playing=true;
        require(s.spectrumBands==8 && app.lib_.gains==eq && app.playing(),"independent from EQ and playback");
        app.mouseMove({-1,-1});
        spectrumPreview();
        render(L"collections.png");
    }

    void equalizerEdits(const std::filesystem::path& state) {
        auto& lib=app.lib_;
        auto& ui=app.ui_;
        app.statePath_=state;
        require(!std::filesystem::exists(state),"isolated preset file");
        auto clickAt=[&](Rect box,Control expected) {
            auto button=app.hit({box.cx(),box.cy()});
            require(button.control==expected,"equalizer button hit test");
            app.click(button);
        };
        auto enterName=[&](const wchar_t* name) {
            require(app.panel_==Panel::edit && app.edit_,"native preset name field");
            SetWindowTextW(app.edit_,name);
            app.handle(App::editEnter,0,0);
        };
        auto adjust=[&](int bandIndex,int value) {
            auto b=ui.sliders[bandIndex];
            app.pressed_=app.hit({b.cx(),b.cy()});
            require(app.pressed_==Hit{Control::band,bandIndex},"interactive EQ slider");
            app.mouseMove({b.cx(),b.cy()-b.height()*value/24});
            app.pressed_={};
            app.hover_={};
            require(lib.gains[bandIndex]==value,"edit live curve");
        };
        require(ui.sliders.size()==8 && lib.userPresets.empty(),"eight bands and no initial tags");
        for (int i=0;i<8;++i) adjust(i,i-4);
        clickAt(ui.eqChoices[2],Control::eqPreset);
        adjust(3,2);
        adjust(4,4);
        const auto initial=lib.gains;
        clickAt(ui.eqSaveBtn,Control::eqSave);
        enterName(L"   ");
        require(lib.userPresets.empty() && app.panel_==Panel::edit,"reject blank name");
        enterName(L"人声");
        require(lib.userPresets.empty() && app.panel_==Panel::edit,"protect built-in presets");
        enterName(L"  夜读  ");
        require(app.panel_==Panel::eq && lib.currentPreset() && lib.currentPreset()->name==L"夜读" &&
                lib.currentPreset()->gains==initial,"first save names and selects preset");
        clickAt(ui.eqChoices[0],Control::eqPreset);
        require(!lib.currentPreset() && lib.gains==Bands{},"built-in resets custom selection");
        clickAt(ui.eqTags[0],Control::eqUser);
        require(lib.gains==initial,"click custom tag to restore");
        adjust(0,-6);
        require(lib.currentPreset()->gains==initial,"preview keeps saved version untouched");
        clickAt(ui.eqSaveAsBtn,Control::eqSaveAs);
        enterName(L"夜读");
        require(app.panel_==Panel::edit && lib.userPresets.size()==1,"duplicate cannot overwrite");
        enterName(L"播客");
        require(lib.selectedPreset==1 && lib.userPresets[0].gains==initial && lib.userPresets[1].gains[0]==-6,
                "save as an independent preset");
        adjust(6,2);
        app.statePath_.clear();
        clickAt(ui.eqSaveBtn,Control::eqSave);
        require(lib.currentPreset()->gains!=lib.gains,"failed save keeps previous preset and draft");
        app.statePath_=state;
        clickAt(ui.eqSaveBtn,Control::eqSave);
        require(lib.userPresets.size()==2 && lib.currentPreset()->gains==lib.gains,"overwrite only selected tag");
        app.key(VK_F2,false);
        enterName(L"播客 · 清晰");
        require(lib.currentPreset()->name==L"播客 · 清晰","rename custom preset");
        auto stored=lib.gains;
        adjust(1,1);
        app.saveSession();
        Library restored;
        restored.load(state);
        require(restored.userPresets==lib.userPresets && restored.selectedPreset==1 &&
                restored.gains==lib.gains && restored.currentPreset()->gains==stored,
                "restore tags, selection, saved preset and separate live edits");
        clickAt(ui.eqTags[1],Control::eqUser);
        require(lib.gains==stored,"revert draft by reselecting tag");
        clickAt(ui.eqSaveAsBtn,Control::eqSaveAs);
        app.handle(App::editEsc,0,0);
        require(app.panel_==Panel::eq && lib.userPresets.size()==2,"cancel naming returns to EQ");
        clickAt(ui.eqChoices[4],Control::eqPreset);
        adjust(0,2);
        clickAt(ui.eqSaveBtn,Control::eqSave);
        enterName(L"车载摇滚");
        render(L"eq-custom.png",856,584,Panel::eq,0);
        adjust(4,-2);
        render(L"eq-edit.png",728,510,Panel::eq,4);
        clickAt(ui.eqDeleteBtn,Control::eqDelete);
        require(app.panel_==Panel::confirm && app.popup_.action==Action::deletePreset,"confirm preset removal");
        render(L"eq-delete.png",728,510,Panel::confirm,4);
        clickAt(ui.cancelBtn,Control::cancel);
        require(app.panel_==Panel::eq && lib.userPresets.size()==3,"cancel deletion keeps tag");
        auto current=lib.gains;
        app.key(VK_DELETE,false);
        clickAt(ui.acceptBtn,Control::accept);
        restored.load(state);
        require(app.panel_==Panel::eq && lib.userPresets.size()==2 && !lib.currentPreset() &&
                lib.gains==current && restored.userPresets==lib.userPresets && !restored.currentPreset() &&
                lib.groups.size()==3,"deleting a tag keeps sound and albums intact");
        for (auto name:{L"耳机",L"低频增强",L"音乐厅",L"长名称测试 · 户外蓝牙音箱"}) {
            clickAt(ui.eqSaveAsBtn,Control::eqSaveAs);
            enterName(name);
        }
        require(app.eqPage_==1 && lib.selectedPreset==5,"show page containing the new tag");
        clickAt(ui.eqPrevBtn,Control::eqPrev);
        clickAt(ui.eqTags[2],Control::eqUser);
        require(app.eqPage_==0 && lib.selectedPreset==2,"select tag from previous page");
        render(L"eq-pages.png",728,510,Panel::eq,0);
        clickAt(ui.eqNextBtn,Control::eqNext);
        clickAt(ui.eqTags[0],Control::eqUser);
        require(lib.selectedPreset==5,"page forward to last tag");
        app.key(VK_DELETE,false);
        app.key(VK_RETURN,false);
        require(app.eqPage_==0 && lib.userPresets.size()==5,"removing final page restores previous tags");
        const auto source=lib.gains;
        const auto graph=lib.session.spectrumBands;
        app.layout();
        auto chooseCount=[&](int count) {
            clickAt(ui.eqCounts[count-Bands::minimum],Control::eqCount);
            require(lib.gains.size()==count && static_cast<int>(ui.sliders.size())==count &&
                    lib.session.spectrumBands==graph,"EQ count is independent of spectrum");
        };
        const auto anchor=ui.eqCounts.front();
        auto wheelCount=[&](int delta) {
            auto button=ui.eqCounts[3];
            POINT p{std::lround(button.cx()*app.scale_),std::lround(button.cy()*app.scale_)};
            ClientToScreen(app.window_,&p);
            app.handle(WM_MOUSEWHEEL,MAKEWPARAM(0,delta*WHEEL_DELTA),MAKELPARAM(p.x,p.y));
        };
        wheelCount(1);
        require(lib.gains.size()==9,"wheel over EQ selector");
        float lastWidth=0;
        for (int n=3;n<=12;++n) {
            chooseCount(n);
            require(ui.panel.width()>lastWidth && ui.panel.left>=20 && ui.panel.top>=20 &&
                    ui.eqCounts.front().cx()==anchor.cx() && ui.eqCounts.front().cy()==anchor.cy(),
                    "centered expanding EQ with fixed selector");
            require(ui.sliders.back().right<ui.panel.right && ui.sliders.front().left>ui.panel.left &&
                    ui.sliders.back().bottom+30<ui.eqChoices.front().top &&
                    ui.eqRenameBtn.left>ui.panel.left+82,"no EQ slider, preset or action overlap");
            require(lib.gains==source.resample(n),"no cumulative resampling");
            lastWidth=ui.panel.width();
            if (n==8) require(lastWidth<600 && lib.gains==source,"compact, lossless eight-band EQ");
        }
        wheelCount(1);
        require(lib.gains.size()==12,"EQ upper limit");
        adjust(11,7);
        const auto twelve=lib.gains;
        clickAt(ui.eqSaveAsBtn,Control::eqSaveAs);
        enterName(L"晚风");
        require(lib.selectedPreset==5 && lib.currentPreset()->gains==twelve,"save twelve-band preset");
        render(L"eq-12.png",728,510,Panel::eq,11);
        chooseCount(3);
        wheelCount(-1);
        require(lib.gains.size()==3,"EQ lower limit");
        adjust(2,-4);
        const auto three=lib.gains;
        render(L"eq-3.png",728,510,Panel::eq,3);
        require(lib.currentPreset()->gains==twelve && app.eqPage_==5/ui.eqPageSize,
                "changing count leaves the named preset intact and visible");
        clickAt(ui.eqSaveAsBtn,Control::eqSaveAs);
        enterName(L"三段");
        clickAt(ui.eqPrevBtn,Control::eqPrev);
        clickAt(ui.eqTags[1],Control::eqUser);
        require(lib.gains==twelve && ui.sliders.size()==12,"saved twelve-band tag restores geometry");
        clickAt(ui.eqTags[1],Control::eqUser);
        require(lib.gains==three && ui.sliders.size()==3,"saved three-band tag restores geometry");
        const auto slider=ui.sliders[2];
        app.handle(WM_LBUTTONDBLCLK,0,MAKELPARAM(std::lround(slider.cx()*app.scale_),
                                                std::lround(slider.cy()*app.scale_)));
        require(lib.gains[2]==0 && lib.gains[0]==three[0] && lib.currentPreset()->gains==three,
                "double-click resets just the targeted band");
        clickAt(ui.eqChoices[4],Control::eqPreset);
        require(lib.gains==presets[4].gains.resample(3),"built-in adapts to selected size");
        chooseCount(8);
        require(lib.gains==presets[4].gains,"restore full built-in curve");
        clickAt(ui.eqChoices[0],Control::eqPreset);
        app.statePath_.clear();
        std::filesystem::remove(state);
    }

public:
    explicit ViewTest(HWND hwnd):app(hwnd) {
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)));
    }
    void run(const std::filesystem::path& file) {
        // Use an invisible top-level test window so sizing and pinning go through
        // the same non-client handling as the real application.
        app.statePath_.clear();
        HWND hwnd=app.window_;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        SetWindowPos(hwnd,nullptr,0,0,856,584,SWP_FRAMECHANGED|SWP_NOZORDER|SWP_NOACTIVATE);
        auto dimensions=[hwnd] {
            RECT r{};
            GetClientRect(hwnd,&r);
            return std::pair{r.right,r.bottom};
        };
        auto normal=dimensions();
        RECT bounds{};
        GetWindowRect(hwnd,&bounds);
        require(normal.second==bounds.bottom-bounds.top,"no duplicate system caption");
        spectrumWindowControls();
        app.click({Control::pin});
        require((GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0,"pin window");
        app.click({Control::mini});
        auto compact=dimensions();
        require(compact.first<normal.first && compact.second<normal.second && app.mini_,"enter mini");
        app.click({Control::mini});
        std::cout << "normal " << normal.first << "x" << normal.second
                  << " mini " << compact.first << "x" << compact.second
                  << " restored " << dimensions().first << "x" << dimensions().second
                  << " saved " << app.big_.rcNormalPosition.right-app.big_.rcNormalPosition.left
                  << "x" << app.big_.rcNormalPosition.bottom-app.big_.rcNormalPosition.top
                  << " visible " << IsWindowVisible(hwnd) << '\n';
        require(dimensions()==normal && !app.mini_ && !IsWindowVisible(hwnd),"restore normal window");
        app.click({Control::pin});
        require((GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)==0,"unpin window");
        auto state=file.native()+L".playlist";
        require(!std::filesystem::exists(state),"new test playlist");
        app.statePath_=state;
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
        SetWindowPos(hwnd,nullptr,work.left+12,work.top+12,normal.first+48,normal.second+18,SWP_NOZORDER|SWP_NOACTIVATE);
        GetWindowRect(hwnd,&bounds);
        app.click({Control::pin});
        app.saveSession();
        app.click({Control::pin});
        SetWindowPos(hwnd,nullptr,work.left+45,work.top+45,normal.first,normal.second,SWP_NOZORDER|SWP_NOACTIVATE);
        app.lib_.load(state);
        app.restoreSession();
        RECT restored{};
        GetWindowRect(hwnd,&restored);
        if (bounds.bottom<=work.bottom && bounds.right<=work.right)
            require(EqualRect(&restored,&bounds),"restore size and position from a saved session");
        require(app.pinned_ && (GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0,
                "restore pinned state from playlist");
        app.click({Control::pin});
        app.setSpectrum(24);
        app.toggleMini();
        app.setSpectrumHeight(35);
        const auto fixedSize=dimensions();
        require(app.saveSession(),"store mini settings");
        app.toggleMini();
        app.setSpectrum(4);
        app.lib_.load(state);
        app.restoreSession();
        require(app.isMini() && dimensions()==fixedSize && fixedSize==compact && app.lib_.session.spectrumBands==24 &&
                app.ui_[Control::visualizer].height()==43,"restore saved spectrum inside the fixed mini window");
        app.big_.showCmd=SW_HIDE;
        app.setSpectrumHeight(spectrum::miniHeight.initial);
        app.toggleMini();
        app.setSpectrum(spectrum::initial);
        playlistWindow(state);
        app.statePath_.clear();
        std::filesystem::remove(state);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        render(L"empty.png");
        auto idle=app.ui_[Control::visualizer];
        require(app.hit({idle.cx(),idle.cy()})==Hit{Control::visualizer},"idle spectrum can be opened");
        auto& lib=app.lib_;
        auto& music=lib.create(L"夜航 · 纯音乐");
        music.append({file,L"夏日来信.mp3",L"Midnight Waves.m4a",L"雨落山间.flac"});
        lib.activeId=music.id;
        app.requestDetails(music.id,0);
        for (int i=0;i<250 && !lib.current()->info.bytes;++i) {
            Sleep(20);
            app.imports_.deliver();
        }
        auto track = lib.current();
        std::cout << "WAV bytes=" << track->info.bytes << " bitrate=" << track->info.bitrate
                  << " Hz=" << track->info.sampleRate << " duration=" << track->duration << '\n';
        require(track->info.bytes==705644 && (track->info.bitrate>0 || track->duration>0),"audio info");
        for (auto& item:music.items) {
            item.cached=true;
            item.artist=L"旅行日记";
            item.duration=188;
            item.info={8048576,320000,44100,2,16};
        }
        music.items[0].title=L"风吹过的夏天";
        music.items[0].info={32800000,1067000,48000,2,24};
        music.items[0].path=L"风吹过的夏天.flac";
        auto& voice=lib.create(L"播客与有声书");
        voice.expanded=false;
        voice.append({L"第二章.wav",L"好久不见.mp3"});
        lib.create(L"新专辑");
        lib.targetId=lib.activeId;
        app.playback_={52,188,1.0,true,true};
        spectrumPreview();
        app.rebuild(false);
        playlistLayout();
        lyricControls(file);
        render(L"collections.png");
        require(app.rows_.size()==7,"visible tracks");
        spectrumControls();
        require(app.hit({85,29})==Hit{Control::about} && app.hit({37,29})==Hit{Control::about},
                "logo and app name open About");
        app.click(app.hit({85,29}));
        require(app.panel_==Panel::about,"about panel");
        render(L"about.png",856,584,Panel::about,0);
        auto aboutHit=[&](Rect r){return app.hit({r.cx(),r.cy()});};
        require(!app.update_ && aboutHit(app.ui_.aboutLinks[0])==Hit{Control::projectLink,0} &&
                aboutHit(app.ui_.aboutLinks[1])==Hit{Control::projectLink,1} &&
                app.ui_.panel.height()<=220 && app.ui_.panel.width()<=340 &&
                aboutHit(app.ui_.updateBtn)==Hit{Control::checkUpdate},"explicit About actions, no automatic request");
        app.update_=std::make_shared<updates::Check>();
        render(L"about-checking.png",728,510,Panel::about,4);
        auto pending=app.update_;
        app.click({Control::checkUpdate});
        require(app.update_==pending && app.playing(),"do not start two update requests");
        app.update_->result=updates::Release{updates::Host::github,L"1.2.0",true};
        app.update_->status=updates::Status::newer;
        render(L"about-dark.png",728,510,Panel::about,4);
        require(aboutHit(app.ui_.updateBtn)==Hit{Control::checkUpdate} &&
                aboutHit(app.ui_.aboutLinks[0])==Hit{Control::projectLink,0} &&
                aboutHit(app.ui_.aboutLinks[1])==Hit{Control::projectLink,1},
                "version result never changes the check action into a link");
        app.update_->status=updates::Status::failed;
        render(L"about-retry.png",728,510,Panel::about,0);
        app.update_.reset();
        app.key(VK_ESCAPE,false);
        require(app.panel_==Panel::none && app.playing(),"about leaves playback alone");
        render(L"collections.png");
        auto volume=app.ui_[Control::sound],play=app.ui_[Control::play];
        require(volume.cy()==play.cy() && volume.left>app.ui_[Control::next].right &&
                app.hit({volume.cx(),volume.cy()}).control==Control::sound,"rightmost inline volume");
        auto row=app.ui_.row(0,0);
        require(app.hit({row.right-60,row.cy()})==Hit{Control::groupRefresh,0} &&
                app.hit({row.right-96,row.cy()})==Hit{Control::groupAdd,0} &&
                app.hit({row.right-132,row.cy()})==Hit{Control::groupPlay,0} &&
                app.hit({row.right-24,row.cy()})==Hit{Control::groupMore,0},"collection actions");
        auto trash=app.ui_[Control::clearAll],speed=app.ui_[Control::speed],seek=app.ui_[Control::seek];
        require(trash.width()<=36 && app.hit({trash.cx(),trash.cy()}).control==Control::clearAll,
                "icon-only clear list");
        require(speed.left>seek.right && speed.cy()==seek.cy() &&
                app.hit({speed.cx(),speed.cy()}).control==Control::speed,"speed next to seek");
        auto day=app.ui_[Control::appearance];
        require(day.left>app.ui_[Control::theme].right &&
                app.hit({day.cx(),day.cy()}).control==Control::appearance,"appearance button");
        app.click({Control::group,0});
        require(app.rows_.size()==3 && app.playing() && lib.current(),"collapse without switching");
        app.click({Control::group,0});
        lib.singles.append({L"星空下的散步.mp3",L"咖啡馆现场.wav"});
        for (auto& song:lib.singles.items) {
            song.cached=true;
            song.artist=L"城市日记";
            song.duration=212;
            song.info={9250000,320000,44100,2,16};
        }
        app.rebuild(false);
        require(app.rows_.front()==Row{Library::singlesId,0} && app.rows_[2].track<0,"singles above groups");
        render(L"mixed-list.png",856,622);
        const auto src=app.ui_.row(0,0),dest=app.ui_.row(2,0);
        app.mouseMove({src.left+90,src.cy()});
        render(L"drag-hint.png",856,622);
        app.pressed_={Control::row,0};
        app.drag_.origin={src.left+90,src.cy()};
        app.mouseMove({dest.left+100,dest.cy()});
        require(app.drag_.active() && app.drag_.target.header==2,"highlight destination collection");
        render(L"drag-target.png",856,622);
        auto target=app.ui_.row(3,0);
        app.mouseMove({target.left+90,target.bottom-8});
        require(app.drag_.target.slot.group==app.rows_[3].group && app.drag_.target.slot.index==1,
                "insert after a song");
        render(L"drag-insert.png",856,622);
        app.key(VK_ESCAPE,false);
        require(!app.drag_.active() && lib.singles.size()==2,"cancel drag before release");
        app.hover_={};
        app.cursor_={-1,-1};
        app.click({Control::eqPreset,2});
        render(L"eq.png",856,584,Panel::eq,4);
        auto r=app.ui_.sliders[2];
        app.pressed_=app.hit({r.cx(),r.cy()});
        app.mouseMove({r.cx(),r.top});
        require(lib.gains[2]==12,"adjust EQ by dragging");
        app.pressed_={};
        app.click({Control::eqPreset,2});
        require(lib.gains==presets[2].gains,"apply preset");
        equalizerEdits(state);
        render(L"speed.png",728,510,Panel::rate,2);
        r=app.ui_.rateBar;
        app.pressed_=app.hit({r.cx(),r.cy()});
        app.mouseMove({r.left,r.cy()});
        require(std::abs(lib.rate-minRate)<1e-5,"minimum speed");
        app.mouseMove({r.right,r.cy()});
        require(lib.rate==3,"maximum speed");
        app.mouseMove({r.cx(),r.cy()});
        require(lib.rate>1.6 && lib.rate<1.7,"arbitrary speed");
        app.pressed_={};
        render(L"themes.png",856,584,Panel::colors,3);
        for (int i=0;i<static_cast<int>(std::size(themes));++i) {
            auto tile=app.ui_.colors[i];
            require((tile.cy()>app.ui_.panel.top+255)==themes[i].dark() &&
                    app.hit({tile.cx(),tile.cy()})==Hit{Control::color,i},"grouped theme choices");
            app.click({Control::color,i});
            checkWindowIcons();
        }
        app.click({Control::color,2});
        app.click({Control::color,11});
        app.click({Control::appearance});
        require(lib.theme==2,"switch to previous light theme");
        checkWindowIcons();
        app.click({Control::appearance});
        require(lib.theme==11,"switch to previous dark theme");
        checkWindowIcons();
        render(L"themes-dark.png",728,510,Panel::colors,11);
        render(L"volume.png",856,584,Panel::volume,0);
        auto toggle=app.ui_[Control::matchVolume];
        require(app.hit({toggle.cx(),toggle.cy()}).control==Control::matchVolume,"normalization switch");
        lib.current()->level={.1,.45};
        app.click({Control::matchVolume});
        require(lib.match.enabled && lib.match.reference==.1,"reference from current file");
        lib.current()->level={.2,.65};
        render(L"volume-match.png",856,584,Panel::volume,0);
        app.click({Control::matchVolume});
        require(!lib.match.enabled,"manually disable volume matching");
        require(app.ui_.panel.bottom<app.ui_[Control::sound].top && app.ui_.panel.width()<=115,"compact volume popup above speaker");
        auto bar=app.ui_[Control::volume];
        app.pressed_=app.hit({bar.cx(),bar.cy()});
        app.mouseMove({bar.cx(),bar.cy()});
        require(lib.volume==.5,"inline volume slider");
        app.pressed_={};
        app.setVolume(.65);
        auto savedTitle=lib.current()->title;
        auto savedPath=lib.current()->path;
        lib.current()->title=L"旅行日记 · 夏天";
        lib.current()->path=L"C:\\音乐\\旅行日记\\风吹过的夏天.flac";
        app.showDetails({lib.activeId,lib.active()->current});
        render(L"track-info.png",856,584,Panel::info,0);
        lib.current()->title=savedTitle;
        lib.current()->path=savedPath;
        app.menu({Control::groupMore,2},{810,268});
        render(L"menu.png",856,584,Panel::commands,9);
        require(app.hit({app.ui_.panel.cx(),app.ui_.panel.top+22})==Hit{Control::choice,0},"menu actions");
        app.popup_.title=L"添加到「夜航 · 纯音乐」";
        auto& picker=app.picker_;
        picker.folder=L"C:\\音乐";
        picker.places={{{},L"此电脑",true},{picker.folder,L"音乐",true},{{},L"桌面",true},{{},L"下载",true}};
        picker.entries={{L"专辑",L"夏日专辑",true},{L"清晨",L"清晨",true},{L"城市",L"城市.mp3",false},
                        {L"星空",L"星空.wav",false},{L"夜航",L"夜航.flac",false}};
        picker.destination=lib.activeId;
        picker.recursive=true;
        app.pickerSelect(0,false,false);
        app.pickerSelect(2,false,true);
        render(L"picker.png",728,510,Panel::picker,11);
        picker.destination=0;
        app.popup_.title=L"选择音乐或文件夹";
        render(L"picker-main.png",728,510,Panel::picker,1);
        require(picker.selected.size()==2 && app.hit({app.ui_.browser.cx(),app.ui_.browser.top+17})==
                Hit{Control::browseEntry,0},"mixed selection");
        render(L"compact-width.png",728,510,Panel::none,10);
        for (auto control:{Control::groupMore,Control::groupAdd,Control::groupRefresh,Control::groupPlay}) {
            auto key=app.ui_.groupButton(control,2,0);
            require(app.hit({key.cx(),key.cy()})==Hit{control,2},"compact group actions");
        }
        app.click({Control::clearAll});
        require(app.panel_==Panel::confirm && !lib.groups.empty() && lib.singles.size()==2,"confirmation before clearing");
        render(L"clear-list.png",856,584,Panel::confirm,0);
        app.click({Control::cancel});
        app.windowMenu({30,27});
        render(L"window-menu.png",856,584,Panel::commands,10);
        require(app.hit({app.ui_.panel.cx(),app.ui_.panel.top+22})==Hit{Control::choice,0},"caption menu");
        app.runOption(0);
        require(app.pinned_,"themed caption action");
        render(L"pinned.png",856,584,Panel::none,0);
        app.pressed_=app.hit({app.ui_.split,200});
        app.mouseMove({485,200});
        require(std::abs(lib.session.split-485.f/856)<.001f,"drag divider");
        app.pressed_={};
        render(L"split.png",856,584,Panel::none,0);
        app.click({Control::pin});
        auto& settings=app.lib_.session;
        for (int n:{4,32}) {
            settings.spectrumBands=n;
            settings.miniSpectrumHeight=n==4?spectrum::miniHeight.low:spectrum::miniHeight.high;
            spectrumPreview();
            auto miniFrame=render(n==4?L"mini-4.png":L"mini-32.png",Layout::miniWidth,Layout::miniHeight,Panel::none,1);
            checkSpectrumBackground(miniFrame);
            checkClockRepaint(miniFrame);
            auto graph=app.ui_[Control::visualizer],sound=app.ui_[Control::sound];
            require(graph.bottom<app.ui_[Control::seek].top && graph.left>app.ui_[Control::next].right &&
                    graph.right<sound.left && sound.right>=app.ui_.width-10,"mini graph and right speaker fit");
            render(n==4?L"mini-4-panel.png":L"mini-32-panel.png",Layout::miniWidth,Layout::miniHeight,Panel::spectrum,1);
        }
        settings.showSpectrum=false;
        render(L"mini-off.png",Layout::miniWidth,Layout::miniHeight,Panel::none,1);
        settings.showSpectrum=true;
        settings.spectrumBands=spectrum::initial;
        settings.miniSpectrumHeight=spectrum::miniHeight.initial;
        spectrumPreview();
        render(L"mini-spectrum.png",Layout::miniWidth,Layout::miniHeight,Panel::spectrum,1);
        require(app.ui_.panel.top>0 && app.ui_.panel.bottom<Layout::miniHeight &&
                app.ui_.spectrumChoices.back().right<app.ui_.panel.right,"spectrum controls fit mini window");
        for (int i=0;i<static_cast<int>(spectrum::styleNames.size());++i) {
            const auto b=app.ui_.spectrumStyles[i];
            require(app.hit({b.cx(),b.cy()})==Hit{Control::spectrumStyle,i} &&
                    b.right<app.ui_.panelClose.left,"mini style cards clickable");
        }
        app.hover_={Control::visualizer};
        checkSpectrumBackground(render(L"mini-dark.png",Layout::miniWidth,Layout::miniHeight,Panel::none,4));
        app.hover_={};
        checkSpectrumBackground(render(L"mini.png",Layout::miniWidth,Layout::miniHeight,Panel::none,1));
        const auto stripe=app.ui_[Control::visualizer];
        require(stripe.left>app.ui_[Control::next].right && stripe.right<app.ui_[Control::sound].left &&
                app.hit({stripe.cx(),stripe.cy()}).control==Control::visualizer,"mini spectrum between buttons");
        require(!app.ui_[Control::volume].width(),"hide volume until requested");
        render(L"mini-volume.png",Layout::miniWidth,Layout::miniHeight,Panel::volume,1);
        toggle=app.ui_[Control::matchVolume];
        require(app.ui_.panel.width()<=115 && app.hit({toggle.cx(),toggle.cy()}).control==Control::matchVolume,"mini normalization switch");
        r=app.ui_[Control::volume];
        app.pressed_=app.hit({r.cx(),r.cy()});
        app.mouseMove({r.cx(),r.cy()});
        require(lib.volume==.5,"mini volume");
        app.pressed_={};
    }
};

// Exercise Windows' real maximize/restore logic without displaying or activating the test window.
static LRESULT CALLBACK offscreenProc(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam) {
    if (message==WM_WINDOWPOSCHANGING) {
        auto& flags=reinterpret_cast<WINDOWPOS*>(lParam)->flags;
        flags=(flags&~SWP_SHOWWINDOW)|SWP_NOACTIVATE;
    }
    return playerWindowProc(hwnd,message,wParam,lParam);
}

int main() {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpfnWndProc=offscreenProc;
    wc.lpszClassName=L"MyMusic.OffscreenTest";
    if (!RegisterClassW(&wc)) return 2;
    auto hwnd=CreateWindowExW(0,wc.lpszClassName,L"",WS_OVERLAPPEDWINDOW,
                             0,0,856,584,nullptr,nullptr,wc.hInstance,nullptr);
    if (!hwnd) return 2;
    int result=0;
    const auto file=std::filesystem::temp_directory_path()/(L"MyMusic-metadata-"+std::to_wstring(GetCurrentProcessId())+L".wav");
    if (std::filesystem::exists(file)) return 2;
    try {
        makeWave(file);
        ViewTest test(hwnd);
        test.run(file);
    } catch (const winrt::hresult_error& e) {
        std::cerr << std::hex << e.code().value << '\n';
        result=1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        result=1;
    }
    std::error_code ec;
    std::filesystem::remove(file,ec);
    DestroyWindow(hwnd);
    winrt::uninit_apartment();
    return result;
}
