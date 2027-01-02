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

static void embeddedCovers(const fs::path& dir) {
    using namespace cover_fixture;
    const auto front=covers::thumbnail(bitmapFixture(201,64,48));
    const auto back=covers::thumbnail(bitmapFixture(40,48,64));
    const auto expected=covers::thumbnail(front);
    const auto other=covers::thumbnail(back);
    require(!expected.empty() && !other.empty() && expected!=other,"distinct test covers");
    auto write=[&](const fs::path& file,const std::string& data) {
        std::ofstream out(file,std::ios::binary);
        require(bool(out.write(data.data(),data.size())),"write tag fixture");
    };
    auto check=[&](const char* file,const std::string& data,const char* why) {
        const auto path=dir/file;
        write(path,data);
        auto img=covers::embedded(path);
        require(!img.failed && img.jpeg==expected,why);
    };
    const auto art=picture(bytes(front));
    const auto bad=picture("invalid");
    for (int enc=0;enc<=3;++enc)
        check("apic.mp3",tag(picture(bytes(front),3,4,enc)),"ID3v2.4 APIC description encodings");
    check("pic.mp3",tag(picture(bytes(front),3,2,0),2),"ID3v2.2 PIC");
    check("multi.mp3",tag(picture(bytes(back),4)+bad+art),"prefer the first decodable front");
    check("fallback.mp3",tag(bad+picture(bytes(front),4)),"broken front falls back to another picture");
    check("dli.mp3",tag("APIC"+number(art.size()-6,4,false,7)+number(1,2)+
          number(art.size()-10,4,false,7)+art.substr(10)),"APIC data length indicator");
    const auto raw=tag(art);
    auto length=[](const std::string& value,bool little=false) {return number(value.size(),4,little)+value;};
    check("pcm.wav","RIFF"+length("WAVEdata"+length("ABCD",true)+"id3 "+length(raw,true),true),"WAV id3 chunk");
    check("pcm.aiff","FORM"+length("AIFFID3 "+length(raw)),"AIFF ID3 chunk");
    auto block=[&](const ImageBytes& image,int kind) {
        return number(kind)+length("image/jpeg")+length("desc")+number(64)+number(48)+number(24)+
               number(0)+length(bytes(image));
    };
    const auto goodBlock=block(front,3);
    const auto backBlock=block(back,4);
    check("pictures.flac","fLaC"+std::string(1,6)+number(backBlock.size(),3)+backBlock+
          '\x86'+number(goodBlock.size(),3)+goodBlock,"FLAC front after back cover");
    auto comments=[&](const std::string& value) {
        return length("vendor",true)+number(1,4,true)+length(value,true);
    };
    const auto encoded=comments("METADATA_BLOCK_PICTURE="+encode(ImageBytes(goodBlock.begin(),goodBlock.end())));
    check("comment.flac","fLaC"+std::string(1,'\x84')+number(encoded.size(),3)+encoded,"FLAC base64 picture");
    auto page=[](const std::string& sizes,const std::string& data) {
        return "OggS"+std::string(22,0)+char(sizes.size())+sizes+data;
    };
    auto split=[&](const std::string& packet) {
        const auto n=packet.size()-255;
        return page("\1\xff","A"+packet.substr(0,255))+
               page(std::string(n/255,'\xff')+char(n%255),packet.substr(255));
    };
    check("continued.opus",split("OpusTags"+encoded),"continued Opus cover");
    check("continued.ogg",split("\3vorbis"+comments("COVERART="+encode(front))),"legacy Vorbis cover");
    auto atom=[](const char* type,const std::string& data) {return number(data.size()+8)+type+data;};
    const auto images=atom("data",number(13)+number(0)+"bad")+atom("data",number(13)+number(0)+bytes(front));
    const auto mp4=atom("ftyp","M4A ")+atom("mdat","skip")+atom("moov",atom("udta",
                   atom("meta",number(0)+atom("ilst",atom("covr",images)))));
    check("album.m4a",mp4,"MP4 skips broken cover");
    check("album.m4b",mp4,"M4B uses the same covr metadata");
    auto wide=[](const std::wstring& s){return std::string(reinterpret_cast<const char*>(s.c_str()),2*s.size()+2);};
    const auto field=std::string(1,3)+number(front.size(),4,true)+wide(L"image/jpeg")+wide(L"")+bytes(front);
    auto name=wide(L"WM/Picture");
    const auto fields=number(1,2,true)+number(name.size(),2,true)+name+number(1,2,true)+number(field.size(),2,true)+field;
    const auto desc=std::string("\x40\xa4\xd0\xd2\x07\xe3\xd2\x11\x97\xf0\x00\xa0\xc9\x5e\xa8\x50",16)+
                    number(24+fields.size(),8,true)+fields;
    check("asf.wma","\x30\x26\xb2\x75\x8e\x66\xcf\x11"+number(0,8)+number(30+desc.size(),8,true)+
          number(1,4,true)+"\1\2"+desc,"ASF WM/Picture");
    // Valid image larger than the previous 8 MiB APIC limit.
    {
        auto large=bitmapFixture(35,2048,1400);
        write(dir/"large.mp3",tag(picture(bytes(large))));
        checkImage(covers::embedded(dir/"large.mp3").jpeg,640,438);
    }
    write(dir/"bad.mp3",tag(bad));
    auto corrupt=covers::embedded(dir/"bad.mp3");
    require(corrupt.failed && corrupt.jpeg.empty(),"broken artwork is not a confirmed absence");
    write(dir/"empty.mp3",tag("padding only"));
    const auto empty=covers::embedded(dir/"empty.mp3");
    require(!empty.failed && empty.jpeg.empty(),"ordinary missing cover");
    write(dir/"truncated.m4a",atom("ftyp","M4A ")+number(1)+"moov"+std::string(8,'\xff'));
    require(covers::embedded(dir/"truncated.m4a").jpeg.empty(),"oversized extended MP4 atom");
    std::stop_source cancel;
    cancel.request_stop();
    require(covers::embedded(dir/"pictures.flac",cancel.get_token()).jpeg.empty(),"cancel artwork");
    const auto track=dir/"empty.mp3";
    write(dir/"folder.jpg",bytes(back));
    write(dir/"cover.jpg","bad");
    require(covers::adjacent(track).jpeg==other,"skip invalid sidecar");
    write(dir/"empty.png",bytes(front));
    require(covers::adjacent(track).jpeg==expected,"same stem before generic folder art");
}

static void run(const fs::path& dir) {
    embeddedCovers(dir);
    {
        const auto file=dir/"missing.playlist";
        std::ofstream out(file,std::ios::binary);
        out<<"MyMusic3 -2 -2 0 1 0.55 1 1 0 0 0 0 0 0 0 0 0 0 0 0\r\nU 0 0\r\nT "
           <<std::quoted(winrt::to_string((dir/"apic.mp3").native()))
           <<" \"\" \"\" 4 250 0 0 0 0 12 1 1 0 0.125 0.4 0 0 \"\"\r\n";
        out.close();
        Library legacy;
        require(legacy.load(file) && legacy.current() && !legacy.current()->coverKnown,
                "forget old negative entries without touching the track or the playlist");
    }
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
        require((t.coverId==lib.current()->coverId)==(i!=4),"non-adjacent legacy covers share the same ID");
        checkImage(lib.coverFor(t),640,320);
    }
    const auto jpg=cache/(key+".jpg");
    const auto stamp=fs::last_write_time(jpg);
    auto compressed=covers::thumbnail(bitmap);
    require(covers::store(state,compressed)==key && fs::last_write_time(jpg)==stamp,"duplicate does not rewrite");
    {
        Library aliases;
        for (int i=0;i<6;++i) {
            auto& group=aliases.create(std::to_wstring(i));
            auto& track=group.items.emplace_back();
            track.path=dir/(i==0?L"song.wav":i==5?L"other.wav":L"SONG.WAV");
            track.updateStamp({i==3?13ULL:12ULL,i==4?456ULL:123ULL});
            if (i==2) track.setCoverKey(key);
        }
        aliases.linkCovers();
        for (int i=0;i<6;++i) {
            const auto& t=aliases.groups[i].items.front();
            require(i<3?t.coverId==lib.current()->coverId:!t.coverId,
                    "a later album supplies missing art only for the same source and stamp");
        }
        aliases.groups[0].items.front().updateStamp({15,123});
        aliases.rememberCover(aliases.groups[1].items.front(),lib.defaultAlbum().items[4].coverKey());
        require(!aliases.groups[0].items[0].coverId &&
                aliases.groups[2].items[0].coverId==lib.defaultAlbum().items[4].coverId &&
                lib.current()->coverKey()==key,"changing one source detaches it without changing unrelated artwork");
    }
    auto id=lib.create(L"新专辑").id;
    lib.move({lib.defaultId,0},{id,0});
    lib.move({lib.defaultId,3},{lib.defaultId,0});
    require(lib.activeId==id && lib.save(state),"save moved cover references");
    Library restored;
    restored.load(state);
    require(!restored.hasInlineCovers() && restored.current() && restored.current()->coverKey()==key &&
            restored.coverFor(*restored.current())==compressed && !restored.current()->level.measured() &&
            restored.match.enabled && !restored.match.reference,"restore artwork without stale 3.7 level");
    for (const auto& t:restored.defaultAlbum().items)
        require((t.coverId==restored.current()->coverId)==(t.coverKey()==key),"share IDs across albums after restore");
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
