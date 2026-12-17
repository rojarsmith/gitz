// CreateProcessW implementation of ProcessRunner (Windows).
#include "runner.h"
#include "utf8.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <format>
#include <mutex>
#include <string>
#include <vector>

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

// Serializes "make an inheritable pipe, start the child, close our copy of
// the write end". CreateProcessW hands every inheritable handle to the child,
// so without this a child started by another thread could keep this call's
// write end open and this call would not see end-of-file until that other
// child exits.
std::mutex& spawnMutex() {
    static std::mutex m;
    return m;
}

bool sameName(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()),
                                TRUE) == CSTR_EQUAL;
}

// This process's environment block with `extra` added (names compared
// without case, as Windows does).
std::wstring makeEnvBlock(const std::vector<std::pair<std::string, std::string>>& extra) {
    std::vector<std::pair<std::wstring, std::wstring>> add;  // a later entry with the same name wins
    for (const auto& [k, v] : extra) {
        std::wstring name = utf8ToWide(k);
        std::erase_if(add, [&](const auto& e) { return sameName(e.first, name); });
        add.push_back({std::move(name), utf8ToWide(v)});
    }
    std::wstring block;
    if (wchar_t* env = GetEnvironmentStringsW()) {
        for (const wchar_t* p = env; *p; p += wcslen(p) + 1) {
            const std::wstring entry = p;
            // Entries like "=C:=C:\dir" start with '='; the name ends at the next one.
            const auto eq = entry.find(L'=', 1);
            const std::wstring name = entry.substr(0, eq);
            bool replaced = false;
            for (const auto& [k, v] : add) replaced = replaced || sameName(k, name);
            if (!replaced) {
                block += entry;
                block.push_back(L'\0');
            }
        }
        FreeEnvironmentStringsW(env);
    }
    for (const auto& [k, v] : add) {
        block += k + L"=" + v;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

class WinProcessRunner final : public ProcessRunner {
public:
    using ProcessRunner::run;

    std::expected<ProcessResult, std::string> run(const std::vector<std::string>& argv,
                                                  const std::filesystem::path& cwd,
                                                  const RunOptions& options) override {
        if (argv.empty()) return std::unexpected("no program given");

        std::unique_lock lock(spawnMutex());
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        OwnedHandle readEnd, writeEnd, nullIn, nullErr;
        if (!CreatePipe(&readEnd.h, &writeEnd.h, &sa, 0)) {
            return std::unexpected(std::format("CreatePipe failed (error {})", GetLastError()));
        }
        SetHandleInformation(readEnd.h, HANDLE_FLAG_INHERIT, 0);
        if (options.noStdin) {
            nullIn.h = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (nullIn.h == INVALID_HANDLE_VALUE) {
                nullIn.h = nullptr;
                return std::unexpected(std::format("cannot open NUL (error {})", GetLastError()));
            }
        }
        if (options.discardStderr) {
            nullErr.h = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
            if (nullErr.h == INVALID_HANDLE_VALUE) {
                nullErr.h = nullptr;
                return std::unexpected(std::format("cannot open NUL (error {})", GetLastError()));
            }
        }
        std::wstring envBlock;
        if (!options.env.empty()) envBlock = makeEnvBlock(options.env);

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
        si.hStdInput = options.noStdin ? nullIn.h : GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = writeEnd.h;
        si.hStdError = options.discardStderr ? nullErr.h : writeEnd.h;
        PROCESS_INFORMATION pi{};
        // lpApplicationName is null so the program is searched on PATH
        // (git.exe, ssh-keygen.exe).
        const DWORD flags = envBlock.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT;
        if (!CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, flags,
                            envBlock.empty() ? nullptr : envBlock.data(), wdir.empty() ? nullptr : wdir.c_str(),
                            &si, &pi)) {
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
        nullIn.reset();
        nullErr.reset();
        lock.unlock();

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
