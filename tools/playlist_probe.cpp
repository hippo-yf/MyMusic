// Repeatable storage benchmark. The synthetic paths never need to exist.
#include "library.h"
#include <windows.h>
#include <winrt/base.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
static double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
static void populate(Library& lib,int count) {
    lib.groups.reserve((count+249)/250);
    for (int i=0;i<count;++i) {
        if (i%250==0) {
            auto& group=lib.create(L"有声书 第"+std::to_wstring(i/250+1)+L"卷");
            group.items.reserve(250);
            group.folders.push_back({fs::path(L"J:\\MyMusic 测试\\分类")/group.name,true,123456u+i});
            group.expanded=i%1000==0;
            group.current=0;
        }
        auto& group=lib.groups.back();
        auto& t=group.items.emplace_back();
        t.title=L"第"+std::to_wstring(i%250+1)+L"章 - 漫长的旅途 "+std::to_wstring(789541u*(i+1));
        t.path=group.folders.front().root/(t.title+L".m4a");
        t.artist=L"演播者 "+std::to_wstring(i/250%45+1);
        t.duration=30.125+(i*937u%60000)*.01;
        t.info={5000000ULL+i*314159u%34000000,128000,44100,2,16};
        t.modified=134000000000000000ULL+i*3745789497ULL;
        t.fileId=123456789013ULL+i*98567ULL;
        t.cached=t.coverKnown=true;
        char key[65]{};
        for (int j=0;j<8;++j)
            std::snprintf(key+8*j,9,"%08x",((i/250+1)*8277891u)^(0x471ed789u*(j+1)));
        t.setCoverKey(key,i%250?&group.items[group.items.size()-2]:nullptr);
        if (i%4==0) t.level={.025+(i*391u%17000)*1e-5,.86,true};
    }
    lib.activeId=lib.groups.back().id;
    lib.session.position=18.225;
}
int main(int argc,char** argv) {
    winrt::init_apartment();
    const int count=argc>1?std::stoi(argv[1]):100000;
    const int runs=argc>2?std::stoi(argv[2]):5;
    if (count<1 || count>5000000 || runs<1 || runs>100) return 2;
    auto dir=fs::temp_directory_path()/(L"MyMusic-playlist-probe-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 3;
    const auto file=dir/L"bench.playlist";
    Library lib;
    populate(lib,count);
    std::vector<double> write,read;
    for (int i=0;i<runs;++i) {
        lib.session.position=18.225+i; // Always measure a real write, even on a warm cache.
        auto start=Clock::now();
        if (!lib.save(file)) return 4;
        write.push_back(elapsed(start));
        Library copy;
        start=Clock::now();
        copy.load(file);
        read.push_back(elapsed(start));
        if (copy.groups.size()!=lib.groups.size() || !copy.current() || copy.current()->path!=lib.current()->path ||
            copy.session.position!=lib.session.position) return 5;
        for (size_t j=0;j<lib.groups.size();++j) {
            const auto& a=lib.groups[j];
            const auto& b=copy.groups[j];
            if (a.size()!=b.size() || a.items.back().coverKey()!=b.items.back().coverKey() ||
                a.items.back().path!=b.items.back().path) return 6;
        }
    }
    std::sort(write.begin(),write.end());
    std::sort(read.begin(),read.end());
    std::printf("%d tracks, %d runs, %llu bytes, median write %.2f ms, median read %.2f ms\n",
                count,runs,static_cast<unsigned long long>(fs::file_size(file)),write[runs/2],read[runs/2]);
    fs::remove(file);
    fs::remove(dir);
}
