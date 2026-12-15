// gitz unit tests. No framework: each TEST registers a function, CHECK
// records failures and keeps going. Network calls go to FakeHttp, so the tests
// run offline and never touch GitHub.
//
//   gitz_tests            run all tests
//   gitz_tests list       run tests whose name contains "list"
//   gitz_tests --list     print test names
#include "cli.h"
#include "github.h"
#include "http.h"
#include "utf8.h"
#include "workspace.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace gitz;

// ---------------------------------------------------------------- harness --

struct TestCase {
    const char* name;
    std::function<void()> fn;
};
std::vector<TestCase>& registry() {
    static std::vector<TestCase> r;
    return r;
}
struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};
int g_checks = 0;
int g_failures = 0;

// Set a breakpoint here in the debugger to stop on the first failing CHECK.
void testFailed(const char* file, int line, const std::string& what) {
    ++g_failures;
    std::cerr << "  FAIL " << file << ":" << line << ": " << what << "\n";
}

#define TEST(name)                                         \
    static void name();                                    \
    static Registrar name##_registrar(#name, name);        \
    static void name()

#define CHECK(cond)                                                  \
    do {                                                             \
        ++g_checks;                                                  \
        if (!(cond)) testFailed(__FILE__, __LINE__, #cond);          \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        ++g_checks;                                                                        \
        const auto& va_ = (a);                                                             \
        const auto& vb_ = (b);                                                             \
        if (!(va_ == vb_)) {                                                               \
            std::ostringstream os_;                                                        \
            os_ << #a " == " #b "  (got \"" << va_ << "\" vs \"" << vb_ << "\")";          \
            testFailed(__FILE__, __LINE__, os_.str());                                     \
        }                                                                                  \
    } while (0)

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

// A fresh temporary directory, removed at scope exit.
struct TempDir {
    fs::path path;
    TempDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / std::format("gitz-test-{:08x}", rd());
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// --------------------------------------------------------------- fake http --

struct FakeHttp final : HttpClient {
    std::map<std::string, HttpResponse> routes;  // exact URL -> response
    std::vector<std::string> requestedUrls;
    std::vector<std::vector<HttpHeader>> requestedHeaders;
    std::string networkError;  // when set, every call fails with it

    std::expected<HttpResponse, std::string> get(const std::string& url,
                                                 const std::vector<HttpHeader>& headers) override {
        requestedUrls.push_back(url);
        requestedHeaders.push_back(headers);
        if (!networkError.empty()) return std::unexpected(networkError);
        if (auto it = routes.find(url); it != routes.end()) return it->second;
        HttpResponse r;
        r.status = 404;
        r.body = R"({"message":"Not Found"})";
        return r;
    }
};

HttpResponse ok(const std::string& body, std::map<std::string, std::string> headers = {}) {
    HttpResponse r;
    r.status = 200;
    r.body = body;
    r.headers = std::move(headers);
    return r;
}

std::string repoJson(const std::string& owner, const std::string& name, bool priv = false,
                     bool fork = false, bool archived = false) {
    nlohmann::json j = {
        {"name", name},
        {"full_name", owner + "/" + name},
        {"owner", {{"login", owner}}},
        {"private", priv},
        {"visibility", priv ? "private" : "public"},
        {"fork", fork},
        {"archived", archived},
        {"description", nullptr},
        {"language", "C++"},
        {"default_branch", "main"},
        {"html_url", "https://github.com/" + owner + "/" + name},
        {"clone_url", "https://github.com/" + owner + "/" + name + ".git"},
        {"ssh_url", "git@github.com:" + owner + "/" + name + ".git"},
        {"pushed_at", "2026-12-01T10:00:00Z"},
        {"updated_at", "2026-12-02T10:00:00Z"},
        {"size", 42},
    };
    return j.dump();
}

std::string array(const std::vector<std::string>& items) {
    std::string s = "[";
    for (std::size_t i = 0; i < items.size(); ++i) s += (i ? "," : "") + items[i];
    return s + "]";
}

const std::string kApi = "https://api.github.com";

std::string userJson(const std::string& login, const std::string& type = "User") {
    return nlohmann::json{{"login", login}, {"type", type}}.dump();
}

// Runs the CLI against a FakeHttp and fixed environment variables.
struct CliRun {
    int code = -1;
    std::string out;
    std::string err;
};
CliRun runCli(const std::vector<std::string>& args, const fs::path& cwd, FakeHttp* http,
              std::map<std::string, std::string> envVars = {}) {
    Environment env;
    env.cwd = cwd;
    env.getenv = [envVars](const std::string& name) -> std::optional<std::string> {
        if (auto it = envVars.find(name); it != envVars.end()) return it->second;
        return std::nullopt;
    };
    env.makeHttp = [http]() -> std::unique_ptr<HttpClient> {
        struct Forward final : HttpClient {
            FakeHttp* target;
            explicit Forward(FakeHttp* t) : target(t) {}
            std::expected<HttpResponse, std::string> get(const std::string& u,
                                                         const std::vector<HttpHeader>& h) override {
                return target->get(u, h);
            }
        };
        return std::make_unique<Forward>(http);
    };
    std::ostringstream out, err;
    CliRun r;
    r.code = run(args, env, out, err);
    r.out = out.str();
    r.err = err.str();
    return r;
}

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// ------------------------------------------------------------- http utils --

TEST(http_parse_raw_headers) {
    const auto h = parseRawHeaders(
        "HTTP/1.1 200 Connection established\r\n\r\n"
        "HTTP/2 200\r\nContent-Type: application/json\r\nLink: <a>; rel=\"next\"\r\n"
        "X-Multi: 1\r\nx-multi: 2\r\n\r\n");
    CHECK_EQ(h.at("content-type"), std::string("application/json"));
    CHECK_EQ(h.at("link"), std::string("<a>; rel=\"next\""));
    CHECK_EQ(h.at("x-multi"), std::string("1, 2"));
    CHECK(!h.contains("HTTP/1.1 200 Connection established"));
}

TEST(http_response_header_lookup) {
    HttpResponse r;
    r.headers["x-ratelimit-remaining"] = "59";
    CHECK_EQ(r.header("x-ratelimit-remaining"), std::string("59"));
    CHECK_EQ(r.header("missing"), std::string(""));
}

// ----------------------------------------------------------------- github --

TEST(github_next_page_url) {
    CHECK_EQ(nextPageUrl(R"(<https://api.github.com/x?page=2>; rel="next", <https://api.github.com/x?page=5>; rel="last")")
                 .value_or("none"),
             std::string("https://api.github.com/x?page=2"));
    CHECK_EQ(nextPageUrl(R"(<https://api.github.com/x?page=1>; rel="prev", <https://api.github.com/x?page=3>; rel="next")")
                 .value_or("none"),
             std::string("https://api.github.com/x?page=3"));
    CHECK(!nextPageUrl(R"(<https://api.github.com/x?page=1>; rel="first", <https://api.github.com/x?page=1>; rel="prev")"));
    CHECK(!nextPageUrl(""));
}

TEST(github_valid_login) {
    CHECK(isValidLogin("rojarsmith"));
    CHECK(isValidLogin("a"));
    CHECK(isValidLogin("my-org-2"));
    CHECK(!isValidLogin(""));
    CHECK(!isValidLogin("-leading"));
    CHECK(!isValidLogin("has space"));
    CHECK(!isValidLogin("../etc"));
    CHECK(!isValidLogin("a?x=1"));
    CHECK(!isValidLogin(std::string(40, 'a')));
}

TEST(github_parse_repo_array) {
    auto repos = parseRepoArray(array({repoJson("o", "alpha", true, true, false), repoJson("o", "beta")}));
    CHECK(repos.has_value());
    if (!repos) return;
    CHECK_EQ(repos->size(), std::size_t{2});
    const Repo& a = (*repos)[0];
    CHECK_EQ(a.name, std::string("alpha"));
    CHECK_EQ(a.fullName, std::string("o/alpha"));
    CHECK_EQ(a.owner, std::string("o"));
    CHECK(a.isPrivate);
    CHECK(a.fork);
    CHECK(!a.archived);
    CHECK_EQ(a.visibility, std::string("private"));
    CHECK_EQ(a.description, std::string(""));  // null -> empty
    CHECK_EQ(a.sizeKb, 42LL);
    CHECK_EQ(a.cloneUrl, std::string("https://github.com/o/alpha.git"));

    CHECK(!parseRepoArray("{not json").has_value());
    CHECK(!parseRepoArray(R"({"message":"x"})").has_value());
}

TEST(github_repos_to_json_roundtrip) {
    auto repos = parseRepoArray(array({repoJson("o", "alpha")}));
    CHECK(repos.has_value());
    const auto back = parseRepoArray(reposToJson(*repos));
    CHECK(back.has_value());
    CHECK_EQ(back->at(0).fullName, std::string("o/alpha"));
    CHECK_EQ(back->at(0).sshUrl, std::string("git@github.com:o/alpha.git"));
}

TEST(github_list_public_user_paginates) {
    FakeHttp http;
    http.routes[kApi + "/users/rojarsmith"] = ok(userJson("RojarSmith"));
    const std::string page1 = kApi + "/users/RojarSmith/repos?type=owner&sort=full_name&per_page=100";
    const std::string page2 = page1 + "&page=2";
    const std::string page3 = page1 + "&page=3";
    std::vector<std::string> first;
    for (int i = 0; i < 100; ++i) first.push_back(repoJson("RojarSmith", std::format("r{:03}", i)));
    http.routes[page1] = ok(array(first), {{"link", "<" + page2 + ">; rel=\"next\", <" + page3 + ">; rel=\"last\""}});
    http.routes[page2] = ok(array({repoJson("RojarSmith", "Zeta"), repoJson("RojarSmith", "alpha")}),
                            {{"link", "<" + page3 + ">; rel=\"next\", <" + page1 + ">; rel=\"first\""}});
    http.routes[page3] = ok(array({repoJson("RojarSmith", "middle")}),
                            {{"link", "<" + page2 + ">; rel=\"prev\""}, {"x-ratelimit-remaining", "56"}});

    GitHubClient gh(http, kApi, "");
    auto list = gh.listRepos("rojarsmith");
    CHECK(list.has_value());
    if (!list) return;
    CHECK_EQ(list->login, std::string("RojarSmith"));
    CHECK(list->type == AccountType::User);
    CHECK(!list->authenticated);
    CHECK_EQ(list->pages, 3);
    CHECK_EQ(list->repos.size(), std::size_t{103});
    CHECK_EQ(list->repos.front().name, std::string("alpha"));  // sorted, case-insensitive
    CHECK_EQ(list->repos.back().name, std::string("Zeta"));
    CHECK_EQ(list->rateLimitRemaining, std::string("56"));
    CHECK_EQ(http.requestedUrls.size(), std::size_t{4});  // /users + 3 pages, no /user without token
    for (const auto& headers : http.requestedHeaders) {
        bool hasAuth = false, hasUa = false;
        for (const auto& h : headers) {
            if (h.name == "Authorization") hasAuth = true;
            if (h.name == "User-Agent") hasUa = true;
        }
        CHECK(!hasAuth);
        CHECK(hasUa);
    }
}

TEST(github_list_self_with_token_uses_user_repos) {
    FakeHttp http;
    http.routes[kApi + "/users/rojarsmith"] = ok(userJson("rojarsmith"));
    http.routes[kApi + "/user"] = ok(userJson("RojarSmith"));
    http.routes[kApi + "/user/repos?affiliation=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("rojarsmith", "secret", true), repoJson("rojarsmith", "open")}));
    GitHubClient gh(http, kApi + "/", "tok123");  // trailing slash is trimmed
    auto list = gh.listRepos("rojarsmith");
    CHECK(list.has_value());
    if (!list) return;
    CHECK(list->isSelf);
    CHECK(list->authenticated);
    CHECK_EQ(list->repos.size(), std::size_t{2});
    bool sawBearer = false;
    for (const auto& h : http.requestedHeaders.back()) {
        if (h.name == "Authorization" && h.value == "Bearer tok123") sawBearer = true;
    }
    CHECK(sawBearer);
}

TEST(github_list_other_user_with_token_uses_public_endpoint) {
    FakeHttp http;
    http.routes[kApi + "/users/torvalds"] = ok(userJson("torvalds"));
    http.routes[kApi + "/user"] = ok(userJson("rojarsmith"));
    http.routes[kApi + "/users/torvalds/repos?type=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("torvalds", "linux")}));
    GitHubClient gh(http, kApi, "tok");
    auto list = gh.listRepos("torvalds");
    CHECK(list.has_value());
    CHECK(!list->isSelf);
    CHECK_EQ(list->repos.size(), std::size_t{1});
}

TEST(github_list_organization) {
    FakeHttp http;
    http.routes[kApi + "/users/acme"] = ok(userJson("Acme", "Organization"));
    http.routes[kApi + "/orgs/Acme/repos?type=all&sort=full_name&per_page=100"] =
        ok(array({repoJson("Acme", "tool", true)}));
    GitHubClient gh(http, kApi, "tok");
    auto list = gh.listRepos("acme");
    CHECK(list.has_value());
    if (!list) return;
    CHECK(list->type == AccountType::Organization);
    CHECK_EQ(list->repos.size(), std::size_t{1});
    // No /user lookup is needed for organizations.
    for (const auto& u : http.requestedUrls) CHECK(u != kApi + "/user");
}

TEST(github_list_errors) {
    {
        FakeHttp http;  // everything 404
        GitHubClient gh(http, kApi, "");
        auto list = gh.listRepos("nobody-here");
        CHECK(!list.has_value());
        CHECK(contains(list.error(), "was not found"));
    }
    {
        FakeHttp http;
        GitHubClient gh(http, kApi, "");
        auto list = gh.listRepos("bad/name");
        CHECK(!list.has_value());
        CHECK(contains(list.error(), "not a valid"));
        CHECK(http.requestedUrls.empty());  // rejected before any request
    }
    {
        FakeHttp http;
        HttpResponse limited;
        limited.status = 403;
        limited.body = R"({"message":"API rate limit exceeded"})";
        limited.headers = {{"x-ratelimit-remaining", "0"}, {"x-ratelimit-reset", "1893456000"}};
        http.routes[kApi + "/users/someone"] = limited;
        GitHubClient gh(http, kApi, "");
        auto list = gh.listRepos("someone");
        CHECK(!list.has_value());
        CHECK(contains(list.error(), "rate limit"));
        CHECK(contains(list.error(), "2030-01-01 00:00 UTC"));
        CHECK(contains(list.error(), "GITHUB_TOKEN"));
    }
    {
        FakeHttp http;
        HttpResponse bad;
        bad.status = 401;
        bad.body = R"({"message":"Bad credentials"})";
        http.routes[kApi + "/users/someone"] = bad;
        GitHubClient gh(http, kApi, "wrong");
        auto list = gh.listRepos("someone");
        CHECK(!list.has_value());
        CHECK(contains(list.error(), "Bad credentials"));
        CHECK(contains(list.error(), "--no-token"));
    }
    {
        FakeHttp http;
        http.networkError = "network error: cannot connect";
        GitHubClient gh(http, kApi, "");
        auto list = gh.listRepos("someone");
        CHECK(!list.has_value());
        CHECK_EQ(list.error(), std::string("network error: cannot connect"));
    }
    {
        FakeHttp http;  // a page in the middle fails
        http.routes[kApi + "/users/someone"] = ok(userJson("someone"));
        const std::string p1 = kApi + "/users/someone/repos?type=owner&sort=full_name&per_page=100";
        http.routes[p1] = ok(array({repoJson("someone", "a")}), {{"link", "<" + p1 + "&page=2>; rel=\"next\""}});
        HttpResponse boom;
        boom.status = 502;
        http.routes[p1 + "&page=2"] = boom;
        GitHubClient gh(http, kApi, "");
        auto list = gh.listRepos("someone");
        CHECK(!list.has_value());
        CHECK(contains(list.error(), "502"));
        CHECK(contains(list.error(), "page 2"));
    }
}

TEST(github_refuses_next_link_to_other_host) {
    FakeHttp http;
    http.routes[kApi + "/users/someone"] = ok(userJson("someone"));
    const std::string p1 = kApi + "/users/someone/repos?type=owner&sort=full_name&per_page=100";
    http.routes[p1] = ok(array({repoJson("someone", "a")}), {{"link", "<https://evil.example/steal>; rel=\"next\""}});
    GitHubClient gh(http, kApi, "secret-token");
    auto list = gh.listRepos("someone");
    CHECK(!list.has_value());
    for (const auto& u : http.requestedUrls) CHECK(!contains(u, "evil.example"));
}

// -------------------------------------------------------------- workspace --

TEST(workspace_init_creates_layout) {
    TempDir tmp;
    InitOptions opt;
    opt.dir = tmp.path / "ws";
    opt.defaultOwner = "rojarsmith";
    auto ws = initWorkspace(opt);
    CHECK(ws.has_value());
    if (!ws) return;
    CHECK(fs::is_regular_file(tmp.path / "ws" / ".gitz" / "config.json"));
    CHECK(fs::is_directory(tmp.path / "ws" / ".gitz" / "cache"));
    CHECK(fs::is_directory(tmp.path / "ws" / "repos"));
    CHECK_EQ(ws->config.name, std::string("ws"));

    auto cfg = loadConfig(ws->configPath());
    CHECK(cfg.has_value());
    CHECK_EQ(cfg->defaultOwner, std::string("rojarsmith"));
    CHECK_EQ(cfg->version, 1);
    CHECK_EQ(cfg->githubApiUrl, std::string("https://api.github.com"));
    CHECK_EQ(cfg->createdAt.size(), std::size_t{20});  // 2026-12-15T03:00:00Z
    CHECK(cfg->createdAt.ends_with("Z"));
}

TEST(workspace_init_twice_fails) {
    TempDir tmp;
    InitOptions opt;
    opt.dir = tmp.path;
    CHECK(initWorkspace(opt).has_value());
    auto again = initWorkspace(opt);
    CHECK(!again.has_value());
    CHECK(contains(again.error(), "already a gitz workspace"));
}

TEST(workspace_init_nested_fails) {
    TempDir tmp;
    InitOptions opt;
    opt.dir = tmp.path;
    CHECK(initWorkspace(opt).has_value());
    opt.dir = tmp.path / "repos" / "inner";
    auto nested = initWorkspace(opt);
    CHECK(!nested.has_value());
    CHECK(contains(nested.error(), "inside another workspace"));
}

TEST(workspace_init_on_file_fails) {
    TempDir tmp;
    std::ofstream(tmp.path / "afile") << "x";
    InitOptions opt;
    opt.dir = tmp.path / "afile";
    auto ws = initWorkspace(opt);
    CHECK(!ws.has_value());
}

TEST(workspace_find_from_subdirectory) {
    TempDir tmp;
    InitOptions opt;
    opt.dir = tmp.path;
    opt.name = "my space";
    CHECK(initWorkspace(opt).has_value());
    fs::create_directories(tmp.path / "repos" / "a" / "b");
    auto found = findWorkspace(tmp.path / "repos" / "a" / "b");
    CHECK(found.has_value() && found->has_value());
    if (!found || !*found) return;
    CHECK(fs::equivalent((*found)->root, tmp.path));
    CHECK_EQ((*found)->config.name, std::string("my space"));

    auto none = findWorkspace(fs::temp_directory_path());
    CHECK(none.has_value());
}

TEST(workspace_broken_config_is_reported) {
    TempDir tmp;
    fs::create_directories(tmp.path / ".gitz");
    std::ofstream(tmp.path / ".gitz" / "config.json") << "{ broken";
    auto found = findWorkspace(tmp.path);
    CHECK(!found.has_value());
    CHECK(contains(found.error(), "not valid JSON"));

    std::ofstream(tmp.path / ".gitz" / "config.json", std::ios::trunc) << R"({"version": 99})";
    auto future = findWorkspace(tmp.path);
    CHECK(!future.has_value());
    CHECK(contains(future.error(), "unsupported config version 99"));
}

TEST(workspace_unicode_path) {
    TempDir tmp;
    InitOptions opt;
    opt.dir = tmp.path / utf8ToPath("工作區");
    auto ws = initWorkspace(opt);
    CHECK(ws.has_value());
    if (!ws) return;
    CHECK_EQ(ws->config.name, std::string("工作區"));
    auto cfg = loadConfig(ws->configPath());
    CHECK(cfg.has_value());
    CHECK_EQ(cfg->name, std::string("工作區"));
}

// -------------------------------------------------------------------- cli --

TEST(cli_help_and_version) {
    auto r = runCli({"--help"}, fs::current_path(), nullptr);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "gitz init"));
    CHECK(contains(r.out, "gitz list"));
    r = runCli({}, fs::current_path(), nullptr);
    CHECK_EQ(r.code, kExitUsage);
    r = runCli({"--version"}, fs::current_path(), nullptr);
    CHECK(contains(r.out, "gitz 0.1.0"));
    CHECK(contains(r.out, std::format("{}-bit", sizeof(void*) * 8)));
    CHECK_EQ(sizeof(void*), std::size_t{8});  // gitz builds are 64-bit by default
    r = runCli({"frobnicate"}, fs::current_path(), nullptr);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "unknown command"));
    r = runCli({"list", "--bogus", "x"}, fs::current_path(), nullptr);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "unknown option: --bogus"));
}

TEST(cli_init_then_list_uses_default_owner_and_saves) {
    TempDir tmp;
    FakeHttp http;
    auto r = runCli({"init", "ws", "--owner", "rojarsmith"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "Initialized gitz workspace \"ws\""));
    CHECK(contains(r.out, "default GitHub account: rojarsmith"));
    CHECK(http.requestedUrls.empty());  // init never touches the network

    http.routes[kApi + "/users/rojarsmith"] = ok(userJson("rojarsmith"));
    http.routes[kApi + "/users/rojarsmith/repos?type=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("rojarsmith", "gitz"), repoJson("rojarsmith", "old", false, true, true)}),
           {{"x-ratelimit-remaining", "57"}});

    // From a sub-directory, with no account argument.
    fs::create_directories(tmp.path / "ws" / "repos" / "x");
    r = runCli({"list", "--save"}, tmp.path / "ws" / "repos" / "x", &http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "GitHub user rojarsmith (no token, public repositories only)"));
    CHECK(contains(r.out, "NAME"));
    CHECK(contains(r.out, "gitz"));
    CHECK(contains(r.out, "fork, archived"));
    CHECK(contains(r.out, "2 repositories: 2 public, 0 private, 1 forks, 1 archived"));
    CHECK(contains(r.out, "requests left this hour: 57"));
    const fs::path saved = tmp.path / "ws" / ".gitz" / "cache" / "rojarsmith.json";
    CHECK(fs::is_regular_file(saved));
    const auto doc = nlohmann::json::parse(readFile(saved), nullptr, false);
    CHECK(!doc.is_discarded());
    CHECK_EQ(doc.value("account", std::string{}), std::string("rojarsmith"));
    CHECK_EQ(doc["repos"].size(), std::size_t{2});

    // Filters.
    r = runCli({"list", "--no-forks"}, tmp.path / "ws", &http);
    CHECK(contains(r.out, "1 repositories"));
    CHECK(contains(r.out, "(1 hidden by filters)"));
}

TEST(cli_list_json_is_clean_json) {
    TempDir tmp;
    FakeHttp http;
    http.routes[kApi + "/users/octo"] = ok(userJson("octo"));
    http.routes[kApi + "/users/octo/repos?type=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("octo", "b"), repoJson("octo", "a")}));
    auto r = runCli({"list", "octo", "--json"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitOk);
    const auto j = nlohmann::json::parse(r.out, nullptr, false);
    CHECK(!j.is_discarded());
    CHECK(j.is_array());
    CHECK_EQ(j.size(), std::size_t{2});
    CHECK_EQ(j[0].value("name", std::string{}), std::string("a"));
}

TEST(cli_list_token_from_environment) {
    TempDir tmp;
    FakeHttp http;
    http.routes[kApi + "/users/octo"] = ok(userJson("octo"));
    http.routes[kApi + "/user"] = ok(userJson("octo"));
    http.routes[kApi + "/user/repos?affiliation=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("octo", "private-one", true)}));
    auto r = runCli({"list", "octo"}, tmp.path, &http, {{"GH_TOKEN", "t1"}, {"GITHUB_TOKEN", "t2"}});
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "token from GITHUB_TOKEN"));  // GITHUB_TOKEN wins over GH_TOKEN
    CHECK(contains(r.out, "1 private"));

    http.requestedHeaders.clear();
    r = runCli({"list", "octo", "--no-token"}, tmp.path, &http, {{"GITHUB_TOKEN", "t2"}});
    for (const auto& headers : http.requestedHeaders) {
        for (const auto& h : headers) CHECK(h.name != "Authorization");
    }
}

TEST(cli_list_errors) {
    TempDir tmp;
    FakeHttp http;
    auto r = runCli({"list"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "no account given"));

    r = runCli({"list", "ghost-account"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "was not found"));

    r = runCli({"list", "octo", "--save"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "needs a gitz workspace"));

    r = runCli({"init", "--owner", "not valid"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitUsage);

    r = runCli({"-C", "does-not-exist", "list", "x"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitError);
}

TEST(cli_list_hints_at_workspace_in_subfolder) {
    TempDir tmp;
    FakeHttp http;
    // Like: gitz init gitz-rojarsmith --owner rojarsmith, then gitz list from the parent.
    auto r = runCli({"init", "gitz-rojarsmith", "--owner", "rojarsmith"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitOk);
    fs::create_directories(tmp.path / "bin");
    r = runCli({"list"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "is not inside a gitz workspace"));
    CHECK(contains(r.err, "gitz -C gitz-rojarsmith list"));
    CHECK(!contains(r.err, "bin"));
    CHECK(http.requestedUrls.empty());

    // The suggested command works.
    http.routes[kApi + "/users/rojarsmith"] = ok(userJson("rojarsmith"));
    http.routes[kApi + "/users/rojarsmith/repos?type=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("rojarsmith", "gitz")}));
    r = runCli({"-C", "gitz-rojarsmith", "list"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "1 repositories"));

    // Workspace without a default owner names the workspace.
    r = runCli({"init", "other"}, tmp.path, &http);
    r = runCli({"-C", "other", "list"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "has no default owner"));
}

TEST(cli_gitz_workspace_env) {
    TempDir tmp;
    FakeHttp http;
    http.routes[kApi + "/users/rojarsmith"] = ok(userJson("rojarsmith"));
    http.routes[kApi + "/users/rojarsmith/repos?type=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("rojarsmith", "gitz")}));
    http.routes[kApi + "/users/octo"] = ok(userJson("octo"));
    http.routes[kApi + "/users/octo/repos?type=owner&sort=full_name&per_page=100"] =
        ok(array({repoJson("octo", "a"), repoJson("octo", "b")}));
    CHECK_EQ(runCli({"init", "ws-rojar", "--owner", "rojarsmith"}, tmp.path, &http).code, kExitOk);
    CHECK_EQ(runCli({"init", "ws-octo", "--owner", "octo"}, tmp.path, &http).code, kExitOk);
    fs::create_directories(tmp.path / "elsewhere");
    const std::string absRojar = pathToUtf8(tmp.path / "ws-rojar");

    // Outside any workspace: GITZ_WORKSPACE (absolute) is used.
    auto r = runCli({"list"}, tmp.path / "elsewhere", &http, {{"GITZ_WORKSPACE", absRojar}});
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "GitHub user rojarsmith"));

    // Relative to the folder gitz was started in; a folder inside the workspace works too.
    r = runCli({"list", "--save"}, tmp.path, &http, {{"GITZ_WORKSPACE", "ws-rojar/repos"}});
    CHECK_EQ(r.code, kExitOk);
    CHECK(fs::is_regular_file(tmp.path / "ws-rojar" / ".gitz" / "cache" / "rojarsmith.json"));

    // Being inside a workspace wins over GITZ_WORKSPACE.
    r = runCli({"list"}, tmp.path / "ws-octo", &http, {{"GITZ_WORKSPACE", absRojar}});
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "GitHub user octo"));

    // -C wins over GITZ_WORKSPACE, even when -C is not a workspace.
    r = runCli({"-C", "ws-octo", "list"}, tmp.path, &http, {{"GITZ_WORKSPACE", absRojar}});
    CHECK(contains(r.out, "GitHub user octo"));
    r = runCli({"-C", "elsewhere", "list"}, tmp.path, &http, {{"GITZ_WORKSPACE", absRojar}});
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "not inside a gitz workspace"));

    // Bad values are errors, not silently ignored.
    r = runCli({"list"}, tmp.path / "elsewhere", &http, {{"GITZ_WORKSPACE", pathToUtf8(tmp.path / "missing")}});
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "which is not a folder"));
    r = runCli({"list", "octo"}, tmp.path / "elsewhere", &http, {{"GITZ_WORKSPACE", pathToUtf8(tmp.path / "elsewhere")}});
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "is not a gitz workspace"));

    // Empty value is the same as unset.
    r = runCli({"list", "octo"}, tmp.path / "elsewhere", &http, {{"GITZ_WORKSPACE", ""}});
    CHECK_EQ(r.code, kExitOk);

    // An explicit account still uses the workspace from GITZ_WORKSPACE (for --save).
    r = runCli({"list", "octo", "--save"}, tmp.path / "elsewhere", &http, {{"GITZ_WORKSPACE", absRojar}});
    CHECK_EQ(r.code, kExitOk);
    CHECK(fs::is_regular_file(tmp.path / "ws-rojar" / ".gitz" / "cache" / "octo.json"));
}

TEST(cli_dash_C_option) {
    TempDir tmp;
    fs::create_directories(tmp.path / "here");
    FakeHttp http;
    auto r = runCli({"-C", "here", "init"}, tmp.path, &http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(fs::is_regular_file(tmp.path / "here" / ".gitz" / "config.json"));
}

// ------------------------------------------------------------------- main --

int main(int argc, char** argv) {
    setupConsole();
    std::string filter;
    if (argc > 1) filter = argv[1];
    if (filter == "--list") {
        for (const auto& t : registry()) std::cout << t.name << "\n";
        return 0;
    }
    int ran = 0;
    for (const auto& t : registry()) {
        if (!filter.empty() && std::string(t.name).find(filter) == std::string::npos) continue;
        const int before = g_failures;
        t.fn();
        ++ran;
        std::cout << (g_failures == before ? "  ok   " : "  FAIL ") << t.name << "\n";
    }
    std::cout << std::format("\n{} tests, {} checks, {} failures\n", ran, g_checks, g_failures);
    return g_failures == 0 && ran > 0 ? 0 : 1;
}
