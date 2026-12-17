// gitz - repository lists on disk.
//
// clone, pull and check work from a list of repositories. The list comes
// from GitHub (`gitz list --save` keeps it in .gitz/cache/ACCOUNT.json) or
// from a file given with --from, which may be:
//   - a gitz list: the cache file, or the output of `gitz list --json`;
//   - a text file with one repository per line, either "URL" or
//     "public|private URL" (what `gitz list --export` writes). Blank lines and lines starting with # are
//     skipped.
#pragma once

#include "github.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace gitz {

struct RepoUrlParts {
    std::string host;   // "github.com", or an ssh alias such as "github.com-myrepo"
    std::string owner;
    std::string name;   // without ".git"
};

// Understands git@host:owner/name(.git), ssh://[user@]host[:port]/owner/name(.git)
// and http(s)://host/owner/name(.git). Returns std::nullopt for anything else.
std::optional<RepoUrlParts> parseRepoUrl(const std::string& url);

// True when two remote URLs point at the same repository: same owner and name
// (case-insensitive) whatever the protocol or host alias; otherwise the URLs
// must match exactly (local paths, other servers).
bool sameRepo(const std::string& a, const std::string& b);

// The last path part of a URL or path without ".git" ("…/tools/x.git" -> "x").
std::string repoNameFromUrl(const std::string& url);

// True for names that are safe to use as one folder name: GitHub's allowed
// characters (letters, digits, '.', '-', '_'), not "." or "..".
bool isSafeFolderName(const std::string& name);

enum class CloneProtocol { Ssh, Https };

std::optional<CloneProtocol> parseProtocol(const std::string& text);  // "ssh" / "https"
const char* protocolName(CloneProtocol p);

// The URL to clone: the requested protocol when the list has it, else the other.
std::string cloneUrlFor(const Repo& repo, CloneProtocol protocol);

// Which repositories of an account gitz works with (setting `visibility`,
// option --visibility). "internal" repositories (GitHub Enterprise) count as
// private: they are not public.
enum class VisibilityFilter { All, Public, Private };

std::optional<VisibilityFilter> parseVisibility(const std::string& text);  // "all" / "public" / "private"
const char* visibilityName(VisibilityFilter v);

// True / false when the repository's visibility is known; std::nullopt for
// entries of a text list given as a plain URL, whose visibility is unknown.
std::optional<bool> matchesVisibility(const Repo& repo, VisibilityFilter filter);

struct LoadedRepoList {
    std::vector<Repo> repos;
    std::vector<std::string> warnings;  // lines that were skipped, and why
};

std::expected<LoadedRepoList, std::string> parseRepoList(const std::string& text);
std::expected<LoadedRepoList, std::string> loadRepoList(const std::filesystem::path& file);

// Text list format: "public  git@github.com:o/r.git"
// per line, sorted by URL. Used by `gitz list --export FILE`.
std::string repoListToText(const std::vector<Repo>& repos, CloneProtocol protocol);

}  // namespace gitz
