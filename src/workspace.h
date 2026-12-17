// gitz - workspace.
//
// A gitz workspace is a directory that will hold many git repositories.
// `gitz init` turns a directory into one by creating:
//
//   <workspace>/
//     .gitz/
//       config.json   workspace settings (see WorkspaceConfig)
//       cache/        saved repo lists (`gitz list --save`)
//       reports/      last pull / check reports
//     repos/          clones (`gitz clone`), one folder per repository
//
// Any gitz command run inside the workspace (or a sub-directory of it) finds
// it by walking up the directory tree looking for .gitz/config.json, the same
// way git finds its .git directory.
#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace gitz {

inline constexpr int kConfigVersion = 1;
inline constexpr const char* kWorkspaceDirName = ".gitz";
inline constexpr const char* kConfigFileName = "config.json";
inline constexpr const char* kDefaultApiUrl = "https://api.github.com";

struct WorkspaceConfig {
    int version = kConfigVersion;
    std::string name;                     // defaults to the directory name
    std::string reposDir = "repos";       // relative to the workspace root
    std::string githubApiUrl = kDefaultApiUrl;
    std::string defaultOwner;             // GitHub account used when none is given
    std::string affiliation = "owner";    // list: which of your own repos (see ListOptions)
    std::string visibility = "all";       // list, clone, pull, check: "all", "public" or "private"
    std::string tokenSource = "env";      // where the GitHub token comes from: "env" or "gh"
    std::string cloneProtocol = "ssh";    // clone: "ssh" or "https"
    int pullJobs = 1;                     // pull: repositories updated at the same time
                                          // (clamped to kMaxPullJobs when used)
    std::string createdAt;                // ISO 8601, UTC
};

struct Workspace {
    std::filesystem::path root;  // directory that contains .gitz/
    WorkspaceConfig config;

    [[nodiscard]] std::filesystem::path metaDir() const { return root / kWorkspaceDirName; }
    [[nodiscard]] std::filesystem::path configPath() const { return metaDir() / kConfigFileName; }
    [[nodiscard]] std::filesystem::path cacheDir() const { return metaDir() / "cache"; }
    [[nodiscard]] std::filesystem::path reportsDir() const { return metaDir() / "reports"; }
    [[nodiscard]] std::filesystem::path reposPath() const;
};

struct InitOptions {
    std::filesystem::path dir;        // directory to initialize (created if missing)
    std::string name;                 // empty: use the directory name
    std::string defaultOwner;         // optional
    std::string reposDir = "repos";
    std::string githubApiUrl = kDefaultApiUrl;
};

// Creates a new workspace. Fails if `dir` is already a workspace.
std::expected<Workspace, std::string> initWorkspace(const InitOptions& options);

// Walks up from `start` to find the nearest workspace. Returns std::nullopt
// when there is none; returns an error when one is found but is unreadable.
std::expected<std::optional<Workspace>, std::string> findWorkspace(std::filesystem::path start);

// Lists the direct sub-folders of `dir` that are workspace roots (sorted).
// Used only to give a helpful hint when no workspace is found from `dir`.
std::vector<std::filesystem::path> findChildWorkspaces(const std::filesystem::path& dir);

std::expected<WorkspaceConfig, std::string> loadConfig(const std::filesystem::path& file);
std::expected<void, std::string> saveConfig(const std::filesystem::path& file,
                                            const WorkspaceConfig& config);

// Writes text to `file` via a temporary file + rename, so a crash never leaves
// a half-written file behind.
std::expected<void, std::string> writeFileAtomic(const std::filesystem::path& file,
                                                 const std::string& content);

std::string nowUtcIso8601();

}  // namespace gitz
