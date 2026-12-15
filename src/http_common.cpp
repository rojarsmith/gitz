#include "http.h"

#include <algorithm>
#include <cctype>

namespace gitz {

std::string toLower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

static std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string HttpResponse::header(const std::string& lowerName) const {
    if (auto it = headers.find(lowerName); it != headers.end()) return it->second;
    return {};
}

std::map<std::string, std::string> parseRawHeaders(const std::string& raw) {
    std::map<std::string, std::string> out;
    std::size_t pos = 0;
    while (pos < raw.size()) {
        auto end = raw.find('\n', pos);
        if (end == std::string::npos) end = raw.size();
        const std::string line = trim(raw.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line.starts_with("HTTP/")) {
            // A new status line (e.g. after a proxy CONNECT or redirect)
            // starts a fresh header block; keep only the last one.
            if (line.starts_with("HTTP/")) out.clear();
            continue;
        }
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string name = toLower(trim(line.substr(0, colon)));
        const std::string value = trim(line.substr(colon + 1));
        auto [it, inserted] = out.try_emplace(name, value);
        if (!inserted) it->second += ", " + value;
    }
    return out;
}

}  // namespace gitz
