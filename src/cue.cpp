#include "cue.h"
#include "archive.h"
#include "library.h"
#include "lyrics.h"
#include "ape_reader.h"
#include "media_file.h"
#include "id3.h"
#include <algorithm>
#include <map>
#include <set>
#include <optional>
#include <cstring>

namespace cue {
namespace fs=std::filesystem;
using Text=std::wstring_view;
using Bytes=std::string_view;
bool isSheet(const fs::path& p) {return !_wcsicmp(p.extension().c_str(),L".cue");}
bool mayContainSheet(const fs::path& p) {
    const auto ext=p.extension();
    return !_wcsicmp(ext.c_str(),L".flac") || !_wcsicmp(ext.c_str(),L".ape");
}
namespace {
Text trim(Text t) {
    const auto first=t.find_first_not_of(L" \r\t");
    if (first==Text::npos) return {};
    return t.substr(first,t.find_last_not_of(L" \r\t")-first+1);
}
Text word(Text& t) {
    t=trim(t);
    const auto p=t.find_first_of(L" \t");
    const auto result=t.substr(0,p);
    t= p==Text::npos?Text{}:trim(t.substr(p));
    return result;
}
bool eq(Text a,Text b) {return a.size()==b.size() && !_wcsnicmp(a.data(),b.data(),a.size());}
Text unquote(Text t) {
    return t.size()>=2 && t.front()=='"' && t.back()=='"'?t.substr(1,t.size()-2):t;
}
int number(Text t) {
    if (t.empty() || t.size()>6) return -1;
    int v=0;
    for (auto c:t) {
        if (c<'0' || c>'9') return -1;
        v=v*10+c-'0';
    }
    return v;
}
std::optional<double> indexTime(Text t) {
    const auto a=t.find(':'),b=t.rfind(':');
    if (a==b) return {};
    const int m=number(t.substr(0,a)),s=number(t.substr(a+1,b-a-1)),frames=number(t.substr(b+1));
    if (m<0 || s<0 || s>=60 || frames<0 || frames>=75) return {};
    return (m*60+s)+frames/75.;
}
fs::path resolve(const fs::path& sheet,Text value,const ImportFilter* filter,const Snapshot* scan) {
    if (value.empty() || value.size()>32767 || value.find(L'\0')!=Text::npos) return {};
    // A sheet is metadata, not authorization to access a remote share.
    fs::path name(value);
    const auto archive=archives::container(sheet);
    if (!archive.empty() && name.has_root_path()) name=name.filename();
    if (name.has_root_name() && name.root_name()!=sheet.root_name()) name=name.filename();
    auto file=(sheet.parent_path()/name).lexically_normal();
    // A FILE reference inside an archive may not leave its container.
    if (!archive.empty() && !FolderSource{archive,true}.contains(file)) return {};
    // A loose sheet can name an archive member. Check the container before
    // regular() tries to open it, including for format fallback probes.
    if (filter && !filter->allowsContainer(file)) return {};
    if (scan && !scan->unchangedArchives.empty() && scan->unchangedArchives.contains(archives::container(file)))
        return {};
    if (isAudio(file) && archives::regular(file)) return file;
    // Rippers often leave "album.wav" in the sheet after lossless compression.
    if (name.has_parent_path()) {
        file=sheet.parent_path()/name.filename();
        if (isAudio(file) && archives::regular(file)) return file;
    }
    fs::path candidate;
    for (auto ext:ImportFilter::extensions) {
        file.replace_extension(ext);
        if (!isAudio(file) || !archives::regular(file)) continue;
        if (!candidate.empty()) return {};
        candidate=file;
    }
    return candidate;
}

Songs parse(Text text,const fs::path& sheet,bool embedded,std::stop_token stop,const ImportFilter* filter=nullptr,
            const Snapshot* scan=nullptr) {
    Songs result;
    std::wstring album,performer;
    fs::path source=embedded?sheet:fs::path{};
    Song pending;
    bool inTrack=false,hasIndex=false;
    std::set<unsigned> numbers;
    std::map<fs::path,size_t,PathLess> last;
    auto commit=[&] {
        if (pending.part.number && hasIndex && !pending.path.empty()) {
            if (!numbers.insert(pending.part.number).second) return false;
            auto [it,first]=last.emplace(pending.path,result.size());
            if (!first) {
                auto& previous=result[it->second].part.range;
                if (previous.start>=pending.part.range.start) return false;
                previous.end=pending.part.range.start;
                it->second=result.size();
            }
            if (pending.artist.empty()) pending.artist=performer;
            pending.album=album.empty()?sheet.stem().wstring():album;
            result.push_back(std::move(pending));
        }
        pending={};
        hasIndex=false;
        return true;
    };
    unsigned files=0;
    while (!text.empty() && !stop.stop_requested()) {
        const auto end=text.find_first_of(L"\r\n");
        Text line=trim(text.substr(0,end));
        text=end==Text::npos?Text{}:text.substr(end+1);
        auto key=word(line);
        if (eq(key,L"FILE")) {
            if (!commit() || ++files>999) return {};
            if (embedded) continue;
            const auto split=line.find_last_of(L" \t");
            auto file=trim(line.substr(0,split));
            if (line.ends_with(L'"')) file=line;
            source=resolve(sheet,unquote(file),filter,scan);
        } else if (eq(key,L"TRACK")) {
            if (!commit()) return {};
            inTrack=true;
            const auto id=number(word(line));
            if (id>0 && id<=999 && eq(word(line),L"AUDIO")) {
                pending.path=source;
                pending.part={sheet,unsigned(id),{}};
            }
        } else if (eq(key,L"TITLE")) (inTrack?pending.title:album)=unquote(line).substr(0,4096);
        else if (eq(key,L"PERFORMER")) (inTrack?pending.artist:performer)=unquote(line).substr(0,4096);
        else if (eq(key,L"INDEX") && pending.part.number && number(word(line))==1) {
            const auto time=indexTime(word(line));
            if (!time || hasIndex) return {};
            pending.part.range.start=*time;
            hasIndex=true;
        }
    }
    if (!commit() || stop.stop_requested()) return {};
    return result;
}

uint64_t big(Bytes b) {
    uint64_t value=0;
    for (unsigned char c:b) value=(value<<8)|c;
    return value;
}
Songs flacSheet(const fs::path& path,Bytes b,unsigned rate,uint64_t samples) {
    if (!rate || b.size()<396) return {};
    const unsigned count=uint8_t(b[395]);
    b.remove_prefix(396);
    Songs songs;
    for (unsigned i=0;i<count;++i) {
        if (b.size()<36) return {};
        auto offset=big(b.substr(0,8));
        const unsigned id=uint8_t(b[8]),n=uint8_t(b[35]);
        const bool data=(uint8_t(b[21])&128)!=0;
        b.remove_prefix(36);
        if (offset>(1ULL<<36) || b.size()<n*12) return {};
        for (unsigned j=0;j<n;++j) {
            if (b[8]==1) {
                const auto delta=big(b.substr(0,8));
                if (delta>(1ULL<<36)) return {};
                offset+=delta;
            }
            b.remove_prefix(12);
        }
        if (samples && offset>samples) return {};
        const double at=double(offset)/rate;
        if (!songs.empty()) {
            if (at<=songs.back().part.range.start) return {};
            songs.back().part.range.end=at;
        }
        if (i+1==count || data) break; // final record is the lead-out
        if (!id || (!songs.empty() && id<=songs.back().part.number)) return {};
        songs.push_back({path,{path,id,{at,0}},{},{},path.stem().wstring()});
    }
    return songs;
}
}

Songs read(const fs::path& path,std::stop_token stop,const ImportFilter* filter,const Snapshot* scan) try {
    if (stop.stop_requested() || (filter && !filter->allowsContainer(path))) return {};
    if (ape::isFile(path)) return parse(ape::cueSheet(path,stop),path,true,stop);
    if (!isSheet(path) && !mayContainSheet(path)) return {};
    media_file::File file(path,stop);
    std::string prefix;
    auto get=[&](uint64_t pos,size_t len) {
        if (pos>file.size || len>file.size-pos || !len || len>lyrics::detail::maxBytes || stop.stop_requested())
            return std::string{};
        if (pos+len<=prefix.size()) return prefix.substr(pos,len);
        std::string s(len,0);
        DWORD got{};
        if (!media_file::readAt(file,pos,s.data(),DWORD(len),got) || got!=len) s.clear();
        return s;
    };
    if (isSheet(path)) return parse(lyrics::detail::decode(get(0,file.size)),path,false,stop,filter,scan);
    // Small Vorbis comments usually fit in one read, even with many fields.
    prefix=get(0,std::min<uint64_t>(file.size,8192));
    uint64_t pos=0,samples=0;
    if (prefix.starts_with("ID3") && prefix.size()>=10) pos=10ULL+id3::be(Bytes(prefix).substr(6,4),7);
    if (get(pos,4)!="fLaC") return {};
    pos+=4;
    unsigned rate=0;
    for (int i=0;i<256 && pos+4<=file.size;++i) {
        const auto header=get(pos,4);
        if (header.empty()) break;
        pos+=4;
        const auto size=id3::be(Bytes(header).substr(1));
        if (pos+size>file.size) return {};
        const int type=header[0]&127;
        if (!type && size>=34) {
            const auto info=big(get(pos+10,8));
            rate=unsigned(info>>44);
            samples=info&((1ULL<<36)-1);
        } else if (type==5) {
            auto songs=flacSheet(path,get(pos,size),rate,samples);
            if (!songs.empty()) return songs;
        } else if (type==4) {
            // Skip picture and other potentially large Vorbis comment values.
            uint64_t at=pos;
            auto length=[&]() {
                const auto data=get(at,4);
                at+=4;
                uint32_t n{};
                if (data.size()==4) std::memcpy(&n,data.data(),4);
                return n;
            };
            const auto vendor=length();
            at+=vendor;
            if (at+4<=pos+size) {
                auto count=std::min(1024u,length());
                while (count-- && at+4<=pos+size) {
                    auto n=length();
                    if (at+n>pos+size || stop.stop_requested()) break;
                    if (n>9 && !_strnicmp(get(at,9).c_str(),"CUESHEET=",9)) {
                        auto songs=parse(lyrics::detail::decode(get(at+9,n-9)),path,true,stop);
                        if (!songs.empty()) return songs;
                    }
                    at+=n;
                }
            }
        }
        pos+=size;
        if (header[0]&128) break;
    }
    return {};
} catch (const std::exception&) {return {};}
}
