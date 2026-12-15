// CreateProcessW implementation of ProcessRunner (Windows).
#include "runner.h"
#include "utf8.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <format>

namespace gitz {
namespace {

struct OwnedHandle {
    HANDLE h = nullptr;
    OwnedHandle() = default;
    OwnedHandle(const OwnedHandle&) = delete;
    OwnedHandle& operator=(const OwnedHandle&) = delete;
    ~OwnedHandle() { reset(); }
    void reset() {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = nullptr;
    }
};

class WinProcessRunner final : public ProcessRunner {
public:
    std::expected<ProcessResult, std::string> run(const std::vector<std::string>& argv,
                                                  const std::filesystem::path& cwd) override {
        if (argv.empty()) return std::unexpected("no program given");

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        OwnedHandle readEnd, writeEnd;
        if (!CreatePipe(&readEnd.h, &writeEnd.h, &sa, 0)) {
            return std::unexpected(std::format("CreatePipe failed (error {})", GetLastError()));
        }
        SetHandleInformation(readEnd.h, HANDLE_FLAG_INHERIT, 0);

        std::string commandLine;
        for (const auto& a : argv) {
            if (!commandLine.empty()) commandLine += ' ';
            commandLine += quoteWindowsArg(a);
        }
        std::wstring wcmd = utf8ToWide(commandLine);
        const std::wstring wdir = cwd.wstring();

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = writeEnd.h;
        si.hStdError = writeEnd.h;
        PROCESS_INFORMATION pi{};
        // lpApplicationName is null so the program is searched on PATH
        // (git.exe, ssh-keygen.exe).
        if (!CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, 0, nullptr,
                            wdir.empty() ? nullptr : wdir.c_str(), &si, &pi)) {
            const DWORD code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
                if (!wdir.empty() && GetFileAttributesW(wdir.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    return std::unexpected("folder not found: " + pathToUtf8(cwd));
                }
                return std::unexpected("'" + argv[0] + "' was not found on PATH");
            }
            return std::unexpected(std::format("cannot run '{}' (Windows error {})", argv[0], code));
        }
        writeEnd.reset();  // so ReadFile sees end-of-file when the child exits

        ProcessResult result;
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(readEnd.h, buf, sizeof(buf), &n, nullptr) && n > 0) {
            result.output.append(buf, n);
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD exitCode = 0;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        result.exitCode = static_cast<int>(exitCode);
        return result;
    }
};

}  // namespace

std::unique_ptr<ProcessRunner> makeDefaultProcessRunner() {
    return std::make_unique<WinProcessRunner>();
}

}  // namespace gitz
