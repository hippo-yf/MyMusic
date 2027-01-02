#pragma once
#include <windows.h>
#include <winrt/base.h>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stop_token>
namespace archives { class Reader; }

// Background probes share read/write/delete access with the player, tag
// editors and Explorer. A short metadata read must not block a rename.
namespace media_file {
struct Remote {
    std::shared_ptr<archives::Reader> reader;
    uint64_t size{};
    explicit operator bool() const {return !!reader;}
};
struct File {
    winrt::file_handle handle;
    std::shared_ptr<archives::Reader> archive;
    uint64_t size{},modified{};
    explicit File(const std::filesystem::path& path,std::stop_token stop={},const Remote& remote={});
    explicit operator bool() const {return handle || archive;}
    void close() {handle.close();archive.reset();}
};

bool readAt(const File& file,uint64_t offset,void* data,DWORD count,DWORD& got);
}
