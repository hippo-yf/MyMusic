#include "app.h"
#include "archive.h"
#include "cover_cache.h"
#include "pcm_reader.h"
#include "cover_fixture.h"
#include "test_keys.h"
#include "eq_curve.h"
#include "wave.h"
#include <wincodec.h>
#include <richedit.h>
#include <tom.h>
#include <winrt/base.h>
#include <algorithm>
#include <iostream>
#include <fstream>
#include <format>
#include <cmath>

using winrt::check_hresult;
using Microsoft::WRL::ComPtr;

static void require(bool value,const char* what) {
    if (!value) throw std::runtime_error(what);
}

class ViewTest {
    ComPtr<IWICImagingFactory> factory;
    App app;
    void pressKey(UINT code) {
        TestKeyboard keyboard;
        app.key(code,false);
    }
    ComPtr<IWICBitmap> render(const wchar_t* output, int w=856, int h=584, Panel panel=Panel::none, int theme=0) {
        // These snapshots paint the inline fallback into a single bitmap.
        // Native window geometry and input are checked in floatingPanels().
        app.closeFloating();
        app.mini_=h==Layout::miniHeight;
        app.lib_.theme=theme;
        app.panel_=panel;
        app.ui_.arrange(static_cast<float>(w),static_cast<float>(h),static_cast<int>(app.rows_.size()),
                        app.mini_,panel,app.lib_.session,app.lib_.gains.size(),static_cast<int>(app.lib_.userPresets.size()),
                        app.lyricRows(),app.searchEdit_!=nullptr,app.currentCount(),app.eqCurveMode_);
        app.ui_.positionRows(app.scroll_);
        if (panel>=Panel::commands) app.positionPopup();
        if (app.editingFrequency()) app.positionEditor();
        auto& g=app.g_;
        g.brush_.Reset();
        g.target_.Reset();
        g.cover_.Reset();
        g.fallback_.Reset();
        g.mist_.Reset();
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

    void checkThemedCovers(ComPtr<IWICBitmap> bitmap) {
        auto& g=app.g_;
        const auto original=app.lib_.theme;
        const auto art=app.ui_.art;
        // Switch on the same render target, including when returning from
        // an embedded picture. Each preset keeps the sun in the same place.
        auto draw=[&](int theme) {
            app.lib_.theme=theme;
            g.target_->BeginDraw();
            app.compose();
            check_hresult(g.target_->EndDraw());
            WICRect area{int(art.left+.655f*art.width()),int(art.top+.356f*art.height()),1,1};
            Color pixel{};
            check_hresult(bitmap->CopyPixels(&area,4,4,reinterpret_cast<BYTE*>(&pixel)));
            return pixel&0xffffff;
        };
        std::set<Color> colors;
        for (int i=0;i<static_cast<int>(std::size(themes));++i) {
            const auto sample=draw(i);
            const auto expected=themes[i].landscape.sun;
            for (auto shift:{0,8,16})
                require(std::abs(int((sample>>shift)&255)-int((expected>>shift)&255))<=5,
                        "theme-colored sun at the original position");
            require(colors.insert(sample).second,"every theme has a distinct cover preset");
            auto cached=g.fallback_;
            require(draw(i)==sample && cached.Get()==g.fallback_.Get(),"reuse the current landscape");
        }
        std::ifstream artwork("empty.png",std::ios::binary);
        g.changeCover(ImageBytes(std::istreambuf_iterator<char>(artwork),{}));
        const auto pixel=draw(0);
        auto picture=g.cover_;
        require(picture && draw(3)==pixel && g.cover_.Get()==picture.Get(),"theme preserves the embedded artwork");
        g.changeCover({});
        draw(3);
        require(!g.cover_ && g.fallbackPalette_==themes[3].landscape,"return to the current theme after a real picture");
        draw(original);
    }

    void checkWindowIcons() {
        for (int slot:{ICON_SMALL,ICON_BIG}) {
            const auto hwnd=app.window_;
            const auto icon=reinterpret_cast<HICON>(SendMessageW(hwnd,WM_GETICON,slot,0));
            ICONINFO data{};
            require(icon && icon==app.icons_[slot] && GetIconInfo(icon,&data),"window uses the generated theme icon");
            const auto field=slot==ICON_SMALL?GCLP_HICONSM:GCLP_HICON;
            require(GetClassLongPtrW(hwnd,field)==reinterpret_cast<ULONG_PTR>(icon),
                    "taskbar fallback uses the same themed icon as the window");
            if (slot==ICON_SMALL)
                require(SendMessageW(hwnd,WM_GETICON,ICON_SMALL2,0)==reinterpret_cast<LRESULT>(icon),
                        "alternate small icon query matches theme");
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

    void checkLyricFill(ComPtr<IWICBitmap> bitmap) {
        const auto area=app.ui_[Control::lyric];
        const int height=int(area.height()/(app.ui_.singleLyric?1:3));
        const WICRect row{int(area.left),int(area.cy()-height*.5f),int(area.width()),height};
        std::vector<DWORD> pixels(row.Width*row.Height);
        const auto accent=app.palette().accent;
        const auto before=app.playback_;
        auto count=[&](int ms,bool repaint=false) {
            // These samples are independent seeks, not consecutive animation frames.
            app.resetLyricPage();
            app.playback_.seconds=(ms+app.lyricDelay_)/1000.;
            auto& g=app.g_;
            g.target_->BeginDraw();
            app.drawTick(true,false,repaint);
            check_hresult(g.target_->EndDraw());
            check_hresult(bitmap->CopyPixels(&row,4*row.Width,UINT(4*pixels.size()),reinterpret_cast<BYTE*>(pixels.data())));
            return std::count_if(pixels.begin(),pixels.end(),[&](DWORD pixel) {
                return (pixel&0xffffff)==accent;
            });
        };
        const auto start=count(45000),middle=count(48000),end=count(50900);
        require(start==0 && middle>start && end>middle,"line-synced lyrics progressively fill");
        const auto first=count(51120),more=count(51200),later=count(52800);
        require(first>0 && more>first && later>more,"progress within a glyph and across word timestamps");
        require(count(51120)==first && count(51000)==0,"seek backwards removes stale highlighting");
        require(!app.lyricsChanged(),"unchanged playback clock needs no lyric repaint");
        app.adjustLyricSetting(Control::lyricMode,1);
        const auto plain=count(45000,true),words=count(51000,true);
        const bool panWords=app.lyricOverflow_;
        const auto lateWords=count(53000,true),latePlain=count(48000,true);
        require(plain>middle && words>later && (panWords || words==lateWords) &&
                (app.lyricOverflow_ || plain==latePlain),"line mode lights both ordinary and word-timed lines from the start");
        app.playback_.seconds=50.+app.lyricDelay_/1000.;
        require(app.lyricOverflow_ || !app.lyricsChanged(),"line mode skips repainting within a short line");
        app.playback_.seconds=51.+app.lyricDelay_/1000.;
        require(app.lyricsChanged(),"line mode repaints on the next timestamp");
        app.adjustLyricSetting(Control::lyricMode,-1);
        require(count(51120,true)==first,"switching back restores the original word timing");
        app.playback_.duration=57.+app.lyricDelay_/1000.;
        require(app.lyricProgress(2,56000).fraction==.5f,"last line ends with a short track");
        auto sample=std::move(app.lyrics_);
        app.lyrics_=lyrics::parse(L"[00:10]<00:10>"+std::wstring(56,L'全')+L"<00:19>");
        // At size 30 the first second can already fill 60% of the viewport,
        // where the highlight stays while the text scrolls. Sample two glyphs in.
        const auto left=count(10350),center=count(15000),right=count(19500);
        require(left>0 && left<center && center<right && count(10350)==left,
                "long lyric follows the highlighted position in both directions");
        app.adjustLyricSetting(Control::lyricMode,1);
        app.lyrics_=lyrics::parse(L"[00:10]<00:10>"+std::wstring(80,L'W')+L"<00:18>"+std::wstring(160,L'i')+L"\n[00:20]下一句");
        count(10000,true);
        const auto lineStart=pixels;
        count(19999,true);
        require(app.lyricOverflow_ && pixels!=lineStart,"line highlighting still pans from the start to the end");
        app.adjustLyricSetting(Control::lyricMode,-1);
        const auto oldCursor=app.cursor_;
        const auto oldHover=app.hover_;
        app.lyrics_=lyrics::parse(std::wstring(80,L'W')+std::wstring(120,L'i'));
        auto browse=[&](float x) {
            app.hover_={Control::lyric};
            app.cursor_={x,area.cy()};
            auto& g=app.g_;
            g.target_->BeginDraw();
            app.compose();
            check_hresult(g.target_->EndDraw());
            check_hresult(bitmap->CopyPixels(&row,4*row.Width,UINT(4*pixels.size()),reinterpret_cast<BYTE*>(pixels.data())));
            return pixels;
        };
        const auto beginning=browse(area.left+1);
        require(app.lyricOverflow_ && !app.lyrics_.timed && browse(area.right-1)!=beginning &&
                browse(area.left+1)==beginning,"untimed text can be panned to its end and back");
        app.hover_=oldHover;
        app.cursor_=oldCursor;
        app.lyrics_=std::move(sample);
        app.resetLyricPage();
        app.playback_=before;
    }

    void playerLyricSlide(bool isMini) {
        using namespace std::chrono_literals;
        using enum Control;
        auto& page=app.lyricPage_;
        const int w=isMini?Layout::miniWidth:856,h=isMini?Layout::miniHeight:640;
        app.playback_.seconds=50.94;
        app.resetLyricPage();
        auto frame=render(isMini?L"mini-lyrics-before.png":L"cover-lyrics-before.png",w,h,Panel::none,Session::defaultTheme);
        const auto area=app.ui_[lyric];
        const float step=area.height()/(isMini?1:3);
        auto visible=[&](float y) {
            int index=app.lyricRowAt({area.cx(),y});
            return index<0?-1:page.visibleRows()[index].line;
        };
        require(app.ui_.singleLyric==isMini && page.center==0 && !page.slide.active() && visible(area.cy())==0 &&
                visible(area.cy()-step)==-1,"first player lyric starts in the center slot");
        auto paint=[&](bool full=false) {
            auto& g=app.g_;
            g.target_->BeginDraw();
            if (full) app.compose();
            else app.drawTick(false,false,true);
            check_hresult(g.target_->EndDraw());
            WICRect crop{int(area.left),int(area.top)-5,int(area.width()),int(area.height())+10};
            std::vector<DWORD> pixels(crop.Width*crop.Height);
            check_hresult(frame->CopyPixels(&crop,4*crop.Width,UINT(4*pixels.size()),reinterpret_cast<BYTE*>(pixels.data())));
            return pixels;
        };
        app.playback_.seconds=51.04;
        app.g_.target_->BeginDraw();
        app.drawTick(true,false);
        check_hresult(app.g_.target_->EndDraw());
        const auto start=page.slide.start;
        require(page.slide.active() && page.center==1 && visible(area.cy())==0 &&
                !page.slide.windSpan && !app.mist_.period,"playback starts the player slide without clouds");
        const auto first=paint();
        for (int i=1;i<=16;++i) {
            require(page.slide.nextFrame==start+i*10ms,"player lyrics share the sidebar frame cadence");
            app.advanceLyricSlide(page.slide.nextFrame);
        }
        const auto middle=paint();
        const auto outgoing=app.g_.lyricRuns_[0].layout;
        const auto incoming=app.g_.lyricRuns_[1].layout;
        require(page.slide.progress==.5f && visible(area.cy()-.25f*step)==0 && visible(area.cy()+.25f*step)==1 &&
                first!=middle && middle==paint(true),"moving lyrics match the full repaint and hit targets at 160 ms");
        require(outgoing && incoming && app.g_.lyricRuns_[0].layout==outgoing && app.g_.lyricRuns_[1].layout==incoming,
                "a slide reuses both karaoke layouts");
        frame=render(isMini?L"mini-lyrics-mid.png":L"cover-lyrics-mid.png",w,h,Panel::none,Session::defaultTheme);
        for (int i=17;i<=32;++i) {
            require(page.slide.nextFrame==start+i*10ms,"player slide keeps its frame schedule through completion");
            app.advanceLyricSlide(page.slide.nextFrame);
        }
        require(!page.slide.active() && visible(area.cy())==1 && paint()!=middle && (!isMini || page.rows.size()==1),
                "the player lyric settles in the center after 320 ms");
        app.scrollLyrics(1);
        paint(true);
        require(page.slide.active() && page.slide.toTop<page.slide.fromTop,"browse forward to the final line");
        app.advanceLyricSlide(page.slide.start+90ms);
        const auto top=page.displayedTop();
        app.scrollLyrics(-1);
        paint(true);
        require(page.slide.active() && page.slide.toTop>page.slide.fromTop && std::abs(page.displayedTop()-top)<.01f,
                "reversing a player slide preserves the displayed position");
        app.advanceLyricSlide(page.slide.start+320ms);
        app.scrollLyrics(1);
        paint(true);
        app.advanceLyricSlide(page.slide.start+80ms);
        app.cursor_={area.cx(),area.cy()};
        app.opening_=true;
        app.click({lyric});
        require(!page.slide.active() && app.pendingSeek_==51 && app.lyricBrowse_<0,
                "clicking a moving player lyric seeks to the visible line immediately");
        app.opening_=false;
        app.pendingSeek_=0;
        app.cursor_={-1,-1};
        app.handle(WM_TIMER,App::lyricTimer,0);
    }
    void playerLyricSlides() {
        using namespace std::chrono_literals;
        using enum Control;
        auto& page=app.lyricPage_;
        const auto before=app.playback_;
        app.playback_.playing=false;
        playerLyricSlide(true);
        playerLyricSlide(false);
        const auto settings=app.lib_.session;
        for (bool compact:{false,true}) {
            auto& s=app.lib_.session;
            const int w=compact?Layout::minPlayerWidth:1600,h=compact?Layout::minHeight:960;
            if (compact) {
                s.expanded.width=856;
                s.lyricSize=Session::maxLyricSize;
                s.spectrumHeight=spectrum::mainHeight.high;
            }
            app.playback_.seconds=54.94;
            render(compact?L"cover-single.png":L"cover-scaled.png",w,h);
            app.playback_.seconds=55.04;
            render(compact?L"cover-single-start.png":L"cover-scaled-start.png",w,h);
            const auto r=app.ui_[lyric];
            require(page.slide.active() && app.ui_.singleLyric==compact &&
                    (compact || app.ui_.playerScale>1),"the scaled and single-line players both animate");
            app.advanceLyricSlide(page.slide.start+160ms);
            render(compact?L"cover-single-mid.png":L"cover-scaled-mid.png",w,h);
            for (int direction:{-1,1}) {
                int index=app.lyricRowAt({r.cx(),r.cy()+direction*page.step*.25f});
                require(index>=0 && page.visibleRows()[index].line==(direction<0?1:2),
                        "zoomed and single-line lyrics keep the visible hit targets");
            }
            app.handle(WM_SIZE,SIZE_MINIMIZED,0);
            require(!page.slide.active() && page.rows.empty(),"minimize cancels cover motion");
        }
        app.lib_.session=settings;
        app.playback_=before;
        app.resetLyricPage();
    }

    void checkFilenameFont(const ComPtr<IWICBitmap>& bitmap) {
        // The same prefix must render identically when a later character in
        // the filename switches scripts, including on the highlighted row.
        auto& item=*app.lib_.current();
        const auto original=item.path;
        const auto album=app.lib_.active();
        const int index=app.rowIndex({album->id,album->current});
        require(index>=0,"current filename is visible");
        const auto row=app.ui_.row(index,app.scroll_);
        WICRect area{int(row.left)+(app.ui_.stackedRows()?36:59),int(row.cy())-18,42,20};
        auto sample=[&](const wchar_t* file) {
            item.path=file;
            auto& g=app.g_;
            g.target_->BeginDraw();
            app.compose(true);
            check_hresult(g.target_->EndDraw());
            std::array<Color,42*20> pixels{};
            check_hresult(bitmap->CopyPixels(&area,42*4,sizeof(pixels),reinterpret_cast<BYTE*>(pixels.data())));
            return pixels;
        };
        const auto plain=sample(L"Track 08.wav");
        require(std::any_of(plain.begin(),plain.end(),[&](auto c){return c!=plain.front();}) &&
                plain==sample(L"Track 08 夜航.wav"),"Latin filename prefix keeps the same font in mixed names");
        require(sample(L"12345678.mp3")==sample(L"12345678 中文.mp3"),"numeric filename prefix keeps its weight");
        item.path=original;
    }

    void checkListRepaint(const ComPtr<IWICBitmap>& bitmap) {
        auto& g=app.g_;
        const auto before=app.playback_.playing;
        app.playback_.playing=false;
        UINT width{},height{};
        check_hresult(bitmap->GetSize(&width,&height));
        auto draw=[&](bool listOnly) {
            g.target_->BeginDraw();
            app.compose(listOnly);
            check_hresult(g.target_->EndDraw());
            std::vector<BYTE> pixels(width*height*4);
            check_hresult(bitmap->CopyPixels(nullptr,width*4,static_cast<UINT>(pixels.size()),pixels.data()));
            return pixels;
        };
        draw(false);
        for (int i:{2,7,0,7,5,1}) {
            auto r=app.ui_.row(i,0);
            app.mouseMove({r.left+90,r.top+2});
            const auto row=app.rows_[i];
            const int slot=row.track>=0?row.track:row.group==app.drag_.source.group?0:app.lib_.find(row.group)->size();
            require(app.drag_.target.slot.group==row.group && app.drag_.target.slot.index==slot,
                    "album drop position after reversing direction");
            const auto partial=draw(true);
            require(partial==draw(false),"dragging a track only repaints the playlist");
        }
        const auto list=app.ui_.list;
        app.ui_.list.bottom-=160;
        app.mouseMove({list.cx(),app.ui_.list.bottom-2});
        app.drag_.lastScroll-=std::chrono::milliseconds(15);
        app.scrollDrag();
        const float first=app.scroll_;
        require(first>0 && first<45,"elapsed time controls edge scrolling and limits jumps");
        app.mouseMove({list.cx(),list.cy()});
        app.scrollDrag();
        require(app.scroll_==first && !app.drag_.scrollSpeed,"stop scrolling away from edges");
        app.mouseMove({list.cx(),app.ui_.scrollArea().top+2});
        app.drag_.lastScroll-=std::chrono::milliseconds(100);
        app.scrollDrag();
        require(app.scroll_==0 && !app.drag_.scrollSpeed,"stop edge scrolling at the top");
        app.ui_.list=list;
        app.playback_.playing=before;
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
        if (!app.lyrics_.timed && !app.opening_) {
            app.playback_.duration=7200;
            draw(false);
            app.playback_.seconds=.1;
            require(!app.progressChanged(),"defer subpixel motion on long tracks");
            app.playback_.seconds=1;
            require(app.progressChanged(),"always update the displayed second");
            app.playback_.seconds=0;
            app.playback_.duration=before.duration;
        }
        draw(false);
        for (const double position:{123.,2.,51.2,51.8,52.2,53.1,80.4,80.7,188.,0.}) {
            app.playback_.seconds=position;
            const auto tick=draw(true);
            const auto full=draw(false);
            if (tick!=full) {
                const auto pixel=(std::mismatch(tick.begin(),tick.end(),full.begin()).first-tick.begin())/4;
                throw std::runtime_error(std::format("clock repaint differs at ({}, {}) in {}x{} at {} s",
                                                     pixel%width,pixel/width,width,height,position));
            }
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

    void checkPlayingMark(ComPtr<IWICBitmap> bitmap) {
        const auto mark=app.playingMarkBounds();
        require(mark.width()==20 && mark.height()==22,"visible playing indicator");
        const WICRect area{int(mark.left),int(mark.top),20,22};
        auto draw=[&](bool partial) {
            auto& g=app.g_;
            g.target_->BeginDraw();
            if (partial) app.drawTick(false,true);
            else app.compose();
            check_hresult(g.target_->EndDraw());
            std::array<DWORD,20*22> pixels{};
            check_hresult(bitmap->CopyPixels(&area,80,sizeof(pixels),reinterpret_cast<BYTE*>(pixels.data())));
            return pixels;
        };
        const auto saved=app.playingBars_;
        app.playingBars_={1.f,.3f,.7f,.5f};
        const auto first=draw(true);
        require(first==draw(false),"spectrum ticks update the playing row independently of the clock");
        int runs=0;
        bool previous=false;
        for (int x=0;x<20;++x) {
            bool bar=false;
            for (int y=0;y<11;++y) {
                const auto colored=[&](int row){return (first[20*row+x]&0xffffff)==app.palette().accent;};
                require(colored(y)==colored(21-y),"every bar expands symmetrically from the center");
                bar|=colored(y);
            }
            if (bar && !previous) ++runs;
            previous=bar;
        }
        require(runs==4,"four distinct bars");
        app.playingBars_={};
        const auto quiet=draw(true);
        require(quiet!=first && quiet==draw(false),"quiet bars leave no old peaks");
        app.playingBars_=saved;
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
        app.spectrum_.update(timeline.at(3400,app.lib_.session.spectrumBands,&app.playingBars_),.12f);
    }

    void wheel(Rect target,int ticks,int keys=0) {
        POINT p{std::lround(target.cx()*app.scale_),std::lround(target.cy()*app.scale_)};
        ClientToScreen(app.window_,&p);
        app.handle(WM_MOUSEWHEEL,MAKEWPARAM(keys,ticks),MAKELPARAM(p.x,p.y));
    }

    void volumeWheel() {
        using enum Control;
        auto& ui=app.ui_;
        auto& lib=app.lib_;
        const double before=lib.volume,rate=lib.rate;
        const int bands=lib.session.spectrumBands;
        app.setVolume(.50);
        for (const auto r:{ui.art,ui[visualizer],ui[speed],ui[seek],ui[equalizer]}) {
            wheel(r,WHEEL_DELTA);
            require(lib.volume==.51 && lib.rate==rate && lib.session.spectrumBands==bands,
                    "left pane always changes volume by one percent");
            wheel(r,-WHEEL_DELTA);
        }
        wheel(ui.list,-3*WHEEL_DELTA);
        require(lib.volume==.50,"scrolling the list leaves volume alone");
        wheel(ui.art,30);
        wheel(ui.art,30);
        require(lib.volume==.50,"fractional wheel ticks wait for a full step");
        wheel(ui.art,60);
        wheel(ui.art,-3*WHEEL_DELTA);
        require(lib.volume==.48 && app.showWheelVolume_,"accumulated precision wheel and multiple notches");
        wheel(ui.art,100*WHEEL_DELTA);
        require(lib.volume==1,"wheel respects maximum volume");
        wheel(ui.art,-110*WHEEL_DELTA);
        require(!lib.volume,"wheel respects mute");
        wheel(ui[speed],WHEEL_DELTA,MK_SHIFT);
        require(lib.rate==rate+.01 && !lib.volume,"modified wheel retains speed adjustment");
        wheel(ui[visualizer],WHEEL_DELTA,MK_SHIFT);
        require(lib.session.spectrumBands==bands+1 && !lib.volume,"shift wheel adjusts spectrum only");
        app.setSpectrum(bands);
        app.setRate(rate);
        app.setVolume(before);
        app.handle(WM_TIMER,App::volumeTimer,0);
        require(!app.showWheelVolume_,"temporary volume hint expires");
    }

    void checkMaximizedFrame() {
        const auto hwnd=app.window_;
        MONITORINFO monitor{sizeof(monitor)};
        RECT frame{};
        require(IsZoomed(hwnd) && !IsIconic(hwnd) && GetWindowRect(hwnd,&frame) &&
                GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor) &&
                EqualRect(&frame,&monitor.rcWork),"maximized player fills the work area");
        require(GetPropW(hwnd,L"NonRudeHWND")==reinterpret_cast<HANDLE>(TRUE),
                "maximized player keeps the auto-hide taskbar opt-out");
    }

    void minimizeWindow() {
        const auto hwnd=app.window_;
        app.layout();
        const auto& ui=app.ui_;
        const auto width=ui.width,height=ui.height;
        const auto zoomed=IsZoomed(hwnd);
        const auto playing=app.playback_.playing;
        app.playback_.playing=true;
        app.syncPlaybackTimers(false);
        const auto button=ui[Control::minimize];
        const auto point=MAKELPARAM(std::lround(button.cx()*app.scale_),std::lround(button.cy()*app.scale_));
        SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,point);
        SendMessageW(hwnd,WM_LBUTTONUP,0,point);
        require(IsIconic(hwnd) && app.playing() && !app.spectrumRunning_,"minimize stops visuals during playback");
        require(ui.width==width && ui.height==height,"minimize keeps the visible player layout");
        // Import and lyric completions can request both layout and paint while minimized.
        app.layout();
        app.handle(WM_PAINT,0,0);
        require(ui.width==width && ui.height==height && !app.g_.windowTarget_,
                "background updates skip minimized layout and painting");
        auto checkRestore=[&] {
            require(!IsIconic(hwnd) && IsZoomed(hwnd)==zoomed && ui.width==width && ui.height==height &&
                    app.spectrumRunning_,"restore player size and spectrum from the taskbar");
            RECT window{},client{};
            GetWindowRect(hwnd,&window);
            GetClientRect(hwnd,&client);
            MapWindowPoints(hwnd,nullptr,reinterpret_cast<POINT*>(&client),2);
            require(!(GetWindowLongPtrW(hwnd,GWL_STYLE)&WS_CAPTION) && EqualRect(&client,&window),
                    "restoring leaves only the player caption and no client offset");
            if (zoomed) checkMaximizedFrame();
            for (auto id:{Control::minimize,Control::maximize,Control::close}) {
                const auto b=ui[id];
                if (id==Control::maximize && app.mini_) continue;
                POINT p{client.left+std::lround(b.cx()*app.scale_),client.top+std::lround(b.cy()*app.scale_)};
                require(SendMessageW(hwnd,WM_NCHITTEST,0,MAKELPARAM(p.x,p.y))==HTCLIENT &&
                        app.hit({b.cx(),b.cy()}).control==id,"restored caption buttons receive player clicks");
            }
        };
        SendMessageW(hwnd,WM_SYSCOMMAND,SC_RESTORE,0);
        checkRestore();
        if (zoomed) {
            SendMessageW(hwnd,WM_SYSCOMMAND,SC_MINIMIZE,0);
            require(IsIconic(hwnd),"minimize maximized player a second time");
            require(app.saveSession() && app.lib_.session.maximized,"remember maximized state while minimized");
            ShowWindow(hwnd,SW_RESTORE);
            checkRestore();
        }
        app.playback_.playing=playing;
        app.syncPlaybackTimers(false);
    }

    void spectrumWindowControls() {
        using enum Control;
        app.layout();
        auto& s=app.lib_.session;
        auto& ui=app.ui_;
        auto mouse=[&](UINT message,float x,float y,bool onPanel=true) {
            const auto host=onPanel?app.panelHost():app.window_;
            const float scale=host==app.window_?app.scale_:app.floating_.scale;
            SendMessageW(host,message,0,MAKELPARAM(std::lround(x*scale),std::lround(y*scale)));
        };
        auto tap=[&](Rect r,bool onPanel=false) {
            mouse(WM_LBUTTONDOWN,r.cx(),r.cy(),onPanel);
            mouse(WM_LBUTTONUP,r.cx(),r.cy(),onPanel);
        };
        auto windowRect=[&] {
            RECT rc{};
            GetWindowRect(app.window_,&rc);
            return rc;
        };
        const auto original=ui[spectrumToggle];
        volumeWheel();
        const float art=ui.art.height();
        require((original.cx()+ui[equalizer].cx())/2==ui[seek].cx() && ui[lyricToggle].cx()==ui[seek].cx() &&
                original.right<ui[lyricToggle].left && ui[lyricToggle].right<ui[equalizer].left &&
                original.top>=ui[seek].bottom && original.bottom<ui[play].top,"three controls centered below the progress bar");
        tap(ui[equalizer]);
        require(app.panel_==Panel::eq && app.floating_.window && ui.sliders.size()==Bands::initial,
                "equalizer opens in its own window");
        tap(ui.panelClose,true);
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
        require(app.floating_.window && ui.panel.width()==318 && ui.panel.height()==244,
                "spectrum settings start at their own size");
        tap(ui.spectrumShapes[1],true);
        require(s.flatSpectrum && s.spectrumStyle==spectrum::Style::mirror && s.spectrumBands==16,
                "flat spectrum leaves the animation and count alone");
        auto adjustWidth=[&](bool mini) {
            const auto bar=ui.spectrumWidthBar;
            const auto original=ui.spectrumPlot(s.spectrumBands,mini);
            const auto buttons=ui[visualizer];
            mouse(WM_LBUTTONDOWN,bar.left,bar.cy());
            auto plot=ui.spectrumPlot(s.spectrumBands,mini);
            require((mini?s.miniSpectrumWidth:s.spectrumWidth)==40 &&
                    (mini?s.spectrumWidth:s.miniSpectrumWidth)==100 &&
                    std::abs(plot.width()-.4f*original.width())<.01f && plot.height()==original.height() &&
                    std::abs(plot.cx()-original.cx())<.01f && buttons.width()==ui[visualizer].width(),
                    "width control scales the plot about its center and preserves the hit area");
            mouse(WM_MOUSEMOVE,bar.cx(),bar.cy());
            require(std::abs(ui.plotScale-.7f)<.02f,"drag changes spectrum width continuously");
            mouse(WM_LBUTTONUP,bar.right,bar.cy());
            require(ui.spectrumPlot(s.spectrumBands,mini).width()==original.width(),"full width restored");
        };
        adjustWidth(false);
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
                ui[play].cy()>low[play].cy() && ui[seek].cy()-ui.title.cy()<low[seek].cy()-low.title.cy(),
                "spectrum uses the bottom margin before compressing the track controls");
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
        app.windowMenu({12,40});
        const auto exitIndex=int(app.popup_.options.size())-1;
        require(ui.panel.bottom<=ui.height && app.popup_.options.back().action==Action::exitPlayer &&
                app.popupHit({ui.panel.cx(),ui.panel.bottom-16})==Hit{Control::choice,exitIndex},
                "mini player caption menu keeps the exit command reachable");
        app.cancelPopup();
        tap(ui[visualizer]);
        const auto settingsWindow=app.floating_.window;
        RECT initialSettings{},afterSwitch{};
        require(settingsWindow && GetWindowRect(settingsWindow,&initialSettings) &&
                ui.panel.width()==318 && ui.panel.height()==244 && s.flatSpectrum && sameWindow(),
                "opening the shared spectrum settings from mini preserves the mini player");
        app.toggleMini();
        require(!app.isMini() && app.floating_.window==settingsWindow && GetWindowRect(settingsWindow,&afterSwitch) &&
                EqualRect(&initialSettings,&afterSwitch),"switching to normal mode keeps spectrum window bounds");
        app.toggleMini();
        require(app.isMini() && sameWindow() && app.floating_.window==settingsWindow &&
                GetWindowRect(settingsWindow,&afterSwitch) && EqualRect(&initialSettings,&afterSwitch),
                "switching back to mini keeps spectrum window bounds");
        tap(ui.spectrumShapes[0],true);
        require(!s.flatSpectrum && sameWindow(),"select round corners from mini");
        tap(ui.spectrumChoices.front(),true);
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
        adjustWidth(true);
        const auto miniBar=ui.spectrumHeightBar;
        mouse(WM_LBUTTONDOWN,miniBar.left,miniBar.cy());
        mouse(WM_LBUTTONUP,miniBar.left,miniBar.cy());
        require(s.miniSpectrumHeight==spectrum::miniHeight.low && s.spectrumHeight==spectrum::mainHeight.high &&
                ui[visualizer].height()==s.miniSpectrumHeight+8,"independent mini height");
        tap(ui.panelClose,true);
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
        tap(ui[equalizer]);
        const auto eqHost=app.floating_.window;
        RECT eqBounds{},restored{},overlap{};
        require(app.isMini() && sameWindow() && app.panel_==Panel::eq && ui.panel.height()==486 &&
                GetWindowRect(eqHost,&eqBounds),"mini opens the full editor without resizing the player");
        MONITORINFO monitor{sizeof(monitor)};
        require(GetMonitorInfoW(MonitorFromWindow(eqHost,MONITOR_DEFAULTTONEAREST),&monitor),
                "locate the floating EQ monitor");
        if (std::max(monitor.rcWork.bottom-fixed.bottom,fixed.top-monitor.rcWork.top)>=
            eqBounds.bottom-eqBounds.top+std::lround(8*app.scale_))
            require(!IntersectRect(&overlap,&eqBounds,&fixed),"leave the mini controls accessible when there is room");
        tap(ui.eqModes[1],true);
        require(sameWindow() && app.eqCurveMode_ && ui.panel.width()==704,"full curve above or below mini");
        tap(ui.eqModes[0],true);
        require(GetWindowRect(eqHost,&eqBounds),"slider window over mini");
        app.toggleMini();
        require(!app.isMini() && eqHost==app.floating_.window && GetWindowRect(eqHost,&restored) &&
                EqualRect(&eqBounds,&restored),"restoring the main player preserves the floating editor");
        tap(ui.panelClose,true);
        app.setSpectrumHeight(spectrum::mainHeight.initial);
        app.mouseMove({-1,-1});
    }

    void floatingPanels() {
        using enum Control;
        const auto owner=app.window_;
        const auto& ui=app.ui_;
        const auto& floating=app.floating_;
        RECT player{};
        GetWindowRect(owner,&player);
        auto resizePlayer=[&](bool minimumSize) {
            const int width=minimumSize?std::lround(Layout::minWidth*app.scale_):player.right-player.left;
            const int height=minimumSize?std::lround(Layout::minHeight*app.scale_):player.bottom-player.top;
            SetWindowPos(owner,nullptr,0,0,width,height,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
            require(std::lround(ui.width*app.scale_)==width && std::lround(ui.height*app.scale_)==height,
                    "resize the player while a panel is open");
        };
        auto checkIndependent=[&] {
            const auto host=floating.window;
            const auto panel=ui.panel;
            RECT before{},editor{};
            require(GetWindowRect(host,&before) && panel.left==0 && panel.top==0,
                    "a detached panel uses its own coordinate space");
            if (app.edit_) GetWindowRect(app.edit_,&editor);
            for (bool minimumSize:{true,false}) {
                resizePlayer(minimumSize);
                RECT bounds{};
                require(host==floating.window && GetWindowRect(host,&bounds) && EqualRect(&bounds,&before) &&
                        ui.panel.left==0 && ui.panel.top==0 && ui.panel.width()==panel.width() &&
                        ui.panel.height()==panel.height(),"resizing the player cannot move or resize a floating panel");
                if (app.panel_==Panel::rate)
                    require(ui.rateBar.cx()==ui.panel.cx(),"the floating speed slider stays centered in its own panel");
                if (!IsRectEmpty(&editor))
                    require(app.edit_ && GetWindowRect(app.edit_,&bounds) && EqualRect(&bounds,&editor),
                            "the floating edit control stays aligned during player resizing");
            }
        };
        auto pixels=[&](HWND hwnd,Point p) {
            const bool outside=hwnd!=owner;
            const float scale=outside?floating.scale:app.scale_;
            return POINT{std::lround((p.x-(outside?ui.panel.left:0))*scale),
                         std::lround((p.y-(outside?ui.panel.top:0))*scale)};
        };
        auto mouse=[](HWND hwnd,UINT message,POINT p) {
            SendMessageW(hwnd,message,message==WM_LBUTTONUP?0:MK_LBUTTON,MAKELPARAM(p.x,p.y));
        };
        auto tap=[&](HWND hwnd,Rect r) {
            const auto p=pixels(hwnd,{r.cx(),r.cy()});
            mouse(hwnd,WM_LBUTTONDOWN,p);
            mouse(hwnd,WM_LBUTTONUP,p);
        };
        auto drag=[&](int x,int y) {
            RECT before{};
            GetWindowRect(owner,&before);
            auto source=app.panelHost();
            auto previous=app.g_.target_;
            const auto start=pixels(source,{ui.panel.left+48,ui.panel.top+21});
            mouse(source,WM_LBUTTONDOWN,start);
            require(floating.dragSource==source,"panel title captures the drag");
            POINT finish{x,y};
            ScreenToClient(source,&finish);
            mouse(source,WM_MOUSEMOVE,finish);
            const auto host=floating.window;
            require(app.g_.panelTarget_ && app.g_.panelBitmap_ && app.g_.target_.Get()==previous.Get(),
                    "the first layered frame is ready before mouse-up or any paint message");
            RECT moved{};
            require(host && GetWindow(host,GW_OWNER)==owner && GetWindowRect(host,&moved) &&
                    std::abs(moved.left+std::lround(48*floating.scale)-x)<3 &&
                    std::abs(moved.top+std::lround(21*floating.scale)-y)<3,
                    "owned tool window follows the pointer beyond the player");
            finish={x,y};
            ScreenToClient(source,&finish);
            mouse(source,WM_LBUTTONUP,finish);
            require(!floating.dragSource && GetCapture()!=source,"release drag capture");
            MONITORINFO monitor{sizeof(monitor)};
            require(GetMonitorInfoW(MonitorFromWindow(host,MONITOR_DEFAULTTONEAREST),&monitor) &&
                    GetWindowRect(host,&moved) && moved.left>=monitor.rcWork.left && moved.top>=monitor.rcWork.top &&
                    moved.right<=monitor.rcWork.right && moved.bottom<=monitor.rcWork.bottom,
                    "the entire panel remains reachable after releasing near a screen edge");
            RECT after{};
            GetWindowRect(owner,&after);
            require(EqualRect(&before,&after),"moving the panel leaves player geometry alone");
            BITMAP bitmap{};
            require((GetWindowLongPtrW(host,GWL_EXSTYLE)&WS_EX_LAYERED) &&
                    GetObjectW(app.g_.panelBitmap_,sizeof(bitmap),&bitmap) && bitmap.bmBits,
                    "detached panel has a per-pixel alpha surface");
            GdiFlush();
            const auto* bits=static_cast<const unsigned*>(bitmap.bmBits);
            const int corner=std::lround(16*floating.scale);
            int antialiased=0;
            for (int i=0;i<corner;++i) for (int j=0;j<corner;++j) {
                const auto a=bits[i*bitmap.bmWidth+j]>>24;
                antialiased+=a>0 && a<255;
            }
            require(!bits[0] && (bits[corner*bitmap.bmWidth+corner]>>24)==255 && antialiased>4,
                    "transparent corner, solid fill and smooth transition pixels");
            return host;
        };
        const int x=player.right+160, y=player.top+160;
        const auto initial=app.lib_.theme;
        auto& display=app.lib_.session.display;
        const auto beforeDisplay=display;
        auto context=[&](Point p) {
            auto point=pixels(owner,p);
            ClientToScreen(owner,&point);
            SendMessageW(owner,WM_CONTEXTMENU,reinterpret_cast<WPARAM>(owner),MAKELPARAM(point.x,point.y));
        };
        require(display.cover && display.tip==FilenameTip::truncated,"default covers and clipped-name hints");
        context({ui[lyricsTab].cx(),ui[lyricsTab].cy()});
        require(app.panel_==Panel::none && !floating.window && ui.hasList(),"inactive lyrics tab ignores right-click");
        app.click({lyricsTab});
        app.mouseMove({ui[lyricsTab].cx(),ui[lyricsTab].cy()});
        for (auto control:{lyricsTab,lyric}) {
            context({ui[control].cx(),ui[control].cy()});
            require(ui.sideLyrics && app.panel_==Panel::commands && app.popup_.action==Action::chooseLyrics,
                    "right-click active lyrics tab or text opens lyric settings");
            app.openPanel(Panel::none);
        }
        app.click({listTab});
        context({ui[listTab].cx(),ui[listTab].cy()});
        require(app.panel_==Panel::listSettings && floating.window,"right-click the playlist tab to open display settings");
        checkIndependent();
        const auto artistBox=ui.listSettings[4],albumBox=ui.listSettings[5];
        require(artistBox.cy()==albumBox.cy() && artistBox.right<albumBox.left &&
                artistBox.top==ui.listSettings[3].bottom && albumBox.bottom==ui.listSettings[6].top &&
                ui.panel.height()==324,"artist and album share one row with separate targets");
        tap(floating.window,box(artistBox.right-20,artistBox.cy(),36,20));
        require(!display.artist && !display.album,"artist switch leaves the album setting alone");
        tap(floating.window,box(albumBox.right-20,albumBox.cy(),36,20));
        require(!display.artist && display.album,"album switch leaves the artist setting alone");
        tap(floating.window,artistBox);
        tap(floating.window,albumBox);
        require(display==beforeDisplay,"both labels restore their own setting");
        for (int i:{0,6}) tap(floating.window,ui.listSettings[i]);
        require(!display.cover && display.tip==FilenameTip::always,"cover and hint defaults can be overridden");
        for (int i:{2,3,4,5,6,9}) tap(floating.window,ui.listSettings[i]);
        require(display==PlaylistDisplay{FilenameTip::truncated,false,false,true,true,15,4} &&
                ui.rowHeight==51 && ui.listSettings.size()==13,"playlist has only font and height adjustments");
        auto wheelPos=pixels(floating.window,{ui.listSettings[8].cx(),ui.listSettings[8].cy()});
        ClientToScreen(floating.window,&wheelPos);
        SendMessageW(floating.window,WM_MOUSEWHEEL,MAKEWPARAM(0,WHEEL_DELTA),MAKELPARAM(wheelPos.x,wheelPos.y));
        require(display.size==16 && ui.rowHeight==54,"wheel over playlist font size adjusts the list");
        tap(floating.window,ui.listSettings[8]);
        tap(floating.window,ui.listSettings[11]);
        require(ui.rowHeight==48,"clicking each value restores the default row geometry");
        tap(floating.window,ui.listSettings[12]);
        require(display.height==49 && ui.rowHeight==49,"manual height starts at the actual row height");
        auto heightWheel=[&](int ticks) {
            const auto box=ui.listSettings[11];
            auto point=pixels(floating.window,{box.cx(),box.cy()});
            ClientToScreen(floating.window,&point);
            SendMessageW(floating.window,WM_MOUSEWHEEL,MAKEWPARAM(0,ticks*WHEEL_DELTA),MAKELPARAM(point.x,point.y));
        };
        heightWheel(-3);
        tap(floating.window,ui.listSettings[9]);
        require(display.size==15 && display.height==46 && ui.rowHeight==46,
                "wheel over row height preserves independent font size");
        app.changeListSetting(9,9);
        require(display.height==46 && ui.rowHeight==display.minimumHeight() && ui.rowHeight>46,
                "a large font temporarily expands a compact manual row");
        tap(floating.window,ui.listSettings[10]);
        tap(floating.window,ui.listSettings[8]);
        require(display.height==46 && ui.rowHeight==46,"shrinking the font restores the preferred manual height");
        heightWheel(-100);
        require(display.height==display.minimumHeight() && ui.rowHeight==display.height,"row height has a safe lower bound");
        heightWheel(100);
        require(ui.rowHeight==PlaylistDisplay::maxHeight,"wheel respects the maximum row height");
        tap(floating.window,ui.listSettings[11]);
        require(!display.height && ui.rowHeight==48,"reset restores automatic height");
        tap(floating.window,ui.listSettings[5]);
        require(display.singleLine() && display.cover && ui.rowHeight==28 && ui.albumHeight==40,
                "hiding all text fields compacts songs and preserves the album controls");
        for (int i=0;i<4;++i) tap(floating.window,ui.listSettings[10]);
        require(ui.rowHeight==24 && display.height==24,"single-line songs support compact height");
        tap(floating.window,ui.listSettings[11]);
        heightWheel(-100);
        require(display.height==24 && ui.rowHeight==24,"manual single-line height can go below the two-line minimum");
        for (int toggle:{3,4,5}) {
            tap(floating.window,ui.listSettings[toggle]);
            require(!display.singleLine() && ui.rowHeight>=40 && display.height==24,"each text field reserves a second line");
            tap(floating.window,ui.listSettings[toggle]);
            require(ui.rowHeight==24,"compact manual height returns when the field is hidden");
        }
        tap(floating.window,ui.listSettings[11]);
        tap(floating.window,ui.panelClose);
        require(!floating.window,"close the playlist display tool");
        context({ui.list.cx(),ui.list.bottom-6});
        require(app.panel_==Panel::listSettings && floating.window,"right-clicking empty playlist space opens the same tool");
        app.openPanel(Panel::none);
        display=beforeDisplay;
        app.layout();
        resizePlayer(true);
        app.click({equalizer});
        require(floating.window && ui.panel.width()==540 && ui.panel.height()==486 &&
                ui.panel.width()>ui.width && ui.panel.height()>ui.height,
                "opening the EQ on the smallest player immediately gives all eight sliders full space");
        checkIndependent();
        tap(floating.window,ui.eqModes[1]);
        require(ui.panel.width()==704 && ui.panel.height()==486,"the curve gets a full-size plot without dragging");
        checkIndependent();
        tap(floating.window,ui.eqModes[0]);
        tap(floating.window,ui.panelClose);
        app.click({theme});
        require(floating.window && ui.panel.width()==500 && ui.panel.height()==292,
                "theme opens at full size without dragging");
        tap(floating.window,box(ui.panel.cx(),ui.panel.top+22,10,10));
        resizePlayer(true);
        require(ui.panel.width()==500 && ui.panel.height()==292,"narrowing the player keeps all theme columns");
        const auto host=drag(x,y);
        checkIndependent();
        require(drag(x-350,y+110)==host,"reposition the same floating window");
        tap(host,ui.colors[3]);
        require(app.lib_.theme==3 && floating.window==host,"change theme on the detached surface");
        tap(host,ui.fontPage);
        require(app.panel_==Panel::fonts && floating.window==host && app.drawFloatingPanel(),
                "switch from themes to UI fonts in the same detached window");
        const auto& choices=app.fontPanel_.lists;
        require(!choices[0].empty() && choices[1].size()>1,"font lists include defaults and installed fonts");
        for (int script:{0,1}) {
            if (choices[script].size()<2) continue;
            const auto r=ui.fontLists[script];
            tap(host,box(r.cx(),r.top+46,12,12));
            require(app.g_.uiFonts().names[script]==choices[script][1].family &&
                    app.lib_.session.uiFonts==app.g_.uiFonts(),"font choice applies immediately to the whole UI");
        }
        auto mixed=app.g_.infoLayout(L"音A乐12，B",380,16,false);
        for (UINT32 i=0;i<7;++i) {
            wchar_t name[256]{};
            check_hresult(mixed->GetFontFamilyName(i,name,256));
            const int script=i==0 || i==2 || i==5?0:1;
            require(std::wstring_view(name)==app.g_.uiFonts().family(script),"mixed scripts have distinct font ranges");
        }
        sendTestKey(host,VK_END);
        require(app.fontPanel_.scroll[1]>0 && app.lib_.session.uiFonts.names[1]==choices[1].back().family,
                "keyboard selection reveals the last English family");
        auto scrollPoint=pixels(host,{ui.fontLists[1].cx(),ui.fontLists[1].cy()});
        ClientToScreen(host,&scrollPoint);
        const auto oldScroll=app.fontPanel_.scroll[1];
        SendMessageW(host,WM_MOUSEWHEEL,MAKEWPARAM(0,WHEEL_DELTA),MAKELPARAM(scrollPoint.x,scrollPoint.y));
        require(app.fontPanel_.scroll[1]<oldScroll && app.fontPanel_.scroll[0]==0,
                "the two font lists scroll independently");
        tap(host,ui.fontSearch);
        require(app.edit_ && floating.editWindow,"font search has a native IME editor");
        SetWindowTextW(app.edit_,L"微软雅黑");
        require(!app.fontPanel_.matches[0].empty() && !app.fontPanel_.matches[0].front(),
                "search UI fonts by localized family name");
        SetWindowTextW(app.edit_,L"GeOrGiA");
        require(!app.fontPanel_.matches[1].empty() && app.fontPanel_.matches[0].empty(),
                "filter installed family names without regard to case");
        require(app.drawFloatingPanel(),"render filtered font counts");
        for (int script:{0,1}) {
            const auto label=std::to_wstring(app.fontPanel_.matches[script].size())+L"/"+
                             std::to_wstring(choices[script].size());
            const auto& runs=app.g_.textRuns_;
            require(std::any_of(runs.begin(),runs.end(),[&](const auto& run){return run.text==label;}),
                    "each font column displays its matches and total, including zero matches");
        }
        tap(host,box(ui.fontLists[1].cx(),ui.fontLists[1].top+12,12,12));
        require(app.g_.uiFonts().names[1]==L"Georgia","select the filtered font rather than its display index");
        app.g_.setFonts({}); // Simulate the fallback in use before the family was installed.
        SendMessageW(owner,WM_FONTCHANGE,0,0);
        require(app.g_.uiFonts()==app.lib_.session.uiFonts && app.g_.uiFonts().names[1]==L"Georgia" &&
                app.fontPanel_.query==L"GeOrGiA" && app.fontPanel_.matches[0].empty() &&
                !app.fontPanel_.matches[1].empty() && app.drawFloatingPanel(),
                "system font changes refresh active fonts without losing the filter");
        tap(host,box(ui.fontSearch.right-12,ui.fontSearch.cy(),12,12));
        require(!app.edit_ && app.fontPanel_.matches[1].size()==choices[1].size(),"clear font filter");
        tap(host,ui.fontDefaults);
        require(!app.g_.uiFonts().custom() && !app.lib_.session.uiFonts.custom(),"reset both UI fonts");
        tap(host,ui.themePage);
        require(app.panel_==Panel::colors && app.lib_.theme==3,"font settings preserve the theme");
        require(app.hit({ui.colors[3].cx(),ui.colors[3].cy()}).control<panelBody,"no stale hit area behind a detached panel");
        const auto volumeBefore=app.lib_.volume;
        const int direction=volumeBefore>=.5?-1:1;
        auto at=pixels(owner,{ui.art.cx(),ui.art.cy()});
        ClientToScreen(owner,&at);
        SendMessageW(owner,WM_MOUSEWHEEL,MAKEWPARAM(0,direction*WHEEL_DELTA),MAKELPARAM(at.x,at.y));
        require(std::abs(app.lib_.volume-volumeBefore-.01*direction)<.0001 && floating.window==host,
                "wheel still controls player volume underneath the former panel");
        SendMessageW(owner,WM_TIMER,App::volumeTimer,0);
        app.setVolume(volumeBefore);
        tap(owner,ui[equalizer]);
        require(app.panel_==Panel::eq && floating.window==host,"switch to equalizer without moving back onto the player");
        checkIndependent();
        tap(host,ui.eqCounts.front());
        require(app.lib_.gains.size()==3 && floating.window==host,"resize floating EQ by changing the band count");
        tap(host,ui.eqInterpolationTabs[1]);
        require(app.lib_.gains.cubicSpline && !app.eqCurveMode_,"select spline from the floating sliders");
        tap(host,ui.eqFilterTabs[1]);
        require(app.lib_.gains.mode==EqMode::minimumPhaseFir && app.lib_.eqSource() &&
                app.lib_.eqSource()->mode==EqMode::minimumPhaseFir,"FIR also applies to the original preview");
        tap(host,ui.eqFilterTabs[0]);
        require(app.lib_.gains.mode==EqMode::fittedIir && app.lib_.eqSource()->mode==EqMode::fittedIir,
                "switch back to IIR on the detached editor");
        const auto bar=ui.sliders.at(0);
        mouse(host,WM_LBUTTONDOWN,pixels(host,{bar.cx(),bar.cy()}));
        mouse(host,WM_MOUSEMOVE,pixels(host,{bar.cx(),bar.top-12}));
        mouse(host,WM_LBUTTONUP,pixels(host,{bar.cx(),bar.top-12}));
        require(app.lib_.gains[0]==12,"drag EQ in floating coordinates");
        tap(host,ui.frequencyBox(0));
        require(app.panel_==Panel::eq && app.editingFrequency() && app.edit_ && GetWindow(GetParent(app.edit_),GW_OWNER)==host,
                "frequency editor belongs to the floating EQ");
        SetWindowTextW(app.edit_,L"1000");
        require(app.invalidFrequency(),"floating editor validates on change");
        SendMessageW(GetParent(app.edit_),App::editEnter,0,0);
        require(app.editingFrequency() && app.lib_.gains.frequency(0)==80,"reject duplicate floating frequency");
        SetWindowTextW(app.edit_,L"20");
        require(!app.invalidFrequency() && app.lib_.gains.frequency(0)==20,"floating editor applies immediately");
        checkIndependent();
        SendMessageW(GetParent(app.edit_),App::editEnter,0,0);
        require(app.panel_==Panel::eq && floating.window==host && app.lib_.gains.frequency(0)==20 &&
                app.lib_.gains[0]==12,"confirm frequency in the same floating EQ without changing gain");
        tap(host,ui.eqModes[1]);
        require(app.eqCurveMode_ && floating.window==host && app.lib_.gains.cubicSpline,
                "slider and inline frequency edits preserve spline in the floating curve editor");
        checkIndependent();
        const auto plotWidth=ui.eqPlot.width();
        for (bool hidden:{true,false}) {
            app.togglePlaylist();
            require(app.playlistHidden()==hidden && floating.window==host && ui.eqPlot.width()==plotWidth &&
                    app.panel_==Panel::eq,"collapsing the playlist keeps the detached EQ open at full size");
        }
        sendTestKey(host,VK_DELETE);
        require(app.lib_.gains.size()==3,"minimum anchors preserved by the Delete key");
        const auto limited=app.lib_.gains;
        const EqPlot floatingPlot(ui.eqPlot,limited);
        const auto end=pixels(host,{ui.eqPlot.cx(),ui.eqPlot.bottom+9});
        mouse(host,WM_LBUTTONDOWN,pixels(host,floatingPlot.point(limited.frequency(1))));
        require(app.eqGesture_ && app.eqSelected_==1,"capture floating anchor");
        mouse(host,WM_MOUSEMOVE,end);
        mouse(host,WM_LBUTTONUP,end);
        require(!app.eqGesture_ && app.lib_.gains==limited,"drag-out respects the minimum point count");
        const auto curveWidth=ui.panel.width();
        sendTestKey(host,VK_INSERT);
        require(app.lib_.gains.size()==4 && ui.panel.width()==curveWidth,"add a point without moving the floating plot");
        sendTestKey(host,VK_DELETE);
        require(app.lib_.gains.size()==3 && app.lib_.gains.frequency(0)==20,"delete just the selected point");
        tap(host,ui.eqInterpolationTabs[0]);
        tap(host,ui.eqModes[0]);
        require(!app.lib_.gains.cubicSpline && !app.eqCurveMode_,"curve selection carries over to floating sliders");
        tap(host,ui.eqSaveAsBtn);
        require(app.panel_==Panel::edit && app.edit_ && GetWindow(GetParent(app.edit_),GW_OWNER)==host,
                "preset editor belongs to the floating EQ");
        checkIndependent();
        SendMessageW(GetParent(app.edit_),App::editEsc,0,0);
        require(app.panel_==Panel::eq && host==floating.window,"cancel preset dialog back to floating EQ");
        tap(host,ui.panelClose);
        require(!IsWindow(host) && !floating.window && !app.g_.panelTarget_ && app.panel_==Panel::none,
                "closing floating EQ releases its target without closing the player");
        app.setBands(Bands{});
        app.selectTheme(initial);
        app.click({about});
        auto aboutHost=drag(-24,-32);
        checkIndependent();
        sendTestKey(aboutHost,VK_ESCAPE);
        require(!floating.window && app.panel_==Panel::none,"escape closes detached about");
        app.click({visualizer});
        auto graphHost=drag(x,y);
        checkIndependent();
        const auto beforeHeight=app.lib_.session.spectrumHeight;
        const auto heightBar=ui.spectrumHeightBar;
        tap(graphHost,box(heightBar.right,heightBar.cy(),4,4));
        require(app.lib_.session.spectrumHeight==spectrum::mainHeight.high && graphHost==floating.window,
                "floating spectrum slider adjusts the player layout");
        app.setSpectrumHeight(beforeHeight);
        tap(owner,ui[speed]);
        checkIndependent();
        const auto speedBefore=app.lib_.rate;
        require(app.lib_.keepPitch && ui.checkBox.top>ui.speeds.back().bottom && ui.checkBox.bottom<ui.panel.bottom,
                "pitch checkbox below speed presets starts checked");
        tap(graphHost,box(ui.panel.right-35,ui.checkBox.cy(),4,4));
        require(app.lib_.keepPitch && app.panel_==Panel::rate,"blank space in the floating pitch row is inert");
        tap(graphHost,ui.checkMark());
        require(!app.lib_.keepPitch && app.lib_.rate==speedBefore,"change pitch mode without changing speed");
        tap(graphHost,ui.speeds.back());
        require(app.lib_.rate==speedChoices.back() && floating.window==graphHost,"choose speed in the detached panel");
        require(!app.lib_.keepPitch,"a speed preset retains the pitch setting");
        sendTestKey(graphHost,'P');
        require(app.lib_.keepPitch,"keyboard toggle in the floating panel");
        app.setRate(speedBefore);
        tap(owner,ui[sound]);
        require(app.panel_==Panel::volume && !floating.window && !app.movablePanel(),"volume popup remains anchored");
        app.openPanel(Panel::none);
        resizePlayer(true);
        app.openPanel(Panel::picker);
        require(floating.window && ui.panel.width()==764 && ui.panel.height()==548,
                "file picker opens with the places sidebar even on a small player");
        app.startEditor(L"C:\\Music");
        // Simulate an unavailable layered target, then drag the fallback out again.
        app.closeFloating();
        app.layout();
        require(app.edit_ && GetParent(app.edit_)==owner,"fallback keeps the file path editable");
        auto pickerHost=drag(x,y);
        require(ui.panel.width()==764 && ui.panel.height()==548 && app.edit_ &&
                GetWindow(GetParent(app.edit_),GW_OWNER)==pickerHost && app.editorText()==L"C:\\Music",
                "detach a full-size picker from a small player without losing the path editor");
        checkIndependent();
        require(drag(x-250,y+50)==pickerHost,"the native edit follows its floating owner");
        RECT edit{},client{};
        GetWindowRect(app.edit_,&edit);
        GetWindowRect(pickerHost,&client);
        require(edit.left>client.left && edit.right<client.right && edit.top>client.top && edit.bottom<client.bottom,
                "path editor stays over the picker");
        const auto wasRecursive=app.picker_.recursive;
        tap(pickerHost,ui.checkBox);
        require(app.picker_.recursive!=wasRecursive,"picker input goes to floating panel");
        app.picker_.recursive=wasRecursive;
        SendMessageW(pickerHost,WM_CLOSE,0,0);
        require(!app.edit_ && !floating.window && !floating.editWindow && IsWindow(owner),"closing picker keeps player alive");
        app.popup_={};
        app.popup_.trackPath=L"C:\\音乐\\"+std::wstring(160,L'长')+L"\\曲目 03.flac";
        app.openPanel(Panel::info);
        auto infoHost=drag(x,y);
        checkIndependent();
        const auto& pathRow=app.info_.lines.back();
        require(app.info_.text==app.popup_.trackPath.native() &&
                app.hit({pathRow.bounds.cx(),pathRow.bounds.cy()},true).control==infoLine,
                "floating path is a single copyable field even if clipped");
        tap(infoHost,pathRow.bounds);
        require(app.info_.selection().empty() && app.popup_.message.empty(),
                "simple click does not select or copy a row");
        const auto start=pixels(infoHost,{pathRow.bounds.left+1,pathRow.bounds.top+2});
        const auto finish=pixels(infoHost,{pathRow.bounds.right-1,pathRow.bounds.bottom+1});
        mouse(infoHost,WM_LBUTTONDOWN,start);
        mouse(infoHost,WM_MOUSEMOVE,finish);
        require(app.info_.selection()==app.popup_.trackPath.native(),"drag selects the complete original path");
        mouse(infoHost,WM_LBUTTONUP,finish);
        require(app.info_.selection()==app.popup_.trackPath.native(),"release leaves selection ready for Ctrl+C");
        auto& text=app.info_;
        app.popup_.trackPath=L"C:\\音乐\\"+std::wstring(200,L'长')+L"\\"+std::wstring(200,L'长')+
                             L"\\"+std::wstring(200,L'长')+L"\\尾声.flac";
        app.prepareInfo();
        require(text.limit>0 && text.selection().empty() && text.text==app.popup_.trackPath.native(),
                "long text wraps below the viewport without losing original characters");
        auto point=pixels(infoHost,{text.viewport.cx(),text.viewport.cy()});
        ClientToScreen(infoHost,&point);
        SendMessageW(infoHost,WM_MOUSEWHEEL,MAKEWPARAM(0,-30*WHEEL_DELTA),MAKELPARAM(point.x,point.y));
        require(text.scroll==text.limit &&
                text.position({text.viewport.right-1,text.viewport.bottom-1})==text.text.size(),
                "the final character can be reached and selected after scrolling");
        tap(infoHost,ui.panelClose);
        require(app.info_.lines.empty() && app.info_.text.empty(),"release info layouts on close");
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
            if (ui.hasList())
                require(p.left>=ui[splitter].right && p.cx()<=ui.split+30 && p.right<ui[pin].left,
                        "collapse control stays beside the splitter");
            else require(ui[mini].right<p.left && p.cx()>=ui.width-32*ui.playerScale,"expand is the rightmost toolbar control");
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
        checkMaximizedFrame();
        SendMessageW(hwnd,RegisterWindowMessageW(L"TaskbarButtonCreated"),0,0);
        checkMaximizedFrame();
        minimizeWindow();
        toggle();
        auto tall=bounds();
        require(!IsZoomed(hwnd) && !ui.hasList() && tall.bottom-tall.top==fullHeight &&
                tall.right-tall.left==fullPlayer,"collapse just the right pane from maximized");
        toggle();
        require(ui.hasList(),"re-expand maximized");
        checkMaximizedFrame();
        app.click({maximize});
        auto normal=bounds();
        require(EqualRect(&normal,&restored),"preserve normal bounds through maximized playlist toggle");
        require(app.saveSession() && !s.maximized,"saving after restore remembers the normal window");
        const auto pixels=[&](int units){return MulDiv(units,GetDpiForWindow(hwnd),96);};
        auto checkMinimum=[&](int width) {
            MINMAXINFO limits{};
            SendMessageW(hwnd,WM_GETMINMAXINFO,0,reinterpret_cast<LPARAM>(&limits));
            require(limits.ptMinTrackSize.x==pixels(width) && limits.ptMinTrackSize.y==pixels(Layout::minHeight),
                    "DPI-scaled resize limits");
        };
        checkMinimum(Layout::minWidth);
        app.pressed_=app.hit({ui.split,150});
        app.mouseMove({-50,150});
        require(ui.split==Layout::minPlayerWidth,"drag to minimum player width");
        app.mouseMove({ui.width+50,150});
        require(std::abs(ui.width-ui.split-Layout::minListWidth)<.01f,"drag to minimum list width");
        app.pressed_={};
        constexpr auto flags=SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE;
        SetWindowPos(hwnd,nullptr,0,0,pixels(Layout::minWidth),pixels(Layout::minHeight),flags);
        const auto minimum=bounds();
        toggle();
        checkMinimum(Layout::minPlayerWidth);
        require(std::lround(ui.width*app.scale_)==pixels(Layout::minPlayerWidth) && app.saveSession(),
                "save minimum collapsed window");
        toggle();
        require(app.lib_.load(state),"load minimum collapsed window");
        app.restoreSession();
        require(!ui.hasList() && std::lround(ui.width*app.scale_)==pixels(Layout::minPlayerWidth),
                "restore the minimum player below the old width");
        toggle();
        restored=bounds();
        require(EqualRect(&minimum,&restored),"restore both minimum panes");
        SetWindowPos(hwnd,nullptr,0,0,normal.right-normal.left,normal.bottom-normal.top,flags);
        s.split=savedRatio;
        app.layout();
        app.mouseMove({-1,-1});
    }

    void playlistSearch() {
        using enum Control;
        auto& lib=app.lib_;
        auto saved=std::move(lib);
        lib=Library{};
        const auto& ui=app.ui_;
        auto checkSearchFont=[&](const char* reason) {
            // Inspect the native edit itself, not the fallback drawn by render().
            // Rich Edit reports the actual character height in twips.
            CHARFORMAT2W cf{};
            cf.cbSize=sizeof(cf);
            SendMessageW(app.searchEdit_,EM_GETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&cf));
            require((cf.dwMask&CFM_SIZE) && MulDiv(cf.yHeight,GetDpiForWindow(app.searchEdit_),1440)==
                    std::lround(14*app.scale_),reason);
        };
        auto clickAt=[&](float x,float y) {
            auto point=MAKELPARAM(std::lround(x*app.scale_),std::lround(y*app.scale_));
            SendMessageW(app.window_,WM_LBUTTONDOWN,MK_LBUTTON,point);
            SendMessageW(app.window_,WM_LBUTTONUP,0,point);
        };
        app.openSearch();
        checkSearchFont("first search uses the scaled UI font");
        clickAt(ui[searchBox].left+4,ui[searchBox].cy());
        require(app.searchEdit_,"clicking inside the empty search field keeps it open");
        clickAt(ui.list.cx(),ui.list.cy());
        require(!app.searchEdit_ && !ui[searchBox].width(),"clicking blank playlist space folds empty search");
        auto song=[](const wchar_t* path,const wchar_t* artist=L"") {
            Track item;
            item.path=path;
            item.artist=artist;
            item.duration=183;
            item.info={8048576,320000,44100,2,16};
            item.requested=item.cached=true;
            return item;
        };
        lib.defaultAlbum().items={song(L"夜航\\序曲.flac"),song(L"夏夜来信.mp3"),song(L"Starry Night.m4a")};
        lib.defaultAlbum().items[2].title=L"星空";
        lib.create(L"练习曲");
        auto& album=lib.create(L"海边日记");
        album.items={song(L"序章.wav"),song(L"入夜.flac",L"Blue"),song(L"海浪.wav",L"Blue")};
        album.items[2].setAlbum(L"盛夏夜曲");
        album.expanded=false;
        album.current=1;
        lib.activeId=album.id;
        for (int i=0;i<12;++i) lib.defaultAlbum().items.push_back(song(L"散步.mp3"));
        app.rebuild(false);
        app.scrollTo(108);
        const auto original=app.rows_;
        const auto button=ui[search];
        require(button.right<ui[add].left && app.hit({button.cx(),button.cy()})==Hit{search},"search left of add");
        clickAt(button.cx(),button.cy());
        require(app.searchEdit_ && ui[searchBox].width()>0 && app.rows_==original,"open native search field");
        checkSearchFont("reopening search at the same DPI must restore its font");
        const auto originalTheme=lib.theme;
        app.selectTheme(0);
        checkSearchFont("switching themes preserves the search font");
        app.selectTheme(originalTheme);
        const auto originalScale=app.scale_;
        for (float scale:{1.f,1.25f,1.5f,1.75f,2.f,originalScale}) {
            app.scale_=scale;
            app.positionSearch();
            checkSearchFont("search font tracks display scale changes");
        }
        auto type=[&](const wchar_t* text) {SetWindowTextW(app.searchEdit_,text);};
        type(L"夜Music");
        require(app.filter_.query==L"夜Music","native mixed-script search reaches the playlist");
        SendMessageW(app.searchEdit_,EM_SETSEL,1,3);
        auto trial=lib.session.uiFonts;
        trial.names[1]=L"Arial";
        app.applyFonts(trial);
        ComPtr<IUnknown> ole;
        ComPtr<ITextDocument> doc;
        SendMessageW(app.searchEdit_,EM_GETOLEINTERFACE,0,reinterpret_cast<LPARAM>(ole.GetAddressOf()));
        require(ole && SUCCEEDED(ole.As(&doc)),"native search supports mixed fonts");
        for (int i:{0,1}) {
            ComPtr<ITextRange> range;
            ComPtr<ITextFont> face;
            check_hresult(doc->Range(i,i+1,&range));
            check_hresult(range->GetFont(&face));
            BSTR name{};
            check_hresult(face->GetName(&name));
            const std::wstring actual(name,SysStringLen(name));
            SysFreeString(name);
            require(actual==trial.family(i),"search uses the selected Chinese and English fonts");
        }
        require(SendMessageW(app.searchEdit_,EM_GETSEL,0,0)==MAKELONG(1,3),"font change preserves search selection");
        app.applyFonts({});
        type(L"");
        SendMessageW(app.searchEdit_,WM_CHAR,L'夜',0);
        clickAt(ui.list.cx(),ui.list.bottom-8);
        require(app.searchEdit_ && app.filter_.query==L"夜","blank space preserves a nonempty search");
        require(app.filter_.total==3 && app.filter_.counts.at(album.id)==2 &&
                app.rows_==std::vector<Row>{{lib.defaultId},{lib.defaultId,1},{album.id},{album.id,1},{album.id,2}} &&
                !album.expanded && app.scroll_==0,"live search: ignore directory, expand matches, retain original offsets");
        render(L"search.png",856,584,Panel::none,Session::defaultTheme);
        require(ui[searchBox].right<ui[search].left && ui[searchBox].cy()==ui.headerY,"inline search in wide pane");
        const auto searchRows=app.rows_;
        app.click({lyricsTab});
        require(ui.sideLyrics && !ui[searchBox].width() && !IsWindowVisible(app.searchEdit_) &&
                app.filter_.query==L"夜","hide the editor, retain the current search");
        app.openSearch();
        require(ui.hasList() && !ui.sideLyrics && ui[searchBox].width()>0 && app.rows_==searchRows,
                "search from side lyrics restores the filtered list");
        render(L"search-narrow.png",Layout::minWidth,Layout::minHeight);
        require(ui[searchBox].top>ui[add].bottom && ui[searchBox].bottom<ui.list.top &&
                app.hit({ui[searchClear].cx(),ui[searchClear].cy()})==Hit{searchClear},"compact search and clear");
        app.click({group,app.rowIndex({album.id})});
        require(app.rows_.size()==3 && app.filter_.total==3 && !album.expanded,"folding results retains count");
        type(L" 海边　bLuE  ");
        require(app.filter_.total==2 && app.rows_[1]==Row{album.id,1},"match album and artist together");
        type(L"盛夏");
        require(app.filter_.total==1 && app.rows_.back()==Row{album.id,2},"match embedded album name");
        type(L"STAR");
        require(app.filter_.total==1 && app.rows_==std::vector<Row>{{lib.defaultId},{lib.defaultId,2},{album.id}},
                "case-insensitive filename and unmatched current header in saved order");
        type(L"星空");
        require(app.filter_.total==1 && app.rows_[1]==Row{lib.defaultId,2},"match title tag");
        app.drag_.source={album.id,1};
        auto filtered=app.dropTarget({ui.list.cx(),ui.row(app.rowIndex({lib.defaultId,2}),0).top+6}).slot;
        require(filtered.group==lib.defaultId && filtered.index==2,"drag accounts for hidden songs in the default album");
        app.drag_={};
        type(L"未收录");
        require(app.rows_==std::vector<Row>{{album.id}} && !app.filter_.total && ui[searchBox].width()>0 &&
                app.hit({ui[clearAll].cx(),ui[clearAll].cy()}).control==none,"no matches keeps editor, disables trash");
        render(L"search-empty.png",750,510,Panel::none,Session::defaultTheme);
        lib.defaultAlbum().items[1].artist=L"未收录";
        app.searchDirty_=true;
        app.finishMetadataSorts();
        require(app.filter_.total==1 && app.rows_[1]==Row{lib.defaultId,1},"metadata refreshes results");
        app.changeListSetting(3);
        app.changeListSetting(4);
        require(app.unfilteredScroll_==75 && ui.rowHeight==28,
                "changing to single lines during search preserves the unfiltered album and fractional song position");
        app.changeListSetting(4);
        app.changeListSetting(3);
        app.click({searchClear});
        require(!app.filter_.active() && app.rows_==original && app.searchEdit_ && app.scroll_==108,
                "clear restores scroll, original order and folded albums");
        type(L" 　");
        clickAt(12,ui.art.cy());
        require(!app.searchEdit_ && app.rows_==original && app.scroll_==108,
                "blank player space closes whitespace-only search and preserves scroll");
        app.openSearch();
        type(L"海边");
        require(app.filter_.total==3 && app.rows_.size()==4,"album name matches all its songs");
        sendTestKey(app.searchEdit_,VK_DOWN);
        require(app.focus_==Hit{row,1},"down focuses first matching song");
        app.openSearch();
        app.togglePlaylist();
        require(!ui.hasList() && !(GetWindowLongPtrW(app.searchEdit_,GWL_STYLE)&WS_VISIBLE),"hide search with list");
        app.openSearch();
        require(ui.hasList() && app.filter_.total==3,"restore filter when expanding");
        checkSearchFont("expanding the playlist preserves the search font");
        sendTestKey(app.searchEdit_,VK_ESCAPE);
        require(!app.searchEdit_ && !app.filter_.active() && app.rows_==original && app.scroll_==108 &&
                !album.expanded && album.current==1 && lib.activeId==album.id,"Escape preserves playback and original view");
        app.click({search});
        checkSearchFont("reopening search after Escape restores the scaled font");
        type(L"盛夏");
        app.click({remove,1});
        require(album.size()==2 && album.items[1].path==L"入夜.flac" && album.current==1 &&
                app.rows_==std::vector<Row>{{album.id}} && app.filter_.total==0,"remove only the matching song at its original index");
        type(L"夜");
        app.click({clearAll});
        require(app.panel_==Panel::confirm && !(GetWindowLongPtrW(app.searchEdit_,GWL_STYLE)&WS_VISIBLE) &&
                app.popup_.message.find(L"未匹配")!=std::wstring::npos,"confirm full scope of clear under search");
        app.cancelPopup();
        require(app.filter_.total==2 && GetWindowLongPtrW(app.searchEdit_,GWL_STYLE)&WS_VISIBLE,
                "cancelling restores search field and results");
        app.click({search});
        require(!app.searchEdit_ && !app.filter_.active() && !album.expanded,"toggle search off via magnifier");

        auto& book=lib.create(L"山海漫游 · 有声书");
        for (int i=1;i<=95;++i)
            book.items.push_back(song(std::format(L"第 {:02} 集  沿海旅行.wav",i).c_str(),L"山海漫游"));
        book.select(11);
        lib.activeId=book.id;
        const auto beforeBook=app.playback_;
        app.playback_={52,183,1.,true,true};
        app.rebuild(false);
        app.scrollTo(0);
        const int header=app.rowIndex({book.id});
        const float boundary=header*ui.rowHeight;
        require(header>0 && app.rows_==lib.rows() && ui.frozenRow<0 && !ui[locateTrack].width(),
                "a later album stays below earlier albums and has no off-screen link");
        app.scrollTo(boundary-ui.rowHeight);
        const auto ordinary=ui.row(header,app.scroll_);
        const auto link=ui[locateTrack];
        require(ui.frozenRow<0 && ordinary.top==ui.list.top+ui.rowHeight &&
                ui.scrollArea().top==ui.list.top && ordinary.contains({link.cx(),link.cy()}) &&
                app.hit({link.cx(),link.cy()})==Hit{locateTrack},"the ordinal follows the natural album row");
        const auto trackTop=ui[scrollbar].top;
        app.scrollTo(boundary);
        require(ui.frozenRow==header && ui.row(header,app.scroll_).top==ui.list.top &&
                ui[scrollbar].top==trackTop,"the real header sticks at the upper edge without moving the scrollbar");
        app.scrollTo(boundary+17);
        require(ui.rowAt(ui.list.top+4,app.scroll_)==header &&
                ui.rowAt(ui.scrollArea().top+1,app.scroll_)==header+1,"partial first track hit below the frozen row");
        const float oldRow=app.scroll_/ui.rowHeight;
        app.changeListSetting(9);
        app.changeListSetting(12);
        const auto enlargedRow=ui.row(header+2,app.scroll_);
        require(ui.rowHeight==52 && std::abs(app.scroll_/ui.rowHeight-oldRow)<.001f &&
                ui.frozenRow==header && app.hit({ui[locateTrack].cx(),ui[locateTrack].cy()})==Hit{locateTrack} &&
                app.hit({enlargedRow.cx(),enlargedRow.cy()})==Hit{row,header+2},
                "custom row heights preserve the scrolled song, sticky link and track hit targets");
        app.changeListSetting(12,18);
        const auto manualRow=ui.row(header+2,app.scroll_);
        require(ui.rowHeight==70 && std::abs(app.scroll_/ui.rowHeight-oldRow)<.001f &&
                ui.frozenRow==header && app.hit({ui[locateTrack].cx(),ui[locateTrack].cy()})==Hit{locateTrack} &&
                app.hit({manualRow.cx(),manualRow.cy()})==Hit{row,header+2},
                "manual height preserves the anchor, sticky album and hit targets");
        app.changeListSetting(11);
        app.changeListSetting(8);
        app.changeListSetting(11);
        app.changeListSetting(3);
        app.changeListSetting(4);
        require(ui.frozenRow==header && ui.scrollArea().top==ui.list.top+40 &&
                app.hit({ui[locateTrack].cx(),ui[locateTrack].cy()})==Hit{locateTrack},
                "single-line songs beneath a full-height sticky album retain the ordinal link");
        const auto firstSong=ui.row(header+1,app.scroll_);
        require(firstSong.height()==26 && std::abs(firstSong.top-ui.scrollArea().top+17.f/48*28)<.001f &&
                ui.rowAt(ui.scrollArea().top+1,app.scroll_)==header+1,
                "the first visible song keeps its partially scrolled position below the pinned header");
        app.locateCurrentTrack();
        const int selectedIndex=app.rowIndex({book.id,book.current});
        const auto located=ui.row(selectedIndex,app.scroll_);
        require(ui.frozenRow==header && std::abs(located.cy()-ui.scrollArea().cy())<1 &&
                app.hit({located.cx(),located.cy()})==Hit{row,selectedIndex},
                "locating a compact song centers the correct row below the pinned controls");
        app.changeListSetting(3);
        app.changeListSetting(4);
        app.scrollTo(boundary-12);
        require(ui.frozenRow<0 && ui.row(header,app.scroll_).top==ui.list.top+12 &&
                ui.rowAt(ui.list.top+3,app.scroll_)==header-1,"scrolling back releases the header");
        app.scrollTo(60*ui.rowHeight);
        render(L"playing-album-scrolled.png");
        const auto unmarked=ui[locateTrack];
        book.items.push_back(song(L"额外文件.mp3",L"山海漫游"));
        book.setFormats({ImportFilter::type(L"额外文件.mp3")});
        require(book.size()==95 && book.hasFilteredFiles(),"filter one file without changing the visible album");
        render(L"playing-album-filtered.png");
        const auto number=ui[locateTrack];
        const auto mark=ui.countRight()+Layout::filterMarkSpace/2;
        require(Layout::countSize(book.size())>12 && number.right==unmarked.right &&
                mark+6<ui.groupButton(groupPlay,header,app.scroll_).left &&
                app.hit({mark,number.cy()})==Hit{group,header},"filter mark stays clear of play and the ordinal link");
        const auto first=ui.row(header,app.scroll_);
        const int index=app.rowIndex({book.id,11});
        require(app.rows_[header]==Row{book.id} && index==header+12 && std::count(app.rows_.begin(),app.rows_.end(),Row{book.id})==1 &&
                lib.groups.back().id==book.id && first.top==ui.list.top && ui[scrollbar].top==ui.list.top &&
                ui.row(index,app.scroll_).bottom<ui.list.top,"only the actual album row is frozen above its tracks");
        require(number.width()>0 && first.contains({number.cx(),number.cy()}) &&
                app.hit({number.cx(),number.cy()})==Hit{locateTrack} &&
                app.hit({number.right+6,number.cy()})==Hit{group,header} &&
                app.hit({first.left+65,first.cy()})==Hit{group,header},"only the numerator links to the song");
        for (auto c:{groupPlay,groupAdd,groupSort,groupMore}) {
            auto b=ui.groupButton(c,header,app.scroll_);
            require(app.hit({b.cx(),b.cy()})==Hit{c,header},"frozen header retains its album actions");
        }
        clickAt(number.cx(),number.cy());
        auto visible=[&] {
            auto r=ui.row(app.rowIndex({book.id,11}),app.scroll_);
            return r.top>=ui.scrollArea().top && r.bottom<=ui.list.bottom;
        };
        require(visible() && book.current==11 && app.playback_.seconds==52 && app.playing() && !app.opening_,
                "clicking the ordinal only scrolls the playing track into view");
        render(L"playing-album.png");
        require(ui[locateTrack].top==number.top && ui.row(header,app.scroll_).top==first.top,
                "playing album remains fixed while scrolling");
        app.reveal(header+1);
        require(app.scroll_==boundary && ui.row(header+1,app.scroll_).top==ui.scrollArea().top,
                "reveal never hides a song behind the header");
        app.scrollTo(boundary+ui.rowHeight*11+42);
        require(!app.playingMarkBounds().width(),"animation cannot paint through the frozen album row");
        app.reveal(0);
        require(app.scroll_==0 && ui.frozenRow<0 && ui.rowAt(ui.list.top+1,app.scroll_)==0,
                "earlier albums stay reachable from a deeply scrolled track");
        app.click({group,app.rowIndex({book.id})});
        app.openSearch();
        type(L"未匹配的专辑名");
        app.click({group,app.rowIndex({book.id})});
        require(!app.filter_.active() && book.expanded && app.rows_==lib.rows() &&
                ui.row(header,app.scroll_).top>=ui.list.top && ui.row(header+1,app.scroll_).bottom<=ui.list.bottom,
                "opening the unmatched header reveals its real position after leaving search");
        app.click({group,app.rowIndex({book.id})});
        app.openSearch();
        type(L"完全无匹配的关键词");
        require(app.rows_==std::vector<Row>{{book.id}} && !book.expanded,"keep only the playing header with no hits");
        render(L"playing-album-search.png",Layout::minWidth,Layout::minHeight);
        const auto narrow=ui[locateTrack];
        require(narrow.top>ui[searchBox].bottom && narrow.bottom<=ui.scrollArea().top &&
                app.hit({narrow.cx(),narrow.cy()})==Hit{locateTrack},"current track remains reachable in narrow search");
        clickAt(narrow.cx(),narrow.cy());
        require(!app.filter_.active() && book.expanded && visible() && book.current==11 &&
                app.playback_.seconds==52 && !app.opening_,"jump exits search and expands the album without a seek");
        for (auto& group:lib.groups) group.expanded=group.id==book.id;
        lib.groups[1].items.resize(125,song(L"示例.wav"));
        app.updateRows();
        app.scrollTo(0);
        auto alignedCounts=[&](const ComPtr<IWICBitmap>& image) {
            for (const auto& group:lib.groups) {
                const auto row=ui.row(app.rowIndex({group.id}),app.scroll_);
                const auto y=ui.stackedHeaders?row.top+ui.rowHeight/4:row.cy();
                // Check the rendered digits, including the fraction and rows
                // without a funnel, against the same column of pixels.
                WICRect crop{int(ui.countRight())-8,int(y)-10,8,20};
                std::array<DWORD,8*20> pixels{};
                check_hresult(image->CopyPixels(&crop,32,sizeof(pixels),reinterpret_cast<BYTE*>(pixels.data())));
                int edge=-1;
                for (int i=0;i<int(pixels.size());++i)
                    if (pixels[i]!=pixels.front()) edge=std::max(edge,i%8);
                require(edge>=5,"album totals end at the same right edge");
            }
        };
        alignedCounts(render(L"album-counts.png"));
        alignedCounts(render(L"album-counts-compact.png",Layout::minWidth,Layout::minHeight));
        app.clearGroup(book.id,false);
        lib.session.expanded.width=Layout::defaultWidth;
        render(L"clear-filtered-compact.png",Layout::minPlayerWidth,Layout::minHeight,Panel::confirm);
        lib.session.expanded.width=0;
        const auto& runs=app.g_.textRuns_;
        auto removal=std::find_if(runs.begin(),runs.end(),[&](const auto& run){return run.text==app.popup_.message;});
        require(removal!=runs.end(),"draw a removal warning even on a narrow panel");
        DWRITE_LINE_METRICS lines[2]{};
        UINT32 count{};
        check_hresult(removal->layout->GetLineMetrics(lines,2,&count));
        require(count==2 && !lines[0].isTrimmed && !lines[1].isTrimmed &&
                app.popup_.message.find(L"1 首隐藏")!=std::wstring::npos,
                "the removal warning fits both visible and hidden totals on a narrow panel");
        app.cancelPopup();
        // A narrow numerator followed by a long suffix exposes an estimated
        // digit width. Compare the hit box to the actual formatted layout.
        book.items.resize(9999,song(L"sample.wav"));
        book.select(0);
        book.expanded=false;
        app.updateRows();
        const auto savedFonts=lib.session.uiFonts;
        auto custom=savedFonts;
        custom.names[UiFonts::english]=L"Times New Roman";
        app.applyFonts(custom);
        render(L"album-counts-custom.png");
        auto fraction=std::find_if(runs.begin(),runs.end(),[](const auto& run){return run.text==L"1/9999";});
        require(fraction!=runs.end(),"draw a long track count in a custom font");
        DWRITE_HIT_TEST_METRICS digit{};
        float x{},y{};
        check_hresult(fraction->layout->HitTestTextPosition(0,FALSE,&x,&y,&digit));
        const auto target=ui[locateTrack];
        const float left=ui.countRight()-fraction->width+digit.left;
        require(std::abs(target.left-left)<.05f && std::abs(target.width()-digit.width)<.05f &&
                app.hit({left+digit.width/2,target.cy()})==Hit{locateTrack} &&
                app.hit({left+digit.width+2,target.cy()})==Hit{group,app.rowIndex({book.id})},
                "only the rendered ordinal is clickable after a font change");
        app.applyFonts(savedFonts);
        app.playback_=beforeBook;
        lib=std::move(saved);
        app.scroll_=0;
        app.rebuild();
    }

    void playlistDisplay() {
        using enum Control;
        auto& s=app.lib_.session.display;
        const auto saved=s;
        const auto state=app.statePath_;
        auto& album=*app.lib_.active();
        const auto savedItems=album.items;
        auto& track=album.items[0];
        const int index=app.rowIndex({album.id,0});
        const auto& ui=app.ui_;
        app.hover_={row,index};
        app.showTip_=true;
        app.cursor_={535,190};
        track.path=L"A.flac";
        s.tip=FilenameTip::always;
        render(L"list-tip-always.png");
        require(app.showNameTip_,"always show even a short filename");
        s.tip=FilenameTip::truncated;
        render(L"list-tip-fits.png");
        require(!app.showNameTip_,"do not show an untrimmed filename in conditional mode");
        track.path=std::wstring(15,L'夜')+L" - Long mix with an extended title.flac";
        render(L"list-tip-trimmed.png",660,584);
        require(app.showNameTip_,"the actual trimmed name displays a full tooltip");
        s.tip=FilenameTip::never;
        render(L"list-tip-disabled.png",660,584);
        require(!app.showNameTip_,"never suppresses even a trimmed name");
        app.hover_={};
        app.showTip_=false;
        // Default previews can still be loading for the previous fixture.
        for (int i=0;i<200 && app.pendingPreviews_;++i) {Sleep(10);app.imports_.deliver();}
        app.previews_.clear();
        s={FilenameTip::truncated,true,true,true,true,17,9};
        const auto folder=std::filesystem::temp_directory_path()/(L"MyMusic-list-"+std::to_wstring(GetCurrentProcessId()));
        app.statePath_=folder/L"preview.playlist";
        std::set<std::string> keys;
        for (int i=0;i<album.size();++i) {
            auto key=coverFixture(app.statePath_,40+60*(i%3));
            keys.insert(key);
            album.items[i].setCoverKey(std::move(key));
        }
        render(L"list-settings.png",1024,680,Panel::listSettings,Session::defaultTheme);
        require(app.pendingPreviews_==3 && app.previews_.size()==3,"visible tracks share cached cover references");
        for (int i=0;i<200 && app.pendingPreviews_;++i) {Sleep(10);app.imports_.deliver();}
        render(L"list-covers.png",1024,680,Panel::none,Session::defaultTheme);
        require(!app.pendingPreviews_ && std::all_of(app.previews_.begin(),app.previews_.end(),
            [](const auto& entry){return entry->image && entry->image->bitmap!=nullptr;}),
            "list covers decode independently of the player cover");
        s.size=PlaylistDisplay::minSize;
        s.spacing=0;
        s.height=PlaylistDisplay::minHeight;
        render(L"list-compact.png",1024,680,Panel::none,Session::defaultTheme);
        require(ui.rowHeight==PlaylistDisplay::minHeight,"compact text supports the minimum row height");
        s.size=PlaylistDisplay::maxSize;
        s.spacing=PlaylistDisplay::maxSpacing;
        render(L"list-fit.png",1024,680,Panel::listSettings,Session::defaultTheme);
        require(ui.rowHeight==s.minimumHeight() && ui.rowHeight>s.height,"large text and spacing fit in a manual row");
        s.height=PlaylistDisplay::maxHeight;
        render(L"list-large.png",Layout::minWidth,Layout::minHeight,Panel::none,Session::defaultTheme);
        require(ui.rowHeight==s.rowHeight() && app.hit({ui.list.cx(),ui.row(index,app.scroll_).cy()})==Hit{row,index},
                "large row spacing keeps row hit testing aligned");
        s.fileInfo=s.artist=s.album=false;
        render(L"list-name-only.png",1024,680,Panel::none,Session::defaultTheme);
        s.size=14;
        s.spacing=0;
        s.height=0;
        album.items.back().unavailable=true;
        render(L"list-single-compact.png",1024,680,Panel::none,Session::defaultTheme);
        require(ui.rowHeight==24 && ui.albumHeight==40 && ui.rowTop(1)==40 && ui.rowTop(2)==64,
                "compact songs have no unused second line and album controls retain enough height");
        for (int i=0;i<int(app.rows_.size());++i) {
            const auto r=ui.row(i,0);
            require(ui.rowAt(r.top,0)==i && ui.rowAt(r.bottom+1,0)==i && ui.rowAt(r.bottom+2,0)==i+1,
                    "album and song hit testing agrees with both edges of every compact row");
        }
        checkPlayingMark(render(L"list-single-narrow.png",Layout::minWidth,Layout::minHeight,Panel::none,Session::defaultTheme));
        const auto playRect=ui.groupButton(groupPlay,0,app.scroll_);
        require(ui.stackedHeaders && app.hit({playRect.cx(),playRect.cy()})==Hit{groupPlay,0} &&
                app.hit({ui.list.cx(),ui.row(1,app.scroll_).cy()})==Hit{row,1},
                "stacked album controls and compact songs remain separate in the narrowest window");
        app.changeListSetting(6);
        require(app.previews_.empty(),"hiding covers releases the preview cache");
        album.items=savedItems;
        s=saved;
        covers::discard(app.statePath_,keys);
        std::filesystem::remove(folder/L"cache"/L"covers");
        std::filesystem::remove(folder/L"cache");
        std::filesystem::remove(folder);
        app.statePath_=state;
        render(L"list-restored.png");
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
        checkPlayerControls();
        const auto gains=lib.gains;
        lib.gains=gains.resample(12);
        lib.gains[0]=-12;
        lib.gains[1]=12;
        render(L"compact-eq.png",Layout::minPlayerWidth,Layout::minHeight,Panel::eq,Session::defaultTheme);
        require(ui.panel.top>=0 && ui.panel.bottom<=ui.height && ui.eqRenameBtn.left>=ui.panel.left &&
                ui.eqChoices.back().bottom<ui.eqSaveBtn.top,"short equalizer actions");
        for (int i=0;i<12;++i) {
            auto b=ui.sliders[i];
            require(b.height()>48 && app.hit({b.cx(),b.cy()})==Hit{band,i},"all narrow EQ sliders reachable");
        }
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
        render(L"compact-theme.png",Layout::minPlayerWidth,Layout::minHeight,Panel::colors);
        for (int i=0;i<static_cast<int>(ui.colors.size());++i) {
            auto b=ui.colors[i];
            require(b.bottom<ui.panel.bottom && app.hit({b.cx(),b.cy()})==Hit{color,i},"narrow theme cards");
        }
        render(L"compact-speed.png",Layout::minPlayerWidth,Layout::minHeight,Panel::rate);
        require(ui.checkBox.top>ui.speeds.back().bottom && ui.checkBox.bottom<ui.panel.bottom &&
                app.hit({ui.checkBox.left+9,ui.checkBox.cy()})==Hit{keepPitch},"narrow speed checkbox");
        const auto pitch=ui.checkBox;
        require(app.hit({pitch.left+74,pitch.cy()})==Hit{keepPitch},"last character of the pitch label is clickable");
        for (Point p: {Point{pitch.left+21,pitch.cy()},Point{pitch.left+81,pitch.cy()},
                       Point{pitch.left+9,pitch.cy()-12},Point{pitch.left+45,pitch.cy()+12}})
            require(app.hit(p)==Hit{panelBody},"only the pitch box and label accept clicks");
        render(L"compact-solo.png",Layout::minPlayerWidth,Layout::minHeight,Panel::none,Session::defaultTheme);
        checkPlayerControls();
        app.openPanel(Panel::none);
        app.click({playlist});
        require(!app.playlistHidden() && app.playing() && lib.current()==now && app.playback_.seconds==seconds,
                "show the playlist without changing playback");
    }

    void checkPlayerControls() {
        using enum Control;
        const auto& ui=app.ui_;
        for (auto c:{play,next,previous,mode,speed,sound,seek,visualizer,spectrumToggle,lyricToggle,theme,
                     appearance,equalizer,about,playlist,pin,mini,minimize,maximize,close}) {
            const auto b=ui[c];
            require(b.width()>0 && b.left>=0 && b.right<=ui.width && b.top>=0 && b.bottom<=ui.height &&
                    app.hit({b.cx(),b.cy()})==Hit{c},"window keeps every player control clickable");
        }
    }

    static void spectrumSpacing() {
        using enum Control;
        Session s;
        auto arrange=[&](float h,int graph) {
            s.spectrumHeight=graph;
            Layout ui;
            ui.arrange(856,h,1,false,Panel::spectrum,s,Bands::initial,0,3);
            return ui;
        };
        const auto range=spectrum::mainHeight;
        const auto low=arrange(830,range.low),high=arrange(830,range.high);
        require(low.art.top==high.art.top && low.art.width()==high.art.width() &&
                high.spectrumHeightBar.cy()==low.spectrumHeightBar.cy() &&
                high[visualizer].width()==low[visualizer].width() &&
                high[visualizer].height()>low[visualizer].height() &&
                high[lyric].top<low[lyric].top && high.title.top>low.title.top &&
                high[play].cy()==low[play].cy() && high[play].width()==low[play].width(),
                "a taller spectrum takes space from internal gaps and keeps both ends anchored");
        const auto shortLow=arrange(640,range.low),shortHigh=arrange(640,range.high);
        require(shortHigh.art.top==shortLow.art.top && shortHigh.art.width()<shortLow.art.width() &&
                shortHigh.title.height()<shortLow.title.height() && shortHigh[play].width()<shortLow[play].width(),
                "a crowded player compresses artwork and controls for a taller spectrum");
    }

    static void playerSpacing() {
        using enum Control;
        Session s;
        const auto arrange=[&](float w,float h,int rows,float bottom=0.f) {
            s.coverSplit=bottom/h;
            Layout ui;
            ui.arrange(w,h,1,false,Panel::none,s,Bands::initial,0,rows);
            return ui;
        };
        auto closeTo=[](float a,float b){return std::abs(a-b)<.01f;};
        const auto normal=arrange(856,640,3),tall=arrange(856,820,3),higher=arrange(856,1080,3);
        const auto shortPane=arrange(856,440,3);
        require(shortPane.art.height()<normal.art.height() && shortPane.title.height()<normal.title.height() &&
                shortPane[play].height()<normal[play].height() && shortPane[seek].height()<normal[seek].height() &&
                shortPane[seek].top-shortPane[details].bottom<normal[seek].top-normal[details].bottom &&
                shortPane[play].bottom>420 && shortPane[play].bottom<440,
                "short windows shrink the artwork, playback controls and their spacing together");
        require(tall.art.width()>normal.art.width() && higher.art.width()>=tall.art.width()-.01f &&
                tall.title.height()>normal.title.height() && higher.title.height()>tall.title.height(),
                "vertical resizing grows artwork up to its width limit and continues to enlarge text");
        for (auto c:{lyric,visualizer,details,seek,lyricToggle,play,sound})
            require(higher[c].height()>tall[c].height() && tall[c].height()>normal[c].height(),
                    "increasing only the window height enlarges player elements");
        require(higher[lyric].top-higher.art.bottom>tall[lyric].top-tall.art.bottom &&
                higher[visualizer].top-higher[lyric].bottom>tall[visualizer].top-tall[lyric].bottom &&
                higher.title.top-higher[visualizer].bottom>tall.title.top-tall[visualizer].bottom &&
                higher[seek].top-higher[details].bottom>tall[seek].top-tall[details].bottom &&
                higher[play].top-higher[lyricToggle].bottom>tall[play].top-tall[lyricToggle].bottom,
                "spare height expands the gaps between visible groups");
        const auto down=arrange(856,820,3,tall.art.bottom+24);
        const auto up=arrange(856,820,3,tall.art.bottom-24);
        require(closeTo(up.art.top,tall.art.top) && closeTo(down.art.top,tall.art.top) &&
                closeTo(up.art.width(),tall.art.width()-24) && closeTo(down.art.width(),tall.art.width()+24) &&
                up[play].height()>tall[play].height() && down[play].height()<tall[play].height() &&
                closeTo(up[play].bottom,820-10*up.playerScale) && closeTo(down[play].bottom,820-10*down.playerScale),
                "dragging the divider resizes both regions immediately and keeps the bottom margin");

        s.split=.5f;
        constexpr auto range=spectrum::mainHeight;
        for (bool solo:{false,true}) for (int graph:{0,range.low,range.initial,range.high}) for (int rows:{0,1,3}) {
            s.expanded.width=solo?856:0;
            s.showSpectrum=graph!=0;
            s.spectrumHeight=graph?graph:range.initial;
            for (float pane:{224.f,300.f,385.f,500.f,864.f}) {
                const float width=solo?pane:pane*2;
                const float toolbar=solo?(pane<292?70.f:87.f):(pane<292?44.f:54.f);
                float previousScale=0;
                for (int h=640;h<=1440;++h) {
                    const auto ui=arrange(width,float(h),rows);
                    const float above=ui.art.top-toolbar*ui.coverScale;
                    const float below=h-ui[play].cy()-39*ui.playerScale;
                    const float limit=std::min(Layout::maxPlayerScale,pane/Layout::minPlayerWidth);
                    require(above>-.01f && (above<.01f || (closeTo(above,below) && closeTo(ui.playerScale,limit))) &&
                            below<above+.01f && ui[play].bottom<h && ui[lyricToggle].bottom<ui[play].top &&
                            ui[details].bottom<ui[seek].top,
                            "only a player at its size limits may leave equal margins at both ends");
                    const float nextTop=rows?ui[lyric].top:graph?ui[visualizer].top:ui.title.top;
                    const float largestGap=std::max({nextTop-ui.art.bottom,ui[seek].top-ui[details].bottom,
                        ui[lyricToggle].top-ui[seek].bottom,
                        ui[play].top-ui[lyricToggle].bottom,ui.artist.top-ui.title.bottom,ui[details].top-ui.artist.bottom,
                        graph && rows?ui[visualizer].top-ui[lyric].bottom:0.f,
                        graph?ui.title.top-ui[visualizer].bottom:rows?ui.title.top-ui[lyric].bottom:0.f});
                    require(largestGap<=Layout::maxPlayerGap+.01f && ui.art.width()<=Layout::maxCoverSize+.01f &&
                            ui.coverScale<=Layout::maxPlayerScale+.001f && ui.playerScale<=limit+.001f,
                            "every visible gap and both player regions have finite limits");
                    require(ui.playerScale+.0001f>=previousScale && ui[sound].right<ui.split &&
                            ui.art.bottom<ui.title.top && ui.art.left>0,
                            "growing a window never reduces player scale or clips the cover and buttons");
                    previousScale=ui.playerScale;
                }
            }
        }
    }

    static void lyricLayout() {
        using enum Control;
        const auto heights=spectrum::mainHeight;
        for (bool solo:{false,true}) for (float h:{510.f,520.f,640.f,750.f,1080.f}) {
            Session s;
            if (solo) s.expanded.width=856;
            auto arrange=[&](int font,int rows=3) {
                s.lyricSize=font;
                Layout ui;
                ui.arrange(solo?300.f:856.f,h,1,false,Panel::none,s,Bands::initial,0,rows);
                return ui;
            };
            for (int rows:{0,1}) {
                const auto minFont=arrange(Session::minLyricSize,rows);
                const auto maxFont=arrange(Session::maxLyricSize,rows);
                require(minFont.art.bottom==maxFont.art.bottom && minFont[seek].cy()==maxFont[seek].cy(),
                        "hidden and placeholder lyrics do not resize the player");
            }
            for (int graph:{0,heights.low,heights.initial,heights.high}) {
                s.showSpectrum=graph!=0;
                s.spectrumHeight=graph;
                auto prev=arrange(Session::minLyricSize);
                for (int font=Session::minLyricSize+1;font<=Session::maxLyricSize;++font) {
                    const auto ui=arrange(font);
                    require(ui[lyric].height()>prev[lyric].height() && ui[lyric].top<=prev[lyric].top+.01f &&
                            ui[lyric].bottom>prev[lyric].bottom && ui.title.top>prev.title.top &&
                            ui[seek].cy()>prev[seek].cy() && ui.art.top<=prev.art.top+.01f,
                            "each font step takes space from gaps or the neighboring groups");
                    if (h==1080)
                        require(std::abs(ui.art.width()-prev.art.width())<.01f &&
                                std::abs(ui.title.height()/ui.playerScale-32)<.01f &&
                                ui[play].width()>=56*ui.playerScale,
                                "in a tall player larger lyrics preserve the cover and full-size controls");
                    require(ui.art.top>ui[appearance].bottom && ui.art.bottom<ui[lyric].top &&
                            ui[lyric].bottom<ui.title.top && ui.artist.bottom<ui[details].top &&
                            ui[details].bottom<ui[seek].top && ui[details].bottom<ui[speed].top &&
                            ui[lyricToggle].bottom<ui[play].top && ui[play].bottom<h,
                            "artwork, track information and controls remain clear of each other");
                    if (graph) require(ui[lyric].bottom<=ui[visualizer].top && ui[visualizer].bottom<ui.title.top &&
                                       std::abs(ui.spectrumPlot(s.spectrumBands,false).height()-graph*ui.playerScale)<.01f,
                                       "the selected graph height is preserved");
                    prev=ui;
                }
            }
        }
    }

    void coverResize() {
        using enum Control;
        auto& s=app.lib_.session;
        const auto saved=s;
        s.split=Session::defaultSplit;
        app.layout();
        const auto& ui=app.ui_;
        const auto initial=ui;
        const auto seconds=app.playback_.seconds;
        auto mouse=[&](UINT msg,float y) {
            const auto point=MAKELPARAM(std::lround(ui.split*.5f*app.scale_),std::lround(y*app.scale_));
            app.handle(msg,msg==WM_LBUTTONUP?0:MK_LBUTTON,point);
        };
        const float y=ui.art.bottom+4*ui.coverScale;
        mouse(WM_MOUSEMOVE,y);
        require(app.hover_.control==coverGrip,"hover reveals the divider under the artwork");
        mouse(WM_LBUTTONDOWN,y);
        require(app.pressed_.control==coverGrip && !s.coverSplit,"pressing the handle keeps automatic layout");
        mouse(WM_MOUSEMOVE,y-68);
        require(ui.art.height()<initial.art.height() && std::abs(ui.art.bottom-initial.art.bottom+68)<1 &&
                ui[play].height()>initial[play].height() && ui[lyric].height()>initial[lyric].height() &&
                ui[visualizer].height()>initial[visualizer].height() && ui.title.height()>initial.title.height() &&
                ui[theme].height()==initial[theme].height() && ui.split==initial.split,
                "dragging up enlarges the lower group without moving the header or the playlist");
        mouse(WM_LBUTTONUP,y-68);
        require(!GetCapture() && s.coverSplit>0 && app.hover_.control==coverGrip,"release divider at the new height");
        auto smaller=render(L"cover-resize.png",856,640,Panel::none,Session::defaultTheme);
        checkPlayerControls();
        require(std::abs(ui.art.bottom-ui.height*s.coverSplit)<.01f,"custom split follows a resize");
        checkClockRepaint(smaller);
        app.layout();
        mouse(WM_LBUTTONDOWN,ui.art.bottom+4);
        mouse(WM_MOUSEMOVE,ui.height+100);
        mouse(WM_LBUTTONUP,ui.height+100);
        require(std::abs(ui.art.bottom-ui.maxCoverBottom)<.01f && ui[play].height()<initial[play].height(),
                "dragging below the window respects the minimum playback area");
        app.mouseMove({-1,-1});
        checkClockRepaint(render(L"cover-enlarged.png",856,640));
        app.layout();
        mouse(WM_LBUTTONDBLCLK,ui.art.bottom+4);
        require(!s.coverSplit && ui.art.height()==initial.art.height() && ui.playerScale==initial.playerScale &&
                app.playback_.seconds==seconds,"double click restores automatic layout without affecting playback");
        app.mouseMove({-1,-1});

        for (bool solo:{false,true}) for (float w:{224.f,300.f,385.f,864.f})
        for (float h:{400.f,490.f,510.f,640.f,1080.f,2160.f}) for (int rows:{0,1,3})
        for (int graph:{0,80}) for (int spacing:{0,20}) for (float ratio:{.01f,.5f,.99f}) {
            Session options;
            options.split=.5f;
            options.expanded.width=solo?856:0;
            options.coverSplit=ratio;
            options.lyricSize=30;
            options.lyricSpacing=spacing;
            options.showSpectrum=graph!=0;
            options.spectrumHeight=graph;
            Layout frame;
            frame.arrange(solo?w:w*2,h,1,false,Panel::none,options,Bands::initial,0,rows);
            require(frame.art.width()<=Layout::maxCoverSize+.01f && frame.playerScale<=Layout::maxPlayerScale+.001f &&
                    std::abs(frame.art.bottom-std::clamp(ratio*h,frame.minCoverBottom,frame.maxCoverBottom))<.01f,
                    "manual resizing observes the same size limits and keeps the grip at its target");
            require(frame.art.top>frame[appearance].bottom && frame.art.left>0 &&
                    frame.art.bottom<frame.title.top && frame[details].bottom<frame[seek].top &&
                    frame[lyricToggle].bottom<frame[play].top && frame[play].bottom<h &&
                    frame[coverGrip].right<frame.split && frame[sound].right<frame.split,
                    "both cover limits leave room for the toolbar, title, slider and playback controls");
            if (rows) require(frame[coverGrip].bottom<frame[lyric].top && frame[lyric].bottom<frame.title.top,
                              "the drag strip and lyric controls do not overlap");
            if (graph) require(frame[lyric].bottom<=frame[visualizer].top && frame[visualizer].bottom<frame.title.top &&
                               frame[visualizer].left>=0 && frame[visualizer].right<frame.split,
                               "changing cover height preserves separate spectrum and lyric hit areas");
        }
        s.lyricSize=Session::maxLyricSize;
        s.lyricSpacing=Session::maxLyricSpacing;
        s.coverSplit=.25f;
        auto large=render(L"lyrics-spaced.png",1152,800,Panel::none,4);
        checkPlayerControls();
        checkLyricFill(large);
        checkClockRepaint(large);
        s=saved;
    }

    void responsivePlayer() {
        using enum Control;
        auto& s=app.lib_.session;
        const auto saved=s;
        s.split=Session::defaultSplit;
        s.expanded={};
        Layout normal;
        normal.arrange(Layout::defaultWidth,Layout::defaultHeight,1,false,Panel::none,s,Bands::initial,0,3);
        const auto& ui=app.ui_;
        auto full=render(L"player-hd.png",1920,1080,Panel::none,Session::defaultTheme);
        checkPlayerControls();
        const auto scale=ui.playerScale;
        require(normal.playerScale==1 && scale>1.5f && ui.art.height()<ui.height*.45f &&
                ui.title.height()>normal.title.height()*1.5f && ui.artist.height()>normal.artist.height()*1.5f,
                "large windows share the extra space between artwork and track information");
        for (auto id:{about,theme,appearance,lyric,lyricMenu,visualizer,details,seek,speed,
                      spectrumToggle,lyricToggle,equalizer,mode,previous,play,next,sound}) {
            const auto r=ui[id];
            require(r.height()>normal[id].height()*1.5f && r.right<ui.split &&
                    app.hit({r.right-1,r.cy()})==Hit{id},"scaled player hit regions extend to the visible edge");
        }
        require(ui[close].width()==normal[close].width() && ui.list.top==normal.list.top &&
                ui.row(0,0).height()==normal.row(0,0).height(),"list and window buttons keep their own dimensions");
        require(std::abs(ui.spectrumPlot(s.spectrumBands,false).height()-s.spectrumHeight*scale)<.01f &&
                std::abs(app.seekTarget(ui[seek].cx())-app.duration()/2)<.01,
                "scaled spectrum preserves its setting and the slider maps to the same time");
        checkLyricFill(full);
        checkClockRepaint(full);
        const auto toggle=ui[lyricToggle];
        s.showLyrics=false;
        render(L"player-hd-no-lyrics.png",1920,1080,Panel::none,Session::defaultTheme);
        require(ui.art.height()<=ui.height*.45f+.01f && !ui[lyric].width() &&
                app.hit({toggle.cx(),toggle.cy()})==Hit{lyricToggle},
                "hiding lyrics limits the cover without moving the switch out from under the pointer");
        s.showSpectrum=false;
        Layout wide;
        wide.arrange(3840,2160,1,false,Panel::none,s);
        require(std::abs(wide.art.height()-Layout::maxCoverSize)<.01f && !wide[visualizer].width() &&
                wide.playerScale==Layout::maxPlayerScale && wide[play].width()<=58*Layout::maxPlayerScale+.01f &&
                wide.title.width()<=540*Layout::maxPlayerScale+.01f && wide[play].bottom<wide.height,
                "a 4K window caps the cover, text and buttons with lyrics and spectrum hidden");
        s.showSpectrum=s.showLyrics=true;
        auto shortPane=render(L"player-short.png",856,440,Panel::none,Session::defaultTheme);
        checkPlayerControls();
        checkClockRepaint(shortPane);
        auto tall=render(L"player-tall.png",856,820,Panel::none,Session::defaultTheme);
        checkPlayerControls();
        checkClockRepaint(tall);
        s.split=.3f;
        auto narrow=render(L"player-resized.png",1536,864);
        checkPlayerControls();
        require(ui.playerScale>1 && ui.playerScale<864.f/Layout::defaultHeight &&
                ui[lyric].bottom<=ui[visualizer].top && ui[play].bottom<ui.height,
                "narrower player fits the new divider position");
        checkClockRepaint(narrow);
        s.expanded.width=Layout::defaultWidth;
        auto capped=render(L"player-tall-capped.png",385,1440,Panel::none,Session::defaultTheme);
        checkPlayerControls();
        checkClockRepaint(capped);
        s.lyricSize=Session::maxLyricSize;
        s.spectrumHeight=spectrum::mainHeight.high;
        render(L"player-solo-large.png",900,960);
        checkPlayerControls();
        require(ui[playlist].height()>normal[playlist].height() && ui[playlist].bottom<ui.art.top &&
                ui[about].right<ui[minimize].left && ui[lyricToggle].bottom<ui[play].top,
                "enlarged solo player keeps its toolbar and playback controls clear");
        s=saved;
    }

    static void checkMistDiffusion() {
        MistField base;
        base.seed=5029;
        base.advance(.03125f);
        const auto first=base;
        base.advance(.03125f);
        require(base.blend==.5f && !base.frame && base.next==first.next && base.current==first.current,
                "interpolated frames do not rerun transport");
        base.advance(.0625f);
        require(base.frame==1 && base.blend==0 && base.current==first.next,
                "a keyframe becomes the start of the next interval without a jump");
        // Transport across both former band boundaries and the central row.
        std::fill(base.next.begin(),base.next.end(),0.f);
        auto pulse=base;
        constexpr int w=MistField::width,h=MistField::height;
        for (int y:{h/3,h/2,2*h/3}) pulse.next[y*w+w/2]=1;
        // Follow isolated cells in free air, at the obstacle and on either
        // flank. Subtract the source-only run to measure actual transport.
        constexpr int freeAir=h/4*w+w/2,centre=h/2*w+w/2;
        constexpr int upper=(h/2-14)*w+w/3,lower=(h/2+14)*w+w/3;
        constexpr int downstream=upper+w/3;
        for (int k:{freeAir,upper,lower,downstream}) pulse.next[k]=1;
        base.advance(MistField::step);
        pulse.advance(MistField::step);
        for (int y=1;y<h-1;++y) for (int x=1;x<w-1;++x)
            require(base.next[y*w+x]==0,"empty interior receives no replacement cloud shapes");
        auto moved=[&](int k){return pulse.next[k]-base.next[k];};
        require(moved(freeAir+1)>moved(freeAir-1) && moved(freeAir+1)>moved(centre+1),
                "crosswind carries clouds east and slows near lyrics");
        require(moved(upper-w)>moved(upper+w) && moved(lower+w)>moved(lower-w) &&
                moved(downstream+w)>moved(downstream-w),"air divides and rejoins around the lyrics");
        for (int y:{h/3,h/2,2*h/3}) {
            const int k=y*w+w/2;
            require(pulse.next[k-w]>base.next[k-w] && pulse.next[k+w]>base.next[k+w],
                    "the field crosses the former boundaries and the active lyric");
        }
        auto slow=pulse;
        pulse.advance(0);
        require(pulse.current==slow.current && pulse.revision==slow.revision,"zero speed preserves the displayed field");
        pulse.advance(1.5f);
        for (int i=0;i<96;++i) slow.advance(1.f/64);
        require(pulse.current==slow.current && pulse.next==slow.next && pulse.blend==slow.blend,
                "the same time gives the same motion regardless of presentation rate");
        pulse.advance(MistField::step,Session::maxMistSpeed*.1f);
        for (int i=0;i<5;++i) slow.advance(MistField::step);
        require(pulse.current==slow.current && pulse.next==slow.next && pulse.blend==slow.blend,
                "maximum diffusion speed advances the cloud field at 5x");
        MistField other;
        other.seed=944271;
        other.advance(.03125f);
        require(first.next!=other.next,"different random seeds vary the wind");
        for (int i=0;i<480;++i) {
            // Simulate a line change every three seconds for the last 12 s.
            if (i>=384 && i%24==0) other.lyricWind.push(.47f,.55f,.035f,.067f);
            other.advance(MistField::step);
        }
        const auto [lo,hi]=std::minmax_element(other.current.begin(),other.current.end());
        require(*lo>=0 && *hi<=1 && *hi-*lo>.35f,"clouds stay bounded and varied during continuous playback");
        constexpr int pad=MistField::margin,visible=MistField::viewWidth*MistField::viewHeight;
        int open=0;
        for (int y=pad;y<h-pad;++y) for (int x=pad;x<w-pad;++x)
            open+=other.current[y*w+x]<.12f;
        require(open>visible*.25f && open<visible*.90f,"cloud banks keep both open sky and visible volume");
    }

    void checkMistMotion(ComPtr<IWICBitmap> frame) {
        auto& motion=app.mist_;
        auto& g=app.g_;
        const auto saved=motion;
        const auto texture=g.mist_;
        motion.field.seed=5029;
        const auto& ui=app.ui_;
        UINT w,h;
        check_hresult(frame->GetSize(&w,&h));
        auto pixels=[&] {
            std::vector<DWORD> data(w*h);
            check_hresult(frame->CopyPixels(nullptr,4*w,4*w*h,reinterpret_cast<BYTE*>(data.data())));
            return data;
        };
        const auto before=pixels();
        auto drift=[&] {
            g.target_->BeginDraw();
            app.compose(false,true);
            check_hresult(g.target_->EndDraw());
        };
        motion.field.advance(1.f/64);
        drift();
        const auto intermediate=pixels();
        motion.field.advance(1.f/64);
        drift();
        require(intermediate!=before && intermediate!=pixels() && motion.field.frame==0,
                "adjacent interpolation frames visibly differ between solver steps");
        for (int i=0;i<40;++i) motion.field.advance(MistField::step);
        drift();
        require(texture.Get()==g.mist_.Get(),"interpolation reuses the tinted bitmap");
        const auto after=pixels();
        std::array<int,3> changed{};
        for (UINT y=0;y<h;++y) for (UINT x=0;x<w;++x) {
            if (before[y*w+x]==after[y*w+x]) continue;
            require(x>=std::floor(ui.split),"mist leaves the player untouched");
            ++changed[3*y/h];
        }
        for (int count:changed) require(count>100,"the top, centre and bottom of the pane all flow");
        g.target_->BeginDraw();
        app.compose();
        check_hresult(g.target_->EndDraw());
        const auto full=pixels();
        for (UINT y=0;y<h;++y) for (UINT x=UINT(std::ceil(ui.split));x<w;++x)
            require(full[y*w+x]==after[y*w+x],"mist redraw must match full composition");
        motion=saved;
    }

    static void checkOpenMistEdges() {
        constexpr int w=MistField::width,h=MistField::height,pad=MistField::margin;
        // Mark a small patch just inside each edge. A wide rising pulse
        // fans out near its top and draws air down along its flanks.
        auto cross=[](int x,int y,float line,int dx,int dy) {
            MistField cloud;
            cloud.current.assign(w*h,0.f);
            for (int j=y-1;j<=y+1;++j) std::fill_n(cloud.current.begin()+j*w+x-1,3,1.f);
            cloud.next=cloud.current;
            cloud.lyricWind.push(line,.9f,.035f,.067f);
            for (int n=0;n<6;++n) cloud.advance(1.f/60);
            float beyond=0,opposite=0;
            for (int j=0;j<h;++j) for (int i=0;i<w;++i) {
                const int side=dx?(dx<0?i:w-1-i):(dy<0?j:h-1-j);
                if (side<pad) beyond+=cloud.current[j*w+i];
                if (side>=(dx?w:h)-pad) opposite+=cloud.current[j*w+i];
            }
            require(beyond>4.5f && opposite==0 && cloud.current==cloud.next,
                    "clouds can cross every edge without wrapping or sticking");
        };
        cross(w/2,pad+1,.06f,0,-1);
        cross(pad+1,h/2-22,.5f,-1,0);
        cross(w-pad-2,h/2-22,.5f,1,0);
        cross(w-pad-8,h-pad-2,.96f,0,1);

        // A pulse from the usual reading position should reach the top
        // without a second push. Isolate it from the prevailing crosswind.
        MistField lifted;
        lifted.current.assign(w*h,0.f);
        for (int y=pad+2;y<pad+6;++y)
            std::fill_n(lifted.current.begin()+y*w+w/2-4,9,1.f);
        lifted.next=lifted.current;
        lifted.lyricWind.push(.47f,.33f,.035f,.067f);
        lifted.lyricWind.advance(2.f,lifted);
        const auto top=lifted.current.begin()+pad*w;
        const auto n=std::count_if(lifted.current.begin(),top,[](float c){return c>.25f;});
        require(n>=9,"a normal line change carries cloud beyond the top of the pane");
    }

    static void checkMistInterpolation() {
        constexpr int w=MistField::width,h=MistField::height,cols=MistField::LyricWind::cols;
        // A quadratic and a bilinear surface have known values even between
        // cells. This exercises both animation endpoints across a flow reversal.
        auto layers=[](float x,float dy) {
            const float u=x/w,v=.5f+.25f*dy;
            return std::array{.5f*(u*u+v*v),(1-u)*(1-v)};
        };
        MistField field;
        field.current.resize(w*h);
        field.next.resize(w*h);
        for (int j=-1;j<=1;++j) for (int x=0;x<w;++x) {
            const auto values=layers(float(x),float(j));
            const int k=(h/2+j)*w+x;
            field.current[k]=values[0];
            field.next[k]=values[1];
        }
        // A uniform 16 cells/s lift plus a slightly faster row below it
        // produces a quarter-cell rise and horizontal flow away from centre.
        auto& wind=field.lyricWind;
        wind.velocity.assign(cols*wind.rows,16.f);
        wind.scratch.resize(wind.velocity.size());
        std::fill_n(wind.velocity.begin()+(wind.rows/2+1)*cols,cols,18.f);
        wind.transport(1.f/64,field);
        for (int x=2;x<w-3;++x) {
            const auto expected=layers(x-.7f*(x-w*.5f)/128,.25f);
            const int k=h/2*w+x;
            require(std::abs(field.current[k]-expected[0])<5e-7f &&
                    std::abs(field.next[k]-expected[1])<5e-7f,
                    "backtracing agrees on scalar edges, adjacent cells and both sides of the gust");
        }
    }

    static void checkLyricWind() {
        constexpr int w=MistField::width,h=MistField::height,k=(h/2)*w+w/2;
        constexpr int cols=MistField::LyricWind::cols;
        MistField wind;
        wind.seed=5029;
        wind.current.assign(w*h,0);
        wind.current[k]=1;
        wind.next=wind.current;
        const auto still=wind;
        // Follow the crest of a small cloud through a typical one-line slide.
        auto driftAt=[&](int fps,int direction) {
            auto bank=still;
            for (int y=-4;y<=4;++y) std::fill_n(bank.current.begin()+k+y*w-8,17,1.f);
            bank.next=bank.current;
            constexpr auto seconds=std::chrono::duration<float>(App::LyricPage::Slide::duration).count();
            float previous=0;
            for (int n=1;n<=fps;++n) {
                const float u=std::min(1.f,n/(seconds*fps));
                const float progress=u*u*(3-2*u);
                bank.lyricWind.push(.5f,.33f,.035f,direction*.067f*(progress-previous));
                bank.advance(1.f/fps);
                previous=progress;
            }
            int crest=0;
            for (int i=1;i<h/2;++i)
                if (bank.current[k-direction*i*w]>bank.current[k-direction*crest*w]) crest=i;
            require(crest>h/12 && bank.current[k-direction*crest*w]>.6f && bank.current[k]<.35f,
                    "the cloud follows the lyric direction beyond one line and stays distinct");
            return std::pair{crest,std::move(bank)};
        };
        auto [crest,plume]=driftAt(60,1);
        auto [drop,falling]=driftAt(60,-1);
        require(std::abs(driftAt(30,1).first-crest)<=2 && std::abs(driftAt(30,-1).first-drop)<=2 &&
                std::abs(crest-drop)<=2,"both gust directions have similar travel at both mist timer rates");
        for (int i=0;i<16;++i) falling.advance(MistField::step);
        require(falling.lyricWind.velocity.empty(),"the downward gust fades out below the lyrics");
        // Keep the off-screen inlets outside the measured region.
        auto profile=[&] {
            struct Profile { double mass{},x{},y{},spread{},peak{}; } p;
            constexpr int pad=MistField::margin;
            for (int y=pad;y<h-pad;++y) for (int x=w/3;x<w-pad;++x) {
                const double c=plume.current[y*w+x];
                p.mass+=c;
                p.x+=x*c;
                p.y+=y*c;
                p.spread+=(x*x+y*y)*c;
                p.peak=std::max(p.peak,c);
            }
            require(p.mass>0,"the lifted cloud still exists");
            p.x/=p.mass;
            p.y/=p.mass;
            p.spread=p.spread/p.mass-p.x*p.x-p.y*p.y;
            return p;
        };
        for (int i=0;i<16;++i) plume.advance(MistField::step);
        require(plume.lyricWind.velocity.empty(),"the wind stops before measuring passive transport");
        const auto calm=profile();
        for (int i=0;i<40;++i) plume.advance(MistField::step);
        const auto later=profile();
        require(std::abs(later.mass-calm.mass)<.1*calm.mass && later.x>calm.x+4 && later.y<h*.45,
                "the crosswind carries the raised cloud without rebuilding it at its old position");
        require(later.spread>calm.spread && later.peak<calm.peak,
                "after the wind stops the density spreads and its peak falls");
        auto& jet=wind.lyricWind;
        jet.push(.5f,.3f,.035f,0);
        jet.push(.5f,0,.035f,.06f);
        require(jet.velocity.empty(),"stationary and blank rows produce no wind");
        jet.push(.5f,.3f,.035f,.06f);
        const auto initial=jet.velocity;
        wind.advance(.1f,0);
        require(initial==jet.velocity && wind.current==still.current,"zero speed freezes the wind");
        wind.advance(1.f/60);
        require(wind.current[k-w]>0 && wind.current[k+w]==0 && wind.next==wind.current,
                "lift acts upwards on both interpolation endpoints");
        auto moment=[](const auto& v) {
            float total=0,cy=0,spread=0;
            for (int i=0;i<int(v.size());++i) {
                const int x=i%cols-cols/2;
                total+=v[i];
                cy+=v[i]*(i/cols);
                spread+=v[i]*x*x;
            }
            return std::array{total,cy/total,spread/total};
        };
        const auto before=moment(initial);
        auto down=still;
        down.lyricWind.push(.5f,.3f,.035f,-.06f);
        down.advance(1.f/60);
        require(down.current[k+w]>0 && down.current[k-w]==0 && down.next==down.current,
                "a downward gust moves both interpolation endpoints below the line");
        down.advance(.25f);
        const auto descending=moment(down.lyricWind.velocity);
        require(descending[0]<0 && -descending[0]<before[0] && descending[1]>before[1] && descending[2]>before[2],
                "negative velocity travels down, spreads and decays");
        wind.advance(.25f);
        const auto after=moment(jet.velocity);
        require(after[0]<before[0] && after[1]<before[1] && after[2]>before[2],
                "the pulse rises, diffuses laterally and loses energy");
        for (int i=0;i<40;++i) {
            jet.push(.5f,.9f,.035f,.2f);
            down.lyricWind.push(.5f,.9f,.035f,-.2f);
        }
        require(*std::max_element(jet.velocity.begin(),jet.velocity.end())<=MistField::LyricWind::maxSpeed &&
                *std::min_element(down.lyricWind.velocity.begin(),down.lyricWind.velocity.end())>=-MistField::LyricWind::maxSpeed,
                "rapid scroll caps wind speed");
        MistField control=still;
        control.advance(.25f);
        control.advance(1.f/60);
        for (int n=0;n<80;++n) {
            wind.advance(MistField::step);
            control.advance(MistField::step);
            require(std::all_of(wind.current.begin(),wind.current.end(),[](float c){return c>=0 && c<=1;}),
                    "strong gusts keep the cloud density within the colour ramp");
            for (int y=0;y<h;++y)
                require(wind.current[y*w]==control.current[y*w],"fresh clouds preserve the original inflow");
        }
        require(jet.velocity.empty(),"wind solver stops after the gust dissipates");
    }

    void lyricSidebar() {
        checkMistDiffusion();
        checkOpenMistEdges();
        checkMistInterpolation();
        checkLyricWind();
        using enum Control;
        auto& ui=app.ui_;
        auto& s=app.lib_.session;
        const auto saved=s;
        const auto position=app.playback_.seconds;
        auto original=std::move(app.lyrics_);
        app.lyrics_=lyrics::parse(
            L"[00:00]沿海公路\n[00:05]清早出发\n[00:10]经过第一座桥\n[00:15]车站旁的书店\n"
            L"[00:20]一封明信片\n[00:25]山间小路\n[00:30]抵达车站\n[00:35]小镇的午后\n"
            L"[00:40]旧码头的钟楼\n[00:45]在长椅上停一会儿\n[00:50]<00:50>我们走到<00:53>了海边\n"
            L"[00:55]沿着防波堤向前走，直到看见远处那座白色的灯塔\n[01:00]下午的渡轮\n"
            L"[01:05]海面上升起薄雾\n[01:10]暮色里的渔港\n[01:15]日落之后\n[01:20]启程回家");
        app.lyricPage_={};
        auto hit=[&](Control c){return app.hit({ui[c].cx(),ui[c].cy()});};
        render(L"sidebar-list.png",856,640);
        const auto art=ui.art;
        require(!ui.sideLyrics && ui.hasList() && hit(lyricsTab)==Hit{lyricsTab},"playlist is the initial tab");
        app.syncMist(true);
        require(!app.mist_.period,"playlist does not animate mist");
        app.click(hit(lyricsTab));
        app.mouseMove({-1,-1});
        auto frame=render(L"sidebar-lyrics.png",856,640,Panel::none,Session::defaultTheme);
        require(ui.sideLyrics && !ui.hasList() && ui[lyric].left>ui.split && ui.art.height()>art.height() &&
                !app.sideMenuVisible() && hit(lyricMenu)!=Hit{lyricMenu} && hit(lyric)==Hit{lyric} && !ui[add].width() &&
                app.lyricPage_.rows.size()>5 && app.lyricPage_.center==10 && !app.playingMarkBounds().width(),
                "one lyrics view, adaptive lines, no hidden playlist controls");
        const auto& page=app.lyricPage_;
        const auto capacity=page.capacity;
        const auto initialFocus=page.focusY;
        const auto deadline=app.lyricHeaderDeadline_;
        require(deadline && app.lyricHeaderOpacity()==1 && hit(close)==Hit{close},"lyric view starts with controls");
        auto headerPixels=[&] {
            const auto r=ui.lyricHeader();
            const WICRect crop{int(r.left)+2,0,int(r.width())-2,int(r.height())};
            std::vector<DWORD> data(crop.Width*crop.Height);
            check_hresult(frame->CopyPixels(&crop,4*crop.Width,UINT(4*data.size()),reinterpret_cast<BYTE*>(data.data())));
            return data;
        };
        auto repaintHeader=[&] {
            auto& g=app.g_;
            g.target_->BeginDraw();
            g.clip(ui.lyricHeader());
            app.drawLyricBackground();
            app.drawTopControls();
            g.unclip();
            check_hresult(g.target_->EndDraw());
            return headerPixels();
        };
        const auto visibleHeader=headerPixels();
        app.fadeLyricHeader(deadline+100);
        require(app.lyricHeaderOpacity()>0 && app.lyricHeaderOpacity()<1,"lyric controls fade before hiding");
        const auto fadingHeader=repaintHeader();
        app.fadeLyricHeader(deadline+220);
        const auto hiddenHeader=repaintHeader();
        require(visibleHeader!=fadingHeader && fadingHeader!=hiddenHeader,"the rendered toolbar fades into the mist");
        app.mouseMove({ui[lyric].cx(),ui[lyric].cy()});
        require(!app.lyricHeaderOpacity() && !app.lyricHeaderDeadline_ && hit(lyric)==Hit{lyric},
                "ordinary lyric interaction keeps header hidden");
        for (auto button:{playlist,pin,mini,minimize,maximize,close,listTab,lyricsTab,lyricMenu})
            require(hit(button).control==none,"a hidden header must never accept a click");
        auto hoverDots=[&] {
            POINT p{std::lround(ui[lyricMenu].cx()*app.scale_),std::lround(ui[lyricMenu].cy()*app.scale_)};
            const auto pos=MAKELPARAM(p.x,p.y);
            ClientToScreen(app.window_,&p);
            require(app.handle(WM_NCHITTEST,0,MAKELPARAM(p.x,p.y))==HTCLIENT,
                    "the dots receive mouse movement instead of dragging the window");
            app.handle(WM_MOUSEMOVE,0,pos);
            require(app.hover_==Hit{lyricMenu} && app.sideMenuVisible() && hit(lyricMenu)==Hit{lyricMenu},
                    "directly hovering the dots reveals the lyrics menu");
            return pos;
        };
        hoverDots();
        require(app.lyricHeaderOpacity()==1 && repaintHeader()!=visibleHeader,"direct hover paints the dots after fading");
        app.mouseMove({-1,-1});
        app.fadeLyricHeader(app.lyricHeaderDeadline_+220);
        render(L"sidebar-lyrics-idle-forest.png",856,640,Panel::none,9);
        render(L"sidebar-lyrics-idle-light.png",856,640);
        frame=render(L"sidebar-lyrics-idle.png",856,640,Panel::none,Session::defaultTheme);
        require(headerPixels()==hiddenHeader,"the partial fade leaves only the original background");
        require(page.focusY==initialFocus && page.capacity==capacity && !page.slide.active(),
                "hiding controls leaves the playhead in place");
        auto background=app.g_.mist_;
        checkMistMotion(frame);
        checkClockRepaint(frame);
        require(background && app.g_.mist_.Get()==background.Get(),"karaoke repaints reuse the mist texture");
        const auto still=app.mist_;
        app.mist_.field.seed=5029;
        for (int i=0;i<144;++i) app.mist_.field.advance(MistField::step);
        checkClockRepaint(render(L"sidebar-mist-flow.png",856,640,Panel::none,Session::defaultTheme));
        s.mistDensity=Session::maxMistDensity;
        for (int theme:{Session::defaultDarkTheme,Session::defaultLightTheme}) {
            render(themes[theme].dark()?L"sidebar-mist-max-dark.png":L"sidebar-mist-max-light.png",856,640,Panel::none,theme);
            // Sample the same sky, wisp and cloud tops in both theme ramps.
            const auto* ramp=app.g_.mistTints_.data()+(MistField::viewHeight/2)*256;
            auto brightness=[&](int i) {
                const auto c=ramp[i];
                return int(((c>>16)&255)+2*((c>>8)&255)+(c&255))/4;
            };
            require(brightness(102)-brightness(0)>14 && brightness(216)>brightness(178),
                    "at full density, wisps stand out and bright cloud tops retain detail");
        }
        s.mistDensity=Session::defaultMistDensity;
        app.mist_=still;
        const auto middle=app.playback_.seconds;
        app.playback_.seconds=0;
        checkMistMotion(render(L"sidebar-lyrics-first.png",856,640,Panel::none,9));
        app.playback_.seconds=middle;
        app.focus_={listTab};
        app.changeFocus(1);
        require(app.focus_==Hit{lyricsTab} && app.lyricHeaderOpacity()==1 && app.sideMenuVisible(),
                "keyboard focus reveals the hidden tabs");
        app.focus_={};
        app.mouseMove({ui.width-150,48});
        require(app.lyricHeaderOpacity()==1 && hit(listTab)==Hit{listTab} && hit(close)==Hit{close},
                "the empty area between buttons reveals the full toolbar");
        frame=render(L"sidebar-lyrics.png",856,640,Panel::none,Session::defaultTheme);
        // Change the theme on the same surface, with a partially sung word.
        const WICRect active{int(ui[lyric].left),int(page.focusY-page.step*.5f),int(ui[lyric].width()),int(page.step)};
        std::vector<DWORD> pixels(active.Width*active.Height);
        for (int index=0;index<int(std::size(themes));++index) {
            app.lib_.theme=index;
            app.g_.target_->BeginDraw();
            app.drawSideLyrics();
            check_hresult(app.g_.target_->EndDraw());
            check_hresult(frame->CopyPixels(&active,4*active.Width,UINT(4*pixels.size()),reinterpret_cast<BYTE*>(pixels.data())));
            for (Color expected:{themes[index].ink,themes[index].accent})
                require(std::any_of(pixels.begin(),pixels.end(),[&](DWORD pixel){return (pixel&0xffffff)==expected;}),
                        "sidebar uses each theme's text and highlight colors");
        }
        app.lib_.theme=Session::defaultTheme;
        checkClockRepaint(frame);
        auto showMenu=[&] {
            app.mouseMove({ui[lyricsTab].cx(),ui[lyricsTab].cy()});
            app.fadeLyricHeader(app.lyricHeaderDeadline_+220);
            require(app.sideMenuVisible() && ui[lyricsTab].right==ui[lyricMenu].left &&
                    hit(lyricMenu)==Hit{lyricMenu},"hover reveals the adjacent lyrics menu");
            hoverDots();
        };
        showMenu();
        render(L"sidebar-lyrics-hover.png",856,640);
        app.mouseMove({ui[lyric].cx(),ui[lyric].cy()});
        require(!app.sideMenuVisible() && hit(lyricMenu)!=Hit{lyricMenu},"idle menu leaves no invisible button");
        app.mouseMove({-1,-1});
        app.playback_.seconds=49.94;
        render(L"sidebar-lyrics-before.png",856,640,Panel::none,Session::defaultTheme);
        require(!page.slide.active(),"a seek repositions lyrics immediately");
        app.syncMist(true);
        const auto& wind=app.mist_.field.lyricWind.velocity;
        require(wind.empty(),"seeking does not stir clouds");
        app.playback_.seconds=50.04;
        render(L"sidebar-lyrics-start.png",856,640,Panel::none,Session::defaultTheme);
        const auto started=page.slide.start;
        require(page.slide.active() && page.slide.fromTop>page.slide.toTop && page.center==10,
                "normal line change keeps outgoing rows");
        using namespace std::chrono_literals;
        auto advanceFrame=[&](int index) {
            const auto deadline=started+index*10ms;
            require(page.slide.active() && page.slide.nextFrame==deadline,
                    "32 lyric frames are spaced evenly across 320 ms");
            app.advanceLyricSlide(deadline);
        };
        for (int i=1;i<=16;++i) advanceFrame(i);
        require(page.slide.progress==.5f,"the sixteenth frame reaches the midpoint at 160 ms");
        require(page.slide.windSpan>.1f && page.slide.windSpan<.7f && !wind.empty(),
                "an upward lyric transition pushes air across the visible phrase");
        const auto pulse=wind;
        app.advanceLyricSlide(started+160ms);
        require(wind==pulse,"repainting the same position does not add wind");
        render(L"sidebar-lyrics-transition.png",856,640,Panel::none,Session::defaultTheme);
        const int visible=app.lyricRowAt({ui[lyric].cx(),page.focusY+.45f*page.step});
        require(page.displayedTop()<page.slide.fromTop && page.displayedTop()>page.slide.toTop &&
                visible>=0 && page.visibleRows()[visible].line==10,"hit testing follows moving lyrics");
        const auto revision=app.mist_.field.revision;
        const auto frozen=app.g_.mist_;
        s.mistSpeed=0;
        app.syncMist(true);
        app.handle(WM_TIMER,App::mistTimer,0);
        for (int i=17;i<=21;++i) advanceFrame(i);
        require(!app.mist_.period && wind.empty() && !page.slide.windSpan && page.slide.progress>.5f &&
                app.mist_.field.revision==revision && app.g_.mist_.Get()==frozen.Get(),
                "zero speed stops an active gust and ignores late ticks while lyrics keep scrolling");
        s.mistSpeed=Session::defaultMistSpeed;
        app.syncMist(true);
        for (int i=22;i<=32;++i) advanceFrame(i);
        require(!page.slide.active() && page.displayedTop()==page.top && wind.empty(),
                "transition settles without replaying the interrupted gust");
        auto repaint=[&] {
            auto& g=app.g_;
            g.target_->BeginDraw();
            app.drawSideLyrics();
            check_hresult(g.target_->EndDraw());
        };
        wheel(ui[lyric],-WHEEL_DELTA);
        repaint();
        require(page.slide.active(),"scroll moves one visual line");
        app.advanceLyricSlide(page.slide.start+std::chrono::milliseconds(90));
        require(!wind.empty() && *std::max_element(wind.begin(),wind.end())>0,"rising lyrics start an upward gust");
        const float rowY=page.focusY;
        const auto rowBefore=page.visibleRows().at(page.rowAt(rowY));
        wheel(ui[lyric],WHEEL_DELTA);
        repaint();
        const auto rowAfter=page.visibleRows().at(page.rowAt(rowY));
        require(page.slide.active() && rowBefore.line==rowAfter.line && rowBefore.part==rowAfter.part &&
                page.visibleRows().size()<=size_t(capacity+2),"interrupted slide retains visible rows");
        app.advanceLyricSlide(page.slide.start+std::chrono::milliseconds(100));
        const int windRow=std::lround((MistField::margin+page.displayedFocus()/ui.height*MistField::viewHeight)*.5f);
        constexpr int cols=MistField::LyricWind::cols;
        require(page.slide.toTop>page.slide.fromTop && page.slide.windSpan>0 && !wind.empty() &&
                wind[windRow*cols+cols/2]<0 && *std::max_element(wind.begin(),wind.end())>0,
                "reversing the wheel blows downward at the lyrics while the previous gust continues farther away");
        app.handle(WM_TIMER,App::lyricTimer,0);
        app.syncMist(true);
        require(app.mist_.period==15 || app.mist_.period==30,"smooth timer for visible lyric mist");
        app.handle(WM_SIZE,SIZE_MINIMIZED,0);
        app.handle(WM_TIMER,App::mistTimer,0);
        require(!app.mist_.period && wind.empty(),
                "minimize stops the mist timer and releases the active gust");
        app.advanceLyricSlide(std::chrono::steady_clock::now());
        require(!page.slide.active() && page.rows.empty(),"minimize stops motion including queued frames");
        app.syncPlaybackTimers(false);
        app.playback_.seconds=position;
        app.toggleMini();
        require(!ui.hasSidebar() && ui[lyric].width()>0 && s.lyricsPane,"mini uses its own lyrics and remembers the tab");
        app.syncMist(true);
        require(!app.mist_.period,"hidden sidebar does not animate");
        app.toggleMini();
        require(ui.sideLyrics && ui[lyric].left>ui.split,"leaving mini returns to the lyrics tab");
        app.togglePlaylist();
        require(!ui.hasSidebar() && ui[lyric].right<ui.split && ui[lyric].width()>0,"collapsed sidebar uses cover lyrics");
        app.togglePlaylist();
        require(ui.sideLyrics && ui[lyric].left>ui.split,"expand restores the selected tab");
        render(L"sidebar-lyrics-tall.png",920,930);
        require(app.lyricPage_.capacity>capacity,"taller lyrics pane fits more lines");
        app.mouseMove({ui[lyric].cx(),ui[lyric].cy()});
        require(app.lyricHeaderOpacity()==1 && !app.sideMenuVisible(),"visible header starts without the dots");
        const auto dots=hoverDots();
        app.fadeLyricHeader(app.lyricHeaderDeadline_+220);
        require(app.sideMenuVisible(),"the dots stay visible under a stationary pointer");
        app.handle(WM_LBUTTONDOWN,0,dots);
        app.handle(WM_LBUTTONUP,0,dots);
        require(app.panel_==Panel::commands && app.sideMenuVisible(),"sidebar menu opens and stays visible");
        app.fadeLyricHeader(app.lyricHeaderDeadline_+220);
        require(app.lyricHeaderOpacity()==1 && app.sideMenuVisible(),"keep the header while adjusting lyrics");
        require(app.popup_.options.size()==10 && app.popup_.options[0].action==Action::chooseLyrics &&
                app.popup_.options[1].action==Action::lyricFolders && app.popup_.options[4].action==Action::lyricTiming &&
                app.popup_.options[5].action==Action::lyricSize && app.popup_.options[6].action==Action::lyricSpacing &&
                app.popup_.options[7].action==Action::lyricMode &&
                app.popup_.options[8].action==Action::mistDensity && app.popup_.options[9].action==Action::mistSpeed,
                "sidebar offset precedes typography and cloud controls");
        auto menuY=[&](int row){return ui.panel.top+24+36.f*row;};
        const auto byLine=app.hit({ui.panel.cx()+48,menuY(7)});
        require(byLine==Hit{lyricMode,1} && !s.lyricsByLine,"word highlighting is the initial mode");
        app.click(byLine);
        require(s.lyricsByLine && app.panel_==Panel::commands,"toggle line highlighting in the sidebar");
        render(L"sidebar-line-menu.png",856,640,Panel::commands,Session::defaultTheme);
        app.popup_.highlight=7;
        pressKey(VK_LEFT);
        require(!s.lyricsByLine,"keyboard switches back to word highlighting");
        app.popup_.highlight=-1;
        auto settingHit=[&](Control control,int delta) {
            auto r=ui.panel;
            const int row=control==lyricSize?5:control==lyricSpacing?6:control==mistDensity?8:9;
            const auto point=Point{r.right-68+38.f*delta,menuY(row)};
            require(app.hit(point)==Hit{control,delta},"sidebar setting in menu");
            app.click(app.hit(point));
        };
        settingHit(lyricSize,1);
        settingHit(lyricSpacing,1);
        require(s.sideLyricSize==Session::defaultSideSize+1 && s.sideLyricSpacing==Session::defaultSideSpacing+1 &&
                s.lyricSize==saved.lyricSize && s.lyricSpacing==saved.lyricSpacing,"separate sidebar typography");
        settingHit(lyricSpacing,0);
        require(s.sideLyricSpacing==Session::defaultSideSpacing,"reset side spacing in menu");
        wheel(box(ui.panel.right-68,menuY(6),20,20),WHEEL_DELTA);
        require(s.sideLyricSpacing==Session::defaultSideSpacing+1,"wheel on menu side spacing");
        settingHit(mistDensity,1);
        settingHit(mistSpeed,-1);
        require(s.mistDensity==75 && s.mistSpeed==29 && app.canDrawPartial(false,true),
                "mist menu supports live animation previews");
        wheel(box(ui.panel.right-68,menuY(9),20,20),WHEEL_DELTA);
        wheel(box(ui.panel.right-68,menuY(8),20,20),-WHEEL_DELTA);
        require(!s.customMist(),"wheel controls density and speed independently");
        app.adjustLyricSetting(mistSpeed,-100);
        app.syncMist(true);
        require(!s.mistSpeed && !app.mist_.period,"zero speed disables the timer");
        app.adjustLyricSetting(mistDensity,100);
        require(s.mistDensity==100,"maximum mist density");
        auto contrast=[](ComPtr<IWICBitmap> image) {
            // Sample a single row between the window buttons and tab labels.
            const WICRect row{410,48,420,1};
            std::array<BYTE,420*4> pixels{};
            check_hresult(image->CopyPixels(&row,420*4,420*4,pixels.data()));
            int lo=255,hi=0;
            for (int i=2;i<420*4;i+=4) {
                lo=std::min(lo,int(pixels[i]));
                hi=std::max(hi,int(pixels[i]));
            }
            return hi-lo;
        };
        const auto heavy=contrast(render(L"sidebar-mist-strong.png",856,640,Panel::commands,Session::defaultTheme));
        const auto cached=app.g_.mistPixels_;
        app.adjustLyricSetting(mistSpeed,100);
        app.syncMist(true);
        require(app.mist_.period,"positive speed activates mist again");
        app.adjustLyricSetting(mistDensity,-100);
        app.syncMist(true);
        app.handle(WM_TIMER,App::mistTimer,0);
        require(!s.mistDensity && s.mistSpeed==50 && !app.mist_.period && app.mist_.field.revision==revision,
                "zero density also disables the timer and ignores pending ticks");
        const auto clear=contrast(render(L"sidebar-mist-clear.png",856,640,Panel::commands,Session::defaultTheme));
        require(!app.g_.mist_ && app.g_.mistPixels_==cached && app.g_.mistPalette_.density==100,
                "zero density draws the theme without regenerating colours, pixels or a cloud bitmap");
        settingHit(mistDensity,0);
        app.popup_.highlight=9;
        pressKey(VK_LEFT);
        require(s.mistSpeed==49,"keyboard speed adjustment");
        pressKey(VK_RETURN);
        require(s.mistDensity==70 && s.mistSpeed==30 && app.panel_==Panel::commands,
                "click and keyboard restore 70% density and 3x diffusion");
        app.syncMist(true);
        require(app.mist_.period,"restoring density and speed restarts the animation");
        const auto period=app.mist_.period;
        app.adjustLyricSetting(mistSpeed,2-s.mistSpeed);
        app.syncMist(true);
        require(app.mist_.period>=period && app.mist_.period==30,"slow diffusion limits idle wakeups");
        settingHit(mistSpeed,0);
        auto menu=render(L"sidebar-mist-menu.png",856,640,Panel::commands,Session::defaultTheme);
        const auto medium=contrast(menu);
        require(clear==0 && medium>clear && heavy>medium,"density changes the actual cloud contrast");
        checkMistMotion(menu);
        const auto timing=box(ui.panel.right-68,menuY(4),44,26);
        require(app.hit({timing.cx(),timing.cy()})==Hit{lyricTiming,0},"sidebar timing readout");
        wheel(timing,WHEEL_DELTA);
        require(app.lyricDelay_==-100 && app.panel_==Panel::commands,"wheel up advances the lyrics");
        wheel(timing,-WHEEL_DELTA);
        require(app.lyricDelay_==0,"wheel down delays the lyrics");
        app.openPanel(Panel::none);
        wheel(ui[lyric],WHEEL_DELTA,MK_SHIFT);
        require(s.sideLyricSize==Session::defaultSideSize+2,"resize side lyrics with shift wheel");
        app.playback_.seconds=56;
        auto narrow=render(L"sidebar-lyrics-narrow.png",Layout::minWidth,Layout::minHeight,Panel::none,4);
        checkMistMotion(narrow);
        showMenu();
        require(page.capacity<capacity && page.centerBreaks.size()>1 &&
                ui[lyricMenu].right<ui.width && hit(lyricMenu)==Hit{lyricMenu},
                "long lines wrap on narrow sidebar and menu stays accessible");
        app.mouseMove({-1,-1});
        checkClockRepaint(narrow);
        app.adjustLyricSetting(lyricMode,1);
        render(L"sidebar-line-wrap.png",Layout::minWidth,Layout::minHeight,Panel::none,Session::defaultTheme);
        app.playback_.seconds=59.9;
        require(page.centerBreaks.size()>1 && int(page.centerBreaks.size())<=page.capacity &&
                !app.lyricsChanged(),"wrapped lines stay together while the whole cue is lit");
        app.playback_.seconds=56;
        app.adjustLyricSetting(lyricMode,-1);
        render(L"sidebar-lyrics-wrap.png",Layout::minWidth,Layout::minHeight,Panel::none,Session::defaultTheme);
        const int phrase=page.center;
        const auto& line=app.lyrics_.lines[phrase];
        const auto start=line.ms/1000.;
        const auto boundary=start+(60.-start)*page.centerBreaks.front()/line.text.size();
        app.playback_.seconds=boundary-.02;
        repaint();
        app.playback_.seconds=boundary+.02;
        repaint();
        require(page.center==phrase && page.part==1 && page.slide.active(),"wrapped phrase scrolls at its word boundary");
        const auto wrapStart=page.slide.start;
        for (int index=1;index<=15;++index) {
            const auto next=page.slide.nextFrame;
            const auto top=page.displayedTop();
            app.advanceLyricSlide(next);
            require(page.displayedTop()<top && page.slide.nextFrame>next,
                    "wrapped lyrics advance smoothly on each frame deadline");
        }
        app.advanceLyricSlide(wrapStart+159ms);
        require(page.slide.nextFrame==wrapStart+160ms,"a late frame leaves the original cadence intact");
        app.advanceLyricSlide(wrapStart+160ms);
        app.cursor_={ui[lyric].cx(),page.focusY+.4f*page.step};
        app.opening_=true;
        app.click({lyric});
        require(!page.slide.active() && app.pendingSeek_==start,"click mid-slide seeks to the original timestamp immediately");
        app.opening_=false;
        app.pendingSeek_=0;
        app.playback_.seconds=56;
        const auto volumeBefore=app.lib_.volume;
        wheel(ui[lyric],-WHEEL_DELTA);
        require(app.lyricBrowse_>=0 && app.lib_.volume==volumeBefore,"scroll lyrics without changing volume");
        app.handle(WM_TIMER,App::lyricTimer,0);
        app.click({lyricMenu});
        require(app.panel_==Panel::commands && ui.panel.right<=ui.split,"settings open away from the lyrics");
        app.adjustLyricSetting(lyricTiming,700);
        render(L"sidebar-lyrics-menu.png",Layout::minWidth,Layout::minHeight,Panel::commands);
        require(app.lyricDelay_==lyrics::maxDelay && app.hit({ui.panel.right-30,menuY(4)})==Hit{panelBody},
                "maximum delay disables later in the narrow sidebar menu");
        app.adjustLyricSetting(lyricTiming,-1400);
        checkMistMotion(render(L"sidebar-lyrics-early.png",Layout::minWidth,Layout::minHeight,Panel::commands,Session::defaultTheme));
        require(app.lyricDelay_==-lyrics::maxDelay && app.hit({ui.panel.right-106,menuY(4)})==Hit{panelBody},
                "maximum advance disables earlier");
        app.adjustLyricSetting(lyricTiming,0);
        app.adjustLyricSetting(lyricSize,100);
        app.adjustLyricSetting(lyricSpacing,100);
        require(s.sideLyricSize==64 && s.sideLyricSpacing==48,"wider size and spacing ranges");
        app.openPanel(Panel::none);
        checkMistMotion(render(L"sidebar-lyrics-largest.png",Layout::minWidth,Layout::minHeight));
        require(!page.rows.empty() && page.rows.size()<=2,"largest text still has a visible row");
        app.adjustLyricSetting(lyricMode,1);
        app.playback_.seconds=55.;
        render(L"sidebar-line-largest.png",Layout::minWidth,Layout::minHeight);
        app.playback_.seconds=55.01;
        require(int(page.centerBreaks.size())>page.capacity && page.part==0 && !app.lyricsChanged(),
                "an oversized line starts on the first row without word-by-word updates");
        app.playback_.seconds=59.95;
        require(app.lyricsChanged(),"advance through lines taller than the sidebar");
        render(L"sidebar-line-scroll.png",Layout::minWidth,Layout::minHeight);
        app.advanceLyricSlide(page.slide.start+App::LyricPage::Slide::duration);
        render(L"sidebar-line-last.png",Layout::minWidth,Layout::minHeight);
        const int last=app.lyricRowAt({ui[lyric].cx(),page.focusY});
        require(!page.slide.active() && last>=0 && page.visibleRows()[last].line==page.center &&
                page.visibleRows()[last].end==app.lyrics_.lines[page.center].text.size(),
                "the final row of an oversized line is visible and clickable after scrolling");
        app.adjustLyricSetting(lyricMode,-1);
        app.playback_.seconds=56;
        auto sidebarLines=std::move(app.lyrics_);
        app.lyrics_={};
        checkMistMotion(render(L"sidebar-lyrics-empty.png",856,Layout::minHeight));
        app.lyrics_=std::move(sidebarLines);
        app.mouseMove({ui[listTab].cx(),ui[listTab].cy()});
        app.click(hit(listTab));
        require(!ui.sideLyrics && ui.hasList() && ui[lyric].right<ui.split && app.playback_.seconds==56 &&
                !app.lyricHeaderDeadline_ && app.lyricHeaderOpacity()==1 && hit(close)==Hit{close},
                "playlist restores the left lyric layout without affecting playback");
        s=saved;
        app.lyrics_=std::move(original);
        app.lyricPage_={};
        app.playback_.seconds=position;
        app.mouseMove({-1,-1});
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
        const auto ass=std::filesystem::path(file.native()+L".ASS");
        require(!std::filesystem::exists(ass),"isolated ASS sidecar");
        std::ofstream(ass,std::ios::binary)<<R"([Script Info]
ScriptType: v4.00+
[V4+ Styles]
Format: Name, PrimaryColour, SecondaryColour, Bold
Style: Test,&H0055BBFF,&H00FFDD44,-1
[Events]
Dialogue: 0,0:00:45.00,0:00:50.00,Default,,0,0,0,,{\i1}上一行
Dialogue: 0,0:00:50.00,0:00:54.00,Test,,0,0,0,,{\kf200}高亮测试{\u1\k200}逐字歌词
Dialogue: 0,0:00:54.00,0:00:56.00,Default,,0,0,0,,下一行)";
        app.loadLyrics(ass);
        waitForLyrics();
        require(settings.showLyrics && app.lyrics_.source==ass && app.lib_.current()->lyricSettings->file==ass,
                "manual ASS selection enables lyrics");
        const auto oldTime=app.playback_.seconds;
        app.playback_.seconds=52;
        auto colors=[&](ComPtr<IWICBitmap> bitmap) {
            const auto r=ui[lyric];
            WICRect rect{int(r.left),int(r.top),int(r.width()),int(r.height())};
            std::vector<DWORD> pixels(rect.Width*rect.Height);
            check_hresult(bitmap->CopyPixels(&rect,4*rect.Width,UINT(4*pixels.size()),reinterpret_cast<BYTE*>(pixels.data())));
            auto has=[&](DWORD color) {
                return std::any_of(pixels.begin(),pixels.end(),[&](DWORD p){return (p&0xffffff)==color;});
            };
            if (settings.lyricsByLine) {
                require(has(0xffbb55) && !has(0x44ddff),"line mode uses ASS primary ink for the whole cue");
                return;
            }
            require(has(0xffbb55) && has(0x44ddff),"ASS primary and secondary ink in the actual lyric area");
            auto& layout=app.g_.currentLyric().layout;
            DWRITE_FONT_WEIGHT weight{};
            const auto& marks=app.g_.currentLyric().style.underlines;
            require(layout && SUCCEEDED(layout->GetFontWeight(0,&weight)) && weight==DWRITE_FONT_WEIGHT_BOLD &&
                    marks.size()==1 && marks.front().right-marks.front().left>3*ui.lyricFont,
                    "ASS font weight and one underline across all four glyphs");
            // Only the last four characters use the cyan secondary colour.
            // Check rendered pixels, including partial coverage at fractional positions.
            auto segments=[&](int y) {
                int count=0;
                bool previous=false;
                for (int x=0;x<rect.Width;++x) {
                    const auto p=pixels[y*rect.Width+x];
                    const bool cyan=(p&255)>((p>>16)&255)+45 && ((p>>8)&255)>((p>>16)&255)+40;
                    if (cyan && !previous) ++count;
                    previous=cyan;
                }
                return count;
            };
            int y=rect.Height-1;
            while (y>=0 && !segments(y)) --y;
            require(y>=0 && segments(y)==1,"the lyric underline is continuous");
            while (y>=0 && segments(y)) --y;
            require(y>0 && std::any_of(pixels.begin(),pixels.begin()+y*rect.Width,
                    [](DWORD p){return (p&0xffffff)==0x44ddff;}),"clear row between lyric text and underlines");
        };
        colors(render(L"lyrics-ass.png",856,640,Panel::none,Session::defaultDarkTheme));
        app.adjustLyricSetting(lyricMode,1);
        colors(render(L"lyrics-ass-line.png",856,640,Panel::none,Session::defaultDarkTheme));
        colors(render(L"lyrics-ass-line-mini.png",Layout::miniWidth,Layout::miniHeight,Panel::none,Session::defaultDarkTheme));
        settings.lyricsPane=true;
        colors(render(L"lyrics-ass-line-side.png",856,640,Panel::none,Session::defaultDarkTheme));
        app.adjustLyricSetting(lyricMode,-1);
        colors(render(L"lyrics-ass-side.png",856,640,Panel::none,Session::defaultDarkTheme));
        settings.sideLyricSpacing=0;
        settings.sideLyricSize=40;
        colors(render(L"lyrics-ass-large.png",856,640,Panel::none,Session::defaultDarkTheme));
        settings.sideLyricSpacing=before.sideLyricSpacing;
        settings.sideLyricSize=before.sideLyricSize;
        settings.lyricsPane=false;
        colors(render(L"lyrics-ass-mini.png",Layout::miniWidth,Layout::miniHeight,Panel::none,Session::defaultDarkTheme));
        app.lyrics_=lyrics::parse(LR"([Events]
Dialogue: 0,0:00:50.00,0:00:54.00,Default,,0,0,0,,{\1c&HFFFFFF&\2c&HFFFFFF&\kf200}高亮测试{\k200}逐字歌词)");
        auto light=render(L"lyrics-ass-light.png",856,640,Panel::none,Session::defaultLightTheme);
        const auto lightArea=ui[lyric];
        WICRect lightRect{int(lightArea.left),int(lightArea.top),int(lightArea.width()),int(lightArea.height())};
        std::vector<DWORD> lightPixels(lightRect.Width*lightRect.Height);
        check_hresult(light->CopyPixels(&lightRect,4*lightRect.Width,UINT(4*lightPixels.size()),reinterpret_cast<BYTE*>(lightPixels.data())));
        for (auto ink:{app.palette().ink,app.palette().accent})
            require(std::any_of(lightPixels.begin(),lightPixels.end(),[&](DWORD p){return (p&0xffffff)==ink;}),
                    "white ASS text and fill stay readable against a light theme");
        app.mini_=false;
        app.playback_.seconds=oldTime;
        std::filesystem::remove(ass);
        app.loadLyrics(sample);
        waitForLyrics();
        require(settings.showLyrics && app.lyrics_.lines.size()==3 && app.lyrics_.timed &&
                app.lib_.current()->lyricSettings->file==sample,"async manual lyrics");
        spectrumPreview();
        auto tiny=render(L"compact-default.png",Layout::minWidth,Layout::minHeight,Panel::none,Session::defaultTheme);
        require(!ui.singleLyric && ui.art.bottom<ui[lyric].top && ui[lyric].bottom<=ui[visualizer].top &&
                ui[lyricToggle].bottom<ui[play].top,"default font and spectrum keep three lines even at minimum size");
        checkClockRepaint(tiny);
        coverResize();
        responsivePlayer();
        lyricSidebar();
        playerLyricSlides();
        auto frame=render(L"lyrics.png",856,640);
        auto hit=[&](Rect r){return app.hit({r.cx(),r.cy()});};
        require(app.g_.fallback_ && ui.art.bottom<ui[lyric].top && ui[lyric].bottom<=ui[visualizer].top &&
                hit(ui[lyric])==Hit{lyric} && hit(ui[lyricMenu])==Hit{lyricMenu},"lyrics below fallback cover");
        checkLyricFill(frame);
        auto menuPixels=[&] {
            auto& g=app.g_;
            g.target_->BeginDraw();
            app.compose();
            check_hresult(g.target_->EndDraw());
            WICRect area{int(ui[lyricMenu].cx())-10,int(ui[lyricMenu].cy())-4,20,9};
            std::array<BYTE,20*9*4> pixels{};
            check_hresult(frame->CopyPixels(&area,80,sizeof(pixels),pixels.data()));
            return pixels;
        };
        app.mouseMove({-1,-1});
        const auto idle=menuPixels();
        app.mouseMove({ui[lyric].cx(),ui[lyric].cy()});
        require(idle!=menuPixels(),"reveal the menu on lyric hover");
        app.mouseMove({ui[lyric].right+.2f,ui[lyric].cy()});
        require(app.hover_.control==lyricMenu && idle!=menuPixels(),"no hover gap before lyric menu");
        app.mouseMove({-1,-1});
        require(idle==menuPixels(),"hide the lyric menu after leaving");
        app.mouseMove({ui[lyricMenu].cx(),ui[lyricMenu].cy()});
        require(app.hover_==Hit{lyricMenu} && idle!=menuPixels(),"direct hover also reveals the cover lyrics menu");
        app.mouseMove({-1,-1});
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
        app.click({lyricsTab});
        waitForLyrics();
        require(!settings.showLyrics && ui.sideLyrics && app.lyrics_.source==sample,
                "lyrics tab works even if cover lyrics are off");
        app.click({listTab});
        require(!ui.sideLyrics && !settings.showLyrics && app.lyrics_.lines.empty() && !ui[lyric].width(),
                "leaving the lyrics tab respects hidden cover lyrics");
        pressKey('L');
        waitForLyrics();
        require(settings.showLyrics && app.lyrics_.source==sample && app.lyricCenter(app.lyricTime())==1,
                "shortcut restores the chosen file at the current position");
        const double volumeBefore=app.lib_.volume;
        app.setVolume(.50);
        wheel(ui[lyric],-WHEEL_DELTA);
        require(app.lib_.volume==.49 && app.lyricCenter(app.lyricTime())==1,"ordinary wheel on lyrics adjusts volume");
        wheel(ui[lyric],-WHEEL_DELTA,MK_SHIFT);
        require(app.lib_.volume==.49 && app.lyricCenter(app.lyricTime())==2,"shift wheel previews the next line");
        app.handle(WM_TIMER,App::volumeTimer,0);
        app.setVolume(volumeBefore);
        app.handle(WM_TIMER,App::lyricTimer,0);
        require(app.lyricCenter(app.lyricTime())==1,"return to timed position");
        app.layout();
        app.click({lyricMenu});
        require(app.panel_==Panel::commands && app.popup_.options.size()==8 &&
                app.popup_.options[0].action==Action::chooseLyrics && app.popup_.options[1].action==Action::lyricFolders &&
                app.popup_.options[4].action==Action::lyricTiming && app.popup_.options[5].action==Action::lyricSize &&
                app.popup_.options[6].action==Action::lyricSpacing && app.popup_.options[7].action==Action::lyricMode &&
                ui.panel.height()==12+8*36,
                "timing is immediately above lyric size and spacing");
        const auto menu=ui.panel;
        const auto normal=ui;
        const float timingY=menu.top+24+4*36,sizeY=timingY+36,spacingY=sizeY+36;
        for (int side:{1,-1}) {
            const auto option=app.hit({menu.cx()+side*48.f,spacingY+36});
            require(option==Hit{lyricMode,side},"both highlighting options are clickable");
            app.click(option);
            require(settings.lyricsByLine==(side>0) && app.panel_==Panel::commands && !app.lyricLoading_,
                    "live mode switches keep the current file loaded and the menu open");
        }
        auto sizeTap=[&](int change,Control setting=lyricSize) {
            const Point p{menu.right-68+38.f*change,setting==lyricSize?sizeY:spacingY};
            require(app.hit(p)==Hit{setting,change},"lyric controls remain under pointer");
            const auto pos=MAKELPARAM(std::lround(p.x*app.scale_),std::lround(p.y*app.scale_));
            app.handle(WM_LBUTTONDOWN,0,pos);
            app.handle(WM_LBUTTONUP,0,pos);
        };
        sizeTap(1);
        sizeTap(1);
        require(settings.lyricSize==18 && ui.lyricFont==18,"repeated clicks enlarge live lyrics");
        require(app.panel_==Panel::commands && ui[lyric].right<ui.panel.left,"menu remains beside lyrics");
        require(ui[lyric].cy()==normal[lyric].cy() && ui.art.width()<normal.art.width() &&
                ui[visualizer].top>normal[visualizer].top && ui[visualizer].height()==normal[visualizer].height() &&
                ui.title.cy()>normal.title.cy() && ui[seek].cy()>normal[seek].cy() &&
                ui[seek].cy()-ui.title.cy()<normal[seek].cy()-normal.title.cy(),
                "lyrics grow into both the cover and the controls without resizing the graph");
        require(app.playing() && app.playback_.seconds==52,"live resize does not affect playback");
        sizeTap(-1);
        require(settings.lyricSize==17,"reduce font size");
        POINT wheel{std::lround((menu.right-68)*app.scale_),std::lround(sizeY*app.scale_)};
        ClientToScreen(app.window_,&wheel);
        app.handle(WM_MOUSEWHEEL,MAKEWPARAM(0,WHEEL_DELTA),MAKELPARAM(wheel.x,wheel.y));
        require(settings.lyricSize==18,"wheel adjusts font size");
        sizeTap(0);
        require(settings.lyricSize==Session::defaultLyricSize,"click value to reset font");
        for (int i=0;i<6;++i) pressKey(VK_DOWN);
        pressKey(VK_LEFT);
        require(settings.lyricSize==15 && app.popup_.highlight==5,"keyboard lyric size step");
        pressKey(VK_RETURN);
        require(settings.lyricSize==16 && app.panel_==Panel::commands,"keyboard reset");
        sizeTap(1,lyricSpacing);
        sizeTap(1,lyricSpacing);
        require(settings.lyricSpacing==Session::defaultLyricSpacing+2 && settings.lyricSize==16 &&
                ui[lyric].height()==normal[lyric].height()+6 && ui[lyric].cy()==normal[lyric].cy() &&
                ui.panel.top==menu.top && ui.panel.left==menu.left,"line spacing around a fixed current lyric");
        this->wheel(box(menu.right-68,spacingY,4,4),-WHEEL_DELTA);
        require(settings.lyricSpacing==Session::defaultLyricSpacing+1,"wheel adjusts line spacing");
        sizeTap(0,lyricSpacing);
        require(settings.lyricSpacing==Session::defaultLyricSpacing,"reset line spacing by clicking the number");
        pressKey(VK_DOWN);
        pressKey(VK_RIGHT);
        require(settings.lyricSpacing==Session::defaultLyricSpacing+1,"keyboard adjusts line spacing");
        pressKey(VK_RETURN);
        require(settings.lyricSpacing==Session::defaultLyricSpacing,"keyboard resets line spacing");
        pressKey(VK_UP);
        pressKey(VK_UP);
        pressKey(VK_LEFT);
        require(app.lyricDelay_==-100 && app.panel_==Panel::commands,"keyboard advances lyrics");
        pressKey(VK_RETURN);
        require(!app.lyricDelay_ && app.panel_==Panel::commands,"keyboard resets timing");
        app.popup_.highlight=-1;
        app.mouseMove({-1,-1});
        auto timingTap=[&](int change,bool twice=false) {
            const Point p{menu.right-68+38.f*change,timingY};
            require(app.hit(p)==Hit{lyricTiming,change},"timing action hit test");
            const auto pos=MAKELPARAM(std::lround(p.x*app.scale_),std::lround(p.y*app.scale_));
            app.handle(twice?WM_LBUTTONDBLCLK:WM_LBUTTONDOWN,0,pos);
            app.handle(WM_LBUTTONUP,0,pos);
        };
        timingTap(-1);
        timingTap(-1,true);
        require(app.lyricDelay_==-200 && app.panel_==Panel::commands && ui.panel.top==menu.top,
                "repeat timing changes without closing or shifting the menu");
        timingTap(0);
        require(app.lyricDelay_==-200,"one click on the offset keeps its value");
        timingTap(0,true);
        require(!app.lyricDelay_ && app.lib_.current()->lyricSettings->file==sample &&
                app.panel_==Panel::commands,"double-click resets only the offset and leaves the menu open");
        timingTap(1);
        require(app.lyricDelay_==100 && app.lib_.current()->lyricSettings->delay==100 && app.panel_==Panel::commands,
                "per-track timing");
        app.mouseMove({-1,-1});
        render(L"lyrics-menu.png",856,640,Panel::commands,4);
        app.cancelPopup();
        app.opening_=true;
        app.pendingSeek_=52;
        app.cursor_={ui[lyric].cx(),ui[lyric].bottom-4};
        app.click({lyric});
        require(std::abs(app.pendingSeek_-55.1)<.001,"seek to the next line including its local delay");
        app.opening_=false;
        app.pendingSeek_=0;
        app.cursor_={-1,-1};
        app.picker_.mode=Picker::Mode::lyricFile;
        app.picker_.entries={{L"folder",L"字幕",true},{sample,L"测试.lrc",false},{L"test.srt",L"第一章.srt",false},
                             {ass,L"逐字样式.ass",false}};
        app.popup_.title=L"选择歌词文件";
        render(L"lyrics-picker-formats.png",856,640,Panel::picker,3);
        app.pickerSelect(1,false,false);
        app.pickerSelect(2,true,true);
        render(L"lyrics-picker.png",856,640,Panel::picker,3);
        require(!ui.checkBox.width() && !ui.currentBtn.width() && app.picker_.selected==std::set<int>{2},
                "single file lyric picker");
        app.picker_={};
        app.picker_.mode=Picker::Mode::lyricFolders;
        app.picker_.lyricFolders={L"D:\\音乐\\歌词",L"D:\\资料\\外置歌词\\演唱会",L"E:\\Lyrics"};
        app.picker_.cursor=1;
        app.popup_.title=L"歌词文件夹";
        render(L"lyrics-folders.png",856,640,Panel::picker,Session::defaultTheme);
        require(app.popupHit({ui.currentBtn.cx(),ui.currentBtn.cy()})==Hit{addLyricFolder} &&
                !ui.checkBox.width() && !ui.editBox.width(),"folder controls replace the path editor");
        render(L"lyrics-folders-compact.png",Layout::minPlayerWidth,Layout::minHeight,Panel::picker,3);
        require(ui.currentBtn.left>ui.panel.left && ui.browser.top>=ui.currentBtn.bottom &&
                ui.browser.bottom<ui.acceptBtn.top,"compact lyric folder controls fit");
        app.picker_={};
        app.panel_=Panel::none;
        app.notice_.clear();
        app.adjustLyricSetting(lyricSize,-80);
        auto smallFrame=render(L"lyrics-small.png",856,640);
        require(app.g_.currentLyric().size==Session::minLyricSize,"minimum lyric size");
        checkClockRepaint(smallFrame);
        checkClockRepaint(render(L"lyrics-tall-small.png",856,820,Panel::none,Session::defaultTheme));
        app.adjustLyricSetting(lyricSize,80);
        checkClockRepaint(render(L"lyrics-tall-large.png",856,820,Panel::none,Session::defaultTheme));
        auto large=render(L"lyrics-large.png",856,640);
        require(app.g_.currentLyric().size==Session::maxLyricSize && ui.lyricContextFont>13,"maximum and context lyric size");
        checkLyricFill(large);
        checkClockRepaint(large);
        settings.expanded.width=856;
        settings.spectrumHeight=spectrum::mainHeight.high;
        auto smallest=render(L"compact-lyrics.png",Layout::minPlayerWidth,Layout::minHeight,Panel::none,4);
        require(ui.singleLyric && ui.art.top>ui[appearance].bottom && ui.art.bottom<ui[lyric].top &&
                ui[lyric].bottom<=ui[visualizer].top && ui[visualizer].bottom<ui.title.top &&
                ui[lyricToggle].bottom<ui[play].top && ui[play].bottom<ui.height,
                "maximum lyrics and spectrum fit at minimum window size");
        checkLyricFill(smallest);
        checkClockRepaint(smallest);
        auto narrowFrame=render(L"lyrics-solo.png",300,510,Panel::none,4);
        require(ui.art.top>=86 && ui.art.bottom<ui[lyric].top && ui[lyric].bottom<=ui[visualizer].top &&
                ui[visualizer].bottom<ui.title.top && ui[play].bottom<ui.height,"lyrics and tallest graph fit");
        checkLyricFill(narrowFrame);
        checkClockRepaint(narrowFrame);
        app.click({lyricMenu});
        render(L"lyrics-solo-menu.png",300,510,Panel::commands,4);
        require(ui.panel.bottom<ui[lyric].cy()-16 || ui.panel.top>ui[lyric].cy()+16,
                "solo menu leaves current line visible");
        app.cancelPopup();
        require(hit(ui[lyricToggle])==Hit{lyricToggle} && hit(ui[spectrumToggle])==Hit{spectrumToggle} &&
                hit(ui[equalizer])==Hit{equalizer},"all three icons remain usable in the narrow player");
        settings.showSpectrum=false;
        checkClockRepaint(render(L"lyrics-no-graph.png",385,584,Panel::none,3));
        settings=before;
        settings.miniSpectrumHeight=spectrum::miniHeight.high;
        settings.lyricSize=Session::maxLyricSize;
        auto largeMini=render(L"lyrics-mini-large.png",Layout::miniWidth,Layout::miniHeight,Panel::none,3);
        const auto enlarged=ui;
        require(app.g_.currentLyric().size>13 && ui[visualizer].bottom<ui[lyric].top &&
                ui[lyric].bottom<ui[seek].top && ui[play].bottom<ui[lyric].top &&
                ui.spectrumPlot(settings.spectrumBands,true).height()==settings.miniSpectrumHeight,
                "larger lyrics fit between mini controls");
        checkLyricFill(largeMini);
        checkClockRepaint(largeMini);
        settings.lyricSize=Session::defaultLyricSize;
        auto compact=render(L"lyrics-mini.png",Layout::miniWidth,Layout::miniHeight,Panel::none,3);
        require(ui[lyric].cy()==enlarged[lyric].cy() && ui.art.width()==enlarged.art.width() &&
                ui.art.top>enlarged.art.top && ui[play].width()==enlarged[play].width() &&
                ui[play].cy()>enlarged[play].cy() && ui[seek].cy()<enlarged[seek].cy(),
                "mini controls and seek bar move apart around the current line");
        require(ui.art.bottom<ui[lyric].top && ui[visualizer].top>ui[pin].bottom &&
                ui[visualizer].bottom<ui[lyric].top &&
                ui[lyric].bottom<ui[seek].top,"mini lyrics fit below the cover");
        checkLyricFill(compact);
        checkClockRepaint(compact);
        require(hit(ui[lyricToggle])==Hit{lyricToggle} && hit(ui[equalizer])==Hit{equalizer} &&
                ui[spectrumToggle].right<ui[lyricToggle].left && ui[lyricToggle].right<ui[equalizer].left &&
                ui[equalizer].right<ui[seek].left,"mini switches leave the slider available");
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

    void formatHover(const ComPtr<IWICBitmap>& bitmap) {
        const auto panel=app.ui_.panel;
        float y=panel.top+48;
        while (y<panel.bottom && app.formatHit({panel.left+72,y})!=Hit{Control::formatChoice,6}) ++y;
        require(y<panel.bottom,"lossless row exists");
        y+=14;
        auto move=[&](float x) {app.mouseMove({panel.left+x,y});};
        auto groupPixels=[&] {
            app.g_.target_->BeginDraw();
            app.drawPanel();
            check_hresult(app.g_.target_->EndDraw());
            WICRect crop{int(panel.left)+18,int(y)-20,130,40};
            std::vector<BYTE> pixels(4*crop.Width*crop.Height);
            check_hresult(bitmap->CopyPixels(&crop,4*crop.Width,UINT(pixels.size()),pixels.data()));
            return pixels;
        };
        move(72);
        require(app.hover_==Hit{Control::formatChoice,6},"lossless group hover");
        app.click(app.hover_);
        const auto hot=groupPixels();
        move(210);
        require(app.hover_==Hit{Control::formatChoice,7},"FLAC hover");
        const auto idle=groupPixels();
        require(idle!=hot,"leaving a group removes its hover");
        bool crossedGap=false;
        for (int x=292;x<=314;++x) {
            move(float(x));
            crossedGap|=app.hover_.control==Control::panelBody;
            require(groupPixels()==idle,"moving between FLAC and APE must not flash the group");
        }
        require(crossedGap && app.hover_==Hit{Control::formatChoice,8},"cross the gap to APE");
        app.popupKey(VK_LEFT);
        app.popupKey(VK_LEFT);
        require(groupPixels()!=idle,"arrow keys visibly focus the selected group");
        move(293);
        require(groupPixels()==idle,"switching to the mouse clears the keyboard outline in gaps");
        move(72);
        app.click(app.hover_);
        move(293);
    }

    void albumSorting() {
        using enum Control;
        auto& lib=app.lib_;
        auto& album=*lib.active();
        const auto original=album;
        const auto track=lib.current()->path;
        auto& ui=app.ui_;
        app.mouseMove({-1,-1});
        app.click({groupSort,0});
        render(L"album-sort.png",856,584,Panel::commands,Session::defaultTheme);
        require(app.popup_.options.size()==8 && app.popup_.action==Action::sortAlbum &&
                app.popup_.options[0].checked && !app.popup_.descending && !album.manualOrder &&
                album.sorting==TrackSort{SortField::filename} && sortLabel(album.sorting)==L"文件名（字母） · 顺序",
                "album sort menu defaults to ascending alphabetical filenames");
        auto sortChoice=[&](int i,bool desc) {
            return app.hit({ui.panel.right-(desc?36.f:88.f),ui.panel.top+Popup::sortHeader+24+36.f*i});
        };
        require(app.hit({ui.panel.cx(),ui.panel.top+20})==Hit{panelBody},"sort summary is not an action");
        constexpr int randomIndex=static_cast<int>(SortField::random);
        for (int i=0;i<randomIndex;++i)
            require(sortChoice(i,false)==Hit{sortAsc,i} && sortChoice(i,true)==Hit{sortDesc,i},
                    "ordered fields have both directions");
        require(sortChoice(randomIndex,false)==Hit{choice,randomIndex} &&
                sortChoice(randomIndex,true)==Hit{choice,randomIndex},"shuffle has a single action");
        constexpr int tagIndex=static_cast<int>(SortField::album);
        require(app.popup_.options[tagIndex].label==L"专辑名" && sortIcons[tagIndex]==Icon::album,
                "embedded album has a separate label and disc icon");
        album.items[0].setAlbum(L"夜航");
        album.items[1].setAlbum(L"Morning");
        album.items[2].setAlbum(L"");
        album.items[3].setAlbum(L"夜航");
        app.click(sortChoice(tagIndex,false));
        require(album.sorting==TrackSort{SortField::album} && album.items[0].album &&
                *album.items[0].album==L"Morning" && !album.items.back().hasAlbum() &&
                lib.current()->path==track && app.playing(),"embedded album sorts rows without changing playback");
        render(L"album-tag-rows.png",856,584,Panel::none,Session::defaultTheme);
        app.click({groupSort,0});
        render(L"album-tag-sort.png",Layout::minWidth,Layout::minHeight,Panel::commands,Session::defaultTheme);
        require(app.popup_.options[tagIndex].checked && sortLabel(album.sorting)==L"专辑名 · 顺序" &&
                ui.panel.top>=0 && ui.panel.bottom<=ui.height,"highlight embedded album order on the smallest layout");
        app.click(sortChoice(2,true));
        require(album.sorting==TrackSort{SortField::bytes,true} && app.panel_==Panel::none &&
                lib.current()->path==track && app.playing(),"sort menu preserves playback");
        app.click({groupSort,0});
        render(L"album-sort-light.png",728,510,Panel::commands,0);
        require(ui.panel.left>=ui.split && ui.panel.right<=ui.width && ui.panel.bottom<ui.height,
                "sort popup fits the narrow player");
        pressKey(VK_DOWN);
        pressKey(VK_RIGHT);
        pressKey(VK_RETURN);
        require(album.sorting==TrackSort{SortField::filename,true},"keyboard descending filename sort");
        require(lib.move({album.id,0},{album.id,2}).group==album.id && album.manualOrder &&
                album.sorting==TrackSort{SortField::filename,true},"manual edit keeps previous sort icon");
        app.rebuild(false);
        render(L"album-sort-manual.png",856,584,Panel::none,Session::defaultTheme);
        app.click({groupSort,0});
        render(L"album-sort-manual-menu.png",Layout::minWidth,Layout::minHeight,Panel::commands,Session::defaultTheme);
        app.click(sortChoice(randomIndex,true));
        require(album.sorting==TrackSort{SortField::random} && !album.manualOrder &&
                sortLabel(album.sorting)==L"随机" && lib.current()->path==track,"shuffle has no direction");
        render(L"album-shuffled.png",856,584,Panel::none,Session::defaultTheme);
        app.click({groupSort,0});
        render(L"album-sort-random.png",Layout::minWidth,Layout::minHeight,Panel::commands,Session::defaultTheme);
        require(ui.panel.top>=0 && ui.panel.bottom<=ui.height && app.popup_.options[randomIndex].checked,
                "current random sort fits the smallest window");
        pressKey(VK_RIGHT);
        require(!app.popup_.descending && app.popup_.highlight==randomIndex,"random ignores direction keys");
        pressKey(VK_RETURN);
        require(!album.sorting.descending && lib.current()->path==track,"shuffle again by keyboard");
        app.click({groupSort,0});
        app.click(sortChoice(1,false));
        require(album.sorting==TrackSort{SortField::chapter} && !album.manualOrder,
                "choosing numeric order clears the manual mark");
        album=original;
        app.rebuild(false);
    }

    void spectrumControls() {
        using enum Control;
        auto& s=app.lib_.session;
        auto hitCenter=[&](Rect r){return app.hit({r.cx(),r.cy()});};
        auto button=app.ui_[visualizer];
        const auto eq=app.lib_.gains;
        require(s.spectrumBands==16 && app.ui_.spectrumPlot(s.spectrumBands,false).height()==50 &&
                hitCenter(button)==Hit{visualizer} &&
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
        const auto& shapes=app.ui_.spectrumShapes;
        require(hitCenter(shapes.front())==Hit{spectrumShape,0} && hitCenter(shapes.back())==Hit{spectrumShape,1} &&
                shapes.back().right<app.ui_.panelClose.left && shapes.front().bottom<app.ui_.spectrumStyles.front().top,
                "spectrum shape selector fits above the previews");
        const auto levels=app.spectrum_;
        app.click(hitCenter(shapes[1]));
        require(s.flatSpectrum && app.spectrum_.bars==levels.bars && app.spectrum_.peaks==levels.peaks &&
                app.spectrum_.phase==levels.phase,"switching corner style keeps live levels");
        render(L"spectrum-panel-flat.png",856,584,Panel::spectrum,0);
        app.click(hitCenter(shapes[0]));
        require(!s.flatSpectrum,"restore rounded spectrum");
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
        pressKey(VK_LEFT);
        require(s.spectrumBands==31,"single step with arrow key");
        pressKey(VK_ESCAPE);
        spectrumPreview();
        render(L"spectrum-dark.png",728,510,Panel::none,4);
        require(app.ui_[visualizer].right<app.ui_.split && app.ui_[play].bottom<app.ui_.height,
                "narrow window spectrum layout");
        app.click({visualizer});
        const auto presetButton=app.ui_.spectrumChoices[1];
        const auto target=app.hit({presetButton.cx(),presetButton.cy()},true);
        require(app.floating_.window && target==Hit{spectrumPreset,1},"preset in the floating spectrum window");
        app.click(target);
        app.openPanel(Panel::none);
        spectrumPreview();
        const auto prior=app.spectrum_;
        constexpr std::array previews{L"spectrum-flow.png",L"spectrum-fall.png",L"spectrum-classic.png",
                                      L"spectrum-mirror.png",L"spectrum-wave.png",L"spectrum-dots.png"};
        auto pixels=[&](const ComPtr<IWICBitmap>& image) {
            const auto b=app.ui_[visualizer];
            WICRect frame{int(b.left),int(b.top),int(b.width()),int(b.height())};
            std::vector<BYTE> data(4*frame.Width*frame.Height);
            check_hresult(image->CopyPixels(&frame,4*frame.Width,static_cast<UINT>(data.size()),data.data()));
            return data;
        };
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
            const auto rounded=pixels(render(previews[index],856,584,Panel::none,index%2?4:0));
            s.flatSpectrum=true;
            const auto file=L"flat-"+std::wstring(previews[index]);
            require(pixels(render(file.c_str(),856,584,Panel::none,index%2?4:0))!=rounded,
                    "each animation has a distinct square-corner rendering");
            s.flatSpectrum=false;
            app.spectrum_=prior;
        }
        app.selectSpectrumStyle(0);
        render(L"spectrum-panel-narrow.png",728,510,Panel::spectrum,4);
        pressKey(VK_ESCAPE);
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

    void curveEdits() {
        using enum Control;
        auto& ui=app.ui_;
        const auto& bands=app.lib_.gains;
        const auto initial=bands;
        require(initial.mode==EqMode::fittedIir,"default to IIR fitting");
        auto original=initial;
        original.mode=EqMode::cascade;
        auto mouse=[&](UINT message,Point p) {
            app.handle(message,message==WM_LBUTTONUP?0:MK_LBUTTON,
                       MAKELPARAM(std::lround(p.x*app.scale_),std::lround(p.y*app.scale_)));
        };
        auto tap=[&](Rect b) {
            mouse(WM_LBUTTONDOWN,{b.cx(),b.cy()});
            mouse(WM_LBUTTONUP,{b.cx(),b.cy()});
        };
        tap(ui.eqFilterTabs[1]);
        auto fir=initial;
        fir.mode=EqMode::minimumPhaseFir;
        require(bands==fir,"switch to FIR without changing slider settings");
        tap(ui.eqModes[1]);
        require(app.eqCurveMode_ && bands==fir,"the two views share the filter choice");
        render(L"eq-fir.png",856,584,Panel::eq,4);
        tap(ui.eqFilterTabs[2]);
        require(app.eqCurveMode_ && bands==original && app.panel_==Panel::eq,"restore native cascade from the curve view");
        render(L"eq-curve.png",856,584,Panel::eq,4);
        render(L"eq-curve-light.png",856,584,Panel::eq,0);
        const float readoutX=(ui.eqBack.cx()+ui.eqForward.cx())/2;
        for (float y=ui.eqBack.bottom+1;y<ui.eqInterpolationTabs[0].top;y+=4)
            require(app.hit({readoutX,y}).control==panelBody,"the response readout has no editing controls");
        tap(ui.eqInterpolationTabs[1]);
        auto smooth=original;
        smooth.cubicSpline=true;
        require(bands==smooth && !app.eqGesture_,"select cubic interpolation without moving the controls");
        render(L"eq-curve-spline.png",856,584,Panel::eq,4);
        render(L"eq-curve-compact.png",480,Layout::minHeight,Panel::eq,9);
        render(L"eq-curve-narrow.png",Layout::minPlayerWidth,Layout::minHeight,Panel::eq,11);
        require(ui.eqPlot.height()>72 && ui.eqPlot.top>ui.eqForward.bottom && ui.eqForward.right<ui.panel.right &&
                app.hit({ui.eqForward.cx(),ui.eqForward.cy()})==Hit{eqRight},
                "narrow curve view keeps navigation available on the right");
        require(ui.eqInterpolationTabs[0].top>=ui.eqForward.bottom && ui.eqInterpolationTabs[1].bottom<=ui.eqPlot.top,
                "both interpolation choices fit above a narrow plot");
        app.layout();
        tap(ui.eqInterpolationTabs[0]);
        require(bands==original,"linear restores the original curve without resampling");
        const EqPlot preset(ui.eqPlot,bands);
        const EqSystemPlot combined(preset,app.player_.eqSampleRate());
        auto readOnly=[&](std::span<const Point> line,bool closeToGain=false) {
            for (auto p:line) {
                const auto gap=std::abs(p.y-preset.point(preset.frequency(p.x)).y);
                if (closeToGain?(gap<4 || gap>7):gap<13) continue;
                bool nearAnchor=false;
                for (int i=0;i<bands.size();++i)
                    if (std::abs(p.x-preset.x(bands.frequency(i)))<11) nearAnchor=true;
                if (nearAnchor) continue;
                require(app.hit(p).control==panelBody,"system lines have no handles or insertion targets");
                mouse(WM_LBUTTONDOWN,p);
                mouse(WM_MOUSEMOVE,{p.x,p.y+6});
                mouse(WM_LBUTTONUP,{p.x,p.y+6});
                return !app.eqGesture_ && bands==original;
            }
            return false;
        };
        require(readOnly(combined.magnitude) && readOnly(combined.phase),
                "dragging either read-only response preserves the editable bands");
        require(readOnly(combined.magnitude,true) || readOnly(combined.phase,true),
                "clicking a response within the gain hit tolerance does not insert a point");
        const auto start=preset.point(original.frequency(3));
        const Point across{preset.x(800),start.y},down{start.x,preset.y(-6)};
        mouse(WM_LBUTTONDOWN,start);
        mouse(WM_MOUSEMOVE,across);
        auto expected=original;
        require(std::abs(bands.frequency(3)-800)<12 && expected.setFrequency(3,bands.frequency(3)) &&
                bands==expected,"horizontal drag keeps every gain, including the selected one");
        mouse(WM_MOUSEMOVE,down);
        expected=original;
        expected[3]=-6;
        require(bands==expected,"vertical drag changes only the selected slider even with overlapping boosts");
        const EqPlot edited(ui.eqPlot,bands);
        for (int i=0;i<bands.size();++i) {
            const auto point=edited.point(bands.frequency(i));
            require(std::abs(point.y-preset.y(expected[i]))<.001f && app.curveHit(point)==Hit{eqPoint,i},
                    "all handles and hit targets stay at their individual gains");
        }
        mouse(WM_LBUTTONUP,down);
        const auto dragged=bands;
        tap(ui.eqModes[0]);
        app.setBands(original);
        const auto rail=ui.sliders[3];
        const Point slider{rail.cx(),rail.cy()+rail.height()/4};
        mouse(WM_LBUTTONDOWN,slider);
        mouse(WM_LBUTTONUP,slider);
        require(bands==dragged,"the same dB adjustment produces identical curve and slider settings");
        Bands peak{0,4,0};
        require(peak.setFrequencies({100,400,1600}) && app.setBands(peak),"prepare a non-flat interpolation test");
        tap(ui.eqInterpolationTabs[1]);
        const auto middle=ui.sliders[1];
        const Point boost{middle.cx(),EqPlot::gainY(middle,10)};
        mouse(WM_LBUTTONDOWN,{middle.cx(),middle.cy()});
        mouse(WM_MOUSEMOVE,boost);
        peak[1]=10;
        require(!app.eqCurveMode_ && bands.cubicSpline && bands[1]==10 && std::abs(bands.gainAt(200)-6.875)<.001,
                "dragging a slider updates the spline before mouse release");
        mouse(WM_LBUTTONUP,boost);
        render(L"eq-sliders-spline.png",856,584,Panel::eq,4);
        app.layout();
        tap(ui.eqModes[1]);
        require(app.eqCurveMode_ && bands.cubicSpline,"slider interpolation carries over to the curve editor");
        const auto mid=EqPlot(ui.eqPlot,bands).point(200);
        require(app.hit(mid).control==eqInsert,"spline hit test follows the visible line");
        mouse(WM_LBUTTONDOWN,mid);
        mouse(WM_LBUTTONUP,mid);
        require(bands.size()==4 && bands[1]==7 && bands[2]==10 && bands.cubicSpline,
                "new point uses the cubic rather than the linear midpoint");
        pressKey(VK_DELETE);
        tap(ui.eqModes[0]);
        tap(ui.eqCounts[8-Bands::minimum]);
        require(bands[2]==7 && bands.cubicSpline,"changing the band count uses the same spline");
        tap(ui.eqInterpolationTabs[0]);
        tap(ui.eqCounts.front());
        require(bands==peak,"switching interpolation preserves the source of a reversible band-count preview");
        tap(ui.eqCounts[8-Bands::minimum]);
        require(bands[2]==5 && !bands.cubicSpline,"linear interpolation in sliders uses the straight midpoint");
        tap(ui.eqCounts.front());
        tap(ui.eqModes[1]);
        require(app.eqCurveMode_ && !bands.cubicSpline,"linear selection in sliders updates the curve");
        app.setBands({});
        const auto flat=bands;
        const EqPlot plot(ui.eqPlot,bands);
        auto dragToEdge=[&](int index,bool toLeft,int expectedHz) {
            const auto point=plot.point(bands.frequency(index));
            const Point edge{toLeft?ui.eqPlot.left-32:ui.eqPlot.right+32,point.y};
            auto wanted=bands;
            require(wanted.setFrequency(index,expectedHz),"valid frequency limit");
            mouse(WM_LBUTTONDOWN,point);
            mouse(WM_MOUSEMOVE,edge);
            require(app.eqGesture_ && !app.eqGesture_->outside && bands==wanted,"side exit clamps without deletion");
            mouse(WM_LBUTTONUP,edge);
            require(!app.eqGesture_ && bands==wanted,"release beyond a side retains the anchor at its limit");
        };
        dragToEdge(0,true,Bands::minHz);
        dragToEdge(7,false,Bands::maxHz);
        dragToEdge(3,true,201);
        app.setBands(flat);
        dragToEdge(3,false,1249);
        app.setBands(flat);
        const EqSystemPlot neutral(plot,48000);
        for (size_t i=0;i<neutral.phase.size();++i)
            require(neutral.magnitude[i].y==plot.axes.cy() && neutral.phase[i].y==plot.axes.cy(),
                    "flat gain aligns the two read-only zeros with the editable baseline");
        const auto p=plot.point(320);
        require(app.hit(p).control==eqInsert,"click on the gain line between handles to insert");
        const auto width=ui.eqPlot.width();
        mouse(WM_LBUTTONDOWN,p);
        require(app.eqGesture_ && bands.size()==9 && app.eqSelected_==3 && ui.eqPlot.width()==width &&
                bands.frequency(2)==200 && bands.frequency(4)==500,"insert preserves other anchors and the viewport");
        const Point up{plot.x(395),plot.y(5)};
        mouse(WM_MOUSEMOVE,up);
        require(bands[3]==5 && std::abs(bands.frequency(3)-395)<6,"drag updates frequency and gain before release");
        mouse(WM_LBUTTONUP,up);
        require(!app.eqGesture_ && app.eqSelected_==3 && !GetCapture(),"release captures the edited curve");
        const auto boosted=bands;
        render(L"eq-curve-added.png",856,584,Panel::eq,0);
        app.layout();
        auto anchor=[&] {return EqPlot(ui.eqPlot,bands).point(bands.frequency(3));};
        const auto active=anchor();
        require(app.hit(active)==Hit{eqPoint,3},"new anchor remains on the gain curve");
        mouse(WM_LBUTTONDOWN,active);
        const Point outside{ui.eqPlot.cx(),ui.eqPlot.top-15};
        mouse(WM_MOUSEMOVE,outside);
        require(bands==flat && app.eqGesture_ && app.eqGesture_->outside,"drag-out previews removal");
        mouse(WM_MOUSEMOVE,active);
        require(bands==boosted && !app.eqGesture_->outside,"dragging back restores the anchor");
        mouse(WM_MOUSEMOVE,{plot.x(700),plot.y(-5)});
        require(bands.frequency(3)==499 && bands[3]<0,"drag cannot cross neighbouring frequencies");
        pressKey(VK_ESCAPE);
        require(bands==boosted && !app.eqGesture_,"escape cancels the gesture and restores the curve");
        mouse(WM_LBUTTONDOWN,anchor());
        mouse(WM_LBUTTONUP,outside);
        require(bands==flat && !app.eqGesture_,"release above the plot deletes the point");
        app.setBands(boosted);
        mouse(WM_LBUTTONDOWN,anchor());
        mouse(WM_LBUTTONUP,{ui.eqPlot.cx(),ui.eqPlot.bottom+10});
        require(bands==flat && !app.eqGesture_,"release below the plot deletes the point");
        pressKey(VK_INSERT);
        require(bands.size()==9 && bands.frequency(app.eqSelected_)==flat.gapFrequency(),"add in the largest visible gap");
        pressKey(VK_DELETE);
        require(bands==flat,"Delete removes the selected point");
        app.setBands(Bands::flat(12));
        pressKey(VK_INSERT);
        require(bands==Bands::flat(12),"no thirteenth point");
        render(L"eq-curve-12.png",856,584,Panel::eq,11);
        render(L"eq-curve-12-narrow.png",Layout::minPlayerWidth,Layout::minHeight,Panel::eq,11);
        app.layout();
        auto stacked=Bands::flat(12);
        stacked.mode=EqMode::cascade;
        std::fill(stacked.begin(),stacked.end(),12);
        app.setBands(stacked);
        const EqPlot full(ui.eqPlot,bands);
        const EqSystemPlot peaks(full,48000);
        require(peaks.dbRange>12 && peaks.phaseRange>=30 && full.range==12 &&
                std::abs(full.point(1000).y-full.axes.top)<.001f,"only the read-only scales expand for stacked boosts");
        for (const auto& line:{&peaks.magnitude,&peaks.phase})
            for (auto point:*line) require(ui.eqPlot.contains(point),"system traces stay in the plot");
        const EqSystemPlot lowRate(full,32000);
        require(std::abs(lowRate.phase.back().x-full.x(16000))<.001f,
                "the response curves stop at the audio graph Nyquist frequency");
        render(L"eq-curve-stacked.png",856,584,Panel::eq,4);
        app.layout();
        app.setBands(original);
        tap(ui.eqModes[0]);
        require(!app.eqCurveMode_ && bands==original && ui.sliders.size()==8,"back to the same slider curve");
        tap(ui.eqFilterTabs[0]);
        require(bands==initial,"return to fitted IIR with the same controls");
        tap(ui.eqFilterTabs[1]);
        tap(ui.eqChoices[4]);
        auto rock=presets[4].gains;
        rock.mode=EqMode::minimumPhaseFir;
        require(bands==rock,"a built-in preset preserves the selected filter");
        app.setBands(initial);
    }

    void equalizerEdits(const std::filesystem::path& state) {
        auto& lib=app.lib_;
        auto& ui=app.ui_;
        app.statePath_=state;
        require(!std::filesystem::exists(state),"isolated preset file");
        auto clickAt=[&](Rect box,Control expected) {
            auto button=app.hit({box.cx(),box.cy()},app.floating_.window!=nullptr);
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
            const bool floating=app.floating_.window!=nullptr;
            app.pressed_=app.hit({b.cx(),b.cy()},floating);
            require(app.pressed_==Hit{Control::band,bandIndex},"interactive EQ slider");
            app.mouseMove({b.cx(),b.cy()-b.height()*value/24},floating);
            app.pressed_={};
            app.hover_={};
            require(lib.gains[bandIndex]==value,"edit live curve");
        };
        require(ui.sliders.size()==8 && lib.userPresets.empty(),"eight bands and no initial tags");
        for (int i=0;i<8;++i) adjust(i,i-4);
        clickAt(ui.eqChoices[2],Control::eqPreset);
        adjust(3,2);
        adjust(4,4);
        // Route the native EDIT's change notifications and color requests to the player.
        const auto oldUserData=SetWindowLongPtrW(app.window_,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        const auto before=lib.gains;
        const auto label=ui.frequencyBox(2);
        app.mouseMove({label.cx(),label.cy()});
        require(app.hover_==Hit{Control::eqFrequency,2},"hover on the frequency, independent of the slider");
        render(L"eq-frequency-hover.png",856,584,Panel::eq,4);
        clickAt(ui.frequencyBox(2),Control::eqFrequency);
        require(app.editingFrequency() && app.panel_==Panel::eq && app.edit_ && app.editorText()==L"200" &&
                !app.invalidFrequency() && ui.editBox.contains({label.cx(),label.cy()}) && ui.editBox.width()<60,
                "edit a precise frequency in place without a dialog");
        auto inputColor=[&](Color expected) {
            auto dc=CreateCompatibleDC(nullptr);
            SendMessageW(GetParent(app.edit_),WM_CTLCOLOREDIT,reinterpret_cast<WPARAM>(dc),reinterpret_cast<LPARAM>(app.edit_));
            const auto color=GetTextColor(dc);
            DeleteDC(dc);
            return color==RGB(expected>>16,(expected>>8)&255,expected&255);
        };
        for (const auto value:{L"",L"abc",L"200.5",L"-40",L"1k",L"99999999999999999999999",L"80",L"500"}) {
            SetWindowTextW(app.edit_,value);
            require(app.invalidFrequency() && inputColor(app.palette().error()),
                    "invalid inline input immediately turns red");
            app.handle(App::editEnter,0,0);
            require(app.editingFrequency() && lib.gains==before,"invalid Enter preserves the original curve");
        }
        render(L"eq-frequency-invalid.png",856,584,Panel::eq,4);
        SetWindowTextW(app.edit_,L"250");
        require(!app.invalidFrequency() && inputColor(app.palette().ink) && lib.gains.frequency(2)==250,
                "valid input clears the error and previews the edit before commit");
        render(L"eq-frequency-inline.png",856,584,Panel::eq,4);
        app.handle(App::editEsc,0,0);
        require(app.panel_==Panel::eq && lib.gains==before,"cancel restores EQ without committing");
        clickAt(ui.frequencyBox(2),Control::eqFrequency);
        SetWindowTextW(app.edit_,L"240");
        SetWindowTextW(app.edit_,L"2400");
        require(lib.gains.frequency(2)==240 && app.invalidFrequency(),"invalid input never reaches the effect");
        SetFocus(app.window_);
        app.handle(App::editBlur,0,reinterpret_cast<LPARAM>(app.edit_));
        require(!app.edit_ && lib.gains==before,"abandoning invalid input restores the initial setting");
        clickAt(ui.frequencyBox(2),Control::eqFrequency);
        SetWindowTextW(app.edit_,L"250");
        app.handle(App::editEnter,0,0);
        curveEdits();
        SetWindowLongPtrW(app.window_,GWLP_USERDATA,oldUserData);
        require(app.panel_==Panel::eq && lib.gains.frequency(2)==250 && lib.gains[2]==before[2],
                "Enter commits a single centre without changing gain");
        app.changeEqCount(12);
        app.changeEqCount(8);
        require(lib.gains.frequency(2)==250,"reversible band-count preview preserves custom frequency");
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
        lib.defaultAlbum().savedPlayback=PlaybackSettings{1.5,initial,0};
        lib.groups[2].savedPlayback=PlaybackSettings{.75,lib.gains,1};
        lib.selectedPreset=0;
        app.statePath_.clear();
        app.eqClick({Control::eqDelete});
        app.acceptPopup();
        require(app.panel_==Panel::confirm,"failed delete keeps confirmation open");
        app.cancelPopup();
        require(lib.defaultAlbum().savedPlayback->selectedPreset==0 && lib.groups[2].savedPlayback->selectedPreset==1 &&
                lib.selectedPreset==0 && lib.userPresets.size()==2,"failed deletion restores album preset selections");
        app.statePath_=state;
        lib.selectedPreset=1;
        pressKey(VK_F2);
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
        lib.defaultAlbum().savedPlayback->selectedPreset=2;
        lib.groups[2].savedPlayback->selectedPreset=2;
        pressKey(VK_DELETE);
        clickAt(ui.acceptBtn,Control::accept);
        restored.load(state);
        require(app.panel_==Panel::eq && lib.userPresets.size()==2 && !lib.currentPreset() &&
                lib.gains==current && restored.userPresets==lib.userPresets && !restored.currentPreset() &&
                lib.groups.size()==4,"deleting a tag keeps sound and albums intact");
        require(restored.defaultAlbum().savedPlayback==PlaybackSettings{1.5,initial,-1} &&
                restored.groups[2].savedPlayback==PlaybackSettings{.75,stored,-1},
                "deleting a preset detaches it while retaining each album's own draft");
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
        pressKey(VK_DELETE);
        pressKey(VK_RETURN);
        require(app.eqPage_==0 && lib.userPresets.size()==5,"removing final page restores previous tags");
        const auto source=lib.gains;
        const auto graph=lib.session.spectrumBands;
        app.closeFloating();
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
        render(L"eq-frequency-narrow.png",Layout::minPlayerWidth,Layout::minHeight,Panel::eq,0);
        for (int i=0;i<2;++i) {
            const auto b=ui.eqInterpolationTabs[i];
            require(b.top>=ui.eqModes[0].bottom && b.bottom<=ui.eqCounts.front().top &&
                    app.hit({b.cx(),b.cy()})==Hit{Control::eqInterpolation,i},
                    "narrow sliders keep both interpolation choices accessible above the band count");
        }
        for (int i=0;i<12;++i) {
            const auto b=ui.frequencyBox(i);
            require(b.top>ui.sliders[i].bottom && b.bottom<ui.eqChoices.front().top &&
                    app.hit({b.cx(),b.cy()})==Hit{Control::eqFrequency,i},"narrow EQ has distinct editable labels");
        }
        app.layout();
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
        const float scale=app.floating_.window?app.floating_.scale:app.scale_;
        app.handle(WM_LBUTTONDBLCLK,0,MAKELPARAM(std::lround(slider.cx()*scale),
                                                std::lround(slider.cy()*scale)),app.panelHost());
        require(lib.gains[2]==0 && lib.gains[0]==three[0] && lib.currentPreset()->gains==three,
                "double-click resets just the targeted band");
        clickAt(ui.eqChoices[4],Control::eqPreset);
        require(lib.gains==presets[4].gains.resample(3),"built-in adapts to selected size");
        chooseCount(8);
        require(lib.gains==presets[4].gains,"restore full built-in curve");
        lib.groups[2].savedPlayback=PlaybackSettings{1.25,three,6};
        lib.selectedPreset=1;
        app.eqClick({Control::eqDelete});
        app.acceptPopup();
        require(restored.load(state) && restored.groups[2].savedPlayback==PlaybackSettings{1.25,three,5} &&
                restored.userPresets.at(5).name==L"三段","deleting an earlier preset preserves album associations");
        clickAt(ui.eqChoices[0],Control::eqPreset);
        app.statePath_.clear();
        std::filesystem::remove(state);
    }

public:
    ViewTest(HWND hwnd,const WNDCLASSEXW& wc):app(hwnd,{wc.hIconSm,wc.hIcon}) {
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)));
    }
    void libraries(const std::filesystem::path& dir,const std::filesystem::path& temp) {
        using enum Control;
        navidrome::Connection connection;
        require(navidrome::load(dir/L"MyMusic.navidrome",connection) &&
                connection.url==L"http://127.0.0.1:4536","local multi-library fixture");
        SetWindowLongPtrW(app.window_,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        app.statePath_=temp/L"multi.playlist";
        app.playbackConnection_=std::make_shared<navidrome::Connection>(connection);
        app.lib_.volume=0;
        app.lib_.session.directory=dir;
        app.updateRows();
        auto& picker=app.picker_;
        auto wait=[&] {
            const auto deadline=GetTickCount64()+15000;
            while (picker.catalog?picker.catalog->loading:picker.loading) {
                require(GetTickCount64()<deadline,"multi-library timeout");
                app.imports_.deliver();
                Sleep(2);
            }
            require(!picker.catalog || picker.catalog->page.error.empty(),"multi-library catalog");
        };
        auto roots=[&](int destination=0) {
            app.openPicker(destination);
            wait();
            app.click({navOpen});
            wait();
            require(picker.catalog && picker.catalog->page.rows.size()==2,"two independent music folders");
        };
        auto check=[&](int i) {
            app.cursor_={app.ui_.browser.left+16,app.ui_.browser.top+(i+.5f)*Picker::rowHeight};
            const auto hit=app.popupHit(app.cursor_);
            require(hit==Hit{browseEntry,i},"multi-library checkbox hit");
            app.click(hit);
        };
        auto confirm=[&] {
            app.click({accept});
            wait();
            require(!picker.catalog && !app.player_.active(),"collection confirmation without playback");
        };
        auto& lists=app.lib_.groups;
        roots();
        const auto folders=picker.catalog->page.rows;
        check(1);
        check(0);
        require(picker.catalog->selectedCount()==2,"two libraries selected");
        render(L"navidrome-libraries.png",856,604,Panel::picker,Session::defaultTheme);
        confirm();
        require(lists.size()==2 && lists[0].name==folders[0].title && lists[1].name==folders[1].title &&
                lists[0].size()==20 && lists[1].size()==20 && lists[0].items[0].path!=lists[1].items[0].path,
                "each checked library becomes a separate collection in display order");
        for (int i=0;i<2;++i) {
            roots();
            app.click({browseInto,i});
            wait();
            app.click({navSection,2});
            wait();
            require(picker.catalog->page.rows.size()==1,"same artist in both libraries");
            app.click({browseInto,0});
            wait();
            require(picker.catalog->page.rows.size()==1,"artist browser excludes the other library");
            app.popupKey(VK_BACK);
            wait();
            check(0);
            confirm();
            require(lists.size()==size_t(3+i) && lists.back().size()==20 &&
                    lists.back().items[0].path==lists[i].items[0].path,"artist import restricted to its library");
        }
        require(lists[2].name==lists[3].name && lists[2].catalogKey!=lists[3].catalogKey,
                "same artist in different libraries keeps separate collections");
        roots(lists[0].id);
        app.click({navSelect});
        confirm();
        require(lists.size()==4 && lists[0].size()==40 && lists[1].size()==20,
                "both libraries flatten into one existing collection without duplicates");
        app.statePath_.clear();
        SetWindowLongPtrW(app.window_,GWLP_USERDATA,0);
        std::cout<<"Two libraries, shared artist, scoped browsing, separate imports and merge passed\n";
    }
    void collection(const std::filesystem::path& dir,const std::filesystem::path& temp) {
        namespace fs=std::filesystem;
        navidrome::Connection connection;
        require(navidrome::load(dir/L"MyMusic.navidrome",connection) &&
                connection.url==L"http://127.0.0.1:4535","local collection profile");
        SetWindowLongPtrW(app.window_,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        app.statePath_=temp/L"collection.playlist";
        app.playbackConnection_=std::make_shared<navidrome::Connection>(connection);
        app.lib_.volume=0;
        app.lib_.match.enabled=false;
        app.lib_.session.directory=dir/L"music";
        app.lib_.session.showLyrics=true;
        app.updateRows();
        auto until=[&](auto complete,const char* what) {
            const auto limit=GetTickCount64()+20000;
            while (!complete()) {
                require(GetTickCount64()<limit,what);
                app.imports_.deliver();
                MSG msg{};
                while (PeekMessageW(&msg,app.window_,Player::opened,Player::failed,PM_REMOVE)) {
                    if (msg.message==Player::failed && app.player_.accepts(msg.wParam))
                        std::cerr<<"playback failed: "<<std::hex<<unsigned(msg.lParam)<<std::dec<<"\n";
                    DispatchMessageW(&msg);
                }
                require(!app.error_,"playback error");
                Sleep(2);
            }
        };
        auto& picker=app.picker_;
        auto browse=[&](Hit hit) {
            app.click(hit);
            until([&]{return picker.catalog && !picker.catalog->loading;},"collection catalog timeout");
            require(picker.catalog->page.error.empty() && !picker.catalog->page.rows.empty(),"collection page");
        };
        app.openPicker(0);
        until([&]{return !picker.loading;},"local picker timeout");
        browse({Control::navOpen});
        browse({Control::browseInto,0});
        browse({Control::navSection,3});
        require(!picker.catalog->page.more,"use a collection of at most one page");
        size_t files=0,sidecars=0;
        for (const auto& file:fs::recursive_directory_iterator(dir/L"music")) {
            if (!file.is_regular_file()) continue;
            if (isAudio(file.path())) ++files;
            else if (!_wcsicmp(file.path().extension().c_str(),L".lrc")) ++sidecars;
        }
        require(picker.catalog->page.rows.size()==files,"server scan matches local files");
        app.click({Control::navSelect});
        app.click({Control::accept});
        auto group=app.lib_.active();
        require(group && group->size()==int(files) && app.lib_.activeId==app.lib_.defaultId &&
                !group->manualOrder && group->sorting==TrackSort{SortField::filename} &&
                app.player_.active(),"import complete collection and autoplay");
        int longest=-1,other=-1;
        std::vector<int> dsd;
        for (int i=0;i<group->size();++i) {
            auto& song=group->items[i];
            require(song.remote() && song.info.bytes && song.duration>0,"complete remote metadata");
            if (song.path.extension()==L".dsf") dsd.push_back(i);
            else if (song.path.extension()==L".mp3") {
                if (longest<0 || song.duration>group->items[longest].duration) longest=i;
                if (song.info.sampleRate==48000) other=i;
            }
        }
        require(longest>=0 && !dsd.empty(),"MP3 and DSF fixtures");
        auto play=[&](int index,bool synced) {
            const auto before=archives::cacheInfo();
            app.playGroup(group->id,index);
            until([&]{return !app.opening_ && app.player_.state().seconds>.05;},"start muted playback");
            auto state=app.player_.state();
            require(state.gain==0 && state.playing && state.canSeek && state.duration>5,"seekable full song");
            until([&]{return !app.lyricLoading_ && app.g_.showingCover(app.lib_.current()->coverKey());},
                  "current track art and lyrics");
            require(app.lib_.current()==&group->items[index] && app.lyricTrack_==app.lib_.current()->path,
                    "rapid switching keeps the correct metadata");
            if (synced) require(app.lyrics_.timed && app.lyrics_.lines.size()>1 &&
                                app.lyrics_.lines.back().ms>1000,"timed server lyrics in milliseconds");
            const bool large=app.lib_.current()->path.extension()==L".dsf";
            if (large) require(app.lyrics_.lines.empty(),"no stale lyrics on instrumental DSF");
            for (double fraction:{.8,.15}) {
                const double target=state.duration*fraction;
                app.seek(target);
                until([&]{auto now=app.player_.state();
                    return now.playing && now.seconds>target+.08 && now.seconds<target+3;},
                    "resume after forward and backward seek");
            }
            const auto after=archives::cacheInfo();
            const auto size=app.lib_.current()->info.bytes;
            require(after.bytes<=archives::cacheLimit && (!large || after.loaded-before.loaded<size/2),
                    "bounded range reads for large files");
            std::cout<<(large?"DSF":"MP3")<<" bytes="<<size<<" loaded="<<after.loaded-before.loaded
                     <<" seconds="<<state.duration<<" lines="<<app.lyrics_.lines.size()<<std::endl;
        };
        play(longest,true);
        const auto key=app.lib_.current()->coverKey();
        const auto cached=covers::load(app.statePath_,key);
        require(!cached.empty() && cached==app.g_.encoded_,"shared JPEG cache");
        const auto manual=temp/L"test.lrc";
        std::ofstream(manual)<<"[00:01.00]manual\n";
        app.loadLyrics(manual);
        until([&]{return !app.lyricLoading_;},"manual lyrics");
        require(app.lyrics_.source==manual && app.lyrics_.lines.size()==1,"local override");
        const auto local=temp/fs::path(app.lib_.current()->path.filename()).replace_extension(L".lrc");
        std::ofstream(local)<<"[00:02.00]folder\n";
        app.lib_.session.lyricFolders={temp};
        app.loadLyrics(fs::path{});
        until([&]{return !app.lyricLoading_;},"local folder lyrics");
        require(app.lyrics_.source==local,"configured folders precede server lyrics");
        app.lib_.session.lyricFolders.clear();
        app.loadLyrics(fs::path{});
        until([&]{return !app.lyricLoading_;},"automatic lyrics");
        require(app.lyrics_.source.empty() && app.lyrics_.timed,"restore server lyrics");
        app.toggleLyrics();
        require(app.lyrics_.lines.empty() && !app.lyricLoading_,"hidden lyrics cancel the request");
        app.toggleLyrics();
        until([&]{return !app.lyricLoading_;},"reopened lyrics");
        require(app.lyrics_.timed,"opening the lyrics area requests server lyrics");
        if (other>=0 && other!=longest) play(other,false);
        app.playGroup(group->id,longest);
        for (int index:dsd) play(index,false);
        app.stop();
        app.playbackConnection_.reset();
        group->select(longest);
        app.updateCover();
        until([&]{return !app.lyricLoading_ && app.g_.showingCover(key);},"offline cache restore");
        require(app.lyrics_.lines.empty() && app.g_.encoded_==cached,"cached art without reopening stream");
        require(app.lib_.save(app.statePath_),"save isolated collection");
        Library restored;
        require(restored.load(app.statePath_) && restored.current() && restored.current()->coverKey()==key,
                "restore remote art after restart");
        // Audit the whole fixture explicitly, outside the player. Normal
        // browsing must not prefetch audio, lyrics or art for these rows.
        size_t synced=0,images=0;
        std::vector<float> block(PcmReader::blockBytes/sizeof(float));
        for (const auto& song:group->items) {
            if (navidrome::songLyrics(connection,song.path,{}).timed) ++synced;
            if (!navidrome::coverArt(connection,song.path,{}).empty()) ++images;
            auto source=navidrome::openStream(connection,song.path,{});
            require(source.size==song.info.bytes,"original stream size");
            PcmReader reader(song.path,{},source);
            require(reader.read(block,{})>0,"decode first audio block");
            reader.seek(reader.duration()*.8);
            require(reader.read(block,{})>0,"decode after long seek");
        }
        std::cout<<"Collection: "<<files<<" streams, "<<dsd.size()<<" DSF, "<<synced
                 <<" timed lyrics, "<<images<<" images"<<std::endl;
        require(synced>=sidecars && images==files,"collection lyrics and artwork coverage");
        app.playbackConnection_=std::make_shared<navidrome::Connection>(connection);
        const auto destination=app.lib_.create(L"DSD").id;
        ImportFilter formats;
        formats.blocked=ImportFilter::type(L"file.mp3");
        app.lib_.find(destination)->setFormats(formats);
        app.rebuild();
        auto addAll=[&](int target,bool artists) {
            app.openPicker(target);
            until([&]{return !picker.loading;},"open target picker");
            browse({Control::navOpen});
            if (artists) {
                browse({Control::browseInto,0});
                browse({Control::navSection,2});
            }
            const auto rows=picker.catalog->page.rows.size();
            app.click({Control::navSelect});
            require(picker.catalog->selectedCount()==rows,"select entire collection page");
            app.click({Control::accept});
            until([&]{return !picker.catalog || !picker.catalog->loading;},"batch add timed out");
            require(!picker.catalog && !app.player_.active(),"collection import without playback");
            return rows;
        };
        addAll(destination,false);
        const auto* filtered=app.lib_.find(destination);
        require(app.lib_.groups.size()==2 && filtered && filtered->size()==int(dsd.size()) &&
                std::all_of(filtered->items.begin(),filtered->items.end(),[](const auto& t){
                    return t.path.extension()==L".dsf";
                }),"existing destination filters the library's tracks");
        addAll(0,false);
        require(app.lib_.groups.size()==3 && app.lib_.groups.back().size()==int(files) &&
                !app.lib_.groups.back().manualOrder && app.lib_.groups.back().sorting==TrackSort{SortField::filename},
                "a new collection uses the MyMusic filename order");
        const auto artists=addAll(0,true);
        require(app.lib_.groups.size()==3+artists,"one collection per checked artist");
        std::set<fs::path> songs;
        for (size_t i=3;i<app.lib_.groups.size();++i)
            for (const auto& t:app.lib_.groups[i].items) songs.insert(t.path);
        require(songs.size()==files,"selected artists span all fixture tracks");
        std::cout<<"Verified "<<artists<<" artist collections and filtered library merge\n";
        app.statePath_.clear();
        SetWindowLongPtrW(app.window_,GWLP_USERDATA,0);
    }
    void catalog(const std::filesystem::path& dir,bool verifyAll,const std::filesystem::path& isolated) {
        using enum Control;
        using navidrome::Kind;
        auto& picker=app.picker_;
        auto& ui=app.ui_;
        SetWindowLongPtrW(app.window_,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        app.statePath_=dir/L"test.playlist";
        app.lib_.session.directory=dir/L"server";
        app.updateRows();
        app.openPicker(0);
        ULONGLONG applyTime{};
        auto wait=[&] {
            const auto deadline=GetTickCount64()+(picker.catalog && picker.catalog->importing>=0?180000:30000);
            while (picker.catalog?picker.catalog->loading:picker.loading) {
                require(GetTickCount64()<deadline,"catalog timeout");
                const auto start=GetTickCount64();
                app.imports_.deliver();
                if (!picker.catalog) applyTime=GetTickCount64()-start;
                Sleep(2);
            }
            if (picker.catalog && !picker.catalog->page.error.empty())
                throw std::runtime_error(winrt::to_string(picker.catalog->page.error));
        };
        wait();
        const auto local=picker.folder;
        auto shot=[&](const wchar_t* path){render(path,856,604,Panel::picker,Session::defaultTheme);};
        shot(L"navidrome-local.png");
        auto button=app.catalogButton();
        auto target=app.popupHit({button.cx(),button.cy()});
        require(target.control==navOpen,"Navidrome in the add dialog");
        app.click(target);
        wait();
        require(picker.catalog && !picker.catalog->settings,"test profile");
        auto& v=*picker.catalog;
        auto& rows=v.page.rows;
        require(rows.size()==1 && rows.front().target==Kind::albums,"real library root");
        auto checkRow=[&](int i) {
            app.cursor_={ui.browser.left+17,ui.browser.top+(i+.5f)*Picker::rowHeight};
            auto hit=app.popupHit(app.cursor_);
            require(hit==Hit{browseEntry,i},"collection checkbox");
            app.click(hit);
        };
        checkRow(0);
        require(v.selectedCount()==1 && !v.loading,"library checkbox selects without browsing");
        shot(L"navidrome-root.png");
        auto openFirst=[&]{
            const auto kind=picker.catalog->page.rows.front().target;
            const float x=kind==Kind::song?ui.browser.left+88:ui.browser.right-32;
            auto hit=app.popupHit({x,ui.browser.top+14});
            require(hit==Hit{kind==Kind::song?browseEntry:browseInto,0},"first remote entry hit test");
            app.cursor_={x,ui.browser.top+14};
            app.click(hit);
            wait();
        };
        app.popupKey(VK_RETURN);
        wait();
        require(rows.size()==navidrome::pageSize && v.page.more && v.page.total==5000 &&
                rows[0].title==L"专辑 0001","first page of 5,000 albums");
        shot(L"navidrome-albums.png");
        const auto firstRow=app.popupHit({ui.browser.left+97,ui.browser.top+14});
        require(firstRow==Hit{browseEntry,0},"album name selects like a folder");
        app.click(firstRow);
        require(v.selected==std::set<int>{0} && !v.loading && app.lib_.groups.empty(),"single click selects album only");
        app.handle(WM_LBUTTONDBLCLK,MK_LBUTTON,MAKELPARAM(std::lround((ui.browser.left+97)*app.scale_),
            std::lround((ui.browser.top+14)*app.scale_)));
        wait();
        require(v.location.kind==Kind::album && rows.size()==20 && v.selected.empty(),"double-click opens album");
        app.popupKey(VK_BACK);
        wait();
        app.click(firstRow);
        app.popupKey(VK_RETURN);
        wait();
        require(v.location.kind==Kind::album && v.selected.empty(),"Enter opens one album");
        app.popupKey(VK_BACK);
        wait();
        app.click({navPage,2});
        wait();
        require(!v.page.more && rows.back().title==L"专辑 5000","last album page");
        openFirst();
        require(v.location.kind==Kind::album && rows.size()==20,"open an album");
        shot(L"navidrome-album.png");
        app.popupKey(VK_BACK);
        wait();
        require(v.location.offset==4800,"preserve page after navigating back");
        app.click({navSection,2});
        wait();
        require(rows.size()==100 && rows[0].target==Kind::artist,"100 artists");
        checkRow(0);
        checkRow(2);
        require(v.selected==std::set<int>{0,2} && !v.loading,"artist multi-select");
        shot(L"navidrome-artists.png");
        app.handle(WM_LBUTTONDBLCLK,MK_LBUTTON,MAKELPARAM(std::lround((ui.browser.left+97)*app.scale_),
            std::lround((ui.browser.top+14)*app.scale_)));
        wait();
        require(rows.size()==50 && rows.front().target==Kind::album,"artist albums");
        openFirst();
        require(rows.size()==20 && rows.front().target==Kind::song,"artist album songs");
        app.click({navSection,3});
        wait();
        require(rows.size()==navidrome::pageSize && v.page.more && v.page.total==100000,
                "bounded page from 100,000 songs");
        shot(L"navidrome-songs.png");
        app.pickerSelect(3,false,false);
        app.click({navPage,1});
        wait();
        require(v.selected.empty() && v.selectedCount()==1,"keep selection without retaining previous page");
        app.pickerSelect(1,false,true);
        app.click({navPage,-1});
        wait();
        require(v.selected==std::set<int>{3} && v.selectedCount()==2,"restore song check by ID");
        app.click({navClearSelection});
        require(v.selectedCount()==0,"clear all checked pages");
        if (verifyAll) {
            // Only the integration test tracks uniqueness across pages. The player
            // retains one page regardless of the size of the music library.
            std::vector<bool> found(100001);
            int checked=0;
            for (;;) {
                require(rows.size()==navidrome::pageSize,"short song page");
                for (const auto& song:rows) {
                    require(song.title.starts_with(L"曲目 "),"test title");
                    auto n=std::stoi(song.title.substr(3));
                    require(n>0 && n<=100000 && !found[n],"missing or repeated song");
                    found[n]=true;
                    ++checked;
                }
                if (checked%10000==0) std::cout<<"Verified "<<checked<<" tracks"<<std::endl;
                if (!v.page.more) break;
                app.click({navPage,1});
                wait();
            }
            require(checked==100000,"all songs accounted for");
            app.click({navPage,-2});
            wait();
        }
        app.click({navPage,0});
        require(app.edit_,"page editor");
        SetWindowTextW(app.edit_,L"500");
        app.popupKey(VK_RETURN);
        wait();
        require(v.location.offset==99800 && !v.page.more && rows.size()==200,"last song page");
        shot(L"navidrome-last.png");
        app.click({navField,CatalogView::search});
        SetWindowTextW(app.edit_,L"100000");
        app.popupKey(VK_RETURN);
        wait();
        require(rows.size()==1 && rows.front().title==L"曲目 100000","server-side search");
        shot(L"navidrome-search.png");
        openFirst();
        require(!app.player_.active() && app.lib_.groups.empty() && app.panel_==Panel::picker,
                "selecting a row alone does not import or play");
        app.click({navSection,3});
        app.click({navSection,1});
        wait();
        require(v.page.total==5000 && rows[0].target==Kind::album,"superseded page discarded");
        app.click({navSettings});
        shot(L"navidrome-connection.png");
        app.click({navField,CatalogView::secret});
        require(app.edit_ && (GetWindowLongPtrW(app.edit_,GWL_STYLE)&ES_PASSWORD),"password is masked");
        app.popupKey(VK_ESCAPE);
        // Exercise opt-out on a disposable copy, never on the supplied server profile.
        app.statePath_=isolated/L"unused.playlist";
        require(navidrome::save(app.catalogProfile(),v.connection),"test profile copy");
        app.click({navRemember});
        app.click({navConnect});
        wait();
        require(!v.settings && !v.saved && !std::filesystem::exists(app.catalogProfile()),
                "remember opt-out removes only the previous saved connection");
        const auto connection=v.connection;
        app.click({navLocal});
        require(!picker.catalog && picker.folder==local && !app.lib_.groups.size(),"local directory restored");
        app.openPanel(Panel::none);
        app.lib_.volume=0;
        auto albumList=[&](int destination=0) {
            app.openPicker(destination);
            wait();
            app.click({navOpen});
            wait();
            openFirst();
            require(picker.catalog->page.rows.front().target==Kind::album,"album browser");
        };
        auto firstAlbum=[&](int destination=0) {
            albumList(destination);
            openFirst();
            require(picker.catalog->page.rows.size()==20,"first album tracks");
        };
        firstAlbum();
        const auto entry=picker.catalog->page.rows.front();
        const auto path=navidrome::reference(navidrome::origin(connection),entry);
        require(entry.suffix==L"mp3" && entry.size>0 && entry.sampleRate==22050 &&
                navidrome::validReference(path),"raw stream ID and metadata");
        {
            const auto source=navidrome::openStream(connection,path,{});
            require(source.size==entry.size,"real Navidrome original size");
            PcmReader audio(path,{},source);
            std::vector<float> block(PcmReader::blockBytes/sizeof(float));
            require(audio.rate()==22050 && audio.read(block,{})>0,"decode remote MP3");
            audio.seek(.5);
            require(audio.read(block,{})>0,"seek and decode from remote MP3");
        }
        const auto albumHit=app.popupHit({ui.currentBtn.cx(),ui.currentBtn.cy()});
        require(albumHit==Hit{browseCurrent},"current album button hit");
        app.click(albumHit);
        require(app.panel_==Panel::none && !app.player_.active() && app.lib_.groups.size()==1 &&
                app.lib_.groups.front().size()==20 && app.lib_.groups.front().items[0].path==path &&
                app.lib_.groups.front().items[19].displayName()==L"曲目 000020","whole album, no autoplay");
        const auto album=app.lib_.groups.front().id;
        albumList();
        app.click({browseEntry,0});
        app.click({accept});
        wait();
        require(app.lib_.groups.size()==1 && app.lib_.groups.front().size()==20,"same album import deduplicated");
        auto playing=[&] {
            const auto until=GetTickCount64()+15000;
            while (app.opening_ && GetTickCount64()<until) {
                MSG msg{};
                while (PeekMessageW(&msg,app.window_,Player::opened,Player::failed,PM_REMOVE)) {
                    if (msg.message==Player::failed)
                        std::cerr<<"playback failed: "<<std::hex<<unsigned(msg.lParam)<<std::dec<<"\n";
                    DispatchMessageW(&msg);
                }
                Sleep(2);
            }
            const auto state=app.player_.state();
            require(!app.opening_ && !app.error_ && state.playing && state.canSeek && state.duration>.5,
                    "automatic playback of selected song");
            app.seek(.5);
            require(app.playback_.seconds==.5,"remote player seek");
        };
        firstAlbum();
        openFirst();
        app.notice_.clear();
        shot(L"navidrome-selected.png");
        const auto songHit=app.popupHit({ui.acceptBtn.cx(),ui.acceptBtn.cy()});
        require(songHit==Hit{accept},"shared confirm selection button");
        app.click(songHit);
        playing();
        require(app.lib_.groups.size()==2 && app.lib_.activeId==app.lib_.defaultId &&
                app.lib_.current()->path==path && app.lib_.current()->info.bytes==entry.size,
                "song added to default album, separate from whole album");
        app.stop();
        firstAlbum(album);
        app.click({browseEntry,4});
        app.popupKey(VK_RETURN);
        playing();
        require(app.lib_.activeId==album && app.lib_.active()->size()==20 && app.lib_.active()->current==4,
                "target album duplicate starts existing track");
        app.step(1);
        playing();
        require(app.lib_.active()->current==5,"next remote song");
        app.step(-1);
        playing();
        require(app.lib_.active()->current==4,"previous remote song");
        app.stop();
        firstAlbum(album);
        shot(L"navidrome-target.png");
        app.click({browseEntry,2});
        app.handle(WM_LBUTTONDBLCLK,MK_LBUTTON,MAKELPARAM(std::lround((ui.browser.left+115)*app.scale_),
            std::lround((ui.browser.top+Picker::rowHeight*2.5f)*app.scale_)));
        playing();
        require(app.lib_.active()->current==2,"double click remote song");
        app.stop();
        firstAlbum(app.lib_.defaultId);
        app.click({navSelect});
        app.click({accept});
        playing();
        require(app.lib_.active()->size()==20 && app.lib_.current()->path==path,"select page with duplicates");
        app.stop();
        require(app.lib_.save(app.statePath_),"save remote album references");
        Library restored;
        require(restored.load(app.statePath_) && restored.groups.size()==2 && restored.current() &&
                restored.current()->displayName()==entry.title && restored.current()->remote() &&
                restored.current()->path==path && restored.current()->access==TrackAccess::cacheOnly,
                "reopen playlist with remote title and account");
        app.playbackConnection_.reset();
        app.openCurrent(true);
        require(app.error_ && !app.player_.active(),"forgotten connection cannot play");
        require(navidrome::save(app.catalogProfile(),connection),"save isolated profile for reconnect");
        app.playGroup(album,1);
        playing();
        app.stop();
        albumList();
        checkRow(1);
        checkRow(2);
        app.click({accept});
        require(picker.catalog && picker.catalog->importing==0,"album batch requested");
        app.click({cancel});
        albumList();
        require(app.lib_.groups.size()==2,"cancelled batch cannot add albums to another picker");
        checkRow(1);
        checkRow(2);
        const auto validId=picker.catalog->page.rows[2].id;
        picker.catalog->page.rows[2].id=L"absent-test-album";
        app.click({accept});
        wait();
        require(picker.catalog && !picker.catalog->notice.empty() && picker.catalog->selected.size()==2 &&
                app.lib_.groups.size()==2,"failed second lookup retains selection and imports nothing");
        picker.catalog->page.rows[2].id=validId;
        checkRow(2);
        checkRow(2);
        app.notice_.clear();
        shot(L"navidrome-multiple.png");
        app.popupKey(VK_RETURN);
        wait();
        require(!picker.catalog && app.lib_.groups.size()==4 && app.lib_.groups[2].name==L"专辑 0002" &&
                app.lib_.groups[3].name==L"专辑 0003" && app.lib_.groups[2].size()==20 &&
                app.lib_.groups[3].size()==20 && !app.player_.active(),"separate albums with no autoplay");
        albumList(album);
        checkRow(2);
        checkRow(1);
        app.click({accept});
        wait();
        require(!picker.catalog && app.lib_.groups.size()==4 && app.lib_.find(album)->size()==60 &&
                app.lib_.find(album)->items[20].displayName()==L"曲目 000021" &&
                app.lib_.find(album)->items[59].displayName()==L"曲目 000060" && !app.player_.active(),
                "merge into destination in catalog order with no autoplay");
        albumList();
        checkRow(3);
        app.click({navPage,1});
        wait();
        checkRow(0);
        app.click({navPage,-1});
        wait();
        require(picker.catalog->selected==std::set<int>{3} && picker.catalog->selectedCount()==2,
                "selection preserved on round trip between album pages");
        app.notice_.clear();
        shot(L"navidrome-across-pages.png");
        app.click({accept});
        wait();
        require(!picker.catalog && app.lib_.groups.size()==6 && app.lib_.groups[4].name==L"专辑 0004" &&
                app.lib_.groups[5].name==L"专辑 0201" && !app.player_.active(),"one confirmation imports both pages");
        if (verifyAll) {
            albumList();
            app.click({navPage,2});
            wait();
            {
                TestKeyboard ctrl(MOD_CONTROL);
                app.popupKey('A');
            }
            require(picker.catalog->selectedCount()==navidrome::pageSize,"select only the last album page");
            const auto start=GetTickCount64();
            app.click({accept});
            wait();
            require(!picker.catalog && app.lib_.groups.size()==206 && !app.player_.active(),
                    "whole page imports 200 albums without playing");
            for (int i=0;i<200;++i) {
                const auto& group=app.lib_.groups[6+i];
                require(group.name==L"专辑 "+std::to_wstring(4801+i) && group.size()==20 &&
                        group.items.front().displayName()==std::format(L"曲目 {:06}",96001+20*i),
                        "batch album order, track count and first title");
            }
            std::cout<<"Imported 200 albums / 4000 songs in "<<GetTickCount64()-start<<" ms\n";
        }
        auto artistList=[&](int destination=0) {
            albumList(destination);
            app.click({navSection,2});
            wait();
            checkRow(1);
            checkRow(0);
        };
        const auto before=app.lib_.groups.size();
        artistList();
        auto& selectedArtists=picker.catalog->page.rows;
        const auto secondId=selectedArtists[1].id;
        selectedArtists[1].id=L"absent-test-artist";
        app.click({accept});
        wait();
        require(picker.catalog && !picker.catalog->notice.empty() && picker.catalog->selectedCount()==2 &&
                app.lib_.groups.size()==before,"bad second artist leaves both selections and no partial result");
        selectedArtists[1].id=secondId;
        app.popupKey(VK_RETURN);
        wait();
        require(!picker.catalog && app.lib_.groups.size()==before+2 && !app.player_.active(),
                "two checked artists create two collections without playback");
        for (size_t i=0;i<2;++i) {
            const auto& list=app.lib_.groups[before+i];
            require(list.name==std::format(L"歌手 {:03}",i+1) && list.size()==1000 && !list.catalogKey.empty() &&
                    std::all_of(list.items.begin(),list.items.end(),[&](const Track& t) {
                        return t.artist==list.name && t.hasAlbum() && t.remote();
                    }),"each artist keeps tracks and tags from all 50 albums in its own collection");
        }
        const int artistId=app.lib_.groups[before].id;
        app.lib_.groups[before].name=L"本地改名";
        require(app.lib_.save(app.statePath_),"save named collection identities");
        Library saved;
        require(saved.load(app.statePath_) && saved.groups[before].catalogKey==app.lib_.groups[before].catalogKey,
                "collection identity survives playlist reload");
        artistList();
        app.click({accept});
        wait();
        require(!picker.catalog && app.lib_.groups.size()==before+2 && app.lib_.find(artistId)->size()==1000 &&
                app.lib_.find(artistId)->name==L"本地改名","reimport reuses the renamed artist");
        artistList(artistId);
        app.notice_.clear();
        shot(L"navidrome-artist-target.png");
        app.click({accept});
        wait();
        require(!picker.catalog && app.lib_.groups.size()==before+2 && app.lib_.find(artistId)->size()==2000 &&
                app.lib_.groups[before+1].size()==1000 && !app.player_.active(),
                "two artists flatten into the destination as deduplicated individual tracks");
        auto checkLibrary=[&] {
            app.openPicker(0);
            wait();
            app.click({navOpen});
            wait();
            require(picker.catalog && picker.catalog->location.kind==Kind::libraries,"library picker");
            checkRow(0);
            app.click({accept});
        };
        checkLibrary();
        require(picker.catalog && picker.catalog->importing==0,"start whole library");
        app.popupKey(VK_ESCAPE);
        require(!picker.catalog && app.lib_.groups.size()==before+2,"cancel whole library before applying");
        if (verifyAll) {
            const auto start=GetTickCount64();
            checkLibrary();
            wait();
            require(!picker.catalog && app.lib_.groups.size()==before+3 && !app.player_.active(),
                    "one library creates exactly one additional collection");
            const auto& imported=app.lib_.groups.back();
            require(imported.name==L"Music Library" && imported.size()==100000 &&
                    !imported.manualOrder && imported.sorting==TrackSort{SortField::filename} &&
                    imported.items.front().displayName()==L"曲目 000001" &&
                    imported.items.back().displayName()==L"曲目 100000","complete paged library in filename order");
            std::cout<<"Whole library: 5000 albums / 100000 songs in one collection in "
                     <<GetTickCount64()-start<<" ms; final UI update "<<applyTime<<" ms\n";
        }
        app.statePath_.clear();
        SetWindowLongPtrW(app.window_,GWLP_USERDATA,0);
        std::cout<<"Live Navidrome: 100 artists, 5000 albums, 100000 songs. Page 500, search, album/song "
                   "import, multiselect, cancellation, rollback, merge, deduplication, raw MP3 decoding, player, seek and reconnect passed.\n";
    }
    void run(const std::filesystem::path& file) {
        require(!app.palette().dark() && std::wstring_view(app.palette().name)==L"湖水蓝" &&
                app.lib_.session.spectrumStyle==spectrum::Style::mirror,"lake blue and mirrored spectrum on first use");
        // Use an invisible top-level test window so sizing and pinning go through
        // the same non-client handling as the real application.
        app.statePath_.clear();
        HWND hwnd=app.window_;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&app));
        const int dpi=GetDpiForWindow(hwnd);
        SetWindowPos(hwnd,nullptr,0,0,MulDiv(856,dpi,96),MulDiv(584,dpi,96),SWP_FRAMECHANGED|SWP_NOZORDER|SWP_NOACTIVATE);
        auto dimensions=[hwnd] {
            RECT r{};
            GetClientRect(hwnd,&r);
            return std::pair{r.right,r.bottom};
        };
        auto normal=dimensions();
        RECT bounds{};
        GetWindowRect(hwnd,&bounds);
        require(normal.second==bounds.bottom-bounds.top,"no duplicate system caption");
        app.click({Control::appearance});
        require(app.palette().dark() && std::wstring_view(app.palette().name)==L"石墨黑","first dark theme is graphite");
        app.click({Control::appearance});
        require(app.lib_.theme==Session::defaultTheme,"return to lake blue after switching back to light mode");
        minimizeWindow();
        spectrumWindowControls();
        floatingPanels();
        app.click({Control::pin});
        require((GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0,"pin window");
        app.click({Control::mini});
        auto compact=dimensions();
        require(compact.first<normal.first && compact.second<normal.second && app.mini_,"enter mini");
        minimizeWindow();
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
        ShowWindow(hwnd,SW_HIDE);
        playlistSearch();
        app.selectTheme(9);
        checkWindowIcons();
        const auto generated=app.icons_;
        for (int slot:{ICON_SMALL,ICON_BIG}) SendMessageW(hwnd,WM_SETICON,slot,0);
        SendMessageW(hwnd,RegisterWindowMessageW(L"TaskbarButtonCreated"),0,0);
        require(app.icons_==generated,"recreating taskbar reuses current icons");
        checkWindowIcons();
        app.selectTheme(Session::defaultTheme);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        checkThemedCovers(render(L"empty.png",856,584,Panel::none,Session::defaultTheme));
        auto idle=app.ui_[Control::visualizer];
        require(app.hit({idle.cx(),idle.cy()})==Hit{Control::visualizer},"idle spectrum can be opened");
        auto& lib=app.lib_;
        auto& music=lib.create(L"夜航 · 纯音乐");
        const int sample=music.append({file,L"夏日来信.mp3",L"Midnight Waves.m4a",L"雨落山间.flac"});
        music.select(sample);
        lib.activeId=music.id;
        app.requestDetails(music.id,sample);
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
            item.setAlbum(L"夏日漫游");
            item.duration=188;
            item.info={8048576,320000,44100,2,16};
        }
        track->title=L"风吹过的夏天";
        track->info={32800000,1067000,48000,2,24};
        track->path=L"风吹过的夏天.flac";
        auto& voice=lib.create(L"播客与有声书");
        voice.expanded=false;
        voice.append({L"第二章.wav",L"好久不见.mp3"});
        lib.create(L"新专辑");
        lib.targetId=lib.activeId;
        app.playback_={52,188,1.0,true,true};
        spectrumPreview();
        app.rebuild(false);
        const auto oldArtist=lib.current()->artist;
        const auto oldAlbum=lib.current()->album;
        lib.current()->artist=L"旅行日记与蓝色海岸乐队特别合作";
        lib.current()->setAlbum(L"夏日漫游 · 海边音乐会现场录音");
        checkFilenameFont(render(L"compact-tags.png",Layout::minWidth,Layout::minHeight,Panel::none,2));
        require(app.g_.artistLabel_.layout->GetMaxWidth()<app.g_.artistLabel_.width &&
                app.g_.albumLabel_.layout->GetMaxWidth()<app.g_.albumLabel_.width,
                "long artist and album share the narrow pane");
        lib.current()->artist=oldArtist;
        lib.current()->album=oldAlbum;
        playlistDisplay();
        playlistLayout();
        spectrumSpacing();
        playerSpacing();
        lyricLayout();
        lyricControls(file);
        checkFilenameFont(render(L"collections.png"));
        albumSorting();
        render(L"collections.png");
        require(app.rows_.size()==7,"visible tracks");
        spectrumControls();
        require(app.hit({85,29})==Hit{Control::about} && app.hit({37,29})==Hit{Control::about},
                "logo and app name open About");
        app.click(app.hit({85,29}));
        require(app.panel_==Panel::about,"about panel");
        lib.session.expanded.width=856;
        render(L"compact-about.png",Layout::minPlayerWidth,Layout::minHeight,Panel::about);
        lib.session.expanded={};
        render(L"about.png",856,584,Panel::about,0);
        auto aboutHit=[&](Rect r){return app.hit({r.cx(),r.cy()});};
        require(!app.update_ && aboutHit(app.ui_.aboutLinks[0])==Hit{Control::projectLink,0} &&
                aboutHit(app.ui_.aboutLinks[1])==Hit{Control::projectLink,1} &&
                app.ui_.panel.height()<=220 && app.ui_.panel.width()<=270 &&
                aboutHit(app.ui_.updateBtn)==Hit{Control::checkUpdate},"explicit About actions, no automatic request");
        app.update_=std::make_shared<updates::Check>();
        render(L"about-checking.png",728,510,Panel::about,4);
        auto pending=app.update_;
        app.click({Control::checkUpdate});
        require(app.update_==pending && app.playing(),"do not start two update requests");
        app.update_->result=updates::Release{updates::Host::github,L"1.3.1",true};
        app.update_->status=updates::Status::newer;
        render(L"about-dark.png",728,510,Panel::about,4);
        require(aboutHit(app.ui_.updateBtn)==Hit{Control::checkUpdate} &&
                aboutHit(app.ui_.aboutLinks[0])==Hit{Control::projectLink,0} &&
                aboutHit(app.ui_.aboutLinks[1])==Hit{Control::projectLink,1},
                "version result never changes the check action into a link");
        app.update_->status=updates::Status::failed;
        render(L"about-retry.png",728,510,Panel::about,0);
        app.update_.reset();
        pressKey(VK_ESCAPE);
        require(app.panel_==Panel::none && app.playing(),"about leaves playback alone");
        render(L"collections.png");
        auto volume=app.ui_[Control::sound],play=app.ui_[Control::play];
        require(volume.cy()==play.cy() && volume.left>app.ui_[Control::next].right &&
                app.hit({volume.cx(),volume.cy()}).control==Control::sound,"rightmost inline volume");
        auto row=app.ui_.row(0,0);
        float actionLeft=row.right-134;
        for (auto id:{Control::groupPlay,Control::groupAdd,Control::groupSort,Control::groupMore}) {
            const auto b=app.ui_.groupButton(id,0,0);
            require(b.width()==32 && b.left==actionLeft &&
                    app.hit({b.left+1,b.cy()})==Hit{id,0} && app.hit({b.right-1,b.cy()})==Hit{id,0},
                    "compact album actions keep distinct hit areas");
            actionLeft=b.right;
        }
        auto checkListButtons=[&] {
            float previous=app.ui_.list.left;
            for (auto id:{Control::search,Control::add,Control::newGroup,Control::clearAll}) {
                const auto b=app.ui_[id];
                require(b.width()==36 && b.height()==36 && b.cy()==app.ui_.headerY &&
                        b.left>=previous+8 && b.bottom<app.ui_.list.top &&
                        app.hit({b.cx(),b.cy()})==Hit{id},"playlist buttons aligned and independently clickable");
                previous=b.right;
            }
        };
        checkListButtons();
        render(L"playlist-actions-dark.png",856,584,Panel::none,Session::defaultDarkTheme);
        checkListButtons();
        render(L"playlist-actions-light.png",728,510,Panel::none,0);
        checkListButtons();
        render(L"compact-spectrum.png",Layout::minWidth,Layout::minHeight,Panel::spectrum);
        require(app.ui_.panel.left>=app.ui_.split && app.ui_.panel.right<=app.ui_.width,
                "narrow spectrum popup stays in the right pane");
        auto minimum=render(L"compact-min.png",Layout::minWidth,Layout::minHeight,Panel::none,Session::defaultTheme);
        checkPlayerControls();
        const auto header=app.ui_.row(0,0);
        require(app.hit({header.cx(),header.cy()})==Hit{Control::group,0},"narrow album header remains draggable");
        for (auto c:{Control::search,Control::add,Control::newGroup,Control::clearAll}) {
            auto b=app.ui_[c];
            require(b.left>app.ui_.split && b.bottom<app.ui_.list.top &&
                    app.hit({b.cx(),b.cy()})==Hit{c},"narrow playlist header actions");
        }
        for (auto c:{Control::groupPlay,Control::groupAdd,Control::groupSort,Control::groupMore}) {
            auto b=app.ui_.groupButton(c,0,0);
            require(b.top>header.cy() && b.height()>=24 && b.bottom<=app.ui_.row(1,0).top &&
                    app.hit({b.cx(),header.cy()})==Hit{Control::group,0} &&
                    app.hit({b.cx(),b.cy()})==Hit{c,0} && app.hit({b.cx(),b.bottom-1})==Hit{c,0},
                    "compact album actions keep their hit areas between the title and the next song");
        }
        checkPlayingMark(minimum);
        checkClockRepaint(minimum);
        render(L"collections.png");
        auto speed=app.ui_[Control::speed],seek=app.ui_[Control::seek];
        require(speed.left>seek.right && speed.cy()==seek.cy() &&
                app.hit({speed.cx(),speed.cy()}).control==Control::speed,"speed next to seek");
        auto day=app.ui_[Control::appearance];
        require(day.left>app.ui_[Control::theme].right &&
                app.hit({day.cx(),day.cy()}).control==Control::appearance,"appearance button");
        app.click({Control::group,0});
        require(app.rows_.size()==3 && app.playing() && lib.current(),"collapse without switching");
        app.click({Control::group,0});
        lib.defaultAlbum().append({L"星空下的散步.mp3",L"咖啡馆现场.wav"});
        for (auto& song:lib.defaultAlbum().items) {
            song.cached=true;
            song.artist=L"城市日记";
            song.duration=212;
            song.info={9250000,320000,44100,2,16};
        }
        app.rebuild(false);
        const int source=app.rowIndex({lib.defaultId,0});
        const int playingHeader=app.rowIndex({lib.activeId});
        require(app.rows_.front()==Row{lib.defaultId} && app.rows_[source-1]==Row{lib.defaultId} &&
                app.rows_[source+1]==Row{lib.defaultId,1} && playingHeader==source+2,
                "the default album stays with its children in saved order");
        render(L"mixed-list.png",856,622);
        const auto src=app.ui_.row(source,0),dest=app.ui_.row(playingHeader,0);
        app.mouseMove({src.left+90,src.cy()});
        render(L"drag-hint.png",856,622);
        app.pressed_={Control::row,source};
        app.drag_.origin={src.left+90,src.cy()};
        app.mouseMove({dest.left+100,dest.cy()});
        require(app.drag_.active() && app.drag_.target.header==playingHeader,"drop songs onto the active album");
        checkListRepaint(render(L"drag-target.png",856,622));
        auto target=app.ui_.row(playingHeader+1,0);
        app.mouseMove({target.left+90,target.bottom-8});
        require(app.drag_.target.slot.group==lib.activeId && app.drag_.target.slot.index==1,
                "insert after a song");
        render(L"drag-insert.png",856,622);
        pressKey(VK_ESCAPE);
        require(!app.drag_.active() && lib.defaultAlbum().size()==2,"cancel drag before release");
        // Folding the two expanded albums above the last header removes six
        // rows. Dragging to the top must not leave their height above row 0.
        render(L"album-before-drag.png",856,622);
        const int lastHeader=app.rowIndex({lib.groups.back().id});
        const auto lastAlbum=app.ui_.row(lastHeader,app.scroll_);
        app.drag_.origin={lastAlbum.left+90,lastAlbum.cy()};
        app.pressed_=app.hit(app.drag_.origin);
        require(app.pressed_==Hit{Control::group,lastHeader},"lower album is visible before dragging");
        app.mouseMove({app.drag_.origin.x,app.drag_.origin.y-8});
        app.mouseMove({app.ui_.list.cx(),app.ui_.list.top+3});
        render(L"album-drag-top.png",856,622);
        require(app.drag_.active() && app.rows_==lib.rows(true) &&
                app.ui_.row(0,app.scroll_).top==app.ui_.list.top && app.maxScroll()==0 &&
                app.drag_.target.slot.index==0 && app.drag_.target.line<=app.ui_.list.top,
                "folded albums and their first insertion line stay at the top without a blank gap");
        pressKey(VK_ESCAPE);
        require(app.rows_==lib.rows() && app.scroll_==0,"cancel restores expanded albums without a gap");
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
        equalizerEdits(file.native()+L".eq.playlist");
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
        const auto pitch=app.ui_.checkBox;
        app.mouseMove({app.ui_.panel.cx(),pitch.cy()});
        require(app.hover_==Hit{Control::panelBody},"blank space after the pitch label has no hover effect");
        app.mouseMove({pitch.left+42,pitch.cy()});
        require(app.hover_==Hit{Control::keepPitch},"hover on the pitch label");
        app.click(app.hover_);
        require(!lib.keepPitch,"toggle pitch from its label");
        render(L"speed-pitch.png",856,640,Panel::rate,Session::defaultTheme);
        app.hover_={};
        app.click({Control::keepPitch});
        render(L"themes.png",856,584,Panel::colors,3);
        require(std::size(themes)==16 && std::count_if(std::begin(themes),std::end(themes),
                [](const Theme& t){return t.dark();})==8,"eight light and eight dark themes");
        require(app.ui_.panel.width()<=500 && app.ui_.panel.height()<=292,"compact theme panel");
        for (int i=0;i<static_cast<int>(std::size(themes));++i) {
            auto tile=app.ui_.colors[i];
            require((tile.cy()>app.ui_.themeHeadings[1])==themes[i].dark() &&
                    app.hit({tile.cx(),tile.cy()})==Hit{Control::color,i},"grouped theme choices");
            app.click({Control::color,i});
            checkWindowIcons();
        }
        app.click({Control::appearance});
        app.click({Control::appearance});
        require(lib.theme==15,"last new dark theme remembered");
        app.click({Control::color,2});
        app.click({Control::color,11});
        app.click({Control::appearance});
        require(lib.theme==2,"switch to previous light theme");
        checkWindowIcons();
        app.click({Control::appearance});
        require(lib.theme==11,"switch to previous dark theme");
        checkWindowIcons();
        render(L"themes-dark.png",728,510,Panel::colors,11);
        app.openFonts();
        render(L"fonts-dark.png",856,640,Panel::fonts,11);
        render(L"fonts-light.png",856,640,Panel::fonts,0);
        UiFonts fonts;
        fonts.names={L"MyMusic Test Missing Family",L"Georgia"};
        app.g_.setFonts(fonts);
        require(app.g_.uiFonts().names[0].empty() && app.g_.uiFonts().names[1]==L"Georgia",
                "a missing family falls back for just one script");
        app.applyFonts(fonts);
        render(L"fonts-custom.png",856,640,Panel::none,11);
        auto& g=app.g_;
        g.target_->BeginDraw();
        g.trackTags({0,40,400,80},L"中文 Artist",L"Album 专辑",14,0xffffff);
        g.lyricText(L"第一句 Music",{0,90,400,130},24,0xffffff,0xccaa00,{0,3,.5f});
        check_hresult(g.target_->EndDraw());
        auto checkFace=[&](IDWriteTextLayout* layout,int chinese,int english) {
            wchar_t c[256]{},e[256]{};
            check_hresult(layout->GetFontFamilyName(chinese,c,256));
            check_hresult(layout->GetFontFamilyName(english,e,256));
            require(std::wstring_view(c)==UiFonts::defaults[0] && std::wstring_view(e)==L"Georgia",
                    "mixed lyric and track labels use the current UI fonts");
        };
        checkFace(g.artistLabel_.layout.Get(),0,3);
        checkFace(g.albumLabel_.layout.Get(),6,0);
        checkFace(g.currentLyric().layout.Get(),0,4);
        app.applyFonts({});
        require(!g.lyricRuns_[0].layout && !g.lyricRuns_[1].layout && !g.artistLabel_.layout && !g.albumLabel_.layout,
                "a font change discards cached lyric and tag widths");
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
        auto savedAlbum=lib.current()->album;
        lib.current()->setAlbum(L"夜航 · 夏日现场");
        lib.current()->title=L"旅行日记 · 夏天";
        lib.current()->path=L"C:\\音乐\\旅行日记\\风吹过的夏天.flac";
        app.showDetails({lib.activeId,lib.active()->current});
        lib.session.expanded.width=856;
        render(L"compact-info.png",Layout::minPlayerWidth,Layout::minHeight,Panel::info,Session::defaultTheme);
        require(app.info_.text.ends_with(lib.current()->path.native()) &&
                app.ui_.cancelBtn.width()==0 && app.info_.lines.back().layout->GetWordWrapping()==DWRITE_WORD_WRAPPING_WRAP,
                "compact info wraps the path without adding a second action");
        lib.session.expanded={};
        render(L"track-info.png",856,584,Panel::info,0);
        auto& info=app.info_;
        require(app.ui_.panel.width()<=312 && app.ui_.panel.height()<=312 &&
                info.lines.back().bounds.left==info.lines.front().bounds.left &&
                info.lines.back().ink==info.lines[info.lines.size()-2].ink,"file path follows the other plain text rows");
        const auto& nameLine=info.lines.front();
        auto atCharacter=[&](const InfoText::Line& row,UINT32 position) {
            DWRITE_HIT_TEST_METRICS box{};
            float x{},y{};
            check_hresult(row.layout->HitTestTextPosition(position,FALSE,&x,&y,&box));
            return Point{row.bounds.left+x+.25f,row.bounds.top+y+box.height/2};
        };
        require(info.text.starts_with(L"风吹过的夏天\r\n") && info.text.ends_with(lib.current()->path.native()) &&
                info.text.find(L"夜航 · 夏日现场")!=std::wstring::npos && info.text.find(L"旅行日记 · 夏天")!=std::wstring::npos,
                "selectable text includes title, metadata and original full path");
        info.anchor=info.position(atCharacter(nameLine,4));
        info.caret=info.position(atCharacter(nameLine,1));
        require(info.selection()==L"吹过的","backwards selection follows the displayed Chinese text");
        info.caret=info.position(atCharacter(info.lines[1],2));
        require(info.selection()==L"夏天\r\n旅行","selection crosses line boundaries");
        render(L"track-info-selection.png",856,584,Panel::info,0);
        lib.current()->title=savedTitle;
        lib.current()->path=savedPath;
        lib.current()->album=std::move(savedAlbum);
        const int activeHeader=app.rowIndex({lib.activeId});
        app.menu({Control::groupMore,activeHeader},{810,268});
        render(L"menu.png",856,584,Panel::commands,9);
        require(app.hit({app.ui_.panel.cx(),app.ui_.panel.top+22})==Hit{Control::choice,0},"menu actions");
        require(std::any_of(app.popup_.options.begin(),app.popup_.options.end(),[](const auto& item) {
            return item.action==Action::filterFormats;
        }),"album menu offers a format filter");
        app.popup_.title=L"文件过滤  ·  夜航 · 纯音乐";
        app.popup_.formats.blocked=ImportFilter::type(L"a.mp3")|ImportFilter::type(L"a.oga")|
                                    ImportFilter::type(L"a.dsf")|ImportFilter::type(L"a.dff");
        app.popup_.formatCounts={125,4,0,12053,18,32,2,0,21,8,1,0,4,10,5,6};
        app.popup_.sources={{L"D:\\音乐\\夏日漫游",true,true,86},{L"D:\\音乐\\现场.tar.gz",true,false,12},
                            {L"D:\\音乐\\晨光.flac",false,false,1}};
        app.popup_.archiveCounts={{L"7Z",1},{L"TAR.GZ",2},{L"ZIP",5}};
        auto formatsImage=render(L"album-formats.png",960,660,Panel::formats,Session::defaultTheme);
        {
            auto panel=app.ui_.panel;
            std::set<int> cells;
            for (int step=0;step<9;++step) {
                for (float y=panel.top+46;y<app.ui_.acceptBtn.top;y+=10)
                    for (float x=panel.left;x<panel.right;x+=11) {
                        auto cell=app.popupHit({x,y});
                        if (cell.control==Control::formatChoice) cells.insert(cell.index);
                    }
                app.formatScroll({panel.cx(),app.ui_.acceptBtn.top-20},-1);
            }
            app.popup_.formatScroll=0;
            require(cells.size()==2+7+13+4 && !cells.contains(5) && !cells.contains(12) && !cells.contains(18),
                    "missing extensions are hidden and every present type can be reached by scrolling");
        }
        formatHover(formatsImage);
        const auto regular=app.ui_.panel;
        app.hover_={};
        auto& p=app.popup_;
        app.imports_.cancelSources();
        p.previewPending=false;
        p.archiveCounts.insert({{L"RAR",4},{L"TAR",6},{L"XZ",2},{L"ZST",1}});
        for (int i=1;i<=5;++i)
            p.sources.push_back({L"D:\\音乐\\现场 "+std::to_wstring(i),true,false,12});
        render(L"album-formats-scroll.png",960,720,Panel::formats,Session::defaultTheme);
        const auto expandedFilter=app.ui_.panel;
        require(expandedFilter.height()==regular.height()+36 && expandedFilter.width()==regular.width(),
                "long lists cap source and format rows independently");
        const Point lastSource{expandedFilter.left+64,expandedFilter.top+88+3.5f*36};
        const Point lastFormat{expandedFilter.left+200,expandedFilter.bottom-85};
        app.formatScroll(lastSource,-10);
        app.formatScroll(lastFormat,-10);
        require(app.formatHit(lastSource)==Hit{Control::sourceEdit,7} &&
                app.formatHit(lastFormat)==Hit{Control::formatChoice,24},
                "scrolling reaches the last source and the CUE extension");
        p.sources.resize(1);
        p.archiveCounts.clear();
        p.formatCounts={0,0,0,86};
        app.resizeFormats();
        require(!p.sourceScroll && !p.formatScroll && app.ui_.panel.width()<regular.width() &&
                app.ui_.panel.height()==308,"one folder and one format need no spare rows or stale scroll");
        render(L"album-formats-single.png",856,640,Panel::formats,Session::defaultTheme);
        app.popup_={};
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
        lib.session.expanded.width=856;
        render(L"compact-picker.png",Layout::minPlayerWidth,Layout::minHeight,Panel::picker,1);
        require(app.ui_.cancelBtn.left>=app.ui_.panel.left && app.ui_.cancelBtn.right<app.ui_.acceptBtn.left &&
                app.ui_.checkBox.right<app.ui_.currentBtn.left,"minimum picker actions stay separate");
        lib.session.expanded={};
        render(L"picker-main.png",728,510,Panel::picker,1);
        require(picker.selected.size()==2 && app.hit({app.ui_.browser.cx(),app.ui_.browser.top+17})==
                Hit{Control::browseEntry,0},"mixed selection");
        render(L"compact-width.png",728,510,Panel::none,10);
        for (auto control:{Control::groupMore,Control::groupAdd,Control::groupSort,Control::groupPlay}) {
            auto key=app.ui_.groupButton(control,activeHeader,0);
            require(app.hit({key.cx(),key.cy()})==Hit{control,activeHeader},"compact group actions");
        }
        app.click({Control::clearAll});
        require(app.panel_==Panel::confirm && !lib.groups.empty() && lib.defaultAlbum().size()==2,"confirmation before clearing");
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
        app.hover_={};
        app.showTip_=false;
        app.hotkeyRegistered_.fill(true); // Render the active state without taking desktop shortcuts.
        render(L"hotkeys.png",500,400,Panel::hotkeys,Session::defaultTheme);
        for (int i=0;i<hotkeys::count;++i) {
            const auto& shortcut=app.ui_.shortcuts[i];
            auto shortcutHit=[&](Rect r){return app.hit({r.cx(),r.cy()});};
            require(shortcutHit(shortcut.field)==Hit{Control::hotkeyField,i} &&
                    shortcutHit(shortcut.toggle)==Hit{Control::hotkeySwitch,i} &&
                    shortcutHit(shortcut.reset)==Hit{Control::hotkeyReset,i},
                    "each shortcut has separate edit, toggle and reset targets");
        }
        app.playbackHotkeys_[hotkeys::previous].enabled=false;
        app.recordingKey_=hotkeys::volumeUp;
        app.recordHotkey(VK_RIGHT,MOD_CONTROL|MOD_ALT);
        require(app.hotkeyIssue_==hotkeys::volumeUp,"duplicate shortcut highlights the edited row");
        render(L"hotkeys-conflict.png",500,400,Panel::hotkeys,0);
        app.hotkeyRegistered_.fill(false);
        app.recordingKey_=-1;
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

int wmain(int argc,wchar_t** argv) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hIcon=LoadIconW(nullptr,IDI_APPLICATION);
    wc.hIconSm=LoadIconW(nullptr,IDI_INFORMATION);
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpfnWndProc=offscreenProc;
    wc.lpszClassName=L"MyMusic.OffscreenTest";
    if (!RegisterClassExW(&wc)) return 2;
    auto hwnd=CreateWindowExW(0,wc.lpszClassName,L"",WS_OVERLAPPEDWINDOW,
                             0,0,856,584,nullptr,nullptr,wc.hInstance,nullptr);
    if (!hwnd) return 2;
    int result=0;
    const auto file=std::filesystem::temp_directory_path()/std::format(L"MyMusic-metadata-{}-{}.wav",
        GetCurrentProcessId(),GetTickCount64());
    if (std::filesystem::exists(file)) return 2;
    std::filesystem::path testDir;
    try {
        require(GetPropW(hwnd,L"NonRudeHWND")==reinterpret_cast<HANDLE>(TRUE),
                "the shell must know this is a normal player before the first show");
        makeWave(file);
        {
            ViewTest test(hwnd,wc);
            const std::wstring_view option=argc==3?argv[1]:L"";
            if (option==L"--navidrome" || option==L"--navidrome-full" || option==L"--navidrome-collection" ||
                option==L"--navidrome-libraries") {
                const auto temp=file.parent_path()/(file.stem().wstring()+L"-catalog");
                require(std::filesystem::create_directory(temp),"create unique test directory");
                testDir=temp;
                const auto dir=std::filesystem::absolute(argv[2]);
                if (option==L"--navidrome-libraries") test.libraries(dir,temp);
                else if (option==L"--navidrome-collection") test.collection(dir,temp);
                else test.catalog(dir,option==L"--navidrome-full",temp);
            } else test.run(file);
        }
        require(GetClassLongPtrW(hwnd,GCLP_HICON)==reinterpret_cast<ULONG_PTR>(wc.hIcon) &&
                GetClassLongPtrW(hwnd,GCLP_HICONSM)==reinterpret_cast<ULONG_PTR>(wc.hIconSm),
                "restore borrowed class icons before releasing themed handles");
    } catch (const winrt::hresult_error& e) {
        std::cerr << std::hex << e.code().value << '\n';
        result=1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        result=1;
    }
    std::error_code ec;
    std::filesystem::remove(file,ec);
    if (!testDir.empty() && testDir.parent_path()==file.parent_path())
        std::filesystem::remove_all(testDir,ec);
    DestroyWindow(hwnd);
    winrt::uninit_apartment();
    return result;
}
