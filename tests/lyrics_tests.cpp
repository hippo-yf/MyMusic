#include "lyrics.h"
#include "library.h"
#include <windows.h>
#include <winrt/base.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs=std::filesystem;
namespace {
void check(bool ok,const char* what) { if (!ok) throw std::runtime_error(what); }
std::string integer(unsigned n,bool little=false) {
    std::string out;
    for (int i=0;i<4;++i) out+=char(n>>((little?i:3-i)*8));
    return out;
}
std::string length(const std::string& data,bool little=false) {
    return integer(static_cast<unsigned>(data.size()),little)+data;
}
std::string atom(const std::string& name,const std::string& body) {
    return integer(static_cast<unsigned>(body.size())+8)+name+body;
}
std::string id3(const std::string& name,const std::string& body) {
    auto frame=name+integer(unsigned(body.size()))+std::string(2,0)+body;
    return "ID3"+std::string("\3\0\0",3)+length(frame);
}
std::string wide(const std::wstring& text) {
    return std::string(reinterpret_cast<const char*>(text.c_str()),(text.size()+1)*sizeof(wchar_t));
}
std::string asfTag(const std::wstring& name,const std::string& value,bool binary) {
    auto shortValue=[](size_t n){return integer(static_cast<unsigned>(n),true).substr(0,2);};
    auto object=[](const std::string& id,const std::string& payload) {
        return id+integer(unsigned(payload.size()+24),true)+integer(0)+payload;
    };
    auto attribute=shortValue(1)+shortValue(wide(name).size())+wide(name)+shortValue(binary)+shortValue(value.size())+value;
    auto ext=object(std::string("\x40\xa4\xd0\xd2\x07\xe3\xd2\x11\x97\xf0\x00\xa0\xc9\x5e\xa8\x50",16),attribute);
    return object(std::string("\x30\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c",16),integer(1,true)+"\1\2"+ext);
}
void write(const fs::path& path,const std::string& bytes) {
    check(bool(std::ofstream(path,std::ios::binary)<<bytes),"write test file");
}
void run(const fs::path& dir) {
    using namespace lyrics;
    auto l=parse(L"[ar:demo]\r\n[00:01.20][0:03.2]<00:01.20>甲<00:01.50>乙\n[00:02]丙\n[offset:+100]");
    check(l.timed && l.lines.size()==3 && l.current(1099)==-1 && l.current(1100)==0 &&
          l.current(1900)==1 && l.current(3100)==2,"LRC order, repeated lines, offset");
    check(l.lines[2].text==L"甲乙" && l.lines[2].highlight(3250)==Highlight{0,1,.5f} &&
          l.lines[2].highlight(3400)==Highlight{1,2,0.f},"repeated ELRC shifts starts and ends");
    l=parse(L"[00:01]甲乙丙丁\n[00:05]结束");
    check(!l.hasWordTiming() && l.lines[0].highlight(3000,l.lines[1].ms)==Highlight{0,4,.5f} &&
          l.lines[0].highlight(999)==Highlight{},"estimate ordinary LRC only during the line");
    check(!parse(L"[00:01]<00:01>重复行时间").hasWordTiming(),"a repeated line start is not word timing");
    l=parse(L"[00:01]甲<00:02>乙\n[00:03]丙");
    check(l.lines.at(0).highlight(2500,l.lines.at(1).ms)==Highlight{1,2,.5f},
          "missing final end tag uses a nearby next line");
    for (auto row:{L"[00:01]<00:01.2>甲<00:02>乙<00:03>",
                   L"<00:01.2>甲<00:02>乙<00:03>",
                   L"[00:01:200]甲[00:02:000]乙[00:03:000]"}) {
        l=parse(row);
        const auto& line=l.lines.at(0);
        check(l.timed && line.text==L"甲乙" && line.words.size()==2 &&
              line.highlight(1199)==Highlight{} && line.highlight(1600)==Highlight{0,1,.5f} &&
              line.highlight(2500)==Highlight{1,2,.5f} && line.highlight(4000)==Highlight{1,2,1.f},
              "inline timestamps, delayed start, last-word end marker");
    }
    for (auto pair:{L"[00:01]AB\n[00:01]<00:01>甲<00:02>乙",
                    L"[00:01]<00:01>甲<00:02>乙\n[00:01]AB"}) {
        l=parse(pair);
        const auto& line=l.lines.at(0);
        check(l.lines.size()==1 && line.text==L"甲乙  /  AB" && line.originalLength==2 &&
              line.highlight(1500)==Highlight{0,1,.5f} && line.highlight(5000).end==2,
              "translation keeps word timings in either order");
    }
    l=parse(L"[00:01]甲乙\n[00:01]甲<00:02>乙");
    check(l.lines.size()==1 && l.lines[0].text==L"甲乙" && l.lines[0].words.size()==2,
          "prefer timed duplicate");
    for (auto row:{L"[1000,1500](1000,300,0)甲(1800,400,0)乙",L"[1000,1500]<0,300,0>甲<800,400,0>乙"}) {
        l=parse(row);
        const auto& line=l.lines.at(0);
        check(l.timed && line.text==L"甲乙" && line.highlight(1150)==Highlight{0,1,.5f} &&
              line.highlight(1600)==Highlight{0,1,1.f} && line.highlight(2000)==Highlight{1,2,.5f} &&
              line.highlight(2500)==Highlight{},"millisecond words with pauses and explicit end");
    }
    l=parse(L"1\r\n00:00:01,500 --> 00:00:02,500\r\nA\r\nB\r\n\r\n2\n00:00:04,000 --> 00:00:06,000\nC");
    check(l.timed && l.lines.size()==2 && l.lines[0].text==L"A  B" && l.lines[0].until==2500,"SRT");
    check(l.lines[0].highlight(2000)==Highlight{0,4,.5f} && l.lines[0].highlight(2500)==Highlight{},
          "subtitle progress and gap");
    l=parse(L"[1000,1500](1000,500,0)(甲)(1600,500,0)乙\n[offset:-200]");
    check(l.lines.at(0).text==L"(甲)乙" && l.lines[0].highlight(2050)==Highlight{3,4,.5f} &&
          l.lines[0].until==2700,"millisecond durations, offset and literal punctuation");
    check(parse(L"[ti:test]\n[00:00]").lines.empty() && parse(std::wstring(5000,L'A')).lines.empty(),"empty and oversized");
    auto file=dir/L"test.mp3";
    std::string uslt=id3("USLT",std::string("\3eng\0",5)+"one\ntwo");
    write(file,uslt);
    l=load(file);
    check(!l.timed && l.source.empty() && l.lines.size()==2 && l.lines[1].text==L"two","USLT");
    auto txt=dir/L"test.txt",sidecar=dir/L"test.lrc",manual=dir/L"user.txt";
    write(txt,"\xd6\xd0\xce\xc4");
    check(load(file).lines.at(0).text==L"中文","plain external GBK");
    auto sylt=id3("SYLT",std::string("\3eng\2\1\0A\0",9)+integer(1234)+std::string("B\0",2)+integer(2345));
    write(file,sylt);
    l=load(file);
    check(l.timed && l.lines.at(1).ms==2345 && l.source.empty(),"SYLT before plain text");
    auto timedText=id3("USLT",std::string("\3eng\0",5)+"[00:01]AB");
    auto syllables=id3("SYLT",std::string("\3eng\2\1\0A\0",9)+integer(1000)+std::string("B\n\0",3)+integer(1500));
    write(file,timedText.substr(0,6)+length(timedText.substr(10)+syllables.substr(10)));
    l=load(file);
    check(l.lines.at(0).text==L"AB" && l.lines[0].highlight(1250)==Highlight{0,1,.5f},
          "later embedded SYLT wins over line-synced USLT");
    write(sidecar,"\xef\xbb\xbf[00:01.3]line");
    check(load(file).source==sidecar,"timed external first");
    write(manual,std::string("\xfe\xff\0A\0\n\0B",8));
    l=load(file,manual);
    check(l.lines.at(1).text==L"B" && l.source==manual && !l.timed,"manual override, UTF-16 BE");
    check(load(file,dir/L"missing.lrc").source==sidecar,"missing manual file fallback");
    auto enhanced=dir/L"test.elrc";
    write(enhanced,"[00:01]<00:01>A<00:02>B");
    check(load(file).source==enhanced && load(file,sidecar).source==sidecar,
          "automatic word timing and explicit manual selection");
    auto yrc=dir/L"test.yrc";
    write(yrc,"[1000,1000](1000,500,0)A(1500,500,0)B");
    check(supported(yrc) && load(file,yrc).lines.at(0).words.size()==2,"plain YRC selection");
    auto flac=dir/L"vorbis.flac";
    auto block=length("test",true)+integer(1,true)+length("LYRICS=[01:01.23]abc",true);
    write(flac,"fLaC"+std::string("\x84",1)+integer(unsigned(block.size())).substr(1)+block);
    check(load(flac).lines.at(0).ms==61230,"FLAC");
    auto page=[](const std::string& sizes,const std::string& payload) {
        return "OggS"+std::string(22,0)+char(sizes.size())+sizes+payload;
    };
    auto ogg=dir/L"single.ogg",opus=dir/L"split.opus";
    auto vorbis="\3vorbis"+block;
    write(ogg,page(std::string("\1",1)+char(vorbis.size()),"A"+vorbis));
    check(load(ogg).lines.at(0).ms==61230,"Ogg Vorbis");
    auto tags="OpusTags"+length(std::string(245,'a'),true)+integer(1,true)+length("lyrics=[01:02]A",true);
    write(opus,page("\1\xff","A"+tags.substr(0,255))+page(std::string(1,char(tags.size()-255)),tags.substr(255)));
    check(load(opus).lines.at(0).ms==62000,"continued OpusTags packet");
    auto mp4=dir/L"mp4.m4a";
    auto data=atom("data",integer(1)+integer(0)+"[00:03]title");
    write(mp4,atom("ftyp","M4A ")+atom("moov",atom("udta",atom("meta",integer(0)+atom("ilst",atom("\xa9lyr",data))))));
    check(load(mp4).lines.at(0).ms==3000,"M4A");
    auto wav=dir/L"riff.wav";
    write(wav,"RIFF"+length("WAVEid3 "+length(uslt,true),true));
    check(load(wav).lines.at(1).text==L"two","WAV ID3");
    auto aiff=dir/L"iff.aiff";
    write(aiff,"FORM"+length("AIFFID3 "+length(sylt)));
    check(load(aiff).lines.at(0).ms==1234,"AIFF ID3");
    auto wma=dir/L"asf.wma";
    write(wma,asfTag(L"WM/Lyrics",wide(L"[00:12.5]甲"),false));
    check(load(wma).lines.at(0).ms==12500,"ASF UTF-16 lyrics");
    write(wma,asfTag(L"WM/Lyrics_Synchronised","\2\1"+wide(L"")+length(wide(L"乙")+integer(950),true),true));
    check(load(wma).lines.at(0).ms==950,"ASF synchronized blob");
    write(mp4,atom("ftyp","M4A ")+integer(0xffffffff)+"moov");
    check(load(mp4).lines.empty(),"truncated atom");
    std::stop_source stop;
    stop.request_stop();
    check(load(file,manual,stop.get_token()).lines.empty(),"cancelled");
    Library lib,restored;
    auto playlist=dir/L"lyrics.playlist";
    lib.defaultAlbum().items.push_back({file,L"test"});
    lib.defaultAlbum().items.push_back({wav,L"riff"});
    lib.defaultAlbum().items[1].lyricSettings=std::make_shared<LyricSettings>(manual,-600);
    lib.create(L"group").items.push_back({flac,L"vorbis"});
    lib.groups[1].items[0].lyricSettings=std::make_shared<LyricSettings>(fs::path{},300);
    check(lib.save(playlist) && restored.load(playlist),"playlist with sparse settings");
    auto& prefs=restored.defaultAlbum().items.at(1).lyricSettings;
    check(!restored.defaultAlbum().items.at(0).lyricSettings && prefs && prefs->delay==-600 &&
          prefs->file==manual && restored.groups.at(1).items.at(0).lyricSettings->delay==300,"settings round trip");
}
}
int main() {
    winrt::init_apartment();
    auto dir=fs::temp_directory_path()/(L"MyMusicLyrics-"+std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 1;
    int status=0;
    try { run(dir); }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n';status=1; }
    fs::remove_all(dir);
    winrt::uninit_apartment();
    return status;
}
