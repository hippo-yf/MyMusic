// Exercise the real portable player in isolated folders, without showing it.
#include <windows.h>
#include "library.h"
#include "wave.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace fs=std::filesystem;
using Process=std::unique_ptr<void,decltype(&CloseHandle)>;
static void require(bool ok,const char* what) {
    if (!ok) throw std::runtime_error(what);
}

static Process launch(const fs::path& exe,std::wstring args={}) {
    STARTUPINFOW startup{};
    startup.cb=sizeof(startup);
    startup.dwFlags=STARTF_USESHOWWINDOW;
    startup.wShowWindow=SW_HIDE;
    PROCESS_INFORMATION info{};
    auto command=L"\""+exe.wstring()+L"\" "+args;
    require(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,
                           exe.parent_path().c_str(),&startup,&info)!=FALSE,"create test process");
    CloseHandle(info.hThread);
    return Process(info.hProcess,CloseHandle);
}

static DWORD player(const fs::path& exe,bool close=false) {
    HWND window=nullptr;
    while ((window=FindWindowExW(nullptr,window,L"MyMusic.LocalPlayer",nullptr))) {
        DWORD id{};
        GetWindowThreadProcessId(window,&id);
        Process process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,id),CloseHandle);
        wchar_t path[32768];
        DWORD length=32768;
        if (!process || !QueryFullProcessImageNameW(process.get(),0,path,&length) ||
            _wcsicmp(exe.c_str(),path)!=0) continue;
        if (close) {
            PostMessageW(window,WM_CLOSE,0,0);
            WaitForSingleObject(process.get(),5000);
        }
        return id;
    }
    return 0;
}

int wmain(int argc,wchar_t** argv) try {
    if (argc!=5) return 2;
    // Another desktop in this session can hold the single-instance mutex
    // without exposing a window to FindWindow. Leave that player alone too.
    if (FindWindowW(L"MyMusic.LocalPlayer",nullptr)) return 77;
    if (auto instance=OpenMutexW(SYNCHRONIZE,FALSE,L"Local\\MyMusic.LocalPlayer")) {
        CloseHandle(instance);
        return 77;
    }
    if (GetLastError()==ERROR_ACCESS_DENIED) return 77;
    const auto temp=fs::canonical(fs::temp_directory_path());
    const auto root=temp/(L"MyMusic 更新 "+std::to_wstring(GetCurrentProcessId()));
    require(fs::create_directory(root),"unique update test directory");
    const auto exe=root/L"bin"/L"MyMusic.exe",other=root/L"other"/L"MyMusic.exe";
    const auto playlist=exe.parent_path()/L"MyMusic.playlist";
    auto sync=[&] {
        auto process=launch(argv[1],L"\"-DPLAYER="+std::wstring(argv[4])+L"\" \"-DBIN_DIR="+
                            exe.parent_path().wstring()+L"\" \"-DSYNC_PLAYER="+argv[2]+L"\" -P \""+argv[3]+L"\"");
        DWORD result{};
        require(WaitForSingleObject(process.get(),20000)==WAIT_OBJECT_0 &&
                GetExitCodeProcess(process.get(),&result) && !result,"run portable sync");
    };
    try {
        sync();
        require(!player(exe) && fs::file_size(playlist)==0,"initial install stays closed");
        fs::create_directory(other.parent_path());
        fs::copy_file(exe,other);
        std::ofstream(other.parent_path()/L"MyMusic.playlist").close();
        // A trailing byte distinguishes this test build without changing its code.
        std::ofstream(exe,std::ios::binary|std::ios::app).put('1');
        const auto song=other.parent_path()/L"双击 文件 #1.WAV",next=root/L"另一首.wav";
        makeWave(song);
        makeWave(next);
        Library initial;
        initial.create(L"第一张").append({next});
        initial.groups.front().expanded=false;
        initial.create(L"第二张").append({next});
        initial.activeId=initial.groups.back().id;
        require(initial.save(playlist),"seed a file in two albums");
        auto original=launch(exe,L"\""+next.wstring()+L"\"");
        require(WaitForInputIdle(original.get(),5000)==0 && player(exe)==GetProcessId(original.get()),
                "primary player ready");
        auto forward=[&](const fs::path& path,const std::wstring& args) {
            auto secondary=launch(path,args);
            DWORD result{};
            require(WaitForSingleObject(secondary.get(),5000)==WAIT_OBJECT_0 &&
                    GetExitCodeProcess(secondary.get(),&result) && !result &&
                    player(exe)==GetProcessId(original.get()) && !player(other),
                    "secondary exits without creating a second player");
        };
        auto opened=[&](const fs::path& file) {
            const auto title=file.stem().wstring()+L" - MyMusic";
            for (int i=0;i<200;++i) {
                auto window=FindWindowW(L"MyMusic.LocalPlayer",title.c_str());
                DWORD id{};
                if (window && GetWindowThreadProcessId(window,&id) && id==GetProcessId(original.get())) return true;
                Sleep(25);
            }
            return false;
        };
        require(opened(next),"cold launch opens a file");
        forward(exe,{});
        require(opened(next),"activation without arguments keeps the selection");
        forward(other,L"\""+song.filename().wstring()+L"\" \""+next.wstring()+L"\"");
        require(opened(song),"open relative Unicode path in sender's directory");
        forward(exe,L"\""+next.wstring()+L"\"");
        require(opened(next) && fs::file_size(other.parent_path()/L"MyMusic.playlist")==0,
                "open another file in primary player only");
        sync();
        DWORD current{};
        for (int i=0;i<200 && !current;++i) {
            current=player(exe);
            if (!current) Sleep(25);
        }
        require(WaitForSingleObject(original.get(),0)==WAIT_OBJECT_0 && fs::file_size(playlist)>0,
                "old player saved its session before exiting");
        require(current && current!=GetProcessId(original.get()) && fs::file_size(exe)==fs::file_size(argv[4]),
                "updated player reopened");
        std::ofstream(exe.parent_path()/L"README.md")<<"test";
        sync();
        require(player(exe)==current && fs::file_size(exe.parent_path()/L"README.md")>4,
                "documentation-only sync keeps the player running");
        player(exe,true);
        Library loaded;
        require(loaded.load(playlist) && loaded.groups.size()==3 && loaded.current() &&
                loaded.current()->path==next && loaded.active()->name==L"第一张" && loaded.active()->expanded &&
                loaded.groups.back().items.at(0).path==next && loaded.defaultId==loaded.groups.front().id &&
                loaded.groups.front().size()==1 && loaded.groups.front().items.front().path==song,
                "forwarded files reuse the first matching album and only import unknown paths");
        auto unrelated=launch(other);
        require(WaitForInputIdle(unrelated.get(),5000)==0 && player(other)==GetProcessId(unrelated.get()),
                "other portable copy starts after primary exits");
        const auto saved=fs::last_write_time(playlist);
        std::ofstream(exe,std::ios::binary|std::ios::app).put('2');
        require(fs::file_size(exe)>fs::file_size(argv[4]),"changed executable while closed");
        sync();
        require(!player(exe) && fs::file_size(exe)==fs::file_size(argv[4]) &&
                fs::last_write_time(playlist)==saved,"closed player updates without launch or playlist writes");
        require(player(other)==GetProcessId(unrelated.get()),"other MyMusic.exe was not touched");
    } catch (...) {
        player(exe,true);
        player(other,true);
        throw;
    }
    player(other,true);
    require(fs::canonical(root).parent_path()==temp,"only remove the isolated test directory");
    fs::remove_all(root);
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
