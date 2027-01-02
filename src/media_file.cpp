#include "media_file.h"
#include "archive.h"
#include "navidrome.h"

media_file::File::File(const std::filesystem::path& path,std::stop_token stop,const Remote& remote) {
    if (navidrome::remote(path)) {
        archive=remote.reader;
        size=remote.size;
        if (!archive) SetLastError(ERROR_FILE_NOT_FOUND);
        return;
    }
    if (archives::inside(path)) {
        FileStamp stamp;
        archive=archives::open(path,stamp,stop);
        if (archive) {
            size=stamp.bytes;
            modified=stamp.modified;
        } else SetLastError(stop.stop_requested()?ERROR_CANCELLED:
                            stamp.modified?ERROR_INVALID_DATA:ERROR_FILE_NOT_FOUND);
        return;
    }
    handle.attach(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                              nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (handle && GetFileInformationByHandle(handle.get(),&info)) {
        size=uint64_t(info.nFileSizeHigh)<<32 | info.nFileSizeLow;
        modified=uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32 | info.ftLastWriteTime.dwLowDateTime;
    }
}

bool media_file::readAt(const File& file,uint64_t offset,void* data,DWORD count,DWORD& got) {
    if (file.archive) return archives::readAt(*file.archive,offset,data,count,got);
    OVERLAPPED at{};
    at.Offset=static_cast<DWORD>(offset);
    at.OffsetHigh=static_cast<DWORD>(offset>>32);
    return ReadFile(file.handle.get(),data,count,&got,&at)!=FALSE;
}
