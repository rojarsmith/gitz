// gitz - working with local clones: clone, pull, check.
//
// Each repository in a list maps to one folder, <dir>/<repo name> (a flat
// layout). git does the work; gitz runs it through
// ProcessRunner and turns the outcome into one report row per repository.
#pragma once

#include "github.h"
#include "runner.h"
#include "repolist.h"

#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace gitz {

// One line of a report: "[STATUS] name  detail".
struct RepoResult {
    RepoResult() = default;
    RepoResult(std::string status_, std::string name_, std::string detail_, std::string output_ = {})
        : status(std::move(status_)), name(std::move(name_)), detail(std::move(detail_)), output(std::move(output_)) {}

    std::string status;  // OK, CLONED, EXISTS, FAILED, MISSING, NOT_A_GIT_REPO, ...
    std::string name;    // folder name (or path relative to the scanned folder)
    std::string detail;  // one line (git's message joined with " | " for git rows)
    // What git printed, unchanged, for rows that ran git (pull OK / FAILED,
    // clone FAILED). Terminals show a short form of it, report files all of it.
    std::string output;
};

using Progress = std::function<void(const RepoResult&)>;

// The folder each repository goes into. Repositories whose name is not a
// safe folder name, or that share a name with an earlier one in the list
// (possible with --affiliation), get a skip reason instead.
struct PlannedRepo {
    const Repo* repo = nullptr;
    std::string folder;
    std::string skipReason;  // non-empty: do not touch
};
std::vector<PlannedRepo> planFolders(const std::vector<Repo>& repos);

// True when `dir` holds a git repository (.git folder or file).
bool isGitRepo(const std::filesystem::path& dir);

struct CloneOptions {
    std::filesystem::path dir;  // where the folders go (created if missing)
    CloneProtocol protocol = CloneProtocol::Ssh;
    bool dryRun = false;
};
// Clones every repository whose folder does not exist yet.
// Rows: CLONED, WOULD_CLONE (dry run), EXISTS, FAILED, SKIPPED.
std::expected<std::vector<RepoResult>, std::string> cloneRepos(const std::vector<Repo>& repos,
                                                               const CloneOptions& options,
                                                               ProcessRunner& runner,
                                                               const Progress& progress = {});

// How many repositories `gitz pull` may update at the same time.
//
// GitHub publishes no limit on simultaneous git connections. The figure it
// does publish for git reads is a recommended maximum of 15 read operations
// (clone/fetch) per second per repository ("Repository limits" in the GitHub
// docs). gitz applies that figure to the whole run, not per repository, and
// uses 80% of it, so the hard cap is 12. The default is 1: one repository at
// a time, as before, and as tools such as Antora recommend for GitHub.
inline constexpr int kDefaultPullJobs = 1;
inline constexpr int kMaxPullJobs = 12;

struct PullOptions {
    bool ffOnly = false;
    // Repositories pulled at the same time, 1 to kMaxPullJobs (clamped).
    int jobs = kDefaultPullJobs;
    // With jobs > 1, git and ssh must not ask questions: several prompts at
    // once would fight over the keyboard. gitz then gives git an empty stdin,
    // sets GIT_TERMINAL_PROMPT=0 and, when this is true and the repository
    // has no core.sshCommand of its own, GIT_SSH_COMMAND="ssh -o BatchMode=yes"
    // (keys from ssh-agent still work; a key that needs a passphrase fails
    // with a clear message instead of hanging). The caller sets it to false
    // when GIT_SSH_COMMAND or GIT_SSH is already set.
    bool batchSsh = true;
};

// Number of jobs to use for a requested value: at least 1, at most kMaxPullJobs.
int clampPullJobs(long long requested);

// Runs "git pull" in every listed repository that has a local folder.
// Rows: OK, FAILED (with git's reason), NOT_A_GIT_REPO, MISSING, SKIPPED.
// The rows, and the calls to `progress` (except PULLING, which is only sent
// when jobs is 1), are always in list order, however many jobs run. One
// repository failing never stops the others.
std::expected<std::vector<RepoResult>, std::string> pullRepos(const std::vector<Repo>& repos,
                                                              const std::filesystem::path& dir,
                                                              const PullOptions& options, ProcessRunner& runner,
                                                              const Progress& progress = {});

// Finds git repositories anywhere under `root` (not inside .git folders,
// not following links, not descending into a repository once found).
std::vector<std::filesystem::path> findGitRepos(const std::filesystem::path& root);

// Runs "git pull" in every repository findGitRepos() finds (no list needed).
// Rows are in path order, as for pullRepos.
std::expected<std::vector<RepoResult>, std::string> pullAllUnder(const std::filesystem::path& root,
                                                                 const PullOptions& options, ProcessRunner& runner,
                                                                 const Progress& progress = {});

struct CheckResult {
    std::vector<RepoResult> rows;    // OK, MISSING, NOT_A_GIT_REPO, NO_REMOTE, REMOTE_MISMATCH, SKIPPED
    std::vector<RepoResult> extras;  // EXTRA: local git repositories not in the list
};
// Compares the list with the folders in `dir` and each clone's origin remote.
std::expected<CheckResult, std::string> checkRepos(const std::vector<Repo>& repos,
                                                   const std::filesystem::path& dir,
                                                   ProcessRunner& runner);

// The origin remote of a clone, or "" when it has none.
std::expected<std::string, std::string> originUrl(const std::filesystem::path& repoDir,
                                                  ProcessRunner& runner);

struct LocalFolder {
    std::string name;
    bool git = false;
};
// The direct sub-folders of `dir` (hidden ones skipped), sorted by name.
std::vector<LocalFolder> listLocalFolders(const std::filesystem::path& dir);

struct ReportInfo {
    std::string title;                                         // "GitHub Pull Report"
    std::vector<std::pair<std::string, std::string>> header;  // "Source list", "…"
};
// How rows are printed.
struct RowStyle {
    bool color = false;  // ANSI colors on the status tag (terminals only)
    // Terminal form: a FAILED row shows the key line(s) of git's message and
    // a hint; a pulled OK row shows a short "Fast-forward, 1 file changed".
    // Otherwise (report files) a FAILED row shows all of git's message.
    bool brief = false;
};

// Report: header lines, one row per repository, a Summary line and, when
// any repository failed, the list of failed ones. With the default style it
// is plain text (report files).
std::string formatReport(const ReportInfo& info, const std::vector<RepoResult>& rows,
                         const std::vector<RepoResult>& extras = {}, const RowStyle& style = {});
std::string summaryLine(const std::vector<RepoResult>& rows, const std::vector<RepoResult>& extras = {});
// "[STATUS]  name  detail" with the given column widths. A FAILED row is
// "[FAILED]  name" with its reason on the following, indented lines.
std::string formatRow(const RepoResult& row, std::size_t statusWidth, std::size_t nameWidth,
                      const RowStyle& style = {});
// "Failed (N):" and one line per FAILED row (name and the key line of its
// reason), ending with a newline; "" when nothing failed.
std::string failedList(const std::vector<RepoResult>& rows, const RowStyle& style = {});

}  // namespace gitz
