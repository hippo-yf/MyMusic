#include "player.h"
#include "pcm_reader.h"
#include "seek_index.h"
#include "levels.h"
#include <winrt/base.h>
#include <winioctl.h>
#include <psapi.h>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>

namespace fs=std::filesystem;
constexpr unsigned MiB=1024*1024;
constexpr unsigned dataBytes=256*MiB, rate=48000;
constexpr double duration=double(dataBytes)/(4*rate);

void require(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// Exercise the tail lookup even on hosts without Web Media Extensions.
void oggPages(const fs::path& file) {
    auto page=[](uint64_t granule,uint32_t serial,uint32_t index,bool last) {
        std::string bytes(27,0);
        bytes.replace(0,4,"OggS");
        bytes[5]=last?4:0;
        std::memcpy(bytes.data()+6,&granule,8);
        std::memcpy(bytes.data()+14,&serial,4);
        std::memcpy(bytes.data()+18,&index,4);
        bytes[26]=static_cast<char>(255);
        bytes.append(254,static_cast<char>(255));
        bytes.push_back(1);
        bytes.append(254*255+1,'X');
        return bytes;
    };
    const auto prior=page(6*rate+312,9,18,false);
    auto last=page(10*rate+312,9,19,true);
    auto limit=[&] {
        std::ofstream(file,std::ios::binary)<<prior<<last;
        return oggSeekLimit(file,10,rate);
    };
    require(limit()==6,"two large Ogg pages with Opus pre-skip");
    last[14]=2;
    require(limit()==8,"ignore a different logical stream");
    last[14]=9;
    last.resize(42);
    require(limit()==8,"reject truncated Ogg segment table");
}

// 23 minutes of stereo audio. Only the last MiB contains a signal, so a
// prefix-only scan misses it. The other eleven windows are silent.
void fixture(const fs::path& path,unsigned audioSize=dataBytes) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr);
    require(file!=INVALID_HANDLE_VALUE,"create WAV");
    DWORD ignored{};
    DeviceIoControl(file,FSCTL_SET_SPARSE,nullptr,0,nullptr,0,&ignored,nullptr);
    CloseHandle(file);
    std::fstream out(path,std::ios::in|std::ios::out|std::ios::binary);
    auto put=[&](unsigned x,int n) {
        for (int i=0;i<n;++i) out.put(static_cast<char>(x>>(i*8)));
    };
    out<<"RIFF";put(36+audioSize,4);out<<"WAVEfmt ";put(16,4);
    put(1,2);put(2,2);put(rate,4);put(rate*4,4);
    put(4,2);put(16,2);out<<"data";put(audioSize,4);
    out.seekp(44+audioSize-MiB);
    for (unsigned i=0;i<MiB/4;++i) {put(16384,2);put(49152,2);}
    out.close();
    require(out.good(),"write WAV");
}

// 201 seconds gives 12 intervals of 3 seconds starting every 18 seconds.
// Loud signals in the gaps expose incorrect positions or extra samples.
void sampleByDuration(const fs::path& file,unsigned seconds) {
    constexpr unsigned hz=8000;
    const unsigned samples=hz*seconds, bytes=2*samples;
    std::ofstream out(file,std::ios::binary);
    auto put=[&](unsigned x,int n) {
        for (int i=0;i<n;++i) out.put(static_cast<char>(x>>(i*8)));
    };
    out<<"RIFF";put(36+bytes,4);out<<"WAVEfmt ";put(16,4);
    put(1,2);put(1,2);put(hz,4);put(hz*2,4);put(2,2);put(16,2);
    out<<"data";put(bytes,4);
    for (unsigned i=0;i<samples;++i) {
        unsigned index=i/(18*hz);
        unsigned pos=i%(18*hz);
        // Each window has a different amplitude and a louder final second.
        const unsigned body=index==5?32:(index+1)*1024;
        unsigned value=pos<2*hz?body:(pos<3*hz?16384:30000);
        put(value,2);
    }
    out.close();
    auto level=measureFile(file);
    if (seconds==201) {
        // Sum of the first twelve squares is 650. Window six contains
        // two seconds of near silence, so only 34 of 36 seconds contribute.
        const double expected=std::sqrt((2.*(650-36)/(32*32)+12*.25)/34);
        std::cout<<"12 windows, RMS="<<level.rms<<" expected="<<expected<<std::endl;
        require(level.sampled && std::abs(level.rms-expected)<1e-6 && std::abs(level.peak-.5)<1e-6,
                "12 three-second windows including both ends, no audio from gaps");
    } else if (seconds==181) {
        require(level.measured() && level.sampled,"just over three minutes triggers sampling");
    } else {
        require(level.measured() && !level.sampled && std::abs(level.peak-30000./32768)<1e-6,
                "exactly three minutes below 5 MiB is analyzed in full");
    }
}

SIZE_T peakMemory() {
    PROCESS_MEMORY_COUNTERS counters{};
    winrt::check_bool(GetProcessMemoryInfo(GetCurrentProcess(),&counters,sizeof(counters)));
    return counters.PeakWorkingSetSize;
}

void exercise(HWND hwnd,const fs::path& path) {
    const auto before=peakMemory();
    Player player(hwnd);
    uint64_t highWater=0;
    MSG end{};
    auto wait=[&](auto predicate,const char* message) {
        const auto deadline=GetTickCount64()+5000;
        while (GetTickCount64()<deadline) {
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                if (msg.message==Player::ended) end=msg;
                if (msg.message==Player::failed) winrt::check_hresult(static_cast<HRESULT>(msg.lParam));
                DispatchMessageW(&msg);
            }
            auto state=player.state();
            require(state.queuedBytes<=Player::maxQueueBytes,"queued audio exceeds cap");
            highWater=std::max(highWater,state.queuedBytes);
            if (predicate(state)) return;
            MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
        }
        throw std::runtime_error(message);
    };
    winrt::check_hresult(player.open(path,0));
    wait([](auto s){return s.queuedBytes==614400;},"prefill paused stereo queue");
    auto start=player.state();
    require(std::abs(start.duration-duration)<.01 && !start.lastBlock && start.seconds==0,
            "long file remains at beginning");
    const auto level=measureFile(path);
    std::cout<<"sampled RMS="<<level.rms<<" peak="<<level.peak<<std::endl;
    require(level.sampled && std::abs(level.rms-.5)<1e-6 && std::abs(level.peak-.5)<1e-6,"ignore 11 sampled silent intervals and keep the tail");
    require(!player.state().lastBlock && player.state().queuedBytes==start.queuedBytes,
            "paused PCM prefetch bounded during independent analysis");
    winrt::check_hresult(player.play(true));
    auto then=GetTickCount64();
    wait([](auto s){return s.seconds>.6;},"play stereo");
    require(std::abs(player.state().seconds-double(GetTickCount64()-then)/1000)<.2,"stereo time in frames");
    winrt::check_hresult(player.play(false));
    for (int i=1;i<=12;++i) winrt::check_hresult(player.seek(duration*i/13));
    winrt::check_hresult(player.seek(duration-.75));
    wait([](auto s){return s.lastBlock;},"seek to last block");
    auto tail=player.state();
    require(std::abs(tail.seconds-(duration-.75))<.01 && tail.queuedBytes>200000,
            "seek flushes old frames and reads tail");
    winrt::check_hresult(player.seek(tail.duration));
    winrt::check_hresult(player.play(true));
    wait([&](auto){return end.message==Player::ended;},"seek to exact end");
    require(player.acceptsEnd(end.wParam,end.lParam),"accept current completion");
    winrt::check_hresult(player.play(false));
    winrt::check_hresult(player.seek(duration-.5));
    wait([](auto s){return s.lastBlock && s.queuedBytes>0;},"seek back into final segment");
    require(!player.acceptsEnd(end.wParam,end.lParam),"ignore delayed end from before seek");
    winrt::check_hresult(player.seek(0.));
    wait([](auto s){return !s.lastBlock && s.queuedBytes>=480000;},"restart from beginning");
    player.close();
    const auto peak=peakMemory();
    std::cout<<"file MiB="<<dataBytes/MiB<<" max queued bytes="<<highWater
             <<" peak process working set MiB="<<double(peak)/MiB
             <<" increase MiB="<<double(peak-before)/MiB<<std::endl;
    require(peak-before<112*MiB,"working set grew with track size");
}

int main() {
    winrt::init_apartment();
    auto temp=fs::temp_directory_path()/(L"MyMusic-stream-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(temp)) return 2;
    auto hwnd=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    int result=0;
    try {
        require(hwnd!=nullptr,"message window");
        oggPages(temp/L"pages.ogg");
        auto path=temp/L"long stereo.wav";
        fixture(path);
        exercise(hwnd,path);
        sampleByDuration(temp/L"long mono.wav",201);
        sampleByDuration(temp/L"three minutes.wav",180);
        sampleByDuration(temp/L"over three minutes.wav",181);
        auto shortFile=temp/L"size alone.wav";
        fixture(shortFile,5*MiB-44);
        require(fs::file_size(shortFile)==5*MiB,"exact size fixture");
        auto bySize=measureFile(shortFile);
        // This file is shorter than 36 s. The leading edge of its signal
        // can share a 20 ms gate with a fraction of the preceding silence.
        require(bySize.sampled && bySize.peak==.5 && bySize.rms>.499 && bySize.rms<=.5,
                "5 MiB triggers short disjoint windows below three minutes");
        auto below=temp/L"under threshold.wav";
        fixture(below,5*MiB-48);
        auto bySizeBelow=measureFile(below);
        require(bySizeBelow.measured() && !bySizeBelow.sampled,"file just below 5 MiB uses entire recording");
        std::cout<<"OK\n";
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        result=1;
    }
    DestroyWindow(hwnd);
    winrt::uninit_apartment();
    std::error_code ec;
    fs::remove_all(temp,ec);
    return result;
}
