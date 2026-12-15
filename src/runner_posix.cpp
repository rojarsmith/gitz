// fork + execvp implementation of ProcessRunner (Linux / macOS).
#include "runner.h"
#include "utf8.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace gitz {
namespace {

class PosixProcessRunner final : public ProcessRunner {
public:
    std::expected<ProcessResult, std::string> run(const std::vector<std::string>& argv,
                                                  const std::filesystem::path& cwd) override {
        if (argv.empty()) return std::unexpected("no program given");
        int out[2];
        int status[2];  // reports a failed exec back to the parent
        if (pipe(out) != 0) return std::unexpected(std::string("pipe failed: ") + std::strerror(errno));
        if (pipe(status) != 0) {
            close(out[0]);
            close(out[1]);
            return std::unexpected(std::string("pipe failed: ") + std::strerror(errno));
        }
        fcntl(status[1], F_SETFD, FD_CLOEXEC);

        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        const std::string dir = cwd.native();

        const pid_t pid = fork();
        if (pid < 0) {
            for (int fd : {out[0], out[1], status[0], status[1]}) close(fd);
            return std::unexpected(std::string("fork failed: ") + std::strerror(errno));
        }
        if (pid == 0) {
            close(out[0]);
            close(status[0]);
            dup2(out[1], STDOUT_FILENO);
            dup2(out[1], STDERR_FILENO);
            close(out[1]);
            int err = 0;
            if (!dir.empty() && chdir(dir.c_str()) != 0) {
                err = errno;
            } else {
                execvp(args[0], args.data());
                err = errno;
            }
            [[maybe_unused]] auto n = write(status[1], &err, sizeof(err));
            _exit(127);
        }
        close(out[1]);
        close(status[1]);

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
