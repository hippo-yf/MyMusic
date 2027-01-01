// The 7-Zip input stream and extraction callbacks are shared with MyPic.
#include "archive_source.h"
#include "archive_formats.h"
#include "lyrics.h"
#include <windows.h>
#include <winrt/base.h>
#include <wrl/client.h>
#include <atomic>
#include <algorithm>
#include <array>
#include <cstring>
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
constexpr size_t maxMember = 16ull << 30;
constexpr size_t maxTarStream = 16ull << 30;
constexpr size_t maxNames = 16ull << 20;
constexpr UINT maxItems = 200000;

void requireOK(HRESULT hr) {
    if (hr != S_OK)
        throw FAILED(hr) ? hr : E_FAIL;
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
    uint64_t lastSeek{UINT64_MAX};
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
        lastSeek=UINT64_MAX;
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
        lastSeek=origin==STREAM_SEEK_SET?result.QuadPart:UINT64_MAX;
        if (pos)
            *pos = result.QuadPart;
        return S_OK;
    }
};

// Only grant the DLL access to nearby parts of this archive. In particular,
// an embedded filename must never turn into an arbitrary path or share.
bool volumeName(const Path& first,const Path& next) {
    if (next.empty() || next.has_parent_path() || next.has_root_path() ||
        next.native().find_first_of(L"/\\:<>\"|?*")!=std::wstring::npos) return false;
    auto suffix=[](const Path& name) {
        auto s=name.extension().wstring();
        for (auto& c:s) if (c>=L'A' && c<=L'Z') c+=L'a'-L'A';
        return s;
    };
    auto digits=[](std::wstring_view n) {
        return !n.empty() && n.size()<=8 && n.find_first_not_of(L"0123456789")==n.npos;
    };
    auto stem=[](const Path& name) {
        auto s=name.stem().wstring();
        s.erase(s.find_last_not_of(L"0123456789")+1);
        return s;
    };
    const auto ext=suffix(first),other=suffix(next);
    if (ext==other && (ext==L".rar" || ext==L".cbr" || ext==L".swm" || ext==L".cab"))
        return !_wcsicmp(stem(first).c_str(),stem(next).c_str());
    if (_wcsicmp(first.stem().c_str(),next.stem().c_str()) || other.size()<2) return false;
    if (ext==L".001") return digits(std::wstring_view(other).substr(1));
    if (ext==L".zip" || ext==L".z01")
        return other==L".zip" || (other[1]==L'z' && digits(std::wstring_view(other).substr(2)));
    if (ext==L".rar" || ext==L".r00")
        return other==L".rar" || (other[1]>=L'r' && other[1]<=L'z' && digits(std::wstring_view(other).substr(2)));
    return false;
}

class OpenCallback final : public IArchiveOpenCallback, public IArchiveOpenVolumeCallback {
    std::atomic<ULONG> refs{1};
    const Path root;
    Path name;
    FileStamp current;
    std::stop_token stop;
public:
    std::map<Path,FileStamp,PathLess> volumes;
    OpenCallback(const Path& file,const Path& logicalName,uint64_t size,std::stop_token token)
        :root(file),name(logicalName),current{0,size},stop(token) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** result) noexcept override {
        if (id==IID_IUnknown || id==IID_IArchiveOpenCallback) *result=static_cast<IArchiveOpenCallback*>(this);
        else if (id==IID_IArchiveOpenVolumeCallback) *result=static_cast<IArchiveOpenVolumeCallback*>(this);
        else {*result=nullptr;return E_NOINTERFACE;}
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        auto left=--refs;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE SetTotal(const UInt64*,const UInt64*) noexcept override {
        return stop.stop_requested()?E_ABORT:S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64*,const UInt64*) noexcept override {
        return stop.stop_requested()?E_ABORT:S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetProperty(PROPID id,PROPVARIANT* value) noexcept override {
        PropVariantInit(value);
        if (id==kpidName) {
            value->vt=VT_BSTR;
            value->bstrVal=SysAllocString(name.c_str());
            if (!value->bstrVal) return E_OUTOFMEMORY;
        } else if (id==kpidSize) {
            value->vt=VT_UI8;
            value->uhVal.QuadPart=current.bytes;
        } else if (id==kpidIsDir) {
            value->vt=VT_BOOL;
            value->boolVal=VARIANT_FALSE;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStream(const wchar_t* file,IInStream** stream) noexcept override try {
        *stream=nullptr;
        if (stop.stop_requested()) return E_ABORT;
        if (root.empty() || !file || !volumeName(root.filename(),file)) return S_FALSE;
        if (volumes.size()>=4096) return E_FAIL;
        const auto sibling=root.parent_path()/file;
        const auto attr=GetFileAttributesW(sibling.c_str());
        if (attr==INVALID_FILE_ATTRIBUTES) {
            // Also invalidate a cached listing when a missing part arrives.
            volumes.try_emplace(sibling,FileStamp{});
            return S_FALSE;
        }
        if (attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) return S_FALSE;
        current=fileStamp(sibling);
        if (!current.modified) return S_FALSE;
        name=file;
        volumes.insert_or_assign(sibling,current);
        auto* input=new Input(sibling);
        input->stop=stop;
        *stream=input;
        return S_OK;
    } catch (HRESULT hr) {return hr;} catch (...) {return E_FAIL;}
};

class Output final : public Callback<Output, ISequentialOutStream, IID_ISequentialOutStream, IID_ISequentialOutStream> {
  public:
    std::function<HRESULT(const void*,UInt32)> consume;
    bool exceeded{};
    size_t capacity{};
    size_t written = 0;
    std::stop_token stop;
    HRESULT STDMETHODCALLTYPE Write(const void *data, UInt32 size, UInt32 *done) noexcept override {
        if (done)
            *done = 0;
        if (stop.stop_requested())
            return E_ABORT;
        if (size > capacity - written) {
            exceeded=true;
            return E_FAIL;
        }
        if (consume && size) try {
            const auto hr=consume(data,size);
            if (hr!=S_OK) return hr;
        } catch (...) {return E_FAIL;}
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
    Property(IInArchive* reader,PROPID key) {
        PropVariantInit(this);
        if (reader->GetArchiveProperty(key,this)!=S_OK) PropVariantClear(this);
    }
    Property(IInArchive *reader, UInt32 index, PROPID key) {
        PropVariantInit(this);
        requireOK(reader->GetProperty(index, key, this));
    }
    ~Property() { PropVariantClear(this); }
    bool yes() const { return vt == VT_BOOL && boolVal != VARIANT_FALSE; }
};

// Let the SDK open an indexed TAR or a single independent compressed frame.
// Seek changes only the logical cursor. A skipped range is decoded only when
// the underlying codec has no closer restart point.
class LogicalInput final : public Callback<LogicalInput,IInStream,IID_IInStream,IID_ISequentialInStream> {
    InputSource source;
    const uint64_t length;
    uint64_t position{};
public:
    uint64_t lastSeek{UINT64_MAX};
    bool reachedEnd{};
    LogicalInput(InputSource data,uint64_t bytes):source(std::move(data)),length(bytes) {}
    HRESULT STDMETHODCALLTYPE Read(void* data,UInt32 size,UInt32* done) noexcept override try {
        if (done) *done=0;
        lastSeek=UINT64_MAX;
        if (position>=length || !size) return S_OK;
        size=UInt32(std::min<uint64_t>(size,length-position));
        source->read(position,data,size);
        position+=size;
        reachedEnd|=position==length;
        if (done) *done=size;
        return S_OK;
    } catch (HRESULT hr) {return hr;} catch (...) {return E_FAIL;}
    HRESULT STDMETHODCALLTYPE Seek(Int64 delta,UInt32 origin,UInt64* pos) noexcept override {
        if (origin>STREAM_SEEK_END) return E_INVALIDARG;
        const Int64 base=origin==STREAM_SEEK_END?length:origin==STREAM_SEEK_CUR?position:0;
        if (delta< -base || delta>INT64_MAX-base) return E_INVALIDARG;
        position=base+delta;
        lastSeek=origin==STREAM_SEEK_SET?position:UINT64_MAX;
        if (pos) *pos=position;
        return S_OK;
    }
};

struct Archive {
    std::unique_ptr<Archive> parent;
    Input* disk{}; // non-owning, only the outermost input is a physical file
    LogicalInput* mapped{};
    ComPtr<IInStream> input;
    ComPtr<OpenCallback> open;
    ComPtr<IInArchive> reader;
    const formats::Handler* format{};
    Path name;
    ~Archive() { if (reader) reader->Close(); }
};

// Extract() pushes decompressed bytes. The player (and TAR/CPIO readers)
// pull them. Park the producer inside Write while the caller isn't reading.
// A live 7-Zip output span is borrowed until consumed; never queue a second
// copy of the song or write the skipped prefix to disk.
void streamTar(IInArchive*,Extract*,std::function<void(IInArchive*,UInt32)> visit={});

class PipeInput final : public Callback<PipeInput,IInStream,IID_IInStream,IID_ISequentialInStream> {
    ComPtr<IInArchive> wrapper;
    std::jthread producer;
    UInt64 length,position{},decoded{};
    std::stop_token stop;
    UInt32 target;
    bool tar;
    std::mutex mutex;
    std::condition_variable_any ready;
    const BYTE* chunk{};
    UInt32 available{};
    bool finished{};
    HRESULT status=E_FAIL;

    HRESULT push(const void* data,UInt32 size,std::stop_token cancel) {
        std::unique_lock guard(mutex);
        chunk=static_cast<const BYTE*>(data);
        available=size;
        ready.notify_one();
        const bool consumed=ready.wait(guard,cancel,[&]{return !available;});
        available=0;
        chunk=nullptr;
        return consumed?S_OK:E_ABORT;
    }
    void run(std::stop_token shutdown) {
        HRESULT result=E_FAIL;
        try {
            std::stop_source cancel;
            auto request=[&]{cancel.request_stop();};
            std::stop_callback external(stop,request),internal(shutdown,request);
            ComPtr<Extract> job;
            job.Attach(new Extract);
            job->output.Attach(new Output);
            job->target=target;
            job->output->capacity=length;
            job->output->stop=cancel.get_token();
            job->output->consume=[this,token=cancel.get_token()](const void* data,UInt32 size) {
                return push(data,size,token);
            };
            if (tar) streamTar(wrapper.Get(),job.Get());
            else requireOK(wrapper->Extract(&job->target,1,0,job.Get()));
            if (job->ok) result=S_OK;
        } catch (HRESULT hr) {result=hr;} catch (...) {}
        std::lock_guard guard(mutex);
        status=result;
        finished=true;
        ready.notify_one();
    }
    void close() {
        if (!producer.joinable()) return;
        producer.request_stop();
        producer.join();
    }
    void start() {
        close();
        decoded=0;
        finished=false;
        status=E_FAIL;
        producer=std::jthread([this](std::stop_token token){run(token);});
    }
    DWORD pull(void* data,DWORD size) {
        std::unique_lock guard(mutex);
        if (!ready.wait(guard,stop,[&]{return available || finished;}) || stop.stop_requested()) throw E_ABORT;
        if (!available) {requireOK(status);return 0;}
        const DWORD got=std::min<DWORD>(size,available);
        if (data) std::memcpy(data,chunk,got);
        chunk+=got;
        decoded+=got;
        available-=got;
        if (!available) ready.notify_one();
        return got;
    }
public:
    PipeInput(IInArchive* source,std::stop_token token,UInt64 size=maxTarStream,UInt32 item=0,bool streamedTar=false)
        :wrapper(source),length(size),stop(token),target(item),tar(streamedTar) {}
    ~PipeInput() {close();}
    HRESULT STDMETHODCALLTYPE Read(void* data,UInt32 size,UInt32* done) noexcept override try {
        if (done) *done=0;
        if (!size) return S_OK;
        if (stop.stop_requested()) return E_ABORT;
        // Continue forward in the same compressed stream. Only a backward
        // cache miss requires restarting at the member/solid block boundary.
        if (!producer.joinable() || position<decoded) start();
        while (position>decoded)
            if (!pull(nullptr,DWORD(std::min<UInt64>(MAXDWORD,position-decoded)))) return S_OK;
        const auto got=pull(data,size);
        position+=got;
        if (done) *done=got;
        return S_OK;
    } catch (HRESULT hr) {return hr;} catch (...) {return E_FAIL;}
    HRESULT STDMETHODCALLTYPE Seek(Int64 delta,UInt32 origin,UInt64* pos) noexcept override {
        if (origin>STREAM_SEEK_END) return E_INVALIDARG;
        const Int64 base=origin==STREAM_SEEK_END?length:origin==STREAM_SEEK_CUR?position:0;
        if (delta< -base || delta>Int64(maxTarStream)-base) return E_INVALIDARG;
        position=base+delta;
        if (pos) *pos=position;
        return S_OK;
    }
};

void streamTar(IInArchive* wrapper,Extract* job,std::function<void(IInArchive*,UInt32)> visit) {
    ComPtr<PipeInput> input;
    input.Attach(new PipeInput(wrapper,job->output->stop));
    Archive tar;
    const auto& tarFormats=formats::candidates(L".tar");
    if (tarFormats.empty()) throw E_FAIL;
    tar.reader.Attach(formats::create(tarFormats.front()));
    ComPtr<IArchiveOpenSeq> sequential;
    requireOK(tar.reader->QueryInterface(IID_IArchiveOpenSeq,reinterpret_cast<void**>(sequential.GetAddressOf())));
    requireOK(sequential->OpenSeq(input.Get()));
    // A sequential tar stream has no random-access item table. Iterate
    // from the start, discard preceding entries and stop at our member.
    if (visit) job->visit=[&](UInt32 id){visit(tar.reader.Get(),id);};
    else job->stopAfterTarget=true;
    const auto hr=tar.reader->Extract(nullptr,UINT32_MAX,0,job);
    if (job->stopAfterTarget && job->ok && hr==E_ABORT) return;
    requireOK(hr);
    // The tar terminator may precede padding. Drain it and require a valid
    // completion status before publishing an index for the album.
    BYTE tail[8192];
    UInt32 n{};
    do {requireOK(input->Read(tail,sizeof(tail),&n));} while (n);
}

bool openLayer(Archive& source,const Path& disk,std::stop_token stop) {
    UInt64 size{};
    requireOK(source.input->Seek(0,STREAM_SEEK_END,&size));
    for (const auto& format:formats::candidates(source.name.extension().native())) {
        if (stop.stop_requested()) throw E_ABORT;
        requireOK(source.input->Seek(0,STREAM_SEEK_SET,nullptr));
        source.reader.Attach(formats::create(format));
        source.open.Attach(new OpenCallback(disk,source.name,size,stop));
        UInt64 search=format.stub?8ull<<20:0;
        const auto hr=source.reader->Open(source.input.Get(),&search,source.open.Get());
        if (hr==S_OK) {
            source.format=&format;
            return true;
        }
        source.reader->Close();
        source.reader.Reset();
        if (hr==E_ABORT || hr==E_OUTOFMEMORY) throw hr;
    }
    return false;
}

std::unique_ptr<Archive> logicalArchive(InputSource data,uint64_t bytes,const Path& name,std::stop_token stop) {
    auto result=std::make_unique<Archive>();
    result->name=name;
    result->mapped=new LogicalInput(std::move(data),bytes);
    result->input.Attach(result->mapped);
    if (!openLayer(*result,{},stop)) throw E_FAIL;
    return result;
}

bool isTar(const Path& path) {return !_wcsicmp(path.extension().c_str(),L".tar");}

uint64_t declaredSize(IInArchive* reader,UInt32 i) {
    Property size(reader,i,kpidSize);
    if (size.vt==VT_UI8) return size.uhVal.QuadPart;
    if (size.vt==VT_UI4) return size.ulVal;
    return 0;
}

// BZip2, LZMA and other stream formats can omit the unpacked length. Count
// the output once with a hard limit, without allocating the decoded file.
uint64_t measure(IInArchive* reader,UInt32 i,size_t limit,std::stop_token stop) {
    ComPtr<Extract> job;
    job.Attach(new Extract);
    job->target=i;
    job->output.Attach(new Output);
    job->output->stop=stop;
    job->output->capacity=limit;
    auto hr=reader->Extract(&job->target,1,0,job.Get());
    if (job->output->exceeded) return limit+1;
    requireOK(hr);
    if (!job->ok) throw E_FAIL;
    return job->output->written;
}

Path memberName(IInArchive* reader,UInt32 i) {
    Property name(reader,i,kpidPath);
    if (name.vt==VT_EMPTY) {
        // Some handlers expose an unnamed stream and a suggested suffix.
        Property ext(reader,i,kpidExtension);
        if (ext.vt!=VT_BSTR || !ext.bstrVal || SysStringLen(ext.bstrVal)>63) return {};
        const std::wstring_view suffix(ext.bstrVal,SysStringLen(ext.bstrVal));
        if (suffix.empty() || suffix.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")!=suffix.npos)
            return {};
        return L"stream-"+std::to_wstring(i+1)+L"."+std::wstring(suffix);
    }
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

// Follow the main data stream that 7-Zip exposes for segmented files,
// filesystem images and packages. Do not recursively unpack user archives.
std::unique_ptr<Archive> mainStream(Archive& outer,std::stop_token stop) {
    auto* reader=outer.reader.Get();
    const auto& format=outer.format->name;
    const auto ext=outer.name.extension();
    UInt32 count{};
    requireOK(reader->GetNumberOfItems(&count));
    if (count>maxItems) throw E_OUTOFMEMORY;
    if (!count) return {};
    if (count==1 && outer.format->keepName) {
        auto name=memberName(reader,0).filename();
        if (name.empty() || !_wcsicmp(outer.name.stem().extension().c_str(),L".cpio")) name=outer.name.stem();
        if (_wcsicmp(name.extension().c_str(),L".cpio")) return {};
        UInt64 size=declaredSize(reader,0);
        if (!size) size=measure(reader,0,maxTarStream,stop);
        if (!size || size>maxTarStream) throw E_FAIL;
        auto layer=std::make_unique<Archive>();
        layer->name=name;
        layer->input.Attach(new PipeInput(reader,stop,size));
        if (!openLayer(*layer,{},stop)) throw E_FAIL;
        return layer;
    }
    UInt32 id=UINT32_MAX;
    if (format==L"Ar" && (!_wcsicmp(ext.c_str(),L".deb") || !_wcsicmp(ext.c_str(),L".udeb"))) {
        for (UInt32 i=0;i<count;++i) {
            if (stop.stop_requested()) throw E_ABORT;
            auto name=memberName(reader,i).native();
            if (name==L"data.tar" || name.starts_with(L"data.tar.")) {id=i;break;}
        }
    } else {
        Property main(reader,kpidMainSubfile);
        if (main.vt==VT_UI4) id=main.ulVal;
        else if (format==L"Split" || format==L"Rpm") id=0;
    }
    if (id>=count) return {};
    auto name=memberName(reader,id).filename();
    if (name.empty() && (format==L"Split" || outer.format->keepName)) name=outer.name.stem();
    if (!supported(name) || (outer.format->keepName && isTar(name))) return {};
    ComPtr<IInArchiveGetStream> streams;
    if (reader->QueryInterface(IID_IInArchiveGetStream,reinterpret_cast<void**>(streams.GetAddressOf()))!=S_OK)
        return {};
    ComPtr<ISequentialInStream> data;
    if (streams->GetStream(id,&data)!=S_OK || !data) return {};
    auto layer=std::make_unique<Archive>();
    if (data->QueryInterface(IID_IInStream,reinterpret_cast<void**>(layer->input.GetAddressOf()))!=S_OK)
        return {};
    layer->name=name;
    if (!openLayer(*layer,{},stop)) return {};
    return layer;
}

std::unique_ptr<Archive> openArchive(const Path& path,std::stop_token stop) {
    auto source=std::make_unique<Archive>();
    auto* file=new Input(path);
    file->stop=stop;
    source->disk=file;
    source->input.Attach(file);
    source->name=path.filename();
    if (!openLayer(*source,path,stop)) throw E_FAIL;
    for (unsigned depth=0;depth<5;++depth) {
        auto next=mainStream(*source,stop);
        if (!next) break;
        next->parent=std::move(source);
        source=std::move(next);
    }
    return source;
}

ComPtr<IInStream> memberStream(IInArchive* reader,UInt32 item) {
    ComPtr<IInArchiveGetStream> streams;
    if (reader->QueryInterface(IID_IInArchiveGetStream,reinterpret_cast<void**>(streams.GetAddressOf()))!=S_OK)
        return {};
    ComPtr<ISequentialInStream> data;
    if (streams->GetStream(item,&data)!=S_OK || !data) return {};
    ComPtr<IInStream> input;
    if (data->QueryInterface(IID_IInStream,reinterpret_cast<void**>(input.GetAddressOf()))!=S_OK) return {};
    return input;
}

void locate(Archive& source,FileStamp stamp,Member& member) {
    if ((!source.disk && !source.mapped) || source.format->stub || !source.open->volumes.empty()) return;
    const auto& format=source.format->name;
    const auto i=member.index;
    auto* reader=source.reader.Get();
    if (format==L"zip") {
        // kpidOffset names the local header, not the first audio byte. Read
        // its variable-length name/extra fields only when the item is played.
        Property method(reader,i,kpidMethod);
        if (method.vt!=VT_BSTR || !method.bstrVal) return;
        const bool deflated=!wcscmp(method.bstrVal,L"Deflate");
        if (!deflated && wcscmp(method.bstrVal,L"Store")) return;
        Property pos(reader,i,kpidOffset),packed(reader,i,kpidPackSize),crc(reader,i,kpidCRC);
        if (pos.vt==VT_UI8 && packed.vt==VT_UI8 && (deflated || packed.uhVal.QuadPart==member.bytes) && crc.vt==VT_UI4 &&
            pos.uhVal.QuadPart<stamp.bytes) {
            member.offset=pos.uhVal.QuadPart;
            member.zipCrc=crc.ulVal;
            if (deflated) member.deflate=std::make_shared<Deflate>(packed.uhVal.QuadPart,crc.ulVal,false);
        }
    } else if (format==L"tar") {
        // For a normal contiguous TAR entry the SDK positions the underlying
        // file when handing out the substream. Sparse or unmapped entries
        // must continue through the SDK. This also accommodates PAX headers.
        Property packed(reader,i,kpidPackSize);
        if (packed.vt!=VT_UI8 || packed.uhVal.QuadPart!=((member.bytes+511)&~511ull)) return;
        auto& seek=source.mapped?source.mapped->lastSeek:source.disk->lastSeek;
        seek=UINT64_MAX;
        auto stream=memberStream(reader,i);
        const auto start=seek;
        if (stream && start>=512 && start%512==0 && start<=stamp.bytes && member.bytes<=stamp.bytes-start)
            member.offset=start;
    }
}

InputSource openBare(const Path&,const Index&,const Member&,std::stop_token);
void readFully(IInStream* input,uint64_t offset,void* data,DWORD size);

// Count every member in a solid group, including artwork and files we do
// not put in the playlist. 7z exposes a folder number, RAR a continuation bit.
struct Solid {
    uint32_t folder=UINT32_MAX,first=UINT32_MAX;
    uint64_t next{};
    struct Folder {
        uint32_t first;
        uint64_t bytes{},packed{};
        std::shared_ptr<const Blocks> blocks;
    };
    std::vector<Folder> groups;
    bool ordered=true;
    void locate(const Archive& source,Member& m) {
        const auto& name=source.format->name;
        if (name!=L"7z" && name!=L"Rar" && name!=L"Rar5") return;
        auto* reader=source.reader.Get();
        if (Property(reader,m.index,kpidIsDir).yes()) return;
        bool continuation;
        if (name==L"7z") {
            Property id(reader,m.index,kpidBlock);
            if (id.vt!=VT_UI4 || id.ulVal==UINT32_MAX) {
                if (m.bytes) ordered=false;
                return;
            }
            continuation=folder==id.ulVal;
            folder=id.ulVal;
            if (!continuation) {
                if (folder!=groups.size()) ordered=false;
                groups.push_back({m.index});
            }
        } else continuation=Property(reader,m.index,kpidSolid).yes();
        if (!continuation || first==UINT32_MAX) {first=m.index;next=0;}
        m.blockFirst=first;
        m.blockOffset=next;
        if (m.bytes>UINT64_MAX-next) throw E_FAIL;
        next+=m.bytes;
        if (name==L"7z") groups.back().bytes=next;
    }
};

std::optional<BYTE> lzma2Dictionary(const Property& method) {
    if (method.vt!=VT_BSTR || !method.bstrVal) return {};
    std::wstring_view name(method.bstrVal,SysStringLen(method.bstrVal));
    if (!name.starts_with(L"LZMA2:")) return {}; // no BCJ/delta, AES or other coder chains
    name.remove_prefix(6);
    uint32_t n=0;
    while (!name.empty() && name.front()>=L'0' && name.front()<=L'9') {
        n=n*10+unsigned(name.front()-L'0');
        if (n>65536) return {};
        name.remove_prefix(1);
    }
    if (name.empty() && n>=12 && n<=26) return BYTE((n-12)*2);
    if (name==L"m" && n<=64) n*=1024;
    else if (name!=L"k") return {};
    for (BYTE p=0;p<=28;++p)
        if (n==((2u+(p&1))<<(p/2+1))) return p;
    return {};
}

// Only use plain, contiguous single-volume 7z data. Validate the SDK's
// accounting and every candidate stream independently. An unknown layout
// keeps its original SDK extraction path.
void mapSolid(const Path& path,const Archive& source,Index& index,Solid& solid,std::stop_token stop) {
    auto& groups=solid.groups;
    if (groups.empty() || !solid.ordered || !source.disk || source.format->stub ||
        !index.volumes.empty() || index.files.empty()) return;
    auto* reader=source.reader.Get();
    const auto size=index.stamp.bytes;
    Property physical(reader,kpidPhySize),headers(reader,kpidHeadersSize),count(reader,kpidNumBlocks);
    if (physical.vt!=VT_UI8 || physical.uhVal.QuadPart!=size || headers.vt!=VT_UI8 ||
        headers.uhVal.QuadPart<32 || headers.uhVal.QuadPart>size ||
        count.vt!=VT_UI4 || count.ulVal!=groups.size()) return;
    const auto payload=size-headers.uhVal.QuadPart;
    uint64_t total=0;
    for (auto& group:groups) {
        if (stop.stop_requested()) throw E_ABORT;
        Property packed(reader,group.first,kpidPackSize);
        if (packed.vt!=VT_UI8 || !packed.uhVal.QuadPart || packed.uhVal.QuadPart>payload-total) return;
        group.packed=packed.uhVal.QuadPart;
        total+=group.packed;
    }
    if (total!=payload) return;
    auto file=diskSource(path,stop);
    BYTE header[32];
    file->read(0,header,sizeof(header));
    uint64_t next{},length{};
    uint32_t crc{};
    std::memcpy(&crc,header+8,4);
    std::memcpy(&next,header+12,8);
    std::memcpy(&length,header+20,8);
    if (std::memcmp(header,"7z\xbc\xaf\x27\x1c",6) || checksum32(header+12,20)!=crc ||
        next<payload || next>size-32 || length!=size-32-next) return;
    uint64_t start=32;
    for (auto& group:groups) {
        const auto dictionary=lzma2Dictionary(Property(reader,group.first,kpidMethod));
        if (dictionary && group.bytes && group.bytes<=maxMember && index.blockCount<maxItems) {
            group.blocks=indexLzma2(*file,start,group.packed,group.bytes,*dictionary,maxItems-index.blockCount,stop);
            if (group.blocks) index.blockCount+=group.blocks->entries.size();
        }
        start+=group.packed;
    }
    if (!index.blockCount) return;
    std::vector<std::pair<const Path*,Member*>> items;
    for (auto& [name,m]:index.files) {
        if (stop.stop_requested()) throw E_ABORT;
        auto group=std::lower_bound(groups.begin(),groups.end(),m.blockFirst,
            [](const auto& g,uint32_t id){return g.first<id;});
        if (group==groups.end() || group->first!=m.blockFirst || !group->blocks) continue;
        Property checksum(reader,m.index,kpidCRC);
        if (checksum.vt!=VT_UI4) continue;
        m.blocks=group->blocks;
        m.solid=std::make_shared<SolidSpan>();
        m.solid->position=m.blockOffset;
        m.solid->bytes=m.bytes;
        m.solid->crc=checksum.ulVal;
        items.emplace_back(&name,&m);
    }
    std::sort(items.begin(),items.end(),[](auto a,auto b){return a.second->index<b.second->index;});
    for (size_t i=1;i<items.size();++i) {
        const auto [text,lyric]=items[i-1];
        const auto [pathName,song]=items[i];
        if (lyric->blocks!=song->blocks || lyric->bytes>65536 ||
            lyric->blockOffset+lyric->bytes!=song->blockOffset || !lyrics::supported(*text) ||
            !isAudio(*pathName) || !samePath(Path(*text).replace_extension(),Path(*pathName).replace_extension())) continue;
        // Do not force a song at a fresh dictionary to decode the previous one.
        const auto& frames=song->blocks->entries;
        const auto it=std::upper_bound(frames.begin(),frames.end(),lyric->blockOffset,
            [](uint64_t pos,const Block& b){return pos<b.position;});
        if (it!=frames.end() && it->position<=song->blockOffset) continue;
        auto& span=*song->solid;
        span.position=lyric->blockOffset;
        span.prefix=uint32_t(lyric->bytes);
        span.prefixCrc=lyric->solid->crc;
        span.bytes+=lyric->bytes;
        lyric->solid=song->solid;
    }
}

void mapStream(const Path& path,const Archive& source,FileStamp stamp,Member& member,
               uint64_t limit,std::stop_token stop) {
    if (!source.disk || !source.open->volumes.empty() || member.index) return;
    const auto& name=source.format->name;
    if (name==L"gzip" && member.bytes && stamp.bytes>=18) {
        Property crc(source.reader.Get(),0,kpidCRC);
        if (crc.vt==VT_UI4) member.deflate=std::make_shared<Deflate>(stamp.bytes,crc.ulVal,true);
    } else if (name==L"bzip2" || name==L"zstd" || name==L"xz") {
        try {
            const auto format=name==L"bzip2"?Framing::bzip:name==L"xz"?Framing::xz:Framing::zstd;
            auto map=indexBlocks(path,stamp.bytes,format,limit,stop);
            if (map && map->bytes && (!member.bytes || member.bytes==map->bytes)) {
                member.bytes=map->bytes;
                member.blocks=std::move(map);
            }
        } catch (HRESULT hr) {
            // Unsupported variants still have the original SDK stream path.
            if (hr==E_ABORT || stop.stop_requested()) throw E_ABORT;
        }
    }
}

void prepareTar(const Path& path,Archive& outer,Index& result,std::stop_token stop) {
    const auto& format=*outer.format;
    auto* reader=outer.reader.Get();
    UInt32 count{};
    requireOK(reader->GetNumberOfItems(&count));
    if (!count || count>maxItems) return;
    const auto name=memberName(reader,0);
    result.tarStream=format.tar || (format.keepName && (isTar(outer.name.stem()) || isTar(name)));
    // A TAR packaged as one ZIP/7z/RAR member is a folder too. Do not
    // recursively enumerate unrelated archives or mixed collections.
    UInt32 item=0;
    if (!result.tarStream) {
        if (format.name!=L"zip" && format.name!=L"7z" && format.name!=L"Rar" && format.name!=L"Rar5") return;
        if (!isTar(name) && !isTar(outer.name.stem())) return;
        item=UINT32_MAX;
        for (UInt32 i=0;i<count;++i) {
            if (stop.stop_requested()) throw E_ABORT;
            if (Property(reader,i,kpidIsDir).yes()) continue;
            if (item!=UINT32_MAX || !isTar(memberName(reader,i))) return;
            item=i;
        }
        if (item==UINT32_MAX) return;
    }
    if (Property(reader,item,kpidEncrypted).yes()) {result.encrypted=true;return;}
    Member tar{item,declaredSize(reader,item)};
    locate(outer,result.stamp,tar);
    mapStream(path,outer,result.stamp,tar,maxTarStream,stop);
    if (!tar.bytes || tar.bytes>maxTarStream) return;
    if (result.tarStream && !tar.deflate && !tar.blocks && format.name!=L"xz") return;
    result.tar=std::move(tar);
    result.tarStream=false;
}

std::shared_ptr<Index> catalog(const Path& path,FileStamp stamp,std::stop_token stop) {
    auto source=openArchive(path,stop);
    auto result=std::make_shared<Index>();
    result->stamp=stamp;
    auto root=source.get();
    while (root->parent) root=root->parent.get();
    result->volumes=root->open->volumes;
    prepareTar(path,*source,*result,stop);
    if (result->tar) try {
        const auto& tar=*result->tar;
        auto data=openBare(path,*result,tar,stop);
        auto layer=logicalArchive(std::move(data),tar.bytes,L"album.tar",stop);
        // Complete a mandatory sequential scan, including padding and CRC.
        // The same decoder has just visited the headers in ascending order.
        if (tar.deflate && !layer->mapped->reachedEnd) {
            BYTE last{};
            readFully(layer->input.Get(),tar.bytes-1,&last,1);
        }
        source=std::move(layer);
        stamp.bytes=tar.bytes;
    } catch (HRESULT hr) {
        // ISIZE is only the last gzip member's length modulo 4 GiB. The
        // sequential SDK reader also handles concatenations and larger TARs.
        if (hr==E_ABORT || stop.stop_requested() || source->format->name!=L"gzip") throw;
        result->tar.reset();
        result->tarStream=true;
    }
    const auto& format=*source->format;
    const auto stem=source->name.stem();
    Solid solid;
    size_t remaining=maxNames;
    std::map<Path,unsigned,PathLess> duplicates;
    auto visit=[&](IInArchive* reader,UInt32 i) {
        if (stop.stop_requested()) throw E_ABORT;
        if (i>=maxItems) throw E_OUTOFMEMORY;
        Member member{i,declaredSize(reader,i)};
        if (!result->tarStream) solid.locate(*source,member);
        auto name=memberName(reader,i);
        if (format.keepName && !result->tarStream) {
            // The original name is optional in single-file compressors.
            if (name.empty() || (!isAudio(name) && isAudio(stem))) name=stem;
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
        const size_t limit=audio?maxMember:32ull<<20;
        auto& bytes=member.bytes;
        if (!result->tarStream && format.keepName) mapStream(path,*source,stamp,member,limit,stop);
        if (!bytes && !result->tarStream && format.keepName) bytes=measure(reader,i,limit,stop);
        if (!bytes) return;
        if (bytes>limit) {result->oversize=true;return;}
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
        if (!result->tarStream) locate(*source,stamp,member);
        result->files.emplace(std::move(name),member);
    };
    if (result->tarStream) {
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
        if (!solid.groups.empty()) try {
            mapSolid(path,*source,*result,solid,stop);
        } catch (HRESULT hr) {
            if (hr==E_ABORT || stop.stop_requested()) throw E_ABORT;
        }
    }
    result->nameChars=maxNames-remaining;
    if (result->tar && result->tar->blocks) result->blockCount=result->tar->blocks->entries.size();
    else if (format.keepName && !result->files.empty()) {
        if (const auto& frames=result->files.begin()->second.blocks) result->blockCount=frames->entries.size();
    }
    result->modified=stamp.modified;
    for (const auto& volume:result->volumes) result->modified=std::max(result->modified,volume.second.modified);
    return result;
}

bool volumesCurrent(const Index& index) {
    return std::all_of(index.volumes.begin(),index.volumes.end(),[](const auto& v){
        return fileStamp(v.first)==v.second;
    });
}

struct Cached {
    Path path;
    std::shared_ptr<const Index> index;
};
std::mutex indexMutex;
std::list<Cached> indexes;
// A false flag prevents a scan which was in flight at album deletion from
// publishing a new directory or its restart dictionaries afterwards.
std::map<Path,bool,PathLess> indexing;
std::condition_variable_any indexed;

// The monitor, browser and player can discover the same archive together
// at startup. Only one of them should walk a long compressed stream.
struct Indexing {
    const Path& path;
    ~Indexing() {
        std::lock_guard guard(indexMutex);
        indexing.erase(path);
        indexed.notify_all();
    }
};
}

Paths cachedRoots() {
    std::lock_guard guard(indexMutex);
    Paths paths;
    for (const auto& entry:indexes) paths.push_back(entry.path);
    for (const auto& [path,live]:indexing) if (live) paths.push_back(path);
    return paths;
}

void discard(const Path& path) {
    std::lock_guard guard(indexMutex);
    if (auto it=indexing.find(path);it!=indexing.end()) it->second=false;
    std::erase_if(indexes,[&](const Cached& entry) {
        if (!samePath(entry.path,path)) return false;
        discardPages(*entry.index);
        return true;
    });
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
            if (refresh || i->index->stamp!=stamp) {discardPages(*i->index);indexes.erase(i);break;}
            indexes.splice(indexes.begin(),indexes,i);
            auto cached=indexes.front().index;
            guard.unlock();
            if (!volumesCurrent(*cached)) return list(path,stop,true,error);
            if (error) *error=Error::none;
            return cached;
        }
        indexing.emplace(path,true);
    }
    Indexing building{path};
    auto index=catalog(path,stamp,stop);
    if (stop.stop_requested() || fileStamp(path)!=stamp || !volumesCurrent(*index)) return {};
    // Never keep the archive locked between reads.
    std::lock_guard guard(indexMutex);
    if (!indexing.at(path)) {discardPages(*index);return {};}
    indexes.push_front({path,index});
    size_t entries=0,chars=0,blocks=0;
    for (auto i=indexes.begin();i!=indexes.end();++i) {
        entries+=i->index->files.size();
        chars+=i->index->nameChars;
        blocks+=i->index->blockCount;
        if (entries>maxItems || chars>maxNames || blocks>maxItems) {indexes.erase(i,indexes.end());break;}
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
    return {index->modified,it->second.bytes};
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

namespace {
void readFully(IInStream* input,uint64_t offset,void* data,DWORD size) {
    requireOK(input->Seek(offset,STREAM_SEEK_SET,nullptr));
    auto* dest=static_cast<BYTE*>(data);
    while (size) {
        UInt32 got{};
        requireOK(input->Read(dest,size,&got));
        if (!got || got>size) throw E_FAIL;
        dest+=got;
        size-=got;
    }
}

// Validate the local ZIP header against the central directory before using
// a physical byte range. Nonstandard sizes/flags fall back to the DLL.
bool zipStart(IInStream* input,const Member& member,uint64_t total,uint64_t& start) {
    BYTE header[30];
    if (member.offset>total || total-member.offset<sizeof(header)) return false;
    readFully(input,member.offset,header,sizeof(header));
    auto word=[&](size_t i){return unsigned(header[i])+(unsigned(header[i+1])<<8);};
    auto dword=[&](size_t i){return word(i)+(word(i+2)<<16);};
    // A data descriptor permits zero placeholders. In that case the central
    // directory already supplies the actual CRC and both sizes.
    const bool descriptor=(word(6)&8)!=0;
    auto matches=[&](uint64_t local,uint64_t value){return local==value || (descriptor && !local);};
    const auto packed=member.deflate?member.deflate->packed:member.bytes;
    if (dword(0)!=0x04034b50 || (word(6)&~(member.deflate?0x80eu:0x808u)) ||
        word(8)!=(member.deflate?8u:0u) || !matches(dword(14),*member.zipCrc)) return false;
    const auto extra=member.offset+sizeof(header)+word(26);
    start=extra+word(28);
    if (start>total || packed>total-start) return false;
    uint64_t compressed=dword(18),size=dword(22);
    if (compressed==UINT32_MAX || size==UINT32_MAX) {
        // ZIP64 local sizes follow the order unpacked, packed. A writer
        // can request ZIP64 even for small files of unknown initial size.
        std::vector<BYTE> fields(word(28));
        readFully(input,extra,fields.data(),DWORD(fields.size()));
        for (size_t i=0;i+4<=fields.size();) {
            const auto id=fields[i]|fields[i+1]<<8;
            const auto n=size_t(fields[i+2]|fields[i+3]<<8);
            i+=4;
            if (n>fields.size()-i) return false;
            if (id==1) {
                if (n<8 || (size==UINT32_MAX && compressed==UINT32_MAX && n<16)) return false;
                if (size==UINT32_MAX) {std::memcpy(&size,fields.data()+i,8);i+=8;}
                if (compressed==UINT32_MAX) std::memcpy(&compressed,fields.data()+i,8);
                return matches(size,member.bytes) && matches(compressed,packed);
            }
            i+=n;
        }
        return false;
    }
    return matches(compressed,packed) && matches(size,member.bytes);
}

class Disk final : public Source {
public:
    ComPtr<Input> input;
    Disk(const Path& path,std::stop_token token) {
        input.Attach(new Input(path));
        input->stop=token;
    }
    void read(uint64_t offset,void* data,DWORD size) override {readFully(input.Get(),offset,data,size);}
};

class MemberSource final : public Source {
    std::unique_ptr<Archive> archive;
    ComPtr<IInStream> input;
    const uint64_t length;
    uint64_t base{},checked{};
    std::optional<uint32_t> expected;
    uint32_t crc{};
    bool sequential{};
public:
    MemberSource(std::unique_ptr<Archive> layer,uint64_t bytes,std::stop_token stop)
        :archive(std::move(layer)),length(bytes),sequential(true) {
        input.Attach(new PipeInput(archive->reader.Get(),stop,length));
    }
    MemberSource(const Path& root,const Index& index,const Member& member,std::stop_token stop,
                 std::unique_ptr<Archive> layer={})
        :archive(std::move(layer)),length(member.bytes) {
        if (!archive && !member.deflate && member.offset!=UINT64_MAX && index.volumes.empty()) {
            auto* disk=new Input(root);
            input.Attach(disk);
            disk->stop=stop;
            base=member.offset;
            if (!member.zipCrc || zipStart(input.Get(),member,index.stamp.bytes,base)) {
                expected=member.zipCrc;
                return;
            }
            input.Reset();
            base=0;
        }

        if (!archive) archive=openArchive(root,stop);
        auto* reader=archive->reader.Get();
        if (!index.tarStream) {
            if (Property(reader,member.index,kpidEncrypted).yes()) throw E_FAIL;
            const auto size=declaredSize(reader,member.index);
            if (size && size!=length) throw E_FAIL;
            input=memberStream(reader,member.index);
            if (input) {
                UInt64 end{};
                if (input->Seek(0,STREAM_SEEK_END,&end)==S_OK && end==length) return;
                input.Reset();
            }
        }
        sequential=true;
        // Request only this item. The SDK seeks to its folder/solid group
        // and reconstructs any dictionary prefix inside that group itself.
        input.Attach(new PipeInput(reader,stop,length,member.index,index.tarStream));
    }

    void read(uint64_t offset,void* data,DWORD size) override {
        if (offset>length || size>length-offset) throw E_INVALIDARG;
        readFully(input.Get(),base+offset,data,size);
        // Check the CRC on a contiguous read, without scanning skipped bytes
        // merely to answer a random-access request.
        if (expected && offset==checked) {
            crc=checksum32(static_cast<const BYTE*>(data),size,crc);
            checked+=size;
            if (checked==length && crc!=*expected) throw E_FAIL;
        }
        if (sequential && offset+size==length) {
            // Read past the final byte to obtain the extraction/CRC status.
            BYTE extra{};
            UInt32 got{};
            requireOK(input->Read(&extra,1,&got));
            if (got) throw E_FAIL;
        }
    }
};

InputSource openBare(const Path& root,const Index& index,const Member& member,std::stop_token stop) {
    if (member.blocks) return blockSource(root,member,stop);
    if (member.deflate) {
        auto disk=std::make_unique<Disk>(root,stop);
        if (member.deflate->gzip) return inflateSource(std::move(disk),member,stop);
        uint64_t start{};
        if (zipStart(disk->input.Get(),member,index.stamp.bytes,start))
            return inflateSource(slice(std::move(disk),start,member.deflate->packed),member,stop);
    }
    return std::make_unique<MemberSource>(root,index,member,stop);
}
}

InputSource diskSource(const Path& root,std::stop_token stop) {return std::make_unique<Disk>(root,stop);}

uint64_t measureBlock(InputSource source,uint64_t packed,bool bzip,uint64_t limit,std::stop_token stop) {
    auto frame=logicalArchive(std::move(source),packed,bzip?L"block.bz2":L"block.zst",stop);
    return measure(frame->reader.Get(),0,limit,stop);
}
InputSource decodeBlock(InputSource source,uint64_t packed,Framing format,uint64_t size,std::stop_token stop) {
    const auto name=format==Framing::bzip?L"block.bz2":format==Framing::xz?L"block.xz":L"block.zst";
    auto frame=logicalArchive(std::move(source),packed,name,stop);
    return std::make_unique<MemberSource>(std::move(frame),size,stop);
}

std::unique_ptr<Source> openSource(const Path& root,const Index& index,const Member& member,std::stop_token stop) {
    InputSource source;
    if (index.tar) {
        auto outer=openBare(root,index,*index.tar,stop);
        if (member.offset!=UINT64_MAX) source=slice(std::move(outer),member.offset,member.bytes);
        else {
            auto tar=logicalArchive(std::move(outer),index.tar->bytes,L"album.tar",stop);
            source=std::make_unique<MemberSource>(root,index,member,stop,std::move(tar));
        }
    } else source=openBare(root,index,member,stop);
    if (stop.stop_requested() || fileStamp(root)!=index.stamp || !volumesCurrent(index)) throw E_FAIL;
    return source;
}
}
