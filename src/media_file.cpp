#include "media_file.h"
#include "archive.h"

media_file::File::File(const std::filesystem::path& path,std::stop_token stop) {
    if (archives::inside(path)) {
        FileStamp stamp;
        memory=archives::read(path,stamp,stop);
        if (memory) {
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
