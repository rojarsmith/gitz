#include "workspace.h"

#include "utf8.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;
using nlohmann::json;

namespace gitz {

fs::path Workspace::reposPath() const {
    const fs::path p = utf8ToPath(config.reposDir);
    return p.is_absolute() ? p : root / p;
}

std::string nowUtcIso8601() {
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", now);
}

std::expected<void, std::string> writeFileAtomic(const fs::path& file, const std::string& content) {
    fs::path tmp = file;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return std::unexpected("cannot write " + pathToUtf8(tmp));
        out << content;
        out.close();
        if (!out) return std::unexpected("cannot write " + pathToUtf8(tmp));
    }
    std::error_code ec;
    fs::rename(tmp, file, ec);  // replaces an existing file on both POSIX and Windows
    if (ec) {
        fs::remove(tmp, ec);
        return std::unexpected("cannot replace " + pathToUtf8(file));
    }
    return {};
}

static json toJson(const WorkspaceConfig& c) {
    return json{
        {"version", c.version},
        {"name", c.name},
        {"repos_dir", c.reposDir},
        {"github", {{"api_url", c.githubApiUrl}, {"default_owner", c.defaultOwner}, {"affiliation", c.affiliation},
                    {"visibility", c.visibility}, {"token_source", c.tokenSource}}},
        {"clone_protocol", c.cloneProtocol},
        {"pull_jobs", c.pullJobs},
        {"created_at", c.createdAt},
    };
}

std::expected<WorkspaceConfig, std::string> loadConfig(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::unexpected("cannot read " + pathToUtf8(file));
    std::stringstream ss;
    ss << in.rdbuf();

    const json j = json::parse(ss.str(), nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) {
        return std::unexpected(pathToUtf8(file) + " is not valid JSON");
    }
    WorkspaceConfig c;
    c.version = j.value("version", 0);
    if (c.version < 1 || c.version > kConfigVersion) {
        return std::unexpected(std::format("{}: unsupported config version {} (this gitz supports {})",
                                           pathToUtf8(file), c.version, kConfigVersion));
    }
    c.name = j.value("name", std::string{});
    c.reposDir = j.value("repos_dir", std::string{"repos"});
    c.createdAt = j.value("created_at", std::string{});
    if (auto gh = j.find("github"); gh != j.end() && gh->is_object()) {
        c.githubApiUrl = gh->value("api_url", std::string{kDefaultApiUrl});
        c.defaultOwner = gh->value("default_owner", std::string{});
        c.affiliation = gh->value("affiliation", std::string{"owner"});
        c.visibility = gh->value("visibility", std::string{"all"});
        c.tokenSource = gh->value("token_source", std::string{"env"});
    }
    c.cloneProtocol = j.value("clone_protocol", std::string{"ssh"});
    if (auto jobs = j.find("pull_jobs"); jobs != j.end()) {
        if (!jobs->is_number_integer()) {
            return std::unexpected(pathToUtf8(file) + ": pull_jobs must be a whole number");
        }
        const auto n = jobs->get<long long>();
        c.pullJobs = n < 1 ? 1 : (n > 1000 ? 1000 : static_cast<int>(n));
    }
    if (c.affiliation.empty()) c.affiliation = "owner";
    if (c.visibility.empty()) c.visibility = "all";
    if (c.tokenSource.empty()) c.tokenSource = "env";
    if (c.cloneProtocol.empty()) c.cloneProtocol = "ssh";
    if (c.githubApiUrl.empty()) c.githubApiUrl = kDefaultApiUrl;
    if (c.reposDir.empty()) c.reposDir = "repos";
    return c;
}

std::expected<void, std::string> saveConfig(const fs::path& file, const WorkspaceConfig& config) {
    return writeFileAtomic(file, toJson(config).dump(2) + "\n");
}

std::expected<Workspace, std::string> initWorkspace(const InitOptions& options) {
    std::error_code ec;
    fs::path dir = options.dir.empty() ? fs::current_path() : options.dir;
    dir = fs::absolute(dir, ec).lexically_normal();
    if (ec) return std::unexpected("invalid directory: " + pathToUtf8(options.dir));
    // "C:\work\" normalizes to "C:\work\" with an empty filename; drop it.
    if (!dir.has_filename() && dir.has_parent_path() && dir != dir.root_path()) {
        dir = dir.parent_path();
    }

    if (fs::exists(dir, ec) && !fs::is_directory(dir, ec)) {
        return std::unexpected(pathToUtf8(dir) + " exists and is not a directory");
    }

    Workspace ws;
    ws.root = dir;
    if (fs::exists(ws.configPath(), ec)) {
        return std::unexpected("already a gitz workspace: " + pathToUtf8(dir));
    }

    // A workspace inside another workspace would make "which one am I in?"
    // ambiguous, so refuse it.
    if (auto parent = findWorkspace(dir.parent_path()); parent && *parent) {
        return std::unexpected("cannot create a workspace inside another workspace: " +
                               pathToUtf8((*parent)->root));
    }

    ws.config.name = options.name.empty() ? pathToUtf8(dir.filename()) : options.name;
    ws.config.reposDir = options.reposDir.empty() ? "repos" : options.reposDir;
    ws.config.githubApiUrl = options.githubApiUrl.empty() ? kDefaultApiUrl : options.githubApiUrl;
    ws.config.defaultOwner = options.defaultOwner;
    ws.config.createdAt = nowUtcIso8601();

    for (const fs::path& d : {ws.metaDir(), ws.cacheDir(), ws.reposPath()}) {
        fs::create_directories(d, ec);
        if (ec) return std::unexpected("cannot create " + pathToUtf8(d) + ": " + ec.message());
    }
    if (auto saved = saveConfig(ws.configPath(), ws.config); !saved) {
        return std::unexpected(saved.error());
    }
    return ws;
}

std::expected<std::optional<Workspace>, std::string> findWorkspace(fs::path start) {
    std::error_code ec;
    start = fs::absolute(start, ec).lexically_normal();
    if (ec) return std::optional<Workspace>{};
    for (fs::path dir = start;; dir = dir.parent_path()) {
        const fs::path cfg = dir / kWorkspaceDirName / kConfigFileName;
        if (fs::is_regular_file(cfg, ec)) {
            auto config = loadConfig(cfg);
            if (!config) return std::unexpected(config.error());
            return std::optional<Workspace>{Workspace{dir, *config}};
        }
        if (dir == dir.parent_path() || dir.empty()) break;  // reached the root
    }
    return std::optional<Workspace>{};
}

std::vector<fs::path> findChildWorkspaces(const fs::path& dir) {
    std::vector<fs::path> found;
    std::error_code ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (it->is_directory(ec2) && fs::is_regular_file(it->path() / kWorkspaceDirName / kConfigFileName, ec2)) {
            found.push_back(it->path());
        }
    }
    std::ranges::sort(found);
    return found;
}

}  // namespace gitz
