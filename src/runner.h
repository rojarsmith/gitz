// gitz - running external programs (git, ssh-keygen).
//
// Commands that work on local clones run the system's git. They go through
// this small interface so tests can replace it, the same way HTTP goes
// through HttpClient:
//   - Windows: CreateProcessW (runner_win.cpp)
//   - Linux / macOS: fork + execvp (runner_posix.cpp)
// Programs are started directly with an argument list, never through a
// shell, so repository names and paths are never interpreted as commands.
#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gitz {

// How a program is started. The defaults match an interactive run: the
// program shares gitz's stdin, so git and ssh can ask for a password.
struct RunOptions {
    // Give the program an empty stdin (the null device) instead of gitz's.
    // Used when several programs run at the same time, so they never compete
    // for the keyboard.
    bool noStdin = false;
    // Send the program's stderr to the null device, so `output` holds its
    // stdout only. Used when the output is a value to read (gh auth token).
    bool discardStderr = false;
    // Environment variables to set (or replace) for this program only.
    std::vector<std::pair<std::string, std::string>> env;
};

struct ProcessResult {
    int exitCode = 0;
    std::string output;  // stdout and stderr together, in the order written
                         // (stdout only with RunOptions::discardStderr)
};

class ProcessRunner {
public:
    virtual ~ProcessRunner() = default;

    // Runs argv[0] (looked up on PATH) with the remaining arguments in `cwd`
    // and waits for it. stdin is inherited, so ssh can still ask for a key
    // passphrase. Returns an error string only when the program could not be
    // started (for example, it is not installed).
    //
    // The default runners may be called from several threads at once: each
    // child process gets only its own pipe ends, never another call's.
    virtual std::expected<ProcessResult, std::string> run(const std::vector<std::string>& argv,
                                                          const std::filesystem::path& cwd,
                                                          const RunOptions& options) = 0;

    std::expected<ProcessResult, std::string> run(const std::vector<std::string>& argv,
                                                  const std::filesystem::path& cwd) {
        return run(argv, cwd, RunOptions{});
    }
};

std::unique_ptr<ProcessRunner> makeDefaultProcessRunner();

// Quotes one argument for a Windows command line so that the C runtime's
// argument parser gives it back unchanged (exposed for tests).
std::string quoteWindowsArg(const std::string& arg);

// Joins git's (possibly multi-line) output into one line: "a | b | c",
// cut to maxLength characters. Used for one-row-per-repo reports.
std::string oneLine(const std::string& output, std::size_t maxLength = 500);

}  // namespace gitz
