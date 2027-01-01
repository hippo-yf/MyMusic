#include "archive.h"
#include "archive_formats.h"
#include <objbase.h>
#include <propidl.h>
#include "../third_party/7zip/CPP/7zip/Archive/IArchive.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <sstream>

namespace archives {
namespace formats {
namespace {
using namespace NArchive::NHandlerPropID;
using Handlers=std::vector<Handler>;
using Table=std::map<std::wstring,Handlers,std::less<>>;

HMODULE library() {
    // Use the same local DLL for enumeration and extraction. Never search
    // the working directory, the music folder or PATH.
    static const auto module=[] {
        wchar_t exe[32768];
        const auto n=GetModuleFileNameW(nullptr,exe,DWORD(std::size(exe)));
        if (!n || n>=std::size(exe)) return HMODULE{};
        const auto dll=Path(exe).replace_filename(L"7z.dll");
        return LoadLibraryExW(dll.c_str(),nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    }();
    return module;
}
template<class T> T api(const char* name) {
    const auto module=library();
    auto proc=module?GetProcAddress(module,name):nullptr;
    if (!proc) throw HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    return std::bit_cast<T>(proc);
}

struct Property : PROPVARIANT {
    Property(UInt32 index,PROPID key) {
        static const auto get=api<Func_GetHandlerProperty2>("GetHandlerProperty2");
        PropVariantInit(this);
        if (get(index,key,this)!=S_OK) PropVariantClear(this);
    }
    ~Property() {PropVariantClear(this);}
    std::wstring text() const {return vt==VT_BSTR && bstrVal?std::wstring(bstrVal,SysStringLen(bstrVal)):L"";}
};

wchar_t lower(wchar_t ch) {
    return ch>=L'A' && ch<=L'Z'?static_cast<wchar_t>(ch+32):ch;
}

Table enumerate() {
    const auto countFormats=api<Func_GetNumberOfFormats>("GetNumberOfFormats");
    UInt32 count{};
    if (countFormats(&count)!=S_OK || !count || count>4096) throw E_FAIL;
    Table table;
    for (UInt32 i=0;i<count;++i) {
        Property id(i,kClassID),keep(i,kKeepName);
        if (id.vt!=VT_BSTR || SysStringByteLen(id.bstrVal)!=sizeof(GUID)) continue;
        Handler format;
        std::memcpy(&format.cls,id.bstrVal,sizeof(GUID));
        format.name=Property(i,kName).text();
        format.keepName=(keep.vt==VT_BOOL && keep.boolVal) || format.name==L"Z";
        std::wistringstream extensions(Property(i,kExtension).text()),inner(Property(i,kAddExtension).text());
        for (std::wstring ext;extensions>>ext;) {
            std::wstring extra;
            inner>>extra;
            format.tar=extra==L".tar";
            std::transform(ext.begin(),ext.end(),ext.begin(),lower);
            table[L"."+ext].push_back(format);
        }
    }
    // Prefer the specific reader when a suffix represents several formats.
    // APKs are normally ZIPs, and an optical disc may have both UDF and ISO.
    auto prefer=[&](const wchar_t* suffix,const wchar_t* name) {
        if (auto it=table.find(suffix);it!=table.end())
            std::stable_partition(it->second.begin(),it->second.end(),[&](const auto& f){return f.name==name;});
    };
    prefer(L".apk",L"zip");
    prefer(L".iso",L"Udf");
    prefer(L".rar",L"Rar5");
    // Raw images may be partitioned. Virtual disks may in turn identify
    // a plain filesystem as an MBR stream. Try both without losing priority.
    auto image=table.find(L".img"),partition=table.find(L".mbr");
    if (image!=table.end() && partition!=table.end()) {
        const auto filesystems=image->second;
        image->second.insert(image->second.end(),partition->second.begin(),partition->second.end());
        partition->second.insert(partition->second.end(),filesystems.begin(),filesystems.end());
    }
    auto alias=[&](const wchar_t* suffix,const wchar_t* base) {
        if (auto it=table.find(base);it!=table.end()) table.try_emplace(suffix,it->second);
    };
    alias(L".cb7",L".7z");
    alias(L".cbr",L".rar");
    alias(L".cbt",L".tar");
    for (auto suffix:{L".cbz",L".pptx",L".msix",L".war",L".ear",L".whl",L".kmz"}) alias(suffix,L".zip");
    alias(L".bz",L".bz2");
    alias(L".bzip",L".bz2");
    alias(L".tb2",L".tbz2");
    alias(L".zstd",L".zst");
    alias(L".tzstd",L".tzst");
    alias(L".tlz",L".lzma");
    if (auto it=table.find(L".tlz");it!=table.end()) for (auto& h:it->second) h.tar=true;

    // An EXE may be an SFX. Try its archive payload before the PE reader.
    // The executable is data only and is never launched.
    Handlers sfx;
    for (auto suffix:{L".7z",L".rar",L".zip",L".nsis",L".cab"})
        if (auto it=table.find(suffix);it!=table.end()) for (auto h:it->second) {
            h.stub=true;
            sfx.push_back(std::move(h));
        }
    auto& exe=table[L".exe"];
    exe.insert(exe.begin(),sfx.begin(),sfx.end());
    return table;
}

Table registry() try {
    return enumerate();
} catch (HRESULT) {
    // Retain the ability to report the missing DLL for existing playlists.
    Table fallback;
    for (auto suffix:{L".zip",L".7z",L".rar",L".cbz",L".cb7",L".cbr",L".tar",L".gz",L".tgz",
                      L".xz",L".bz2",L".txz",L".tbz2",L".zst",L".tzst",L".cab",L".iso"})
        fallback[suffix].emplace_back();
    return fallback;
}
}

const std::vector<Handler>& candidates(std::wstring_view suffix) {
    static const Handlers empty;
    wchar_t key[64];
    if (suffix.size()<2 || suffix.size()>std::size(key) || suffix.front()!=L'.') return empty;
    std::transform(suffix.begin(),suffix.end(),key,lower);
    static const Table table=registry();
    const auto it=table.find(std::wstring_view(key,suffix.size()));
    return it==table.end()?empty:it->second;
}

IInArchive* create(const Handler& format) {
    static const auto make=api<Func_CreateObject>("CreateObject");
    IInArchive* reader{};
    if (format.name.empty()) throw HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    if (make(&format.cls,&IID_IInArchive,reinterpret_cast<void**>(&reader))!=S_OK || !reader) throw E_FAIL;
    // LZMA2's parallel decoder may read an entire solid block ahead and
    // retain it even while playback is paused. Keep decompression on demand.
    if (format.name==L"7z" || format.name==L"xz") {
        ISetProperties* properties{};
        if (reader->QueryInterface(IID_ISetProperties,reinterpret_cast<void**>(&properties))==S_OK) {
            const wchar_t* key=L"mt";
            PROPVARIANT value{};
            value.vt=VT_UI4;
            value.ulVal=1;
            properties->SetProperties(&key,&value,1);
            properties->Release();
        }
    }
    return reader;
}
}

bool supported(const Path& path) {
    const std::wstring_view s=path.native();
    const auto dot=s.rfind(L'.');
    return dot!=s.npos && !ImportFilter::type(path) && !formats::candidates(s.substr(dot)).empty();
}

Path firstPart(const Path& path) {
    auto ext=path.extension();
    Path first;
    if (!_wcsicmp(ext.c_str(),L".z01")) first=Path(path).replace_extension(L".zip");
    else if (!_wcsicmp(ext.c_str(),L".r00")) first=Path(path).replace_extension(L".rar");
    else if (!_wcsicmp(ext.c_str(),L".rar") || !_wcsicmp(ext.c_str(),L".swm")) {
        auto stem=path.stem().wstring();
        const auto start=stem.find_last_not_of(L"0123456789")+1;
        if (!start || start==stem.size() || stem.size()-start>8) return {};
        if (!_wcsicmp(ext.c_str(),L".rar")) {
            if (start<5 || _wcsnicmp(stem.c_str()+start-5,L".part",5)) return {};
            std::fill(stem.begin()+start,stem.end(),L'0');
            stem.back()=L'1';
        } else stem.resize(start);
        first=path.parent_path()/(stem+ext.native());
    } else return {};
    if (samePath(path,first)) return {};
    auto regular=[](const Path& file) {
        const auto attr=GetFileAttributesW(file.c_str());
        return attr!=INVALID_FILE_ATTRIBUTES && !(attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
    };
    return regular(path) && regular(first)?first:Path{};
}

namespace {
// Read just the final suffix of each component. Ordinary audio filenames
// don't need a DLL lookup. A real directory called music.zip stays a folder.
size_t boundary(const Path& path,bool includeRoot) {
    const std::wstring_view s=path.native();
    for (auto dot=s.find(L'.');dot!=s.npos;) {
        const auto end=std::min(s.size(),s.find_first_of(L"\\/",dot));
        if (end==s.size() && !includeRoot) break;
        const auto last=s.rfind(L'.',end-1);
        if (!formats::candidates(s.substr(last,end-last)).empty()) {
            const auto attr=GetFileAttributesW(Path(s.substr(0,end)).c_str());
            if (attr==INVALID_FILE_ATTRIBUTES || !(attr&FILE_ATTRIBUTE_DIRECTORY)) return end;
        }
        dot=s.find(L'.',end);
    }
    return 0;
}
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
        if (root.extension()==L".001" && supported(stem)) return folderName(stem);
        if (!_wcsicmp(stem.extension().c_str(),L".tar"))
            for (auto& handler:formats::candidates(root.extension().native()))
                if (handler.keepName || handler.name==L"zip" || handler.name==L"7z" ||
                    handler.name==L"Rar" || handler.name==L"Rar5") return stem.stem().wstring();
        return stem.wstring();
    }
    return root.filename().wstring();
}
}
