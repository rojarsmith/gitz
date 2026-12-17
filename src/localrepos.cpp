#include "localrepos.h"

#include "http.h"
#include "terminal.h"
#include "utf8.h"
#include "workspace.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

namespace fs = std::filesystem;

namespace gitz {

std::vector<PlannedRepo> planFolders(const std::vector<Repo>& repos) {
    std::vector<PlannedRepo> plan;
    std::map<std::string, std::string> taken;  // lower-case folder -> full name that took it
    for (const Repo& r : repos) {
        PlannedRepo p;
        p.repo = &r;
        p.folder = r.name;
        const std::string label = r.fullName.empty() ? r.name : r.fullName;
        if (!isSafeFolderName(r.name)) {
            p.skipReason = "not a safe folder name";
        } else if (auto it = taken.find(toLower(r.name)); it != taken.end()) {
            p.skipReason = "same folder name as " + it->second;
        } else {
            taken.emplace(toLower(r.name), label);
        }
        plan.push_back(std::move(p));
    }
    return plan;
}

bool isGitRepo(const fs::path& dir) {
    std::error_code ec;
    return fs::exists(dir / ".git", ec);
}

namespace {

void report(const Progress& progress, const RepoResult& row) {
    if (progress) progress(row);
}

bool isDirectory(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    return s;
}

std::expected<RepoResult, std::string> pullOne(const fs::path& repoDir, const std::string& name,
                                               const PullOptions& options, bool parallel, ProcessRunner& runner) {
    RunOptions run;
    if (parallel) {
        run.noStdin = true;
        run.env.emplace_back("GIT_TERMINAL_PROMPT", "0");
        if (options.batchSsh) {
            // Respect an ssh command the repository (or the user's git config) already chose.
            auto cfg = runner.run({"git", "config", "--get", "core.sshCommand"}, repoDir);
            if (!cfg) return std::unexpected(cfg.error());
            if (cfg->exitCode != 0 || trimmed(cfg->output).empty()) {
                run.env.emplace_back("GIT_SSH_COMMAND", "ssh -o BatchMode=yes");
            }
        }
    }
    std::vector<std::string> argv = {"git", "pull"};
    if (options.ffOnly) argv.push_back("--ff-only");
    auto r = runner.run(argv, repoDir, run);
    if (!r) return std::unexpected(r.error());
    std::string detail = oneLine(r->output);
    if (r->exitCode == 0) return RepoResult{"OK", name, detail.empty() ? "done" : detail, r->output};
    if (detail.empty()) detail = std::format("git pull exited with code {}", r->exitCode);
    return RepoResult{"FAILED", name, detail, r->output};
}

// One row of a pull: either already decided (MISSING, SKIPPED, ...) or a
// folder to run git pull in.
struct PullTask {
    fs::path dir;
    std::string name;
    std::optional<RepoResult> decided;
};

std::expected<std::vector<RepoResult>, std::string> runPulls(const std::vector<PullTask>& tasks,
                                                             const PullOptions& options, ProcessRunner& runner,
                                                             const Progress& progress) {
    const int jobs = clampPullJobs(options.jobs);
    std::vector<RepoResult> rows(tasks.size());

    if (jobs == 1) {
        for (std::size_t i = 0; i < tasks.size(); ++i) {
            const PullTask& t = tasks[i];
            if (t.decided) {
                rows[i] = *t.decided;
            } else {
                report(progress, {"PULLING", t.name, ""});
                auto r = pullOne(t.dir, t.name, options, false, runner);
                if (!r) return std::unexpected(r.error());
                rows[i] = std::move(*r);
            }
            report(progress, rows[i]);
        }
        return rows;
    }

    // Several at a time. Results are handed to `progress` in list order: a
    // finished row waits until every row before it has finished too.
    std::mutex m;
    std::vector<bool> done(tasks.size(), false);
    std::size_t nextToReport = 0;
    std::optional<std::string> fatal;  // git could not be started at all
    std::atomic<std::size_t> nextTask{0};
    std::atomic<bool> stop{false};

    auto publish = [&](std::size_t i, RepoResult row) {
        std::lock_guard lock(m);
        rows[i] = std::move(row);
        done[i] = true;
        while (nextToReport < tasks.size() && done[nextToReport]) report(progress, rows[nextToReport++]);
    };
    auto worker = [&] {
        for (;;) {
            const std::size_t i = nextTask.fetch_add(1);
            if (i >= tasks.size() || stop) return;
            const PullTask& t = tasks[i];
            if (t.decided) {
                publish(i, *t.decided);
                continue;
            }
            auto r = pullOne(t.dir, t.name, options, true, runner);
            if (!r) {
                std::lock_guard lock(m);
                if (!fatal) fatal = r.error();
                stop = true;
                return;
            }
            publish(i, std::move(*r));
        }
    };

    const auto toPull = static_cast<std::size_t>(std::ranges::count_if(tasks, [](const PullTask& t) { return !t.decided; }));
    const std::size_t threads = std::max<std::size_t>(1, std::min<std::size_t>(static_cast<std::size_t>(jobs), toPull));
    std::vector<std::thread> pool;
    pool.reserve(threads);
    for (std::size_t n = 0; n < threads; ++n) pool.emplace_back(worker);
    for (auto& th : pool) th.join();
    if (fatal) return std::unexpected(*fatal);
    return rows;
}

}  // namespace

std::expected<std::vector<RepoResult>, std::string> cloneRepos(const std::vector<Repo>& repos,
                                                               const CloneOptions& options,
                                                               ProcessRunner& runner,
                                                               const Progress& progress) {
    std::vector<RepoResult> rows;
    if (!options.dryRun) {
        std::error_code ec;
        fs::create_directories(options.dir, ec);
        if (ec) return std::unexpected("cannot create " + pathToUtf8(options.dir) + ": " + ec.message());
    }
    for (const PlannedRepo& p : planFolders(repos)) {
        RepoResult row{"", p.folder, ""};
        const std::string url = cloneUrlFor(*p.repo, options.protocol);
        const fs::path target = options.dir / utf8ToPath(p.folder);
        std::error_code ec;
        if (!p.skipReason.empty()) {
            row = {"SKIPPED", p.repo->name, p.skipReason};
        } else if (url.empty()) {
            row = {"SKIPPED", p.folder, "no clone URL in the list"};
        } else if (url.starts_with('-')) {
            row = {"SKIPPED", p.folder, "clone URL starts with '-': " + url};
        } else if (fs::exists(target, ec)) {
            row = {"EXISTS", p.folder, "folder already exists"};
        } else if (options.dryRun) {
            row = {"WOULD_CLONE", p.folder, url + " -> " + pathToUtf8(target)};
        } else {
            report(progress, {"CLONING", p.folder, url});
            auto r = runner.run({"git", "clone", "--", url, p.folder}, options.dir);
            if (!r) return std::unexpected(r.error());
            if (r->exitCode == 0) {
                row = {"CLONED", p.folder, url};
            } else {
                std::string detail = oneLine(r->output);
                row = {"FAILED", p.folder,
                       detail.empty() ? std::format("git clone exited with code {}", r->exitCode) : detail,
                       r->output};
            }
        }
        report(progress, row);
        rows.push_back(std::move(row));
    }
    return rows;
}

int clampPullJobs(long long requested) {
    if (requested < 1) return 1;
    if (requested > kMaxPullJobs) return kMaxPullJobs;
    return static_cast<int>(requested);
}

std::expected<std::vector<RepoResult>, std::string> pullRepos(const std::vector<Repo>& repos,
                                                              const fs::path& dir, const PullOptions& options,
                                                              ProcessRunner& runner, const Progress& progress) {
    std::vector<PullTask> tasks;
    for (const PlannedRepo& p : planFolders(repos)) {
        const fs::path repoDir = dir / utf8ToPath(p.folder);
        PullTask t{repoDir, p.folder, std::nullopt};
        if (!p.skipReason.empty()) {
            t.decided = RepoResult{"SKIPPED", p.repo->name, p.skipReason};
        } else if (!isDirectory(repoDir)) {
            t.decided = RepoResult{"MISSING", p.folder, "no local folder, nothing to pull"};
        } else if (!isGitRepo(repoDir)) {
            t.decided = RepoResult{"NOT_A_GIT_REPO", p.folder, "folder exists but is not a git repository"};
        }
        tasks.push_back(std::move(t));
    }
    return runPulls(tasks, options, runner, progress);
}

std::vector<fs::path> findGitRepos(const fs::path& root) {
    std::vector<fs::path> found;
    std::vector<fs::path> stack{root};
    while (!stack.empty()) {
        const fs::path dir = stack.back();
        stack.pop_back();
        if (isGitRepo(dir)) {
            found.push_back(dir);
            continue;
        }
        std::error_code ec;
        std::vector<fs::path> children;
        for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code ec2;
            if (it->is_symlink(ec2) || !it->is_directory(ec2)) continue;
            if (pathToUtf8(it->path().filename()) == ".git") continue;
            children.push_back(it->path());
        }
        std::ranges::sort(children, std::greater<>());  // stack: visit in name order
        for (auto& c : children) stack.push_back(std::move(c));
    }
    std::ranges::sort(found);
    return found;
}

std::expected<std::vector<RepoResult>, std::string> pullAllUnder(const fs::path& root, const PullOptions& options,
                                                                 ProcessRunner& runner, const Progress& progress) {
    std::vector<PullTask> tasks;
    for (const fs::path& repoDir : findGitRepos(root)) {
        const fs::path rel = repoDir.lexically_relative(root);
        std::string name = pathToUtf8(rel == "." || rel.empty() ? repoDir.filename() : rel);
        std::ranges::replace(name, '\\', '/');
        tasks.push_back({repoDir, std::move(name), std::nullopt});
    }
    return runPulls(tasks, options, runner, progress);
}

std::expected<std::string, std::string> originUrl(const fs::path& repoDir, ProcessRunner& runner) {
    // The URL as configured (not rewritten by url.<base>.insteadOf).
    auto r = runner.run({"git", "config", "--get", "remote.origin.url"}, repoDir);
    if (!r) return std::unexpected(r.error());
    if (r->exitCode != 0) return std::string{};
    std::string url = r->output;
    while (!url.empty() && (url.back() == '\n' || url.back() == '\r' || url.back() == ' ')) url.pop_back();
    return url;
}

std::expected<CheckResult, std::string> checkRepos(const std::vector<Repo>& repos, const fs::path& dir,
                                                   ProcessRunner& runner) {
    CheckResult result;
    std::set<std::string> expected;  // lower-case folder names in the list
    for (const PlannedRepo& p : planFolders(repos)) {
        if (!p.skipReason.empty()) {
            result.rows.push_back({"SKIPPED", p.repo->name, p.skipReason});
            continue;
        }
        expected.insert(toLower(p.folder));
        const fs::path repoDir = dir / utf8ToPath(p.folder);
        if (!isDirectory(repoDir)) {
            result.rows.push_back({"MISSING", p.folder, "no local folder"});
            continue;
        }
        if (!isGitRepo(repoDir)) {
            result.rows.push_back({"NOT_A_GIT_REPO", p.folder, "folder exists but is not a git repository"});
            continue;
        }
        auto url = originUrl(repoDir, runner);
        if (!url) return std::unexpected(url.error());
        if (url->empty()) {
            result.rows.push_back({"NO_REMOTE", p.folder, "git repository has no 'origin' remote"});
            continue;
        }
        const Repo& r = *p.repo;
        const bool match = (!r.sshUrl.empty() && sameRepo(*url, r.sshUrl)) ||
                           (!r.cloneUrl.empty() && sameRepo(*url, r.cloneUrl)) ||
                           (r.sshUrl.empty() && r.cloneUrl.empty() && !r.owner.empty() &&
                            sameRepo(*url, "https://github.com/" + r.owner + "/" + r.name));
        if (match) {
            result.rows.push_back({"OK", p.folder, *url});
        } else {
            result.rows.push_back({"REMOTE_MISMATCH", p.folder, "local remote is " + *url});
        }
    }
    for (const LocalFolder& f : listLocalFolders(dir)) {
        if (!f.git || expected.contains(toLower(f.name))) continue;
        auto url = originUrl(dir / utf8ToPath(f.name), runner);
        if (!url) return std::unexpected(url.error());
        result.extras.push_back({"EXTRA", f.name, "remote: " + (url->empty() ? "(no origin remote)" : *url)});
    }
    return result;
}

std::vector<LocalFolder> listLocalFolders(const fs::path& dir) {
    std::vector<LocalFolder> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (!it->is_directory(ec2)) continue;
        const std::string name = pathToUtf8(it->path().filename());
        if (name.starts_with('.')) continue;
        out.push_back({name, isGitRepo(it->path())});
    }
    std::ranges::sort(out, [](const LocalFolder& a, const LocalFolder& b) {
        return toLower(a.name) != toLower(b.name) ? toLower(a.name) < toLower(b.name) : a.name < b.name;
    });
    return out;
}

namespace {

void trimRight(std::string& s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
}

// The key line of a FAILED row's reason, for the list of failed repositories.
std::string firstReason(const RepoResult& row) {
    if (!row.output.empty()) {
        auto text = explainGitFailure(row.output);
        if (!text.lines.empty()) return text.lines.front();
    }
    return row.detail;
}

}  // namespace

std::string formatRow(const RepoResult& row, std::size_t statusWidth, std::size_t nameWidth,
                      const RowStyle& style) {
    // The padding is counted on the plain tag, so colors never shift columns.
    const std::string tag = "[" + row.status + "]";
    const std::size_t tagWidth = std::max(statusWidth + 2, tag.size());
    std::string s = paint(tag, toneFor(row.status), style.color) + std::string(tagWidth - tag.size() + 1, ' ');
    if (row.status != "FAILED") {
        std::string detail = row.detail;
        if (style.brief && row.status == "OK" && !row.output.empty()) {
            if (auto shortText = summarizeGitSuccess(row.output); !shortText.empty()) detail = shortText;
        }
        s += std::format("{:<{}} {}", row.name, nameWidth, detail);
        trimRight(s);
        return s;
    }
    s += row.name;
    trimRight(s);
    std::vector<std::string> reason;
    std::string hint;
    if (!row.output.empty()) {
        if (style.brief) {
            auto text = explainGitFailure(row.output);
            reason = std::move(text.lines);
            hint = std::move(text.hint);
        } else {
            reason = outputLines(row.output);
        }
    }
    if (reason.empty() && !row.detail.empty()) reason.push_back(row.detail);
    const std::string indent(tagWidth + 1, ' ');
    for (const auto& line : reason) s += "\n" + indent + line;
    if (!hint.empty()) s += "\n" + indent + "hint: " + hint;
    return s;
}

std::string failedList(const std::vector<RepoResult>& rows, const RowStyle& style) {
    std::size_t count = 0, width = 0;
    for (const auto& r : rows) {
        if (r.status != "FAILED") continue;
        ++count;
        width = std::max(width, r.name.size());
    }
    if (count == 0) return {};
    std::string s = paint(std::format("Failed ({}):", count), Tone::Red, style.color) + "\n";
    for (const auto& r : rows) {
        if (r.status != "FAILED") continue;
        std::string line = std::format("  {:<{}}  {}", r.name, width, firstReason(r));
        trimRight(line);
        s += line + "\n";
    }
    return s;
}

std::string summaryLine(const std::vector<RepoResult>& rows, const std::vector<RepoResult>& extras) {
    std::map<std::string, int> counts;
    for (const auto& r : rows) counts[r.status]++;
    std::string s = "Summary:";
    bool first = true;
    for (const auto& [status, n] : counts) {
        s += std::format("{} {} {}", first ? "" : ",", n, status);
        first = false;
    }
    if (!extras.empty()) {
        s += std::format("{} {} EXTRA", first ? "" : ",", extras.size());
        first = false;
    }
    if (first) s += " nothing to do";
    return s;
}

std::string formatReport(const ReportInfo& info, const std::vector<RepoResult>& rows,
                         const std::vector<RepoResult>& extras, const RowStyle& style) {
    std::size_t statusWidth = 0, nameWidth = 0;
    for (const auto& r : rows) {
        statusWidth = std::max(statusWidth, r.status.size());
        nameWidth = std::max(nameWidth, r.name.size());
    }
    std::string out = info.title + "\n";
    out += "Generated: " + nowUtcIso8601() + "\n";
    for (const auto& [k, v] : info.header) out += k + ": " + v + "\n";
    out += "\n";
    for (const auto& r : rows) out += formatRow(r, statusWidth, nameWidth, style) + "\n";
    if (!extras.empty()) {
        std::size_t extraWidth = 0;
        for (const auto& e : extras) extraWidth = std::max(extraWidth, e.name.size());
        out += "\nExtra local git repositories not in the list:\n";
        for (const auto& e : extras) out += formatRow(e, 5, extraWidth, style) + "\n";
    }
    out += "\n" + summaryLine(rows, extras) + "\n";
    if (const std::string failed = failedList(rows, style); !failed.empty()) out += "\n" + failed;
    return out;
}

}  // namespace gitz
