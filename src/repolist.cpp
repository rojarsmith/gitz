#include "repolist.h"

#include "http.h"
#include "utf8.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <regex>
#include <sstream>

namespace gitz {

std::optional<RepoUrlParts> parseRepoUrl(const std::string& url) {
    static const std::regex scp(R"(^[A-Za-z0-9._-]+@([^:/]+):/?([^/]+)/([^/]+?)(?:\.git)?/?$)");
    static const std::regex ssh(R"(^ssh://(?:[^@/]+@)?([^/:]+)(?::\d+)?/([^/]+)/([^/]+?)(?:\.git)?/?$)");
    static const std::regex web(R"(^https?://(?:[^@/]+@)?([^/]+)/([^/]+)/([^/]+?)(?:\.git)?/?$)");
    std::smatch m;
    for (const std::regex* re : {&scp, &ssh, &web}) {
        if (std::regex_match(url, m, *re)) return RepoUrlParts{m[1], m[2], m[3]};
    }
    return std::nullopt;
}

bool sameRepo(const std::string& a, const std::string& b) {
    const auto pa = parseRepoUrl(a);
    const auto pb = parseRepoUrl(b);
    if (pa && pb) return toLower(pa->owner) == toLower(pb->owner) && toLower(pa->name) == toLower(pb->name);
    return a == b;
}

std::string repoNameFromUrl(const std::string& url) {
    std::string s = url;
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    const auto cut = s.find_last_of("/\\:");
    if (cut != std::string::npos) s = s.substr(cut + 1);
    if (s.ends_with(".git")) s.resize(s.size() - 4);
    return s;
}

bool isSafeFolderName(const std::string& name) {
    static const std::regex re("^[A-Za-z0-9._-]{1,100}$");
    return name != "." && name != ".." && std::regex_match(name, re);
}

std::optional<CloneProtocol> parseProtocol(const std::string& text) {
    const std::string t = toLower(text);
    if (t == "ssh") return CloneProtocol::Ssh;
    if (t == "https") return CloneProtocol::Https;
    return std::nullopt;
}

const char* protocolName(CloneProtocol p) { return p == CloneProtocol::Ssh ? "ssh" : "https"; }

std::string cloneUrlFor(const Repo& repo, CloneProtocol protocol) {
    if (protocol == CloneProtocol::Ssh) return repo.sshUrl.empty() ? repo.cloneUrl : repo.sshUrl;
    return repo.cloneUrl.empty() ? repo.sshUrl : repo.cloneUrl;
}

namespace {

std::expected<LoadedRepoList, std::string> parseJsonList(const std::string& text) {
    const auto j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded()) return std::unexpected("invalid JSON");
    const nlohmann::json* arr = &j;
    if (j.is_object()) {
        auto it = j.find("repos");
        if (it == j.end() || !it->is_array()) return std::unexpected("JSON has no \"repos\" list");
        arr = &*it;
    }
    if (!arr->is_array()) return std::unexpected("JSON is not a list of repositories");
    auto repos = parseRepoArray(arr->dump());
    if (!repos) return std::unexpected(repos.error());
    LoadedRepoList out;
    for (Repo& r : *repos) {
        if (r.name.empty()) {
            out.warnings.push_back("skipped an entry without a name");
            continue;
        }
        out.repos.push_back(std::move(r));
    }
    return out;
}

LoadedRepoList parseTextList(const std::string& text) {
    LoadedRepoList out;
    std::istringstream in(text);
    std::string raw;
    int lineNo = 0;
    while (std::getline(in, raw)) {
        ++lineNo;
        if (lineNo == 1 && raw.starts_with("\xEF\xBB\xBF")) raw.erase(0, 3);  // UTF-8 BOM
        std::istringstream words(raw);
        std::vector<std::string> parts;
        for (std::string w; words >> w;) parts.push_back(w);
        if (parts.empty() || parts[0].starts_with('#')) continue;

        Repo r;
        std::string url;
        if (parts.size() == 1) {
            url = parts[0];
        } else if (parts.size() == 2 && (parts[0] == "public" || parts[0] == "private" || parts[0] == "internal")) {
            r.visibility = parts[0];
            url = parts[1];
        } else {
            out.warnings.push_back(std::format("line {}: expected \"URL\" or \"public|private URL\", skipped", lineNo));
            continue;
        }
        r.isPrivate = r.visibility == "private";
        if (const auto parts2 = parseRepoUrl(url)) {
            r.owner = parts2->owner;
            r.name = parts2->name;
            r.fullName = r.owner + "/" + r.name;
        } else {
            r.name = repoNameFromUrl(url);
            r.fullName = r.name;
        }
        if (r.name.empty()) {
            out.warnings.push_back(std::format("line {}: no repository name in {}, skipped", lineNo, url));
            continue;
        }
        if (url.starts_with("git@") || url.starts_with("ssh://") ||
            (url.find('@') != std::string::npos && url.find("://") == std::string::npos)) {
            r.sshUrl = url;
        } else {
            r.cloneUrl = url;
        }
        out.repos.push_back(std::move(r));
    }
    return out;
}

}  // namespace

std::optional<VisibilityFilter> parseVisibility(const std::string& text) {
    const std::string t = toLower(text);
    if (t == "all") return VisibilityFilter::All;
    if (t == "public") return VisibilityFilter::Public;
    if (t == "private") return VisibilityFilter::Private;
    return std::nullopt;
}

const char* visibilityName(VisibilityFilter v) {
    switch (v) {
        case VisibilityFilter::Public: return "public";
        case VisibilityFilter::Private: return "private";
        case VisibilityFilter::All: break;
    }
    return "all";
}

std::optional<bool> matchesVisibility(const Repo& repo, VisibilityFilter filter) {
    if (filter == VisibilityFilter::All) return true;
    bool isPublic = false;
    if (repo.visibility == "public") isPublic = true;
    else if (repo.visibility == "private" || repo.visibility == "internal") isPublic = false;
    else if (repo.visibility.empty()) return std::nullopt;
    else isPublic = !repo.isPrivate;
    return isPublic == (filter == VisibilityFilter::Public);
}

std::expected<LoadedRepoList, std::string> parseRepoList(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
    if (first != std::string::npos && (text[first] == '{' || text[first] == '[')) return parseJsonList(text);
    return parseTextList(text);
}

std::expected<LoadedRepoList, std::string> loadRepoList(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::unexpected("cannot read the repository list " + pathToUtf8(file));
    std::stringstream ss;
    ss << in.rdbuf();
    auto list = parseRepoList(ss.str());
    if (!list) return std::unexpected(pathToUtf8(file) + ": " + list.error());
    return list;
}

std::string repoListToText(const std::vector<Repo>& repos, CloneProtocol protocol) {
    std::vector<std::pair<std::string, std::string>> rows;
    for (const Repo& r : repos) {
        const std::string url = cloneUrlFor(r, protocol);
        if (url.empty()) continue;
        rows.emplace_back(r.isPrivate ? "private" : "public", url);
    }
    std::ranges::sort(rows, {}, &std::pair<std::string, std::string>::second);
    std::string out;
    for (const auto& [vis, url] : rows) out += std::format("{:<7} {}\n", vis, url);
    return out;
}

}  // namespace gitz
