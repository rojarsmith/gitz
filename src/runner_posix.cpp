// fork + execvp implementation of ProcessRunner (Linux / macOS).
#include "runner.h"
#include "utf8.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace gitz {
namespace {

// Serializes "make the pipes, then fork": a child forked by another thread in
// between would inherit this call's pipe write end and keep it open, so this
// call would not see end-of-file until that other child exits. Every pipe is
// close-on-exec, and pipes are only made while this lock is held, so a child
// keeps nothing but its own stdout/stderr.
std::mutex& forkMutex() {
    static std::mutex m;
    return m;
}

bool closeOnExec(int fd) {
    return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

// environ with `extra` added (same names replaced). Built before fork,
// because the child may only call async-signal-safe functions.
struct EnvBlock {
    std::vector<std::string> strings;
    std::vector<char*> pointers;
};
EnvBlock makeEnv(const std::vector<std::pair<std::string, std::string>>& extra) {
    EnvBlock block;
    for (char** e = environ; e && *e; ++e) {
        const std::string entry = *e;
        const auto eq = entry.find('=');
        const std::string name = entry.substr(0, eq);
        bool replaced = false;
        for (const auto& [k, v] : extra) replaced = replaced || k == name;
        if (!replaced) block.strings.push_back(entry);
    }
    for (std::size_t i = 0; i < extra.size(); ++i) {
        bool overridden = false;  // a later entry with the same name wins
        for (std::size_t j = i + 1; j < extra.size(); ++j) overridden = overridden || extra[j].first == extra[i].first;
        if (!overridden) block.strings.push_back(extra[i].first + "=" + extra[i].second);
    }
    for (auto& s : block.strings) block.pointers.push_back(s.data());
    block.pointers.push_back(nullptr);
    return block;
}

class PosixProcessRunner final : public ProcessRunner {
public:
    using ProcessRunner::run;

    std::expected<ProcessResult, std::string> run(const std::vector<std::string>& argv,
                                                  const std::filesystem::path& cwd,
                                                  const RunOptions& options) override {
        if (argv.empty()) return std::unexpected("no program given");

        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        const std::string dir = cwd.native();
        EnvBlock env;
        if (!options.env.empty()) env = makeEnv(options.env);
        char** const childEnv = options.env.empty() ? nullptr : env.pointers.data();

        int out[2] = {-1, -1};
        int status[2] = {-1, -1};  // reports a failed exec back to the parent
        int nullIn = -1;
        int nullErr = -1;
        pid_t pid = -1;
        {
            std::lock_guard lock(forkMutex());
            auto closeAll = [&] {
                for (int fd : {out[0], out[1], status[0], status[1], nullIn, nullErr}) {
                    if (fd >= 0) close(fd);
                }
            };
            if (pipe(out) != 0 || !closeOnExec(out[0]) || !closeOnExec(out[1])) {
                const int e = errno;
                closeAll();
                return std::unexpected(std::string("pipe failed: ") + std::strerror(e));
            }
            if (pipe(status) != 0 || !closeOnExec(status[0]) || !closeOnExec(status[1])) {
                const int e = errno;
                closeAll();
                return std::unexpected(std::string("pipe failed: ") + std::strerror(e));
            }
            if (options.noStdin) {
                nullIn = open("/dev/null", O_RDONLY);
                if (nullIn < 0 || !closeOnExec(nullIn)) {
                    const int e = errno;
                    closeAll();
                    return std::unexpected(std::string("cannot open /dev/null: ") + std::strerror(e));
                }
            }

            if (options.discardStderr) {
                nullErr = open("/dev/null", O_WRONLY);
                if (nullErr < 0 || !closeOnExec(nullErr)) {
                    const int e = errno;
                    closeAll();
                    return std::unexpected(std::string("cannot open /dev/null: ") + std::strerror(e));
                }
            }

            pid = fork();
            if (pid < 0) {
                const int e = errno;
                closeAll();
                return std::unexpected(std::string("fork failed: ") + std::strerror(e));
            }
            if (pid == 0) {
                // dup2 clears close-on-exec on the new descriptors 0, 1 and 2.
                if (nullIn >= 0) dup2(nullIn, STDIN_FILENO);
                dup2(out[1], STDOUT_FILENO);
                dup2(nullErr >= 0 ? nullErr : out[1], STDERR_FILENO);
                int err = 0;
                if (!dir.empty() && chdir(dir.c_str()) != 0) {
                    err = errno;
                } else {
                    if (childEnv) environ = childEnv;
                    execvp(args[0], args.data());
                    err = errno;
                }
                [[maybe_unused]] auto n = write(status[1], &err, sizeof(err));
                _exit(127);
            }
            close(out[1]);
            close(status[1]);
            if (nullIn >= 0) close(nullIn);
            if (nullErr >= 0) close(nullErr);
        }

        ProcessResult result;
        char buf[4096];
        for (;;) {
            const ssize_t n = read(out[0], buf, sizeof(buf));
            if (n > 0) {
                result.output.append(buf, static_cast<std::size_t>(n));
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        close(out[0]);

        int execErr = 0;
        ssize_t got;
        do {
            got = read(status[0], &execErr, sizeof(execErr));
        } while (got < 0 && errno == EINTR);
        close(status[0]);

        int wstatus = 0;
        while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
        }
        if (got == static_cast<ssize_t>(sizeof(execErr))) {
            if (execErr == ENOENT) return std::unexpected("'" + argv[0] + "' was not found on PATH");
            return std::unexpected("cannot run '" + argv[0] + "' in " + pathToUtf8(cwd) + ": " +
                                   std::strerror(execErr));
        }
        result.exitCode = WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : 128 + WTERMSIG(wstatus);
        return result;
    }
};

}  // namespace

std::unique_ptr<ProcessRunner> makeDefaultProcessRunner() {
    return std::make_unique<PosixProcessRunner>();
}

}  // namespace gitz
