#pragma once
#include <windows.h>
#include <winrt/base.h>
#include <cstdint>
#include <filesystem>

// Background probes share read/write/delete access with the player, tag
// editors and Explorer. A short metadata read must not block a rename.
namespace media_file {
struct File {
    winrt::file_handle handle;
    uint64_t size{},modified{};
    explicit File(const std::filesystem::path& path):handle(CreateFileW(path.c_str(),GENERIC_READ,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)) {
        BY_HANDLE_FILE_INFORMATION info{};
        if (handle && GetFileInformationByHandle(handle.get(),&info)) {
            size=uint64_t(info.nFileSizeHigh)<<32 | info.nFileSizeLow;
            modified=uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32 | info.ftLastWriteTime.dwLowDateTime;
        }
    }
};

inline bool readAt(HANDLE file,uint64_t offset,void* data,DWORD count,DWORD& got) {
    OVERLAPPED at{};
    at.Offset=static_cast<DWORD>(offset);
    at.OffsetHigh=static_cast<DWORD>(offset>>32);
    return ReadFile(file,data,count,&got,&at)!=FALSE;
}
}
