// gitz - command line front end.
//
// run() holds all command logic and takes its environment as parameters, so
// tests can drive the whole CLI with a fake HTTP client and a fake process
// runner and capture output.
#pragma once

#include "http.h"
#include "runner.h"

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gitz {

inline constexpr const char* kVersion = "1.1.0";
inline constexpr const char* kAuthor = "Rojar Smith";
inline constexpr const char* kCompany = "NEUHEX";
inline constexpr const char* kCompanyUrl = "https://neuhex.com";

struct Environment {
    std::filesystem::path cwd;
    // Returns an environment variable, or std::nullopt when unset.
    std::function<std::optional<std::string>(const std::string&)> getenv;
    // Creates the HTTP client used by commands that need the network.
    std::function<std::unique_ptr<HttpClient>()> makeHttp;
    // Creates the runner for git and ssh-keygen (clone, pull, check, deploy-key).
    std::function<std::unique_ptr<ProcessRunner>()> makeRunner;
    // This computer's name, used in the default deploy key title.
    std::string hostname;
    // True when stdout is a terminal that shows ANSI colors (see
    // prepareColorTerminal). With --color auto, gitz colors its output only
    // then. False in tests, so captured output has no escape codes.
    bool colorTerminal = false;
};

// Exit codes
inline constexpr int kExitOk = 0;
inline constexpr int kExitError = 1;  // the command ran but failed
inline constexpr int kExitUsage = 2;  // bad command line

int run(const std::vector<std::string>& args, const Environment& env, std::ostream& out,
        std::ostream& err);

}  // namespace gitz
