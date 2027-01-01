#pragma once
#include <windows.h>
#include <winrt/base.h>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stop_token>
#include <algorithm>
#include <cstring>

// Background probes share read/write/delete access with the player, tag
// editors and Explorer. A short metadata read must not block a rename.
namespace media_file {
struct File {
    winrt::file_handle handle;
    std::shared_ptr<const unsigned char[]> memory;
    uint64_t size{},modified{};
    explicit File(const std::filesystem::path& path,std::stop_token stop={});
    explicit operator bool() const {return handle || memory;}
    void close() {handle.close();memory.reset();}
};

inline bool readAt(const File& file,uint64_t offset,void* data,DWORD count,DWORD& got) {
    if (file.memory) {
        got=offset<file.size?static_cast<DWORD>(std::min<uint64_t>(count,file.size-offset)):0;
        if (got) std::memcpy(data,file.memory.get()+offset,got);
        return true;
    }
    OVERLAPPED at{};
    at.Offset=static_cast<DWORD>(offset);
    at.OffsetHigh=static_cast<DWORD>(offset>>32);
    return ReadFile(file.handle.get(),data,count,&got,&at)!=FALSE;
}
}
