#include "localrepos.h"

#include "http.h"
#include "utf8.h"
#include "workspace.h"

#include <algorithm>
#include <format>
#include <map>
#include <set>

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

std::expected<RepoResult, std::string> pullOne(const fs::path& repoDir, const std::string& name, bool ffOnly,
                                               ProcessRunner& runner) {
    std::vector<std::string> argv = {"git", "pull"};
    if (ffOnly) argv.push_back("--ff-only");
    auto r = runner.run(argv, repoDir);
    if (!r) return std::unexpected(r.error());
    std::string detail = oneLine(r->output);
    if (r->exitCode == 0) return RepoResult{"OK", name, detail.empty() ? "done" : detail};
    if (detail.empty()) detail = std::format("git pull exited with code {}", r->exitCode);
    return RepoResult{"FAILED", name, detail};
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
                       detail.empty() ? std::format("git clone exited with code {}", r->exitCode) : detail};
            }
        }
        report(progress, row);
        rows.push_back(std::move(row));
    }
    return rows;
}

std::expected<std::vector<RepoResult>, std::string> pullRepos(const std::vector<Repo>& repos,
                                                              const fs::path& dir, bool ffOnly,
                                                              ProcessRunner& runner, const Progress& progress) {
    std::vector<RepoResult> rows;
    for (const PlannedRepo& p : planFolders(repos)) {
        const fs::path repoDir = dir / utf8ToPath(p.folder);
        RepoResult row;
        if (!p.skipReason.empty()) {
            row = {"SKIPPED", p.repo->name, p.skipReason};
        } else if (!isDirectory(repoDir)) {
            row = {"MISSING", p.folder, "no local folder, nothing to pull"};
        } else if (!isGitRepo(repoDir)) {
            row = {"NOT_A_GIT_REPO", p.folder, "folder exists but is not a git repository"};
        } else {
            report(progress, {"PULLING", p.folder, ""});
            auto r = pullOne(repoDir, p.folder, ffOnly, runner);
            if (!r) return std::unexpected(r.error());
            row = std::move(*r);
        }
        report(progress, row);
        rows.push_back(std::move(row));
    }
    return rows;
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

std::expected<std::vector<RepoResult>, std::string> pullAllUnder(const fs::path& root, bool ffOnly,
                                                                 ProcessRunner& runner, const Progress& progress) {
    std::vector<RepoResult> rows;
    for (const fs::path& repoDir : findGitRepos(root)) {
        const fs::path rel = repoDir.lexically_relative(root);
        std::string name = pathToUtf8(rel == "." || rel.empty() ? repoDir.filename() : rel);
        std::ranges::replace(name, '\\', '/');
        report(progress, {"PULLING", name, ""});
        auto r = pullOne(repoDir, name, ffOnly, runner);
        if (!r) return std::unexpected(r.error());
        report(progress, *r);
        rows.push_back(std::move(*r));
    }
    return rows;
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

std::string formatRow(const RepoResult& row, std::size_t statusWidth, std::size_t nameWidth) {
    std::string status = "[" + row.status + "]";
    std::string s = std::format("{:<{}} {:<{}} {}", status, statusWidth + 2, row.name, nameWidth, row.detail);
    while (!s.empty() && s.back() == ' ') s.pop_back();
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
                         const std::vector<RepoResult>& extras) {
    std::size_t statusWidth = 0, nameWidth = 0;
    for (const auto& r : rows) {
        statusWidth = std::max(statusWidth, r.status.size());
        nameWidth = std::max(nameWidth, r.name.size());
    }
    std::string out = info.title + "\n";
    out += "Generated: " + nowUtcIso8601() + "\n";
    for (const auto& [k, v] : info.header) out += k + ": " + v + "\n";
    out += "\n";
    for (const auto& r : rows) out += formatRow(r, statusWidth, nameWidth) + "\n";
    if (!extras.empty()) {
        std::size_t extraWidth = 0;
        for (const auto& e : extras) extraWidth = std::max(extraWidth, e.name.size());
        out += "\nExtra local git repositories not in the list:\n";
        for (const auto& e : extras) out += formatRow(e, 5, extraWidth) + "\n";
    }
    out += "\n" + summaryLine(rows, extras) + "\n";
    return out;
}

}  // namespace gitz
