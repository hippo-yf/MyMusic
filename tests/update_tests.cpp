#include "updates.h"
#include "mymusic_version.h"
#include <winrt/base.h>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace updates;
void require(bool ok,const char* why) {
    if (!ok) throw std::runtime_error(why);
}
void offline() {
    auto json=[](const std::wstring& tag) { return L"{\"tag_name\":\""+tag+L"\"}"; };
    auto same=parse(Host::github,json(L"" MYMUSIC_VERSION));
    require(same && !same->newer,"installed release");
    auto old=parse(Host::gitee,json(L"v0.99.100"));
    require(old && !old->newer,"older mirror");
    auto next=parse(Host::github,LR"({"tag_name":"v10.0.1","html_url":"https://example.org/untrusted"})");
    require(next && next->newer,"numeric version ordering");
    auto mirror=parse(Host::gitee,LR"({"tag_name":"1.10.2","prerelease":false})");
    require(mirror && mirror->newer,"Gitee stable release");
    Check check;
    constexpr std::wstring_view gh=L"https://github.com/hippo-yf/MyMusic/releases/latest";
    require(downloadPage(nullptr)==gh && downloadPage(&check)==gh,"download page always available");
    check.result=next;
    check.status=Status::newer;
    require(downloadPage(&check)==gh,"ignore server-supplied URLs");
    check.result=mirror;
    require(std::wstring_view(downloadPage(&check))==L"https://gitee.com/hippo-yf/MyMusic/releases",
            "mirror's download page");
    require(!parse(Host::github,LR"({"tag_name":"9.2.3","draft":true})") &&
            !parse(Host::github,LR"({"tag_name":"9.2.3","prerelease":true})") &&
            !parse(Host::github,LR"({"tag_name":42})") && !parse(Host::github,L"{}") &&
            !parse(Host::gitee,L"not JSON"),"invalid releases");
    for (auto tag:{L"",L"V",L"1",L"1.0",L"2.0.0.0",L"02.0.0",L"65536.0.1",L"2.0.-1",
                   L"2.0.0-beta",L"2.0.0/path",L"2.0.0?x",L"3..4",L"9999999999999.0.0"})
        require(!parse(Host::github,json(tag)),"unsafe or incomplete tag accepted");
}
// Explicit release verification only. Ordinary CTest runs stay offline.
void online() {
    bool ok=true;
    for (auto host:{Host::github,Host::gitee}) {
        auto release=fetch(host);
        std::wcout<<homepage(host)<<L" : "<<(release?release->tag:L"unavailable")<<std::endl;
        ok=ok && release && release->tag==L"" MYMUSIC_VERSION && !release->newer;
    }
    auto window=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    require(window!=nullptr,"test window");
    auto check=start(window);
    const auto deadline=GetTickCount64()+60000;
    MSG msg{};
    while (GetTickCount64()<deadline && !PeekMessageW(&msg,window,finished,finished,PM_REMOVE)) Sleep(25);
    DestroyWindow(window);
    require(msg.message==finished && check->status==Status::current && check->result &&
            check->result->tag==L"" MYMUSIC_VERSION,"asynchronous check failed");
    std::wcout<<L"async check OK ("<<check->result->tag<<L")"<<std::endl;
    require(ok,"published tag mismatch or release API unavailable");
}
}

int main(int argc,char** argv) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    try {
        offline();
        if (argc==2 && std::string_view(argv[1])=="--online") online();
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
    winrt::uninit_apartment();
}
