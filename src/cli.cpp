#include "cli.h"

#include "github.h"
#include "utf8.h"
#include "workspace.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <format>
#include <ostream>
#include <span>

namespace fs = std::filesystem;

namespace gitz {
namespace {

constexpr const char* kUsage = R"(gitz - manage a workspace of git repositories

Usage:
  gitz init [DIR] [options]       Create a gitz workspace in DIR (default: current directory)
      --owner NAME                  Default GitHub user or organization for this workspace
      --name NAME                   Workspace name (default: directory name)
      --repos-dir DIR               Where clones will go, relative to the workspace (default: repos)
      --api-url URL                 GitHub API URL (default: https://api.github.com)

  gitz list [ACCOUNT] [options]   List every repository of a GitHub user or organization
      ACCOUNT                       Defaults to the workspace's --owner
      --json                        Print JSON instead of a table
      --no-forks                    Hide forked repositories
      --no-archived                 Hide archived repositories
      --save                        Also save the list into the workspace (.gitz/cache/ACCOUNT.json)
      --no-token                    Ignore GITHUB_TOKEN and call the API anonymously
      --api-url URL                 GitHub API URL (default: workspace setting or api.github.com)

Global options:
  -C DIR                          Run as if gitz was started in DIR
  -h, --help                      Show this help
  --version                       Show the version

Which workspace: gitz uses the workspace that contains the current folder (or -C DIR).
When there is none, it uses the folder in GITZ_WORKSPACE, if that variable is set.

Token (optional): set GITZ_GITHUB_TOKEN, GITHUB_TOKEN or GH_TOKEN (first one found wins).
Without a token only public repositories are listed, at most 60 API requests per hour.
)";

struct UsageError {
    std::string message;
};

// Small option scanner: --flag, --opt VALUE, --opt=VALUE and positionals.
class Args {
public:
    explicit Args(std::span<const std::string> args) : args_(args.begin(), args.end()) {}

    bool flag(const std::string& name) {
        auto it = std::ranges::find(args_, name);
        if (it == args_.end()) return false;
        args_.erase(it);
        return true;
    }

    std::expected<std::optional<std::string>, UsageError> option(const std::string& name) {
        for (std::size_t i = 0; i < args_.size(); ++i) {
            if (args_[i] == name) {
                if (i + 1 >= args_.size() || args_[i + 1].empty()) {
                    return std::unexpected(UsageError{name + " needs a value"});
                }
                std::string v = args_[i + 1];
                args_.erase(args_.begin() + static_cast<std::ptrdiff_t>(i),
                            args_.begin() + static_cast<std::ptrdiff_t>(i + 2));
                return v;
            }
            if (args_[i].starts_with(name + "=")) {
                std::string v = args_[i].substr(name.size() + 1);
                args_.erase(args_.begin() + static_cast<std::ptrdiff_t>(i));
                if (v.empty()) return std::unexpected(UsageError{name + " needs a value"});
                return v;
            }
        }
        return std::optional<std::string>{};
    }

    // Call after all flags/options are consumed.
    std::expected<std::vector<std::string>, UsageError> positionals(std::size_t max) {
        for (const auto& a : args_) {
            if (a.size() > 1 && a.starts_with('-')) {
                return std::unexpected(UsageError{"unknown option: " + a});
            }
        }
        if (args_.size() > max) {
            return std::unexpected(UsageError{"unexpected argument: " + args_[max]});
        }
        return args_;
    }

private:
    std::vector<std::string> args_;
};

struct TokenInfo {
    std::string token;
    std::string source;  // environment variable name
};

TokenInfo findToken(const Environment& env) {
    for (const char* var : {"GITZ_GITHUB_TOKEN", "GITHUB_TOKEN", "GH_TOKEN"}) {
        if (auto v = env.getenv(var); v && !v->empty()) return {*v, var};
    }
    return {};
}

// e.g. "windows x64, 64-bit"
std::string buildTarget() {
#if defined(_WIN32)
    const char* os = "windows";
#elif defined(__APPLE__)
    const char* os = "macos";
#elif defined(__linux__)
    const char* os = "linux";
#else
    const char* os = "unknown-os";
#endif
#if defined(_M_X64) || defined(__x86_64__)
    const char* cpu = "x64";
#elif defined(_M_ARM64) || defined(__aarch64__)
    const char* cpu = "arm64";
#elif defined(_M_IX86) || defined(__i386__)
    const char* cpu = "x86";
#else
    const char* cpu = "unknown-cpu";
#endif
    return std::format("{} {}, {}-bit", os, cpu, sizeof(void*) * 8);
}

std::string dateOnly(const std::string& iso) { return iso.size() >= 10 ? iso.substr(0, 10) : iso; }

int fail(std::ostream& err, const std::string& message) {
    err << "gitz: error: " << message << "\n";
    return kExitError;
}

int usage(std::ostream& err, const std::string& message) {
    err << "gitz: " << message << "\n" << "Run 'gitz --help' for usage.\n";
    return kExitUsage;
}

// ----------------------------------------------------------------- init ---

int cmdInit(std::span<const std::string> rest, const fs::path& cwd, std::ostream& out,
            std::ostream& err) {
    Args a(rest);
    InitOptions opt;
    for (auto [name, target] : {std::pair{"--owner", &opt.defaultOwner},
                                std::pair{"--name", &opt.name},
                                std::pair{"--repos-dir", &opt.reposDir},
                                std::pair{"--api-url", &opt.githubApiUrl}}) {
        auto v = a.option(name);
        if (!v) return usage(err, v.error().message);
        if (*v) *target = **v;
    }
    auto pos = a.positionals(1);
    if (!pos) return usage(err, pos.error().message);

    if (!opt.defaultOwner.empty() && !isValidLogin(opt.defaultOwner)) {
        return usage(err, "'" + opt.defaultOwner + "' is not a valid GitHub user or organization name");
    }
    if (!opt.githubApiUrl.starts_with("https://") && !opt.githubApiUrl.starts_with("http://")) {
        return usage(err, "--api-url must start with https:// or http://");
    }
    opt.dir = pos->empty() ? cwd : cwd / utf8ToPath(pos->front());

    auto ws = initWorkspace(opt);
    if (!ws) return fail(err, ws.error());

    out << std::format("Initialized gitz workspace \"{}\" in {}\n", ws->config.name, pathToUtf8(ws->root));
    out << "  config : " << pathToUtf8(ws->configPath()) << "\n";
    out << "  repos  : " << pathToUtf8(ws->reposPath()) << "\n";
    if (ws->config.defaultOwner.empty()) {
        out << "  default GitHub account: (not set)\n";
        out << "\nNext: gitz list <github-account>\n";
    } else {
        out << "  default GitHub account: " << ws->config.defaultOwner << "\n";
        out << "\nNext: gitz list\n";
    }
    return kExitOk;
}

// ----------------------------------------------------------------- list ---

void printTable(const std::vector<const Repo*>& shown, std::ostream& out) {
    struct Col {
        const char* title;
        std::size_t width;
    };
    std::vector<std::array<std::string, 5>> rows;
    rows.reserve(shown.size());
    for (const Repo* r : shown) {
        std::string notes;
        if (r->fork) notes += "fork";
        if (r->archived) notes += notes.empty() ? "archived" : ", archived";
        rows.push_back({r->name, r->visibility, r->language.empty() ? "-" : r->language,
                        dateOnly(r->pushedAt.empty() ? r->updatedAt : r->pushedAt), notes});
    }
    std::array<Col, 5> cols{{{"NAME", 4}, {"VISIBILITY", 10}, {"LANGUAGE", 8}, {"LAST PUSH", 9}, {"NOTES", 5}}};
    for (const auto& row : rows) {
        for (std::size_t i = 0; i < cols.size(); ++i) cols[i].width = std::max(cols[i].width, row[i].size());
    }
    auto line = [&](const std::array<std::string, 5>& cells) {
        std::string s;
        for (std::size_t i = 0; i < cols.size(); ++i) {
            if (i + 1 == cols.size()) {
                s += cells[i];
            } else {
                s += cells[i];
                s.append(cols[i].width - cells[i].size() + 2, ' ');
            }
        }
        while (!s.empty() && s.back() == ' ') s.pop_back();
        out << s << "\n";
    };
    line({cols[0].title, cols[1].title, cols[2].title, cols[3].title, cols[4].title});
    for (const auto& row : rows) line(row);
}

// Finds the workspace for commands that use one, in this order:
//   1. the workspace containing `cwd` (the current folder, or -C DIR);
//   2. when -C was not given, the folder in GITZ_WORKSPACE (relative paths are
//      taken from the folder gitz was started in; any folder inside the
//      workspace works too).
// A GITZ_WORKSPACE that does not lead to a workspace is an error rather than
// being silently ignored.
std::expected<std::optional<Workspace>, std::string>
locateWorkspace(const Environment& env, const fs::path& cwd, bool dashC) {
    auto here = findWorkspace(cwd);
    if (!here || *here || dashC) return here;

    const auto var = env.getenv("GITZ_WORKSPACE");
    if (!var || var->empty()) return here;
    const fs::path dir = (env.cwd / utf8ToPath(*var)).lexically_normal();
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        return std::unexpected("GITZ_WORKSPACE is set to " + pathToUtf8(dir) + ", which is not a folder");
    }
    auto there = findWorkspace(dir);
    if (!there) return std::unexpected("GITZ_WORKSPACE: " + there.error());
    if (!*there) {
        return std::unexpected("GITZ_WORKSPACE is set to " + pathToUtf8(dir) +
                               ", which is not a gitz workspace (no .gitz/config.json there or "
                               "in its parent folders). Run 'gitz init' there, or change GITZ_WORKSPACE.");
    }
    return there;
}

int cmdList(std::span<const std::string> rest, const Environment& env, const fs::path& cwd,
            bool dashC, std::ostream& out, std::ostream& err) {
    Args a(rest);
    const bool asJson = a.flag("--json");
    const bool noForks = a.flag("--no-forks");
    const bool noArchived = a.flag("--no-archived");
    const bool save = a.flag("--save");
    const bool noToken = a.flag("--no-token");
    auto apiOpt = a.option("--api-url");
    if (!apiOpt) return usage(err, apiOpt.error().message);
    auto pos = a.positionals(1);
    if (!pos) return usage(err, pos.error().message);

    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    const std::optional<Workspace>& ws = *found;

    std::string account = pos->empty() ? std::string{} : pos->front();
    if (account.empty() && ws) account = ws->config.defaultOwner;
    if (account.empty() && ws) {
        return usage(err, "no account given and the workspace at " + pathToUtf8(ws->root) +
                              " has no default owner (gitz list <github-account>)");
    }
    if (account.empty()) {
        // Not inside a workspace. Say where we looked, and point at a
        // workspace in a sub-folder if there is one (a common slip right
        // after "gitz init <folder>").
        err << "gitz: no account given, and " << pathToUtf8(cwd)
            << " is not inside a gitz workspace (looked here and in parent folders).\n";
        const auto children = findChildWorkspaces(cwd);
        if (!children.empty()) {
            err << (children.size() == 1 ? "A workspace is in a sub-folder:\n"
                                         : "Workspaces are in these sub-folders:\n");
            for (const auto& c : children) {
                const std::string name = pathToUtf8(c.filename());
                const std::string quoted =
                    name.find(' ') == std::string::npos ? name : "\"" + name + "\"";
                err << "  gitz -C " << quoted << " list      (or: cd " << quoted
                    << ", then gitz list)\n";
            }
        }
        err << "Or name an account: gitz list <github-account>\n";
        err << "Or set GITZ_WORKSPACE to the workspace folder.\n";
        return kExitUsage;
    }
    if (save && !ws) {
        return fail(err, "--save needs a gitz workspace; run 'gitz init' first or use -C <workspace>");
    }

    std::string apiUrl = kDefaultApiUrl;
    if (ws) apiUrl = ws->config.githubApiUrl;
    if (*apiOpt) apiUrl = **apiOpt;

    const TokenInfo token = noToken ? TokenInfo{} : findToken(env);
    auto http = env.makeHttp();
    GitHubClient github(*http, apiUrl, token.token);

    auto list = github.listRepos(account);
    if (!list) return fail(err, list.error());

    std::vector<const Repo*> shown;
    for (const Repo& r : list->repos) {
        if (noForks && r.fork) continue;
        if (noArchived && r.archived) continue;
        shown.push_back(&r);
    }

    if (save) {
        std::vector<Repo> copy;
        for (const Repo* r : shown) copy.push_back(*r);
        nlohmann::json doc = {
            {"account", list->login},
            {"account_type", list->type == AccountType::Organization ? "Organization" : "User"},
            {"fetched_at", nowUtcIso8601()},
            {"includes_private", list->isSelf || (list->authenticated && list->type == AccountType::Organization)},
            {"repos", nlohmann::json::parse(reposToJson(copy))},
        };
        std::error_code ec;
        fs::create_directories(ws->cacheDir(), ec);
        const fs::path file = ws->cacheDir() / utf8ToPath(toLower(list->login) + ".json");
        if (auto saved = writeFileAtomic(file, doc.dump(2) + "\n"); !saved) return fail(err, saved.error());
        // Keep stdout clean for --json; report on stderr in that case.
        (asJson ? err : out) << "Saved " << copy.size() << " repositories to " << pathToUtf8(file) << "\n";
        if (!asJson) out << "\n";
    }

    if (asJson) {
        std::vector<Repo> copy;
        for (const Repo* r : shown) copy.push_back(*r);
        out << reposToJson(copy) << "\n";
        return kExitOk;
    }

    const char* kind = list->type == AccountType::Organization ? "organization" : "user";
    std::string access;
    if (!list->authenticated) access = "no token, public repositories only";
    else if (list->isSelf) access = "token from " + token.source + ", your own account, includes private";
    else if (list->type == AccountType::Organization)
        access = "token from " + token.source + ", includes private repositories you can see";
    else access = "token from " + token.source + ", another user's account, public repositories only";

    out << std::format("GitHub {} {} ({})\n\n", kind, list->login, access);
    if (shown.empty()) {
        out << "No repositories" << (list->repos.empty() ? "." : " match the filters.") << "\n";
    } else {
        printTable(shown, out);
    }

    std::size_t pub = 0, priv = 0, forks = 0, archived = 0;
    for (const Repo* r : shown) {
        (r->isPrivate ? priv : pub)++;
        if (r->fork) forks++;
        if (r->archived) archived++;
    }
    out << std::format("\n{} repositories: {} public, {} private, {} forks, {} archived", shown.size(), pub,
                       priv, forks, archived);
    if (shown.size() != list->repos.size()) {
        out << std::format(" ({} hidden by filters)", list->repos.size() - shown.size());
    }
    out << "\n";
    if (!list->rateLimitRemaining.empty()) {
        out << "GitHub API requests left this hour: " << list->rateLimitRemaining << "\n";
    }
    return kExitOk;
}

}  // namespace

int run(const std::vector<std::string>& argsIn, const Environment& env, std::ostream& out,
        std::ostream& err) {
    std::vector<std::string> args = argsIn;
    fs::path cwd = env.cwd;
    bool dashC = false;

    // Global -C DIR (may appear anywhere before the command's own arguments).
    for (std::size_t i = 0; i < args.size();) {
        if (args[i] == "-C") {
            if (i + 1 >= args.size()) return usage(err, "-C needs a directory");
            cwd = cwd / utf8ToPath(args[i + 1]);
            dashC = true;
            std::error_code ec;
            if (!fs::is_directory(cwd, ec)) return fail(err, "not a directory: " + pathToUtf8(cwd));
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i),
                       args.begin() + static_cast<std::ptrdiff_t>(i + 2));
        } else {
            ++i;
        }
    }

    if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
        (args.empty() ? err : out) << kUsage;
        return args.empty() ? kExitUsage : kExitOk;
    }
    if (args[0] == "--version" || args[0] == "version") {
        out << "gitz " << kVersion << " (" << buildTarget() << ")\n";
        return kExitOk;
    }
    if (std::ranges::find(args, "--help") != args.end() || std::ranges::find(args, "-h") != args.end()) {
        out << kUsage;
        return kExitOk;
    }

    const std::string command = args[0];
    const std::span<const std::string> rest(args.begin() + 1, args.end());
    if (command == "init") return cmdInit(rest, cwd, out, err);
    if (command == "list" || command == "repos") return cmdList(rest, env, cwd, dashC, out, err);
    return usage(err, "unknown command: " + command);
}

}  // namespace gitz
