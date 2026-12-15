#include "deploykey.h"

#include "http.h"
#include "utf8.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace gitz {

namespace {

std::vector<std::string> words(const std::string& line) {
    std::istringstream in(line);
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

void restrictPermissions(const fs::path& p, fs::perms perms) {
#ifndef _WIN32
    std::error_code ec;
    fs::permissions(p, perms, fs::perm_options::replace, ec);
#else
    (void)p;
    (void)perms;
#endif
}

}  // namespace

bool sshConfigHasHost(const std::string& configText, const std::string& alias) {
    std::istringstream in(configText);
    for (std::string line; std::getline(in, line);) {
        // "Host a b", also "Host=a"
        for (char& c : line) {
            if (c == '=') c = ' ';
        }
        auto w = words(line);
        if (w.size() < 2 || toLower(w[0]) != "host") continue;
        for (std::size_t i = 1; i < w.size(); ++i) {
            if (toLower(w[i]) == toLower(alias)) return true;
        }
    }
    return false;
}

std::string sshConfigBlock(const std::string& alias, const std::string& hostName, const fs::path& keyFile) {
    std::string key = pathToUtf8(keyFile);
    if (key.find(' ') != std::string::npos) key = "\"" + key + "\"";
    return std::format(
        "\n# Added by gitz deploy-key\n"
        "Host {}\n"
        "  HostName {}\n"
        "  User git\n"
        "  IdentityFile {}\n"
        "  IdentitiesOnly yes\n",
        alias, hostName, key);
}

std::vector<std::string> missingKnownHosts(const std::string& knownHostsText, const std::string& host,
                                           const std::vector<std::string>& keys) {
    std::vector<std::string> present;  // "type base64" already listed for host
    std::istringstream in(knownHostsText);
    for (std::string line; std::getline(in, line);) {
        auto w = words(line);
        if (w.size() < 3 || w[0].starts_with('#')) continue;
        std::size_t i = w[0].starts_with('@') ? 1 : 0;  // @cert-authority / @revoked
        if (w.size() < i + 3) continue;
        std::stringstream hosts(w[i]);
        for (std::string h; std::getline(hosts, h, ',');) {
            if (toLower(h) == toLower(host)) present.push_back(w[i + 1] + " " + w[i + 2]);
        }
    }
    std::vector<std::string> missing;
    for (const auto& k : keys) {
        auto w = words(k);
        if (w.size() < 2) continue;
        const std::string typed = w[0] + " " + w[1];
        if (std::ranges::find(present, typed) == present.end()) missing.push_back(host + " " + typed);
    }
    return missing;
}

std::expected<std::string, std::string> readTextFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::unexpected("cannot read " + pathToUtf8(file));
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::expected<KeyPair, std::string> ensureKeyPair(const fs::path& keyFile, const std::string& type,
                                                  const std::string& comment, ProcessRunner& runner) {
    fs::path pub = keyFile;
    pub += ".pub";
    std::error_code ec;
    KeyPair kp;
    const bool havePrivate = fs::exists(keyFile, ec);
    const bool havePublic = fs::exists(pub, ec);
    if (havePrivate != havePublic) {
        return std::unexpected("found only one half of the key pair (" + pathToUtf8(havePrivate ? keyFile : pub) +
                               "); remove it or choose another --key");
    }
    if (!havePrivate) {
        if (type != "ed25519" && type != "rsa") return std::unexpected("key type must be ed25519 or rsa");
        const fs::path dir = keyFile.parent_path();
        if (!dir.empty() && !fs::exists(dir, ec)) {
            fs::create_directories(dir, ec);
            if (ec) return std::unexpected("cannot create " + pathToUtf8(dir) + ": " + ec.message());
            restrictPermissions(dir, fs::perms::owner_all);
        }
        std::vector<std::string> argv = {"ssh-keygen", "-q", "-t", type};
        if (type == "rsa") {
            argv.push_back("-b");
            argv.push_back("4096");
        }
        for (const std::string& a : {std::string("-N"), std::string(""), std::string("-C"), comment,
                                     std::string("-f"), pathToUtf8(keyFile)}) {
            argv.push_back(a);
        }
        auto r = runner.run(argv, dir.empty() ? fs::current_path() : dir);
        if (!r) return std::unexpected(r.error() + " (ssh-keygen comes with OpenSSH; on Windows 10/11 it is "
                                                   "the optional \"OpenSSH Client\" feature)");
        if (r->exitCode != 0) return std::unexpected("ssh-keygen failed: " + oneLine(r->output));
        kp.created = true;
    }
    auto text = readTextFile(pub);
    if (!text) return std::unexpected(text.error());
    std::string line = *text;
    if (auto nl = line.find_first_of("\r\n"); nl != std::string::npos) line.resize(nl);
    if (!line.starts_with("ssh-") && !line.starts_with("ecdsa-")) {
        return std::unexpected(pathToUtf8(pub) + " does not look like an SSH public key");
    }
    kp.publicKey = line;
    return kp;
}

std::expected<void, std::string> appendPrivateFile(const fs::path& file, const std::string& text) {
    std::error_code ec;
    const fs::path dir = file.parent_path();
    if (!dir.empty() && !fs::exists(dir, ec)) {
        fs::create_directories(dir, ec);
        if (ec) return std::unexpected("cannot create " + pathToUtf8(dir) + ": " + ec.message());
        restrictPermissions(dir, fs::perms::owner_all);
    }
    std::string existing;
    if (fs::exists(file, ec)) {
        auto t = readTextFile(file);
        if (!t) return std::unexpected(t.error());
        existing = *t;
    }
    std::ofstream out(file, std::ios::binary | std::ios::app);
    if (!out) return std::unexpected("cannot write " + pathToUtf8(file));
    if (!existing.empty() && !existing.ends_with('\n')) out << "\n";
    out << text;
    out.close();
    if (!out) return std::unexpected("cannot write " + pathToUtf8(file));
    restrictPermissions(file, fs::perms::owner_read | fs::perms::owner_write);
    return {};
}

}  // namespace gitz
