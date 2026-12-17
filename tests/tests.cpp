// gitz unit tests. No framework: each TEST registers a function, CHECK
// records failures and keeps going. Network calls go to FakeHttp, so the tests
// run offline and never touch GitHub. Commands that run git use FakeRunner,
// except the git_* tests, which run the real git on throwaway repositories
// in a temporary folder (skipped when git is not installed).
//
//   gitz_tests            run all tests
//   gitz_tests list       run tests whose name contains "list"
//   gitz_tests --list     print test names
#include "cli.h"
#include "deploykey.h"
#include "github.h"
#include "http.h"
#include "localrepos.h"
#include "runner.h"
#include "repolist.h"
#include "terminal.h"
#include "utf8.h"
#include "workspace.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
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

    std::vector<std::string> requestedMethods;
    std::vector<std::string> requestedBodies;

    std::expected<HttpResponse, std::string> send(const std::string& method, const std::string& url,
                                                  const std::vector<HttpHeader>& headers,
                                                  const std::string& body) override {
        requestedMethods.push_back(method);
        requestedBodies.push_back(body);
        if (method != "GET") {
            requestedUrls.push_back(url);
            requestedHeaders.push_back(headers);
            if (!networkError.empty()) return std::unexpected(networkError);
            if (auto it = routes.find(method + " " + url); it != routes.end()) return it->second;
            HttpResponse r;
            r.status = 404;
            r.body = R"({"message":"Not Found"})";
            return r;
        }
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

// ------------------------------------------------------------ fake runner --

// Records every command; `handler` decides the result (default: exit 0).
// Safe to call from several threads (gitz pull --jobs); `handler` runs
// outside the lock so parallel calls really overlap.
struct FakeRunner final : ProcessRunner {
    struct Call {
        std::vector<std::string> argv;
        fs::path cwd;
        RunOptions options;
    };
    std::shared_ptr<std::mutex> m = std::make_shared<std::mutex>();  // shared: FakeRunner is returned by value
    std::vector<Call> calls;
    std::function<std::expected<ProcessResult, std::string>(const std::vector<std::string>&, const fs::path&)> handler;

    using ProcessRunner::run;
    std::expected<ProcessResult, std::string> run(const std::vector<std::string>& argv, const fs::path& cwd,
                                                  const RunOptions& options) override {
        {
            std::lock_guard lock(*m);
            calls.push_back({argv, cwd, options});
        }
        if (handler) return handler(argv, cwd);
        return ProcessResult{0, ""};
    }
};

// Runs the CLI against a FakeHttp, a process runner (the real one unless a
// FakeRunner is given) and fixed environment variables.
struct CliRun {
    int code = -1;
    std::string out;
    std::string err;
};
CliRun runCli(const std::vector<std::string>& args, const fs::path& cwd, FakeHttp* http,
              std::map<std::string, std::string> envVars = {}, ProcessRunner* runner = nullptr,
              bool colorTerminal = false) {
    Environment env;
    env.hostname = "testbox";
    env.colorTerminal = colorTerminal;
    env.makeRunner = [runner]() -> std::unique_ptr<ProcessRunner> {
        if (!runner) return makeDefaultProcessRunner();
        struct Forward final : ProcessRunner {
            ProcessRunner* target;
            explicit Forward(ProcessRunner* t) : target(t) {}
            using ProcessRunner::run;
            std::expected<ProcessResult, std::string> run(const std::vector<std::string>& a, const fs::path& c,
                                                          const RunOptions& o) override {
                return target->run(a, c, o);
            }
        };
        return std::make_unique<Forward>(runner);
    };
    env.cwd = cwd;
    env.getenv = [envVars](const std::string& name) -> std::optional<std::string> {
        if (auto it = envVars.find(name); it != envVars.end()) return it->second;
        return std::nullopt;
    };
    env.makeHttp = [http]() -> std::unique_ptr<HttpClient> {
        struct Forward final : HttpClient {
            FakeHttp* target;
            explicit Forward(FakeHttp* t) : target(t) {}
            std::expected<HttpResponse, std::string> send(const std::string& m, const std::string& u,
                                                          const std::vector<HttpHeader>& h,
                                                          const std::string& b) override {
                return target->send(m, u, h, b);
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
    CHECK(contains(r.out, "gitz 1.1.0"));
    CHECK(contains(r.out, "Author:  Rojar Smith\n"));
    CHECK(contains(r.out, "Company: NEUHEX (https://neuhex.com)\n"));
    CHECK_EQ(runCli({"version"}, fs::current_path(), nullptr).out, r.out);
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

// ------------------------------------------------------------ process utils --

TEST(process_quote_windows_arg) {
    CHECK_EQ(quoteWindowsArg("plain"), std::string("plain"));
    CHECK_EQ(quoteWindowsArg(""), std::string("\"\""));
    CHECK_EQ(quoteWindowsArg("two words"), std::string("\"two words\""));
    // Raw strings stay outside the CHECK macros: MSVC's traditional
    // preprocessor misreads a backslash before a quote inside a raw string
    // that is a macro argument.
    const std::string quoted = R"(say "hi")";
    const std::string quotedWant = R"("say \"hi\"")";
    CHECK_EQ(quoteWindowsArg(quoted), quotedWant);
    const std::string spaced = R"(C:\dir with space\)";
    const std::string spacedWant = R"("C:\dir with space\\")";
    CHECK_EQ(quoteWindowsArg(spaced), spacedWant);
    const std::string plainPath = R"(C:\no\space)";
    CHECK_EQ(quoteWindowsArg(plainPath), plainPath);
}

TEST(process_one_line) {
    CHECK_EQ(oneLine("Updating a..b\nFast-forward\n file.txt | 1 +\n\n"),
             std::string("Updating a..b | Fast-forward | file.txt | 1 +"));
    CHECK_EQ(oneLine("  \r\n"), std::string(""));
    CHECK_EQ(oneLine(std::string(600, 'x'), 10), std::string("xxxxxxxxxx..."));
}

TEST(process_default_runner_reports_missing_program) {
    auto runner = makeDefaultProcessRunner();
    auto r = runner->run({"gitz-no-such-program-xyz"}, fs::current_path());
    CHECK(!r.has_value());
    if (!r) CHECK(contains(r.error(), "not found on PATH"));
}

#ifdef _WIN32
TEST(process_default_runner_windows) {
    auto runner = makeDefaultProcessRunner();
    auto r = runner->run({"cmd", "/c", "echo", "hello", "&", "exit", "3"}, fs::current_path());
    CHECK(r.has_value());
    if (r) {
        CHECK_EQ(r->exitCode, 3);
        CHECK(contains(r->output, "hello"));
    }
}

TEST(process_default_runner_discard_stderr_windows) {
    auto runner = makeDefaultProcessRunner();
    RunOptions o;
    o.discardStderr = true;
    auto r = runner->run({"cmd", "/c", "echo", "out", "&", "echo", "err", "1>&2"}, fs::current_path(), o);
    CHECK(r.has_value());
    if (r) {
        CHECK(contains(r->output, "out"));
        CHECK(!contains(r->output, "err"));
    }
}

TEST(process_default_runner_env_and_stdin_windows) {
    auto runner = makeDefaultProcessRunner();
    RunOptions o;
    o.noStdin = true;
    o.env = {{"GITZ_TEST_A", "one two"}, {"gitz_test_b", "x"}, {"GITZ_TEST_B", "y"}};
    auto r = runner->run({"cmd", "/c", "echo", "%GITZ_TEST_A%+%GITZ_TEST_B%"}, fs::current_path(), o);
    CHECK(r.has_value());
    if (r) CHECK_EQ(r->output, std::string("one two+y\r\n"));
    // findstr copies its stdin; with the null device it ends at once.
    r = runner->run({"findstr", "^"}, fs::current_path(), o);
    CHECK(r.has_value());
    if (r) CHECK(r->output.empty());
}
#else
TEST(process_default_runner_posix) {
    auto runner = makeDefaultProcessRunner();
    TempDir tmp;
    auto r = runner->run({"sh", "-c", "pwd; echo oops >&2; exit 3"}, tmp.path);
    CHECK(r.has_value());
    if (r) {
        CHECK_EQ(r->exitCode, 3);
        CHECK(contains(r->output, "oops"));
        CHECK(contains(r->output, tmp.path.filename().string()));
    }
    // Arguments are passed as they are, never through a shell.
    r = runner->run({"echo", "a;b", "$HOME", "`x`"}, tmp.path);
    CHECK(r.has_value());
    if (r) CHECK_EQ(r->output, std::string("a;b $HOME `x`\n"));
}

TEST(process_default_runner_discard_stderr_posix) {
    auto runner = makeDefaultProcessRunner();
    TempDir tmp;
    RunOptions o;
    o.discardStderr = true;
    auto r = runner->run({"sh", "-c", "echo out; echo err >&2; echo more"}, tmp.path, o);
    CHECK(r.has_value());
    if (r) CHECK_EQ(r->output, std::string("out\nmore\n"));
}

TEST(process_default_runner_env_and_stdin_posix) {
    auto runner = makeDefaultProcessRunner();
    TempDir tmp;
    RunOptions o;
    o.noStdin = true;  // cat sees end-of-file at once instead of waiting for the keyboard
    o.env = {{"GITZ_TEST_A", "one two"}, {"HOME", "/gitz-test-home"}, {"GITZ_TEST_B", "x"}, {"GITZ_TEST_B", "y"}};
    auto r = runner->run({"sh", "-c", "cat; echo \"$GITZ_TEST_A|$HOME|${PATH:+path}|$GITZ_TEST_B\"; env | grep -c ^GITZ_TEST_B="},
                         tmp.path, o);
    CHECK(r.has_value());
    if (r) CHECK_EQ(r->output, std::string("one two|/gitz-test-home|path|y\n1\n"));
}

// Many runs at once from different threads: a slow child must not hold
// another run's pipe open (each run sees its own end-of-file promptly).
TEST(process_default_runner_threads_posix) {
    auto runner = makeDefaultProcessRunner();
    TempDir tmp;
    std::atomic<bool> slowOk{false};
    std::thread slow([&] {
        auto r = runner->run({"sh", "-c", "sleep 2; echo slow"}, tmp.path);
        slowOk = r && r->output == "slow\n";
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::thread> quick;
    std::atomic<int> good{0};
    for (int t = 0; t < 8; ++t) {
        quick.emplace_back([&, t] {
            for (int i = 0; i < 5; ++i) {
                auto r = runner->run({"sh", "-c", std::format("echo {}-{}", t, i)}, tmp.path);
                if (r && r->exitCode == 0 && r->output == std::format("{}-{}\n", t, i)) ++good;
            }
        });
    }
    for (auto& th : quick) th.join();
    const auto took = std::chrono::steady_clock::now() - start;
    CHECK_EQ(good.load(), 40);
    CHECK(took < std::chrono::milliseconds(1500));  // not waiting for the slow child
    slow.join();
    CHECK(slowOk.load());
}
#endif

bool haveGit();

TEST(process_default_runner_threads_git) {
    if (!haveGit()) {
        std::cout << "  (git not installed, skipped)\n";
        return;
    }
    auto runner = makeDefaultProcessRunner();
    std::atomic<int> good{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 6; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 4; ++i) {
                RunOptions o;
                o.noStdin = true;
                o.env = {{"GIT_TERMINAL_PROMPT", "0"}};
                auto r = runner->run({"git", "--version"}, fs::current_path(), o);
                if (r && r->exitCode == 0 && contains(r->output, "git version")) ++good;
            }
        });
    }
    for (auto& th : threads) th.join();
    CHECK_EQ(good.load(), 24);
}

// --------------------------------------------------------------- repo list --

TEST(repolist_parse_url) {
    auto p = parseRepoUrl("git@github.com:rojarsmith/ai-lab.git");
    CHECK(p.has_value());
    if (p) {
        CHECK_EQ(p->host, std::string("github.com"));
        CHECK_EQ(p->owner, std::string("rojarsmith"));
        CHECK_EQ(p->name, std::string("ai-lab"));
    }
    p = parseRepoUrl("https://github.com/Octo/Hello.World");
    CHECK(p && p->owner == "Octo" && p->name == "Hello.World");
    p = parseRepoUrl("ssh://git@ghe.example.com:2222/team/tool.git/");
    CHECK(p && p->host == "ghe.example.com" && p->name == "tool");
    p = parseRepoUrl("git@github.com-rojarsmith-gitz:rojarsmith/gitz.git");
    CHECK(p && p->host == "github.com-rojarsmith-gitz" && p->name == "gitz");
    CHECK(!parseRepoUrl("/srv/git/tool.git").has_value());
    CHECK(!parseRepoUrl("https://github.com/only-owner").has_value());

    CHECK(sameRepo("git@github.com:Octo/Hello.git", "https://github.com/octo/hello"));
    CHECK(sameRepo("git@github.com-octo-hello:octo/hello.git", "git@github.com:octo/hello.git"));
    CHECK(!sameRepo("git@github.com:someone-else/hello.git", "git@github.com:octo/hello.git"));
    CHECK(sameRepo("/srv/git/tool.git", "/srv/git/tool.git"));
    CHECK(!sameRepo("/srv/git/tool.git", "/srv/git/other.git"));

    CHECK_EQ(repoNameFromUrl("/srv/git/tool.git/"), std::string("tool"));
    CHECK_EQ(repoNameFromUrl("C:\\git\\tool.git"), std::string("tool"));
    CHECK(isSafeFolderName("Hello.World_1-2"));
    CHECK(!isSafeFolderName(".."));
    CHECK(!isSafeFolderName("a/b"));
    CHECK(!isSafeFolderName("a\\b"));
    CHECK(!isSafeFolderName(""));
}

TEST(repolist_parse_text_formats) {
    // "public|private URL" and plain URL lines, with a BOM,
    // comments, blank lines and one bad line.
    auto list = parseRepoList(
        "\xEF\xBB\xBF"
        "# my repos\n"
        "public  git@github.com:rojarsmith/ai-lab.git\n"
        "private https://github.com/rojarsmith/secret.git\r\n"
        "\n"
        "git@github.com:rojarsmith/code-quiz.git\n"
        "too many words here\n"
        "/srv/git/local-tool.git\n");
    CHECK(list.has_value());
    if (!list) return;
    CHECK_EQ(list->repos.size(), std::size_t{4});
    CHECK_EQ(list->warnings.size(), std::size_t{1});
    if (list->repos.size() != 4) return;
    CHECK_EQ(list->repos[0].name, std::string("ai-lab"));
    CHECK_EQ(list->repos[0].sshUrl, std::string("git@github.com:rojarsmith/ai-lab.git"));
    CHECK_EQ(list->repos[0].visibility, std::string("public"));
    CHECK(list->repos[1].isPrivate);
    CHECK_EQ(list->repos[1].cloneUrl, std::string("https://github.com/rojarsmith/secret.git"));
    CHECK_EQ(list->repos[2].owner, std::string("rojarsmith"));
    CHECK_EQ(list->repos[3].name, std::string("local-tool"));
    CHECK_EQ(list->repos[3].cloneUrl, std::string("/srv/git/local-tool.git"));
    // Either protocol falls back to the URL that exists.
    CHECK_EQ(cloneUrlFor(list->repos[0], CloneProtocol::Https), std::string("git@github.com:rojarsmith/ai-lab.git"));
}

TEST(repolist_parse_json_formats) {
    Repo r;
    r.name = "alpha";
    r.owner = "octo";
    r.fullName = "octo/alpha";
    r.sshUrl = "git@github.com:octo/alpha.git";
    r.cloneUrl = "https://github.com/octo/alpha.git";
    r.visibility = "public";
    const std::string arr = reposToJson({r});
    auto a = parseRepoList(arr);  // gitz list --json
    CHECK(a && a->repos.size() == 1 && a->repos[0].owner == "octo" && a->repos[0].sshUrl == r.sshUrl);
    auto b = parseRepoList("{\"account\":\"octo\",\"repos\":" + arr + "}");  // cache file
    CHECK(b && b->repos.size() == 1 && b->repos[0].cloneUrl == r.cloneUrl);
    CHECK(!parseRepoList("{\"account\":\"octo\"}").has_value());
    CHECK(!parseRepoList("[not json").has_value());
}

TEST(repolist_to_text) {
    Repo a, b;
    a.name = "b";
    a.sshUrl = "git@github.com:o/b.git";
    a.cloneUrl = "https://github.com/o/b.git";
    b.name = "a";
    b.isPrivate = true;
    b.sshUrl = "git@github.com:o/a.git";
    b.cloneUrl = "https://github.com/o/a.git";
    CHECK_EQ(repoListToText({a, b}, CloneProtocol::Ssh),
             std::string("private git@github.com:o/a.git\npublic  git@github.com:o/b.git\n"));
    CHECK_EQ(repoListToText({a}, CloneProtocol::Https), std::string("public  https://github.com/o/b.git\n"));
    // The text it writes reads back as the same list.
    auto back = parseRepoList(repoListToText({a, b}, CloneProtocol::Ssh));
    CHECK(back && back->repos.size() == 2 && back->repos[0].isPrivate);
}

TEST(localrepos_plan_folders) {
    std::vector<Repo> repos(3);
    repos[0].name = "tool";
    repos[0].fullName = "octo/tool";
    repos[1].name = "Tool";
    repos[1].fullName = "other/Tool";
    repos[2].name = "..";
    auto plan = planFolders(repos);
    CHECK(plan[0].skipReason.empty());
    CHECK(contains(plan[1].skipReason, "octo/tool"));
    CHECK(!plan[2].skipReason.empty());
}

TEST(localrepos_report_format) {
    std::vector<RepoResult> rows = {{"OK", "ok-repo", "Fast-forward"},
                                    {"FAILED", "bad", "error: local changes"},
                                    {"MISSING", "gone", "no local folder"}};
    const std::string text = formatReport({"GitHub Pull Report", {{"Source list", "x.txt (3 entries)"}}}, rows,
                                          {{"EXTRA", "old", "remote: git@github.com:o/old.git"}});
    CHECK(contains(text, "GitHub Pull Report\nGenerated: "));
    CHECK(contains(text, "Source list: x.txt (3 entries)\n"));
    // A FAILED row puts its reason on the next line, indented under the name.
    CHECK(contains(text, "[FAILED]  bad\n          error: local changes\n"));
    CHECK(contains(text, "[OK]      ok-repo Fast-forward\n"));
    CHECK(contains(text, "Extra local git repositories not in the list:\n[EXTRA] old remote:"));
    CHECK(contains(text, "Summary: 1 FAILED, 1 MISSING, 1 OK, 1 EXTRA\n\nFailed (1):\n  bad  error: local changes\n"));
    CHECK(!contains(text, "\x1b"));
}

// ------------------------------------------------------- github additions --

TEST(github_affiliation_and_per_page) {
    CHECK_EQ(normalizeAffiliation(" Owner, organization_member ").value_or("?"),
             std::string("owner,organization_member"));
    CHECK(!normalizeAffiliation("owner,owner").has_value());
    CHECK(!normalizeAffiliation("member").has_value());
    CHECK(!normalizeAffiliation(" , ").has_value());

    FakeHttp http;
    http.routes[kApi + "/users/rojar"] = ok(userJson("rojar"));
    http.routes[kApi + "/user"] = ok(userJson("rojar"));
    http.routes[kApi + "/user/repos?affiliation=owner,collaborator&sort=full_name&per_page=30"] =
        ok(array({repoJson("rojar", "mine"), repoJson("friend", "shared")}));
    GitHubClient gh(http, kApi, "t0ken");
    auto list = gh.listRepos("rojar", {"owner,collaborator", 30});
    CHECK(list.has_value());
    if (list) CHECK_EQ(list->repos.size(), std::size_t{2});
    CHECK(!gh.listRepos("rojar", {"owner", 0}).has_value());
    CHECK(!gh.listRepos("rojar", {"nobody", 100}).has_value());

    CHECK_EQ(webHostFromApiUrl("https://api.github.com"), std::string("github.com"));
    CHECK_EQ(webHostFromApiUrl("https://ghe.example.com/api/v3"), std::string("ghe.example.com"));
    CHECK_EQ(webHostFromApiUrl("http://127.0.0.1:8766"), std::string("127.0.0.1"));
}

TEST(github_add_deploy_key) {
    FakeHttp http;
    HttpResponse created;
    created.status = 201;
    created.body = R"({"id":77,"title":"gitz@box","read_only":true})";
    http.routes["POST " + kApi + "/repos/octo/tool/keys"] = created;
    GitHubClient gh(http, kApi, "t0ken");
    auto key = gh.addDeployKey("octo", "tool", "gitz@box", "ssh-ed25519 AAAA test", true);
    CHECK(key.has_value());
    if (key) CHECK_EQ(key->id, 77LL);
    const auto body = nlohmann::json::parse(http.requestedBodies.back());
    CHECK_EQ(body["key"].get<std::string>(), std::string("ssh-ed25519 AAAA test"));
    CHECK(body["read_only"].get<bool>());
    CHECK_EQ(http.requestedMethods.back(), std::string("POST"));

    HttpResponse inUse;
    inUse.status = 422;
    inUse.body = R"({"message":"Validation Failed","errors":[{"message":"key is already in use"}]})";
    http.routes["POST " + kApi + "/repos/octo/tool/keys"] = inUse;
    key = gh.addDeployKey("octo", "tool", "t", "ssh-ed25519 AAAA", true);
    CHECK(!key && contains(key.error(), "key is already in use"));

    key = gh.addDeployKey("octo", "missing", "t", "ssh-ed25519 AAAA", true);
    CHECK(!key && contains(key.error(), "Administration"));

    GitHubClient anonymous(http, kApi, "");
    CHECK(!anonymous.addDeployKey("octo", "tool", "t", "ssh-ed25519 AAAA", true).has_value());

    http.routes[kApi + "/meta"] = ok(R"({"ssh_keys":["ssh-ed25519 AAAAhost","bad\nline","ecdsa-sha2-nistp256 BBBB"]})");
    auto keys = gh.sshHostKeys();
    CHECK(keys && keys->size() == 2);
}

TEST(deploykey_ssh_files) {
    const std::string config = "Host other\n  HostName x\nHost=github.com-octo-tool extra\n";
    CHECK(sshConfigHasHost(config, "GITHUB.com-octo-tool"));
    CHECK(sshConfigHasHost(config, "extra"));
    CHECK(!sshConfigHasHost(config, "github.com"));
    const std::string block = sshConfigBlock("github.com-octo-tool", "github.com", "/home/u/.ssh/k");
    CHECK(contains(block, "Host github.com-octo-tool\n  HostName github.com\n  User git\n  IdentityFile /home/u/.ssh/k\n  IdentitiesOnly yes\n"));

    const std::string known = "github.com,140.82.1.1 ssh-ed25519 AAAAhost\nother.com ssh-rsa CCCC\n";
    auto missing = missingKnownHosts(known, "github.com", {"ssh-ed25519 AAAAhost", "ssh-rsa CCCC"});
    CHECK_EQ(missing.size(), std::size_t{1});
    if (!missing.empty()) CHECK_EQ(missing[0], std::string("github.com ssh-rsa CCCC"));
}

// ------------------------------------------------------- cli: new commands --

// A workspace for owner "octo" whose GitHub has alpha, beta and an archived fork.
struct OctoWorkspace {
    TempDir tmp;
    FakeHttp http;
    fs::path ws;
    OctoWorkspace() {
        ws = tmp.path / "ws";
        http.routes[kApi + "/users/octo"] = ok(userJson("octo"));
        http.routes[kApi + "/users/octo/repos?type=owner&sort=full_name&per_page=100"] =
            ok(array({repoJson("octo", "beta"), repoJson("octo", "alpha"), repoJson("octo", "old", false, true, true)}));
        runCli({"init", "ws", "--owner", "octo"}, tmp.path, &http);
    }
};

TEST(cli_config_command) {
    OctoWorkspace o;
    auto r = runCli({"config"}, o.ws, &o.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "owner        octo"));
    CHECK(contains(r.out, "protocol     ssh"));
    r = runCli({"config", "protocol", "HTTPS"}, o.ws, &o.http);
    CHECK_EQ(r.code, kExitOk);
    r = runCli({"config", "protocol"}, o.ws, &o.http);
    CHECK_EQ(r.out, std::string("https\n"));
    r = runCli({"config", "affiliation", "owner, collaborator"}, o.ws, &o.http);
    CHECK_EQ(r.out, std::string("affiliation = owner,collaborator\n"));
    CHECK(contains(readFile(o.ws / ".gitz" / "config.json"), "\"affiliation\": \"owner,collaborator\""));
    CHECK_EQ(runCli({"config", "affiliation", "everyone"}, o.ws, &o.http).code, kExitUsage);
    CHECK_EQ(runCli({"config", "colour", "red"}, o.ws, &o.http).code, kExitUsage);
    CHECK_EQ(runCli({"config", "owner", "bad name"}, o.ws, &o.http).code, kExitUsage);
    CHECK_EQ(runCli({"config"}, o.tmp.path, &o.http).code, kExitError);  // not in a workspace
}

TEST(cli_list_export_and_affiliation) {
    OctoWorkspace o;
    auto r = runCli({"list", "--export", "repos.txt", "--no-archived"}, o.ws, &o.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(readFile(o.ws / "repos.txt"),
             std::string("public  git@github.com:octo/alpha.git\npublic  git@github.com:octo/beta.git\n"));
    r = runCli({"list", "--export", "repos.txt", "--protocol", "https", "--json"}, o.ws, &o.http);
    CHECK(contains(readFile(o.ws / "repos.txt"), "https://github.com/octo/old.git"));
    CHECK(nlohmann::json::parse(r.out, nullptr, false).is_array());  // stdout stays JSON

    // --affiliation is ignored (with a note) for an account that is not yours.
    r = runCli({"list", "--affiliation", "collaborator"}, o.ws, &o.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.err, "only applies to your own account"));
    CHECK_EQ(runCli({"list", "--affiliation", "nope"}, o.ws, &o.http).code, kExitUsage);
    CHECK_EQ(runCli({"list", "--per-page", "abc"}, o.ws, &o.http).code, kExitError);

    // Your own account: the affiliation goes to /user/repos.
    FakeHttp http;
    http.routes[kApi + "/users/octo"] = ok(userJson("octo"));
    http.routes[kApi + "/user"] = ok(userJson("octo"));
    http.routes[kApi + "/user/repos?affiliation=owner,organization_member&sort=full_name&per_page=100"] =
        ok(array({repoJson("octo", "alpha"), repoJson("acme", "corp-tool", true)}));
    r = runCli({"list", "--affiliation", "owner,organization_member"}, o.ws, &http, {{"GITHUB_TOKEN", "t"}});
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "corp-tool"));
    CHECK(contains(r.out, "affiliation owner,organization_member"));
}

TEST(cli_clone_dry_run_saves_and_reuses_list) {
    OctoWorkspace o;
    FakeRunner runner;
    auto r = runCli({"clone", "--dry-run"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "Dry run"));
    CHECK(contains(r.out, "[WOULD_CLONE] alpha"));
    CHECK(contains(r.out, "git@github.com:octo/alpha.git -> "));
    CHECK(contains(r.out, "3 of 3 repositories would be cloned"));
    CHECK(runner.calls.empty());
    CHECK(fs::is_regular_file(o.ws / ".gitz" / "cache" / "octo.json"));  // fetched once, saved

    // Second run uses the saved list: no GitHub calls.
    const auto before = o.http.requestedUrls.size();
    fs::create_directories(o.ws / "repos" / "beta");
    r = runCli({"clone", "--dry-run", "--no-archived", "--protocol", "https"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(o.http.requestedUrls.size(), before);
    CHECK(contains(r.out, "saved list"));
    CHECK(contains(r.out, "[EXISTS]      beta"));
    CHECK(contains(r.out, "https://github.com/octo/alpha.git"));
    CHECK(contains(r.out, "1 hidden by filters"));
    CHECK(contains(r.out, "1 of 2 repositories would be cloned (1 already present)"));

    // --refresh goes back to GitHub.
    r = runCli({"clone", "--dry-run", "--refresh"}, o.ws, &o.http, {}, &runner);
    CHECK(o.http.requestedUrls.size() > before);
    CHECK(contains(r.out, "just fetched from GitHub, 3 entries"));
}

TEST(cli_clone_runs_git_and_reports_failures) {
    OctoWorkspace o;
    FakeRunner runner;
    runner.handler = [](const std::vector<std::string>& argv, const fs::path& cwd) -> std::expected<ProcessResult, std::string> {
        if (argv.back() == "beta") return ProcessResult{128, "fatal: Could not read from remote repository.\n"};
        fs::create_directories(cwd / argv.back() / ".git");
        return ProcessResult{0, "Cloning into...\n"};
    };
    auto r = runCli({"clone", "--no-forks"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitError);
    CHECK_EQ(runner.calls.size(), std::size_t{2});
    if (runner.calls.size() == 2) {
        const std::vector<std::string> expected = {"git", "clone", "--", "git@github.com:octo/alpha.git", "alpha"};
        CHECK(runner.calls[0].argv == expected);
        CHECK_EQ(pathToUtf8(runner.calls[0].cwd), pathToUtf8(o.ws / "repos"));
    }
    CHECK(contains(r.out, "[CLONED]      alpha"));
    CHECK(contains(r.out, "[FAILED]      beta\n              fatal: Could not read from remote repository.\n"));
    CHECK(contains(r.out, "Cloned 1 repositories, 1 failed"));
    CHECK(contains(r.out, "failed (0 already present).\n\nFailed (1):\n  beta  fatal: Could not read from remote repository.\n"));

    // git missing on PATH stops the command with a clear message.
    FakeRunner noGit;
    noGit.handler = [](const auto&, const auto&) -> std::expected<ProcessResult, std::string> {
        return std::unexpected("'git' was not found on PATH");
    };
    r = runCli({"clone"}, o.ws, &o.http, {}, &noGit);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "'git' was not found on PATH"));
}

TEST(cli_clone_from_file_outside_workspace) {
    TempDir tmp;
    FakeHttp http;
    FakeRunner runner;
    std::ofstream(tmp.path / "list.txt") << "git@github.com:octo/alpha.git\nnot a line\n";
    auto r = runCli({"clone", "--from", "list.txt", "--dir", "out", "--dry-run"}, tmp.path, &http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "[WOULD_CLONE] alpha"));
    CHECK(contains(r.err, "warning"));
    CHECK(http.requestedUrls.empty());
    // Without --dir there is nowhere to clone to.
    r = runCli({"clone", "--from", "list.txt"}, tmp.path, &http, {}, &runner);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "--dir"));
    CHECK_EQ(runCli({"clone", "octo", "--from", "list.txt", "--dir", "x"}, tmp.path, &http, {}, &runner).code, kExitUsage);
    CHECK_EQ(runCli({"clone", "--from", "missing.txt", "--dir", "x"}, tmp.path, &http, {}, &runner).code, kExitError);
}

TEST(cli_pull_report_and_exit_code) {
    OctoWorkspace o;
    fs::create_directories(o.ws / "repos" / "alpha" / ".git");
    fs::create_directories(o.ws / "repos" / "beta" / ".git");
    fs::create_directories(o.ws / "repos" / "old");  // not a git repo
    FakeRunner runner;
    runner.handler = [](const std::vector<std::string>& argv, const fs::path& cwd) -> std::expected<ProcessResult, std::string> {
        if (cwd.filename() == "beta") {
            return ProcessResult{1, "error: Your local changes to the following files would be overwritten by merge:\n\tshared.txt\n"};
        }
        return ProcessResult{0, argv.size() > 2 ? "Already up to date. (ff-only)\n" : "Already up to date.\n"};
    };
    auto r = runCli({"pull"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitError);
    const std::string report = readFile(o.ws / ".gitz" / "reports" / "pull.txt");
    CHECK(contains(report, "GitHub Pull Report"));
    CHECK(contains(report, "[OK]             alpha Already up to date."));
    // The report file keeps all of git's message, under the row.
    CHECK(contains(report, "[FAILED]         beta\n"
                           "                 error: Your local changes to the following files would be overwritten by merge:\n"
                           "                     shared.txt\n"));
    CHECK(contains(report, "Failed (1):\n  beta  Uncommitted changes would be overwritten: shared.txt\n"));
    // The terminal shows the short form with a hint, and the list again at the end.
    CHECK(contains(r.out, "[FAILED]         beta\n"
                          "                 Uncommitted changes would be overwritten: shared.txt\n"
                          "                 hint: commit or stash them"));
    CHECK(contains(r.out, "Summary: 1 FAILED, 1 NOT_A_GIT_REPO, 1 OK\n\nFailed (1):\n  beta  Uncommitted changes"));
    CHECK(!contains(r.out, "\x1b"));  // not a terminal: no colors
    CHECK(contains(report, "[NOT_A_GIT_REPO] old"));
    CHECK(contains(report, "Summary: 1 FAILED, 1 NOT_A_GIT_REPO, 1 OK"));
    CHECK(contains(r.out, "Report saved to"));

    // --ff-only is passed on; --report puts the file elsewhere; all OK -> 0.
    fs::remove_all(o.ws / "repos" / "beta");
    r = runCli({"pull", "--ff-only", "--report", "my-pull.txt"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(readFile(o.ws / "my-pull.txt"), "(ff-only)"));
    CHECK(contains(readFile(o.ws / "my-pull.txt"), "[MISSING]"));
    CHECK_EQ(runCli({"pull", "--report", "x", "--no-report"}, o.ws, &o.http, {}, &runner).code, kExitUsage);
}

// ---------------------------------------------------------------- terminal --

TEST(terminal_color_choice) {
    CHECK(parseColorMode("auto") == ColorMode::Auto);
    CHECK(parseColorMode("always") == ColorMode::Always);
    CHECK(parseColorMode("never") == ColorMode::Never);
    CHECK(!parseColorMode("yes").has_value());
    CHECK(!parseColorMode("").has_value());
    const std::optional<std::string> none;
    CHECK(useColor(ColorMode::Auto, true, none, none));
    CHECK(!useColor(ColorMode::Auto, false, none, none));          // redirected or piped
    CHECK(!useColor(ColorMode::Auto, true, std::string("1"), none));  // NO_COLOR
    CHECK(useColor(ColorMode::Auto, true, std::string(""), none));    // empty NO_COLOR counts as unset
    CHECK(!useColor(ColorMode::Auto, true, none, std::string("dumb")));
    CHECK(useColor(ColorMode::Auto, true, none, std::string("xterm-256color")));
    CHECK(useColor(ColorMode::Always, false, std::string("1"), std::string("dumb")));
    CHECK(!useColor(ColorMode::Never, true, none, none));

    CHECK_EQ(paint("[OK]", Tone::Green, true), std::string("\x1b[32m[OK]\x1b[0m"));
    CHECK_EQ(paint("[FAILED]", Tone::Red, true), std::string("\x1b[1;31m[FAILED]\x1b[0m"));
    CHECK_EQ(paint("[MISSING]", Tone::Yellow, true), std::string("\x1b[33m[MISSING]\x1b[0m"));
    CHECK_EQ(paint("[OK]", Tone::Green, false), std::string("[OK]"));
    CHECK_EQ(paint("[EXISTS]", Tone::None, true), std::string("[EXISTS]"));
    CHECK(toneFor("OK") == Tone::Green);
    CHECK(toneFor("CLONED") == Tone::Green);
    CHECK(toneFor("FAILED") == Tone::Red);
    for (const char* s : {"SKIPPED", "MISSING", "NOT_A_GIT_REPO", "NO_REMOTE", "REMOTE_MISMATCH", "EXTRA"}) {
        CHECK(toneFor(s) == Tone::Yellow);
    }
    CHECK(toneFor("EXISTS") == Tone::None);
    CHECK(toneFor("WOULD_CLONE") == Tone::None);
}

TEST(terminal_explains_git_failures) {
    // The two failures in the user's screenshot, as git prints them.
    auto t = explainGitFailure("Updating 63f51a5..99f2025\n"
                               "error: Your local changes to the following files would be overwritten by merge:\n"
                               "\tREADME.md\n"
                               "Please commit your changes or stash them before you merge.\n"
                               "Aborting\n");
    CHECK(t.lines == std::vector<std::string>{"Uncommitted changes would be overwritten: README.md"});
    CHECK(contains(t.hint, "stash"));
    t = explainGitFailure("kex_exchange_identification: read: Software caused connection abort\r\n"
                          "banner exchange: Connection to 20.27.177.113 port 22: Software caused connection abort\r\n"
                          "fatal: Could not read from remote repository.\n\n"
                          "Please make sure you have the correct access rights\n"
                          "and the repository exists.\n");
    CHECK(t.lines == std::vector<std::string>{"kex_exchange_identification: read: Software caused connection abort"});
    CHECK(contains(t.hint, "network"));

    t = explainGitFailure("error: The following untracked working tree files would be overwritten by merge:\n"
                          "\ta.txt\n\tb.txt\nPlease move or remove them before you merge.\nAborting\n");
    CHECK(t.lines == std::vector<std::string>{"Untracked files would be overwritten: a.txt, b.txt"});
    t = explainGitFailure("error: Your local changes to the following files would be overwritten by merge:\n"
                          "\t1\n\t2\n\t3\n\t4\n\t5\n\t6\n\t7\nAborting\n");
    CHECK(t.lines == std::vector<std::string>{"Uncommitted changes would be overwritten: 1, 2, 3, 4, 5 and 2 more"});
    t = explainGitFailure("Auto-merging x.txt\nCONFLICT (content): Merge conflict in x.txt\n"
                          "Automatic merge failed; fix conflicts and then commit the result.\n");
    CHECK(t.lines == std::vector<std::string>{"Merge conflict in x.txt"});
    CHECK(contains(t.hint, "merge --abort"));
    t = explainGitFailure("hint: Diverging branches can't be fast-forwarded\nfatal: Not possible to fast-forward, aborting.\n");
    CHECK(t.lines == std::vector<std::string>{"Local and remote branches have diverged"});
    t = explainGitFailure("There is no tracking information for the current branch.\nPlease specify which branch.\n");
    CHECK(t.lines == std::vector<std::string>{"The current branch has no upstream branch"});
    t = explainGitFailure("ERROR: Repository not found.\nfatal: Could not read from remote repository.\n");
    CHECK(t.lines == std::vector<std::string>{"Repository not found on the remote"});
    t = explainGitFailure("fatal: unable to access 'https://github.com/o/r.git/': Could not resolve host: github.com\n");
    CHECK(contains(t.lines.at(0), "Could not resolve host"));
    t = explainGitFailure("fatal: could not read Username for 'https://github.com': terminal prompts disabled\n");
    CHECK(contains(t.hint, "credential helper"));

    // Unknown problems: git's error lines, without the noise around them.
    t = explainGitFailure("From github.com:o/r\nerror: cannot lock ref 'refs/remotes/origin/main'\n"
                          "fatal: Could not read from remote repository.\n");
    CHECK(t.lines == std::vector<std::string>{"error: cannot lock ref 'refs/remotes/origin/main'"});
    CHECK(t.hint.empty());
    t = explainGitFailure("fatal: Could not read from remote repository.\n");
    CHECK(t.lines == std::vector<std::string>{"fatal: Could not read from remote repository."});
    t = explainGitFailure("something odd happened\n");
    CHECK(t.lines == std::vector<std::string>{"something odd happened"});
    CHECK(explainGitFailure(" \n\n").lines.empty());
    t = explainGitFailure("error: " + std::string(400, 'x') + "\n");
    CHECK(t.lines.at(0).size() <= 203 && t.lines.at(0).ends_with("..."));
}

TEST(terminal_summarizes_successful_pulls) {
    CHECK_EQ(summarizeGitSuccess("Already up to date.\n"), std::string("Already up to date."));
    CHECK_EQ(summarizeGitSuccess("Updating a..b\nFast-forward\n README.md | 2 +-\n"
                                 " 1 file changed, 1 insertion(+), 1 deletion(-)\n"),
             std::string("Fast-forward, 1 file changed, 1 insertion(+), 1 deletion(-)"));
    CHECK_EQ(summarizeGitSuccess("Merge made by the 'ort' strategy.\n x | 1 +\n 1 file changed, 1 insertion(+)\n"),
             std::string("Merged, 1 file changed, 1 insertion(+)"));
    CHECK_EQ(summarizeGitSuccess(""), std::string(""));
    CHECK((outputLines("a\n\tb\n\n  c  \r\n") == std::vector<std::string>{"a", "    b", "    c"}));
    CHECK((outputLines("1\n2\n3\n4\n5\n", 2) == std::vector<std::string>{"1", "2", "... (3 more lines)"}));
}

TEST(cli_color_option) {
    OctoWorkspace o;
    fs::create_directories(o.ws / "repos" / "alpha" / ".git");
    fs::create_directories(o.ws / "repos" / "beta" / ".git");
    fs::create_directories(o.ws / "repos" / "old");  // not a git repo
    FakeRunner runner;
    runner.handler = [](const std::vector<std::string>&, const fs::path& cwd) -> std::expected<ProcessResult, std::string> {
        if (cwd.filename() == "beta") return ProcessResult{1, "fatal: Not possible to fast-forward, aborting.\n"};
        return ProcessResult{0, "Already up to date.\n"};
    };
    const std::string red = "\x1b[1;31m[FAILED]\x1b[0m", green = "\x1b[32m[OK]\x1b[0m",
                      yellow = "\x1b[33m[NOT_A_GIT_REPO]\x1b[0m";

    // --color always: colored tags, the columns still line up.
    auto r = runCli({"--color=always", "pull"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.out, green + "             alpha Already up to date."));
    CHECK(contains(r.out, red + "         beta\n                 Local and remote branches have diverged\n"));
    CHECK(contains(r.out, yellow + " old"));
    CHECK(contains(r.out, "\x1b[1;31mFailed (1):\x1b[0m\n  beta  Local and remote branches have diverged\n"));
    // The report file never gets colors.
    CHECK(!contains(readFile(o.ws / ".gitz" / "reports" / "pull.txt"), "\x1b"));

    // auto (the default) colors a terminal only, and never with NO_COLOR.
    r = runCli({"pull", "--no-report"}, o.ws, &o.http, {}, &runner, true);
    CHECK(contains(r.out, red));
    r = runCli({"pull", "--no-report"}, o.ws, &o.http, {}, &runner, false);
    CHECK(!contains(r.out, "\x1b"));
    r = runCli({"pull", "--no-report"}, o.ws, &o.http, {{"NO_COLOR", "1"}}, &runner, true);
    CHECK(!contains(r.out, "\x1b"));
    r = runCli({"pull", "--no-report", "--color", "never"}, o.ws, &o.http, {}, &runner, true);
    CHECK(!contains(r.out, "\x1b"));
    CHECK(contains(r.out, "[FAILED]         beta\n"));
    r = runCli({"--color", "always", "pull", "--no-report"}, o.ws, &o.http, {{"NO_COLOR", "1"}}, &runner);
    CHECK(contains(r.out, red));

    // check colors its rows too; check.txt stays plain.
    r = runCli({"check", "--color=always"}, o.ws, &o.http, {}, &runner);
    CHECK(contains(r.out, yellow));
    CHECK(!contains(readFile(o.ws / ".gitz" / "reports" / "check.txt"), "\x1b"));

    // Bad values are usage errors.
    r = runCli({"--color=rainbow", "pull"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "--color must be auto, always or never"));
    CHECK_EQ(runCli({"pull", "--color"}, o.ws, &o.http, {}, &runner).code, kExitUsage);
    CHECK(contains(runCli({"--help"}, o.ws, &o.http).out, "--color auto|always|never"));
}

TEST(cli_pull_all_finds_nested_repos) {
    TempDir tmp;
    for (const char* d : {"a/.git", "group/b/.git", "group/b/sub/c/.git", "plain/x"}) {
        fs::create_directories(tmp.path / "root" / d);
    }
    FakeHttp http;
    FakeRunner runner;
    auto r = runCli({"pull", "--all", "--dir", "root"}, tmp.path, &http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(runner.calls.size(), std::size_t{2});  // a and group/b; not inside b
    CHECK(contains(r.out, "[OK]") && contains(r.out, "group/b"));
    CHECK(!contains(r.out, "sub/c"));
    CHECK(http.requestedUrls.empty());
    CHECK_EQ(runCli({"pull", "--all", "octo", "--dir", "root"}, tmp.path, &http, {}, &runner).code, kExitUsage);
}

TEST(pull_jobs_clamp) {
    CHECK_EQ(clampPullJobs(-5), 1);
    CHECK_EQ(clampPullJobs(0), 1);
    CHECK_EQ(clampPullJobs(1), 1);
    CHECK_EQ(clampPullJobs(7), 7);
    CHECK_EQ(clampPullJobs(12), 12);
    CHECK_EQ(clampPullJobs(13), kMaxPullJobs);
    CHECK_EQ(clampPullJobs(1000000), kMaxPullJobs);
    CHECK_EQ(kMaxPullJobs, 12);  // 80% of GitHub's recommended 15 git reads per second
}

// Eight repositories pulled four at a time: later ones finish first, one
// fails, and the output and report still come in list order.
struct ParallelPullFixture {
    TempDir tmp;
    FakeHttp http;
    FakeRunner runner;
    std::atomic<int> running{0};
    std::atomic<int> maxRunning{0};
    ParallelPullFixture() {
        runCli({"init", "ws"}, tmp.path, &http);
        std::ofstream list(tmp.path / "list.txt");
        for (int i = 1; i <= 8; ++i) {
            list << std::format("https://github.com/octo/r{}.git\n", i);
            fs::create_directories(tmp.path / "ws" / "repos" / std::format("r{}", i) / ".git");
        }
        list << "https://github.com/octo/r9.git\n";  // no folder: MISSING
        list.close();
        runner.handler = [this](const std::vector<std::string>& argv,
                                const fs::path& cwd) -> std::expected<ProcessResult, std::string> {
            const std::string name = pathToUtf8(cwd.filename());
            if (argv.size() > 1 && argv[1] == "config") {
                if (name == "r2") return ProcessResult{0, "ssh -i ~/.ssh/r2-key\n"};
                return ProcessResult{1, ""};  // not set
            }
            const int now = ++running;
            int seen = maxRunning.load();
            while (now > seen && !maxRunning.compare_exchange_weak(seen, now)) {
            }
            const int index = name.back() - '0';
            std::this_thread::sleep_for(std::chrono::milliseconds(20 * (9 - index)));
            --running;
            if (name == "r3") {
                return ProcessResult{1, "git@github.com: Permission denied (publickey).\n"
                                        "fatal: Could not read from remote repository.\n"};
            }
            return ProcessResult{0, "Already up to date.\n"};
        };
    }
    fs::path ws() const { return tmp.path / "ws"; }
};

TEST(cli_pull_jobs_parallel_keeps_order) {
    ParallelPullFixture f;
    auto r = runCli({"pull", "--from", "../list.txt", "--jobs", "4"}, f.ws(), &f.http, {}, &f.runner);
    CHECK_EQ(r.code, kExitError);  // r3 failed
    CHECK(contains(r.out, "Pulling 9 repositories, up to 4 at a time ..."));
    CHECK(f.maxRunning.load() > 1);
    CHECK(f.maxRunning.load() <= 4);
    // Every repository was pulled even though r3 failed.
    std::size_t pulls = 0;
    for (const auto& c : f.runner.calls) pulls += c.argv.size() > 1 && c.argv[1] == "pull";
    CHECK_EQ(pulls, std::size_t{8});

    // Rows in list order, on screen and in the report.
    const std::string report = readFile(f.ws() / ".gitz" / "reports" / "pull.txt");
    CHECK(contains(report, "Jobs: 4 at a time"));
    std::size_t lastOut = 0, lastReport = 0;
    // " rN " or " rN" at the end of a line (FAILED rows).
    const auto findName = [](const std::string& text, int i) {
        return std::min(text.find(std::format(" r{} ", i)), text.find(std::format(" r{}\n", i)));
    };
    for (int i = 1; i <= 9; ++i) {
        const auto o = findName(r.out, i), p = findName(report, i);
        CHECK(o != std::string::npos && o > lastOut);
        CHECK(p != std::string::npos && p > lastReport);
        lastOut = o;
        lastReport = p;
    }
    CHECK(contains(report, "[FAILED]  r3\n          git@github.com: Permission denied (publickey).\n"
                           "          fatal: Could not read from remote repository.\n"));
    CHECK(contains(r.out, "                 git@github.com: Permission denied (publickey).\n"
                          "                 hint: add your SSH key to GitHub"));
    CHECK(contains(r.err, "add your SSH key") || contains(r.err, "Add your SSH key"));
    CHECK(contains(report, "[MISSING] r9"));
    CHECK(contains(report, "Summary: 1 FAILED, 1 MISSING, 7 OK"));
    CHECK(!contains(r.out, "Pulling r1 ..."));  // no per-repository start lines in parallel

    // No prompts: empty stdin, GIT_TERMINAL_PROMPT=0, ssh in batch mode
    // except where the repository chose its own ssh command.
    for (const auto& c : f.runner.calls) {
        if (c.argv.size() < 2 || c.argv[1] != "pull") continue;
        CHECK(c.options.noStdin);
        auto has = [&](const std::string& k, const std::string& v) {
            return std::ranges::find(c.options.env, std::pair<std::string, std::string>{k, v}) != c.options.env.end();
        };
        CHECK(has("GIT_TERMINAL_PROMPT", "0"));
        const bool r2 = c.cwd.filename() == "r2";
        CHECK_EQ(has("GIT_SSH_COMMAND", "ssh -o BatchMode=yes"), !r2);
    }
}

TEST(cli_pull_jobs_options_and_config) {
    ParallelPullFixture f;
    // GIT_SSH_COMMAND (or GIT_SSH) set by the user: gitz leaves ssh alone.
    auto r = runCli({"pull", "--from", "../list.txt", "-j", "3", "--no-report"}, f.ws(), &f.http,
                    {{"GIT_SSH_COMMAND", "ssh -i mykey"}}, &f.runner);
    CHECK(contains(r.out, "up to 3 at a time"));
    for (const auto& c : f.runner.calls) {
        CHECK(c.argv.size() > 1 && c.argv[1] == "pull");  // no core.sshCommand lookups
        for (const auto& [k, v] : c.options.env) CHECK(k != "GIT_SSH_COMMAND");
    }

    // Above the cap: lowered to 12, with a message.
    r = runCli({"pull", "--from", "../list.txt", "--jobs", "50", "--no-report"}, f.ws(), &f.http, {}, &f.runner);
    CHECK(contains(r.err, "--jobs 50 is above the limit of 12"));
    CHECK(contains(r.out, "up to 12 at a time"));
    CHECK(f.maxRunning.load() <= 12);
    r = runCli({"pull", "--from", "../list.txt", "--jobs=99999999999999999999", "--no-report"}, f.ws(), &f.http, {},
               &f.runner);
    CHECK(contains(r.out, "up to 12 at a time"));

    for (const char* bad : {"0", "-1", "abc", "2x", "1.5", "+3"}) {
        CHECK_EQ(runCli({"pull", "--from", "../list.txt", "--jobs", bad}, f.ws(), &f.http, {}, &f.runner).code,
                 kExitUsage);
    }
    CHECK_EQ(runCli({"pull", "--jobs"}, f.ws(), &f.http, {}, &f.runner).code, kExitUsage);
    CHECK_EQ(runCli({"pull", "-j", "2", "--jobs", "2"}, f.ws(), &f.http, {}, &f.runner).code, kExitUsage);

    // The workspace setting, and --jobs overriding it.
    r = runCli({"config"}, f.ws(), &f.http);
    CHECK(contains(r.out, "pull-jobs    1"));
    r = runCli({"config", "pull-jobs", "6"}, f.ws(), &f.http);
    CHECK_EQ(r.out, std::string("pull-jobs = 6\n"));
    CHECK(contains(readFile(f.ws() / ".gitz" / "config.json"), "\"pull_jobs\": 6"));
    CHECK_EQ(runCli({"config", "pull-jobs"}, f.ws(), &f.http).out, std::string("6\n"));
    r = runCli({"pull", "--from", "../list.txt", "--no-report"}, f.ws(), &f.http, {}, &f.runner);
    CHECK(contains(r.out, "up to 6 at a time"));
    r = runCli({"pull", "--from", "../list.txt", "--no-report", "-j", "1"}, f.ws(), &f.http, {}, &f.runner);
    CHECK(contains(r.out, "Pulling r1 ..."));  // one at a time: today's output
    CHECK(!contains(r.out, "at a time"));
    CHECK(!contains(r.err, "ssh-agent"));  // prompts still work with one job
    r = runCli({"config", "pull-jobs", "40"}, f.ws(), &f.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.err, "pull-jobs 40 is above the limit of 12"));
    CHECK_EQ(r.out, std::string("pull-jobs = 12\n"));
    CHECK_EQ(runCli({"config", "pull-jobs", "none"}, f.ws(), &f.http).code, kExitUsage);
    CHECK_EQ(runCli({"config", "pull-jobs", "0"}, f.ws(), &f.http).code, kExitUsage);

    // A hand-edited config above the cap is lowered when used; a wrong type is an error.
    std::string cfg = readFile(f.ws() / ".gitz" / "config.json");
    cfg.replace(cfg.find("\"pull_jobs\": 12"), 15, "\"pull_jobs\": 30");
    std::ofstream(f.ws() / ".gitz" / "config.json", std::ios::binary) << cfg;
    r = runCli({"pull", "--from", "../list.txt", "--no-report"}, f.ws(), &f.http, {}, &f.runner);
    CHECK(contains(r.err, "above the limit of 12"));
    CHECK(contains(r.out, "up to 12 at a time"));
    cfg.replace(cfg.find("\"pull_jobs\": 30"), 15, "\"pull_jobs\": \"8\"");
    std::ofstream(f.ws() / ".gitz" / "config.json", std::ios::binary) << cfg;
    r = runCli({"config"}, f.ws(), &f.http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "pull_jobs must be a whole number"));
}

TEST(cli_pull_all_parallel) {
    TempDir tmp;
    for (const char* d : {"a/.git", "b/.git", "group/c/.git", "group/d/.git"}) fs::create_directories(tmp.path / "root" / d);
    FakeHttp http;
    FakeRunner runner;
    runner.handler = [](const std::vector<std::string>& argv,
                        const fs::path& cwd) -> std::expected<ProcessResult, std::string> {
        if (argv[1] == "config") return ProcessResult{1, ""};
        std::this_thread::sleep_for(std::chrono::milliseconds(cwd.filename() == "a" ? 60 : 5));
        return ProcessResult{0, "Already up to date.\n"};
    };
    auto r = runCli({"pull", "--all", "--dir", "root", "--jobs", "4"}, tmp.path, &http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "Pulling 4 repositories, up to 4 at a time"));
    // Names padded to one column (the longest is group/c).
    const auto a = r.out.find(" a       Already"), b = r.out.find(" b       Already"),
               c = r.out.find(" group/c Already"), d = r.out.find(" group/d Already");
    CHECK(a != std::string::npos && a < b && b < c && c < d && d != std::string::npos);
}

TEST(cli_pull_parallel_stops_when_git_is_missing) {
    ParallelPullFixture f;
    FakeRunner noGit;
    noGit.handler = [](const std::vector<std::string>&, const fs::path&) -> std::expected<ProcessResult, std::string> {
        return std::unexpected("'git' was not found on PATH");
    };
    auto r = runCli({"pull", "--from", "../list.txt", "--jobs", "4"}, f.ws(), &f.http, {}, &noGit);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "'git' was not found on PATH"));
}

TEST(cli_check_statuses_and_strict) {
    OctoWorkspace o;
    for (const char* d : {"alpha/.git", "beta/.git", "stray/.git", "notes"}) fs::create_directories(o.ws / "repos" / d);
    FakeRunner runner;
    runner.handler = [](const std::vector<std::string>&, const fs::path& cwd) -> std::expected<ProcessResult, std::string> {
        const auto name = cwd.filename().string();
        if (name == "alpha") return ProcessResult{0, "git@github.com-octo-alpha:octo/alpha.git\n"};
        if (name == "beta") return ProcessResult{0, "git@github.com:someone-else/beta.git\n"};
        if (name == "stray") return ProcessResult{2, "error: No such remote 'origin'\n"};
        return ProcessResult{1, ""};
    };
    auto r = runCli({"check"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "GitHub Clone Integrity Report"));
    CHECK(contains(r.out, "[OK]              alpha"));
    CHECK(contains(r.out, "[REMOTE_MISMATCH] beta  local remote is git@github.com:someone-else/beta.git"));
    CHECK(contains(r.out, "[MISSING]         old"));
    CHECK(contains(r.out, "[EXTRA] stray remote: (no origin remote)"));
    CHECK(!contains(r.out, "notes"));
    CHECK(contains(r.out, "Summary: 1 MISSING, 1 OK, 1 REMOTE_MISMATCH, 1 EXTRA"));
    CHECK(fs::is_regular_file(o.ws / ".gitz" / "reports" / "check.txt"));
    CHECK_EQ(runCli({"check", "--strict", "--no-report"}, o.ws, &o.http, {}, &runner).code, kExitError);
}

TEST(cli_local_lists_folders) {
    OctoWorkspace o;
    for (const char* d : {"zeta/.git", "Alpha", ".hidden"}) fs::create_directories(o.ws / "repos" / d);
    FakeRunner runner;
    runner.handler = [](const auto&, const auto&) -> std::expected<ProcessResult, std::string> {
        return ProcessResult{0, "git@github.com:octo/zeta.git\n"};
    };
    auto r = runCli({"local", "--output", "names.txt"}, o.ws, &o.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(r.out, std::string("Alpha\nzeta\n"));
    CHECK_EQ(readFile(o.ws / "names.txt"), std::string("Alpha\nzeta\n"));
    CHECK(contains(r.err, "2 folders"));
    r = runCli({"local", "--long"}, o.ws, &o.http, {}, &runner);
    CHECK(contains(r.out, "zeta   yes  git@github.com:octo/zeta.git"));
    CHECK(contains(r.out, "Alpha  no   -"));
}

// Fake ssh-keygen: writes the two key files it was asked for.
FakeRunner keygenRunner() {
    FakeRunner runner;
    runner.handler = [](const std::vector<std::string>& argv, const fs::path&) -> std::expected<ProcessResult, std::string> {
        if (argv.empty() || argv[0] != "ssh-keygen") return std::unexpected("unexpected program " + argv[0]);
        auto f = std::ranges::find(argv, std::string("-f"));
        if (f == argv.end() || f + 1 == argv.end()) return ProcessResult{1, "no -f"};
        const fs::path key = utf8ToPath(*(f + 1));
        std::ofstream(key) << "PRIVATE\n";
        fs::path pub = key;
        pub += ".pub";
        std::ofstream(pub) << "ssh-ed25519 AAAAfakekey gitz deploy key\n";
        return ProcessResult{0, ""};
    };
    return runner;
}

TEST(cli_deploy_key_flow) {
    OctoWorkspace o;
    HttpResponse created;
    created.status = 201;
    created.body = R"({"id":5,"title":"gitz@testbox","read_only":true})";
    o.http.routes["POST " + kApi + "/repos/octo/tool/keys"] = created;
    o.http.routes[kApi + "/meta"] = ok(R"({"ssh_keys":["ssh-ed25519 AAAAhost1","ssh-rsa AAAAhost2"]})");
    const fs::path home = o.tmp.path / "home";
    std::map<std::string, std::string> env = {{"HOME", pathToUtf8(home)}, {"GITHUB_TOKEN", "t0ken"}};

    // Dry run: nothing created, nothing sent.
    FakeRunner runner = keygenRunner();
    auto r = runCli({"deploy-key", "tool", "--dry-run"}, o.ws, &o.http, env, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "Dry run"));
    CHECK(contains(r.out, "gitz-deploy-octo-tool"));
    CHECK(runner.calls.empty());
    CHECK(!fs::exists(home));

    // Without a token it stops before making anything.
    r = runCli({"deploy-key", "octo/tool"}, o.ws, &o.http, {{"HOME", pathToUtf8(home)}}, &runner);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "needs a GitHub token"));
    CHECK(runner.calls.empty());

    r = runCli({"deploy-key", "octo/tool"}, o.ws, &o.http, env, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(runner.calls.size(), std::size_t{1});
    if (!runner.calls.empty()) {
        CHECK(contains(runner.calls[0].argv[3], "ed25519"));
        CHECK(std::ranges::find(runner.calls[0].argv, std::string("-N")) != runner.calls[0].argv.end());
    }
    std::string posted = "{}";
    for (std::size_t i = 0; i < o.http.requestedMethods.size(); ++i) {
        if (o.http.requestedMethods[i] == "POST") posted = o.http.requestedBodies[i];
    }
    const auto body = nlohmann::json::parse(posted);
    CHECK_EQ(body.value("title", std::string{}), std::string("gitz@testbox"));
    CHECK_EQ(body.value("key", std::string{}), std::string("ssh-ed25519 AAAAfakekey gitz deploy key"));
    CHECK(body.value("read_only", false));
    const std::string config = readFile(home / ".ssh" / "config");
    CHECK(contains(config, "Host github.com-octo-tool\n  HostName github.com"));
    CHECK(contains(config, "gitz-deploy-octo-tool"));
    const std::string known = readFile(home / ".ssh" / "known_hosts");
    CHECK_EQ(known, std::string("github.com ssh-ed25519 AAAAhost1\ngithub.com ssh-rsa AAAAhost2\n"));
    CHECK(contains(r.out, "git clone git@github.com-octo-tool:octo/tool.git"));
#ifndef _WIN32
    CHECK((fs::status(home / ".ssh" / "config").permissions() & fs::perms::group_all) == fs::perms::none);
#endif

    // Running it again reuses the key and does not duplicate config lines.
    runner.calls.clear();
    r = runCli({"deploy-key", "octo/tool", "--write"}, o.ws, &o.http, env, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(runner.calls.empty());
    CHECK(contains(r.out, "exists, reused"));
    CHECK(contains(r.out, "already has Host"));
    CHECK(contains(r.out, "already has github.com's keys"));
    CHECK_EQ(readFile(home / ".ssh" / "config"), config);
    CHECK_EQ(readFile(home / ".ssh" / "known_hosts"), known);
    bool sawWrite = false;
    for (const auto& b : o.http.requestedBodies) {
        if (contains(b, "\"read_only\":false")) sawWrite = true;
    }
    CHECK(sawWrite);

    // When the repository already has this key, nothing is posted again.
    o.http.routes[kApi + "/repos/octo/tool/keys?per_page=100"] =
        ok(R"([{"id":5,"title":"gitz@testbox","key":"ssh-ed25519 AAAAfakekey","read_only":true}])");
    const auto posts = std::ranges::count(o.http.requestedMethods, std::string("POST"));
    r = runCli({"deploy-key", "octo/tool", "--write"}, o.ws, &o.http, env, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "already has this key"));
    CHECK(contains(r.err, "cannot change that"));
    CHECK_EQ(std::ranges::count(o.http.requestedMethods, std::string("POST")), posts);

    // GitHub refuses: the error is shown and the ssh config is not touched.
    o.http.routes.erase("POST " + kApi + "/repos/octo/tool/keys");
    r = runCli({"deploy-key", "octo/other", "--ssh-config", "cfg"}, o.ws, &o.http, env, &runner);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "Administration"));
    CHECK(!fs::exists(o.ws / "cfg"));

    CHECK_EQ(runCli({"deploy-key"}, o.ws, &o.http, env, &runner).code, kExitUsage);
    CHECK_EQ(runCli({"deploy-key", "octo/../x"}, o.ws, &o.http, env, &runner).code, kExitUsage);
    CHECK_EQ(runCli({"deploy-key", "octo/tool", "--type", "dsa"}, o.ws, &o.http, env, &runner).code, kExitUsage);
}

// ---------------------------------------------------- real git, local only --

bool haveGit() {
    auto runner = makeDefaultProcessRunner();
    auto r = runner->run({"git", "--version"}, fs::current_path());
    return r && r->exitCode == 0;
}

// Runs git and returns its output; records a failure when it does not exit 0.
std::string git(const fs::path& cwd, std::vector<std::string> args) {
    auto runner = makeDefaultProcessRunner();
    args.insert(args.begin(), "git");
    auto r = runner->run(args, cwd);
    if (!r || r->exitCode != 0) {
        testFailed(__FILE__, __LINE__, "git " + args[1] + " failed: " + (r ? r->output : r.error()));
        return {};
    }
    return r->output;
}

// Throwaway "remote" repositories: bare repos under <tmp>/remote, reachable
// as https://github.test/octo/NAME.git through a url.insteadOf rule in a
// private git config, so nothing leaves this machine.
struct LocalRemotes {
    TempDir tmp;
    fs::path remote, work;
    explicit LocalRemotes(const std::vector<std::string>& names) {
        remote = tmp.path / "remote";
        work = tmp.path / "seed";
        fs::create_directories(remote);
        const fs::path cfg = tmp.path / "gitconfig";
        std::ofstream(cfg) << "[url \"" << pathToUtf8(remote).c_str() << "/\"]\n\tinsteadOf = https://github.test/octo/\n"
                           << "[user]\n\tname = Test\n\temail = test@example.invalid\n"
                           << "[init]\n\tdefaultBranch = main\n[pull]\n\trebase = false\n";
#ifndef _WIN32
        setenv("GIT_CONFIG_GLOBAL", pathToUtf8(cfg).c_str(), 1);
        setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
#endif
        for (const auto& n : names) {
            git(remote, {"init", "--bare", "-q", n + ".git"});
            const fs::path seed = work / n;
            fs::create_directories(seed);
            git(seed, {"init", "-q"});
            std::ofstream(seed / "shared.txt") << "v1\n";
            git(seed, {"add", "."});
            git(seed, {"commit", "-q", "-m", "first"});
            git(seed, {"push", "-q", pathToUtf8(remote / (n + ".git")), "HEAD:main"});
        }
    }
    void pushChange(const std::string& name, const std::string& text) {
        const fs::path seed = work / name;
        std::ofstream(seed / "shared.txt") << text;
        git(seed, {"commit", "-q", "-am", "change"});
        git(seed, {"push", "-q", pathToUtf8(remote / (name + ".git")), "HEAD:main"});
    }
    ~LocalRemotes() {
#ifndef _WIN32
        unsetenv("GIT_CONFIG_GLOBAL");
        unsetenv("GIT_CONFIG_NOSYSTEM");
#endif
    }
};

TEST(git_clone_pull_check_end_to_end) {
#ifdef _WIN32
    std::cout << "  (skipped on Windows)\n";
    return;
#else
    if (!haveGit()) {
        std::cout << "  (git not installed, skipped)\n";
        return;
    }
    LocalRemotes remotes({"alpha", "beta", "gamma"});
    const fs::path base = remotes.tmp.path;
    std::ofstream(base / "list.txt") << "public  https://github.test/octo/alpha.git\n"
                                        "private https://github.test/octo/beta.git\n"
                                        "https://github.test/octo/gamma.git\n";
    FakeHttp http;  // no network: every command works from list.txt
    runCli({"init", "ws"}, base, &http);
    const fs::path ws = base / "ws";

    auto r = runCli({"clone", "--from", "../list.txt"}, ws, &http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "Cloned 3 repositories, 0 failed"));
    CHECK(fs::is_regular_file(ws / "repos" / "beta" / "shared.txt"));
    r = runCli({"clone", "--from", "../list.txt"}, ws, &http);
    CHECK(contains(r.out, "Cloned 0 repositories, 0 failed (3 already present)"));

    // A new commit upstream, a conflicting local edit in beta, gamma removed.
    remotes.pushChange("alpha", "v2\n");
    remotes.pushChange("beta", "v2\n");
    std::ofstream(ws / "repos" / "beta" / "shared.txt") << "local edit\n";
    fs::remove_all(ws / "repos" / "gamma");
    r = runCli({"pull", "--from", "../list.txt"}, ws, &http);
    CHECK_EQ(r.code, kExitError);
    const std::string report = readFile(ws / ".gitz" / "reports" / "pull.txt");
    CHECK(contains(report, "[OK]      alpha"));
    CHECK(contains(report, "Fast-forward"));
    CHECK(contains(report, "[FAILED]  beta"));
    CHECK(contains(report, "local changes"));
    CHECK(contains(report, "[MISSING] gamma"));
    CHECK_EQ(readFile(ws / "repos" / "alpha" / "shared.txt"), std::string("v2\n"));
    // On screen: git's real messages, shortened.
    CHECK(contains(r.out, "alpha Fast-forward, 1 file changed"));
    CHECK(contains(r.out, "Uncommitted changes would be overwritten: shared.txt\n"));
    CHECK(contains(r.out, "Failed (1):\n  beta"));

    // The same pull four at a time gives the same rows in the same order.
    remotes.pushChange("alpha", "v2b\n");
    r = runCli({"pull", "--from", "../list.txt", "--jobs", "4"}, ws, &http);
    CHECK_EQ(r.code, kExitError);
    const std::string parallelReport = readFile(ws / ".gitz" / "reports" / "pull.txt");
    CHECK(contains(parallelReport, "Jobs: 4 at a time"));
    CHECK(contains(parallelReport, "[OK]      alpha"));
    CHECK(contains(parallelReport, "[FAILED]  beta"));
    CHECK(contains(parallelReport, "[MISSING] gamma"));
    CHECK(parallelReport.find("alpha") < parallelReport.find("] beta"));
    CHECK_EQ(readFile(ws / "repos" / "alpha" / "shared.txt"), std::string("v2b\n"));

    // check: OK, MISSING, REMOTE_MISMATCH, NOT_A_GIT_REPO, EXTRA.
    // (Still under the insteadOf prefix, so nothing ever tries the network.)
    git(ws / "repos" / "beta", {"remote", "set-url", "origin", "https://github.test/octo/renamed.git"});
    fs::create_directories(ws / "repos" / "gamma");  // plain folder
    git(ws / "repos", {"clone", "-q", "https://github.test/octo/alpha.git", "stray"});
    r = runCli({"check", "--from", "../list.txt", "--strict"}, ws, &http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.out, "[OK]              alpha https://github.test/octo/alpha.git"));
    CHECK(contains(r.out, "[REMOTE_MISMATCH] beta"));
    CHECK(contains(r.out, "[NOT_A_GIT_REPO]  gamma"));
    CHECK(contains(r.out, "[EXTRA] stray remote: https://github.test/octo/alpha.git"));

    // pull --all walks every repository, without a list.
    remotes.pushChange("alpha", "v3\n");
    r = runCli({"pull", "--all", "--no-report"}, ws, &http);
    CHECK(contains(r.out, "[OK]") && contains(r.out, "stray"));
    CHECK_EQ(readFile(ws / "repos" / "alpha" / "shared.txt"), std::string("v3\n"));
    CHECK_EQ(readFile(ws / "repos" / "stray" / "shared.txt"), std::string("v3\n"));
#endif
}

// ------------------------------------------------------------- visibility --

TEST(visibility_filter_parse_and_match) {
    CHECK(parseVisibility("all") == VisibilityFilter::All);
    CHECK(parseVisibility("Public") == VisibilityFilter::Public);
    CHECK(parseVisibility("PRIVATE") == VisibilityFilter::Private);
    CHECK(!parseVisibility("both").has_value());
    CHECK(!parseVisibility("").has_value());
    CHECK_EQ(std::string(visibilityName(VisibilityFilter::Private)), std::string("private"));

    Repo pub, priv, internal, unknown;
    pub.visibility = "public";
    priv.visibility = "private";
    priv.isPrivate = true;
    internal.visibility = "internal";
    internal.isPrivate = true;
    CHECK(matchesVisibility(pub, VisibilityFilter::Public) == std::optional<bool>(true));
    CHECK(matchesVisibility(pub, VisibilityFilter::Private) == std::optional<bool>(false));
    CHECK(matchesVisibility(priv, VisibilityFilter::Private) == std::optional<bool>(true));
    CHECK(matchesVisibility(priv, VisibilityFilter::Public) == std::optional<bool>(false));
    CHECK(matchesVisibility(internal, VisibilityFilter::Private) == std::optional<bool>(true));
    CHECK(matchesVisibility(internal, VisibilityFilter::Public) == std::optional<bool>(false));
    CHECK(!matchesVisibility(unknown, VisibilityFilter::Private).has_value());
    CHECK(matchesVisibility(unknown, VisibilityFilter::All) == std::optional<bool>(true));
}

// A workspace for your own account "octo": a token sees "secret" (private)
// and "open" (public).
struct SelfWorkspace {
    TempDir tmp;
    FakeHttp http;
    fs::path ws;
    std::map<std::string, std::string> token{{"GITHUB_TOKEN", "t"}};
    SelfWorkspace() {
        ws = tmp.path / "ws";
        http.routes[kApi + "/users/octo"] = ok(userJson("octo"));
        http.routes[kApi + "/user"] = ok(userJson("octo"));
        http.routes[kApi + "/user/repos?affiliation=owner&sort=full_name&per_page=100"] =
            ok(array({repoJson("octo", "secret", true), repoJson("octo", "open")}));
        http.routes[kApi + "/users/octo/repos?type=owner&sort=full_name&per_page=100"] =
            ok(array({repoJson("octo", "open")}));
        runCli({"init", "ws", "--owner", "octo"}, tmp.path, &http);
    }
};

TEST(cli_config_visibility) {
    SelfWorkspace s;
    auto r = runCli({"config"}, s.ws, &s.http);
    CHECK(contains(r.out, "visibility   all"));
    CHECK_EQ(runCli({"config", "visibility"}, s.ws, &s.http).out, std::string("all\n"));
    r = runCli({"config", "visibility", "PRIVATE"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(r.out, std::string("visibility = private\n"));
    const auto cfg = nlohmann::json::parse(readFile(s.ws / ".gitz" / "config.json"));
    CHECK_EQ(cfg["github"]["visibility"].get<std::string>(), std::string("private"));
    r = runCli({"config", "visibility", "both"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "all, public or private"));
    CHECK_EQ(runCli({"config", "visibility"}, s.ws, &s.http).out, std::string("private\n"));

    // A hand-edited config with a wrong value stops list with a clear message.
    auto edited = cfg;
    edited["github"]["visibility"] = "secret-only";
    std::ofstream(s.ws / ".gitz" / "config.json") << edited.dump(2);
    r = runCli({"list"}, s.ws, &s.http, s.token);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "gitz config visibility all"));
}

TEST(cli_list_visibility_filters_and_saves) {
    SelfWorkspace s;
    auto r = runCli({"list"}, s.ws, &s.http, s.token);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "secret") && contains(r.out, "open"));

    r = runCli({"list", "--visibility", "private"}, s.ws, &s.http, s.token);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "secret"));
    CHECK(!contains(r.out, "open "));
    CHECK(contains(r.out, "showing private repositories only"));
    CHECK(contains(r.out, "1 repositories: 0 public, 1 private"));
    CHECK(contains(r.out, "(1 hidden by filters)"));

    // The workspace setting, overridden by --visibility.
    runCli({"config", "visibility", "public"}, s.ws, &s.http);
    r = runCli({"list", "--json"}, s.ws, &s.http, s.token);
    const auto j = nlohmann::json::parse(r.out, nullptr, false);
    CHECK(j.is_array() && j.size() == 1 && j[0]["name"] == "open");
    r = runCli({"list", "--visibility", "all"}, s.ws, &s.http, s.token);
    CHECK(contains(r.out, "secret") && contains(r.out, "open"));
    CHECK_EQ(runCli({"list", "--visibility", "everything"}, s.ws, &s.http, s.token).code, kExitUsage);

    // --save keeps what was shown and says which visibility it holds.
    r = runCli({"list", "--save"}, s.ws, &s.http, s.token);
    CHECK_EQ(r.code, kExitOk);
    const auto saved = nlohmann::json::parse(readFile(s.ws / ".gitz" / "cache" / "octo.json"));
    CHECK_EQ(saved["visibility"].get<std::string>(), std::string("public"));
    CHECK_EQ(saved["includes_private"].get<bool>(), false);
    CHECK_EQ(saved["repos"].size(), std::size_t{1});
    r = runCli({"list", "--save", "--visibility", "private"}, s.ws, &s.http, s.token);
    const auto saved2 = nlohmann::json::parse(readFile(s.ws / ".gitz" / "cache" / "octo.json"));
    CHECK_EQ(saved2["visibility"].get<std::string>(), std::string("private"));
    CHECK_EQ(saved2["includes_private"].get<bool>(), true);
}

TEST(cli_visibility_private_needs_private_access) {
    SelfWorkspace s;
    // No token: stop before calling GitHub instead of listing public repositories.
    auto r = runCli({"list", "--visibility", "private"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "visibility private needs a GitHub token"));
    CHECK(s.http.requestedUrls.empty());
    r = runCli({"list", "--visibility", "private", "--no-token"}, s.ws, &s.http, s.token);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "--no-token does not go with visibility private"));
    CHECK(s.http.requestedUrls.empty());

    // Public only works without a token.
    r = runCli({"list", "--visibility", "public"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "open"));

    // Another user's account: GitHub never shows its private repositories.
    FakeHttp other;
    other.routes[kApi + "/users/octo"] = ok(userJson("octo"));
    other.routes[kApi + "/user"] = ok(userJson("someone-else"));
    other.routes[kApi + "/users/octo/repos?type=owner&sort=full_name&per_page=100"] = ok(array({repoJson("octo", "open")}));
    r = runCli({"list", "--visibility", "private"}, s.ws, &other, s.token);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "another user's"));
    // ... and clone does not save that list either.
    r = runCli({"clone", "--dry-run", "--visibility", "private"}, s.ws, &other, s.token);
    CHECK_EQ(r.code, kExitError);
    CHECK(!fs::exists(s.ws / ".gitz" / "cache" / "octo.json"));

    // An organization with a token can have private repositories.
    FakeHttp org;
    org.routes[kApi + "/users/acme"] = ok(userJson("acme", "Organization"));
    org.routes[kApi + "/orgs/acme/repos?type=all&sort=full_name&per_page=100"] =
        ok(array({repoJson("acme", "tool", true), repoJson("acme", "site")}));
    r = runCli({"list", "acme", "--visibility", "private"}, s.ws, &org, s.token);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "tool"));
    CHECK(!contains(r.out, "site"));
}

TEST(cli_sync_visibility_and_saved_list) {
    SelfWorkspace s;
    FakeRunner runner;
    // The first fetch saves the whole list; the filter applies when it is used.
    auto r = runCli({"clone", "--dry-run", "--visibility", "private"}, s.ws, &s.http, s.token, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "[WOULD_CLONE] secret"));
    CHECK(!contains(r.out, "open"));
    CHECK(contains(r.out, "1 hidden by filters"));
    auto saved = nlohmann::json::parse(readFile(s.ws / ".gitz" / "cache" / "octo.json"));
    CHECK_EQ(saved["visibility"].get<std::string>(), std::string("all"));
    CHECK_EQ(saved["repos"].size(), std::size_t{2});

    // Switching the setting uses the saved list: no GitHub calls.
    const auto before = s.http.requestedUrls.size();
    runCli({"config", "visibility", "public"}, s.ws, &s.http);
    r = runCli({"clone", "--dry-run"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(s.http.requestedUrls.size(), before);
    CHECK(contains(r.out, "saved list"));
    CHECK(contains(r.out, "[WOULD_CLONE] open"));
    CHECK(!contains(r.out, "secret"));

    // A list saved with public only does not hold the private ones: fetch again.
    r = runCli({"list", "--save"}, s.ws, &s.http, s.token);
    runCli({"config", "visibility", "all"}, s.ws, &s.http);
    r = runCli({"check"}, s.ws, &s.http, s.token, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.err, "holds public repositories only; fetching it again for visibility all"));
    CHECK(contains(r.out, "secret") && contains(r.out, "open"));
    saved = nlohmann::json::parse(readFile(s.ws / ".gitz" / "cache" / "octo.json"));
    CHECK_EQ(saved["visibility"].get<std::string>(), std::string("all"));

    // A list fetched without a token has no private repositories; private then
    // needs a fresh fetch, which needs a token. (--force: without it, the
    // fetch would not replace the saved list that has private repositories.)
    r = runCli({"pull", "--refresh", "--no-report"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitError);
    r = runCli({"pull", "--refresh", "--force", "--no-report"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    saved = nlohmann::json::parse(readFile(s.ws / ".gitz" / "cache" / "octo.json"));
    CHECK_EQ(saved["includes_private"].get<bool>(), false);
    r = runCli({"pull", "--visibility", "private", "--no-report"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "has no private repositories"));
    CHECK(contains(r.err, "needs a GitHub token"));
    r = runCli({"pull", "--visibility", "private", "--no-report"}, s.ws, &s.http, s.token, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "secret"));

    // pull --all does not use a list, so no visibility (and nothing to --force).
    CHECK_EQ(runCli({"pull", "--all", "--visibility", "public"}, s.ws, &s.http, {}, &runner).code, kExitUsage);
    CHECK_EQ(runCli({"pull", "--all", "--force"}, s.ws, &s.http, {}, &runner).code, kExitUsage);
    runCli({"config", "visibility", "private"}, s.ws, &s.http);
    r = runCli({"pull", "--all", "--no-report"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.err, "does not apply"));
}

// A FakeRunner that answers "gh auth token" like the GitHub CLI.
FakeRunner ghRunner(int exitCode, std::string output) {
    FakeRunner runner;
    runner.handler = [exitCode, output](const std::vector<std::string>& argv,
                                        const fs::path&) -> std::expected<ProcessResult, std::string> {
        if (!argv.empty() && argv[0] == "gh") return ProcessResult{exitCode, output};
        return ProcessResult{0, ""};
    };
    return runner;
}

std::size_t ghCalls(const FakeRunner& runner) {
    return static_cast<std::size_t>(
        std::ranges::count_if(runner.calls, [](const FakeRunner::Call& c) { return c.argv.at(0) == "gh"; }));
}

bool sentBearer(const FakeHttp& http, const std::string& token) {
    for (const auto& headers : http.requestedHeaders) {
        for (const auto& h : headers) {
            if (h.name == "Authorization" && h.value == "Bearer " + token) return true;
        }
    }
    return false;
}

TEST(cli_config_token_source) {
    SelfWorkspace s;
    auto r = runCli({"config"}, s.ws, &s.http);
    CHECK(contains(r.out, "token-source env"));
    CHECK_EQ(runCli({"config", "token-source"}, s.ws, &s.http).out, std::string("env\n"));
    r = runCli({"config", "token-source", "GH"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(r.out, std::string("token-source = gh\n"));
    const auto cfg = nlohmann::json::parse(readFile(s.ws / ".gitz" / "config.json"));
    CHECK_EQ(cfg["github"]["token_source"].get<std::string>(), std::string("gh"));
    r = runCli({"config", "token-source", "file"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitUsage);
    CHECK(contains(r.err, "env or gh"));
    CHECK_EQ(runCli({"config", "token-source"}, s.ws, &s.http).out, std::string("gh\n"));

    // A hand-edited wrong value stops list with a clear message.
    auto edited = cfg;
    edited["github"]["token_source"] = "keychain";
    std::ofstream(s.ws / ".gitz" / "config.json") << edited.dump(2);
    r = runCli({"list"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "gitz config token-source env"));

    // Configs written before the setting existed read as env.
    edited["github"].erase("token_source");
    std::ofstream(s.ws / ".gitz" / "config.json") << edited.dump(2);
    CHECK_EQ(runCli({"config", "token-source"}, s.ws, &s.http).out, std::string("env\n"));
}

TEST(cli_token_source_gh) {
    SelfWorkspace s;
    runCli({"config", "token-source", "gh"}, s.ws, &s.http);
    auto runner = ghRunner(0, "gho_fromgh123\r\n");

    // No variable set: gitz asks gh, for the workspace's host, without a keyboard.
    auto r = runCli({"list"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "token from gh, your own account, includes private"));
    CHECK(contains(r.out, "secret"));
    CHECK(sentBearer(s.http, "gho_fromgh123"));
    CHECK(!contains(r.out + r.err, "gho_fromgh123"));  // the token is never printed
    CHECK_EQ(ghCalls(runner), std::size_t{1});
    if (!runner.calls.empty()) {
        const auto& call = runner.calls.front();
        CHECK(call.argv == std::vector<std::string>({"gh", "auth", "token", "--hostname", "github.com"}));
        CHECK(call.options.noStdin);
        CHECK(call.options.discardStderr);
    }

    // A variable still wins, and --no-token turns tokens off: gh is not asked.
    r = runCli({"list"}, s.ws, &s.http, s.token, &runner);
    CHECK(contains(r.out, "token from GITHUB_TOKEN"));
    r = runCli({"list", "--no-token"}, s.ws, &s.http, {}, &runner);
    CHECK(contains(r.out, "no token, public repositories only"));
    CHECK_EQ(ghCalls(runner), std::size_t{1});

    // Saving and then pulling from the saved list: no GitHub call, so no gh call.
    r = runCli({"list", "--save"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(nlohmann::json::parse(readFile(s.ws / ".gitz" / "cache" / "octo.json"))["includes_private"].get<bool>(),
             true);
    const auto before = ghCalls(runner);
    r = runCli({"pull", "--ff-only", "--no-report"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(ghCalls(runner), before);
    // ... and --refresh asks gh again, so private repositories stay in the list.
    r = runCli({"clone", "--dry-run", "--refresh"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "secret"));
    CHECK_EQ(ghCalls(runner), before + 1);

    // GitHub Enterprise: gh is asked for that host.
    runCli({"config", "api-url", "https://ghe.example.com/api/v3"}, s.ws, &s.http);
    FakeHttp ghe;
    runCli({"list"}, s.ws, &ghe, {}, &runner);
    CHECK(runner.calls.back().argv == std::vector<std::string>({"gh", "auth", "token", "--hostname", "ghe.example.com"}));
}

TEST(cli_token_source_gh_failures) {
    SelfWorkspace s;
    runCli({"config", "token-source", "gh"}, s.ws, &s.http);

    // Not signed in: stop, never fall back to an anonymous public-only list.
    auto notSignedIn = ghRunner(1, "");
    auto r = runCli({"list"}, s.ws, &s.http, {}, &notSignedIn);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "no token for github.com"));
    CHECK(contains(r.err, "gh auth login --hostname github.com"));
    CHECK(s.http.requestedUrls.empty());
    r = runCli({"clone", "--dry-run"}, s.ws, &s.http, {}, &notSignedIn);
    CHECK_EQ(r.code, kExitError);
    CHECK(!fs::exists(s.ws / ".gitz" / "cache" / "octo.json"));

    // gh not installed.
    FakeRunner missing;
    missing.handler = [](const std::vector<std::string>& argv,
                         const fs::path&) -> std::expected<ProcessResult, std::string> {
        return std::unexpected("'" + argv[0] + "' was not found on PATH");
    };
    r = runCli({"list"}, s.ws, &s.http, {}, &missing);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "cannot run the GitHub CLI"));
    CHECK(contains(r.err, "https://cli.github.com"));
    CHECK(s.http.requestedUrls.empty());

    // Output that is not one token (two words, or nothing) is refused, and not shown.
    auto odd = ghRunner(0, "some message here\n");
    r = runCli({"list"}, s.ws, &s.http, {}, &odd);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "did not print a token"));
    CHECK(!contains(r.err, "some message"));
    auto empty = ghRunner(0, "\n");
    CHECK_EQ(runCli({"list"}, s.ws, &s.http, {}, &empty).code, kExitError);

    // visibility private with token-source env: the hint names token-source gh.
    runCli({"config", "token-source", "env"}, s.ws, &s.http);
    r = runCli({"list", "--visibility", "private"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "gitz config token-source gh"));
}

TEST(cli_deploy_key_token_source_gh) {
    SelfWorkspace s;
    runCli({"config", "token-source", "gh"}, s.ws, &s.http);
    auto runner = ghRunner(1, "");
    // A dry run does not ask gh; it says the real run will.
    auto r = runCli({"deploy-key", "tool", "--dry-run", "--key", "k", "--no-ssh-config"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "takes the token from the GitHub CLI"));
    CHECK_EQ(ghCalls(runner), std::size_t{0});
    // The real run asks gh, and stops when gh has no token.
    r = runCli({"deploy-key", "tool", "--key", "k", "--no-ssh-config"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "gh auth login"));
    CHECK_EQ(ghCalls(runner), std::size_t{1});
}

TEST(cli_saved_list_guard) {
    SelfWorkspace s;
    FakeRunner runner;
    const fs::path cache = s.ws / ".gitz" / "cache" / "octo.json";
    auto savedRepos = [&] { return nlohmann::json::parse(readFile(cache))["repos"].size(); };
    auto r = runCli({"list", "--save"}, s.ws, &s.http, s.token);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(savedRepos(), std::size_t{2});
    const std::string original = readFile(cache);

    // No token: list --save stops, explains, and leaves the saved list as it was.
    r = runCli({"list", "--save"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "has private repositories, but the list just fetched from GitHub has none"));
    CHECK(contains(r.err, "no GitHub token was found"));
    CHECK(contains(r.err, "gitz config token-source gh"));
    CHECK(contains(r.err, "--force"));
    CHECK_EQ(readFile(cache), original);
    CHECK(!contains(r.out, "Saved"));

    // The same for --refresh on clone, pull and check, and for --no-token.
    for (const std::string cmd : {"clone", "pull", "check"}) {
        const std::string extra = cmd == "clone" ? "--dry-run" : "--no-report";
        r = runCli({cmd, "--refresh", extra}, s.ws, &s.http, {}, &runner);
        CHECK_EQ(r.code, kExitError);
        CHECK(contains(r.err, "It was not saved"));
        CHECK_EQ(readFile(cache), original);
    }
    r = runCli({"check", "--refresh", "--no-token", "--no-report"}, s.ws, &s.http, s.token, &runner);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "--no-token was given"));
    CHECK(contains(r.err, "run it without --no-token"));

    // A token of another account sees only public repositories: also stopped.
    FakeHttp other;
    other.routes[kApi + "/users/octo"] = ok(userJson("octo"));
    other.routes[kApi + "/user"] = ok(userJson("someone-else"));
    other.routes[kApi + "/users/octo/repos?type=owner&sort=full_name&per_page=100"] = ok(array({repoJson("octo", "open")}));
    r = runCli({"list", "--save"}, s.ws, &other, s.token);
    CHECK_EQ(r.code, kExitError);
    CHECK(contains(r.err, "the token is not octo's"));
    CHECK_EQ(readFile(cache), original);

    // visibility public wants public repositories only: the run goes on with the
    // fetched list and keeps the saved one; list --save public is a choice.
    r = runCli({"clone", "--dry-run", "--refresh", "--visibility", "public"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.err, "the saved list was kept"));
    CHECK(contains(r.out, "[WOULD_CLONE] open"));
    CHECK_EQ(readFile(cache), original);

    // With a token nothing is lost, so nothing stops.
    r = runCli({"pull", "--refresh", "--no-report"}, s.ws, &s.http, s.token, &runner);
    CHECK_EQ(r.code, kExitOk);

    // --force replaces it anyway.
    r = runCli({"list", "--save", "--force"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(savedRepos(), std::size_t{1});
    CHECK_EQ(nlohmann::json::parse(readFile(cache))["includes_private"].get<bool>(), false);
    CHECK_EQ(runCli({"list", "--force"}, s.ws, &s.http).code, kExitUsage);  // only with --save
    // A list without private repositories has nothing to lose.
    r = runCli({"list", "--save"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitOk);

    // A list saved by gitz 1.1.0 (no "visibility" field) counts as all, and its
    // includes_private is what the guard reads.
    auto old = nlohmann::json::parse(original);
    old.erase("visibility");
    std::ofstream(cache, std::ios::binary | std::ios::trunc) << old.dump(2);
    const std::string oldText = readFile(cache);
    r = runCli({"clone", "--dry-run"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);  // uses the saved list, no fetch
    CHECK(contains(r.out, "saved list"));
    r = runCli({"list", "--save"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitError);
    CHECK_EQ(readFile(cache), oldText);
    // list --save public, chosen on purpose, replaces it without a stop.
    r = runCli({"list", "--save", "--visibility", "public"}, s.ws, &s.http);
    CHECK_EQ(r.code, kExitOk);
    CHECK_EQ(nlohmann::json::parse(readFile(cache))["visibility"].get<std::string>(), std::string("public"));

    // No saved list: nothing to protect.
    fs::remove(cache);
    r = runCli({"clone", "--dry-run"}, s.ws, &s.http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(fs::exists(cache));
}

TEST(cli_visibility_with_list_file) {
    TempDir tmp;
    FakeHttp http;
    FakeRunner runner;
    std::ofstream(tmp.path / "list.txt") << "public  git@github.com:octo/open.git\n"
                                            "private git@github.com:octo/secret.git\n"
                                            "git@github.com:octo/plain.git\n";
    auto r = runCli({"clone", "--from", "list.txt", "--dir", "out", "--dry-run", "--visibility", "private"}, tmp.path,
                    &http, {}, &runner);
    CHECK_EQ(r.code, kExitOk);
    CHECK(contains(r.out, "secret") && contains(r.out, "plain"));
    CHECK(!contains(r.out, "] open"));
    CHECK(contains(r.err, "1 entries of the list are plain URLs"));
    r = runCli({"clone", "--from", "list.txt", "--dir", "out", "--dry-run", "--visibility", "public"}, tmp.path, &http,
               {}, &runner);
    CHECK(contains(r.out, "] open") && !contains(r.out, "secret"));
    r = runCli({"clone", "--from", "list.txt", "--dir", "out", "--dry-run"}, tmp.path, &http, {}, &runner);
    CHECK(!contains(r.err, "plain URLs"));
    CHECK(http.requestedUrls.empty());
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
