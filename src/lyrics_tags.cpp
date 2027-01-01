#include "lyrics.h"
#include "archive.h"
#include "media_tags.h"
#include "id3.h"
#include <windows.h>
#include <shobjidl.h>
#include <propkey.h>
#include <winrt/base.h>
#include <algorithm>

// Read only headers and lyric fields. Skip image frames, audio chunks and
// MP4 mdat by offset, even when the metadata follows several GB of audio.
namespace lyrics::detail {
namespace {
using Bytes=std::string_view;
using id3::be;
uint32_t le(Bytes b) {
    uint32_t n=0;
    for (auto i=b.size();i;--i) n=(n<<8)+static_cast<unsigned char>(b[i-1]);
    return n;
}
bool consume(Bytes& data,int enc,Bytes& field) {
    size_t unit=(enc==1 || enc==2)?2:1;
    for (size_t i=0;i+unit<=data.size();i+=unit) {
        if (data[i] || (unit==2 && data[i+1])) continue;
        field=data.substr(0,i);
        data.remove_prefix(i+unit);
        return true;
    }
    return false;
}

Sheet synchronizedText(Bytes b,int enc) {
    Sheet sheet;
    Bytes raw;
    while (!b.empty() && sheet.lines.size()<maxLines) {
        if (!consume(b,enc,raw) || b.size()<4) return {};
        auto text=decode(raw,enc);
        auto ms=be(b.substr(0,4));
        b.remove_prefix(4);
        if (text.empty()) continue;
        if (text.size()>maxLine) return {};
        sheet.lines.push_back({ms,std::move(text)});
    }
    // SYLT can contain whole lines, or syllables with explicit line breaks.
    auto& lines=sheet.lines;
    if (std::any_of(lines.begin(),lines.end(),[](const Line& l){return l.text.find_first_of(L"\r\n")!=std::wstring::npos;})) {
        std::vector<Line> grouped;
        bool newLine=true;
        for (auto& part:lines) {
            std::wstring_view rest=part.text;
            while (!rest.empty()) {
                auto at=rest.find_first_of(L"\r\n");
                auto token=rest.substr(0,at);
                if (!token.empty()) {
                    if (newLine) grouped.push_back({part.ms});
                    auto& line=grouped.back();
                    if (line.text.size()+token.size()>maxLine || grouped.size()>maxLines) return {};
                    line.text+=token;
                    if (!line.words.empty() && part.ms<line.words.back().ms) return {};
                    line.words.push_back({part.ms,line.text.size()});
                }
                newLine=at!=rest.npos;
                if (!newLine) break;
                rest.remove_prefix(at+1);
            }
        }
        lines=std::move(grouped);
    }
    normalize(sheet);
    return sheet;
}

Sheet id3Text(Bytes b,bool sync) {
    const size_t header=sync?6:4;
    if (b.size()<=header || unsigned(b[0])>3 || (sync && b[4]!=2)) return {};
    int enc=b[0];
    b.remove_prefix(header);
    Bytes descriptor;
    if (!consume(b,enc,descriptor)) return {};
    if (enc==1 && descriptor.starts_with("\xfe\xff")) enc=2;
    return sync?synchronizedText(b,enc):parse(decode(b,enc));
}

struct Reader {
    std::stop_token stop;
    Sheet result;
    Quality quality{Quality::empty};
    bool done() const {return quality==Quality::styledWords || stop.stop_requested();}
    void offer(Sheet s) {
        const auto rank=s.quality();
        if (rank>quality) {
            result=std::move(s);
            quality=rank;
        }
    }
    void syncedBlob(Bytes blob) {
        if (blob.empty() || blob.size()>maxBytes) return;
        offer(id3Text(blob,true));
        if (!done() && blob.size()>4 && blob[0]==2) {
            // Timestamp format and content type, then a UTF-16 descriptor.
            blob.remove_prefix(2);
            Bytes descriptor;
            if (consume(blob,1,descriptor) && blob.size()>=4 && le(blob.substr(0,4))==blob.size()-4)
                offer(synchronizedText(blob.substr(4),1));
        }
    }
    void shell(const std::filesystem::path& path) {
        winrt::com_ptr<IShellItem2> item;
        if (FAILED(SHCreateItemFromParsingName(path.c_str(),nullptr,IID_PPV_ARGS(item.put())))) return;
        PROPVARIANT pv{};
        if (SUCCEEDED(item->GetProperty(PKEY_Music_SynchronizedLyrics,&pv))) {
            if (pv.vt==VT_BLOB && pv.blob.pBlobData)
                syncedBlob({reinterpret_cast<char*>(pv.blob.pBlobData),pv.blob.cbSize});
            else if (pv.vt==(VT_VECTOR|VT_UI1) && pv.caub.pElems)
                syncedBlob({reinterpret_cast<char*>(pv.caub.pElems),pv.caub.cElems});
            PropVariantClear(&pv);
        }
        if (!result.lines.empty() || done()) return;
        PWSTR text=nullptr;
        if (SUCCEEDED(item->GetString(PKEY_Music_Lyrics,&text)) && text) {
            offer(parse(text));
            CoTaskMemFree(text);
        }
    }
};
}

Sheet embedded(const std::filesystem::path& audio,std::stop_token stop) {
    Reader r{stop};
    using enum media_tags::Field;
    const auto status=media_tags::scan(audio,stop,media_tags::Target::lyrics,[&](media_tags::Field field,Bytes data) {
        switch (field) {
        case id3Lyrics: case id3Sync: r.offer(id3Text(data,field==id3Sync));break;
        case utf8: case utf16: case utf16be:
            r.offer(parse(decode(data,field==utf8?3:field==utf16be?2:1)));
            break;
        case asfSync: r.syncedBlob(data);break;
        default: break;
        }
        return r.done();
    });
    if (!r.result.timed && status.allowShell && !r.done() && !archives::inside(audio)) r.shell(audio);
    return std::move(r.result);
}
}
