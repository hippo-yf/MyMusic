#include "navidrome.h"
#include "archive_source.h"
#include "cover_cache.h"
#include "lyrics.h"
#include "mymusic_version.h"
#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <algorithm>
#include <fstream>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace navidrome {
namespace {
using namespace winrt::Windows::Data::Json;
using Handle=std::unique_ptr<void,decltype(&WinHttpCloseHandle)>;
using Blob=std::unique_ptr<void,decltype(&LocalFree)>;
constexpr size_t maxProfile=64*1024;
constexpr size_t maxResponse=16*1024*1024;
struct Failure {const wchar_t* message;};

bool parseAddress(const std::wstring& url,URL_COMPONENTS& parts) {
    if (url.empty() || url.size()>2048 || url.find_first_of(L"?#\\\r\n\t ")!=url.npos ||
        url.find(L'\0')!=url.npos) return false;
    parts.dwStructSize=sizeof(parts);
    parts.dwSchemeLength=parts.dwHostNameLength=parts.dwUserNameLength=parts.dwPasswordLength=
        parts.dwUrlPathLength=parts.dwExtraInfoLength=DWORD(-1);
    return WinHttpCrackUrl(url.c_str(),0,0,&parts) && parts.dwHostNameLength &&
        (parts.nScheme==INTERNET_SCHEME_HTTPS || parts.nScheme==INTERNET_SCHEME_HTTP) &&
        !parts.dwUserNameLength && !parts.dwPasswordLength && !parts.dwExtraInfoLength;
}

std::string hex(const unsigned char* data,size_t length) {
    constexpr char digits[]="0123456789abcdef";
    std::string result;
    for (size_t i=0;i<length;++i) {
        result+=digits[data[i]>>4];
        result+=digits[data[i]&15];
    }
    return result;
}

std::string encode(const std::wstring& text) {
    std::string result;
    for (unsigned char c:winrt::to_string(text)) {
        if ((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') ||
            c=='-' || c=='_' || c=='.' || c=='~') result+=static_cast<char>(c);
        else {result+='%';result+=hex(&c,1);}
    }
    return result;
}

std::string auth(const Connection& connection) {
    if (connection.secret.empty()) throw Failure{L"请输入密码或 API Key"};
    if (connection.user.empty()) return "&apiKey="+encode(connection.secret);
    // Subsonic 1.13+ password authentication uses a fresh salt per request.
    unsigned char random[16],digest[16];
    if (BCryptGenRandom(nullptr,random,sizeof random,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)
        throw Failure{L"无法初始化身份验证"};
    const auto salt=hex(random,sizeof random);
    auto bytes=winrt::to_string(connection.secret)+salt;
    const auto status=BCryptHash(BCRYPT_MD5_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(bytes.data()),
                                 static_cast<ULONG>(bytes.size()),digest,sizeof digest);
    SecureZeroMemory(bytes.data(),bytes.size());
    if (status<0) throw Failure{L"系统不支持此登录方式，请使用 API Key"};
    return "&u="+encode(connection.user)+"&s="+salt+"&t="+hex(digest,sizeof digest);
}

void check(bool ok) {
    if (!ok) {
        const auto error=GetLastError();
        if (error==ERROR_WINHTTP_SECURE_FAILURE) throw Failure{L"服务器证书校验失败"};
        if (error==ERROR_WINHTTP_TIMEOUT) throw Failure{L"连接超时，请重试"};
        throw Failure{L"无法访问服务器，请检查地址和网络"};
    }
}

struct Client {
    Connection profile;
    std::stop_token stop;
    Handle session{nullptr,WinHttpCloseHandle},site{nullptr,WinHttpCloseHandle};
    std::wstring base;
    DWORD security{};
    Client(const Connection& connection,std::stop_token token):profile(connection),stop(token) {
        URL_COMPONENTS parts{};
        if (!parseAddress(profile.url,parts)) throw Failure{L"请输入 http:// 或 https:// 开头的服务器地址"};
        if (parts.nScheme==INTERNET_SCHEME_HTTPS) security=WINHTTP_FLAG_SECURE;
        if (parts.dwUrlPathLength) base.assign(parts.lpszUrlPath,parts.dwUrlPathLength);
        while (!base.empty() && base.back()==L'/') base.pop_back();
        base+=L"/rest/";
        const std::wstring host(parts.lpszHostName,parts.dwHostNameLength);
        const bool local=host==L"127.0.0.1" || host==L"localhost" || host==L"::1";
        session.reset(WinHttpOpen(L"MyMusic/" MYMUSIC_VERSION,local?WINHTTP_ACCESS_TYPE_NO_PROXY:
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0));
        check(session && WinHttpSetTimeouts(session.get(),3000,4000,4000,10000));
        site.reset(WinHttpConnect(session.get(),host.c_str(),parts.nPort,0));
        check(site!=nullptr);
    }
    void cancelled() const {
        if (stop.stop_requested()) throw Failure{L"已取消"};
    }
    Handle post(const wchar_t* method,const std::string& params,const std::wstring& headers,DWORD& status) const {
        cancelled();
        const auto path=base+method+L".view";
        Handle req(WinHttpOpenRequest(site.get(),L"POST",path.c_str(),nullptr,WINHTTP_NO_REFERER,
                   WINHTTP_DEFAULT_ACCEPT_TYPES,security|WINHTTP_FLAG_REFRESH),WinHttpCloseHandle);
        DWORD disabled=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_AUTHENTICATION;
        check(req && WinHttpSetOption(req.get(),WINHTTP_OPTION_DISABLE_FEATURE,&disabled,sizeof disabled));
        // Keep credentials out of URLs, proxy access logs, and cross-origin redirects.
        auto form="v=1.16.1&c=MyMusic&f=json"+params+auth(profile);
        auto length=static_cast<DWORD>(form.size());
        const auto fields=L"Content-Type: application/x-www-form-urlencoded\r\n"+headers;
        auto sent=WinHttpSendRequest(req.get(),fields.c_str(),
                                     DWORD(-1),form.data(),length,length,0);
        const bool received=sent && WinHttpReceiveResponse(req.get(),nullptr);
        SecureZeroMemory(form.data(),form.size());
        check(received);
        DWORD len=sizeof(status);
        check(WinHttpQueryHeaders(req.get(),WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
              WINHTTP_HEADER_NAME_BY_INDEX,&status,&len,WINHTTP_NO_HEADER_INDEX)!=FALSE);
        if (status==401 || status==403) throw Failure{L"服务器拒绝访问，请检查登录信息"};
        if (status==429) throw Failure{L"请求频繁，请稍后重试"};
        return req;
    }
    template<class Buffer>
    Buffer read(const Handle& req,size_t limit) const {
        Buffer bytes;
        const auto start=GetTickCount64();
        for (;;) {
            cancelled();
            if (GetTickCount64()-start>20000) throw Failure{L"读取超时，请重试"};
            typename Buffer::value_type block[32768];
            DWORD n{};
            check(WinHttpReadData(req.get(),block,sizeof block,&n)!=FALSE);
            if (!n) break;
            if (bytes.size()+n>limit) throw Failure{L"服务器返回的数据过大"};
            bytes.insert(bytes.end(),block,block+n);
        }
        cancelled();
        return bytes;
    }
    JsonObject call(const wchar_t* method,const std::string& params={},int* total=nullptr,size_t limit=maxResponse) const {
        DWORD status{},len{};
        auto req=post(method,params,L"Accept: application/json\r\n",status);
        if (status!=200) throw Failure{L"服务器未返回目录，请检查地址及反向代理路径"};
        if (total) {
            DWORD number{};
            len=sizeof number;
            if (WinHttpQueryHeaders(req.get(),WINHTTP_QUERY_CUSTOM|WINHTTP_QUERY_FLAG_NUMBER,
                L"X-Total-Count",&number,&len,nullptr) && number<=INT_MAX) *total=int(number);
        }
        auto bytes=read<std::string>(req,limit);
        auto reply=JsonObject::Parse(winrt::to_hstring(bytes)).GetNamedObject(L"subsonic-response");
        if (reply.GetNamedString(L"status")!=L"ok") {
            const auto code=reply.GetNamedObject(L"error").GetNamedNumber(L"code");
            if (code==40 || code==44) throw Failure{L"登录失败，请检查用户名、密码或 API Key"};
            if (code==50 || code==70) throw Failure{L"没有访问权限，或此目录已不存在"};
            throw Failure{L"Navidrome 无法读取此目录"};
        }
        return reply;
    }
};

std::wstring field(const JsonObject& item,const wchar_t* key) {
    return std::wstring(item.GetNamedString(key,L""));
}
int number(const JsonObject& item,const wchar_t* key) {
    double value=item.GetNamedNumber(key,0);
    return value>0 && value<=INT_MAX?int(value):0;
}
std::wstring timeLabel(int seconds) {
    if (!seconds) return {};
    return std::to_wstring(seconds/60)+(seconds%60<10?L":0":L":")+std::to_wstring(seconds%60);
}
void append(Page& page,const JsonObject& parent,const wchar_t* key,Kind kind,const Client& client) {
    // Empty collections are omitted in Subsonic JSON.
    if (!parent.HasKey(key)) return;
    for (auto value:parent.GetNamedArray(key)) {
        client.cancelled();
        auto item=value.GetObject();
        Entry e{kind};
        if (kind==Kind::albums && item.GetNamedValue(L"id").ValueType()==JsonValueType::Number)
            e.id=std::to_wstring(number(item,L"id"));
        else e.id=field(item,L"id");
        if (e.id.empty()) throw Failure{L"服务器返回的目录缺少 ID"};
        e.title=field(item,kind==Kind::song?L"title":L"name");
        e.artist=field(item,L"artist");
        if (kind==Kind::song) {
            e.album=field(item,L"album");
            e.duration=number(item,L"duration");
            e.info=timeLabel(e.duration);
            e.suffix=field(item,L"suffix");
            for (auto& c:e.suffix) if (c>=L'A' && c<=L'Z') c+=L'a'-L'A';
            auto size=item.GetNamedNumber(L"size",0);
            if (size>0 && size<9e15) e.size=uint64_t(size);
            e.bitrate=number(item,L"bitRate");
            e.sampleRate=number(item,L"samplingRate");
            e.bits=number(item,L"bitDepth");
            e.channels=number(item,L"channelCount");
        } else if (kind==Kind::artist)
            e.info=std::to_wstring(number(item,L"albumCount"))+L" 张专辑";
        else if (kind==Kind::album)
            e.info=std::to_wstring(number(item,L"songCount"))+L" 首";
        if (e.title.empty()) e.title=L"未命名";
        page.rows.push_back(std::move(e));
    }
}

struct Catalog {
    const Client& api;
    std::wstring artistLibrary;
    std::unordered_set<std::wstring> albumIds;
    bool filterArtists{};

    void readPage(const Location& loc,Page& result);

    void eachPage(Location location,const auto& visit) {
        std::unordered_set<std::wstring> starts;
        for (;;) {
            Page page;
            readPage(location,page);
            if (!page.rows.empty() && !starts.insert(page.rows.front().id).second)
                throw Failure{L"服务器返回了重复的专辑页，请刷新后重试"};
            visit(page.rows);
            if (!page.more) break;
            if (location.offset>INT_MAX-pageSize) throw Failure{L"专辑数量超出范围"};
            location.offset+=pageSize;
        }
    }

    void scopeArtist(const std::wstring& library,Page& page) {
        if (library.empty()) return;
        // Navidrome can return releases from every library in getArtist even
        // when musicFolderId was supplied. Intersect with the scoped album
        // listing once per batch, and skip the scan on single-library servers.
        if (artistLibrary!=library) {
            Page folders;
            readPage({},folders);
            if (std::none_of(folders.rows.begin(),folders.rows.end(),[&](const Entry& e){return e.id==library;}))
                throw Failure{L"音乐库已不可用，请刷新目录"};
            artistLibrary=library;
            filterArtists=folders.rows.size()>1;
            albumIds.clear();
            if (filterArtists) eachPage({Kind::albums,library},[&](const auto& rows) {
                for (const auto& row:rows) albumIds.insert(row.id);
            });
        }
        if (filterArtists) std::erase_if(page.rows,[&](const Entry& row){return !albumIds.contains(row.id);});
    }
};

void Catalog::readPage(const Location& loc,Page& result) {
    const auto filter=loc.library.empty()?std::string{}:"&musicFolderId="+encode(loc.library);
    const auto offset=std::to_string(loc.offset);
    if (loc.kind==Kind::libraries) {
        auto folders=api.call(L"getMusicFolders").GetNamedObject(L"musicFolders");
        append(result,folders,L"musicFolder",Kind::albums,api);
    } else if (loc.kind==Kind::albums) {
        auto albums=api.call(L"getAlbumList2",filter+"&type=alphabeticalByName&size="+
            std::to_string(pageSize+1)+"&offset="+offset,&result.total).GetNamedObject(L"albumList2");
        append(result,albums,L"album",Kind::album,api);
    } else if (loc.kind==Kind::artists) {
        auto artists=api.call(L"getArtists",filter).GetNamedObject(L"artists");
        if (artists.HasKey(L"index"))
            for (auto index:artists.GetNamedArray(L"index"))
                append(result,index.GetObject(),L"artist",Kind::artist,api);
    } else if (loc.kind==Kind::artist) {
        auto artist=api.call(L"getArtist",filter+"&id="+encode(loc.id)).GetNamedObject(L"artist");
        append(result,artist,L"album",Kind::album,api);
        scopeArtist(loc.library,result);
    } else if (loc.kind==Kind::album) {
        auto album=api.call(L"getAlbum",filter+"&id="+encode(loc.id)).GetNamedObject(L"album");
        append(result,album,L"song",Kind::song,api);
    } else if (loc.kind==Kind::songs) {
        const auto search=filter+"&query="+encode(loc.query)+"&artistCount=0&albumCount=0";
        auto songs=api.call(L"search3",search+"&songCount="+std::to_string(pageSize+1)+
            "&songOffset="+offset).GetNamedObject(L"searchResult3");
        append(result,songs,L"song",Kind::song,api);
        result.total=loc.total;
        // search3 has no total. A scan count may span several libraries or be stale.
        // Only use a hint after checking the boundary in the selected library.
        if (result.total<0 && loc.query.empty() && result.rows.size()>pageSize) {
            try {
                auto status=api.call(L"getScanStatus").GetNamedObject(L"scanStatus");
                auto count=number(status,L"count");
                if (count>pageSize && !status.GetNamedBoolean(L"scanning",true)) {
                    auto last=api.call(L"search3",search+"&songCount=2&songOffset="+
                        std::to_string(count-1)).GetNamedObject(L"searchResult3");
                    if (last.HasKey(L"song") && last.GetNamedArray(L"song").Size()==1) result.total=count;
                }
            } catch (const Failure&) {api.cancelled();}
              catch (const winrt::hresult_error&) {} // Optional scan statistics.
        }
    }
    result.more=loc.paged() && result.rows.size()>pageSize;
    if (result.more) result.rows.resize(pageSize);
    else if (!result.rows.empty() || !loc.offset) result.total=loc.offset+int(result.rows.size());
    if (result.more && result.total<=loc.offset+pageSize) result.total=-1;
}
}

bool validAddress(const std::wstring& url) {
    URL_COMPONENTS parts{};
    return parseAddress(url,parts);
}

namespace {
constexpr std::wstring_view prefix=L"navidrome:";
constexpr size_t hashEnd=prefix.size()+64;
constexpr std::wstring_view hexChars=L"0123456789abcdef";

bool validSuffix(std::wstring_view suffix) {
    return !suffix.empty() && suffix.size()<=12 &&
        suffix.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789")==suffix.npos;
}

// Keep the first response open so discovering the stream length doesn't
// require a second request. Subsequent misses fetch exactly one cache page.
class Audio final : public archives::Source {
    Client client;
    std::string params;
    Handle pending{nullptr,WinHttpCloseHandle};
    Handle request(uint64_t start,DWORD count) {
        DWORD status{};
        auto end=start+count-1;
        auto req=client.post(L"stream",params,L"Accept-Encoding: identity\r\nRange: bytes="+
            std::to_wstring(start)+L"-"+std::to_wstring(end)+L"\r\n",status);
        wchar_t field[160]{};
        auto header=[&](DWORD name) {
            DWORD bytes=sizeof field;
            return WinHttpQueryHeaders(req.get(),name,WINHTTP_HEADER_NAME_BY_INDEX,field,&bytes,WINHTTP_NO_HEADER_INDEX);
        };
        if (header(WINHTTP_QUERY_CONTENT_TYPE) &&
            (!_wcsnicmp(field,L"text/",5) || wcsstr(field,L"json") || wcsstr(field,L"xml")))
            winrt::throw_hresult(E_ACCESSDENIED);
        uint64_t first{},last{},length{};
        if (status==206 && header(WINHTTP_QUERY_CONTENT_RANGE) &&
            swscanf_s(field,L"bytes %llu-%llu/%llu",&first,&last,&length)==3 &&
            first==start && length>start && length<=INT64_MAX && last==std::min(end,length-1) &&
            (!size || size==length)) {
            size=length;
        } else if (!start && status==200 && header(WINHTTP_QUERY_CONTENT_LENGTH) &&
                   swscanf_s(field,L"%llu",&length)==1 && length && length<=count && (!size || size==length)) {
            size=length;
        } else winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_BAD_NET_RESP));
        return req;
    }
public:
    uint64_t size{};
    Audio(const Connection& connection,const std::wstring& id,std::stop_token stop)
        :client(connection,stop),params("&format=raw&id="+encode(id)) {
        pending=request(0,archives::pageSize);
    }
    void read(uint64_t offset,void* data,DWORD count) override {
        auto req=(!offset && pending)?std::move(pending):request(offset,count);
        auto* bytes=static_cast<BYTE*>(data);
        while (count) {
            client.cancelled();
            DWORD n{};
            check(WinHttpReadData(req.get(),bytes,count,&n) && n);
            count-=n;
            bytes+=n;
        }
    }
};
}

static std::wstring fingerprint(std::wstring name) {
    if (name.size()>MAXDWORD/sizeof(wchar_t)) return {};
    BYTE digest[32];
    const auto status=BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(name.data()),
                                 ULONG(name.size()*sizeof(wchar_t)),digest,sizeof digest);
    SecureZeroMemory(name.data(),name.size()*sizeof(wchar_t));
    if (status<0) return {};
    auto hash=hex(digest,sizeof digest);
    return std::wstring(hash.begin(),hash.end());
}

std::wstring origin(const Connection& connection) {
    URL_COMPONENTS parts{};
    if (!parseAddress(connection.url,parts)) return {};
    auto host=std::wstring(parts.lpszHostName,parts.dwHostNameLength);
    CharLowerBuffW(host.data(),DWORD(host.size()));
    std::wstring base;
    if (parts.dwUrlPathLength) base.assign(parts.lpszUrlPath,parts.dwUrlPathLength);
    while (!base.empty() && base.back()==L'/') base.pop_back();
    auto name=std::to_wstring(parts.nScheme)+L"/"+host+L"/"+std::to_wstring(parts.nPort)+base+
        (connection.user.empty()?L"\nkey\n"+connection.secret:L"\nuser\n"+connection.user);
    auto hash=fingerprint(std::move(name));
    return hash.empty()?std::wstring{}:std::wstring(prefix)+hash;
}

std::wstring collectionKey(const std::wstring& server,Kind kind,const std::wstring& library,const std::wstring& id) {
    // Names and membership can change, and an artist may have a self-titled
    // album. Only the account, collection type, scope and ID define identity.
    if (server.size()!=hashEnd || id.empty()) return {};
    if (kind==Kind::albums) return fingerprint(server+L"/library/"+id);
    if (kind==Kind::artist) return fingerprint(server+L"/artist/"+std::to_wstring(library.size())+L"/"+library+id);
    if (kind==Kind::album) return fingerprint(server+L"/album/"+id);
    return {};
}

std::filesystem::path reference(const std::wstring& server,const Entry& entry) {
    if (server.size()!=hashEnd || entry.id.empty() || entry.id.size()>256 || !validSuffix(entry.suffix)) return {};
    auto bytes=winrt::to_string(entry.id);
    if (bytes.size()>256) return {};
    auto id=hex(reinterpret_cast<const BYTE*>(bytes.data()),bytes.size());
    return server+L"\\"+std::wstring(id.begin(),id.end())+L"."+entry.suffix;
}

bool validReference(const std::filesystem::path& path) {
    std::wstring_view name=path.native();
    if (!remote(path) || name.size()<=hashEnd+4 || name[hashEnd]!=L'\\' ||
        name.find_first_not_of(hexChars,prefix.size())!=hashEnd) return false;
    name.remove_prefix(hashEnd+1);
    const auto n=name.find_first_not_of(hexChars);
    return n && n<=512 && !(n%2) && name[n]==L'.' && validSuffix(name.substr(n+1));
}

static std::wstring songId(const Connection& connection,const std::filesystem::path& path) {
    if (!validReference(path)) winrt::throw_hresult(E_INVALIDARG);
    if (path.native().substr(0,hashEnd)!=origin(connection))
        winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_NOT_CONNECTED));
    std::string id;
    for (size_t i=hashEnd+1;path.native()[i]!=L'.';i+=2)
        id+=char(hexChars.find(path.native()[i])*16+hexChars.find(path.native()[i+1]));
    return std::wstring(winrt::to_hstring(id));
}

media_file::Remote openStream(const Connection& connection,const std::filesystem::path& path,std::stop_token stop) {
    auto id=songId(connection,path);
    try {
        auto audio=std::make_unique<Audio>(connection,id,stop);
        const auto length=audio->size;
        return {archives::pagedSource(std::move(audio),length,stop),length};
    } catch (const Failure&) {
        winrt::throw_hresult(HRESULT_FROM_WIN32(stop.stop_requested()?ERROR_CANCELLED:ERROR_BAD_NET_RESP));
    }
}

// Optional metadata must never prevent playback, including on servers without
// the OpenSubsonic lyrics extension. Keep IDs scoped to the playback account.
lyrics::Sheet songLyrics(const Connection& connection,const std::filesystem::path& path,std::stop_token stop) try {
    const auto id=songId(connection,path);
    Client client(connection,stop);
    auto reply=client.call(L"getLyricsBySongId","&id="+encode(id),nullptr,lyrics::detail::maxBytes);
    auto choices=reply.GetNamedObject(L"lyricsList").GetNamedArray(L"structuredLyrics");
    lyrics::Sheet plain;
    for (auto value:choices) {
        auto item=value.GetObject();
        const bool timed=item.GetNamedBoolean(L"synced",false);
        if (!timed && !plain.lines.empty()) continue;
        auto lines=item.GetNamedArray(L"line");
        if (lines.Size()>lyrics::detail::maxLines) continue;
        lyrics::Sheet sheet;
        for (auto row:lines) {
            client.cancelled();
            auto line=row.GetObject();
            auto text=field(line,L"value");
            if (text.size()>lyrics::detail::maxLine || (!timed && text.empty())) continue;
            const double ms=timed?line.GetNamedNumber(L"start",-1):0;
            if (ms>=0 && ms<=INT_MAX) sheet.lines.push_back({int64_t(ms),std::move(text)});
        }
        if (!timed) plain=std::move(sheet);
        else {
            lyrics::detail::normalize(sheet);
            if (!sheet.lines.empty()) return sheet;
        }
    }
    return plain;
} catch (...) {return {};}

ImageBytes coverArt(const Connection& connection,const std::filesystem::path& path,std::stop_token stop) try {
    const auto id=songId(connection,path);
    Client client(connection,stop);
    // Art IDs are opaque and can refer to a track or a shared album cover.
    const auto song=client.call(L"getSong","&id="+encode(id)).GetNamedObject(L"song");
    const auto art=field(song,L"coverArt");
    if (art.empty() || art.size()>1024) return {};
    DWORD status{};
    auto req=client.post(L"getCoverArt","&id="+encode(art)+"&size="+std::to_string(covers::maxEdge),
                         L"Accept: image/*\r\n",status);
    wchar_t type[128]{};
    DWORD length=sizeof type;
    if (status!=200 || !WinHttpQueryHeaders(req.get(),WINHTTP_QUERY_CONTENT_TYPE,WINHTTP_HEADER_NAME_BY_INDEX,
        type,&length,WINHTTP_NO_HEADER_INDEX) || _wcsnicmp(type,L"image/",6)) return {};
    auto bytes=client.read<ImageBytes>(req,4*1024*1024);
    return covers::thumbnail(bytes);
} catch (...) {return {};}

template<typename Result,typename Read>
static Result fetch(const Connection& connection,std::stop_token stop,Read read) {
    Result failed;
    try {
        Client client(connection,stop);
        Result result;
        read(client,result);
        return result;
    } catch (const Failure& error) {failed.error=error.message;}
      catch (const winrt::hresult_error&) {failed.error=L"无法识别服务器响应，请确认 Navidrome 地址";}
      catch (...) {failed.error=L"无法读取远程目录";}
    return failed;
}

Page browse(const Connection& connection,const Location& location,std::stop_token stop) {
    return fetch<Page>(connection,stop,[&](const Client& client,Page& page){Catalog{client}.readPage(location,page);});
}

// Build tracks as each album arrives. Even a whole library requires no
// second pass over the raw catalog on the window thread.
void Collection::append(const std::wstring& server,std::vector<Entry> entries) {
    if (tracks.empty()) tracks.reserve(entries.size());
    for (auto& e:entries) {
        auto path=reference(server,e);
        if (path.empty() || !isAudio(path)) {++skipped;continue;}
        auto& t=tracks.emplace_back();
        t.path=std::move(path);
        t.title=std::move(e.title);
        t.artist=std::move(e.artist);
        t.setAlbum(std::move(e.album),tracks.size()>1?&tracks[tracks.size()-2]:nullptr);
        t.duration=e.duration;
        t.info={e.size,ULONG(std::min(e.bitrate,4000000))*1000,ULONG(e.sampleRate),ULONG(e.channels),ULONG(e.bits)};
    }
}

CollectionBatch readCollections(const Connection& connection,const std::wstring& library,
                                const std::vector<Entry>& selected,std::stop_token stop,
                                const std::function<void(int,int)>& progress) {
    return fetch<CollectionBatch>(connection,stop,[&](const Client& client,CollectionBatch& batch) {
        const auto server=origin(connection);
        Catalog catalog{client};
        // Plan one collection per checked row. Remember each album's place in
        // every collection so shared releases need just one server request.
        struct Release {
            std::wstring library,id;
            size_t uses{};
            std::vector<Entry> songs;
            bool loaded{};
        };
        std::vector<Release> releases;
        std::unordered_map<std::wstring,size_t> index;
        std::vector<std::vector<size_t>> plan;
        for (const auto& row:selected) {
            client.cancelled();
            auto key=collectionKey(server,row.target,library,row.id);
            if (key.empty()) throw Failure{L"无法识别选择的分组"};
            batch.collections.push_back({row.title,std::move(key)});
            auto& order=plan.emplace_back();
            const auto& folder=row.target==Kind::albums?row.id:library;
            auto include=[&](const Entry& item) {
                auto [it,added]=index.try_emplace(item.id,releases.size());
                if (added) releases.push_back({folder,item.id});
                order.push_back(it->second);
                ++releases[it->second].uses;
            };
            if (row.target==Kind::album) {
                include(row);
                continue;
            }
            catalog.eachPage({row.target,folder,{},row.id},[&](const auto& rows) {
                for (const auto& entry:rows) include(entry);
                if (progress) progress(int(releases.size()),0);
            });
        }
        if (releases.empty()) throw Failure{L"所选分组中没有专辑"};
        int completed=0;
        if (progress) progress(0,int(releases.size()));
        for (size_t i=0;i<plan.size();++i) {
            auto& collection=batch.collections[i];
            for (auto n:plan[i]) {
                client.cancelled();
                auto& release=releases[n];
                if (!release.loaded) {
                    Location album{Kind::album};
                    album.library=std::move(release.library);
                    album.id=std::move(release.id);
                    Page page;
                    catalog.readPage(album,page);
                    release.songs=std::move(page.rows);
                    release.loaded=true;
                    ++completed;
                    if (progress) progress(completed,int(releases.size()));
                }
                if (--release.uses) collection.append(server,release.songs);
                else collection.append(server,std::move(release.songs));
            }
        }
    });
}

// A user-scoped DPAPI blob containing URL, username and secret (UTF-16LE).
// The portable playlist and the command line never carry credentials.
bool load(const std::filesystem::path& file,Connection& connection) {
    std::ifstream in(file,std::ios::binary|std::ios::ate);
    if (!in || in.tellg()<=0 || in.tellg()>std::streamoff(maxProfile)) return false;
    std::vector<BYTE> buffer(static_cast<size_t>(in.tellg()));
    if (!in.seekg(0).read(reinterpret_cast<char*>(buffer.data()),buffer.size())) return false;
    DATA_BLOB data{DWORD(buffer.size()),buffer.data()},plain{};
    if (!CryptUnprotectData(&data,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain)) return false;
    Blob memory(plain.pbData,LocalFree);
    if (!plain.cbData || plain.cbData%sizeof(wchar_t)) return false;
    std::wstring value(reinterpret_cast<wchar_t*>(plain.pbData),plain.cbData/sizeof(wchar_t));
    SecureZeroMemory(plain.pbData,plain.cbData);
    auto first=value.find(L'\n'),last=value.rfind(L'\n');
    if (first==last || last+1==value.size() || !validAddress(value.substr(0,first))) return false;
    connection={value.substr(0,first),value.substr(first+1,last-first-1),value.substr(last+1)};
    SecureZeroMemory(value.data(),value.size()*sizeof(wchar_t));
    return true;
}

bool save(const std::filesystem::path& file,const Connection& c) {
    if (file.empty() || !validAddress(c.url) || c.secret.empty() ||
        c.user.find(L'\n')!=c.user.npos || c.secret.find(L'\n')!=c.secret.npos) return false;
    auto value=c.url+L"\n"+c.user+L"\n"+c.secret;
    DATA_BLOB plain{DWORD(value.size()*sizeof(wchar_t)),reinterpret_cast<BYTE*>(value.data())},data{};
    const auto ok=CryptProtectData(&plain,L"MyMusic Navidrome",nullptr,nullptr,nullptr,
                                   CRYPTPROTECT_UI_FORBIDDEN,&data);
    SecureZeroMemory(plain.pbData,plain.cbData);
    if (!ok) return false;
    Blob memory(data.pbData,LocalFree);
    if (data.cbData>maxProfile) return false;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(),ec);
    if (ec) return false;
    auto temp=file;
    temp+=L".tmp";
    std::ofstream out(temp,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<char*>(data.pbData),data.cbData);
    out.close();
    if (out && MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING)) return true;
    std::filesystem::remove(temp,ec);
    return false;
}
}
