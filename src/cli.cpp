#include "cli.h"

#include "deploykey.h"
#include "github.h"
#include "localrepos.h"
#include "repolist.h"
#include "terminal.h"
#include "utf8.h"
#include "workspace.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <format>
#include <fstream>
#include <ostream>
#include <span>
#include <sstream>

namespace fs = std::filesystem;

namespace gitz {
namespace {

constexpr const char* kUsage = R"(gitz - manage a workspace of git repositories

Usage:
  gitz init [DIR] [options]        Create a gitz workspace in DIR (default: current directory)
      --owner NAME                   Default GitHub user or organization for this workspace
      --name NAME                    Workspace name (default: directory name)
      --repos-dir DIR                Where clones go, relative to the workspace (default: repos)
      --api-url URL                  GitHub API URL (default: https://api.github.com)

  gitz config [KEY [VALUE]]        Show or change a workspace setting
      keys: name, owner, repos-dir, api-url, affiliation, protocol, pull-jobs, visibility,
            token-source (env or gh: see Token below)

  gitz list [ACCOUNT] [options]    List every repository of a GitHub user or organization
      ACCOUNT                        Defaults to the workspace's owner
      --json                         Print JSON instead of a table
      --no-forks, --no-archived      Hide forked / archived repositories
      --visibility all|public|private
                                     Only public or only private repositories (default: workspace
                                     setting visibility, or all); private needs a token
      --save                         Save the list into the workspace (.gitz/cache/ACCOUNT.json);
                                     clone, pull and check use it
      --force                        With --save: replace a saved list that has private repositories
                                     even though this one has none (for example, no token)
      --export FILE                  Also write "public|private URL" lines
      --affiliation LIST             Your own account only: owner, collaborator, organization_member
                                     (comma-separated; default: workspace setting, or owner)
      --per-page N                   Repositories per API request, 1-100 (default: 100)
      --protocol ssh|https           URLs for --export (default: workspace setting, or ssh)
      --no-token                     Use no token (ignore the variables and token-source)
      --api-url URL                  GitHub API URL (default: workspace setting or api.github.com)

  gitz clone [ACCOUNT] [options]   Clone every listed repository that is not in the folder yet
      --dry-run                      Only show what would be cloned
      --protocol ssh|https           Clone URL to use (default: workspace setting, or ssh)

  gitz pull [ACCOUNT] [options]    Run "git pull" in every listed repository that has a folder
      --all                          Pull every git repository found under the folder instead
                                     (searches sub-folders; no list needed)
      --ff-only                      Only fast-forward (never create a merge commit)
      -j, --jobs N                   Pull N repositories at the same time, 1-12
                                     (default: workspace setting pull-jobs, or 1)

  gitz check [ACCOUNT] [options]   Compare the list with the folder: MISSING, NOT_A_GIT_REPO,
                                   NO_REMOTE, REMOTE_MISMATCH, and EXTRA local repositories
      --strict                       Exit with 1 when anything is not OK

    Options for clone, pull and check:
      --from FILE                    Repository list file instead of the saved list or GitHub:
                                     a gitz list (JSON) or lines of "URL" / "public|private URL"
      --refresh                      Fetch the list from GitHub again (and save it in the workspace)
      --force                        Save a fetched list even when it would drop the private
                                     repositories of the saved one (as for list --save --force)
      --dir DIR                      Folder with the clones (default: the workspace's repos folder)
      --report FILE                  Where pull and check write their report
                                     (default: .gitz/reports/pull.txt or check.txt in the workspace)
      --no-report                    Do not write a report file
      --no-forks, --no-archived, --visibility V, --no-token, --api-url URL   As for list

  gitz local [options]             List the folders in the repos folder
      --long                         Also show whether each is a git repository, and its origin
      --dir DIR                      Folder to list (default: the workspace's repos folder)
      --output FILE                  Also write the names to FILE, one per line

  gitz deploy-key [OWNER/]REPO [options]
                                   Give this computer SSH access to one repository: make a key,
                                   add it to the repository as a deploy key, set up ~/.ssh
      --write                        Allow pushing (default: read-only)
      --title TEXT                   Key title on GitHub (default: gitz@COMPUTER)
      --key FILE                     Private key file (default: ~/.ssh/gitz-deploy-OWNER-REPO)
      --type ed25519|rsa             Key type for a new key (default: ed25519)
      --host-alias NAME              Host name in ~/.ssh/config (default: github.com-OWNER-REPO)
      --ssh-config FILE              ssh config to update (default: ~/.ssh/config)
      --known-hosts FILE             known_hosts to update (default: ~/.ssh/known_hosts)
      --no-ssh-config                Do not change the ssh config or known_hosts
      --dry-run                      Only show what would be done
      --api-url URL                  GitHub API URL (default: workspace setting or api.github.com)

Global options:
  -C DIR                           Run as if gitz was started in DIR
  --color auto|always|never        Color the status of clone, pull and check rows (default: auto,
                                   only on a terminal and not when NO_COLOR is set)
  -h, --help                       Show this help
  --version                        Show the version

Which workspace: gitz uses the workspace that contains the current folder (or -C DIR).
When there is none, it uses the folder in GITZ_WORKSPACE, if that variable is set.

Token (optional for list/clone/pull/check, needed for deploy-key): set GITZ_GITHUB_TOKEN,
GITHUB_TOKEN or GH_TOKEN (first one found wins). With the workspace setting token-source gh
(gitz config token-source gh), gitz asks the GitHub CLI (gh auth token) when none is set,
and stops with an error if gh is missing or not signed in. Without a token only public
repositories are listed, at most 60 API requests per hour.

A saved list with private repositories is never replaced by one without them (for example,
fetched without a token): list --save, --refresh and a new fetch stop instead. --force
replaces it anyway.

Exit codes: 0 done, 1 failed (for clone and pull: at least one repository failed), 2 bad usage.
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
    std::string source;  // environment variable name, or "gh"
};

TokenInfo findToken(const Environment& env) {
    for (const char* var : {"GITZ_GITHUB_TOKEN", "GITHUB_TOKEN", "GH_TOKEN"}) {
        if (auto v = env.getenv(var); v && !v->empty()) return {*v, var};
    }
    return {};
}

// Where the GitHub token comes from (setting token-source).
//   env: only GITZ_GITHUB_TOKEN, GITHUB_TOKEN or GH_TOKEN (the default).
//   gh:  those variables first; when none is set, gitz runs
//        "gh auth token --hostname HOST" (the GitHub CLI's stored login).
enum class TokenSource { Env, Gh };

std::optional<TokenSource> parseTokenSource(const std::string& text) {
    const std::string t = toLower(text);
    if (t == "env") return TokenSource::Env;
    if (t == "gh") return TokenSource::Gh;
    return std::nullopt;
}

const char* tokenSourceName(TokenSource s) { return s == TokenSource::Gh ? "gh" : "env"; }

std::expected<TokenSource, std::string> tokenSourceFor(const std::optional<Workspace>& ws) {
    const std::string text = ws ? ws->config.tokenSource : "env";
    if (auto s = parseTokenSource(text)) return *s;
    return std::unexpected("the workspace setting token-source must be env or gh (got '" + text +
                           "'); fix it with: gitz config token-source env");
}

// What to tell someone who has no token: how to set one.
std::string tokenHint(const std::optional<Workspace>& ws) {
    std::string hint = "set GITZ_GITHUB_TOKEN, GITHUB_TOKEN or GH_TOKEN";
    if (tokenSourceFor(ws).value_or(TokenSource::Env) == TokenSource::Env) {
        hint += ", or let gitz take the token from the GitHub CLI: gitz config token-source gh";
    }
    return hint;
}

// Runs "gh auth token" for the host of `apiUrl`. The token is only kept in
// memory; it is never printed or written to a file. Fails, rather than
// returning no token, when gh is missing or not signed in: a quiet fallback
// would list public repositories only.
std::expected<TokenInfo, std::string> tokenFromGh(const Environment& env, const std::string& apiUrl) {
    const std::string host = webHostFromApiUrl(apiUrl);
    const std::string login = "gh auth login --hostname " + host;
    const std::string other = "Or set GH_TOKEN, or go back to environment variables only with "
                              "'gitz config token-source env'.";
    RunOptions o;
    o.noStdin = true;         // gh must never wait for the keyboard
    o.discardStderr = true;   // stdout holds the token and nothing else
    o.env = {{"GH_PROMPT_DISABLED", "1"}, {"GH_NO_UPDATE_NOTIFIER", "1"}};
    auto runner = env.makeRunner();
    auto r = runner->run({"gh", "auth", "token", "--hostname", host}, env.cwd, o);
    if (!r) {
        return std::unexpected("token-source gh: cannot run the GitHub CLI (" + r.error() +
                               "). Install it from https://cli.github.com and sign in with: " + login + ". " + other);
    }
    if (r->exitCode != 0) {
        return std::unexpected(std::format("token-source gh: the GitHub CLI has no token for {} ('gh auth token' "
                                           "exited with {}). Sign in with: {} (or see 'gh auth status'). {}",
                                           host, r->exitCode, login, other));
    }
    std::string token = r->output;
    while (!token.empty() && (token.back() == '\n' || token.back() == '\r' || token.back() == ' ')) token.pop_back();
    const bool plain = !token.empty() && std::ranges::all_of(token, [](char ch) { return ch > ' ' && ch < 127; });
    if (!plain) {
        return std::unexpected("token-source gh: 'gh auth token --hostname " + host +
                               "' did not print a token. Check 'gh auth status'. " + other);
    }
    return TokenInfo{std::move(token), "gh"};
}

// The token for a GitHub call: none with --no-token; else the environment
// variables; else, with token-source gh, the GitHub CLI.
std::expected<TokenInfo, std::string> resolveToken(const Environment& env, const std::optional<Workspace>& ws,
                                                   const std::string& apiUrl, bool noToken) {
    if (noToken) return TokenInfo{};
    auto source = tokenSourceFor(ws);
    if (!source) return std::unexpected(source.error());
    TokenInfo t = findToken(env);
    if (!t.token.empty() || *source == TokenSource::Env) return t;
    return tokenFromGh(env, apiUrl);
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

// Explains that there is no account and no workspace, and points at a
// workspace in a sub-folder if there is one (a common slip right after
// "gitz init <folder>").
int noAccount(const fs::path& cwd, const std::string& command, std::ostream& err) {
    err << "gitz: no account given, and " << pathToUtf8(cwd)
        << " is not inside a gitz workspace (looked here and in parent folders).\n";
    const auto children = findChildWorkspaces(cwd);
    if (!children.empty()) {
        err << (children.size() == 1 ? "A workspace is in a sub-folder:\n"
                                     : "Workspaces are in these sub-folders:\n");
        for (const auto& c : children) {
            const std::string name = pathToUtf8(c.filename());
            const std::string quoted = name.find(' ') == std::string::npos ? name : "\"" + name + "\"";
            err << "  gitz -C " << quoted << " " << command << "      (or: cd " << quoted << ", then gitz "
                << command << ")\n";
        }
    }
    err << "Or name an account: gitz " << command << " <github-account>\n";
    err << "Or set GITZ_WORKSPACE to the workspace folder.\n";
    return kExitUsage;
}

// Options shared by the commands that call GitHub.
struct GitHubOptions {
    bool noToken = false;
    std::optional<std::string> apiUrl;
    std::optional<std::string> affiliation;
    std::optional<std::string> perPage;
};

std::expected<GitHubOptions, UsageError> readGitHubOptions(Args& a, bool listOptions) {
    GitHubOptions o;
    o.noToken = a.flag("--no-token");
    auto api = a.option("--api-url");
    if (!api) return std::unexpected(api.error());
    o.apiUrl = *api;
    if (listOptions) {
        auto aff = a.option("--affiliation");
        if (!aff) return std::unexpected(aff.error());
        o.affiliation = *aff;
        auto pp = a.option("--per-page");
        if (!pp) return std::unexpected(pp.error());
        o.perPage = *pp;
    }
    return o;
}

std::string apiUrlFor(const std::optional<Workspace>& ws, const GitHubOptions& o) {
    if (o.apiUrl) return *o.apiUrl;
    return ws ? ws->config.githubApiUrl : kDefaultApiUrl;
}

struct Fetched {
    RepoList list;
    TokenInfo token;
    bool noToken = false;             // --no-token was given
    bool affiliationIgnored = false;  // --affiliation given for an account that is not yours
};

// True when GitHub may have returned private repositories: your own account
// with a token, or an organization with a token.
bool canSeePrivate(const RepoList& list) {
    return list.isSelf || (list.authenticated && list.type == AccountType::Organization);
}

std::expected<Fetched, std::string> fetchFromGitHub(const Environment& env, const std::optional<Workspace>& ws,
                                                    const std::string& account, const GitHubOptions& o,
                                                    VisibilityFilter visibility) {
    ListOptions lo;
    if (ws) lo.affiliation = ws->config.affiliation;
    if (o.affiliation) lo.affiliation = *o.affiliation;
    if (o.perPage) {
        try {
            std::size_t used = 0;
            lo.perPage = std::stoi(*o.perPage, &used);
            if (used != o.perPage->size()) throw std::invalid_argument("x");
        } catch (...) {
            return std::unexpected("--per-page must be a number from 1 to 100");
        }
    }
    Fetched f;
    f.noToken = o.noToken;
    const std::string api = apiUrlFor(ws, o);
    // Private repositories need a token. Stop before asking gh or GitHub
    // when --no-token turns it off.
    if (visibility == VisibilityFilter::Private && o.noToken) {
        return std::unexpected("--no-token does not go with visibility private: without a token, GitHub shows "
                               "public repositories only. Choose another setting (gitz config visibility all)");
    }
    auto token = resolveToken(env, ws, api, o.noToken);
    if (!token) return std::unexpected(token.error());
    f.token = std::move(*token);
    // Stop here rather than quietly returning an empty or public-only list.
    if (visibility == VisibilityFilter::Private && f.token.token.empty()) {
        return std::unexpected("visibility private needs a GitHub token: without one, GitHub shows public "
                               "repositories only. To get one, " + tokenHint(ws) +
                               "; or choose another setting (gitz config visibility all)");
    }
    auto http = env.makeHttp();
    GitHubClient github(*http, api, f.token.token);
    auto list = github.listRepos(account, lo);
    if (!list) return std::unexpected(list.error());
    f.list = std::move(*list);
    if (visibility == VisibilityFilter::Private && !canSeePrivate(f.list)) {
        return std::unexpected("visibility private: GitHub shows only the public repositories of another user's "
                               "account (" + f.list.login + "). Private repositories can be listed for your own "
                               "account (the token's user) or for an organization.");
    }
    f.affiliationIgnored = o.affiliation && !f.list.isSelf && normalizeAffiliation(*o.affiliation).value_or("") != "owner";
    return f;
}

fs::path cacheFile(const Workspace& ws, const std::string& login) {
    return ws.cacheDir() / utf8ToPath(toLower(login) + ".json");
}

// `visibility` is the filter the saved repositories went through (all when
// the whole fetched list is saved). includes_private says whether the list
// can hold private repositories.
std::expected<fs::path, std::string> saveCache(const Workspace& ws, const RepoList& list,
                                               const std::vector<Repo>& repos, VisibilityFilter visibility) {
    nlohmann::json doc = {
        {"account", list.login},
        {"account_type", list.type == AccountType::Organization ? "Organization" : "User"},
        {"fetched_at", nowUtcIso8601()},
        {"visibility", visibilityName(visibility)},
        {"includes_private", canSeePrivate(list) && visibility != VisibilityFilter::Public},
        {"repos", nlohmann::json::parse(reposToJson(repos))},
    };
    std::error_code ec;
    fs::create_directories(ws.cacheDir(), ec);
    const fs::path file = cacheFile(ws, list.login);
    if (auto saved = writeFileAtomic(file, doc.dump(2) + "\n"); !saved) return std::unexpected(saved.error());
    return file;
}

// "public repositories only" etc., for headers and notes.
std::string visibilityNote(VisibilityFilter v) {
    if (v == VisibilityFilter::Public) return "public repositories only";
    if (v == VisibilityFilter::Private) return "private repositories only";
    return "public and private repositories";
}

struct SavedListInfo {
    VisibilityFilter visibility = VisibilityFilter::All;  // lists saved by gitz 1.1 and earlier hold everything
    bool includesPrivate = false;
};

SavedListInfo readSavedListInfo(const fs::path& file) {
    SavedListInfo info;
    std::ifstream in(file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    const auto j = nlohmann::json::parse(ss.str(), nullptr, /*allow_exceptions=*/false);
    if (!j.is_object()) return info;
    if (auto v = j.find("visibility"); v != j.end() && v->is_string()) {
        info.visibility = parseVisibility(v->get<std::string>()).value_or(VisibilityFilter::All);
    }
    if (auto p = j.find("includes_private"); p != j.end() && p->is_boolean()) info.includesPrivate = p->get<bool>();
    return info;
}

// Whether a saved list has every repository that `wanted` asks for. When it
// does not (it was saved with another visibility, or without a token), gitz
// fetches the list again instead of quietly working with part of it.
std::optional<std::string> savedListGap(const SavedListInfo& saved, VisibilityFilter wanted) {
    switch (wanted) {
        case VisibilityFilter::All:
            if (saved.visibility != VisibilityFilter::All) return std::string("holds ") + visibilityNote(saved.visibility);
            break;
        case VisibilityFilter::Public:
            if (saved.visibility == VisibilityFilter::Private) return std::string("holds private repositories only");
            break;
        case VisibilityFilter::Private:
            if (saved.visibility == VisibilityFilter::Public) return std::string("holds public repositories only");
            if (!saved.includesPrivate) return std::string("has no private repositories (it was fetched without access to them)");
            break;
    }
    return std::nullopt;
}

// The overwrite guard. A saved list with private repositories must not be
// replaced by a fetch that has none (no token, --no-token, or a token of
// another account): clone, pull and check would then quietly leave the
// private repositories out, and check would call their folders EXTRA.
// Returns why the fetch has none, or nothing when saving loses nothing.
// --force skips this check; visibility public never needs it.
std::optional<std::string> privateLoss(const Workspace& ws, const Fetched& f) {
    if (canSeePrivate(f.list)) return std::nullopt;
    std::error_code ec;
    const fs::path file = cacheFile(ws, f.list.login);
    if (!fs::is_regular_file(file, ec) || !readSavedListInfo(file).includesPrivate) return std::nullopt;
    if (f.noToken) return std::string("--no-token was given");
    if (!f.list.authenticated) return std::string("no GitHub token was found, so GitHub showed public repositories only");
    return "the token is not " + f.list.login + "'s, so GitHub showed only the public ones";
}

std::string privateLossMessage(const std::optional<Workspace>& ws, const Fetched& f, const std::string& reason) {
    std::string fix;
    if (f.noToken) fix = "run it without --no-token";
    else if (!f.list.authenticated) fix = tokenHint(ws);
    else fix = "use a token of " + f.list.login + "'s account";
    return "the saved list " + pathToUtf8(cacheFile(*ws, f.list.login)) +
           " has private repositories, but the list just fetched from GitHub has none (" + reason +
           "). It was not saved: clone, pull and check would no longer see the private repositories.\n"
           "  To include them: " + fix + ", then run this again.\n"
           "  To replace the saved list anyway: run this again with --force.";
}

std::expected<CloneProtocol, UsageError> protocolFor(const std::optional<Workspace>& ws,
                                                     const std::optional<std::string>& option) {
    const std::string text = option ? *option : (ws ? ws->config.cloneProtocol : "ssh");
    if (auto p = parseProtocol(text)) return *p;
    return std::unexpected(UsageError{"protocol must be ssh or https (got '" + text + "')"});
}

// --visibility, else the workspace setting, else all.
std::expected<VisibilityFilter, UsageError> visibilityFor(const std::optional<Workspace>& ws,
                                                          const std::optional<std::string>& option) {
    if (option) {
        if (auto v = parseVisibility(*option)) return *v;
        return std::unexpected(UsageError{"--visibility must be all, public or private (got '" + *option + "')"});
    }
    const std::string text = ws ? ws->config.visibility : "all";
    if (auto v = parseVisibility(text)) return *v;
    return std::unexpected(UsageError{"the workspace setting visibility must be all, public or private (got '" + text +
                                      "'); fix it with: gitz config visibility all"});
}

int cmdList(std::span<const std::string> rest, const Environment& env, const fs::path& cwd,
            bool dashC, std::ostream& out, std::ostream& err) {
    Args a(rest);
    const bool asJson = a.flag("--json");
    const bool noForks = a.flag("--no-forks");
    const bool noArchived = a.flag("--no-archived");
    const bool save = a.flag("--save");
    const bool force = a.flag("--force");
    auto gh = readGitHubOptions(a, true);
    if (!gh) return usage(err, gh.error().message);
    auto exportOpt = a.option("--export");
    if (!exportOpt) return usage(err, exportOpt.error().message);
    auto protocolOpt = a.option("--protocol");
    if (!protocolOpt) return usage(err, protocolOpt.error().message);
    auto visibilityOpt = a.option("--visibility");
    if (!visibilityOpt) return usage(err, visibilityOpt.error().message);
    auto pos = a.positionals(1);
    if (!pos) return usage(err, pos.error().message);
    if (gh->affiliation) {
        if (auto n = normalizeAffiliation(*gh->affiliation); !n) return usage(err, n.error());
    }

    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    const std::optional<Workspace>& ws = *found;
    auto protocol = protocolFor(ws, *protocolOpt);
    if (!protocol) return usage(err, protocol.error().message);
    auto visibility = visibilityFor(ws, *visibilityOpt);
    if (!visibility) return usage(err, visibility.error().message);

    std::string account = pos->empty() ? std::string{} : pos->front();
    if (account.empty() && ws) account = ws->config.defaultOwner;
    if (account.empty() && ws) {
        return usage(err, "no account given and the workspace at " + pathToUtf8(ws->root) +
                              " has no default owner (gitz list <github-account>)");
    }
    if (account.empty()) return noAccount(cwd, "list", err);
    if (save && !ws) {
        return fail(err, "--save needs a gitz workspace; run 'gitz init' first or use -C <workspace>");
    }
    if (force && !save) return usage(err, "--force only goes with --save");

    auto fetched = fetchFromGitHub(env, ws, account, *gh, *visibility);
    if (!fetched) return fail(err, fetched.error());
    const RepoList& list = fetched->list;
    const TokenInfo& token = fetched->token;
    if (fetched->affiliationIgnored) {
        err << "gitz: note: --affiliation only applies to your own account with a token; ignored for "
            << list.login << "\n";
    }

    std::vector<const Repo*> shown;
    std::vector<Repo> shownCopy;
    for (const Repo& r : list.repos) {
        if (noForks && r.fork) continue;
        if (noArchived && r.archived) continue;
        if (!matchesVisibility(r, *visibility).value_or(true)) continue;
        shown.push_back(&r);
        shownCopy.push_back(r);
    }

    // Keep stdout clean for --json; report files on stderr in that case.
    std::ostream& note = asJson ? err : out;
    bool wroteNote = false;
    if (save && !force && *visibility != VisibilityFilter::Public) {
        if (const auto reason = privateLoss(*ws, *fetched)) return fail(err, privateLossMessage(ws, *fetched, *reason));
    }
    if (save) {
        auto file = saveCache(*ws, list, shownCopy, *visibility);
        if (!file) return fail(err, file.error());
        note << "Saved " << shownCopy.size() << " repositories to " << pathToUtf8(*file) << "\n";
        wroteNote = true;
    }
    if (*exportOpt) {
        const fs::path file = (cwd / utf8ToPath(**exportOpt)).lexically_normal();
        if (auto w = writeFileAtomic(file, repoListToText(shownCopy, *protocol)); !w) return fail(err, w.error());
        note << "Exported " << shownCopy.size() << " " << protocolName(*protocol) << " URLs to "
             << pathToUtf8(file) << "\n";
        wroteNote = true;
    }
    if (wroteNote && !asJson) out << "\n";

    if (asJson) {
        out << reposToJson(shownCopy) << "\n";
        return kExitOk;
    }

    const char* kind = list.type == AccountType::Organization ? "organization" : "user";
    std::string access;
    if (!list.authenticated) access = "no token, public repositories only";
    else if (list.isSelf) {
        const std::string aff = gh->affiliation ? normalizeAffiliation(*gh->affiliation).value_or("owner")
                                                : (ws ? normalizeAffiliation(ws->config.affiliation).value_or("owner")
                                                      : "owner");
        access = "token from " + token.source + ", your own account, includes private";
        if (aff != "owner") access += ", affiliation " + aff;
    } else if (list.type == AccountType::Organization)
        access = "token from " + token.source + ", includes private repositories you can see";
    else access = "token from " + token.source + ", another user's account, public repositories only";

    if (*visibility != VisibilityFilter::All) access += "; showing " + visibilityNote(*visibility);
    out << std::format("GitHub {} {} ({})\n\n", kind, list.login, access);
    if (shown.empty()) {
        out << "No repositories" << (list.repos.empty() ? "." : " match the filters.") << "\n";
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
    if (shown.size() != list.repos.size()) {
        out << std::format(" ({} hidden by filters)", list.repos.size() - shown.size());
    }
    out << "\n";
    if (!list.rateLimitRemaining.empty()) {
        out << "GitHub API requests left this hour: " << list.rateLimitRemaining << "\n";
    }
    return kExitOk;
}

// --------------------------------------------------------- clone/pull/check ---

struct ListSource {
    std::vector<Repo> repos;
    std::string description;  // for the report header
    std::string kind;         // "saved list", "list file", ...
};

struct SyncCommon {
    std::optional<std::string> from;
    bool refresh = false;
    bool noForks = false;
    bool noArchived = false;
    std::optional<std::string> dir;
    std::optional<std::string> report;
    bool noReport = false;
    std::optional<std::string> visibility;  // --visibility
    bool force = false;                     // --force: save a fetched list even if it drops private repositories
    GitHubOptions gh;
    std::vector<std::string> positionals;
};

std::expected<SyncCommon, UsageError> readSyncCommon(Args& a, bool withReport) {
    SyncCommon c;
    c.refresh = a.flag("--refresh");
    c.force = a.flag("--force");
    c.noForks = a.flag("--no-forks");
    c.noArchived = a.flag("--no-archived");
    for (auto [name, target] : {std::pair{"--from", &c.from}, std::pair{"--dir", &c.dir},
                                std::pair{"--visibility", &c.visibility}}) {
        auto v = a.option(name);
        if (!v) return std::unexpected(v.error());
        *target = *v;
    }
    if (withReport) {
        c.noReport = a.flag("--no-report");
        auto v = a.option("--report");
        if (!v) return std::unexpected(v.error());
        c.report = *v;
        if (c.noReport && c.report) return std::unexpected(UsageError{"use either --report or --no-report"});
    }
    auto gh = readGitHubOptions(a, false);
    if (!gh) return std::unexpected(gh.error());
    c.gh = *gh;
    return c;
}

// Where the repository list comes from, in this order: --from FILE; the
// list saved in the workspace (unless --refresh); GitHub (saved into the
// workspace when there is one, so the next command does not need the API).
std::expected<ListSource, int> loadSource(const SyncCommon& c, const Environment& env, const fs::path& cwd,
                                          const std::optional<Workspace>& ws, const std::string& command,
                                          std::ostream& err) {
    ListSource src;
    std::vector<Repo> repos;
    const std::string account = c.positionals.empty() ? std::string{} : c.positionals.front();
    const auto visibility = visibilityFor(ws, c.visibility);
    if (!visibility) return std::unexpected(usage(err, visibility.error().message));
    if (c.from) {
        if (!account.empty()) return std::unexpected(usage(err, "give either an account or --from, not both"));
        if (c.refresh) return std::unexpected(usage(err, "--refresh fetches from GitHub; it does not go with --from"));
        const fs::path file = (cwd / utf8ToPath(*c.from)).lexically_normal();
        auto loaded = loadRepoList(file);
        if (!loaded) return std::unexpected(fail(err, loaded.error()));
        for (const auto& w : loaded->warnings) err << "gitz: warning: " << pathToUtf8(file) << ": " << w << "\n";
        repos = std::move(loaded->repos);
        src.description = pathToUtf8(file);
        src.kind = "list file";
    } else {
        std::string who = account;
        if (who.empty() && ws) who = ws->config.defaultOwner;
        if (who.empty() && ws) {
            return std::unexpected(usage(err, "no account given and the workspace at " + pathToUtf8(ws->root) +
                                                  " has no default owner (gitz " + command +
                                                  " <github-account>, or --from FILE)"));
        }
        if (who.empty()) return std::unexpected(noAccount(cwd, command, err));
        if (!isValidLogin(who)) {
            return std::unexpected(usage(err, "'" + who + "' is not a valid GitHub user or organization name"));
        }

        const fs::path cached = ws ? cacheFile(*ws, who) : fs::path{};
        std::error_code ec;
        bool useSaved = ws && !c.refresh && fs::is_regular_file(cached, ec);
        if (useSaved) {
            if (const auto gap = savedListGap(readSavedListInfo(cached), *visibility)) {
                err << "gitz: the saved list " << pathToUtf8(cached) << " " << *gap << "; fetching it again for visibility "
                    << visibilityName(*visibility) << "\n";
                useSaved = false;
            }
        }
        if (useSaved) {
            auto loaded = loadRepoList(cached);
            if (!loaded) return std::unexpected(fail(err, loaded.error() + " (run with --refresh to fetch it again)"));
            repos = std::move(loaded->repos);
            src.description = pathToUtf8(cached);
            src.kind = "saved list";
        } else {
            auto fetched = fetchFromGitHub(env, ws, who, c.gh, *visibility);
            if (!fetched) return std::unexpected(fail(err, fetched.error()));
            repos = fetched->list.repos;
            src.description = "GitHub " + fetched->list.login;
            src.kind = "fetched " + nowUtcIso8601();
            const auto loss = ws && !c.force ? privateLoss(*ws, *fetched) : std::nullopt;
            if (loss && *visibility != VisibilityFilter::Public) {
                return std::unexpected(fail(err, privateLossMessage(ws, *fetched, *loss)));
            }
            if (loss) {
                // Public repositories are all this run needs; keep the saved list.
                err << "gitz: note: the saved list " << pathToUtf8(cached) << " has private repositories and this "
                    << "list from GitHub has none (" << *loss << "), so the saved list was kept; this run uses the "
                    << "fetched list\n";
            } else if (ws) {
                // The whole list is saved; the filters apply when it is used.
                auto file = saveCache(*ws, fetched->list, repos, VisibilityFilter::All);
                if (!file) return std::unexpected(fail(err, file.error()));
                src.description = pathToUtf8(*file);
                src.kind = "just fetched from GitHub";
            }
        }
    }
    const std::size_t before = repos.size();
    std::size_t unknownVisibility = 0;
    for (Repo& r : repos) {
        if ((c.noForks && r.fork) || (c.noArchived && r.archived)) continue;
        const auto match = matchesVisibility(r, *visibility);
        if (!match) ++unknownVisibility;
        else if (!*match) continue;
        src.repos.push_back(std::move(r));
    }
    if (unknownVisibility) {
        err << "gitz: warning: " << unknownVisibility << " entries of the list are plain URLs without public or "
            << "private, so visibility " << visibilityName(*visibility) << " cannot sort them; they are kept\n";
    }
    src.description += std::format(" ({}, {} entries", src.kind, src.repos.size());
    if (src.repos.size() != before) src.description += std::format(", {} hidden by filters", before - src.repos.size());
    src.description += ")";
    return src;
}

std::expected<fs::path, int> targetDir(const SyncCommon& c, const fs::path& cwd, const std::optional<Workspace>& ws,
                                       std::ostream& err) {
    if (c.dir) return (cwd / utf8ToPath(*c.dir)).lexically_normal();
    if (ws) return ws->reposPath();
    return std::unexpected(usage(err, "no folder for the clones: run inside a gitz workspace, or give --dir DIR"));
}

// Writes the report file (when there is one) and says where.
int writeReport(const SyncCommon& c, const fs::path& cwd, const std::optional<Workspace>& ws,
                const std::string& defaultName, const std::string& text, std::ostream& out, std::ostream& err) {
    if (c.noReport) return kExitOk;
    fs::path file;
    if (c.report) file = (cwd / utf8ToPath(*c.report)).lexically_normal();
    else if (ws) file = ws->reportsDir() / defaultName;
    else return kExitOk;
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    if (auto w = writeFileAtomic(file, text); !w) return fail(err, w.error());
    out << "Report saved to " << pathToUtf8(file) << "\n";
    return kExitOk;
}

// A --jobs / pull-jobs value: a whole number of at least 1. Values above
// kMaxPullJobs are lowered to it, with a message saying so.
std::expected<int, int> parseJobs(const std::string& text, const std::string& what, std::ostream& err) {
    const bool digits = !text.empty() && std::ranges::all_of(text, [](char ch) { return ch >= '0' && ch <= '9'; });
    if (!digits || text.find_first_not_of('0') == std::string::npos) {
        return std::unexpected(usage(err, what + " must be a number from 1 to " + std::to_string(kMaxPullJobs)));
    }
    // Long strings of digits are simply "too many"; no need to parse them.
    const long long n = text.size() > 9 ? kMaxPullJobs + 1LL : std::stoll(text);
    if (n > kMaxPullJobs) {
        err << "gitz: " << what << " " << text << " is above the limit of " << kMaxPullJobs
            << " (80% of GitHub's recommended maximum of 15 git reads per second); using " << kMaxPullJobs << "\n";
        return kMaxPullJobs;
    }
    return static_cast<int>(n);
}

std::size_t countStatus(const std::vector<RepoResult>& rows, const std::string& status) {
    return static_cast<std::size_t>(std::ranges::count(rows, status, &RepoResult::status));
}

int cmdClone(std::span<const std::string> rest, const Environment& env, const fs::path& cwd, bool dashC, bool color,
             std::ostream& out, std::ostream& err) {
    Args a(rest);
    const bool dryRun = a.flag("--dry-run");
    auto protocolOpt = a.option("--protocol");
    if (!protocolOpt) return usage(err, protocolOpt.error().message);
    auto common = readSyncCommon(a, false);
    if (!common) return usage(err, common.error().message);
    auto pos = a.positionals(1);
    if (!pos) return usage(err, pos.error().message);
    common->positionals = *pos;

    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    const auto& ws = *found;
    auto protocol = protocolFor(ws, *protocolOpt);
    if (!protocol) return usage(err, protocol.error().message);
    auto dir = targetDir(*common, cwd, ws, err);
    if (!dir) return dir.error();
    auto src = loadSource(*common, env, cwd, ws, "clone", err);
    if (!src) return src.error();

    out << (dryRun ? "Dry run: nothing is cloned.\n" : "") << "Source list: " << src->description << "\n"
        << "Target folder: " << pathToUtf8(*dir) << "\n\n";
    auto runner = env.makeRunner();
    std::size_t nameWidth = 0;
    for (const Repo& r : src->repos) nameWidth = std::max(nameWidth, r.name.size());
    const RowStyle style{color, true};
    auto rows = cloneRepos(src->repos, {*dir, *protocol, dryRun}, *runner, [&](const RepoResult& row) {
        if (row.status == "CLONING") {
            out << "Cloning " << row.name << " ..." << std::endl;
        } else {
            out << formatRow(row, 11, nameWidth, style) << std::endl;
        }
    });
    if (!rows) return fail(err, rows.error());

    const auto cloned = countStatus(*rows, "CLONED"), would = countStatus(*rows, "WOULD_CLONE"),
               failed = countStatus(*rows, "FAILED"), exists = countStatus(*rows, "EXISTS"),
               skipped = countStatus(*rows, "SKIPPED");
    out << "\n";
    if (dryRun) {
        out << std::format("{} of {} repositories would be cloned ({} already present", would, rows->size(), exists);
    } else {
        out << std::format("Cloned {} repositories, {} failed ({} already present", cloned, failed, exists);
    }
    out << (skipped ? std::format(", {} skipped).\n", skipped) : ").\n");
    if (const std::string list = failedList(*rows, style); !list.empty()) out << "\n" << list;
    return failed ? kExitError : kExitOk;
}

int cmdPull(std::span<const std::string> rest, const Environment& env, const fs::path& cwd, bool dashC, bool color,
            std::ostream& out, std::ostream& err) {
    Args a(rest);
    const bool all = a.flag("--all");
    const bool ffOnly = a.flag("--ff-only");
    auto jobsLong = a.option("--jobs");
    if (!jobsLong) return usage(err, jobsLong.error().message);
    auto jobsShort = a.option("-j");
    if (!jobsShort) return usage(err, jobsShort.error().message);
    if (*jobsLong && *jobsShort) return usage(err, "use either -j or --jobs, not both");
    auto common = readSyncCommon(a, true);
    if (!common) return usage(err, common.error().message);
    auto pos = a.positionals(1);
    if (!pos) return usage(err, pos.error().message);
    common->positionals = *pos;
    if (all && (common->from || !pos->empty() || common->refresh || common->force || common->noForks ||
                common->noArchived || common->visibility)) {
        return usage(err, "--all pulls every repository found in the folder; it takes no account, --from, "
                          "--refresh, --force or filters");
    }

    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    const auto& ws = *found;
    auto dir = targetDir(*common, cwd, ws, err);
    if (!dir) return dir.error();
    std::error_code ec;
    if (!fs::is_directory(*dir, ec)) return fail(err, "folder not found: " + pathToUtf8(*dir));

    PullOptions options;
    options.ffOnly = ffOnly;
    if (const auto& given = *jobsLong ? *jobsLong : *jobsShort) {
        auto jobs = parseJobs(*given, *jobsLong ? "--jobs" : "-j", err);
        if (!jobs) return jobs.error();
        options.jobs = *jobs;
    } else if (ws) {
        if (ws->config.pullJobs > kMaxPullJobs) {
            err << "gitz: pull-jobs " << ws->config.pullJobs << " in the workspace config is above the limit of "
                << kMaxPullJobs << "; using " << kMaxPullJobs << "\n";
        }
        options.jobs = clampPullJobs(ws->config.pullJobs);
    }
    // An ssh command the user chose wins over gitz's BatchMode default.
    for (const char* var : {"GIT_SSH_COMMAND", "GIT_SSH"}) {
        if (auto v = env.getenv(var); v && !v->empty()) options.batchSsh = false;
    }

    ReportInfo info{"GitHub Pull Report", {}};
    std::expected<std::vector<RepoResult>, std::string> rows;
    auto runner = env.makeRunner();
    const RowStyle style{color, true};
    // Names in one column (very long names are not padded to).
    std::size_t nameWidth = 0;
    const auto widen = [&](std::size_t n) { nameWidth = std::max(nameWidth, std::min<std::size_t>(n, 40)); };
    auto progress = [&](const RepoResult& row) {
        if (row.status == "PULLING") out << "Pulling " << row.name << " ..." << std::endl;
        else out << formatRow(row, 14, nameWidth, style) << std::endl;
    };
    auto startLine = [&](const auto& countRepos) {
        if (options.jobs > 1) {
            out << std::format("Pulling {} repositories, up to {} at a time ...", countRepos(), options.jobs)
                << std::endl;
        }
    };
    const std::string jobsText =
        options.jobs > 1 ? std::format("{} at a time", options.jobs) : std::string{"1 at a time"};
    if (all) {
        if (ws && parseVisibility(ws->config.visibility).value_or(VisibilityFilter::All) != VisibilityFilter::All) {
            err << "gitz: note: --all pulls every git repository in the folder; the visibility setting ("
                << ws->config.visibility << ") does not apply\n";
        }
        info.header.push_back({"Source list", "every git repository under the folder (--all)"});
        info.header.push_back({"Target directory", pathToUtf8(*dir)});
        info.header.push_back({"Jobs", jobsText});
        const auto repoDirs = findGitRepos(*dir);
        for (const fs::path& p : repoDirs) widen(pathToUtf8(p.lexically_relative(*dir)).size());
        startLine([&] { return repoDirs.size(); });
        rows = pullAllUnder(*dir, options, *runner, progress);
    } else {
        auto src = loadSource(*common, env, cwd, ws, "pull", err);
        if (!src) return src.error();
        info.header.push_back({"Source list", src->description});
        info.header.push_back({"Target directory", pathToUtf8(*dir)});
        info.header.push_back({"Jobs", jobsText});
        for (const Repo& r : src->repos) widen(r.name.size());
        startLine([&] { return src->repos.size(); });
        rows = pullRepos(src->repos, *dir, options, *runner, progress);
    }
    if (!rows) return fail(err, rows.error());

    const std::string report = formatReport(info, *rows);
    out << "\n" << summaryLine(*rows) << "\n";
    if (const std::string list = failedList(*rows, style); !list.empty()) out << "\n" << list;
    if (options.jobs > 1 && std::ranges::any_of(*rows, [](const RepoResult& row) {
            return row.status == "FAILED" &&
                   (row.detail.find("Permission denied") != std::string::npos ||
                    row.detail.find("Host key verification failed") != std::string::npos ||
                    row.detail.find("terminal prompts disabled") != std::string::npos);
        })) {
        err << "gitz: with more than one job, git and ssh cannot ask for a password or passphrase. Add your SSH key\n"
               "      to ssh-agent (or store HTTPS credentials in a credential helper), or pull with -j 1.\n";
    }
    if (int rc = writeReport(*common, cwd, ws, "pull.txt", report, out, err); rc != kExitOk) return rc;
    return countStatus(*rows, "FAILED") ? kExitError : kExitOk;
}

int cmdCheck(std::span<const std::string> rest, const Environment& env, const fs::path& cwd, bool dashC, bool color,
             std::ostream& out, std::ostream& err) {
    Args a(rest);
    const bool strict = a.flag("--strict");
    auto common = readSyncCommon(a, true);
    if (!common) return usage(err, common.error().message);
    auto pos = a.positionals(1);
    if (!pos) return usage(err, pos.error().message);
    common->positionals = *pos;

    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    const auto& ws = *found;
    auto dir = targetDir(*common, cwd, ws, err);
    if (!dir) return dir.error();
    auto src = loadSource(*common, env, cwd, ws, "check", err);
    if (!src) return src.error();

    auto runner = env.makeRunner();
    auto result = checkRepos(src->repos, *dir, *runner);
    if (!result) return fail(err, result.error());

    ReportInfo info{"GitHub Clone Integrity Report",
                    {{"Source list", src->description}, {"Scanned directory", pathToUtf8(*dir)}}};
    const std::string report = formatReport(info, result->rows, result->extras);
    out << (color ? formatReport(info, result->rows, result->extras, {true, true}) : report);
    if (int rc = writeReport(*common, cwd, ws, "check.txt", report, out, err); rc != kExitOk) return rc;
    const bool allOk = result->extras.empty() &&
                       std::ranges::all_of(result->rows, [](const RepoResult& r) { return r.status == "OK"; });
    return strict && !allOk ? kExitError : kExitOk;
}

// ---------------------------------------------------------------- local ---

int cmdLocal(std::span<const std::string> rest, const Environment& env, const fs::path& cwd, bool dashC,
             std::ostream& out, std::ostream& err) {
    Args a(rest);
    const bool longFormat = a.flag("--long");
    auto dirOpt = a.option("--dir");
    if (!dirOpt) return usage(err, dirOpt.error().message);
    auto outputOpt = a.option("--output");
    if (!outputOpt) return usage(err, outputOpt.error().message);
    auto pos = a.positionals(0);
    if (!pos) return usage(err, pos.error().message);

    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    SyncCommon c;
    c.dir = *dirOpt;
    auto dir = targetDir(c, cwd, *found, err);
    if (!dir) return dir.error();
    std::error_code ec;
    if (!fs::is_directory(*dir, ec)) return fail(err, "folder not found: " + pathToUtf8(*dir));

    const auto folders = listLocalFolders(*dir);
    std::string names;
    for (const auto& f : folders) names += f.name + "\n";
    if (longFormat) {
        auto runner = env.makeRunner();
        std::size_t width = 4;
        for (const auto& f : folders) width = std::max(width, f.name.size());
        out << std::format("{:<{}}  {:<3}  {}\n", "NAME", width, "GIT", "ORIGIN");
        for (const auto& f : folders) {
            std::string origin = "-";
            if (f.git) {
                auto url = originUrl(*dir / utf8ToPath(f.name), *runner);
                if (!url) return fail(err, url.error());
                origin = url->empty() ? "(no origin)" : *url;
            }
            out << std::format("{:<{}}  {:<3}  {}\n", f.name, width, f.git ? "yes" : "no", origin);
        }
    } else {
        out << names;
    }
    const auto gitCount = std::ranges::count(folders, true, &LocalFolder::git);
    err << std::format("{} folders in {} ({} git repositories)\n", folders.size(), pathToUtf8(*dir), gitCount);
    if (*outputOpt) {
        const fs::path file = (cwd / utf8ToPath(**outputOpt)).lexically_normal();
        if (auto w = writeFileAtomic(file, names); !w) return fail(err, w.error());
        err << "Saved the names to " << pathToUtf8(file) << "\n";
    }
    return kExitOk;
}

// --------------------------------------------------------------- config ---

int cmdConfig(std::span<const std::string> rest, const Environment& env, const fs::path& cwd, bool dashC,
              std::ostream& out, std::ostream& err) {
    Args a(rest);
    auto pos = a.positionals(2);
    if (!pos) return usage(err, pos.error().message);
    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    if (!*found) return fail(err, pathToUtf8(cwd) + " is not inside a gitz workspace; run 'gitz init' first");
    Workspace ws = **found;
    WorkspaceConfig& c = ws.config;

    struct Key {
        const char* name;
        std::string* value;
    };
    const std::array<Key, 8> keys{{{"name", &c.name},
                                   {"owner", &c.defaultOwner},
                                   {"repos-dir", &c.reposDir},
                                   {"api-url", &c.githubApiUrl},
                                   {"affiliation", &c.affiliation},
                                   {"protocol", &c.cloneProtocol},
                                   {"visibility", &c.visibility},
                                   {"token-source", &c.tokenSource}}};
    if (pos->empty()) {
        out << "Workspace: " << pathToUtf8(ws.root) << "\n";
        for (const auto& k : keys) out << std::format("  {:<12} {}\n", k.name, k.value->empty() ? "(not set)" : *k.value);
        out << std::format("  {:<12} {}\n", "pull-jobs", clampPullJobs(c.pullJobs));
        return kExitOk;
    }
    const std::string key = (*pos)[0];
    if (key == "pull-jobs") {
        if (pos->size() == 1) {
            out << clampPullJobs(c.pullJobs) << "\n";
            return kExitOk;
        }
        auto jobs = parseJobs((*pos)[1], "pull-jobs", err);
        if (!jobs) return jobs.error();
        c.pullJobs = *jobs;
        if (auto saved = saveConfig(ws.configPath(), c); !saved) return fail(err, saved.error());
        out << "pull-jobs = " << c.pullJobs << "\n";
        return kExitOk;
    }
    auto it = std::ranges::find_if(keys, [&](const Key& k) { return key == k.name; });
    if (it == keys.end()) {
        return usage(err, "unknown setting '" + key +
                              "' (name, owner, repos-dir, api-url, affiliation, protocol, pull-jobs, visibility, token-source)");
    }
    if (pos->size() == 1) {
        out << *it->value << "\n";
        return kExitOk;
    }
    std::string value = (*pos)[1];
    if (key == "owner" && !value.empty() && !isValidLogin(value)) {
        return usage(err, "'" + value + "' is not a valid GitHub user or organization name");
    }
    if (key == "api-url" && !value.starts_with("https://") && !value.starts_with("http://")) {
        return usage(err, "api-url must start with https:// or http://");
    }
    if (key == "affiliation") {
        auto n = normalizeAffiliation(value);
        if (!n) return usage(err, n.error());
        value = *n;
    }
    if (key == "protocol") {
        auto p = parseProtocol(value);
        if (!p) return usage(err, "protocol must be ssh or https");
        value = protocolName(*p);
    }
    if (key == "visibility") {
        auto v = parseVisibility(value);
        if (!v) return usage(err, "visibility must be all, public or private");
        value = visibilityName(*v);
    }
    if (key == "token-source") {
        auto t = parseTokenSource(value);
        if (!t) return usage(err, "token-source must be env or gh");
        value = tokenSourceName(*t);
    }
    if ((key == "name" || key == "repos-dir") && value.empty()) return usage(err, key + " cannot be empty");
    *it->value = value;
    if (auto saved = saveConfig(ws.configPath(), c); !saved) return fail(err, saved.error());
    out << key << " = " << value << "\n";
    return kExitOk;
}

// ----------------------------------------------------------- deploy-key ---

// "ssh-ed25519 AAAA... comment" -> "ssh-ed25519 AAAA..."
std::string keyBody(const std::string& key) {
    std::istringstream in(key);
    std::string type, body;
    in >> type >> body;
    return type + " " + body;
}

std::string homeDir(const Environment& env) {
    for (const char* var : {"HOME", "USERPROFILE"}) {
        if (auto v = env.getenv(var); v && !v->empty()) return *v;
    }
    return {};
}

int cmdDeployKey(std::span<const std::string> rest, const Environment& env, const fs::path& cwd, bool dashC,
                 std::ostream& out, std::ostream& err) {
    Args a(rest);
    const bool write = a.flag("--write");
    const bool dryRun = a.flag("--dry-run");
    const bool noSshConfig = a.flag("--no-ssh-config");
    std::optional<std::string> title, key, type, alias, sshConfig, knownHosts, apiUrl;
    for (auto [name, target] : {std::pair{"--title", &title}, std::pair{"--key", &key}, std::pair{"--type", &type},
                                std::pair{"--host-alias", &alias}, std::pair{"--ssh-config", &sshConfig},
                                std::pair{"--known-hosts", &knownHosts}, std::pair{"--api-url", &apiUrl}}) {
        auto v = a.option(name);
        if (!v) return usage(err, v.error().message);
        *target = *v;
    }
    auto pos = a.positionals(1);
    if (!pos) return usage(err, pos.error().message);
    if (pos->empty()) return usage(err, "deploy-key needs a repository: gitz deploy-key OWNER/REPO");
    if (noSshConfig && (sshConfig || knownHosts || alias)) {
        return usage(err, "--no-ssh-config does not go with --ssh-config, --known-hosts or --host-alias");
    }

    auto found = locateWorkspace(env, cwd, dashC);
    if (!found) return fail(err, found.error());
    const auto& ws = *found;

    std::string owner, repo = pos->front();
    if (auto slash = repo.find('/'); slash != std::string::npos) {
        owner = repo.substr(0, slash);
        repo = repo.substr(slash + 1);
    } else if (ws) {
        owner = ws->config.defaultOwner;
    }
    if (owner.empty()) return usage(err, "give the repository as OWNER/REPO (no workspace owner to use)");
    if (!isValidLogin(owner)) return usage(err, "'" + owner + "' is not a valid GitHub user or organization name");
    if (!isSafeFolderName(repo)) return usage(err, "'" + repo + "' is not a valid repository name");
    const std::string keyType = type.value_or("ed25519");
    if (keyType != "ed25519" && keyType != "rsa") return usage(err, "--type must be ed25519 or rsa");

    const std::string api = apiUrl ? *apiUrl : (ws ? ws->config.githubApiUrl : kDefaultApiUrl);
    const std::string sshHost = webHostFromApiUrl(api);
    const std::string hostAlias = alias.value_or(sshHost + "-" + owner + "-" + repo);
    if (hostAlias.find_first_of(" \t\r\n#\"") != std::string::npos) return usage(err, "--host-alias cannot contain spaces, quotes or #");
    const std::string home = homeDir(env);
    if (home.empty() && (!key || (!noSshConfig && (!sshConfig || !knownHosts)))) {
        return fail(err, "cannot find your home folder (HOME / USERPROFILE); give --key, --ssh-config and --known-hosts");
    }
    const fs::path sshDir = utf8ToPath(home) / ".ssh";
    const fs::path keyFile = key ? (cwd / utf8ToPath(*key)).lexically_normal() : sshDir / utf8ToPath("gitz-deploy-" + owner + "-" + repo);
    const fs::path configFile = sshConfig ? (cwd / utf8ToPath(*sshConfig)).lexically_normal() : sshDir / "config";
    const fs::path knownFile = knownHosts ? (cwd / utf8ToPath(*knownHosts)).lexically_normal() : sshDir / "known_hosts";
    const std::string keyTitle = title.value_or("gitz@" + (env.hostname.empty() ? std::string("computer") : env.hostname));
    const bool readOnly = !write;

    // A dry run does not ask gh; the real run does (token-source gh).
    TokenInfo token = findToken(env);
    const auto source = tokenSourceFor(ws);
    if (!source) return fail(err, source.error());
    const bool tokenFromGhLater = token.token.empty() && *source == TokenSource::Gh;
    if (tokenFromGhLater && !dryRun) {
        auto t = tokenFromGh(env, api);
        if (!t) return fail(err, t.error());
        token = std::move(*t);
    }
    if (token.token.empty() && !dryRun) {
        return fail(err, "adding a deploy key needs a GitHub token with admin rights on " + owner + "/" + repo +
                             " (" + tokenHint(ws) + ")");
    }

    fs::path pubFile = keyFile;
    pubFile += ".pub";
    std::error_code ec;
    const bool keyExists = fs::exists(keyFile, ec);
    out << std::format("Deploy key for {}/{} ({})\n", owner, repo, readOnly ? "read-only" : "read and write");
    out << "  key file   : " << pathToUtf8(keyFile) << (keyExists ? " (exists, reused)" : " (new " + keyType + " key)") << "\n";
    out << "  title      : " << keyTitle << "\n";
    if (!noSshConfig) {
        out << "  ssh config : " << pathToUtf8(configFile) << " (Host " << hostAlias << ")\n";
        out << "  known_hosts: " << pathToUtf8(knownFile) << " (" << sshHost << " keys from " << api << "/meta)\n";
    }
    if (dryRun) {
        out << "\nDry run: nothing was created or sent.\n";
        if (tokenFromGhLater) out << "Note: the real run takes the token from the GitHub CLI (gh auth token).\n";
        else if (token.token.empty()) out << "Note: no GitHub token is set; the real run needs one.\n";
        return kExitOk;
    }

    auto runner = env.makeRunner();
    auto pair = ensureKeyPair(keyFile, keyType, "gitz deploy key " + owner + "/" + repo, *runner);
    if (!pair) return fail(err, pair.error());
    out << "\n" << (pair->created ? "Created " : "Using ") << pathToUtf8(keyFile) << "\n";

    auto http = env.makeHttp();
    GitHubClient github(*http, api, token.token);
    // Already a deploy key here (a second run)? Then there is nothing to add.
    std::optional<DeployKey> existing;
    if (!pair->created) {
        if (auto keys = github.listDeployKeys(owner, repo)) {
            const std::string mine = keyBody(pair->publicKey);
            for (const auto& k : *keys) {
                if (keyBody(k.key) == mine) existing = k;
            }
        }
    }
    if (existing) {
        out << std::format("{}/{} already has this key as deploy key \"{}\" (id {}, {})\n", owner, repo,
                           existing->title, existing->id, existing->readOnly ? "read-only" : "read and write");
        if (existing->readOnly != readOnly) {
            err << "gitz: warning: the existing deploy key is " << (existing->readOnly ? "read-only" : "read and write")
                << "; GitHub cannot change that. Delete it on the repository's Settings > Deploy keys page and run "
                   "this again to change it.\n";
        }
    } else {
        auto added = github.addDeployKey(owner, repo, keyTitle, pair->publicKey, readOnly);
        if (!added) return fail(err, added.error());
        out << std::format("Added deploy key \"{}\" (id {}, {}) to {}/{}\n", added->title.empty() ? keyTitle : added->title,
                           added->id, added->readOnly ? "read-only" : "read and write", owner, repo);
    }

    if (!noSshConfig) {
        auto hostKeys = github.sshHostKeys();
        if (!hostKeys) {
            err << "gitz: warning: could not read GitHub's SSH host keys (" << hostKeys.error()
                << "); ssh will ask you to confirm " << sshHost << " on first use\n";
        } else {
            std::string knownText;
            if (fs::exists(knownFile, ec)) {
                auto t = readTextFile(knownFile);
                if (!t) return fail(err, t.error());
                knownText = *t;
            }
            const auto missing = missingKnownHosts(knownText, sshHost, *hostKeys);
            if (missing.empty()) {
                out << "known_hosts already has " << sshHost << "'s keys\n";
            } else {
                std::string text;
                for (const auto& line : missing) text += line + "\n";
                if (auto w = appendPrivateFile(knownFile, text); !w) return fail(err, w.error());
                out << "Added " << missing.size() << " " << sshHost << " host keys to " << pathToUtf8(knownFile) << "\n";
            }
        }

        std::string configText;
        if (fs::exists(configFile, ec)) {
            auto t = readTextFile(configFile);
            if (!t) return fail(err, t.error());
            configText = *t;
        }
        if (sshConfigHasHost(configText, hostAlias)) {
            out << "ssh config already has Host " << hostAlias << "; not changed (check it uses "
                << pathToUtf8(keyFile) << ")\n";
        } else {
            if (auto w = appendPrivateFile(configFile, sshConfigBlock(hostAlias, sshHost, keyFile)); !w) {
                return fail(err, w.error());
            }
            out << "Added Host " << hostAlias << " to " << pathToUtf8(configFile) << "\n";
        }
        out << "\nUse it with:\n"
            << "  git clone git@" << hostAlias << ":" << owner << "/" << repo << ".git\n"
            << "  git remote set-url origin git@" << hostAlias << ":" << owner << "/" << repo << ".git\n";
    } else {
        out << "\nUse it with:\n  GIT_SSH_COMMAND=\"ssh -i " << pathToUtf8(keyFile)
            << " -o IdentitiesOnly=yes\" git clone git@" << sshHost << ":" << owner << "/" << repo << ".git\n";
    }
    return kExitOk;
}

}  // namespace

int run(const std::vector<std::string>& argsIn, const Environment& env, std::ostream& out,
        std::ostream& err) {
    std::vector<std::string> args = argsIn;
    fs::path cwd = env.cwd;
    bool dashC = false;
    std::optional<std::string> colorText;

    // Global -C DIR and --color WHEN (may appear anywhere in the arguments).
    for (std::size_t i = 0; i < args.size();) {
        if (args[i] == "--color" || args[i].starts_with("--color=")) {
            if (args[i] == "--color" && i + 1 >= args.size()) return usage(err, "--color needs auto, always or never");
            const std::size_t used = args[i] == "--color" ? 2 : 1;
            colorText = used == 2 ? args[i + 1] : args[i].substr(8);
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i),
                       args.begin() + static_cast<std::ptrdiff_t>(i + used));
        } else if (args[i] == "-C") {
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

    const auto colorMode = colorText ? parseColorMode(*colorText) : ColorMode::Auto;
    if (!colorMode) return usage(err, "--color must be auto, always or never, not '" + *colorText + "'");
    const bool color = useColor(*colorMode, env.colorTerminal, env.getenv ? env.getenv("NO_COLOR") : std::nullopt,
                                env.getenv ? env.getenv("TERM") : std::nullopt);

    if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
        (args.empty() ? err : out) << kUsage;
        return args.empty() ? kExitUsage : kExitOk;
    }
    if (args[0] == "--version" || args[0] == "version") {
        out << "gitz " << kVersion << " (" << buildTarget() << ")\n"
            << "Author:  " << kAuthor << "\n"
            << "Company: " << kCompany << " (" << kCompanyUrl << ")\n";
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
    if (command == "clone") return cmdClone(rest, env, cwd, dashC, color, out, err);
    if (command == "pull") return cmdPull(rest, env, cwd, dashC, color, out, err);
    if (command == "check") return cmdCheck(rest, env, cwd, dashC, color, out, err);
    if (command == "local") return cmdLocal(rest, env, cwd, dashC, out, err);
    if (command == "config") return cmdConfig(rest, env, cwd, dashC, out, err);
    if (command == "deploy-key") return cmdDeployKey(rest, env, cwd, dashC, out, err);
    return usage(err, "unknown command: " + command);
}

}  // namespace gitz
