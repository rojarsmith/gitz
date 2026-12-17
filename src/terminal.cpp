#include "terminal.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#else
#include <unistd.h>
#endif

namespace gitz {

std::optional<ColorMode> parseColorMode(const std::string& text) {
    if (text == "auto") return ColorMode::Auto;
    if (text == "always") return ColorMode::Always;
    if (text == "never") return ColorMode::Never;
    return std::nullopt;
}

#ifdef _WIN32
namespace {

HANDLE g_console = nullptr;
DWORD g_consoleMode = 0;

void restoreConsoleMode() {
    if (g_console) SetConsoleMode(g_console, g_consoleMode);
}

// Git Bash's mintty (and other MSYS / Cygwin terminals) give programs a
// named pipe instead of a console. Its name looks like
// \msys-1888ae32e00d56aa-pty0-to-master. git for Windows checks the same.
bool isMsysTerminal(HANDLE h) {
    if (GetFileType(h) != FILE_TYPE_PIPE) return false;
    alignas(FILE_NAME_INFO) char buf[sizeof(FILE_NAME_INFO) + MAX_PATH * sizeof(WCHAR)] = {};
    auto* info = reinterpret_cast<FILE_NAME_INFO*>(buf);
    if (!GetFileInformationByHandleEx(h, FileNameInfo, info, sizeof(buf) - sizeof(WCHAR))) return false;
    const std::wstring name(info->FileName, info->FileNameLength / sizeof(WCHAR));
    const bool msys = name.find(L"msys-") != std::wstring::npos || name.find(L"cygwin-") != std::wstring::npos;
    return msys && name.find(L"-pty") != std::wstring::npos && name.find(L"-master") != std::wstring::npos;
}

}  // namespace
#endif

bool prepareColorTerminal() {
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == nullptr || h == INVALID_HANDLE_VALUE) return false;
    DWORD mode = 0;
    if (GetConsoleMode(h, &mode)) {
        if (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) return true;  // Windows Terminal, PowerShell 7, ...
        // Windows 10 and later: turn it on (and back off when gitz ends).
        // Older consoles refuse, and gitz prints without colors.
        if (!SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) return false;
        g_console = h;
        g_consoleMode = mode;
        std::atexit(restoreConsoleMode);
        return true;
    }
    return isMsysTerminal(h);
#else
    return isatty(STDOUT_FILENO) != 0;
#endif
}

bool useColor(ColorMode mode, bool terminal, const std::optional<std::string>& noColor,
              const std::optional<std::string>& term) {
    if (mode == ColorMode::Always) return true;
    if (mode == ColorMode::Never) return false;
    if (noColor && !noColor->empty()) return false;
    if (term && *term == "dumb") return false;
    return terminal;
}

Tone toneFor(const std::string& status) {
    if (status == "OK" || status == "CLONED") return Tone::Green;
    if (status == "FAILED") return Tone::Red;
    if (status == "SKIPPED" || status == "MISSING" || status == "NOT_A_GIT_REPO" || status == "NO_REMOTE" ||
        status == "REMOTE_MISMATCH" || status == "EXTRA") {
        return Tone::Yellow;
    }
    return Tone::None;
}

std::string paint(const std::string& text, Tone tone, bool color) {
    if (!color || tone == Tone::None) return text;
    const char* code = tone == Tone::Green ? "\x1b[32m" : tone == Tone::Red ? "\x1b[1;31m" : "\x1b[33m";
    return code + text + "\x1b[0m";
}

namespace {

struct Line {
    std::string text;      // without leading / trailing blanks
    bool indented = false;  // started with a tab or spaces (git's file lists)
};

std::vector<Line> splitLines(const std::string& output) {
    std::vector<Line> lines;
    std::size_t pos = 0;
    while (pos <= output.size()) {
        auto end = output.find_first_of("\r\n", pos);
        if (end == std::string::npos) end = output.size();
        const std::string raw = output.substr(pos, end - pos);
        pos = end + 1;
        const auto first = raw.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        lines.push_back({raw.substr(first, raw.find_last_not_of(" \t") - first + 1), first > 0});
    }
    return lines;
}

// Cuts text to at most maxLength bytes without splitting a UTF-8 character.
std::string cut(std::string text, std::size_t maxLength) {
    if (text.size() <= maxLength) return text;
    std::size_t at = maxLength;
    while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) --at;
    text.resize(at);
    while (!text.empty() && text.back() == ' ') text.pop_back();
    return text + "...";
}

bool has(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

bool startsWithAny(std::string_view text, std::initializer_list<std::string_view> prefixes) {
    return std::ranges::any_of(prefixes, [&](std::string_view p) { return text.starts_with(p); });
}

// Lines that never explain a failure on their own.
bool isNoise(std::string_view t) {
    return startsWithAny(t, {"Aborting", "Updating ", "Please commit your changes", "Please move or remove them",
                             "Please make sure you have the correct access rights", "and the repository exists",
                             "hint:", "From ", "* branch", "* [new", "Cloning into", "Auto-merging",
                             "Automatic merge failed", "Fast-forward", "Already up to date"}) ||
           t == "fatal: Could not read from remote repository.";
}

// "a, b, c and 2 more"
std::string fileList(const std::vector<std::string>& files) {
    constexpr std::size_t kShown = 5;
    std::string s;
    for (std::size_t i = 0; i < files.size() && i < kShown; ++i) s += (i ? ", " : "") + files[i];
    if (files.size() > kShown) s += std::format(" and {} more", files.size() - kShown);
    return s;
}

constexpr std::size_t kLineLength = 200;

FailureText make(std::string line, std::string hint) {
    return FailureText{{cut(std::move(line), kLineLength)}, std::move(hint)};
}

}  // namespace

FailureText explainGitFailure(const std::string& output) {
    const auto lines = splitLines(output);
    if (lines.empty()) return {};
    const auto find = [&](std::initializer_list<std::string_view> parts) -> const Line* {
        for (const Line& l : lines) {
            for (std::string_view p : parts) {
                if (has(l.text, p)) return &l;
            }
        }
        return nullptr;
    };

    // Local changes (or untracked files) in the way of the merge.
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!has(lines[i].text, "would be overwritten by")) continue;
        std::vector<std::string> files;
        for (std::size_t j = i + 1; j < lines.size() && lines[j].indented; ++j) files.push_back(lines[j].text);
        const bool untracked = has(lines[i].text, "untracked working tree files");
        std::string text = untracked ? "Untracked files would be overwritten" : "Uncommitted changes would be overwritten";
        if (!files.empty()) text += ": " + fileList(files);
        return make(std::move(text), untracked ? "move or delete those files, then pull again"
                                               : "commit or stash them (git stash) in that folder, then pull again");
    }

    // A merge that stopped with conflicts.
    std::vector<std::string> conflicts;
    for (const Line& l : lines) {
        if (!l.text.starts_with("CONFLICT")) continue;
        const auto at = l.text.find("Merge conflict in ");
        conflicts.push_back(at == std::string::npos ? l.text : l.text.substr(at + 18));
    }
    if (!conflicts.empty()) {
        return make("Merge conflict in " + fileList(conflicts),
                    "fix the files and commit in that folder, or undo with git merge --abort");
    }

    if (find({"Not possible to fast-forward", "divergent branches", "have diverged"})) {
        return make("Local and remote branches have diverged",
                    "in that folder, run git pull --rebase or git pull --no-rebase");
    }
    if (find({"There is no tracking information for the current branch"})) {
        return make("The current branch has no upstream branch",
                    "in that folder, run git branch --set-upstream-to=origin/<branch>");
    }
    if (find({"You are not currently on a branch"})) {
        return make("Not on a branch (detached HEAD)", "check out a branch in that folder");
    }
    if (find({"no such ref was fetched", "couldn't find remote ref"})) {
        return make("The branch it follows no longer exists on the remote",
                    "check out another branch or set a new upstream in that folder");
    }

    // Access.
    if (const Line* l = find({"Permission denied (publickey"})) {
        return make(l->text, "add your SSH key to GitHub, and to ssh-agent when it has a passphrase");
    }
    if (const Line* l = find({"Host key verification failed"})) {
        return make(l->text, "run ssh -T git@github.com once to accept GitHub's host key");
    }
    if (find({"terminal prompts disabled", "could not read Username", "could not read Password"})) {
        return make("git needed a user name or password but could not ask",
                    "store the credentials in a credential helper, or pull with -j 1");
    }
    if (find({"Repository not found", "' not found"})) {
        return make("Repository not found on the remote",
                    "it may have been renamed or deleted, or this account lost access");
    }

    // The network or the SSH connection.
    if (const Line* l = find({"kex_exchange_identification", "Connection closed by", "Connection reset",
                              "Connection refused", "Connection timed out", "Operation timed out",
                              "Could not resolve host", "Software caused connection abort", "Network is unreachable",
                              "No route to host", "Failed to connect", "early EOF", "RPC failed",
                              "unexpected disconnect", "Could not connect"})) {
        return make(l->text, "network or connection problem; run the command again");
    }

    // Anything else: git's error lines, or the first lines that say something.
    FailureText text;
    for (const Line& l : lines) {
        if (text.lines.size() == 2) break;
        if (startsWithAny(l.text, {"error:", "fatal:", "ERROR:"}) && !isNoise(l.text)) {
            text.lines.push_back(cut(l.text, kLineLength));
        }
    }
    for (const Line& l : lines) {
        if (!text.lines.empty()) break;
        if (!isNoise(l.text)) text.lines.push_back(cut(l.text, kLineLength));
    }
    if (text.lines.empty()) text.lines.push_back(cut(lines.front().text, kLineLength));
    return text;
}

std::string summarizeGitSuccess(const std::string& output) {
    const auto lines = splitLines(output);
    std::string how, changed;
    for (const Line& l : lines) {
        if (l.text.starts_with("Already up to date") || l.text.starts_with("Already up-to-date")) {
            return "Already up to date.";
        }
        if (l.text == "Fast-forward") how = "Fast-forward";
        else if (l.text.starts_with("Merge made by")) how = "Merged";
        else if (l.text.starts_with("Successfully rebased")) how = "Rebased";
        if (has(l.text, " changed") && (has(l.text, " file changed") || has(l.text, " files changed"))) {
            changed = l.text;
        }
    }
    if (how.empty()) return changed;
    return changed.empty() ? how : how + ", " + changed;
}

std::vector<std::string> outputLines(const std::string& output, std::size_t maxLines, std::size_t maxLength) {
    std::vector<std::string> out;
    const auto lines = splitLines(output);
    for (const Line& l : lines) {
        if (out.size() == maxLines) {
            out.push_back(std::format("... ({} more lines)", lines.size() - maxLines));
            break;
        }
        out.push_back((l.indented ? "    " : "") + cut(l.text, maxLength));
    }
    return out;
}

}  // namespace gitz
