// Optional Windows probe. Each run uses an isolated playlist and muted output.
// Arguments: "play <audio file> [hidden]", "archive <source>", "decode <source>",
// "library", "paint", "scroll", "dsp", "catalog", or "folders <parent>".
#include "app.h"
#include "archive.h"
#include "pcm_reader.h"
#include "fir.h"
#include <cmath>
#include <psapi.h>
#include <wincodec.h>
#include <winrt/base.h>
#include <chrono>
#include <iostream>
#include <iomanip>
#include <algorithm>
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
struct Sample {
    Clock::time_point wall=Clock::now();
    ULONGLONG cpu{},cycles{};
    IO_COUNTERS io{};
    PROCESS_MEMORY_COUNTERS_EX mem{};
    archives::CacheInfo cache=archives::cacheInfo();
    Sample(){
        auto p=GetCurrentProcess();
        FILETIME c{},e{},k{},u{};
        GetProcessTimes(p,&c,&e,&k,&u);
        auto value=[](FILETIME t){return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;};
        cpu=value(k)+value(u);
        QueryProcessCycleTime(p,&cycles);
        GetProcessIoCounters(p,&io);
        GetProcessMemoryInfo(p,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem));
    }
    void end(const char* label,int clocks=0,int plots=0,int draws=0) {
        Sample after;
        std::cout<<std::fixed<<std::setprecision(2)<<label
          <<" wall_ms="<<std::chrono::duration<double,std::milli>(after.wall-wall).count()
          <<" cpu_ms="<<(after.cpu-cpu)/10000.
          <<" cycles_m="<<(after.cycles-cycles)/1e6
          <<" private_mib="<<after.mem.PrivateUsage/1048576.
          <<" delta_mib="<<(double(after.mem.PrivateUsage)-mem.PrivateUsage)/1048576.
          <<" peak_ws_mib="<<after.mem.PeakWorkingSetSize/1048576.
          <<" read_bytes="<<after.io.ReadTransferCount-io.ReadTransferCount
          <<" written_bytes="<<after.io.WriteTransferCount-io.WriteTransferCount
          <<" ws_mib="<<after.mem.WorkingSetSize/1048576.
          <<" cache_mib="<<after.cache.bytes/1048576.
          <<" checkpoints_mib="<<after.cache.checkpointBytes/1048576.
          <<" loaded_mib="<<(after.cache.loaded-cache.loaded)/1048576.
          <<" hits="<<after.cache.hits-cache.hits
          <<" evictions="<<after.cache.evictions-cache.evictions
          <<" clock="<<clocks<<" spectrum="<<plots<<" draws="<<draws<<std::endl;
    }
};
// Deterministic, non-musical PCM for timing the DSP separately from Windows audio.
static void dsp() {
    constexpr int frames=960,rate=48000;
    std::array<float,frames*2> input;
    for (size_t i=0;i<input.size();++i) input[i]=.05f*std::sin(.031f*i)+.13f*std::cos(.087f*i);
    double checksum{};
    for (auto speed:{1,3}) {
        auto curve=presets[2].gains;
        curve.mode=EqMode::minimumPhaseFir;
        const auto kernel=designFir(curve,rate*speed);
        FirConvolver filter;
        auto data=input;
        filter.process(data,2,kernel);
        Sample start;
        for (int i=0;i<1000;++i) {
            data=input;
            filter.process(data,2,kernel);
            checksum+=data[i%data.size()];
        }
        start.end(speed==1?"fir_48k":"fir_144k");
    }
    spectrum::Analyzer analyzer(rate,2);
    Sample start;
    for (int i=0;i<5000;++i)
        for (const auto& slice:analyzer.push(input,false)) checksum+=slice.power[20];
    start.end("spectrum_100s");
    std::cout<<"signal_sum="<<checksum<<std::endl;
}
class ViewTest {
    HWND w;
    App a;
    int clocks{},plots{},draws{};
    void pump(unsigned ms,bool draw=true) {
        auto end=GetTickCount64()+ms;
        do {
            MSG m;
            while(PeekMessageW(&m,w,0,0,PM_REMOVE)) {
                if(m.message==WM_TIMER){
                    clocks+=m.wParam==a.clockTimer;
                    plots+=m.wParam==a.spectrumTimer;
                }
                if(m.message==WM_PAINT) {
                    RECT dirty{};
                    if(draw && GetUpdateRect(w,&dirty,FALSE)) {a.draw(dirty);++draws;}
                    ValidateRect(w,nullptr);
                    continue;
                }
                a.handle(m.message,m.wParam,m.lParam);
            }
            if(a.error_)throw std::runtime_error("playback");
            RECT dirty{};
            if(GetUpdateRect(w,&dirty,FALSE)){
                ValidateRect(w,nullptr);
                if(draw) {a.draw(dirty);++draws;}
            }
            MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
        } while(GetTickCount64()<end);
    }
public:
    explicit ViewTest(HWND h):w(h),a(w) {
        a.statePath_.clear();
        a.lib_.volume=0;
        a.layout();
    }
    void play(const fs::path& path,bool shown){
        auto& lib=a.lib_;
        lib.session.showSpectrum=shown;
        lib.defaultAlbum().append({path});
        lib.activeId=lib.defaultId;
        auto& item=*lib.current();
        item.cached=item.coverKnown=true;
        item.duration=60;
        a.rebuild(false);
        a.openCurrent(true);
        for(int i=0;i<160 && (a.opening_||!a.player_.active());++i)pump(25);
        pump(550);
        if(!a.playing() || a.player_.state().gain!=0)throw std::runtime_error("muted playback");
        clocks=plots=draws=0;
        Sample start;
        pump(4400);
        start.end(shown?"playing_on":"playing_off",clocks,plots,draws);
        if (draws<5) throw std::runtime_error("window did not repaint during playback");
        if(a.player_.state().seconds<4.5)throw std::runtime_error("no progress");
        a.toggle();
        pump(90);
        clocks=plots=draws=0;
        Sample pause;
        pump(1200);
        pause.end("paused",clocks,plots,draws);
        a.stop();
    }
    void archive(const fs::path& root,bool decode) {
        auto& lib=a.lib_;
        lib.session.showSpectrum=true;
        lib.match.enabled=false;
        if (!decode) {
            pump(250);
            Sample idle;
            pump(1000);
            idle.end("idle");
        }
        Sample scan;
        auto files=collectAudio({root});
        if (files.empty()) throw std::runtime_error("no tracks");
        std::sort(files.begin(),files.end());
        if (decode) {
            // A fresh process: measure all frames at full speed without
            // playback timers or UI, after the directory has been indexed.
            Sample full;
            PcmReader input(files.back());
            std::array<float,PcmReader::blockBytes/sizeof(float)> block;
            uint64_t samples=0;
            while (auto n=input.read(block,{})) samples+=n;
            if (!input.atEnd() || !samples || std::abs(samples/double(input.channels())/input.rate()-input.duration())>.05)
                throw std::runtime_error("incomplete decode");
            full.end("decode");
            return;
        }
        scan.end("scan");
        auto& album=lib.defaultAlbum();
        album.append(files);
        lib.activeId=lib.defaultId;
        album.select(album.size()-1);
        a.rebuild(false);
        if (!lib.current() || !samePath(lib.current()->path,files.back())) throw std::runtime_error("track order");
        auto progress=[&](double target) {
            auto until=GetTickCount64()+60000;
            do {
                pump(1);
                auto state=a.player_.state();
                if (state.gain!=0.) throw std::runtime_error("nonzero playback gain");
                if (!a.opening_ && state.playing && state.queuedBytes && state.seconds>=target+.01 &&
                    state.seconds<target+1.0) return;
            } while (GetTickCount64()<until);
            throw std::runtime_error("no playback progress");
        };
        Sample open;
        a.openCurrent(true);
        progress(0);
        open.end("first");
        const double duration=a.player_.state().duration;
        if (duration<30) throw std::runtime_error("expected a long last track");
        Sample settle;
        pump(600);
        settle.end("settle");
        clocks=plots=draws=0;
        const auto position=a.player_.state().seconds;
        Sample playing;
        pump(4000);
        playing.end("play",clocks,plots,draws);
        if (draws<5 || a.player_.state().seconds<position+3.8) throw std::runtime_error("playback stalled");
        a.toggle();
        pump(200);
        Sample paused;
        pump(1000);
        if (a.player_.state().playing) throw std::runtime_error("pause failed");
        paused.end("pause");
        a.toggle();
        pump(150);
        auto jump=[&](const char* name,double target) {
            Sample move;
            a.seek(target);
            progress(target);
            move.end(name);
        };
        jump("near",a.player_.state().seconds-.25);
        jump("far",duration*.85);
        jump("back",duration*.2);
        jump("repeat",duration*.85);
        if (files.size()>1) {
            Sample change;
            a.playGroup(lib.activeId,0);
            progress(0);
            change.end("switch");
        }
        Sample stop;
        a.stop();
        pump(250);
        stop.end("stop");
    }
    void folders(const fs::path& root) {
        auto& lib=a.lib_;
        for (const auto& entry:fs::directory_iterator(root)) {
            if (!entry.is_directory()) continue;
            auto& album=lib.create(entry.path().filename().wstring());
            album.addFolder(entry.path(),false);
        }
        if (lib.groups.empty()) throw std::runtime_error("no album folders");
        const auto count=lib.groups.size();
        for (int trial=0;trial<5;++trial) {
            Monitor monitor(w);
            Sample start;
            monitor.follow(lib);
            size_t left=count;
            while (left && Clock::now()-start.wall<std::chrono::seconds(30)) {
                MSG m{};
                while (PeekMessageW(&m,w,0,0,PM_REMOVE)) {}
                for (const auto& data:monitor.drain()) {
                    if (!left || data.scanned.size()!=1 || data.inaccessible)
                        throw std::runtime_error("incomplete enumeration");
                    --left;
                }
                if (left) MsgWaitForMultipleObjects(0,nullptr,FALSE,20,QS_ALLINPUT);
            }
            if (left) throw std::runtime_error("scan timeout");
            start.end("folders");
        }
    }
    void scroll() {
        // Count distinct positions actually drawn, excluding background-only
        // repaints. The off-screen window cannot measure monitor scanout.
        a.lib_.session.lyricsPane=true;
        for (int i=0;i<32;++i)
            a.lyrics_.lines.emplace_back().text=L"滚动测试　"+std::to_wstring(i+1)+L"　山间小路";
        a.lyricBrowse_=16;
        a.layout();
        a.stopLyricHeader();
        a.refresh();
        a.handle(WM_PAINT,0,0);
        winrt::handle timer{CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                  TIMER_MODIFY_STATE|SYNCHRONIZE)};
        constexpr UINT_PTR legacy=101;
        constexpr int slides=6;
        for (bool paced:{false,true}) {
            int frames=0;
            Sample start;
            for (int i=0;i<slides;++i) {
                a.scrollLyrics(i%2?-1:1);
                a.handle(WM_PAINT,0,0);
                const auto& slide=a.lyricPage_.slide;
                if (!slide.active()) throw std::runtime_error("no lyric slide");
                if (!paced && !SetTimer(w,legacy,16,nullptr)) throw std::runtime_error("legacy timer");
                float last=0;
                while (last<1) {
                    MSG m{};
                    if (!(paced?a.nextMessage(m,timer.get()):GetMessageW(&m,nullptr,0,0)>0))
                        throw std::runtime_error("scroll interrupted");
                    if (Clock::now()-start.wall>std::chrono::seconds(5)) throw std::runtime_error("scroll timeout");
                    if (m.hwnd!=w) {DispatchMessageW(&m);continue;}
                    if (m.message==WM_TIMER && m.wParam==legacy) a.advanceLyricSlide(Clock::now());
                    else if (!paced && m.message==WM_TIMER && m.wParam==a.mistTimer) a.updateMist();
                    else {
                        a.handle(m.message,m.wParam,m.lParam);
                        if (m.message==WM_PAINT) {
                            const float progress=slide.active()?slide.progress:1.f;
                            if (progress>last) ++frames;
                            last=progress;
                        }
                    }
                }
                if (!paced) KillTimer(w,legacy);
            }
            start.end(!paced?"scroll_16ms":timer?"scroll_paced":"scroll_fallback",0,0,frames);
        }
    }
    void paint() {
        // Compare the two paths on the same off-screen software target.
        // No desktop compositor, GPU, audio device or user data is involved.
        using Microsoft::WRL::ComPtr;
        using winrt::check_hresult;
        auto& lib=a.lib_;
        auto& album=lib.create(L"测试专辑");
        for (int i=1;i<=24;++i) {
            auto& item=album.items.emplace_back();
            item.path=L"第"+std::to_wstring(i)+L"集.flac";
            item.duration=180;
            item.info={19755000,878000,48000,2,16};
            item.cached=item.coverKnown=true;
        }
        lib.activeId=album.id;
        album.select(0);
        lib.session.showSpectrum=false;
        a.rows_=lib.rows();
        a.playback_={0,180,1,true,true};
        a.ui_.arrange(856,584,static_cast<int>(a.rows_.size()),false,Panel::none,lib.session);
        auto& g=a.g_;
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmap> bitmap;
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory)));
        check_hresult(factory->CreateBitmap(856,584,GUID_WICPixelFormat32bppPBGRA,
                                            WICBitmapCacheOnLoad,&bitmap));
        check_hresult(g.factory_->CreateWicBitmapRenderTarget(bitmap.Get(),
                      D2D1::RenderTargetProperties(),&g.target_));
        g.target_->SetDpi(96,96);
        check_hresult(g.target_->CreateSolidColorBrush(D2D1::ColorF(0),&g.brush_));
        auto run=[&](int count,bool partial) {
            for (int i=0;i<count;++i) {
                g.target_->BeginDraw();
                a.playback_.seconds=i*.13;
                if (partial) a.drawTick(true,false);
                else a.compose();
                check_hresult(g.target_->EndDraw());
            }
        };
        run(16,false);
        run(16,true);
        Sample full;
        run(640,false);
        full.end("compose_640");
        Sample partial;
        run(640,true);
        partial.end("progress_640");
    }
    void catalog() {
        const auto dir=fs::temp_directory_path()/(L"MyMusic-catalog-"+std::to_wstring(GetCurrentProcessId()));
        if (!fs::create_directory(dir)) throw std::runtime_error("temporary directory exists");
        const auto file=dir/L"catalog.playlist";
        auto& lib=a.lib_;
        std::cout<<"track_size="<<sizeof(Track)<<std::endl;
        lib.groups.reserve(400);
        for (int n=0;n<400;++n) {
            auto& group=lib.create(L"测试专辑 "+std::to_wstring(n));
            group.items.reserve(250);
            const auto root=fs::path(L"J:\\Music")/group.name;
            for (int i=0;i<250;++i) {
                auto& t=group.items.emplace_back();
                t.title=L"测试章节 第 "+std::to_wstring(i)+L" 集 - 正文";
                t.path=root/(t.title+L".flac");
                t.artist=L"演播者";
                t.modified=120000000000000000ULL+i*498315ULL;
                t.duration=83.25+i*.015;
                t.cached=t.coverKnown=true;
                t.setCoverKey(std::string(64,"0123456789abcdef"[n%16]),i?&group.items[i-1]:nullptr);
            }
        }
        Sample start;
        if (!lib.save(file)) throw std::runtime_error("save");
        start.end("save_100k");
        Sample repeat;
        for (int i=0;i<5;++i) if (!lib.save(file)) throw std::runtime_error("repeat save");
        repeat.end("save_unchanged_5");
        Library loaded;
        Sample read;
        if (!loaded.load(file) || loaded.groups.size()!=400 ||
            loaded.groups.back().items.back().coverKey()!=lib.groups.back().items.back().coverKey())
            throw std::runtime_error("load");
        read.end("read_100k");
        PlaylistFilter filter;
        filter.query=L"xyz";
        Sample search;
        for (int i=0;i<20;++i) if (!loaded.rows(false,&filter).empty()) throw std::runtime_error("search");
        search.end("search_100k_20");
        fs::remove(file);
        fs::remove(dir);
    }
    void library() {
        auto& lib=a.lib_;
        const auto temp=fs::temp_directory_path()/(L"MyMusic-profile-"+std::to_wstring(GetCurrentProcessId())+L".playlist");
        if(fs::exists(temp)) throw std::runtime_error("temp file exists");
        Sample start;
        for(int n=0;n<1000;++n){
            auto& group=lib.create(L"唱片 "+std::to_wstring(n));
            group.expanded=false;
            auto folder=fs::path(L"C:\\Music")/group.name;
            for(int j=0;j<10;++j) {
                auto& item=group.items.emplace_back();
                item.title=L"第"+std::to_wstring(j)+L"集";
                item.path=folder/(item.title+L".flac");
                item.artist=L"测试";
                item.duration=74;
                item.modified=5000;
                item.cached=item.coverKnown=true;
            }
            group.current=0;
        }
        a.rebuild(false);
        a.statePath_=temp;
        if(!a.saveSession())throw std::runtime_error("save");
        start.end("albums1000_tracks10000");
        Sample changes;
        for(int i=1;i<=4;++i){
            a.selectSpectrumStyle(i);
            pump(930,false);
        }
        if(!a.saveSession())throw std::runtime_error("final save");
        changes.end("four_styles_and_final_save");
        a.statePath_.clear();
        Library loaded;
        Sample reading;
        loaded.load(temp);
        if(loaded.groups.size()!=1000 || int(loaded.session.spectrumStyle)!=4)throw std::runtime_error("reload");
        reading.end("load_cached");
        std::error_code ec;
        fs::remove(temp,ec);
    }
};
int wmain(int argc,wchar_t** argv) {
    if(argc<2) return 2;
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    // Windows suppresses invalidations for a hidden HWND. Give playback
    // a paintable tool window outside the virtual screen with zero opacity.
    // Do not steal focus or expose a taskbar button during measurement.
    const bool playback=argc>=3 && (std::wstring_view(argv[1])==L"play" || std::wstring_view(argv[1])==L"archive");
    const bool scroll=std::wstring_view(argv[1])==L"scroll";
    const DWORD style=WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_LAYERED|WS_EX_TRANSPARENT;
    HWND w=CreateWindowExW(playback||scroll?style:0,L"STATIC",L"",WS_POPUP,
                            GetSystemMetrics(SM_XVIRTUALSCREEN)-1000,0,856,584,nullptr,nullptr,nullptr,nullptr);
    if (!w) return 2;
    if ((playback || scroll) && (!SetLayeredWindowAttributes(w,0,0,LWA_ALPHA) ||
                     !SetWindowPos(w,HWND_BOTTOM,0,0,0,0,SWP_SHOWWINDOW|SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOSIZE))) {
        DestroyWindow(w);
        return 2;
    }
    int rc=0;
    try{
        ViewTest probe(w);
        if(std::wstring_view(argv[1])==L"library")probe.library();
        else if(argc==3 && std::wstring_view(argv[1])==L"archive")probe.archive(fs::absolute(argv[2]),false);
        else if(argc==3 && std::wstring_view(argv[1])==L"decode")probe.archive(fs::absolute(argv[2]),true);
        else if(scroll)probe.scroll();
        else if(std::wstring_view(argv[1])==L"paint")probe.paint();
        else if(std::wstring_view(argv[1])==L"dsp")dsp();
        else if(std::wstring_view(argv[1])==L"catalog")probe.catalog();
        else if(argc==3 && std::wstring_view(argv[1])==L"folders")probe.folders(fs::absolute(argv[2]));
        else if(argc>=3 && std::wstring_view(argv[1])==L"play")probe.play(fs::absolute(argv[2]),argc<4);
        else rc=2;
    } catch (const winrt::hresult_error& e) {
        std::cerr<<winrt::to_string(e.message())<<'\n';
        rc=1;
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        rc=1;
    } catch (...) {rc=1;}
    DestroyWindow(w);
    winrt::uninit_apartment();
    return rc;
}
