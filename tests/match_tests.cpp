#include "app.h"
#include <winrt/base.h>
#include <fstream>
#include <iostream>
#include <cmath>

namespace fs=std::filesystem;
static void require(bool pass,const char* msg) {
    if (!pass) throw std::runtime_error(msg);
}
static bool approx(double x,double expected) {return std::abs(x-expected)<.0001;}

// Levels are inspected in memory. The device branch runs muted, and is
// paused before assigning any nonzero output volume.
static void writeWave(const fs::path& file,unsigned frames,unsigned channels,auto sample) {
    std::ofstream out(file,std::ios::binary);
    auto put=[&](unsigned value,int n) {
        for (int i=0;i<n;++i) out.put(static_cast<char>(value>>(8*i)));
    };
    unsigned size=frames*2*channels;
    out<<"RIFF";put(36+size,4);out<<"WAVEfmt ";put(16,4);
    put(1,2);put(channels,2);put(44100,4);put(88200*channels,4);
    put(2*channels,2);put(16,2);out<<"data";put(size,4);
    for (unsigned i=0;i<frames;++i)
        for (unsigned c=0;c<channels;++c) put(sample(i,c),2);
    require(out.good(),"WAV fixture");
}

static void wave(const fs::path& file,int amplitude,bool halfStereo=false) {
    constexpr unsigned frames=44100*6;
    writeWave(file,frames,halfStereo?2:1,[&](unsigned i,unsigned c) {
        if (c || (halfStereo && i<frames/2)) return 0;
        return i%100<50?amplitude:-amplitude;
    });
}

static void checkSilence(const fs::path& dir) {
    const auto path=dir/L"gate.wav";
    wave(path,32); // 32 / 32768 is just below -60 dBFS.
    const auto low=measureFile(path);
    require(low.measured() && !low.audible() && low.rms==0 && low.peak>0,"quiet noise is silent");
    VolumeMatch match{true,.25};
    match.remember(low,.6,.6);
    require(match.reference==.25 && match.gain(low,.6)==.6,"no boost or rebasing on noise");
    wave(path,33);
    auto soft=measureFile(path);
    require(soft.audible() && std::abs(soft.rms-33./32768)<1e-9,"retain quiet audio above threshold");

    // Quiet sections, including one spanning a 64 KiB read boundary, must not
    // lower the result. Zeros within the audible waveform still contribute time.
    constexpr unsigned block=882; // 20 ms at 44.1 kHz
    writeWave(path,50*block,1,[](unsigned i,unsigned) {
        if (i<10*block) return 0;
        if (i<30*block) return i%2?32:-32;
        if (i<40*block) return i%2?8192:0;
        return 4096;
    });
    const auto mixed=measureFile(path);
    require(std::abs(mixed.rms-std::sqrt((.25*.25/2+.125*.125)/2))<1e-7 && mixed.peak==.25,
            "exclude quiet time and retain waveform zero crossings");

    writeWave(path,20*block+137,1,[](unsigned i,unsigned) {return i<20*block?0:16384;});
    require(approx(measureFile(path).rms,.5),"keep a partial final block with sound");
}

class MatchTest {
    App app;
    template<typename Predicate> void wait(Predicate ready,const char* msg) {
        const auto deadline=GetTickCount64()+7000;
        while (GetTickCount64()<deadline) {
            MSG m{};
            while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
                if (m.hwnd==app.window_ && (m.message>=WM_APP || m.message==WM_TIMER))
                    app.handle(m.message,m.wParam,m.lParam);
                else DispatchMessageW(&m);
            }
            require(!app.error_,"unexpected player error");
            if (ready()) return;
            MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
        }
        throw std::runtime_error(msg);
    }
public:
    explicit MatchTest(HWND hwnd):app(hwnd) {app.lib_.volume=0;}
    void match(const fs::path& dir) {
        checkSilence(dir);
        auto loud=dir/L"01 # 主音轨.wav",quiet=dir/L"02.wav",stereo=dir/L"03.wav",silence=dir/L"04.wav";
        wave(loud,16384);wave(quiet,4096);wave(stereo,8192,true);wave(silence,0);
        auto a=measureFile(loud),b=measureFile(quiet),c=measureFile(stereo),d=measureFile(silence);
        std::cout<<"decoded RMS = "<<a.rms<<", "<<b.rms<<", "<<c.rms<<", "<<d.rms<<std::endl;
        require(!a.sampled && !c.sampled && approx(a.rms,.5) && approx(b.rms,.125) && approx(c.rms,.25) && approx(c.peak,.25),
                "exclude the silent first half and the silent stereo channel");
        require(d.measured() && !d.audible() && !measureFile(dir/L"missing.wav").measured(),
                "distinguish silence from decode failure");
        std::stop_source cancel;
        cancel.request_stop();
        require(!measureFile(loud,cancel.get_token()).measured(),"cancel analysis");
        VolumeMatch model{true,a.rms};
        require(approx(model.gain({.01,.8},.5),1.25) && approx(model.gain(d,.43),.43) &&
                approx(model.gain(b,0),0),"peak headroom, silence and mute");

        require(approx(model.gain({.01,.8,true},.5)*.8,std::pow(10.,-.05)) &&
                approx(model.gain({.5,.98,true},1.),1.),"sampled material keeps peak headroom on boost");
        auto& lib=app.lib_;
        app.statePath_=dir/L"levels.playlist";
        app.start({loud,quiet,stereo,silence});
        wait([&]{return !app.pendingTags_;},"metadata ready");
        wait([&]{return !app.opening_ && app.playing();},"launch with files starts muted playback");
        require(lib.activeId==lib.defaultId && lib.current()->path==loud,"launch plays the first requested file");
        app.click({Control::matchVolume});
        wait([&]{return lib.match.reference>0;},"background reference");
        wait([&]{return app.player_.state().seconds>.55;},"playing outside tail");
        require(!app.player_.state().lastBlock && !lib.defaultAlbum().items[1].level.measured(),
                "no lookahead before final block");
        app.toggle();
        app.seek(5.);
        wait([&]{return app.player_.state().lastBlock;},"queue last block on seek");
        const auto paused=GetTickCount64();
        wait([&]{return GetTickCount64()-paused>180;},"paused after seek");
        require(!lib.defaultAlbum().items[1].level.measured(),"paused seek does not preload");
        app.seek(.25);
        require(!app.player_.state().lastBlock,"seeking back clears final block");
        app.toggle();
        app.seek(5.);
        wait([&]{return app.player_.state().lastBlock && lib.defaultAlbum().items[1].level.measured();},
             "lookahead after last block enters queue");
        require(approx(lib.match.reference,.5) && approx(app.player_.state().gain,0.),"matching respects mute");
        app.step(1);
        wait([&]{return !app.opening_ && app.playing() && lib.current()->path==quiet;},"next song");
        app.toggle();
        require(!app.playing() && !app.player_.state().playing,"paused for output gain checks");
        app.setVolume(.5);
        require(approx(app.player_.state().gain,2.),"boost quiet file by four at half master");
        app.setVolume(.25);
        const double target=app.player_.state().gain*lib.current()->level.rms;
        require(approx(target,.125),"manual volume sets new target");
        lib.active()->select(0);
        app.openCurrent(false);
        wait([&]{return !app.opening_;},"loud track open with fixed gain");
        require(!app.playing() && approx(lib.current()->level.rms*app.player_.state().gain,target),
                "next track matches adjusted average");
        lib.active()->select(3);
        app.openCurrent(false);
        wait([&]{return !app.opening_;},"cold silent file open");
        require(lib.current()->level.measured() && approx(lib.match.reference,.5) &&
                approx(app.player_.state().gain,.25),"silent file preserves anchor");
        app.saveSession();
        Library restored;
        restored.load(app.statePath_);
        require(restored.match.enabled && approx(restored.match.reference,.5) &&
                restored.defaultAlbum().items[1].level==b,"restore switch and cached whole-file level");
        app.stop();
        wave(quiet,2048);
        std::ofstream(quiet,std::ios::binary|std::ios::app)<<"xx";
        app.refreshGroup(lib.defaultId);
        wait([&]{return app.refreshing_.empty() && !lib.defaultAlbum().items[1].level.measured();},
             "replace file invalidates cached level");
        lib.active()->select(1);
        app.openCurrent(false);
        wait([&]{return !app.opening_;},"replacement analysis");
        require(approx(lib.current()->level.rms,.0625) && approx(app.player_.state().gain,2.),
                "new level applied before playback");
        app.click({Control::matchVolume});
        require(!lib.match.enabled && approx(app.player_.state().gain,.25),"disable matching");
        app.stop();
    }
    void folders(const fs::path& dir) {
        const auto album=dir/L"旧专辑",changed=dir/L"新专辑";
        fs::create_directory(album);
        wave(album/L"第2集.wav",0);
        app.statePath_=dir/L"folders.playlist";
        app.start({album});
        auto& lib=app.lib_;
        wait([&]{return app.adding_.empty() && !app.pendingTags_;},"launch with folder");
        require(!app.opening_ && !app.playing() && !app.player_.active(),"folder launch must not start playback");
        app.toggle();
        wait([&]{return app.playing() && !app.opening_ && lib.current();},"manual play after folder launch");
        app.stop();
        lib.current()->title=L"文件内的旧标题";
        require(lib.current()->displayName()==L"第2集","show filename even with stale tags");
        fs::rename(album,changed);
        app.refreshGroup(lib.activeId);
        wait([&]{return app.refreshing_.empty() && lib.active()->name==L"新专辑";},"refresh folder-based name");
        require(lib.current()->path==changed/L"第2集.wav" && lib.current()->cached,"rebase folder paths");
        app.nameGroup(lib.activeId);
        SetWindowTextW(app.edit_,L"我的命名");
        app.acceptPopup();
        fs::rename(changed,album);
        app.refreshGroup(lib.activeId);
        wait([&]{return app.refreshing_.empty() && lib.active()->folders[0].root==album;},"second rename");
        require(lib.active()->name==L"我的命名" && !lib.active()->folderName,"preserve manual album name");
        app.saveSession();
        Library restored;
        restored.load(app.statePath_);
        require(restored.active()->name==L"我的命名" && !restored.active()->folderName &&
                restored.active()->folders[0].fileId,"persist link and naming policy");
    }
};

int main() {
    winrt::init_apartment();
    auto dir=fs::temp_directory_path()/(L"MyMusic-matching-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    auto hwnd=CreateWindowExW(0,L"STATIC",L"",0,0,0,856,584,HWND_MESSAGE,nullptr,nullptr,nullptr);
    int status=0;
    try {
        require(hwnd!=nullptr,"hidden test window");
        MatchTest(hwnd).match(dir);
        MatchTest(hwnd).folders(dir);
        std::cout<<"OK\n";
    } catch (const std::exception& e) {std::cerr<<e.what()<<'\n';status=1;}
    DestroyWindow(hwnd);
    winrt::uninit_apartment();
    std::error_code ec;
    fs::remove_all(dir,ec);
    return status;
}
