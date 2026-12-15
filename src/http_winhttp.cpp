// WinHTTP implementation of HttpClient (Windows). Needs only winhttp.lib,
// which ships with Windows, so no third-party HTTP library is required.
//
// Proxy: when HTTPS_PROXY / https_proxy is set, that proxy is used, except for
// hosts in NO_PROXY (and localhost).
// Otherwise the system (WinINet / "Internet Options") proxy settings apply.
#include "http.h"
#include "utf8.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <cstdlib>
#include <format>

namespace gitz {
namespace {

// Closes a WinHTTP handle when it goes out of scope.
struct Handle {
    HINTERNET h = nullptr;
    Handle() = default;
    explicit Handle(HINTERNET handle) : h(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
    explicit operator bool() const { return h != nullptr; }
};

std::string describeError(const char* step, DWORD code) {
    const char* hint = "";
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT: hint = " (timed out)"; break;
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: hint = " (host name not resolved)"; break;
        case ERROR_WINHTTP_CANNOT_CONNECT: hint = " (cannot connect)"; break;
        case ERROR_WINHTTP_CONNECTION_ERROR: hint = " (connection reset)"; break;
        case ERROR_WINHTTP_SECURE_FAILURE: hint = " (TLS / certificate problem)"; break;
        default: break;
    }
    return std::format("network error: {} failed, WinHTTP error {}{}", step, code, hint);
}

// "http://user@host:8080/" -> "host:8080"
std::wstring proxyFromEnv() {
    for (const char* var : {"HTTPS_PROXY", "https_proxy"}) {
        const char* value = std::getenv(var);
        if (!value || !*value) continue;
        std::string p = value;
        if (auto scheme = p.find("://"); scheme != std::string::npos) p = p.substr(scheme + 3);
        if (auto at = p.rfind('@'); at != std::string::npos) p = p.substr(at + 1);
        if (auto slash = p.find('/'); slash != std::string::npos) p = p.substr(0, slash);
        if (!p.empty()) return utf8ToWide(p);
    }
    return {};
}

// NO_PROXY="localhost,.corp.example,10.0.0.0/8" -> "localhost;*.corp.example;<local>;..."
// (WinHTTP bypass lists take wildcards but not CIDR ranges, so those are skipped.)
std::wstring bypassFromEnv() {
    std::string list = "<local>;localhost;127.0.0.1;[::1]";
    for (const char* var : {"NO_PROXY", "no_proxy"}) {
        const char* value = std::getenv(var);
        if (!value || !*value) continue;
        std::string all = value;
        std::size_t pos = 0;
        while (pos <= all.size()) {
            auto end = all.find(',', pos);
            if (end == std::string::npos) end = all.size();
            std::string item = all.substr(pos, end - pos);
            pos = end + 1;
            item.erase(0, item.find_first_not_of(' '));
            item.erase(item.find_last_not_of(' ') + 1);
            if (item.empty() || item.find('/') != std::string::npos) continue;
            if (item.starts_with('.')) item = "*" + item;
            list += ";" + item;
        }
        break;
    }
    return utf8ToWide(list);
}

HINTERNET openSession() {
    const wchar_t* agent = L"gitz";
    if (const std::wstring proxy = proxyFromEnv(); !proxy.empty()) {
        const std::wstring bypass = bypassFromEnv();
        return WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_NAMED_PROXY, proxy.c_str(),
                           bypass.c_str(), 0);
    }
#ifdef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
    if (HINTERNET s = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)) {
        return s;
    }
#endif
    return WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                       WINHTTP_NO_PROXY_BYPASS, 0);
}

class WinHttpClient final : public HttpClient {
public:
    std::expected<HttpResponse, std::string>
    send(const std::string& method, const std::string& url, const std::vector<HttpHeader>& headers,
         const std::string& requestBody) override {
        const std::wstring wurl = utf8ToWide(url);

        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = static_cast<DWORD>(-1);
        parts.dwUrlPathLength = static_cast<DWORD>(-1);
        parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &parts)) {
            return std::unexpected("invalid URL: " + url);
        }
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.lpszExtraInfo) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;

        Handle session(openSession());
        if (!session) return std::unexpected(describeError("WinHttpOpen", GetLastError()));
        WinHttpSetTimeouts(session.h, 15000, 15000, 60000, 60000);

        Handle connection(WinHttpConnect(session.h, host.c_str(), parts.nPort, 0));
        if (!connection) return std::unexpected(describeError("WinHttpConnect", GetLastError()));

        Handle request(WinHttpOpenRequest(connection.h, utf8ToWide(method).c_str(), path.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                          secure ? WINHTTP_FLAG_SECURE : 0));
        if (!request) return std::unexpected(describeError("WinHttpOpenRequest", GetLastError()));

        std::wstring headerBlock;
        for (const auto& h : headers) headerBlock += utf8ToWide(h.name + ": " + h.value + "\r\n");

        LPVOID data = requestBody.empty() ? WINHTTP_NO_REQUEST_DATA
                                          : const_cast<char*>(requestBody.data());
        const auto dataSize = static_cast<DWORD>(requestBody.size());
        if (!WinHttpSendRequest(request.h, headerBlock.c_str(),
                                static_cast<DWORD>(headerBlock.size()), data, dataSize, dataSize,
                                0)) {
            return std::unexpected(describeError("WinHttpSendRequest", GetLastError()));
        }
        if (!WinHttpReceiveResponse(request.h, nullptr)) {
            return std::unexpected(describeError("WinHttpReceiveResponse", GetLastError()));
        }

        HttpResponse resp;
        DWORD status = 0;
        DWORD size = sizeof(status);
        WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
        resp.status = static_cast<long>(status);

        size = 0;
        WinHttpQueryHeaders(request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                            WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, WINHTTP_NO_HEADER_INDEX);
        if (size > 0) {
            std::wstring raw(size / sizeof(wchar_t), L'\0');
            if (WinHttpQueryHeaders(request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                    WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &size,
                                    WINHTTP_NO_HEADER_INDEX)) {
                raw.resize(size / sizeof(wchar_t));
                resp.headers = parseRawHeaders(wideToUtf8(raw));
            }
        }

        for (;;) {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request.h, &available)) {
                return std::unexpected(describeError("WinHttpQueryDataAvailable", GetLastError()));
            }
            if (available == 0) break;
            const std::size_t offset = resp.body.size();
            resp.body.resize(offset + available);
            DWORD read = 0;
            if (!WinHttpReadData(request.h, resp.body.data() + offset, available, &read)) {
                return std::unexpected(describeError("WinHttpReadData", GetLastError()));
            }
            resp.body.resize(offset + read);
            if (read == 0) break;
        }
        return resp;
    }
};

}  // namespace

std::unique_ptr<HttpClient> makeDefaultHttpClient() {
    return std::make_unique<WinHttpClient>();
}

}  // namespace gitz
