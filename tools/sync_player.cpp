// Build-time helper only. Never ship this executable in the portable folder.
#include <windows.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>

namespace fs=std::filesystem;
using Process=std::unique_ptr<void,decltype(&CloseHandle)>;
static constexpr int trayState=SW_MAX+1;

static void fail(const char* message,DWORD error=GetLastError()) {
    throw std::system_error(static_cast<int>(error),std::system_category(),message);
}

// Match the actual image, not just the window title or the executable name.
// This also covers a minimized or hidden player and other open checkouts.
static void closePlayer(const fs::path& target,int& show) {
    HWND window=nullptr;
    while ((window=FindWindowExW(nullptr,window,L"MyMusic.LocalPlayer",nullptr))) {
        DWORD id{};
        GetWindowThreadProcessId(window,&id);
        Process process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,id),CloseHandle);
        if (!process) continue;
        std::wstring image(32768,L'\0');
        DWORD size=static_cast<DWORD>(image.size());
        if (!QueryFullProcessImageNameW(process.get(),0,image.data(),&size)) continue;
        image.resize(size);
        if (CompareStringOrdinal(image.c_str(),-1,target.c_str(),-1,TRUE)!=CSTR_EQUAL) continue;

        // WM_CLOSE saves the playlist, playback position and window settings.
        const int state=GetPropW(window,L"MyMusic.InTray")?trayState:
            !IsWindowVisible(window)?SW_HIDE:IsIconic(window)?SW_SHOWMINNOACTIVE:SW_SHOWNORMAL;
        std::cout<<"Closing the portable MyMusic player for the update..."<<std::endl;
        if (!PostMessageW(window,WM_CLOSE,0,0)) fail("Cannot close the portable player");
        const auto result=WaitForSingleObject(process.get(),15000);
        if (result==WAIT_TIMEOUT) fail("MyMusic did not exit; keeping the current executable",ERROR_TIMEOUT);
        if (result!=WAIT_OBJECT_0) fail("Cannot wait for MyMusic to exit");
        if (show<0 || state==SW_SHOWNORMAL) show=state;
        window=nullptr; // The previous HWND is gone. Look for another instance.
    }
}

static void startPlayer(const fs::path& target,int show) {
    STARTUPINFOW startup{};
    startup.cb=sizeof(startup);
    startup.dwFlags=STARTF_USESHOWWINDOW;
    startup.wShowWindow=static_cast<WORD>(show==trayState?SW_HIDE:show);
    auto command=L"\""+target.wstring()+L"\" --tray";
    PROCESS_INFORMATION child{};
    // Do not inherit build output pipes or wait for the new player to close.
    if (!CreateProcessW(target.c_str(),show==trayState?command.data():nullptr,nullptr,nullptr,FALSE,0,nullptr,
                        target.parent_path().c_str(),&startup,&child))
        fail("Cannot reopen the portable player");
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    std::cout<<"Reopened the portable MyMusic player.\n";
}

int wmain(int argc,wchar_t** argv) try {
    if (argc!=3) return 2;
    const auto target=fs::canonical(argv[2]);
    const auto staged=target.wstring()+L"."+std::to_wstring(GetCurrentProcessId())+L".tmp";
    // Finish copying while the old player is still usable. Rename on the
    // same volume so a failed copy cannot leave a partially written EXE.
    if (!CopyFileW(argv[1],staged.c_str(),TRUE)) fail("Cannot stage MyMusic.exe");
    int show=-1;
    try {
        for (int attempt=0;;++attempt) {
            closePlayer(target,show);
            if (MoveFileExW(staged.c_str(),target.c_str(),MOVEFILE_REPLACE_EXISTING)) break;
            const DWORD error=GetLastError();
            // Startup and shutdown can briefly lock the file without a window.
            if (attempt>=40 || (error!=ERROR_SHARING_VIOLATION && error!=ERROR_ACCESS_DENIED))
                fail("Cannot replace MyMusic.exe",error);
            Sleep(50);
        }
    } catch (...) {
        DeleteFileW(staged.c_str());
        if (show>=0) startPlayer(target,show);
        throw;
    }
    if (show>=0) startPlayer(target,show);
    return 0;
} catch (const std::exception& e) {
    std::cerr<<"MyMusic sync: "<<e.what()<<'\n';
    return 1;
}
