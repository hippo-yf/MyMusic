// Manual test for create_format_samples.py or dsd_tests --fixtures.
// Use the same core as MyMusic. No bundled codec, user playlist or visible UI.
#include "app.h"
#include "dsd_reader.h"
#include "pcm_reader.h"
#include "player.h"
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>

namespace fs=std::filesystem;
namespace {
struct Result {
    unsigned rate{},channels{};
    double decoded{},duration{},rms{-1},peak{},seekOrigin{-1},correlation{};
    bool stereo{},opened{},play{},pause{},resume{},speed{},ended{},seek{};
    HRESULT decoderError{},seekError{},playbackError{};
    const char* stage="open";

    bool pass() const {
        return stereo && rms>0 && opened && play && pause && resume && speed && ended && seek &&
               std::abs(duration-decoded)<.15 && std::abs(seekOrigin-4.)<.15 && correlation>.9;
    }
};

void decode(const fs::path& file,Result& r) {
    try {
        PcmReader reader(file);
        r.rate=reader.rate();
        r.channels=reader.channels();
        if (r.channels!=2 || r.rate!=(dsd::isFile(file)?dsd::pcmRate:48000)) return;
        std::array<float,PcmReader::blockBytes/sizeof(float)> block;
        uint64_t frames=0;
        double power[2][2]{};
        while (auto n=reader.read(block,{})) {
            for (size_t i=0;i<n;i+=2,++frames) {
                // Leave margins for encoder delay and padding.
                auto second=frames/r.rate;
                auto offset=frames%r.rate;
                if (second>1 || offset<r.rate/10 || offset>=r.rate*65/100) continue;
                for (int c=0;c<2;++c) power[second][c]+=double(block[i+c])*block[i+c];
            }
        }
        r.decoded=static_cast<double>(frames)/r.rate;
        r.stereo=reader.atEnd() && std::abs(r.decoded-8)<.3 &&
                 power[0][0]>1 && power[1][1]>1 &&
                 power[0][0]>64*power[0][1] && power[1][1]>64*power[1][0];
    } catch (...) {r.decoderError=winrt::to_hresult().value;return;}

    // The playback clock starts at the requested time. Independently count
    // the decoded frames remaining after a seek to check the actual offset.
    try {
        PcmReader reader(file);
        std::array<float,PcmReader::blockBytes/sizeof(float)> block;
        reader.read(block,{});
        reader.seek(4.);
        uint64_t remaining=0;
        std::array<float,PcmReader::blockBytes/sizeof(float)> probe{};
        while (auto n=reader.read(block,{})) {
            if (remaining==block.size()) probe=block;
            remaining+=n;
        }
        if (!reader.atEnd() || remaining<2*block.size()) return;
        const auto total=static_cast<uint64_t>(std::llround(r.decoded*r.rate))*r.channels;
        if (total<remaining) return;
        r.seekOrigin=static_cast<double>(total-remaining)/(r.channels*r.rate);

        // Match the second post-seek PCM block against a sequential decode
        // to verify that the frame count identifies the correct music.
        PcmReader original(file);
        for (uint64_t skip=total-remaining+block.size();skip;) {
            const auto n=original.read(std::span(block).first(std::min<uint64_t>(skip,block.size())),{});
            if (!n) return;
            skip-=n;
        }
        if (original.read(block,{})!=probe.size()) return;
        double a=0,b=0,dot=0;
        for (size_t i=0;i<probe.size();++i) {
            a+=double(block[i])*block[i];
            b+=double(probe[i])*probe[i];
            dot+=double(block[i])*probe[i];
        }
        if (a>0 && b>0) r.correlation=dot/std::sqrt(a*b);
    } catch (...) {r.seekError=winrt::to_hresult().value;}
}

void play(Player& player,HWND window,const fs::path& file,Result& r) {
    auto wait=[&](auto ready,ULONGLONG time=5000) {
        const auto limit=GetTickCount64()+time;
        do {
            MSG m{};
            while (PeekMessageW(&m,window,WM_APP,WM_APP+32,PM_REMOVE)) {
                if (!player.accepts(m.wParam)) continue;
                if (m.message==Player::failed) winrt::throw_hresult(static_cast<HRESULT>(m.lParam));
                if (m.message==Player::opened) r.opened=true;
                if (m.message==Player::ended && player.acceptsEnd(m.wParam,m.lParam)) r.ended=true;
            }
            if (ready(player.state())) return;
            MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
        } while (GetTickCount64()<limit);
        winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    };
    try {
        winrt::check_hresult(player.open(file,0.));
        wait([&](auto){return r.opened;},8000);
        r.duration=player.state().duration;
        if (player.state().gain!=0.) winrt::throw_hresult(E_UNEXPECTED);
        r.stage="play";
        winrt::check_hresult(player.play(true));
        wait([](auto s){return s.playing && s.seconds>.25;});
        r.play=true;
        if (dsd::isFile(file)) {
            r.stage="spectrum";
            wait([&](auto){
                const auto bars=player.spectrumAtPlayback(16);
                return *std::max_element(bars.begin(),bars.end())>0;
            });
            r.stage="equalizer";
            Bands eq{2,-3,1,0};
            for (auto mode:{EqMode::cascade,EqMode::fittedIir,EqMode::minimumPhaseFir}) {
                eq.mode=mode;
                winrt::check_hresult(player.setBands(eq));
            }
        }
        r.stage="pause";
        winrt::check_hresult(player.play(false));
        const auto then=GetTickCount64();
        const auto paused=player.state().seconds;
        wait([&](auto){return GetTickCount64()-then>150;});
        auto state=player.state();
        r.pause=!state.playing && std::abs(state.seconds-paused)<.05;
        r.stage="resume";
        winrt::check_hresult(player.play(true));
        wait([&](auto s){return s.playing && s.seconds>paused+.2;});
        r.resume=true;
        r.stage="speed";
        const bool preserve=dsd::isFile(file);
        winrt::check_hresult(player.setRate(3.,preserve));
        const auto start=player.state().seconds;
        const auto at=GetTickCount64();
        wait([&](auto){return GetTickCount64()-at>=500;});
        state=player.state();
        r.speed=state.keepPitch==preserve && std::abs(state.rate-3.)<.001 &&
                std::abs(state.seconds-start-.003*(GetTickCount64()-at))<.35;
        r.stage="end";
        wait([&](auto){return r.ended;},9000);
        winrt::check_hresult(player.play(false));
        if (std::abs(player.state().seconds-8.)>.3) {
            r.ended=false;
            winrt::throw_hresult(E_UNEXPECTED);
        }

        // A failed seek must not obscure whether ordinary playback reached EOF.
        r.stage="seek";
        if (!player.state().canSeek || r.duration<4.5) winrt::throw_hresult(E_NOTIMPL);
        winrt::check_hresult(player.setRate(1.));
        winrt::check_hresult(player.seek(4.));
        wait([](auto s){return s.queuedBytes && std::abs(s.seconds-4.)<.05;});
        winrt::check_hresult(player.play(true));
        wait([](auto s){return s.playing && s.seconds>=4.25;});
        r.seek=player.state().seconds<4.75;
        r.stage="done";
    } catch (...) {r.playbackError=winrt::to_hresult().value;}
    player.close();
}
}

int wmain(int argc,wchar_t** argv) {
    const bool oggOnly=argc==3 && std::wstring_view(argv[2])==L"--ogg";
    const bool dsdOnly=argc==3 && std::wstring_view(argv[2])==L"--dsd";
    if (argc!=2 && !oggOnly && !dsdOnly) {
        std::cerr<<"Usage: format_tests <clip directory> [--ogg|--dsd]\n";
        return 2;
    }
    winrt::init_apartment();
    auto hwnd=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    if (!hwnd) return 2;
    const int expectedFiles=oggOnly?3:dsdOnly?6:12;
    int passed=0;
    {
        Playlist tracks;
        auto paths=collectAudio({fs::absolute(argv[1])},false);
        if (oggOnly) std::erase_if(paths,[](const auto& path){return !isOggAudio(path);});
        if (dsdOnly) std::erase_if(paths,[](const auto& path){return !dsd::isFile(path);});
        tracks.append(paths);
        std::cout<<"Imported "<<tracks.size()<<" files. Device gain = 0.\n";
        Player player(hwnd);
        Imports importer(hwnd);
        for (const auto& track:tracks.items) {
            const auto& path=track.path;
            if (dsdOnly) {
                std::optional<Details> source;
                importer.details(path,{},[&](Details result){source=std::move(result);});
                const auto limit=GetTickCount64()+5000;
                while (!source && GetTickCount64()<limit) {
                    importer.deliver();
                    if (!source) Sleep(5);
                }
                if (!source || source->info.bits!=1 || source->info.channels!=2 || source->seconds!=8. ||
                    source->info.bitrate!=2*source->info.sampleRate) return 1;
                Track item;
                item.path=path;
                item.info=source->info;
                const auto label=formatInfo(item);
                if (label.find(path.stem().native())==std::wstring::npos || label.find(L"MHz")==std::wstring::npos)
                    return 1;
            }
            Result result;
            decode(path,result);
            auto level=measureFile(path);
            result.rms=level.rms;
            result.peak=level.peak;
            play(player,hwnd,path,result);
            const bool pass=result.pass() && (!(dsdOnly || isOggAudio(path)) ||
                (result.decoded==8. && std::abs(result.duration-8.)<.5/result.rate && result.seekOrigin==4.));
            if (pass) ++passed;
            std::cout<<std::fixed<<std::setprecision(5)
                     <<winrt::to_string(path.filename().native())
                     <<" rate="<<result.rate<<" channels="<<result.channels
                     <<" decoded="<<result.decoded<<" stereo="<<result.stereo
                     <<" rms="<<result.rms<<" peak="<<result.peak<<" duration="<<result.duration
                     <<" open="<<result.opened<<" play="<<result.play<<" pause="<<result.pause
                     <<" resume="<<result.resume<<" speed="<<result.speed<<" end="<<result.ended
                     <<" seek="<<result.seek<<" seekOrigin="<<result.seekOrigin<<" corr="<<result.correlation<<" stage="<<result.stage
                     <<std::hex<<" decoderHR=0x"<<static_cast<unsigned long>(result.decoderError)
                     <<" seekHR=0x"<<static_cast<unsigned long>(result.seekError)
                     <<" playerHR=0x"<<static_cast<unsigned long>(result.playbackError)
                     <<std::dec<<" "<<(pass?"PASS":"CHECK")<<std::endl;
        }
        std::cout<<passed<<" complete passes out of "<<tracks.size()<<std::endl;
        if (tracks.size()!=expectedFiles) passed=0;
    }
    DestroyWindow(hwnd);
    winrt::uninit_apartment();
    return passed==expectedFiles?0:1;
}
