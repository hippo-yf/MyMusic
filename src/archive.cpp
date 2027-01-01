// The 7-Zip input stream and extraction callbacks are shared with MyPic.
#include "archive.h"
#include "lyrics.h"
#include <windows.h>
#include <winrt/base.h>
#include <wrl/client.h>
#include <atomic>
#include <algorithm>
#include <bit>
#include <condition_variable>
#include <functional>
#include <thread>
#include <list>
#include <mutex>
#include <initguid.h>
#include "../third_party/7zip/CPP/7zip/Archive/IArchive.h"

namespace archives {
using Microsoft::WRL::ComPtr;
namespace {
using namespace NArchive::NExtract;
constexpr size_t maxMember = 512ull << 20;
constexpr size_t maxTarStream = 16ull << 30;
constexpr size_t maxNames = 16ull << 20;
constexpr UINT maxItems = 200000;

void requireOK(HRESULT hr) {
    if (hr != S_OK)
        throw FAILED(hr) ? hr : E_FAIL;
}

using CreateObjectFn = HRESULT(WINAPI *)(const GUID *, const GUID *, void **);
CreateObjectFn factory() {
    // Only load the bundled module. Never search the archive directory or PATH.
    static auto create = [] {
        wchar_t exe[32768];
        auto n = GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
        if (!n || n >= std::size(exe))
            throw E_FAIL;
        auto dll = Path(exe).replace_filename(L"7z.dll");
        auto module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module)
            throw HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
        auto proc = GetProcAddress(module, "CreateObject");
        if (!proc) {
            FreeLibrary(module);
            throw E_FAIL;
        }
        return std::bit_cast<CreateObjectFn>(proc);
    }();
    return create;
}

template<class Derived, class Interface, const GUID &iid, const GUID &base>
class Callback : public Interface {
    std::atomic<ULONG> refs{1};
  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) noexcept override {
        *out = nullptr;
        if (id != IID_IUnknown && id != iid && id != base)
            return E_NOINTERFACE;
        *out = static_cast<Interface *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        auto n = --refs;
        if (!n)
            delete static_cast<Derived *>(this);
        return n;
    }
};

class Input final : public Callback<Input, IInStream, IID_IInStream, IID_ISequentialInStream> {
    HANDLE file;
  public:
    std::stop_token stop;
    explicit Input(const Path &path) {
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            throw HRESULT_FROM_WIN32(GetLastError());
    }
    ~Input() { CloseHandle(file); }
    HRESULT STDMETHODCALLTYPE Read(void *data, UInt32 size, UInt32 *done) noexcept override {
        DWORD n = 0;
        if (done)
            *done = 0;
        if (stop.stop_requested())
            return E_ABORT;
        if (!ReadFile(file, data, size, &n, nullptr))
            return HRESULT_FROM_WIN32(GetLastError());
        if (done)
            *done = n;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 origin, UInt64 *pos) noexcept override {
        LARGE_INTEGER delta{}, result{};
        delta.QuadPart = offset;
        if (!SetFilePointerEx(file, delta, &result, origin))
            return HRESULT_FROM_WIN32(GetLastError());
        if (pos)
            *pos = result.QuadPart;
        return S_OK;
    }
};

class Output final : public Callback<Output, ISequentialOutStream, IID_ISequentialOutStream, IID_ISequentialOutStream> {
  public:
    winrt::file_handle pipe;
    std::shared_ptr<BYTE[]> bytes;
    size_t capacity{};
    size_t written = 0;
    std::stop_token stop;
    HRESULT STDMETHODCALLTYPE Write(const void *data, UInt32 size, UInt32 *done) noexcept override {
        if (done)
            *done = 0;
        if (stop.stop_requested())
            return E_ABORT;
        if (size > capacity - written)
            return E_FAIL;
        if (pipe && size) {
            DWORD wrote{};
            if (!WriteFile(pipe.get(),data,size,&wrote,nullptr) || wrote!=size) return E_ABORT;
        } else if (size)
            memcpy(bytes.get() + written, data, size);
        written += size;
        if (done)
            *done = size;
        return S_OK;
    }
};

class Extract final : public Callback<Extract, IArchiveExtractCallback, IID_IArchiveExtractCallback, IID_IProgress> {
  public:
    std::function<void(UInt32)> visit;
    ComPtr<Output> output;
    UInt32 target=UINT32_MAX;
    bool current = false, ok = false, stopAfterTarget = false;
    HRESULT STDMETHODCALLTYPE SetTotal(UInt64) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64 *) noexcept override {
        return output->stop.stop_requested() ? E_ABORT : S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStream(UInt32 index, ISequentialOutStream **stream, Int32 mode) noexcept override {
        *stream = nullptr;
        current = index == target && mode == NAskMode::kExtract;
        if (output->stop.stop_requested())
            return E_ABORT;
        if (visit) try {visit(index);}
        catch (HRESULT hr) {return hr;}
        catch (...) {return E_FAIL;}
        // Solid archives may traverse earlier members. Discard their output.
        if (current) {
            *stream = output.Get();
            (*stream)->AddRef();
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PrepareOperation(Int32) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetOperationResult(Int32 result) noexcept override {
        if (current)
            ok = result == NOperationResult::kOK;
        if (current && ok && stopAfterTarget) return E_ABORT;
        return result == NOperationResult::kOK ? S_OK : E_FAIL;
    }
};

struct Property : PROPVARIANT {
    Property(IInArchive *reader, UInt32 index, PROPID key) {
        PropVariantInit(this);
        requireOK(reader->GetProperty(index, key, this));
    }
    ~Property() { PropVariantClear(this); }
    bool yes() const { return vt == VT_BOOL && boolVal != VARIANT_FALSE; }
};

struct Archive {
    ComPtr<Input> input;
    ComPtr<IInArchive> reader;
    ~Archive() { if (reader) reader->Close(); }
};

constexpr BYTE tarFormat=0xee,gzipFormat=0xef;
ComPtr<IInArchive> handler(BYTE id) {
    GUID cls = {0x23170f69, 0x40c1, 0x278a, {0x10, 0, 0, 1, 0x10, id, 0, 0}};
    ComPtr<IInArchive> reader;
    requireOK(factory()(&cls,&IID_IInArchive,reinterpret_cast<void **>(reader.GetAddressOf())));
    return reader;
}

bool isGzip(const Path& path) {
    const auto ext=path.extension();
    return !_wcsicmp(ext.c_str(),L".gz") || !_wcsicmp(ext.c_str(),L".tgz");
}
bool isTar(const Path& path) {return !_wcsicmp(path.extension().c_str(),L".tar");}

// Gzip pushes bytes to an output stream. The sequential tar handler pulls
// them from an input stream. A bounded pipe joins the two without keeping a
// decompressed copy of the album, in memory or on disk.
class PipeInput final : public Callback<PipeInput,ISequentialInStream,IID_ISequentialInStream,IID_ISequentialInStream> {
public:
    winrt::file_handle pipe;
    HRESULT STDMETHODCALLTYPE Read(void* data,UInt32 size,UInt32* done) noexcept override {
        DWORD n{};
        const bool ok=ReadFile(pipe.get(),data,size,&n,nullptr)!=FALSE;
        if (done) *done=n;
        return ok || GetLastError()==ERROR_BROKEN_PIPE?S_OK:E_FAIL;
    }
};

void streamTar(IInArchive* gzip,Extract* job,std::function<void(IInArchive*,UInt32)> visit={}) {
    ComPtr<PipeInput> input;
    input.Attach(new PipeInput);
    ComPtr<Extract> inflate;
    inflate.Attach(new Extract);
    inflate->output.Attach(new Output);
    inflate->target=0;
    inflate->output->stop=job->output->stop;
    inflate->output->capacity=maxTarStream;
    if (!CreatePipe(input->pipe.put(),inflate->output->pipe.put(),nullptr,256*1024)) throw E_FAIL;

    Archive tar;
    tar.reader=handler(tarFormat);
    ComPtr<IArchiveOpenSeq> sequential;
    requireOK(tar.reader->QueryInterface(IID_IArchiveOpenSeq,reinterpret_cast<void**>(sequential.GetAddressOf())));
    HRESULT status=E_FAIL;
    std::jthread producer([&] {
        status=gzip->Extract(&inflate->target,1,0,inflate.Get());
        inflate->output->pipe.close();
    });
    // Closing the read end interrupts the producer even on an exception or
    // when the selected song ends before the rest of the gzip stream.
    struct CloseRead {
        PipeInput* input;
        ~CloseRead() {input->pipe.close();}
    } close{input.Get()};
    requireOK(sequential->OpenSeq(input.Get()));
    // A sequential tar stream has no random-access item table. Iterate
    // from the start, discard preceding entries and stop at our member.
    if (visit) job->visit=[&](UInt32 id){visit(tar.reader.Get(),id);};
    else job->stopAfterTarget=true;
    const auto hr=tar.reader->Extract(nullptr,UINT32_MAX,0,job);
    if (job->stopAfterTarget && job->ok && hr==E_ABORT) return;
    requireOK(hr);
    // The tar terminator may precede padding. Drain it and require a valid
    // gzip checksum before publishing an index for the album.
    BYTE tail[8192];
    UInt32 n{};
    do {requireOK(input->Read(tail,sizeof(tail),&n));} while (n);
    producer.join();
    requireOK(status);
    if (!inflate->ok) throw E_FAIL;
}

std::unique_ptr<Archive> openArchive(const Path &path, std::stop_token stop) {
    auto a = std::make_unique<Archive>();
    a->input.Attach(new Input(path));
    a->input->stop = stop;
    auto ext = path.extension();
    bool rar = !_wcsicmp(ext.c_str(),L".rar") || !_wcsicmp(ext.c_str(),L".cbr");
    bool sevenZip = !_wcsicmp(ext.c_str(),L".7z") || !_wcsicmp(ext.c_str(),L".cb7");
    BYTE format = rar ? 0xcc : sevenZip ? 7 : isTar(path) ? tarFormat : isGzip(path) ? gzipFormat : 1;
    auto open = [&](BYTE id) {
        requireOK(a->input->Seek(0, STREAM_SEEK_SET, nullptr));
        a->reader=handler(id);
        UInt64 start = 0;
        return a->reader->Open(a->input.Get(), &start, nullptr);
    };
    auto hr = open(format);
    if (rar && hr == S_FALSE) // RAR 5 and older RAR versions use separate handlers.
        hr = open(3);
    requireOK(hr);
    return a;
}

bool extension(std::wstring_view ext) {
    if (ext.size()!=3 && ext.size()!=4) return false;
    wchar_t lower[5]{};
    for (size_t i=0;i<ext.size();++i)
        lower[i]=ext[i]>=L'A' && ext[i]<=L'Z'?ext[i]+(L'a'-L'A'):ext[i];
    const std::wstring_view key(lower);
    return key==L".zip" || key==L".7z" || key==L".rar" || key==L".cbz" || key==L".cb7" || key==L".cbr" ||
           key==L".tar" || key==L".gz" || key==L".tgz";
}

// Never turn real directories named *.zip into archives. Avoid an attribute
// lookup entirely for ordinary audio paths.
size_t boundary(const Path& path,bool includeRoot) {
    const std::wstring_view s=path.native();
    for (auto dot=s.find('.');dot!=s.npos;dot=s.find('.',dot+1)) {
        const auto end=dot+std::min(s.size()-dot,s.substr(dot,5).find_first_of(L"\\/"));
        if ((end==s.size() && !includeRoot) || !extension(s.substr(dot,end-dot))) continue;
        const auto attr=GetFileAttributesW(Path(s.substr(0,end)).c_str());
        if (attr==INVALID_FILE_ATTRIBUTES || !(attr&FILE_ATTRIBUTE_DIRECTORY)) return end;
    }
    return 0;
}

Path memberName(IInArchive* reader,UInt32 i) {
    Property name(reader,i,kpidPath);
    if (name.vt!=VT_BSTR || !name.bstrVal) return {};
    const auto n=SysStringLen(name.bstrVal);
    if (!n || n>32767) return {};
    const std::wstring_view text(name.bstrVal,n);
    if (text.find(L'\0')!=text.npos || text.find_first_of(L":|<>\"*?")!=text.npos) return {};
    Path p(text);
    p.make_preferred();
    if (p.has_root_path() || p.filename().empty()) return {};
    for (const auto& part:p)
        if (part==L"..") return {};
    return p.lexically_normal();
}

std::shared_ptr<Index> catalog(const Path& path,FileStamp stamp,std::stop_token stop) {
    auto source=openArchive(path,stop);
    auto result=std::make_shared<Index>();
    result->stamp=stamp;
    const bool gzip=isGzip(path);
    result->tarGzip=gzip && (!_wcsicmp(path.extension().c_str(),L".tgz") ||
                            isTar(path.stem()) || isTar(memberName(source->reader.Get(),0)));
    size_t remaining=maxNames;
    std::map<Path,unsigned,PathLess> duplicates;
    auto visit=[&](IInArchive* reader,UInt32 i) {
        if (stop.stop_requested()) throw E_ABORT;
        if (i>=maxItems) throw E_OUTOFMEMORY;
        auto name=memberName(reader,i);
        if (gzip && !result->tarGzip) {
            // FNAME is optional. A normal "song.flac.gz" remains usable
            // when the encoder omitted it or stored a temporary name.
            if (name.empty() || (!isAudio(name) && isAudio(path.stem()))) name=path.stem();
            else name=name.filename();
        }
        if (name.empty() || name.native().size()+path.native().size()+1>32767) return;
        const auto ext=name.extension();
        const bool audio=isAudio(name);
        if (!audio && !cue::isSheet(name) && !lyrics::supported(name) &&
            _wcsicmp(ext.c_str(),L".jpg") && _wcsicmp(ext.c_str(),L".jpeg") &&
            _wcsicmp(ext.c_str(),L".png") && _wcsicmp(ext.c_str(),L".webp")) return;
        if (Property(reader,i,kpidIsDir).yes() || Property(reader,i,kpidIsAnti).yes()) return;
        if (Property(reader,i,kpidEncrypted).yes()) {result->encrypted=true;return;}
        Property size(reader,i,kpidSize);
        if (size.vt!=VT_UI8 || !size.uhVal.QuadPart) return;
        const uint64_t bytes=size.uhVal.QuadPart;
        if (bytes>(audio?maxMember:32ull<<20)) {result->oversize=true;return;}
        if (result->files.contains(name)) {
            // Preserve duplicate members as distinct, stable playlist paths.
            auto& suffix=duplicates[name];
            const auto base=name.parent_path()/name.stem();
            do {
                name=base.native()+L" ("+std::to_wstring(++suffix+1)+L")"+ext.native();
            } while (result->files.contains(name));
            if (path.native().size()+1+name.native().size()>32767) return;
        }
        if (name.native().size()>remaining) throw E_OUTOFMEMORY;
        remaining-=name.native().size();
        result->files.emplace(std::move(name),Member{i,bytes});
    };
    if (result->tarGzip) {
        ComPtr<Extract> job;
        job.Attach(new Extract);
        job->output.Attach(new Output);
        job->output->stop=stop;
        streamTar(source->reader.Get(),job.Get(),visit);
    } else {
        UInt32 count{};
        requireOK(source->reader->GetNumberOfItems(&count));
        if (count>maxItems) throw E_OUTOFMEMORY;
        for (UInt32 i=0;i<count;++i) visit(source->reader.Get(),i);
    }
    result->nameChars=maxNames-remaining;
    return result;
}

struct Cached {
    Path path;
    std::shared_ptr<const Index> index;
};
std::mutex indexMutex;
std::list<Cached> indexes;
std::set<Path,PathLess> indexing;
std::condition_variable_any indexed;

// The monitor, browser and player can discover the same archive together
// at startup. Only one of them should walk a long gzip stream.
struct Indexing {
    const Path& path;
    ~Indexing() {
        std::lock_guard guard(indexMutex);
        indexing.erase(path);
        indexed.notify_all();
    }
};
}

bool supported(const Path& path) {
    const auto& s=path.native();
    const auto dot=s.rfind(L'.');
    return dot!=s.npos && extension(std::wstring_view(s).substr(dot));
}
bool inside(const Path& path,Path* lastArchive) {
    const auto& name=path.native();
    if (lastArchive && !lastArchive->empty() && name.size()>lastArchive->native().size() &&
        name[lastArchive->native().size()]==L'\\' && name.starts_with(lastArchive->native())) return true;
    const auto end=boundary(path,false);
    if (end && lastArchive) *lastArchive=name.substr(0,end);
    return end!=0;
}
Path container(const Path& path) {
    const auto n=boundary(path,true);
    return n?Path(path.native().substr(0,n)):Path{};
}
std::wstring folderName(const Path& root) {
    if (supported(root) && samePath(container(root),root) && !root.stem().empty()) {
        auto stem=root.stem();
        if (isGzip(root) && isTar(stem)) stem=stem.stem();
        return stem.wstring();
    }
    return root.filename().wstring();
}

std::shared_ptr<const Index> list(const Path& path,std::stop_token stop,bool refresh,Error* error) try {
    if (error) *error=Error::unreadable;
    auto stamp=fileStamp(path);
    if (!stamp.modified || stop.stop_requested()) return {};
    {
        std::unique_lock guard(indexMutex);
        if (indexing.contains(path) &&
            !indexed.wait(guard,stop,[&]{return !indexing.contains(path);})) return {};
        for (auto i=indexes.begin();i!=indexes.end();++i) if (samePath(i->path,path)) {
            if (refresh || i->index->stamp!=stamp) {indexes.erase(i);break;}
            indexes.splice(indexes.begin(),indexes,i);
            if (error) *error=Error::none;
            return indexes.front().index;
        }
        indexing.insert(path);
    }
    Indexing building{path};
    auto index=catalog(path,stamp,stop);
    if (stop.stop_requested() || fileStamp(path)!=stamp) return {};
    // Cache directory metadata only. Never keep the archive locked between reads.
    std::lock_guard guard(indexMutex);
    indexes.push_front({path,index});
    size_t entries=0,chars=0;
    for (auto i=indexes.begin();i!=indexes.end();++i) {
        entries+=i->index->files.size();
        chars+=i->index->nameChars;
        if (entries>maxItems || chars>maxNames) {indexes.erase(i,indexes.end());break;}
    }
    if (indexes.size()>128) indexes.pop_back();
    if (error) *error=Error::none;
    return index;
} catch (HRESULT hr) {
    if (error && hr==HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND)) *error=Error::library;
    return {};
} catch (...) {return {};}

FileStamp stat(const Path& path,bool* readable) {
    if (readable) *readable=false;
    auto root=container(path);
    if (root.empty() || path.native().size()<=root.native().size()) return {};
    auto index=list(root);
    if (!index) return {};
    if (readable) *readable=true;
    const auto it=index->files.find(path.native().substr(root.native().size()+1));
    if (it==index->files.end()) return {};
    return {index->stamp.modified,it->second.bytes};
}

bool regular(const Path& path) {
    if (inside(path)) return stat(path).modified!=0;
    std::error_code ec;
    return std::filesystem::is_regular_file(path,ec);
}
bool directory(const Path& path) {
    if (!inside(path)) {
        std::error_code ec;
        return supported(path)?std::filesystem::exists(path,ec):std::filesystem::is_directory(path,ec);
    }
    auto root=container(path);
    auto index=list(root);
    if (!index) return false;
    const Path prefix=path.native().substr(root.native().size()+1)+L"\\";
    auto it=index->files.lower_bound(prefix);
    return it!=index->files.end() && FolderSource{prefix,true}.contains(it->first);
}

std::shared_ptr<const BYTE[]> read(const Path& path,FileStamp& stamp,std::stop_token stop) try {
    const auto root=container(path);
    if (root.empty() || path.native().size()<=root.native().size()) return {};
    auto index=list(root,stop);
    if (!index) return {};
    const auto it=index->files.find(path.native().substr(root.native().size()+1));
    if (it==index->files.end()) return {};
    const auto& member=it->second;
    stamp={index->stamp.modified,member.bytes};

    // The player, cover reader, lyric reader and seek index may all request
    // the same audio. Share live buffers; no extracted songs survive their users.
    struct Active {
        std::weak_ptr<const Index> index;
        uint32_t member;
        std::weak_ptr<const BYTE[]> data;
    };
    static std::mutex mutex;
    static std::vector<Active> active;
    std::lock_guard guard(mutex);
    if (stop.stop_requested()) return {};
    std::erase_if(active,[](const Active& a){return a.data.expired() || a.index.expired();});
    for (const auto& a:active)
        if (a.member==member.index && a.index.lock()==index)
            if (auto data=a.data.lock()) return data;

    auto source=openArchive(root,stop);
    auto reader=source->reader.Get();
    if (fileStamp(root)!=index->stamp) return {};
    if (!index->tarGzip) {
        if (Property(reader,member.index,kpidEncrypted).yes()) return {};
        Property size(reader,member.index,kpidSize);
        if (size.vt!=VT_UI8 || size.uhVal.QuadPart!=member.bytes) return {};
    }
    ComPtr<Extract> job;
    job.Attach(new Extract);
    job->target=member.index;
    job->output.Attach(new Output);
    auto& out=*job->output.Get();
    out.stop=stop;
    out.capacity=static_cast<size_t>(member.bytes);
    out.bytes=std::make_shared_for_overwrite<BYTE[]>(out.capacity);
    if (index->tarGzip) streamTar(reader,job.Get());
    else requireOK(reader->Extract(&job->target,1,0,job.Get()));
    if (!job->ok || stop.stop_requested() || out.written!=out.capacity) return {};
    active.push_back({index,member.index,out.bytes});
    return out.bytes;
} catch (...) {return {};}
}
