#include "lyrics.h"
#include "media_file.h"
#include <algorithm>
#include <cwctype>

namespace lyrics {
namespace fs=std::filesystem;
using Text=std::wstring_view;
using namespace detail;

size_t Line::highlighted(int64_t time) const {
    if (words.empty()) return text.size();
    auto it=std::upper_bound(words.begin(),words.end(),time,[](auto t,const Word& w){return t<w.ms;});
    return it==words.begin()?0:std::prev(it)->end;
}

int Sheet::current(int64_t time) const {
    if (!timed) return -1;
    auto it=std::upper_bound(lines.begin(),lines.end(),time,[](auto t,const Line& line){return t<line.ms;});
    return int(it-lines.begin())-1;
}

bool supported(const fs::path& file) {
    auto ext=file.extension().wstring();
    for (auto suffix:{L".lrc",L".elrc",L".srt",L".txt"})
        if (!_wcsicmp(ext.c_str(),suffix)) return true;
    return false;
}

std::wstring detail::decode(std::string_view bytes,int encoding) {
    if (bytes.empty() || bytes.size()>maxBytes) return {};
    if (bytes.starts_with("\xff\xfe")) { encoding=1; bytes.remove_prefix(2); }
    else if (bytes.starts_with("\xfe\xff")) { encoding=2; bytes.remove_prefix(2); }
    else if (bytes.starts_with("\xef\xbb\xbf")) { encoding=3; bytes.remove_prefix(3); }
    else if (encoding==-1 && bytes.size()>=4) {
        if (!bytes[1] && !bytes[3]) encoding=1;
        if (!bytes[0] && !bytes[2]) encoding=2;
    }
    if (encoding==1 || encoding==2) {
        std::wstring result;
        result.reserve(bytes.size()/2);
        for (size_t i=0;i+1<bytes.size();i+=2) {
            const auto a=static_cast<unsigned char>(bytes[i]),b=static_cast<unsigned char>(bytes[i+1]);
            auto ch=wchar_t(encoding==1?a+(b<<8):b+(a<<8));
            if (!ch) break;
            result+=ch;
        }
        return result;
    }
    bytes=bytes.substr(0,bytes.find('\0'));
    if (bytes.empty()) return {};
    auto convert=[&](UINT page) {
        const int n=MultiByteToWideChar(page,MB_ERR_INVALID_CHARS,bytes.data(),int(bytes.size()),nullptr,0);
        std::wstring s(n,L' ');
        if (n) MultiByteToWideChar(page,MB_ERR_INVALID_CHARS,bytes.data(),int(bytes.size()),s.data(),n);
        return s;
    };
    auto result=convert(CP_UTF8);
    if (result.empty() && encoding<0) result=convert(54936); // GB18030 includes GBK
    if (result.empty() && encoding==0) result=convert(28591);
    return result;
}

namespace {
Text trim(Text s) {
    while (!s.empty() && iswspace(s.front())) s.remove_prefix(1);
    while (!s.empty() && iswspace(s.back())) s.remove_suffix(1);
    return s;
}
int number(Text& s) {
    int n=0,count=0;
    while (!s.empty() && s.front()>=L'0' && s.front()<=L'9') {
        if (++count>7) return -1;
        n=n*10+s.front()-L'0';
        s.remove_prefix(1);
    }
    return count?n:-1;
}
bool take(Text& s,wchar_t c) {
    if (!s.starts_with(c)) return false;
    s.remove_prefix(1);
    return true;
}
// Accept mm:ss, mm:ss.xx and hh:mm:ss,mmm. The last form is used by SRT.
int64_t timestamp(Text s) {
    auto a=number(s);
    if (a<0 || !take(s,L':')) return -1;
    auto b=number(s);
    if (b<0 || b>=60) return -1;
    int64_t seconds=a*60LL+b;
    if (take(s,L':')) {
        auto c=number(s);
        if (c<0 || c>=60) return -1;
        seconds=seconds*60+c;
    }
    int fraction=0;
    if (take(s,L'.') || take(s,L',')) {
        auto digits=s.size();
        fraction=number(s);
        if (fraction<0) return -1;
        for (;digits<3;++digits) fraction*=10;
        for (;digits>3;--digits) fraction/=10;
    }
    return s.empty()?seconds*1000+fraction:-1;
}
void enhanced(Line& line,Text raw) {
    int64_t start=line.ms;
    while (!raw.empty()) {
        const auto i=raw.find(L'<');
        line.text+=raw.substr(0,i);
        if (i==Text::npos) break;
        raw.remove_prefix(i+1);
        const auto end=raw.substr(0,24).find(L'>');
        auto t=end==Text::npos?-1:timestamp(raw.substr(0,end));
        if (t<0) {line.text+=L'<';continue;}
        if (line.words.empty()? !line.text.empty():line.words.back().end<line.text.size())
            line.words.push_back({start,line.text.size()});
        start=std::max(start,t);
        raw.remove_prefix(end+1);
    }
    if (start!=line.ms || !line.words.empty()) line.words.push_back({start,line.text.size()});
}
bool subtitle(Text s,int64_t& start,int64_t& end) {
    auto arrow=s.find(L"-->");
    if (arrow==Text::npos) return false;
    start=timestamp(trim(s.substr(0,arrow)));
    auto tail=trim(s.substr(arrow+3));
    end=timestamp(tail.substr(0,tail.find_first_of(L" \t")));
    return start>=0 && end>start;
}
Sheet readFile(const fs::path& file) {
    media_file::File in(file);
    if (!in.size || in.size>maxBytes) return {};
    std::string bytes(size_t(in.size),'\0');
    DWORD got{};
    if (!media_file::readAt(in.handle.get(),0,bytes.data(),DWORD(in.size),got) || got!=in.size) return {};
    in.handle.close();
    auto sheet=parse(decode(bytes));
    if (!sheet.lines.empty()) sheet.source=file;
    return sheet;
}
}

void detail::normalize(Sheet& sheet) {
    auto& lines=sheet.lines;
    std::stable_sort(lines.begin(),lines.end(),[](auto& a,auto& b){return a.ms<b.ms;});
    // Parallel translation tags share a timestamp. Keep both texts in one row.
    size_t out=0;
    for (size_t i=0;i<lines.size();++i) {
        auto& line=lines[i];
        if (out && lines[out-1].ms==line.ms) {
            auto& last=lines[out-1];
            if (last.text.empty()) last=std::move(line);
            else if (!line.text.empty() && last.text!=line.text && last.text.size()+line.text.size()+5<=maxLine) {
                last.text+=L"  /  "+line.text;
                last.words.clear();
            }
        } else {
            if (out!=i) lines[out]=std::move(line);
            ++out;
        }
    }
    lines.resize(out);
    if (std::none_of(lines.begin(),lines.end(),[](auto& l){return !l.text.empty();})) lines.clear();
    sheet.timed=!lines.empty();
}

Sheet parse(Text text) {
    if (text.size()>maxBytes) return {};
    Sheet plain,timed;
    int offset=0;
    size_t budget=maxBytes;
    bool inSubtitle=false;
    while (!text.empty()) {
        auto eol=text.find_first_of(L"\r\n");
        auto row=trim(text.substr(0,eol));
        if (eol==Text::npos) text={};
        else {
            const bool cr=text[eol]==L'\r';
            text.remove_prefix(eol+1);
            if (cr) take(text,L'\n');
        }
        if (row.empty()) {inSubtitle=false;continue;}
        if (row.size()>maxLine || timed.lines.size()>=maxLines || plain.lines.size()>=maxLines) return {};
        int64_t begin,end;
        if (subtitle(row,begin,end)) {
            timed.lines.push_back({begin,{},{},end});
            inSubtitle=true;
            continue;
        }
        if (inSubtitle) {
            auto& line=timed.lines.back();
            if (line.text.size()+row.size()+2>maxLine) return {};
            if (!line.text.empty()) line.text+=L"  ";
            line.text+=row;
            continue;
        }
        std::vector<int64_t> stamps;
        bool metadata=false;
        while (row.starts_with(L'[')) {
            auto close=row.find(L']');
            if (close==Text::npos) break;
            auto tag=trim(row.substr(1,close-1));
            auto ms=timestamp(tag);
            if (ms>=0) stamps.push_back(ms);
            else if (tag.size()>7 && !_wcsnicmp(tag.data(),L"offset:",7)) {
                auto value=trim(tag.substr(7));
                bool neg=take(value,L'-');
                if (!neg) take(value,L'+');
                int n=number(value);
                if (n>=0 && value.empty()) offset=neg?-n:n;
                metadata=true;
            } else if (tag.find(L':')!=Text::npos && !tag.empty() && iswalpha(tag.front())) metadata=true;
            else break;
            row=trim(row.substr(close+1));
        }
        if (stamps.empty()) {
            if (!metadata && timed.lines.empty()) plain.lines.push_back({0,std::wstring(row)});
            continue;
        }
        if (row.size()*stamps.size()>budget || timed.lines.size()+stamps.size()>maxLines) return {};
        budget-=row.size()*stamps.size();
        Line line{stamps.front()};
        enhanced(line,row);
        for (auto ms:stamps) {
            auto& copy=timed.lines.emplace_back(line);
            copy.ms=ms;
            for (auto& w:copy.words) w.ms+=ms-line.ms;
        }
    }
    if (timed.lines.empty()) return plain;
    for (auto& line:timed.lines) {
        line.ms-=offset;
        if (line.until!=INT64_MAX) line.until-=offset;
        for (auto& w:line.words) w.ms-=offset;
    }
    normalize(timed);
    return timed;
}

Sheet load(const fs::path& audio,const fs::path& manual,std::stop_token stop) {
    if (audio.empty() || stop.stop_requested()) return {};
    if (!manual.empty() && supported(manual)) {
        auto sheet=readFile(manual);
        if (!sheet.lines.empty()) return sheet;
    }
    Sheet plain;
    for (auto ext:{L".lrc",L".elrc",L".srt",L".txt"}) {
        if (stop.stop_requested()) return {};
        auto sheet=readFile(fs::path(audio).replace_extension(ext));
        if (sheet.timed) return sheet;
        if (plain.lines.empty()) plain=std::move(sheet);
    }
    if (stop.stop_requested()) return {};
    auto tagged=embedded(audio,stop);
    if (tagged.timed || plain.lines.empty()) return tagged;
    return plain;
}
}
