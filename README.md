# gitz

**English** | [繁體中文](README.zh-TW.md)

gitz is a command-line tool for managing a folder full of git repositories. It is written in C++23, builds with CMake, and can be debugged in VS Code.

It currently has two features:

| Command | What it does |
| --- | --- |
| `gitz init [DIR] --owner <account>` | Turns a folder into a gitz workspace |
| `gitz list [ACCOUNT]` | Lists **every** repository of a GitHub user or organization (follows pagination) |

## 1. Requirements

| Platform | Compiler | Other |
| --- | --- | --- |
| Windows 11 | Visual Studio 2022 17.4+ (or VS 2026) with the "Desktop development with C++" workload, or MSYS2 UCRT64 g++ 13+ | CMake 3.25+, Ninja (bundled with Visual Studio) |
| Linux | g++ 13+ or clang 19+ | CMake 3.25+, Ninja, libcurl development package (Ubuntu: `sudo apt install libcurl4-openssl-dev`) |

Builds are 64-bit (x64) by default. If CMake detects a 32-bit compiler, for example in an MSYS2 MINGW32 shell or an x86 Developer Prompt, it stops and says why. To build 32-bit anyway, pass `-DGITZ_ALLOW_32BIT=ON`. `gitz --version` shows the target, for example `gitz 0.1.0 (windows x64, 64-bit)`.

Nothing else needs to be downloaded:

- On Windows, networking uses the built-in WinHTTP.
- JSON uses [nlohmann/json 3.11.3](https://github.com/nlohmann/json) (MIT), included as a single header in `third_party/nlohmann/`.

Why C++23: all error handling uses `std::expected`, which is new in C++23. Every compiler listed above supports it. clang 18 with GCC 13's standard library does not provide `std::expected`, which is why clang must be 19 or later.

## 2. Building

### Windows: VS Code (recommended)

1. Install the VS Code extensions **C/C++** and **CMake Tools** (VS Code suggests them when you open the folder).
2. Open the gitz folder in VS Code.
3. In the status bar, choose the configure preset `Windows MSVC Debug` (or `Windows MinGW-w64 Debug`).
4. Press `F7` (or Build in the status bar).

### Windows: command line

In "Developer PowerShell for VS":

```powershell
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug
ctest --preset windows-msvc-debug
```

The program is at `build\windows-msvc-debug\gitz.exe`.

Without a Developer PowerShell, you can let CMake find Visual Studio itself:

```powershell
cmake -S . -B build\vs -A x64
cmake --build build\vs --config Debug
```

The program is then at `build\vs\Debug\gitz.exe`.

In an MSYS2 UCRT64 terminal (g++):

```bash
cmake --preset windows-mingw-debug
cmake --build --preset windows-mingw-debug
```

### Linux

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
```

The program is at `build/linux-debug/gitz`. There is also `linux-release`, and `linux-asan` with AddressSanitizer/UBSan.

## 3. Trying it out

The examples use Windows paths; on Linux use `gitz` instead of `gitz.exe`. Put the built program on your PATH, or type its full path.

### 3.1 Initialize a workspace

```powershell
gitz init D:\work\my-repos --owner rojarsmith
```

This creates:

```
D:\work\my-repos\
  .gitz\
    config.json     workspace settings
    cache\          lists saved by gitz list --save
  repos\            clones will go here (used by the next features)
```

`config.json`:

```json
{
  "created_at": "2026-12-15T03:13:01Z",
  "github": {
    "api_url": "https://api.github.com",
    "default_owner": "rojarsmith"
  },
  "name": "my-repos",
  "repos_dir": "repos",
  "version": 1
}
```

Other options:

- Without a folder, the current folder is initialized.
- `--name` sets the workspace name (default: the folder name).
- `--repos-dir` changes where clones go.
- `--api-url` is for GitHub Enterprise.

Initializing the same folder twice is an error, so existing settings are never overwritten. Creating a workspace inside another workspace is also an error.

### 3.2 List every repository of an account

```powershell
cd D:\work\my-repos
gitz list                  # uses the workspace's --owner
gitz list torvalds         # any user
gitz list microsoft        # organizations work too; all pages are fetched
```

It works from any sub-folder of the workspace: gitz walks up looking for `.gitz\config.json`, the way git looks for `.git`. You can also point at a workspace with `-C <dir>`.

#### Which workspace is used

gitz picks the workspace in this order:

1. With `-C <dir>`: the workspace that contains `<dir>`. GITZ_WORKSPACE is ignored.
2. The workspace that contains the current folder.
3. Outside any workspace: the folder in the `GITZ_WORKSPACE` environment variable. A relative path is taken from the current folder, and a folder inside the workspace also works.

If `GITZ_WORKSPACE` is set but does not lead to a workspace, gitz stops with an error instead of ignoring it. An empty value counts as unset.

```powershell
# This PowerShell window only
$env:GITZ_WORKSPACE = "D:\work\my-repos"
gitz list                  # from any folder, uses D:\work\my-repos and its --owner

# Every new window (current user)
[Environment]::SetEnvironmentVariable("GITZ_WORKSPACE", "D:\work\my-repos", "User")

# Stop using it in this window
Remove-Item Env:GITZ_WORKSPACE
```

On Linux: `export GITZ_WORKSPACE=~/work/my-repos`.

Example output:

```
GitHub user rojarsmith (no token, public repositories only)

NAME       VISIBILITY  LANGUAGE  LAST PUSH   NOTES
gitz       public      C++       2026-12-15
old-thing  public      -         2021-03-02  fork, archived

2 repositories: 2 public, 0 private, 1 forks, 1 archived
GitHub API requests left this hour: 57
```

Options:

| Option | Effect |
| --- | --- |
| `--json` | Print a JSON array (with clone_url, ssh_url, default branch, and more) for other tools |
| `--no-forks` | Hide forks |
| `--no-archived` | Hide archived repositories |
| `--save` | Also save the list to the workspace as `.gitz\cache\<account>.json` |
| `--no-token` | Call the API anonymously even when a token is set |

### 3.3 Token (optional)

Without a token, only public repositories are visible, and GitHub allows 60 requests per hour per IP address. With a token:

- Listing your own account **includes your private repositories**.
- Listing an organization includes the private repositories you can see.
- The limit rises to 5000 requests per hour.

gitz reads `GITZ_GITHUB_TOKEN`, `GITHUB_TOKEN` and `GH_TOKEN`, in that order, and uses the first one that is set. The token is never written to any file.

```powershell
$env:GITHUB_TOKEN = "<your token>"
gitz list rojarsmith
```

Create a token on GitHub under Settings → Developer settings → Personal access tokens. A fine-grained token needs only "Metadata: read"; to list private repositories, give it access to those repositories.

## 4. Debugging in VS Code

1. Choose a preset as in section 2.
2. Set a breakpoint in `GitHubClient::listRepos` in `src/github.cpp`.
3. In Run and Debug, pick a configuration and press `F5`:
   - `gitz list (MSVC)`, `gitz init (MSVC)`, `gitz unit tests (MSVC)`
   - `gitz list (MinGW gdb)`, `gitz init (MinGW gdb)`
   - `gitz list (Linux gdb)`, `gitz init (Linux gdb)`, `gitz unit tests (Linux gdb)`
4. It builds first, then asks for the account to list (default `rojarsmith`) or the folder to initialize (default `build/try-workspace`).

To debug with a token, start VS Code with `code .` from a terminal where `GITHUB_TOKEN` is set, so the variable is passed through.

To stop at the first failing unit test, set a breakpoint in `testFailed()` in `tests/tests.cpp`. To run only some tests, `gitz_tests list` runs the tests whose names contain `list`; `gitz_tests --list` prints all test names.

## 5. Code layout

```
src/
  main.cpp            entry point: wires in the real environment, current folder and HTTP
  cli.h / cli.cpp     argument parsing and the init / list commands
  workspace.*         creating a workspace, finding it from sub-folders, config.json
  github.*            GitHub API: user vs. organization, pagination, error messages
  http.h              HTTP interface
  http_winhttp.cpp    Windows implementation (WinHTTP)
  http_curl.cpp       Linux / macOS implementation (libcurl)
  http_common.cpp     shared header parsing
  utf8.*              conversions between UTF-8, Windows wide strings and paths
tests/tests.cpp       unit tests (fake HTTP, no network)
third_party/nlohmann  JSON library
```

GitHub API calls made by `gitz list`:

1. `GET /users/<account>`: checks the account exists and whether it is a user or an organization.
2. With a token, `GET /user`: checks whether the account is the token's own.
3. One of these endpoints, 100 per page, following the `Link` header's `rel="next"` to the last page:
   - your own account: `/user/repos?affiliation=owner` (includes private)
   - an organization: `/orgs/<org>/repos?type=all`
   - another user: `/users/<account>/repos?type=owner`

If a next-page link points anywhere other than the API host, gitz stops rather than send the token there.

## 6. Proxies

- Windows: uses the system proxy settings by default. When `HTTPS_PROXY` is set, that proxy is used instead, except for hosts in `NO_PROXY` and localhost.
- Linux: libcurl reads `https_proxy` / `no_proxy` itself. Behind a TLS-inspecting corporate proxy, point `SSL_CERT_FILE` or `CURL_CA_BUNDLE` at the CA certificate file.

## 7. Exit codes

| Code | Meaning |
| --- | --- |
| 0 | Success |
| 1 | The command failed (account not found, network error, rate limit, and so on) |
| 2 | Wrong command or options |
