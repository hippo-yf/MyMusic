// Optional Windows probe. Each run uses an isolated playlist and muted output.
// Arguments: "play <audio file> [hidden]", "library", "paint", or "folders <parent>".
#include "app.h"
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
    ULONGLONG cpu{};
    IO_COUNTERS io{};
    PROCESS_MEMORY_COUNTERS_EX mem{};
    Sample(){
        auto p=GetCurrentProcess();
        FILETIME c{},e{},k{},u{};
        GetProcessTimes(p,&c,&e,&k,&u);
        auto value=[](FILETIME t){return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;};
        cpu=value(k)+value(u);
        GetProcessIoCounters(p,&io);
        GetProcessMemoryInfo(p,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem));
    }
    void end(const char* label,int clocks=0,int plots=0) {
        Sample after;
        std::cout<<std::fixed<<std::setprecision(2)<<label
          <<" wall_ms="<<std::chrono::duration<double,std::milli>(after.wall-wall).count()
          <<" cpu_ms="<<(after.cpu-cpu)/10000.
          <<" private_mib="<<after.mem.PrivateUsage/1048576.
          <<" peak_ws_mib="<<after.mem.PeakWorkingSetSize/1048576.
          <<" read_bytes="<<after.io.ReadTransferCount-io.ReadTransferCount
          <<" written_bytes="<<after.io.WriteTransferCount-io.WriteTransferCount
          <<" clock="<<clocks<<" spectrum="<<plots<<std::endl;
    }
};
class ViewTest {
    HWND w;
    App a;
    int clocks{},plots{};
    void pump(unsigned ms,bool draw=true) {
        auto end=GetTickCount64()+ms;
        do {
            MSG m;
            while(PeekMessageW(&m,w,0,0,PM_REMOVE)) {
                if(m.message==WM_TIMER){
                    clocks+=m.wParam==a.clockTimer;
                    plots+=m.wParam==a.spectrumTimer;
                }
                if(m.message==WM_PAINT){ValidateRect(w,nullptr);continue;}
                a.handle(m.message,m.wParam,m.lParam);
            }
            if(a.error_)throw std::runtime_error("playback");
            RECT dirty{};
            if(GetUpdateRect(w,&dirty,FALSE)){
                ValidateRect(w,nullptr);
                if(draw) a.draw(dirty);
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
        lib.singles.append({path});
        lib.activeId=Library::singlesId;
        auto& item=*lib.current();
        item.cached=item.coverKnown=true;
        item.duration=60;
        a.rebuild(false);
        a.openCurrent(true);
        for(int i=0;i<160 && (a.opening_||!a.player_.active());++i)pump(25);
        pump(550);
        if(!a.playing() || a.player_.state().gain!=0)throw std::runtime_error("muted playback");
        clocks=plots=0;
        Sample start;
        pump(4400);
        start.end(shown?"playing_on":"playing_off",clocks,plots);
        if(a.player_.state().seconds<4.5)throw std::runtime_error("no progress");
        a.toggle();
        pump(90);
        clocks=plots=0;
        Sample pause;
        pump(1200);
        pause.end("paused",clocks,plots);
        a.stop();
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
    HWND w=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,0,0,856,584,nullptr,nullptr,nullptr,nullptr);
    if(!w)return 2;
    int rc=0;
    try{
        ViewTest probe(w);
        if(std::wstring_view(argv[1])==L"library")probe.library();
        else if(std::wstring_view(argv[1])==L"paint")probe.paint();
        else if(argc==3 && std::wstring_view(argv[1])==L"folders")probe.folders(fs::absolute(argv[2]));
        else if(argc>=3 && std::wstring_view(argv[1])==L"play")probe.play(fs::absolute(argv[2]),argc<4);
        else rc=2;
    }catch(...){rc=1;}
    DestroyWindow(w);
    winrt::uninit_apartment();
    return rc;
}
