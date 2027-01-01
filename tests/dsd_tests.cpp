#include "dsd_reader.h"
#include "cover_fixture.h"
#include "id3.h"
#include "library.h"
#include "lyrics.h"
#include "pcm_reader.h"
#include <mferror.h>
#include <winioctl.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>

namespace fs=std::filesystem;
namespace {
void check(bool ok,const char* why) {if (!ok) throw std::runtime_error(why);}
std::string number(uint64_t n,unsigned bytes,bool le=false) {
    std::string s;
    for (unsigned i=0;i<bytes;++i) s+=char(n>>(8*(le?i:bytes-i-1)));
    return s;
}
std::string little(uint64_t n,unsigned bytes=4) {return number(n,bytes,true);}
std::string chunk(const char* id,const std::string& data) {
    return id+number(data.size(),8)+data+std::string(data.size()%2,'\0');
}
void write(const fs::path& path,const std::string& data) {
    std::ofstream out(path,std::ios::binary);
    check(bool(out.write(data.data(),data.size())),"fixture write");
}

struct Stereo {
    unsigned rate;
    std::string ch[2]; // MSB-first
    std::string dsf(bool lsb=true,const std::string& tag={}) const {
        const auto n=ch[0].size();
        const auto blocks=(n+4095)/4096;
        const auto end=92+blocks*8192;
        std::string out="DSD "+little(28,8)+little(end+tag.size(),8)+little(tag.empty()?0:end,8)+
            "fmt "+little(52,8)+little(1)+little(0)+little(2)+little(2)+little(rate)+little(lsb?1:8)+
            little(n*8,8)+little(4096)+little(0)+"data"+little(end-80,8);
        out.reserve(end+tag.size());
        for (size_t k=0;k<blocks;++k) for (const auto& stream:ch) {
            auto data=stream.substr(k*4096,4096);
            if (lsb) for (auto& b:data) {
                unsigned v=uint8_t(b);
                v=((v&0x55)<<1)|((v>>1)&0x55);
                v=((v&0x33)<<2)|((v>>2)&0x33);
                b=char((v<<4)|(v>>4));
            }
            data.resize(4096,'\0');
            out+=data;
        }
        out+=tag;
        return out;
    }
    std::string dff(bool swap=false,const std::string& tags={}) const {
        const auto props="SND "+chunk("FS  ",number(rate,4))+
            chunk("CHNL",number(2,2)+(swap?"SRGTSLFT":"SLFTSRGT"))+
            chunk("CMPR","DSD \x0e" "not compressed");
        std::string raw;
        raw.reserve(2*ch[0].size());
        for (size_t i=0;i<ch[0].size();++i) {
            raw+=ch[swap][i];
            raw+=ch[!swap][i];
        }
        return chunk("FRM8","DSD "+chunk("FVER",number(0x01050000,4))+chunk("PROP",props)+
            chunk("JUNK","abc")+chunk("DSD ",raw)+tags);
    }
};

// Deterministic second-order one-bit modulator. The 8 s manual fixtures start
// with one second on each channel for format_tests, then six seconds of probes.
Stereo signal(unsigned rate,unsigned seconds) {
    Stereo s{rate};
    const auto period=rate/10;
    const auto bits=seconds?rate*seconds:period*3+128*7;
    for (unsigned c=0;c<2;++c) {
        std::vector<double> wave(period);
        for (unsigned i=0;i<period;++i) {
            const double t=(i+.5)*2*std::numbers::pi/rate;
            for (int hz:{20,100,1000,5000,10000,15000,19000,20000})
                if (!c) wave[i]+=.06*std::sin(hz*t);
            if (c) for (int hz:{35000,41000,70500,300000}) wave[i]+=.1*std::sin(hz*t);
        }
        auto& raw=s.ch[c];
        raw.reserve(bits/8);
        double first=0,second=0,y=0;
        unsigned byte=0;
        for (unsigned i=0;i<bits;++i) {
            double x=wave[i%period];
            if (seconds && i<2*rate) x=(i/rate==c)?.4*std::sin((c?3000:1000)*2*std::numbers::pi*(i+.5)/rate):0;
            first+=x-y;
            second+=first-y;
            y=second>=0?1.:-1.;
            byte=byte*2+(y>0);
            if (i%8==7) raw+=char(byte);
        }
    }
    return s;
}

std::vector<float> decode(const fs::path& path) {
    PcmReader r(path);
    check(r.channels()==2 && r.rate()==88200,"PCM format");
    std::vector<float> result;
    std::array<float,1733> block;
    while (auto n=r.read(block,{})) {
        check(n%2==0,"partial stereo frame");
        result.insert(result.end(),block.begin(),block.begin()+n);
    }
    const auto total=result.size()/2;
    check(r.atEnd() && uint64_t(std::llround(r.duration()*88200))==total,"duration and padding");
    for (auto start:{0ull,1023ull,1024ull,2345ull,19000ull,total-5,total,2ull}) {
        r.seek(start/88200.);
        auto n=r.read(block,{});
        check(n==std::min<size_t>(block.size()-1,(total-start)*2) &&
            std::equal(block.begin(),block.begin()+n,result.begin()+2*start),"sample-accurate seek");
    }
    std::stop_source cancel;
    cancel.request_stop();
    check(!r.read(block,cancel.get_token()),"cancel");
    return result;
}

// Toggle one bit against an identical carrier on the other channel, once
// for each possible decimation phase. This measures the entire filter
// independently of the modulator's response and quantization noise.
void response(const fs::path& path,unsigned rate) {
    const int step=rate/88200;
    Stereo impulse{rate};
    for (auto& ch:impulse.ch) ch.assign(128*step*step/8,'\x69');
    for (int p=0;p<step;++p)
        impulse.ch[0][((p*128+64)*step+p)/8]^=char(128>>(p%8));
    write(path,impulse.dff());
    PcmReader reader(path);
    std::vector<float> pcm(step*128*2);
    for (auto rest=std::span(pcm);!rest.empty();) {
        const auto n=reader.read(rest,{});
        check(n>0,"truncated impulse");
        rest=rest.subspan(n);
    }
    auto gain=[&](double hz) {
        double a=0,b=0;
        for (int p=0;p<step;++p) for (int i=0;i<128;++i) {
            const int j=2*(128*p+i);
            const double h=(pcm[j]-pcm[j+1])*((0x69&(128>>(p%8)))?-.5:.5);
            const double phase=2*std::numbers::pi*((i-64)*step-p-.5)*hz/rate;
            a+=h*std::cos(phase);
            b+=h*std::sin(phase);
        }
        return 20*std::log10(std::hypot(a,b));
    };
    double ripple=0,worst=-300;
    for (int hz=0;hz<=20000;hz+=250) ripple=std::max(ripple,std::abs(gain(hz)));
    for (unsigned hz=32000;hz<=rate/2;hz+=hz<100000?500:10000) worst=std::max(worst,gain(hz));
    std::cout<<"DSD"<<rate/44100<<" passband max abs "<<ripple<<" dB, stopband max "<<worst<<" dB\n";
    check(ripple<.01 && worst<-100,"FIR response");
}

void metadata(const fs::path& dsf,const fs::path& dff,const Stereo& tiny) {
    auto frame=[](const char* type,const std::string& body) {
        return type+number(body.size(),4)+std::string(2,0)+body;
    };
    const auto jpeg=covers::thumbnail(bitmapFixture(103,48,48));
    const auto expected=covers::thumbnail(jpeg);
    auto data=frame("TIT2","\3测试")+frame("TPE1","\3artist")+frame("TALB","\3album")+
        cover_fixture::picture("broken",3,3,0)+cover_fixture::picture(cover_fixture::bytes(jpeg),4,3,0)+
        frame("USLT",std::string("\3eng\0",5)+"[00:01]test");
    auto tag=cover_fixture::tag(data,3);
    write(dsf,tiny.dsf(true,tag));
    write(dff,tiny.dff(false,chunk("ID3 ",tag)));
    for (const auto& path:{dsf,dff}) {
        media_file::File file(path);
        dsd::Info info;
        check(SUCCEEDED(dsd::inspect(file,info)) && info.tag,"tag position");
        auto tags=dsd::tags(file,info,{});
        check(tags.title==L"测试" && tags.artist==L"artist" && tags.album==L"album","ID3 text");
        check(!expected.empty() && covers::embedded(path).jpeg==expected,"DSD skips broken front cover");
        auto sheet=lyrics::load(path);
        check(sheet.timed && sheet.lines.size()==1 && sheet.lines[0].text==L"test","ID3 lyrics");
        PcmReader reader(path);
        std::array<float,4> pcm;
        check(reader.read(pcm,{})==2 && reader.atEnd(),"exclude tag and DSF padding");
    }
    write(dff,tiny.dff(false,chunk("DIIN",chunk("DIAR",number(3,4)+"abc")+chunk("DITI",number(4,4)+"test"))));
    media_file::File file(dff);
    dsd::Info info;
    check(SUCCEEDED(dsd::inspect(file,info)),"DIIN headers");
    auto tags=dsd::tags(file,info,{});
    check(tags.title==L"test" && tags.artist==L"abc","DFF native tags");
}

void largeFile(const fs::path& path,const Stereo& tiny) {
    winrt::file_handle f(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    check(bool(f),"create sparse file");
    DWORD done{};
    if (!DeviceIoControl(f.get(),FSCTL_SET_SPARSE,nullptr,0,nullptr,0,&done,nullptr)) {
        std::cout<<"Skipping 4 GiB seek on filesystem without sparse files\n";
        return;
    }
    const uint64_t bytes=(1ull<<32)+8192;
    auto head=tiny.dsf().substr(0,92);
    head.replace(12,8,little(bytes+92,8)).replace(64,8,little(bytes*4,8)).replace(84,8,little(bytes+12,8));
    check(WriteFile(f.get(),head.data(),92,&done,nullptr) && done==92,"write large header");
    LARGE_INTEGER offset{};
    offset.QuadPart=92+(1ll<<32);
    auto end=std::string(4096,'\xff')+std::string(4096,'\0');
    check(SetFilePointerEx(f.get(),offset,nullptr,FILE_BEGIN) &&
        WriteFile(f.get(),end.data(),8192,&done,nullptr) && done==8192,"sparse tail");
    f.close();
    PcmReader reader(path);
    reader.seek(reader.duration()-256./88200);
    std::array<float,1024> pcm;
    check(reader.read(pcm,{})==512 && reader.atEnd() && pcm[0]>.999f && pcm[1]<-.999f,"64-bit seek");
}

void test(const fs::path& dir) {
    const auto dsf=dir/"a.DSF",dff=dir/"b.dFf";
    check(isAudio(dsf) && isAudio(dff),"import extensions");
    for (unsigned rate:{2822400,5644800,11289600}) {
        const auto src=signal(rate,0);
        write(dsf,src.dsf());
        write(dff,src.dff());
        const auto pcm=decode(dsf);
        check(pcm==decode(dff),"DSF vs DFF");
        write(dsf,src.dsf(false));
        write(dff,src.dff(true));
        check(pcm==decode(dsf) && pcm==decode(dff),"bit and channel order");
        check(pcm.size()==2*(26460+7*11289600/rate),"output size");
        response(dff,rate);
        check(measureFile(dsf).audible(),"audio level");
    }
    auto reject=[](const fs::path& path,std::string bytes,HRESULT expected) {
        write(path,bytes);
        try {PcmReader r(path);} catch (const winrt::hresult_error& e) {
            check(e.code()==expected,"unexpected error type");
            return;
        }
        check(false,"invalid file accepted");
    };
    Stereo tiny{2822400,{"abcd","efgh"}};
    metadata(dsf,dff,tiny);
    largeFile(dir/"large.dsf",tiny);
    const auto a=tiny.dsf(),b=tiny.dff();
    reject(dsf,a.substr(0,a.size()-1),MF_E_INVALID_FILE_FORMAT);
    reject(dsf,std::string(a).replace(64,8,little(UINT64_MAX,8)),MF_E_INVALID_FILE_FORMAT);
    reject(dsf,std::string(a).replace(52,4,little(6)),MF_E_UNSUPPORTED_FORMAT);
    reject(dsf,std::string(a).replace(56,4,little(22579200)),MF_E_UNSUPPORTED_FORMAT);
    reject(dff,std::string(b).replace(b.find("CMPR")+12,4,"DST "),MF_E_TOPO_CODEC_NOT_FOUND);
    reject(dff,std::string(b).replace(b.find("PROP")+4,8,number(UINT64_MAX,8)),MF_E_INVALID_FILE_FORMAT);
}
}

int wmain(int argc,wchar_t** argv) try {
    if (argc==3 && std::wstring_view(argv[1])==L"--fixtures") {
        const fs::path dir=argv[2];
        fs::create_directories(dir);
        for (unsigned rate:{2822400,5644800,11289600}) {
            const auto src=signal(rate,8);
            const auto name="DSD"+std::to_string(rate/44100);
            write(dir/(name+".dsf"),src.dsf());
            write(dir/(name+".dff"),src.dff());
        }
    } else if (argc==4 && std::wstring_view(argv[1])==L"--decode") {
        PcmReader r(argv[2]);
        std::ofstream out(fs::path(argv[3]),std::ios::binary);
        std::array<float,PcmReader::blockBytes/sizeof(float)> block;
        while (auto n=r.read(block,{}))
            check(bool(out.write(reinterpret_cast<const char*>(block.data()),n*sizeof(float))),"PCM write");
        check(r.atEnd(),"EOF");
    } else {
        check(argc==1,"expected --fixtures dir or --decode input output");
        auto dir=fs::temp_directory_path()/("MyMusicDSD-"+std::to_string(GetCurrentProcessId()));
        check(fs::create_directory(dir),"temporary directory");
        winrt::init_apartment();
        test(dir);
        winrt::uninit_apartment();
        fs::remove_all(dir);
        std::cout<<"DSD tests passed\n";
    }
    return 0;
} catch (const std::exception& ex) {
    std::cerr<<ex.what()<<'\n';
    return 1;
}
