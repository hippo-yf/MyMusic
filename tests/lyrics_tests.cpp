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
void folderLyrics(const fs::path& dir) {
    using namespace lyrics;
    const auto audio=dir/L"Track.03.mp3",local=dir/L"Track.03.lrc",manual=dir/L"选定.txt";
    const auto a=dir/L"歌词一",b=dir/L"歌词二",nested=a/L"专辑"/L"Disc 1";
    fs::create_directories(nested);
    fs::create_directory(b);
    const auto low=b/L"Track.03.lrc",high=nested/L"track.03.TXT",title=a/L"第二轨.lrc";
    write(audio,id3("USLT",std::string("\3eng\0",5)+"[00:01]embedded"));
    write(local,"[00:00]<00:00>local<00:01> words");
    write(manual,"manual");
    write(high,"first folder");
    write(low,"[00:00]second folder");
    write(title,"[00:00]part");
    write(a/L"track.03.ass","invalid");
    write(a/L"track.03.lrc","");
    FolderIndex index;
    Paths roots{dir/L"offline",a,b};
    index.configure(roots);
    auto automatic=[&]{return load(audio,{},{},&index);};
    check(automatic().source==high,"recursive case-insensitive match has priority over local and embedded lyrics");
    check(load(audio,manual,{},&index).source==manual,"manual file wins over folder index");
    check(load(audio,dir/L"missing.txt",{},&index).source==high,"missing manual file falls back");
    auto part=load(audio,{},{},&index,L"第二轨");
    check(part.source==title && part.trackRelative && !automatic().trackRelative,"CUE title gets per-track timing");
    write(a/L"track.03.lrc","[00:00]new contents");
    check(automatic().source==a/L"track.03.lrc","re-read contents and prefer timed lyrics inside a root");
    std::swap(roots[1],roots[2]);
    index.configure(roots);
    check(automatic().source==low,"ordered folder precedence");
    fs::remove(low);
    check(automatic().source==a/L"track.03.lrc","deleted indexed file falls back");
    fs::create_directories(b/L"new");
    write(b/L"new"/L"track.03.lrc","[00:00]added");
    for (int i=0;i<100 && automatic().source!=b/L"new"/L"track.03.lrc";++i) Sleep(5);
    check(automatic().source==b/L"new"/L"track.03.lrc","directory notifications refresh a cached index");
    std::stop_source cancel;
    cancel.request_stop();
    check(load(audio,{},cancel.get_token(),&index).lines.empty(),"cancelled lookup");
    index.configure(Paths{dir/L"missing"});
    check(automatic().source==local,"missing roots preserve existing sidecar quality choice");
    fs::remove(local);
    check(automatic().lines.at(0).text==L"embedded","embedded fallback without a sidecar");
}

void assLyrics(const fs::path& dir) {
    using namespace lyrics;
    const auto input=LR"([Script Info]
Title: ignored
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, Bold, Italic, Underline, StrikeOut
Style: Main,Arial,36,&H00332211,&H00FF9900,-1,0,0,0
Style: Other,Arial,36,&H0000BBCC,&H00000000,0,-1,0,0
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Comment: 0,0:00:00.00,0:00:00.50,Main,,0,0,0,,skip
Dialogue: 0,1:02:03.04,1:02:05.00,Other,,0,0,0,,A,B\NC\nD\hE
Dialogue: 0,0:00:01.00,0:00:05.00,Other,,0,0,0,,translation
Dialogue: 0,0:00:01.00,0:00:05.00,Main,,0,0,0,,{\an8\pos(45,40)\k20}{\kf40}甲{\i1\K30}乙{\1c&H0000FF&\ko50\u1}丙{\rOther\kt200\k40}丁
Dialogue: 0,0:00:00.00,0:00:04.00,Main,,0,0,0,,{\p1}m 0 0 l 1 1{\p0}
Dialogue: 0,0:00:15.00,0:00:10.00,Main,,0,0,0,,bad
[Fonts]
Dialogue: 0,0:00:00.00,0:00:01.00,Main,,0,0,0,,ignored)";
    auto sheet=parse(input);
    check(sheet.quality()==Quality::styledWords && sheet.lines.size()==2,"ASS dialogue filtering and sorting");
    auto& first=sheet.lines[0];
    check(first.text==L"甲乙丙丁  /  translation" && first.originalLength==4 && first.words.size()==4 &&
          first.highlight(1199)==Highlight{} && first.highlight(1400)==Highlight{0,1,.5f} &&
          first.highlight(1750)==Highlight{1,2,.5f} && first.highlight(2150)==Highlight{2,3,.5f} &&
          first.highlight(2800)==Highlight{2,3,1.f} && first.highlight(3200)==Highlight{3,4,.5f} &&
          first.highlight(5000)==Highlight{},"ASS karaoke durations, pauses, explicit onsets and end");
    check(first.styles.size()==5 && first.styles[0].style.primary==0x112233 &&
          first.styles[0].style.secondary==0x0099ff && first.styles[0].style.bold &&
          first.styles[1].style.italic && first.styles[2].style.underline && first.styles[2].style.primary==0xff0000 &&
          !first.styles[3].style.bold && first.styles[3].style.italic && first.styles[4].begin==9 &&
          first.format(1,3).runs.size()==2 && first.format(4,9).runs.empty(),"ASS named, inline and translated styles");
    const auto& hour=sheet.lines[1];
    check(hour.ms==3723040 && hour.until==3725000 && hour.text==L"A,B  C D\u00a0E","ASS timestamps and escapes");
    auto custom=parse(L"[events]\nFormat: End, Start, Text\ndialogue: 0:00:03.50,0:00:02.00,{\\s1}A{\\s0}B,C");
    check(custom.quality()==Quality::styled && custom.lines[0].ms==2000 && custom.lines[0].text==L"AB,C" &&
          custom.lines[0].styles[0].style.strike && custom.lines[0].styles[0].end==1,"custom ASS columns");
    check(parse(L"[Events]\nFormat: Start,Text\nDialogue: 0:00:00.00,broken").lines.empty() &&
          parse(L"[Events]\nDialogue: 0,broken,0:00:05.00,Default,,0,0,0,,no").lines.empty(),
          "malformed ASS never displays metadata as text");
    const auto audio=dir/L"pair.mp3",ass=dir/L"pair.ass",lrc=dir/L"pair.lrc",enhanced=dir/L"pair.elrc";
    const auto srt=dir/L"pair.srt";
    write(audio,id3("USLT",std::string("\3eng\0",5)+"plain"));
    const std::string row="\xef\xbb\xbf[Events]\r\nDialogue: 0,0:00:01.00,0:00:04.00,Default,,0,0,0,,";
    check(supported(dir/L"FILE.AsS") && !supported(dir/L"file.ass.bak"),"ASS file filter");
    write(lrc,"[00:01]plain timed");
    write(ass,row+"plain ASS");
    check(load(audio).source==ass,"ASS wins equal line timing");
    write(srt,"1\n00:00:01,000 --> 00:00:03,000\n<i>styled</i>");
    check(load(audio).source==srt,"visible styling beats unstyled ASS");
    write(ass,row+"{\\b1}styled ASS");
    check(load(audio).source==ass,"ASS wins equal styling");
    write(enhanced,"[00:01]<00:01>A<00:02>B");
    check(load(audio).source==enhanced,"word timing beats styled ASS without words");
    write(ass,row+"{\\k50}A{\\kf50}B");
    check(load(audio).source==ass && load(audio).quality()==Quality::words,"karaoke alone is not a style");
    write(enhanced,"[00:01]<00:01><b>A</b><00:02><font color=\"#0077DD\">B</font>");
    auto winner=load(audio);
    check(winner.source==enhanced && winner.quality()==Quality::styledWords &&
          winner.lines[0].text==L"AB" && winner.lines[0].styles[1].style.primary==0x0077dd &&
          winner.lines[0].highlight(1500)==Highlight{0,1,.5f},"styling and timing beat timing alone");
    write(ass,"\xff\xfe"+wide(input));
    check(load(audio).source==ass && load(audio,lrc).source==lrc &&
          load(audio,dir/L"missing.lrc").source==ass,"styled UTF-16 karaoke ASS wins ties, respect manual selections");
    write(ass,"[Script Info]\n[Events]\nComment: 0,no lyrics");
    check(load(audio).source==enhanced && load(audio,ass).source==enhanced,"invalid ASS fallback");
    write(ass,std::string(detail::maxBytes+1,'X'));
    check(load(audio).source==enhanced,"oversized ASS fallback");
    write(ass,row+"{\\c&H00FF00&}styled");
    write(enhanced,"[00:01]line");
    write(audio,id3("USLT",std::string("\3eng\0",5)+"[00:01]<00:01>A<00:02>B"));
    check(load(audio).source.empty() && load(audio).quality()==Quality::words,"embedded timing beats styled sidecar");
    const auto playlist=dir/L"manual-ass.playlist";
    Library lib;
    lib.defaultAlbum().append({audio});
    check(lib.save(playlist) && lib.load(playlist),"read playlist before assigning ASS");
    lib.defaultAlbum().items.at(0).lyricSettings=std::make_shared<LyricSettings>(ass,200);
    check(lib.save(playlist) && lib.load(playlist) && fs::exists(playlist.native()+L".bak") &&
          lib.defaultAlbum().items.at(0).lyricSettings->file==ass &&
          lib.defaultAlbum().items.at(0).lyricSettings->delay==200,"manual ASS selection persists with upgrade backup");
}
void run(const fs::path& dir) {
    using namespace lyrics;
    assLyrics(dir);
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
    check(load(file).source.empty() && load(file).hasWordTiming(),"embedded SYLT beats line timing");
    write(file,uslt);
    check(load(file).source==sidecar,"timed sidecar beats plain embedded text");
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
    try { run(dir);folderLyrics(dir); }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n';status=1; }
    fs::remove_all(dir);
    winrt::uninit_apartment();
    return status;
}
