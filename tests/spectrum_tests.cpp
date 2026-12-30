#include "player.h"
#include "library.h"
#include <winrt/base.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace fs=std::filesystem;
namespace {
void require(bool ok,const char* what) {
    if (!ok) throw std::runtime_error(what);
}

int dominant(const spectrum::Levels& values) {
    auto it=std::max_element(values.begin(),values.end());
    return *it>.1f ? static_cast<int>(it-values.begin()) : -1;
}

void checkSignal(unsigned rate,unsigned channels) {
    spectrum::Analyzer analyzer(rate,channels);
    spectrum::Timeline timeline;
    std::vector<float> samples((rate/10)*channels);
    for (unsigned piece=0;piece<20;++piece) {
        double hz=piece<8?120:piece<15?std::min(rate*.125,12000.):0;
        for (unsigned frame=0;frame<rate/10;++frame) {
            const float x=static_cast<float>(.35*std::sin(2*std::numbers::pi*hz*frame/rate));
            samples[frame*channels]=x;
            if (channels==2) samples[frame*channels+1]=-x;
        }
        timeline.add(analyzer.push(samples,piece==19));
    }
    // Query an earlier position after queuing the rest. Anti-phase stereo
    // must have the same energy as mono, not disappear in a mono mix.
    auto low=timeline.at(rate/2,8),high=timeline.at(rate,8);
    require(dominant(low)==(rate==8000?2:1) && low[dominant(low)]>.84f,"low frequency peak");
    require(dominant(high)>dominant(low)+2,"high frequency peak");
    require(timeline.at(rate*19/10,8)==spectrum::Levels{},"silence");
    for (int count=spectrum::minimum;count<=spectrum::maximum;++count) {
        spectrum::Marker marker{};
        auto bins=timeline.at(rate,count,&marker);
        const auto four=timeline.at(rate,4);
        require(std::equal(marker.begin(),marker.end(),four.begin()),
                "the four playlist bands use the same playback frame at all resolutions");
        require(dominant(bins)>=count/2 && dominant(bins)<count,"regroup current spectrum");
        for (int i=0;i<spectrum::maximum;++i)
            require(bins[i]>=0 && bins[i]<=1 && (i<count || !bins[i]),"normalized and bounded bands");
    }

    if (rate==192000) {
        timeline.clear();
        analyzer.reset(0);
        for (size_t i=0;i<samples.size();++i)
            samples[i]=static_cast<float>(.5*std::sin(2*std::numbers::pi*(i/channels)/8.));
        timeline.add(analyzer.push(samples,true));
        require(dominant(timeline.at(rate/20,8))==-1,"24 kHz above visible range");
    }
    timeline.clear();
    analyzer.reset(rate*9);
    std::fill(samples.begin(),samples.end(),0.f);
    timeline.add(analyzer.push(samples,true));
    require(timeline.at(rate,8)==spectrum::Levels{} &&
            timeline.at(rate*9,8)==spectrum::Levels{},"seek clears prior windows");
    spectrum::Display display;
    display.update(high,.033f);
    auto first=display.bars;
    display.update({},.033f);
    require(first!=spectrum::Levels{} && display.bars!=first && display.peaks!=display.bars,"attack and decay");
    for (int i=0;i<45;++i) display.update({},.033f);
    require(display.bars==spectrum::Levels{} && display.peaks==spectrum::Levels{},"silent display settles");
}

void wave(const fs::path& path) {
    std::ofstream file(path,std::ios::binary);
    auto write=[&](unsigned x,int n) {
        for (int i=0;i<n;++i) file.put(static_cast<char>(x>>(i*8)));
    };
    constexpr unsigned rate=48000,frames=4*rate;
    file<<"RIFF";write(36+frames*4,4);file<<"WAVEfmt ";write(16,4);
    write(1,2);write(2,2);write(rate,4);write(rate*4,4);write(4,2);write(16,2);
    file<<"data";write(frames*4,4);
    for (unsigned i=0;i<frames;++i) {
        const double t=static_cast<double>(i)/rate;
        const double hz=t<.8?120:t<1.6?6800:t<2.5?0:t<3.965?920:6800;
        const int sample=std::lround(14000*std::sin(2*std::numbers::pi*hz*t));
        write(sample,2);write(-sample,2);
    }
    require(file.good(),"test wave");
}

void playback(HWND hwnd,const fs::path& file) {
    Player p(hwnd);
    auto wait=[&](auto test,const char* what) {
        auto until=GetTickCount64()+5000;
        while (GetTickCount64()<until) {
            MSG msg{};
            while (PeekMessageW(&msg,hwnd,WM_APP,WM_APP+20,PM_REMOVE))
                if (msg.message==Player::failed && p.accepts(msg.wParam))
                    winrt::throw_hresult(static_cast<HRESULT>(msg.lParam));
            if (test(p.state())) return;
            Sleep(8);
        }
        throw std::runtime_error(what);
    };
    winrt::check_hresult(p.open(file,0));
    wait([](auto s){return s.queuedBytes>=600000;},"silent prefill");
    require(p.state().gain==0 && p.spectrumAtPlayback(8)==spectrum::Levels{},"no movement on startup");
    winrt::check_hresult(p.play(true));
    wait([](auto s){return s.seconds>=.20;},"play");
    spectrum::Marker marker{};
    require(dominant(p.spectrumAtPlayback(8,&marker))==1 && marker.front()>.8f && marker.back()<.1f,
            "both graphs show playing bass, not prefetched treble");
    winrt::check_hresult(p.play(false));
    require(p.spectrumAtPlayback(8,&marker)==spectrum::Levels{} && marker==spectrum::Marker{},"pause");
    winrt::check_hresult(p.seek(1.));
    winrt::check_hresult(p.setRate(2.));
    winrt::check_hresult(p.play(true));
    wait([](auto s){return s.seconds>1.12 && s.queuedBytes;},"resume after seek");
    require(dominant(p.spectrumAtPlayback(8))==6 && dominant(p.spectrumAtPlayback(32,&marker))>=24 &&
            marker.back()>.8f && marker.front()<.1f,
            "treble and immediate band change");
    winrt::check_hresult(p.setRate(1.5,true));
    winrt::check_hresult(p.seek(.25));
    wait([&](auto s){return s.seconds>.35 && s.seconds<.75 && dominant(p.spectrumAtPlayback(8))==1;},
         "pitch-preserved spectrum follows source bass after a seek");
    wait([&](auto s){return s.seconds>.95 && s.seconds<1.55 && dominant(p.spectrumAtPlayback(8))==6;},
         "pitch-preserved spectrum reaches treble on the source clock");
    winrt::check_hresult(p.setRate(2.));
    winrt::check_hresult(p.seek(1.9));
    wait([](auto s){return s.seconds>2. && s.queuedBytes;},"play silent region");
    require(dominant(p.spectrumAtPlayback(8))==-1,"seek to silence");
    winrt::check_hresult(p.seek(2.8));
    wait([](auto s){return s.seconds>2.92 && s.queuedBytes;},"seek forward");
    require(dominant(p.spectrumAtPlayback(8))==3,"midrange");
    winrt::check_hresult(p.seek(.1));
    wait([](auto s){return s.seconds>.22 && s.seconds<.7 && s.queuedBytes;},"seek backwards");
    require(dominant(p.spectrumAtPlayback(8))==1,"backwards to bass");
    p.close();
    require(p.spectrumAtPlayback(8)==spectrum::Levels{},"no stale spectrum after close");
    winrt::check_hresult(p.open(file,0,false));
    wait([](auto s){return s.queuedBytes>=300000;},"hidden prefill");
    require(p.state().queuedBytes<=Player::maxQueueBytes/2,"bounded hidden audio");
    winrt::check_hresult(p.play(true));
    wait([](auto s){return s.seconds>=.95;},"play beyond deferred queue");
    require(p.spectrumAtPlayback(8)==spectrum::Levels{},"no spectrum when hidden");
    p.enableSpectrum(true);
    wait([&](auto s){return s.seconds<1.55 && dominant(p.spectrumAtPlayback(8))==6;},"catch up with treble");
    p.enableSpectrum(false);
    winrt::check_hresult(p.seek(3.4));
    wait([](auto s){return s.lastBlock && s.seconds>3.46;},"hidden seek to tail");
    p.enableSpectrum(true);
    wait([&](auto s){return s.seconds<4 && dominant(p.spectrumAtPlayback(8))==3;},"reopen after last decode");
    winrt::check_hresult(p.play(false));
    auto curve=presets[3].gains;
    curve.mode=EqMode::minimumPhaseFir;
    winrt::check_hresult(p.setBands(curve));
    winrt::check_hresult(p.setRate(minRate));
    winrt::check_hresult(p.seek(3.9));
    wait([](auto s){return s.lastBlock && s.queuedBytes;},"prefetch a final 100 ms block");
    winrt::check_hresult(p.play(true));
    wait([&](auto s){return s.seconds<4 && dominant(p.spectrumAtPlayback(8))==6;},
         "last treble window remains available with FIR, slow playback and aligned EOF");
    p.close();
}

void checkHann() {
    // A sinusoid centered exactly on bin 8 has a 1:4:1 power ratio across
    // adjacent bins after a periodic Hann window. Its total power is A²/2.
    constexpr unsigned rate=48000,n=4096;
    std::array<float,6000> input{};
    for (size_t i=0;i<input.size();++i)
        input[i]=static_cast<float>(.5*std::sin(2*std::numbers::pi*8*i/n));
    spectrum::Analyzer analyzer(rate,1);
    auto batch=analyzer.push(input,false);
    require(batch.size()>=3 && batch[2].frame==2400,"time-centered overlapping windows");
    const auto& power=batch[2].power;
    auto energy=[&](int bin) {
        size_t bucket=static_cast<size_t>(power.size()*std::log1p((bin*rate/double(n))/65.)/std::log1p(20000./65.));
        return power[bucket];
    };
    require(std::abs(energy(8)-1./12)<1.e-6 && std::abs(energy(7)-1./48)<1.e-6 &&
            std::abs(energy(9)-1./48)<1.e-6,"Hann power response");
    double total=0.;
    for (float value:power) total+=value;
    require(std::abs(total-.125)<1.e-6 && total-energy(7)-energy(8)-energy(9)<1.e-7,
            "window normalization and leakage");

    spectrum::Display display;
    spectrum::Levels rising{};
    rising[2]=.9f;
    display.update(rising,.15f);
    auto start=display.phase;
    display.update(rising,.15f);
    require(display.phase!=start,"colors advance with sustained audio");
    const float high=display.peaks[2];
    display.update({},.08f);
    require(display.peaks[2]==high && display.bars[2]<high,"peak hold");
    display.update({},.12f);
    const float first=display.peaks[2];
    display.update({},.12f);
    require(high>first && first-display.peaks[2]>high-first,"fall accelerates");
    for (int i=0;i<40;++i) display.update({},.04f);
    start=display.phase;
    display.update({},.08f);
    require(start==display.phase && display.peaks==spectrum::Levels{},"no artificial motion in silence");
}

void settings(const fs::path& file) {
    Library saved;
    std::ofstream(file,std::ios::binary).close();
    require(saved.load(file) && saved.theme==Session::defaultTheme && saved.session.lightTheme==saved.theme &&
            saved.session.darkTheme==Session::defaultDarkTheme,"empty portable playlist uses the default light theme");
    require(saved.session.spectrumBands==16 && saved.session.spectrumStyle==spectrum::Style::mirror && !saved.session.flatSpectrum &&
            saved.session.showSpectrum && saved.session.spectrumHeight==50 &&
            saved.session.miniSpectrumHeight==24,"default spectrum");
    saved.session.spectrumBands=23;
    saved.session.spectrumStyle=spectrum::Style::fall;
    saved.session.flatSpectrum=true;
    saved.session.spectrumHeight=72;
    saved.session.miniSpectrumHeight=19;
    saved.session.showSpectrum=false;
    require(saved.save(file),"save settings");
    Library restored;
    restored.load(file);
    require(restored.session.spectrumBands==23 && restored.session.spectrumStyle==spectrum::Style::fall && restored.session.flatSpectrum &&
            !restored.session.showSpectrum && restored.session.spectrumHeight==72 &&
            restored.session.miniSpectrumHeight==19,"restore spectrum");
    using enum spectrum::Style;
    struct Legacy { std::string_view extra; int bands; spectrum::Style style; };
    constexpr Legacy legacy[]{
        {"",16,mirror},{" 0 0",16,mirror},{" 98 1",16,mirror},{" nonsense",16,mirror},
        {" 8 0",8,mirror},{" 8 1 -1",8,mirror},{" 8 1 6",8,mirror},
        {" 8 1 0 -1 600",8,prism},{" 8 1 0",8,prism},{" 8 7 0 200 0",8,prism}
    };
    for (auto [extra,bands,style]:legacy) {
        std::ofstream(file)<<"MyMusic3 -1 -1 0 1.25 0.25 4 1\n"
                          <<"W 1 2 840 580 96 0 0 0 0 0 0.45 0 0 0 0.65 \"\" 1 4"<<extra<<'\n';
        require(restored.load(file) && restored.theme==4 && restored.session.darkTheme==4 &&
                restored.session.spectrumBands==bands && restored.session.spectrumStyle==style && !restored.session.flatSpectrum &&
                restored.session.lightTheme==1 && restored.session.showSpectrum==(extra!=" 8 0") &&
                restored.session.spectrumHeight==spectrum::mainHeight.initial &&
                restored.session.miniSpectrumHeight==spectrum::miniHeight.initial,"legacy or invalid settings");
    }
}
}

int main() {
    winrt::init_apartment();
    auto dir=fs::temp_directory_path()/(L"MyMusic-spectrum-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    auto hwnd=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    int result=0;
    try {
        require(hwnd!=nullptr,"test window");
        for (auto rate:{8000u,44100u,48000u,96000u,192000u}) {
            checkSignal(rate,1);
            checkSignal(rate,2);
        }
        checkHann();
        settings(dir/L"state");
        wave(dir/L"tones.wav");
        playback(hwnd,dir/L"tones.wav");
        std::cout<<"Spectrum tests passed\n";
    } catch (const winrt::hresult_error& e) {
        std::cerr<<"audio error "<<std::hex<<e.code().value<<'\n';
        result=1;
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        result=1;
    }
    DestroyWindow(hwnd);
    winrt::uninit_apartment();
    std::error_code ec;
    fs::remove_all(dir,ec);
    return result;
}
