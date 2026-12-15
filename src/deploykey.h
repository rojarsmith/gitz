// gitz - SSH deploy keys.
//
// `gitz deploy-key OWNER/REPO` runs on the machine that needs access:
//   1. make an SSH key pair for this one repository (ssh-keygen), or reuse it;
//   2. add the public key to the repository as a deploy key (GitHub API);
//   3. add GitHub's host keys to known_hosts, taken from GitHub's API over
//      HTTPS instead of trusting whatever ssh-keyscan sees;
//   4. add a Host alias to ~/.ssh/config so git uses that key:
//        git clone git@github.com-OWNER-REPO:OWNER/REPO.git
// A deploy key can belong to only one repository, so each repository gets
// its own key file.
#pragma once

#include "runner.h"

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace gitz {

// "Host a b" lines (case-insensitive) in an ssh config text.
bool sshConfigHasHost(const std::string& configText, const std::string& alias);

// The block appended to ~/.ssh/config.
std::string sshConfigBlock(const std::string& alias, const std::string& hostName,
                           const std::filesystem::path& keyFile);

// known_hosts lines ("host keytype base64") for keys not already present.
std::vector<std::string> missingKnownHosts(const std::string& knownHostsText, const std::string& host,
                                           const std::vector<std::string>& keys);

// Makes the key pair when `keyFile` does not exist and returns the public key
// line. `type` is "ed25519" or "rsa" (4096 bits).
struct KeyPair {
    std::string publicKey;
    bool created = false;
};
std::expected<KeyPair, std::string> ensureKeyPair(const std::filesystem::path& keyFile, const std::string& type,
                                                  const std::string& comment, ProcessRunner& runner);

// Appends text to a file (created if missing). On Linux/macOS the file gets
// mode 600 and a new parent folder 700, as ssh expects.
std::expected<void, std::string> appendPrivateFile(const std::filesystem::path& file, const std::string& text);

std::expected<std::string, std::string> readTextFile(const std::filesystem::path& file);

}  // namespace gitz
