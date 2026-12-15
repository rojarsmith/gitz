// gitz - GitHub REST API client (only what gitz needs).
//
// listRepos() returns every repository owned by a GitHub user or
// organization, following pagination (100 per page) until the last page.
//
// Which endpoint is used:
//   - account is the token's own user  -> GET /user/repos?affiliation=owner
//                                          (includes the user's private repos)
//   - account is an organization       -> GET /orgs/{org}/repos?type=all
//                                          (private ones only if the token can see them)
//   - any other user                   -> GET /users/{user}/repos?type=owner
//                                          (public repos only)
// Without a token only public repos are visible, and GitHub allows 60
// requests per hour per IP address; with a token the limit is 5000 per hour.
#pragma once

#include "http.h"

#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace gitz {

struct Repo {
    std::string name;
    std::string fullName;
    std::string owner;
    std::string description;
    std::string language;
    std::string defaultBranch;
    std::string visibility;  // "public", "private" or "internal"
    std::string htmlUrl;
    std::string cloneUrl;    // https
    std::string sshUrl;
    std::string pushedAt;    // ISO 8601
    std::string updatedAt;   // ISO 8601
    bool isPrivate = false;
    bool fork = false;
    bool archived = false;
    long long sizeKb = 0;
};

enum class AccountType { User, Organization };

struct RepoList {
    std::string login;        // the account's login with GitHub's capitalization
    AccountType type = AccountType::User;
    bool authenticated = false;  // a token was sent
    bool isSelf = false;         // the token belongs to this account
    std::string endpoint;        // first page URL, for diagnostics
    int pages = 0;
    std::vector<Repo> repos;     // sorted by name, case-insensitive
    std::string rateLimitRemaining;  // as reported by the last response
};

// True for names GitHub accepts as a user or organization login.
bool isValidLogin(const std::string& login);

// Extracts the rel="next" URL from a Link header, if any.
std::optional<std::string> nextPageUrl(const std::string& linkHeader);

// Converts one element of a GitHub "repos" JSON array.
// (Declared with a string to keep nlohmann out of this header.)
std::expected<std::vector<Repo>, std::string> parseRepoArray(const std::string& jsonText);

// Serializes repos to a JSON array (pretty-printed), used by --json and --save.
std::string reposToJson(const std::vector<Repo>& repos);

class GitHubClient {
public:
    GitHubClient(HttpClient& http, std::string apiUrl, std::string token);

    std::expected<RepoList, std::string> listRepos(const std::string& account);

private:
    std::expected<HttpResponse, std::string> request(const std::string& url);
    std::string describeFailure(const HttpResponse& r, const std::string& what) const;

    HttpClient& http_;
    std::string apiUrl_;
    std::string token_;
};

}  // namespace gitz
