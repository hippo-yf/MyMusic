#include "updates.h"
#include "mymusic_version.h"
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.Threading.h>
#include <array>
#include <utility>

namespace updates {
namespace {
using Version=std::array<unsigned,3>;
// Accept stable MAJOR.MINOR.PATCH tags (with an optional v). Only valid tags
// are displayed, and all browser destinations are independent of the tag.
constexpr std::optional<Version> version(std::wstring_view s) {
    if (s.starts_with(L'v') || s.starts_with(L'V')) s.remove_prefix(1);
    Version result{};
    for (size_t i=0;i<result.size();++i) {
        if (i) {
            if (!s.starts_with(L'.')) return {};
            s.remove_prefix(1);
        }
        size_t n=0;
        while (n<s.size() && s[n]>=L'0' && s[n]<=L'9') {
            result[i]=result[i]*10+(s[n]-L'0');
            if (result[i]>65535 || (n && s[0]==L'0')) return {};
            ++n;
        }
        if (!n) return {};
        s.remove_prefix(n);
    }
    if (!s.empty()) return {};
    return result;
}
constexpr auto installed=version(L"" MYMUSIC_VERSION);
static_assert(installed.has_value());

using Handle=std::unique_ptr<void,decltype(&WinHttpCloseHandle)>;
std::optional<Release> download(Host host) {
    Handle session(WinHttpOpen(L"MyMusic/" MYMUSIC_VERSION,WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0),WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(),3500,4000,4000,6000)) return {};
    const bool github=host==Host::github;
    Handle site(WinHttpConnect(session.get(),github?L"api.github.com":L"gitee.com",
        INTERNET_DEFAULT_HTTPS_PORT,0),WinHttpCloseHandle);
    if (!site) return {};
    const auto path=github?L"/repos/hippo-yf/MyMusic/releases/latest":
                           L"/api/v5/repos/hippo-yf/MyMusic/releases/latest";
    Handle request(WinHttpOpenRequest(site.get(),L"GET",path,nullptr,WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH),WinHttpCloseHandle);
    if (!request) return {};
    DWORD disabled=WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(request.get(),WINHTTP_OPTION_DISABLE_FEATURE,&disabled,sizeof(disabled)) ||
        !WinHttpSendRequest(request.get(),L"Accept: application/json\r\n",DWORD(-1),nullptr,0,0,0) ||
        !WinHttpReceiveResponse(request.get(),nullptr)) return {};
    DWORD code{},length=sizeof(code);
    if (!WinHttpQueryHeaders(request.get(),WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,&code,&length,WINHTTP_NO_HEADER_INDEX) || code!=200) return {};
    std::string body;
    char buffer[8192];
    const auto started=GetTickCount64();
    while (GetTickCount64()-started<10000) {
        DWORD n{};
        if (!WinHttpReadData(request.get(),buffer,sizeof(buffer),&n)) return {};
        if (!n) return parse(host,winrt::to_hstring(body));
        if (body.size()+n>256*1024) return {};
        body.append(buffer,n);
    }
    return {};
}
}

const wchar_t* homepage(Host host) {
    return host==Host::github?L"https://github.com/hippo-yf/MyMusic":L"https://gitee.com/hippo-yf/MyMusic";
}
const wchar_t* downloadPage(const Check* check) {
    // User-initiated navigation always goes to a fixed web page, never an
    // attachment or a URL from the release's JSON.
    if (check && check->status!=Status::checking && check->result && check->result->host==Host::gitee)
        return L"https://gitee.com/hippo-yf/MyMusic/releases";
    return L"https://github.com/hippo-yf/MyMusic/releases/latest";
}

std::optional<Release> parse(Host host,std::wstring_view json) try {
    using winrt::Windows::Data::Json::JsonObject;
    JsonObject root;
    if (!JsonObject::TryParse(winrt::hstring(json),root) ||
        root.GetNamedBoolean(L"draft",false) || root.GetNamedBoolean(L"prerelease",false)) return {};
    auto tag=root.GetNamedString(L"tag_name");
    const auto number=version(tag);
    if (!number) return {};
    return Release{host,std::wstring(tag),*number>*installed};
} catch (const winrt::hresult_error&) { return {}; }

std::optional<Release> fetch(Host host) try {
    return download(host);
} catch (...) { return {}; }

std::shared_ptr<Check> start(HWND window) {
    auto job=std::make_shared<Check>();
    try {
        using winrt::Windows::System::Threading::ThreadPool;
        ThreadPool::RunAsync([window,weak=std::weak_ptr<Check>(job)](const auto&) {
            auto release=fetch(Host::github);
            if (!release && !weak.expired()) release=fetch(Host::gitee);
            if (auto state=weak.lock()) {
                state->result=std::move(release);
                state->status=!state->result?Status::failed:
                    state->result->newer?Status::newer:Status::current;
                PostMessageW(window,finished,0,0);
            }
        });
    } catch (const winrt::hresult_error&) { job->status=Status::failed; }
    return job;
}
}
