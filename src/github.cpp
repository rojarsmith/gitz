#include "github.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <regex>

using nlohmann::json;

namespace gitz {

namespace {

constexpr int kPerPage = 100;
constexpr int kMaxPages = 1000;  // 100,000 repos; guards against a looping Link header

std::string str(const json& j, const char* key) {
    if (auto it = j.find(key); it != j.end() && it->is_string()) return it->get<std::string>();
    return {};
}

bool boolean(const json& j, const char* key) {
    if (auto it = j.find(key); it != j.end() && it->is_boolean()) return it->get<bool>();
    return false;
}

std::string lowerAscii(std::string s) { return toLower(std::move(s)); }

}  // namespace

bool isValidLogin(const std::string& login) {
    // GitHub logins: 1-39 characters, letters, digits and single hyphens,
    // not starting with a hyphen. Old accounts may end with a hyphen or
    // contain "--", so only the basic shape is enforced here.
    static const std::regex re("^[A-Za-z0-9][A-Za-z0-9-]{0,38}$");
    return std::regex_match(login, re);
}

std::optional<std::string> nextPageUrl(const std::string& linkHeader) {
    // Example: <https://api.github.com/user/1/repos?page=2>; rel="next", <...>; rel="last"
    std::size_t pos = 0;
    while (pos < linkHeader.size()) {
        const auto open = linkHeader.find('<', pos);
        if (open == std::string::npos) break;
        const auto close = linkHeader.find('>', open);
        if (close == std::string::npos) break;
        auto end = linkHeader.find(',', close);
        if (end == std::string::npos) end = linkHeader.size();
        const std::string params = linkHeader.substr(close + 1, end - close - 1);
        if (params.find("rel=\"next\"") != std::string::npos ||
            params.find("rel=next") != std::string::npos) {
            return linkHeader.substr(open + 1, close - open - 1);
        }
        pos = end + 1;
    }
    return std::nullopt;
}

std::expected<std::vector<Repo>, std::string> parseRepoArray(const std::string& jsonText) {
    const json j = json::parse(jsonText, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded()) return std::unexpected("GitHub returned invalid JSON");
    if (!j.is_array()) return std::unexpected("GitHub returned an unexpected response (not a list)");

    std::vector<Repo> repos;
    repos.reserve(j.size());
    for (const json& item : j) {
        if (!item.is_object()) continue;
        Repo r;
        r.name = str(item, "name");
        r.fullName = str(item, "full_name");
        if (auto o = item.find("owner"); o != item.end() && o->is_object()) r.owner = str(*o, "login");
        r.description = str(item, "description");
        r.language = str(item, "language");
        r.defaultBranch = str(item, "default_branch");
        r.htmlUrl = str(item, "html_url");
        r.cloneUrl = str(item, "clone_url");
        r.sshUrl = str(item, "ssh_url");
        r.pushedAt = str(item, "pushed_at");
        r.updatedAt = str(item, "updated_at");
        r.isPrivate = boolean(item, "private");
        r.fork = boolean(item, "fork");
        r.archived = boolean(item, "archived");
        r.visibility = str(item, "visibility");
        if (r.visibility.empty()) r.visibility = r.isPrivate ? "private" : "public";
        if (auto s = item.find("size"); s != item.end() && s->is_number_integer()) {
            r.sizeKb = s->get<long long>();
        }
        repos.push_back(std::move(r));
    }
    return repos;
}

std::string reposToJson(const std::vector<Repo>& repos) {
    json arr = json::array();
    for (const Repo& r : repos) {
        arr.push_back({
            {"name", r.name},
            {"full_name", r.fullName},
            {"owner", r.owner},
            {"visibility", r.visibility},
            {"private", r.isPrivate},
            {"fork", r.fork},
            {"archived", r.archived},
            {"default_branch", r.defaultBranch},
            {"language", r.language.empty() ? json(nullptr) : json(r.language)},
            {"description", r.description.empty() ? json(nullptr) : json(r.description)},
            {"size_kb", r.sizeKb},
            {"pushed_at", r.pushedAt},
            {"updated_at", r.updatedAt},
            {"html_url", r.htmlUrl},
            {"clone_url", r.cloneUrl},
            {"ssh_url", r.sshUrl},
        });
    }
    return arr.dump(2);
}

GitHubClient::GitHubClient(HttpClient& http, std::string apiUrl, std::string token)
    : http_(http), apiUrl_(std::move(apiUrl)), token_(std::move(token)) {
    while (!apiUrl_.empty() && apiUrl_.back() == '/') apiUrl_.pop_back();
}

std::expected<HttpResponse, std::string> GitHubClient::request(const std::string& url) {
    std::vector<HttpHeader> headers = {
        {"Accept", "application/vnd.github+json"},
        {"X-GitHub-Api-Version", "2022-11-28"},
        {"User-Agent", "gitz"},
    };
    if (!token_.empty()) headers.push_back({"Authorization", "Bearer " + token_});
    return http_.get(url, headers);
}

std::string GitHubClient::describeFailure(const HttpResponse& r, const std::string& what) const {
    std::string apiMessage;
    const json j = json::parse(r.body, nullptr, false);
    if (!j.is_discarded() && j.is_object()) apiMessage = str(j, "message");

    const bool rateLimited =
        (r.status == 403 || r.status == 429) &&
        (r.header("x-ratelimit-remaining") == "0" || !r.header("retry-after").empty() ||
         toLower(apiMessage).find("rate limit") != std::string::npos);
    if (rateLimited) {
        std::string when;
        try {
            const long long reset = std::stoll(r.header("x-ratelimit-reset"));
            const auto resetAt = std::chrono::sys_seconds{std::chrono::seconds{reset}};
            const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
            const auto minutes = std::chrono::ceil<std::chrono::minutes>(resetAt - now).count();
            when = std::format(" It resets at {:%Y-%m-%d %H:%M} UTC (in about {} min).", resetAt,
                               std::max<long long>(minutes, 0));
        } catch (...) {
            if (const auto ra = r.header("retry-after"); !ra.empty()) {
                when = " Retry after " + ra + " seconds.";
            }
        }
        std::string advice = token_.empty()
            ? " Without a token GitHub allows 60 requests per hour; set GITHUB_TOKEN to get 5000."
            : "";
        return "GitHub API rate limit reached while " + what + "." + when + advice;
    }
    if (r.status == 401) {
        return "GitHub rejected the token (401" + (apiMessage.empty() ? "" : ": " + apiMessage) +
               "). Check GITHUB_TOKEN, or run with --no-token.";
    }
    return std::format("GitHub API error {} while {}{}", r.status, what,
                       apiMessage.empty() ? "" : ": " + apiMessage);
}

std::expected<RepoList, std::string> GitHubClient::listRepos(const std::string& account) {
    if (!isValidLogin(account)) {
        return std::unexpected("'" + account + "' is not a valid GitHub user or organization name");
    }

    RepoList result;
    result.authenticated = !token_.empty();

    // 1. Who is this account? (user or organization, canonical login)
    auto info = request(apiUrl_ + "/users/" + account);
    if (!info) return std::unexpected(info.error());
    if (info->status == 404) {
        return std::unexpected("GitHub account '" + account + "' was not found");
    }
    if (info->status != 200) return std::unexpected(describeFailure(*info, "looking up '" + account + "'"));
    {
        const json j = json::parse(info->body, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return std::unexpected("GitHub returned invalid JSON");
        result.login = str(j, "login");
        if (result.login.empty()) result.login = account;
        result.type = str(j, "type") == "Organization" ? AccountType::Organization : AccountType::User;
    }

    // 2. With a token, find out whether the account is the token's own user.
    if (result.authenticated && result.type == AccountType::User) {
        auto me = request(apiUrl_ + "/user");
        if (!me) return std::unexpected(me.error());
        if (me->status == 200) {
            const json j = json::parse(me->body, nullptr, false);
            if (!j.is_discarded() && j.is_object()) {
                result.isSelf = lowerAscii(str(j, "login")) == lowerAscii(result.login);
            }
        } else if (me->status == 401) {
            return std::unexpected(describeFailure(*me, "checking the token"));
        }
        // Other statuses (e.g. a token without user scope): fall back to the
        // public endpoint rather than failing.
    }

    // 3. Fetch every page.
    std::string url;
    if (result.isSelf) {
        url = std::format("{}/user/repos?affiliation=owner&sort=full_name&per_page={}", apiUrl_, kPerPage);
    } else if (result.type == AccountType::Organization) {
        url = std::format("{}/orgs/{}/repos?type=all&sort=full_name&per_page={}", apiUrl_, result.login,
                          kPerPage);
    } else {
        url = std::format("{}/users/{}/repos?type=owner&sort=full_name&per_page={}", apiUrl_,
                          result.login, kPerPage);
    }
    result.endpoint = url;

    while (!url.empty()) {
        if (result.pages >= kMaxPages) {
            return std::unexpected("stopped after " + std::to_string(kMaxPages) + " pages");
        }
        auto page = request(url);
        if (!page) return std::unexpected(page.error());
        if (page->status != 200) {
            return std::unexpected(describeFailure(
                *page, std::format("listing repositories (page {})", result.pages + 1)));
        }
        auto repos = parseRepoArray(page->body);
        if (!repos) return std::unexpected(repos.error());
        result.repos.insert(result.repos.end(), std::make_move_iterator(repos->begin()),
                            std::make_move_iterator(repos->end()));
        ++result.pages;
        result.rateLimitRemaining = page->header("x-ratelimit-remaining");
        url = nextPageUrl(page->header("link")).value_or("");
        // Never follow a link (and send the token) to another host.
        if (!url.empty() && !url.starts_with(apiUrl_ + "/")) {
            return std::unexpected("GitHub returned a next-page link outside " + apiUrl_ + ": " + url);
        }
    }

    std::ranges::sort(result.repos, [](const Repo& a, const Repo& b) {
        return lowerAscii(a.name) < lowerAscii(b.name);
    });
    return result;
}

}  // namespace gitz
