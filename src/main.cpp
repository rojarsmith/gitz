// gitz entry point: wires the real environment (process cwd, environment
// variables, platform HTTP client) into gitz::run().
#include "cli.h"
#include "utf8.h"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

std::optional<std::string> readEnv(const std::string& name) {
#ifdef _WIN32
    // Read the wide variable so non-ASCII values come through as UTF-8.
    const std::wstring wname = gitz::utf8ToWide(name);
    const DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (n == 0) return std::nullopt;
    std::wstring value(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(wname.c_str(), value.data(), n);
    value.resize(got);
    return gitz::wideToUtf8(value);
#else
    if (const char* v = std::getenv(name.c_str())) return std::string(v);
    return std::nullopt;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    gitz::setupConsole();
    try {
        gitz::Environment env;
        env.cwd = std::filesystem::current_path();
        env.getenv = readEnv;
        env.makeHttp = gitz::makeDefaultHttpClient;
        return gitz::run(gitz::utf8Args(argc, argv), env, std::cout, std::cerr);
    } catch (const std::exception& e) {
        std::cerr << "gitz: internal error: " << e.what() << "\n";
        return 1;
    }
}
