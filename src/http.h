// gitz - HTTP abstraction.
//
// The GitHub client only talks to this small interface, so tests can feed it
// canned responses and each platform can use its native HTTP stack:
//   - Windows: WinHTTP (http_winhttp.cpp), no extra dependency.
//   - Linux / macOS: libcurl (http_curl.cpp).
#pragma once

#include <expected>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gitz {

struct HttpHeader {
    std::string name;
    std::string value;
};

struct HttpResponse {
    long status = 0;
    // Header names are stored in lower case so lookups are case-insensitive.
    std::map<std::string, std::string> headers;
    std::string body;

    // Returns the header value, or an empty string when absent.
    [[nodiscard]] std::string header(const std::string& lowerName) const;
};

class HttpClient {
public:
    virtual ~HttpClient() = default;

    // Performs a request (method is "GET", "POST", ...; body may be empty).
    // Returns the response for any HTTP status (including 4xx/5xx); returns an
    // error string only when no response could be obtained (DNS, TLS,
    // connection, proxy problems).
    virtual std::expected<HttpResponse, std::string>
    send(const std::string& method, const std::string& url, const std::vector<HttpHeader>& headers,
         const std::string& body) = 0;

    std::expected<HttpResponse, std::string> get(const std::string& url,
                                                 const std::vector<HttpHeader>& headers) {
        return send("GET", url, headers, {});
    }
};

// Creates the platform's default client.
std::unique_ptr<HttpClient> makeDefaultHttpClient();

// Parses a raw "Name: value\r\n" header block (status line is skipped) into
// a lower-case map. When a header repeats, values are joined with ", ".
std::map<std::string, std::string> parseRawHeaders(const std::string& raw);

std::string toLower(std::string s);

}  // namespace gitz
