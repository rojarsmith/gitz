// gitz - UTF-8 helpers.
//
// Internally every string is UTF-8. These helpers convert at the edges:
// Windows wide-char APIs and std::filesystem::path.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace gitz {

// Path <-> UTF-8 without the char8_t friction of path::u8string().
std::string pathToUtf8(const std::filesystem::path& p);
std::filesystem::path utf8ToPath(const std::string& s);

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);
#endif

// Returns the process arguments as UTF-8 strings. On Windows this reads the
// real wide command line so non-ASCII paths and names survive.
std::vector<std::string> utf8Args(int argc, char** argv);

// On Windows, switches the console to UTF-8 output. No-op elsewhere.
void setupConsole();

}  // namespace gitz
