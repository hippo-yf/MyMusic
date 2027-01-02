#include "lyrics.h"
#include "archive.h"
#include "media_file.h"
#include "navidrome.h"
#include <algorithm>
#include <cwctype>
#include <map>

namespace lyrics {
namespace fs=std::filesystem;
using Text=std::wstring_view;
using namespace detail;
static constexpr Text extensions[]{L".ass",L".lrc",L".elrc",L".yrc",L".srt",L".txt"};

Highlight Line::highlight(int64_t time,int64_t next) const {
    if (time<ms || time>=until || text.empty()) return {};
    auto start=ms,stop=std::min(next,until);
    size_t first=0,last=originalLength?originalLength:text.size();
    if (!words.empty()) {
        auto it=std::upper_bound(words.begin(),words.end(),time,[](auto t,const Word& w){return t<w.ms;});
        if (it==words.begin()) return {};
        const auto& word=*--it;
        start=word.ms;
        last=word.end;
        if (it!=words.begin()) first=std::prev(it)->end;
        stop=std::min(stop,word.until);
        if (std::next(it)!=words.end()) stop=std::min(stop,std::next(it)->ms);
        // Respect the next line for short transitions. Avoid drawing one
        // unbounded final syllable across an entire instrumental break.
        else if (word.until==INT64_MAX && until==INT64_MAX) {
            const auto estimate=std::max<int64_t>(600,400*int64_t(last-first));
            if (stop>start+2*estimate) stop=start+estimate;
        }
    } else if (stop==INT64_MAX) stop=start+6000;
    const float fraction=time>=stop?1.f:float(time-start)/float(stop-start);
    return {first,last,fraction};
}

void Line::shift(int64_t delta) {
    ms+=delta;
    if (until!=INT64_MAX) until+=delta;
    for (auto& w:words) {
        w.ms+=delta;
        if (w.until!=INT64_MAX) w.until+=delta;
    }
}

bool Sheet::hasWordTiming() const {
    return std::any_of(lines.begin(),lines.end(),[](const Line& line){return !line.words.empty();});
}

Quality Sheet::quality() const {
    if (lines.empty()) return Quality::empty;
    const bool styled=std::any_of(lines.begin(),lines.end(),[](const Line& l){return !l.styles.empty();});
    if (hasWordTiming()) return styled?Quality::styledWords:Quality::words;
    if (styled) return Quality::styled;
    return timed?Quality::timed:Quality::plain;
}

Format Line::format(size_t begin,size_t end) const {
    if (styles.empty()) return {};
    auto first=std::lower_bound(styles.begin(),styles.end(),begin,
                                [](const StyleRun& r,size_t pos){return r.end<=pos;});
    auto last=std::lower_bound(first,styles.end(),end,
                               [](const StyleRun& r,size_t pos){return r.begin<pos;});
    if (first==last) return {};
    return {std::span<const StyleRun>(first,last),begin,!words.empty()};
}

int Sheet::current(int64_t time) const {
    if (!timed) return -1;
    auto it=std::upper_bound(lines.begin(),lines.end(),time,[](auto t,const Line& line){return t<line.ms;});
    return int(it-lines.begin())-1;
}

bool isAss(const fs::path& file) {
    return !_wcsicmp(file.extension().c_str(),L".ass");
}

bool supported(const fs::path& file) {
    const auto ext=file.extension();
    for (auto suffix:extensions)
        if (!_wcsicmp(ext.c_str(),suffix.data())) return true;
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
Text nextRow(Text& text) {
    const auto eol=text.find_first_of(L"\r\n");
    const auto row=trim(text.substr(0,eol));
    if (eol==Text::npos) text={};
    else {
        const bool cr=text[eol]==L'\r';
        text.remove_prefix(eol+1);
        if (cr) take(text,L'\n');
    }
    return row;
}
// Accept mm:ss, mm:ss.xx and hh:mm:ss,mmm. The last form is used by SRT.
int64_t timestamp(Text s) {
    auto a=number(s);
    if (a<0 || !take(s,L':')) return -1;
    auto b=number(s);
    if (b<0 || b>=60) return -1;
    int64_t seconds=a*60LL+b;
    if (take(s,L':')) {
        const auto digits=s.size();
        auto c=number(s);
        if (c>=0 && digits==3 && s.empty()) return seconds*1000+c;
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
int64_t wordStamp(Text& raw) {
    if (raw.empty() || (raw.front()!=L'<' && raw.front()!=L'[')) return -1;
    auto close=raw.substr(0,32).find(raw.front()==L'<'?L'>':L']');
    if (close==Text::npos) return -1;
    auto t=timestamp(trim(raw.substr(1,close-1)));
    if (t>=0) raw.remove_prefix(close+1);
    return t;
}

void enhanced(Line& line,Text raw) {
    auto start=line.ms;
    size_t first=0;
    bool tagged=false;
    while (!raw.empty()) {
        auto t=wordStamp(raw);
        if (t<0) {
            line.text+=raw.front();
            raw.remove_prefix(1);
            continue;
        }
        tagged=true;
        t=std::max(t,start);
        if (line.text.size()>first) {
            line.words.push_back({start,line.text.size(),t});
            first=line.text.size();
        }
        start=t;
    }
    // A closing time after the last glyph ends the word, not a new empty word.
    if (tagged && line.text.size()>first && (first || start!=line.ms))
        line.words.push_back({start,line.text.size()});
}

// Plain millisecond lyrics: [line start,duration] followed by timed tokens.
// Parentheses carry absolute starts, angle brackets carry offsets from the line.
bool millisecondLine(Text row,Line& line) {
    if (!take(row,L'[')) return false;
    int ms=number(row);
    if (ms<0 || !take(row,L',')) return false;
    int length=number(row);
    if (length<=0 || !take(row,L']')) return false;
    line.ms=ms;
    line.until=line.ms+length;
    row=trim(row);
    if (row.empty() || (row.front()!=L'(' && row.front()!=L'<')) return false;
    const wchar_t open=row.front(),close=open==L'('?L')':L'>';
    while (take(row,open)) {
        int pos=number(row);
        if (pos<0 || !take(row,L',')) return false;
        int span=number(row);
        if (span<0 || (take(row,L',') && number(row)<0) || !take(row,close)) return false;
        auto start=pos+(open==L'<'?line.ms:0);
        if (start<line.ms || start>line.until || (!line.words.empty() && start<line.words.back().ms)) return false;
        auto p=row.find(open);
        // Parentheses in the actual text are not token boundaries.
        while (p!=Text::npos) {
            auto candidate=row.substr(p+1);
            if (number(candidate)>=0 && candidate.starts_with(L',')) break;
            p=row.find(open,p+1);
        }
        auto token=row.substr(0,p);
        if (!token.empty()) {
            line.text+=token;
            line.words.push_back({start,line.text.size(),start+span});
        }
        if (p==row.npos) break;
        row.remove_prefix(p);
    }
    return !line.words.empty();
}
bool subtitle(Text s,int64_t& start,int64_t& end) {
    auto arrow=s.find(L"-->");
    if (arrow==Text::npos) return false;
    start=timestamp(trim(s.substr(0,arrow)));
    auto tail=trim(s.substr(arrow+3));
    end=timestamp(tail.substr(0,tail.find_first_of(L" \t")));
    return start>=0 && end>start;
}

bool starts(Text value,Text key) {
    return value.size()>=key.size() && !_wcsnicmp(value.data(),key.data(),key.size());
}
bool same(Text value,Text key) {
    return value.size()==key.size() && starts(value,key);
}
void addStyle(Line& line,size_t begin,const Style& style) {
    if (begin==line.text.size() || style==Style{}) return;
    auto& runs=line.styles;
    if (!runs.empty() && runs.back().end==begin && runs.back().style==style)
        runs.back().end=line.text.size();
    else runs.push_back({begin,line.text.size(),style});
}

uint32_t hexColor(Text digits) {
    if (digits.empty() || digits.size()>8) return Style::inherit;
    uint32_t value=0;
    for (auto c:digits) {
        value<<=4;
        if (c>=L'0' && c<=L'9') value+=c-L'0';
        else if (c>=L'A' && c<=L'F') value+=c-L'A'+10;
        else if (c>=L'a' && c<=L'f') value+=c-L'a'+10;
        else return Style::inherit;
    }
    return value&0xffffff;
}

// The same emphasis can appear in SRT and enhanced LRC. Strip only the
// supported tags and remap word ends as the visible text gets shorter.
void inlineStyles(Line& line) {
    if (line.text.find(L'<')==Text::npos) return;
    const auto source=std::move(line.text);
    line.text.clear();
    Text raw=source;
    size_t begin=0,read=0,kept=0;
    Style style;
    while (!raw.empty()) {
        const auto end=raw.front()==L'<'?raw.substr(0,96).find(L'>'):Text::npos;
        bool recognized=false;
        if (end!=Text::npos) {
            auto tag=trim(raw.substr(1,end-1));
            const bool on=!take(tag,L'/');
            Style next=style;
            recognized=true;
            if (same(tag,L"b")) next.bold=on;
            else if (same(tag,L"i")) next.italic=on;
            else if (same(tag,L"u")) next.underline=on;
            else if (same(tag,L"s")) next.strike=on;
            else if (!on && same(tag,L"font")) next.primary=Style::inherit;
            else if (on && starts(tag,L"font color=")) {
                auto color=trim(tag.substr(11));
                if (color.size()>=2 && (color.front()==L'"' || color.front()==L'\'') &&
                    color.back()==color.front()) color=color.substr(1,color.size()-2);
                take(color,L'#');
                next.primary=hexColor(color);
                recognized=color.size()==6 && next.primary!=Style::inherit;
            } else recognized=false;
            if (recognized) {
                addStyle(line,begin,style);
                begin=line.text.size();
                style=next;
                raw.remove_prefix(end+1);
            }
        }
        if (!recognized) {line.text+=raw.front();raw.remove_prefix(1);}
        while (read<line.words.size() && line.words[read].end<=source.size()-raw.size()) {
            Word word=line.words[read++];
            word.end=line.text.size();
            if (word.end && (!kept || word.end>line.words[kept-1].end)) line.words[kept++]=word;
        }
    }
    line.words.resize(kept);
    addStyle(line,begin,style);
}

uint32_t assColor(Text value) {
    // ASS uses &HAABBGGRR in style tables and &HBBGGRR& in overrides.
    if (starts(value,L"&H")) value.remove_prefix(2);
    if (value.ends_with(L'&')) value.remove_suffix(1);
    auto c=hexColor(value);
    if (c==Style::inherit) return c;
    return (c&255)<<16 | (c&0xff00) | (c>>16);
}

Text field(Text& row) {
    const auto comma=row.find(L',');
    auto value=trim(row.substr(0,comma));
    row=comma==Text::npos?Text{}:row.substr(comma+1);
    return value;
}

struct AssStyles {
    Text format=L"Name,Fontname,Fontsize,PrimaryColour,SecondaryColour,OutlineColour,BackColour,Bold,Italic,Underline,StrikeOut";
    // Both names and input columns refer to the file only during parsing.
    std::map<Text,Style> names;
    void add(Text row) {
        Text name,columns=format;
        Style style;
        while (!columns.empty() && !row.empty()) {
            const auto key=field(columns),v=field(row);
            const bool enabled=v==L"-1" || v==L"1";
            if (same(key,L"Name")) name=v;
            else if (same(key,L"PrimaryColour")) style.primary=assColor(v);
            else if (same(key,L"SecondaryColour")) style.secondary=assColor(v);
            else if (same(key,L"Bold")) style.bold=enabled;
            else if (same(key,L"Italic")) style.italic=enabled;
            else if (same(key,L"Underline")) style.underline=enabled;
            else if (same(key,L"StrikeOut")) style.strike=enabled;
        }
        if (!name.empty() && names.size()<maxLines) names[name]=style;
    }
    Style get(Text name) const {
        const auto it=names.find(name.empty()?L"Default":name);
        return it!=names.end()?it->second:Style{};
    }
    void apply(Style& style,const Style& base,Text tag) const {
        if (take(tag,L'r')) {style=tag.empty()?base:get(trim(tag));return;}
        const bool second=tag.starts_with(L"2c");
        if (second || tag.starts_with(L"1c")) tag.remove_prefix(1);
        if (take(tag,L'c')) {
            tag=trim(tag);
            if (tag.empty()) (second?style.secondary:style.primary)=second?base.secondary:base.primary;
            else if (auto c=assColor(tag);c!=Style::inherit) (second?style.secondary:style.primary)=c;
            return;
        }
        if (tag.size()<2) return;
        auto arg=trim(tag.substr(1));
        const int n=number(arg);
        if (!arg.empty() || n<0) return;
        switch (tag.front()) {
        case L'b': style.bold=n==1 || n>=600; break;
        case L'i': style.italic=n!=0; break;
        case L'u': style.underline=n!=0; break;
        case L's': style.strike=n!=0; break;
        }
    }
};

// ASS normally has nine fields before Text. Some exporters reorder columns
// or omit unused ones. Only split up to Text, which may itself contain commas.
struct AssFields {
    int start=1,end=2,style=3,text=9;
    void format(Text row) {
        start=end=style=text=-1;
        for (int i=0;i<64;++i) {
            const auto comma=row.find(L',');
            const auto name=trim(row.substr(0,comma));
            if (same(name,L"Start")) start=i;
            if (same(name,L"End")) end=i;
            if (same(name,L"Style")) style=i;
            if (comma==Text::npos) {
                if (same(name,L"Text")) text=i;
                break;
            }
            row.remove_prefix(comma+1);
        }
    }
    bool dialogue(Text& row,Line& line,Text& name) const {
        if (start<0 || end<0 || text<0) return false;
        for (int i=0;i<text;++i) {
            const auto comma=row.find(L',');
            if (comma==Text::npos) return false;
            const auto value=field(row);
            if (i==style) name=value;
            if (i==start || i==end) {
                if (value.find(L':')==value.rfind(L':')) return false;
                (i==start?line.ms:line.until)=timestamp(value);
            }
        }
        row=trim(row);
        return line.ms>=0 && line.until>line.ms && !row.empty();
    }
};

// Convert karaoke centiseconds to the player's UTF-16 timed ranges. An
// empty syllable still consumes time, while a style change consumes none.
bool assText(Text raw,Line& line,const AssStyles& styles,const Style& base) {
    Style style=base;
    size_t styleBegin=0;
    bool drawing=false,timed=false;
    int64_t start=line.ms,stop=INT64_MAX;
    size_t first=0;
    auto finish=[&] {
        if (timed && line.text.size()>first && start<line.until) {
            line.words.push_back({start,line.text.size(),std::min(stop,line.until)});
            first=line.text.size();
        }
    };
    while (!raw.empty()) {
        if (take(raw,L'{')) {
            addStyle(line,styleBegin,style);
            styleBegin=line.text.size();
            const auto end=raw.find(L'}');
            if (end==Text::npos) return false;
            auto block=raw.substr(0,end);
            raw.remove_prefix(end+1);
            for (auto pos=block.find(L'\\');pos!=Text::npos;pos=block.find(L'\\')) {
                block.remove_prefix(pos+1);
                auto tag=trim(block.substr(0,block.find(L'\\')));
                if (take(tag,L'p')) {
                    const int mode=number(tag);
                    if (mode>=0) drawing=mode!=0;
                    continue;
                }
                if (tag.starts_with(L'r')) drawing=false;
                if (!take(tag,L'k') && !take(tag,L'K')) {
                    styles.apply(style,base,tag);
                    continue;
                }
                const bool absolute=take(tag,L't');
                if (!absolute && !take(tag,L'f')) take(tag,L'o');
                tag=trim(tag);
                const int value=number(tag);
                if (value<0 || !tag.empty()) continue;
                finish();
                const int64_t ms=value*10LL;
                // \kt sets the next onset relative to the event, including
                // when it precedes a duration tag in the same override block.
                if (absolute) {
                    start=std::max(start,line.ms+ms);
                    stop=INT64_MAX;
                } else {
                    if (stop!=INT64_MAX) start=stop;
                    stop=start+ms;
                }
                timed=true;
            }
            continue;
        }
        auto ch=raw.front();
        raw.remove_prefix(1);
        if (drawing) continue;
        if (ch==L'\\') {
            if (take(raw,L'N')) {
                // Keep a second, untimed language out of the final syllable.
                finish();
                timed=false;
                line.text+=L"  ";
                if (line.text.size()>maxLine) return false;
                continue;
            }
            if (take(raw,L'n')) ch=L' ';
            else if (take(raw,L'h')) ch=L'\u00a0';
        }
        line.text+=ch;
        if (line.text.size()>maxLine) return false;
    }
    finish();
    addStyle(line,styleBegin,style);
    return line.text.size()<=maxLine && !trim(line.text).empty();
}

Sheet parseAss(Text text) {
    Sheet sheet;
    AssFields fields;
    AssStyles styles;
    bool inStyles=false;
    bool events=true; // Also accept a standalone Dialogue export.
    while (!text.empty()) {
        auto row=nextRow(text);
        if (row.starts_with(L'[')) {
            inStyles=same(row,L"[V4+ Styles]") || same(row,L"[V4 Styles]");
            events=same(row,L"[Events]");
            if (events) fields={};
        } else if (inStyles && starts(row,L"Format:")) {
            if (row.size()<=maxLine) styles.format=row.substr(7);
        } else if (inStyles && starts(row,L"Style:")) {
            styles.add(row.substr(6));
        } else if (events && starts(row,L"Format:")) {
            fields.format(row.substr(7));
        } else if (events && starts(row,L"Dialogue:")) {
            row.remove_prefix(9);
            Line line;
            Text name;
            if (!fields.dialogue(row,line,name) || !assText(row,line,styles,styles.get(name))) continue;
            if (sheet.lines.size()>=maxLines) return {};
            sheet.lines.push_back(std::move(line));
        }
    }
    normalize(sheet);
    return sheet;
}

Sheet readFile(const fs::path& file,std::stop_token stop) {
    media_file::File in(file,stop);
    if (!in.size || in.size>maxBytes) return {};
    std::string bytes(size_t(in.size),'\0');
    DWORD got{};
    if (!media_file::readAt(in,0,bytes.data(),DWORD(in.size),got) || got!=in.size) return {};
    in.close();
    const auto text=decode(bytes);
    // A malformed ASS file must not win automatic matching as plain text.
    auto sheet=isAss(file)?parseAss(text):parse(text);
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
            if (last.text.empty() || (last.words.empty() && !line.words.empty())) std::swap(last,line);
            if (last.text==line.text && last.styles.empty()) last.styles=std::move(line.styles);
            if (!line.text.empty() && last.text!=line.text && last.text.size()+line.text.size()+5<=maxLine) {
                if (!last.originalLength) last.originalLength=last.text.size();
                const auto offset=last.text.size()+5;
                for (auto& run:line.styles) last.styles.push_back({offset+run.begin,offset+run.end,run.style});
                last.text+=L"  /  "+line.text;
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
    take(text,L'\ufeff');
    text=trim(text);
    if (starts(text,L"[Script Info]") || starts(text,L"[Events]") ||
        starts(text,L"[V4+ Styles]") || starts(text,L"Dialogue:"))
        return parseAss(text);
    Sheet plain,timed;
    int offset=0;
    size_t budget=maxBytes;
    bool inSubtitle=false;
    while (!text.empty()) {
        auto row=nextRow(text);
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
        Line precise;
        if (millisecondLine(row,precise)) {
            timed.lines.push_back(std::move(precise));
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
        if (stamps.empty() && row.starts_with(L'<')) {
            auto head=row;
            auto ms=wordStamp(head);
            if (ms>=0) stamps.push_back(ms);
        }
        if (stamps.empty()) {
            if (!metadata && timed.lines.empty()) plain.lines.push_back({0,std::wstring(row)});
            continue;
        }
        if (row.size()*stamps.size()>budget || timed.lines.size()+stamps.size()>maxLines) return {};
        budget-=row.size()*stamps.size();
        Line line{stamps.front()};
        enhanced(line,row);
        for (auto ms:stamps) timed.lines.emplace_back(line).shift(ms-line.ms);
    }
    if (timed.lines.empty()) {
        for (auto& line:plain.lines) inlineStyles(line);
        return plain;
    }
    for (auto& line:timed.lines) inlineStyles(line);
    if (offset) for (auto& line:timed.lines) line.shift(-offset);
    normalize(timed);
    return timed;
}

struct FolderIndex::Root {
    struct Less {
        bool operator()(const std::wstring& a,const std::wstring& b) const {
            return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_LESS_THAN;
        }
    };
    fs::path path;
    std::map<std::wstring,std::vector<fs::path>,Less> files;
    HANDLE watch=INVALID_HANDLE_VALUE;
    explicit Root(const fs::path& p):path(p) {}
    ~Root() {reset();}
    void reset() {
        if (watch!=INVALID_HANDLE_VALUE) FindCloseChangeNotification(watch);
        watch=INVALID_HANDLE_VALUE;
        files.clear();
    }
    bool prepare(std::stop_token stop) {
        if (watch!=INVALID_HANDLE_VALUE && WaitForSingleObject(watch,0)==WAIT_TIMEOUT) return true;
        reset();
        // Watch before listing so changes during a long scan are not lost.
        // Text itself is always read afresh, only file names are cached.
        watch=FindFirstChangeNotificationW(path.c_str(),TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_DIR_NAME);
        std::vector<fs::path> pending{path};
        while (!pending.empty()) {
            auto folder=std::move(pending.back());
            pending.pop_back();
            if (stop.stop_requested()) {reset();return false;}
            WIN32_FIND_DATAW data{};
            struct Search {
                HANDLE handle;
                ~Search() {if (handle!=INVALID_HANDLE_VALUE) FindClose(handle);}
            };
            Search listing{FindFirstFileExW((folder/L"*").c_str(),FindExInfoBasic,&data,FindExSearchNameMatch,nullptr,0)};
            if (listing.handle==INVALID_HANDLE_VALUE) continue;
            do {
                if (stop.stop_requested()) {reset();return false;}
                const Text name=data.cFileName;
                if (name==L"." || name==L"..") continue;
                if (data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
                    // Never follow a junction back into the same tree.
                    if (!(data.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))
                        pending.push_back(folder/data.cFileName);
                } else if (supported(data.cFileName)) {
                    auto file=folder/data.cFileName;
                    files[file.stem().wstring()].push_back(std::move(file));
                }
            } while (FindNextFileW(listing.handle,&data));
        }
        return true;
    }
    Sheet match(const std::wstring& name,std::stop_token stop) {
        auto it=files.find(name);
        if (it==files.end()) return {};
        auto& paths=it->second;
        // Match the normal format preference on ties. For identical formats,
        // prefer the shallower file, then the path in a stable order.
        auto priority=[](const fs::path& file) {
            const auto ext=file.extension();
            size_t i=0;
            while (i<std::size(extensions) && _wcsicmp(ext.c_str(),extensions[i].data())) ++i;
            return std::pair{i,std::count(file.native().begin(),file.native().end(),fs::path::preferred_separator)};
        };
        std::sort(paths.begin(),paths.end(),[&](const auto& a,const auto& b) {
            auto x=priority(a),y=priority(b);
            return x==y?Less{}(a.native(),b.native()):x<y;
        });
        Sheet best;
        auto quality=Quality::empty;
        for (const auto& file:paths) {
            if (stop.stop_requested()) return {};
            auto sheet=readFile(file,stop);
            const auto rank=sheet.quality();
            if (rank==Quality::styledWords) return sheet;
            if (rank>quality) {quality=rank;best=std::move(sheet);}
        }
        return best;
    }
};

FolderIndex::FolderIndex()=default;
FolderIndex::~FolderIndex()=default;

void FolderIndex::configure(std::span<const fs::path> folders,bool refresh) {
    if (!refresh && std::equal(folders.begin(),folders.end(),roots_.begin(),roots_.end(),
        [](const auto& path,const auto& root){return path==root->path;})) return;
    roots_.clear();
    for (const auto& path:folders) roots_.push_back(std::make_unique<Root>(path));
}

Sheet FolderIndex::find(const fs::path& audio,Text trackTitle,std::stop_token stop) {
    const auto name=audio.stem().wstring();
    const std::wstring title(trackTitle);
    for (auto& root:roots_) {
        if (stop.stop_requested() || !root->prepare(stop)) return {};
        if (!title.empty() && CompareStringOrdinal(title.c_str(),-1,name.c_str(),-1,TRUE)!=CSTR_EQUAL) {
            auto sheet=root->match(title,stop);
            if (!sheet.lines.empty()) {sheet.trackRelative=true;return sheet;}
        }
        auto sheet=root->match(name,stop);
        if (!sheet.lines.empty()) return sheet;
    }
    return {};
}

Sheet load(const fs::path& audio,const fs::path& manual,std::stop_token stop,FolderIndex* folders,Text trackTitle,
           bool externalOnly) {
    if (audio.empty() || stop.stop_requested()) return {};
    if (!manual.empty() && supported(manual) && (!externalOnly || !archives::inside(manual))) {
        auto sheet=readFile(manual,stop);
        if (!sheet.lines.empty()) {sheet.trackRelative=true;return sheet;}
    }
    if (folders && !stop.stop_requested()) {
        auto sheet=folders->find(audio,trackTitle,stop);
        if (!sheet.lines.empty()) return sheet;
    }
    if (navidrome::remote(audio) || (externalOnly && archives::inside(audio))) return {};
    Sheet best;
    Quality quality=Quality::empty;
    for (Text ext:extensions) {
        if (stop.stop_requested()) return {};
        const auto path=fs::path(audio).replace_extension(ext);
        if (path==manual) continue;
        auto sheet=readFile(path,stop);
        const auto rank=sheet.quality();
        // Keep the earlier extension (ASS first) on equal-quality matches.
        if (rank==Quality::styledWords) return sheet;
        if (rank>quality) {
            quality=rank;
            best=std::move(sheet);
        }
    }
    if (stop.stop_requested()) return {};
    if (externalOnly) return best;
    auto tagged=embedded(audio,stop);
    if (tagged.quality()>quality) return tagged;
    return best;
}
}
