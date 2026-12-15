// gitz - command line front end.
//
// run() holds all command logic and takes its environment as parameters, so
// tests can drive the whole CLI with a fake HTTP client and capture output.
#pragma once

#include "http.h"

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gitz {

inline constexpr const char* kVersion = "0.1.0";

struct Environment {
    std::filesystem::path cwd;
    // Returns an environment variable, or std::nullopt when unset.
    std::function<std::optional<std::string>(const std::string&)> getenv;
    // Creates the HTTP client used by commands that need the network.
    std::function<std::unique_ptr<HttpClient>()> makeHttp;
};

// Exit codes
inline constexpr int kExitOk = 0;
inline constexpr int kExitError = 1;  // the command ran but failed
inline constexpr int kExitUsage = 2;  // bad command line

int run(const std::vector<std::string>& args, const Environment& env, std::ostream& out,
        std::ostream& err);

}  // namespace gitz
