#include "cover_fixture.h"
#include <windows.h>
#include <wincrypt.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <fstream>
#include <iostream>
#include <iomanip>

using Microsoft::WRL::ComPtr;
namespace fs=std::filesystem;
void require(bool value,const char* what) { if (!value) throw std::runtime_error(what); }

std::string encode(const ImageBytes& bytes) {
    DWORD size{};
    constexpr DWORD flags=CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF;
    auto n=static_cast<DWORD>(bytes.size());
    winrt::check_bool(CryptBinaryToStringA(bytes.data(),n,flags,nullptr,&size));
    std::string text(size,'\0');
    winrt::check_bool(CryptBinaryToStringA(bytes.data(),n,flags,text.data(),&size));
    text.resize(size);
    return text;
}

void checkImage(ImageBytes bytes,UINT width,UINT height) {
    require(bytes.size()>100 && bytes.size()<100000 && bytes[0]==255 && bytes[1]==216,"compressed JPEG");
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    winrt::check_hresult(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&wic)));
    winrt::check_hresult(wic->CreateStream(&stream));
    winrt::check_hresult(stream->InitializeFromMemory(bytes.data(),static_cast<DWORD>(bytes.size())));
    winrt::check_hresult(wic->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&decoder));
    winrt::check_hresult(decoder->GetFrame(0,&frame));
    UINT w{},h{};
    winrt::check_hresult(frame->GetSize(&w,&h));
    require(w==width && h==height,"preserve aspect, no upscaling");
}

static void run(const fs::path& dir) {
    auto state=dir/L"legacy.playlist";
    const auto cache=dir/L"cache"/L"covers";
    auto bitmap=bitmapFixture(63);
    auto alternate=bitmapFixture(117);
    auto portrait=bitmapFixture(100,120,180);
    checkImage(covers::thumbnail(portrait),120,180);
    ImageBytes invalid{1,2,3};
    require(covers::thumbnail(invalid).empty(),"reject non-image");
    {
        std::ofstream out(state,std::ios::binary);
        out<<"MyMusic3 -2 -2 0 1 0.55 1 1 0 0 0 0 0 0 0 0 0 0 0 0\r\nV 1 0.125\r\nU 0 0\r\n";
        for (int i=1;i<=6;++i) {
            auto data=encode(i==5?alternate:bitmap);
            out<<"T "<<std::quoted(winrt::to_string((dir/(std::to_wstring(i)+L".wav")).native()))
               <<" \"\" \"\" 4 250 0 0 0 0 12 1 1 0 0.125 0.4 0";
            if (i%2==0) out<<' '<<data.size();
            out<<"\r\nC "<<data<<"\r\n";
        }
    }
    const auto oldSize=fs::file_size(state);
    Library lib;
    lib.load(state);
    require(lib.hasInlineCovers() && lib.defaultAlbum().size()==6 && lib.current(),"older playlist first load");
    require(lib.match.enabled && !lib.match.reference && !lib.current()->level.measured() && lib.volume==.55,
            "forget earlier RMS and reference while retaining matching and manual volume");
    for (int i=0;i<6;++i) {
        auto& t=lib.defaultAlbum().items[i];
        require(t.storedCover.length && t.coverKey().empty() && lib.coverFor(t)==(i==4?alternate:bitmap),
                "read inline covers, CRLF and optional lengths");
    }
    const auto blocked=dir/L"occupied";
    fs::create_directory(blocked);
    require(!lib.save(blocked) && fs::file_size(state)==oldSize && lib.coverFor(*lib.current())==bitmap,
            "failed replace preserves source");
    require(lib.save(state) && !lib.hasInlineCovers(),"migrate inline cover ranges");
    auto key=lib.current()->coverKey();
    require(covers::validKey(key) && !lib.current()->storedCover.length,"keep only content address");
    require(fs::file_size(state)<4096 && oldSize>10000000,"bounded playlist size");
    int files=0;
    for (const auto& file:fs::directory_iterator(cache)) {
        require(file.path().extension()==L".jpg","cache contains only JPEGs");
        ++files;
    }
    require(files==2,"six tracks share two covers");
    for (int i=0;i<6;++i) {
        const auto& t=lib.defaultAlbum().items[i];
        require((t.coverKey()==key)==(i!=4),"different cover gets separate key");
        checkImage(lib.coverFor(t),640,320);
    }
    const auto jpg=cache/(key+".jpg");
    const auto stamp=fs::last_write_time(jpg);
    auto compressed=covers::thumbnail(bitmap);
    require(covers::store(state,compressed)==key && fs::last_write_time(jpg)==stamp,"duplicate does not rewrite");
    auto id=lib.create(L"新专辑").id;
    lib.move({lib.defaultId,0},{id,0});
    lib.move({lib.defaultId,3},{lib.defaultId,0});
    require(lib.activeId==id && lib.save(state),"save moved cover references");
    Library restored;
    restored.load(state);
    require(!restored.hasInlineCovers() && restored.current() && restored.current()->coverKey()==key &&
            restored.coverFor(*restored.current())==compressed && !restored.current()->level.measured() &&
            restored.match.enabled && !restored.match.reference,"restore artwork without stale 3.7 level");
    auto& changed=restored.defaultAlbum().items.front();
    changed.updateStamp({33,999});
    require(changed.coverKey().empty() && !changed.coverKnown && restored.coverFor(changed).empty(),
            "file replacement invalidates index");
    require(!covers::validKey(std::string(64,'z')) && covers::load(state,"../other.jpg").empty(),"safe cache key");
    std::ofstream(jpg,std::ios::binary)<<"corrupt";
    require(restored.coverFor(*restored.current()).empty(),"detect corrupt file");
    require(covers::store(state,compressed)==key && restored.coverFor(*restored.current())==compressed,"repair cache");
    const auto other=dir/L"other"/L"copy.playlist";
    require(restored.save(other),"copy playlist to different directory");
    Library copy;
    copy.load(other);
    require(copy.current() && copy.coverFor(*copy.current())==compressed,"portable cache relocation");
    std::cout<<"tracks=6, distinct JPEGs="<<files<<" playlist "<<oldSize<<" -> "<<fs::file_size(state)<<'\n';
}

int main() {
    winrt::init_apartment();
    auto dir=fs::temp_directory_path()/(L"MyMusic-covers-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 2;
    int status=0;
    try {run(dir);}
    catch (const winrt::hresult_error& e) {std::cerr<<std::hex<<e.code().value<<'\n';status=1;}
    catch (const std::exception& e) {std::cerr<<e.what()<<'\n';status=1;}
    winrt::uninit_apartment();
    std::error_code ec;
    fs::remove_all(dir,ec);
    return status;
}
