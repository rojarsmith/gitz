// libcurl implementation of HttpClient (Linux / macOS).
//
// Proxy: libcurl reads the usual https_proxy / HTTPS_PROXY / no_proxy
// environment variables by itself.
// CA bundle: when CURL_CA_BUNDLE or SSL_CERT_FILE is set, that file is used,
// which helps behind corporate TLS-inspecting proxies.
#include "http.h"

#include <curl/curl.h>

#include <cstdlib>
#include <mutex>

namespace gitz {
namespace {

std::size_t appendToString(char* data, std::size_t size, std::size_t count, void* user) {
    static_cast<std::string*>(user)->append(data, size * count);
    return size * count;
}

class CurlHttpClient final : public HttpClient {
public:
    CurlHttpClient() {
        static std::once_flag once;
        std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    }

    std::expected<HttpResponse, std::string>
    send(const std::string& method, const std::string& url, const std::vector<HttpHeader>& headers,
         const std::string& requestBody) override {
        CURL* curl = curl_easy_init();
        if (!curl) return std::unexpected("curl_easy_init failed");

        curl_slist* list = nullptr;
        for (const auto& h : headers) {
            const std::string line = h.name + ": " + h.value;
            list = curl_slist_append(list, line.c_str());
        }

        std::string body;
        std::string rawHeaders;
        char errbuf[CURL_ERROR_SIZE] = {};

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, appendToString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, appendToString);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &rawHeaders);
        curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");  // gzip if offered
        if (method == "POST") {
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, requestBody.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(requestBody.size()));
        } else if (method != "GET") {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
            if (!requestBody.empty()) {
                curl_easy_setopt(curl, CURLOPT_POSTFIELDS, requestBody.c_str());
                curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(requestBody.size()));
            }
        }
        for (const char* var : {"CURL_CA_BUNDLE", "SSL_CERT_FILE"}) {
            if (const char* ca = std::getenv(var); ca && *ca) {
                curl_easy_setopt(curl, CURLOPT_CAINFO, ca);
                break;
            }
        }

        const CURLcode rc = curl_easy_perform(curl);
        HttpResponse resp;
        if (rc == CURLE_OK) {
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
        }
        curl_slist_free_all(list);
        curl_easy_cleanup(curl);

        if (rc != CURLE_OK) {
            std::string msg = errbuf[0] ? errbuf : curl_easy_strerror(rc);
            return std::unexpected("network error: " + msg);
        }
        resp.headers = parseRawHeaders(rawHeaders);
        resp.body = std::move(body);
        return resp;
    }
};

}  // namespace

std::unique_ptr<HttpClient> makeDefaultHttpClient() {
    return std::make_unique<CurlHttpClient>();
}

}  // namespace gitz
