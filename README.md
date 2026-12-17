<p align="center">
  <img src="docs/logo/gitz-logo-256.png" alt="gitz logo" width="128">
</p>

<h1 align="center">gitz</h1>

<p align="center"><b>English</b> | <a href="README.zh-TW.md">繁體中文</a></p>

gitz is a command-line tool for managing a folder full of git repositories. It is written in C++23, builds with CMake, and can be debugged in VS Code.

| Command | What it does |
| --- | --- |
| `gitz init [DIR] --owner <account>` | Turns a folder into a gitz workspace |
| `gitz config [KEY [VALUE]]` | Shows or changes a workspace setting |
| `gitz list [ACCOUNT]` | Lists **every** repository of a GitHub user or organization (follows pagination), optionally saves or exports the list |
| `gitz clone [ACCOUNT]` | Clones every listed repository that is not in the folder yet (`--dry-run` to preview) |
| `gitz pull [ACCOUNT]` | Runs `git pull` in every listed repository and writes a report; `--all` pulls every git repository under the folder; `-j N` pulls up to 12 at the same time |
| `gitz check [ACCOUNT]` | Compares the list with the folder: missing clones, wrong remotes, extra repositories |
| `gitz local` | Lists the folders in the repos folder |
| `gitz deploy-key [OWNER/]REPO` | Gives this computer SSH access to one repository with its own deploy key |

`clone`, `pull` and `check` need `git` on the PATH; `deploy-key` needs `ssh-keygen` (it comes with OpenSSH, which Windows 11 and Git for Windows include). gitz runs these programs directly, never through a shell.

## 1. Requirements

| Platform | Compiler | Other |
| --- | --- | --- |
| Windows 11 | Visual Studio 2022 17.4+ (or VS 2026) with the "Desktop development with C++" workload, or MSYS2 UCRT64 g++ 13+ | CMake 3.25+, Ninja (bundled with Visual Studio) |
| Linux | g++ 13+ or clang 19+ | CMake 3.25+, Ninja, libcurl development package (Ubuntu: `sudo apt install libcurl4-openssl-dev`) |

Builds are 64-bit (x64) by default. If CMake detects a 32-bit compiler, for example in an MSYS2 MINGW32 shell or an x86 Developer Prompt, it stops and says why. To build 32-bit anyway, pass `-DGITZ_ALLOW_32BIT=ON`. `gitz --version` (or `gitz version`) shows the target, the author and the company, for example:

```
gitz 1.1.0 (windows x64, 64-bit)
Author:  Rojar Smith
Company: NEUHEX (https://neuhex.com)
```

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

### GitHub Actions

`.github/workflows/build.yml` builds gitz on GitHub for Linux x64, Windows x64 (MSVC) and macOS Apple Silicon (arm64), and runs the unit tests on each. It runs when a tag is pushed, or by hand from the Actions tab (Run workflow, with an optional tag, branch or commit). The packages, such as `gitz-1.1.0-macos-arm64.tar.gz`, are on the run's page under Artifacts; downloading one gives the package file itself. When the code built is a tag and every platform succeeds, the workflow also publishes a GitHub release for that tag with the three packages, using `.github/release-notes/<tag>.md` as its text; it never changes a release that already exists. The macOS build uses the libcurl that comes with macOS and needs macOS 14 or later.

### Packages

Each package unpacks to one folder named like the package, for example:

```text
gitz-1.1.0-windows-x64\            gitz-1.1.0-linux-x64/  (macOS the same)
  LICENSE                            LICENSE
  NOTICE                             NOTICE
  bin\gitz.exe                       bin/gitz
  docs\README.md                     share/doc/gitz/README.md
  docs\README.zh-TW.md               share/doc/gitz/README.zh-TW.md
```

Add the `bin` folder to your PATH, or copy the program somewhere already on it. On Linux and macOS the layout matches `/usr/local`, so `sudo cp -R gitz-1.1.0-linux-x64/bin gitz-1.1.0-linux-x64/share /usr/local/` also works. The same layout comes from a source build: `cmake --install build --prefix <folder>` installs it (with LICENSE and NOTICE in the documentation folder), and `cpack -C Release` run in the build folder makes the package (the install rules are in `CMakeLists.txt`).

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
    cache\          lists saved by gitz list --save (and by clone/pull/check)
    reports\        reports written by gitz pull and gitz check
  repos\            gitz clone puts the clones here
```

`config.json`:

```json
{
  "clone_protocol": "ssh",
  "created_at": "2026-12-15T03:13:01Z",
  "github": {
    "affiliation": "owner",
    "api_url": "https://api.github.com",
    "default_owner": "rojarsmith"
  },
  "name": "my-repos",
  "pull_jobs": 1,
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
| `--visibility all\|public\|private` | Only public or only private repositories (section 3.3.1). Default: the workspace's `visibility`, or `all` |
| `--save` | Also save the list to the workspace as `.gitz\cache\<account>.json`; clone, pull and check use it |
| `--force` | With `--save`: replace a saved list that has private repositories even though this one has none (section 3.4.1) |
| `--export FILE` | Also write the list as `public\|private URL` lines |
| `--protocol ssh\|https` | Which URL `--export` writes (default: the workspace's `protocol`, or ssh) |
| `--affiliation LIST` | Your own account only (needs a token): `owner`, `collaborator`, `organization_member`, comma-separated. Default: the workspace's `affiliation`, or `owner` |
| `--per-page N` | Repositories per API request, 1 to 100 (default 100) |
| `--no-token` | Call the API anonymously even when a token is set (and do not ask `gh`) |
| `--api-url URL` | Another GitHub API, for example GitHub Enterprise |

With `--json`, notes such as "affiliation was ignored" go to stderr, so stdout stays valid JSON.

### 3.3 Workspace settings

```powershell
gitz config                      # show every setting
gitz config protocol https       # clone with https URLs instead of ssh
gitz config affiliation owner,collaborator
gitz config owner my-org
gitz config pull-jobs 8          # gitz pull updates 8 repositories at the same time
gitz config visibility private   # work with private repositories only
gitz config token-source gh      # take the token from the GitHub CLI when no variable is set
```

Keys: `name`, `owner`, `repos-dir`, `api-url`, `affiliation`, `protocol`, `pull-jobs` (1 to 12, default 1; see section 3.6), `visibility` (`all`, `public` or `private`, default `all`; see section 3.3.1), `token-source` (`env` or `gh`, default `env`; see section 3.10). The token itself is not a setting: `token-source` only says where gitz gets it, and the token is never written to a file (section 3.10).

#### 3.3.1 Only public or only private repositories

The `visibility` setting chooses which repositories of the account gitz works with. `list`, `clone`, `pull` and `check` all follow it.

| Value | Repositories |
| --- | --- |
| `all` (default) | Public and private, as far as the token lets gitz see them. Without a token that means public only, as before this setting existed |
| `public` | Public only. Works without a token |
| `private` | Private only. Needs a token (section 3.10) |

```powershell
gitz config visibility private      # this workspace: private repositories only
gitz list                           # lists the private ones
gitz clone --visibility public      # this time only: the public ones
gitz config visibility all          # back to everything
```

- `--visibility all|public|private` on `list`, `clone`, `pull` and `check` overrides the setting for one command.
- `private` never quietly falls back to public: without a token, or for another user's account (GitHub shows only the public repositories of other users), gitz stops with an error. Organizations work when the token can see their private repositories.
- On GitHub Enterprise, `internal` repositories count as private.
- Lists that `clone`, `pull` and `check` fetch from GitHub are saved whole, and the setting is applied when the list is used, so changing it needs no `--refresh`. `gitz list --save` saves only what it shows. When a saved list does not hold what the setting asks for (for example it was saved with `public`, or fetched without a token and the setting is `private`), gitz fetches it again and says so.
- In a `--from` file, plain URL lines have no public or private mark; they are kept whatever the setting, with a warning.
- `check` reports clones that the setting leaves out as EXTRA, the same as for `--no-forks`. `pull --all` ignores the setting, because it pulls every repository in the folder.

### 3.4 Where clone, pull and check get the list

`clone`, `pull` and `check` work on a list of repositories. gitz takes it from the first of these that applies:

1. `--from FILE`: a list file. It can be
   - a list saved by gitz (`.gitz\cache\*.json`) or the output of `gitz list --json`,
   - a text file with `public|private URL` per line (what `gitz list --export` writes),
   - or plain lines with one clone URL each. Lines starting with `#` are ignored.
2. The list saved in the workspace for that account (`.gitz\cache\<account>.json`).
3. GitHub. Inside a workspace the fetched list is saved, so the next command does not call GitHub again. `--refresh` always fetches again.

The repositories go into the workspace's repos folder, or into `--dir DIR`. Outside a workspace, `--dir` is required. Each repository's folder is its name (`repos\<name>`). Names that are not safe as folder names, and a second repository with the same name, are skipped and reported as SKIPPED.

`--no-forks`, `--no-archived` and `--visibility` (or the `visibility` setting, section 3.3.1) filter the list the same way as for `gitz list`.

#### 3.4.1 A saved list with private repositories is not replaced by one without them

A fetch without a token (or with `--no-token`, or with a token of another account) gets public repositories only. If gitz saved that over a list that has private repositories, `pull` would stop updating them and `check` would call their folders EXTRA, without saying why. So when the saved list has private repositories (`"includes_private": true` in the file) and the new list has none, gitz does not save it and stops:

```text
gitz: error: the saved list D:\work\.gitz\cache\rojarsmith.json has private repositories, but the list just fetched from GitHub has none (no GitHub token was found, so GitHub showed public repositories only). It was not saved: clone, pull and check would no longer see the private repositories.
  To include them: set GITZ_GITHUB_TOKEN, GITHUB_TOKEN or GH_TOKEN, or let gitz take the token from the GitHub CLI: gitz config token-source gh, then run this again.
  To replace the saved list anyway: run this again with --force.
```

- This covers `gitz list --save`, `--refresh` on `clone`, `pull` and `check`, and the fetch gitz does when a saved list does not hold what the `visibility` setting asks for.
- `--force` (on `list --save`, `clone`, `pull` and `check`) replaces the saved list anyway.
- `public` is a choice, so it is never stopped: `gitz list --save --visibility public` saves a public-only list, and `clone`, `pull` or `check` with `visibility` `public` use the fetched list for that run but keep the saved one.
- Lists saved by gitz 1.1.0 (no `"visibility"` field) count as `all`; their `"includes_private"` says whether they are protected.
- A command that uses the saved list without fetching (for example `gitz pull --ff-only`) needs no token at all.

### 3.5 Clone everything

```powershell
gitz clone --dry-run       # what would be cloned
gitz clone                 # clone what is missing
gitz clone --protocol https
gitz clone --from D:\old\urls.txt --dir D:\src
```

Existing folders are never touched (EXISTS). For each repository gitz runs `git clone -- <URL> <name>` in the target folder. The exit code is 1 when at least one clone FAILED.

```
[CLONED]      alpha https://github.com/rojarsmith/alpha.git
[EXISTS]      beta  folder already exists
[FAILED]      gamma
              Repository not found on the remote
              hint: it may have been renamed or deleted, or this account lost access

Cloned 1 repositories, 1 failed (1 already present).

Failed (1):
  gamma  Repository not found on the remote
```

The ssh URLs need an SSH key that GitHub accepts for your account. If you have none, use `--protocol https` or `gitz config protocol https`.

### 3.6 Pull everything

```powershell
gitz pull                  # every listed repository that has a folder
gitz pull --ff-only        # never create merge commits
gitz pull --all            # every git repository under the folder, no list needed
gitz pull --all --dir D:\src
gitz pull --jobs 8         # 8 repositories at the same time (short: -j 8)
```

The report is printed and saved to `.gitz\reports\pull.txt` (`--report FILE` to change, `--no-report` to skip). Statuses: OK, FAILED, NOT_A_GIT_REPO, MISSING (listed but not cloned), SKIPPED. The exit code is 1 when at least one pull FAILED, so a script can tell.

```
GitHub Pull Report
Generated: 2026-12-15T05:49:03Z
Source list: D:\work\my-repos\.gitz\cache\rojarsmith.json (saved list, 3 entries)
Target directory: D:\work\my-repos\repos
Jobs: 1 at a time

[OK]     alpha Updating 3097302..39ff70b | Fast-forward | f.txt | 2 +- | 1 file changed, 1 insertion(+), 1 deletion(-)
[FAILED] beta
         error: Your local changes to the following files would be overwritten by merge:
             f.txt
         Please commit your changes or stash them before you merge.
         Aborting
[OK]     gamma Already up to date.

Summary: 1 FAILED, 2 OK

Failed (1):
  beta  Uncommitted changes would be overwritten: f.txt
```

`--all` searches sub-folders too, skips symbolic links, and does not look inside a repository it found.

#### Pulling several repositories at the same time

By default gitz pulls one repository at a time. `gitz config pull-jobs N` makes N the workspace default, and `--jobs N` (or `-j N`) sets it for one run and wins over the setting. Both accept 1 to 12; a larger number is lowered to 12 with a message, and 0 or text is an error.

Why 12: GitHub publishes no limit on how many git connections one user may open at once. The figure it does publish for git reads is a recommended maximum of 15 read operations (clone or fetch) per second per repository ([Repository limits](https://docs.github.com/en/repositories/creating-and-managing-repositories/repository-limits)). gitz treats that figure as a limit for the whole run, not per repository, and keeps to 80% of it so it stays clearly inside the range: 15 × 80% = 12. GitHub's limit for API calls (100 requests at once, [REST API rate limits](https://docs.github.com/en/rest/using-the-rest-api/rate-limits-for-the-rest-api)) is for the API, not for git, and `gitz pull` makes no API calls when it uses a saved list or `--from`. The default stays 1, as tools such as [Antora](https://docs.antora.org/antora/3.1/playbook/git-fetch-concurrency/) recommend for GitHub.

With more than one job:

- Rows appear in list order (for `--all`, path order) as soon as every row above them is finished, and the report is in the same order as with one job. The report header shows `Jobs: N at a time`.
- A failing repository never stops the others. Only a problem that affects every repository (for example, git is not installed) stops the run.
- git and ssh cannot ask questions, because several prompts at once would fight over the keyboard. gitz gives git an empty input, sets `GIT_TERMINAL_PROMPT=0`, and runs ssh with `-o BatchMode=yes`. So use a key in ssh-agent (or one without a passphrase) for ssh URLs, and a credential helper (Git Credential Manager on Windows) for https URLs. A repository that needs a typed password fails with git's message, and gitz suggests `-j 1`.
- gitz does not change ssh when you chose the ssh command yourself: `GIT_SSH_COMMAND` or `GIT_SSH` in the environment, or `core.sshCommand` in git's settings for that repository.

#### What the screen shows, and what the report keeps

On the screen, each row's status is colored: OK and CLONED green, FAILED red, and the statuses that need a look (SKIPPED, MISSING, NOT_A_GIT_REPO, NO_REMOTE, REMOTE_MISMATCH, EXTRA) yellow. A FAILED row puts the reason on the lines below it, cut down to the line or two of git's message that matter, with a hint when gitz recognises the problem. After the summary, the failed repositories are listed again, so you do not have to scroll back. This is `gitz pull -j 8` in PowerShell (without the colors):

```
Pulling 4 repositories, up to 8 at a time ...
[FAILED]         storage
                 Uncommitted changes would be overwritten: README.md
                 hint: commit or stash them (git stash) in that folder, then pull again
[OK]             stm32-knight        Already up to date.
[FAILED]         stream-relay-nodejs
                 kex_exchange_identification: read: Software caused connection abort
                 hint: network or connection problem; run the command again
[OK]             to-mdx              Fast-forward, 1 file changed, 1 insertion(+), 1 deletion(-)

Summary: 2 FAILED, 2 OK

Failed (2):
  storage              Uncommitted changes would be overwritten: README.md
  stream-relay-nodejs  kex_exchange_identification: read: Software caused connection abort
Report saved to D:\work\my-repos\.gitz\reports\pull.txt
```

Before, the same two failures were one long line each, with git's lines joined by ` | `.

The report file (`.gitz\reports\pull.txt`) is plain text with no color codes, and keeps all of git's message under each FAILED row, as in the example above.

When colors are used:

- `--color auto` (the default): only when the output goes to a terminal. Output redirected to a file (`gitz pull > out.txt`) or piped to another program gets none. Setting the `NO_COLOR` environment variable (to anything but empty) or `TERM=dumb` turns them off.
- `--color always` or `--color never` decides it for one run (`--color=always` works too). Like `-C`, it can go anywhere on the command line, and it wins over `NO_COLOR`.

On Windows, gitz turns on the console's support for colors (virtual terminal mode) when it starts. This works in Windows PowerShell 5.1 and PowerShell 7 on Windows 10 and 11, in cmd.exe, and in Windows Terminal; gitz switches the console back when it ends. On an older console that does not support it, gitz prints without colors. In Git Bash, gitz recognises its terminal and uses colors too. The output stays plain ASCII (no box-drawing characters or emoji), so it shows correctly with any console code page, such as cp950.

How gitz shortens git's message: it recognises local changes or untracked files that would be overwritten (and lists the files), merge conflicts, branches that have diverged, a branch without an upstream, refused SSH keys, an unknown host key, a password that could not be asked for, a repository that is not found, and network or connection errors. For anything else it shows git's `error:` and `fatal:` lines. It reads git's English messages; with git set to another language, it shows git's own first lines instead.

### 3.7 Check the folder against the list

```powershell
gitz check
gitz check --strict        # exit code 1 if anything is not OK
```

For each listed repository: OK, MISSING, NOT_A_GIT_REPO, NO_REMOTE (no `origin`) or REMOTE_MISMATCH (`origin` points to another repository). Git repositories in the folder that are not in the list are shown as EXTRA. The remote check compares owner and name, ignoring case and whether the URL is ssh or https. The report is saved to `.gitz\reports\check.txt`.

```
[OK] alpha git@github.com:rojarsmith/alpha.git
[OK] beta  git@github.com:rojarsmith/beta.git

Extra local git repositories not in the list:
[EXTRA] old-copy remote: https://github.com/rojarsmith/gamma.git

Summary: 2 OK, 1 EXTRA
```

### 3.8 List the local folders

```powershell
gitz local                 # names, one per line
gitz local --long          # also: is it a git repository, and its origin
gitz local --output projects.txt
```

### 3.9 Deploy key for one repository

Run this **on the computer that needs access**, for example a server that pulls one repository:

```bash
gitz deploy-key rojarsmith/my-app            # read-only
gitz deploy-key my-app --write               # owner from the workspace; allows push
gitz deploy-key my-app --dry-run             # only show what would happen
```

What it does:

1. Makes a key pair `~/.ssh/gitz-deploy-<owner>-<repo>` with `ssh-keygen` (ed25519; `--type rsa` for RSA 4096). An existing key is reused.
2. Adds the public key to the repository as a deploy key, **read-only** unless `--write` is given. If the repository already has this key, nothing is added.
3. Adds GitHub's SSH host keys to `~/.ssh/known_hosts`. They come from GitHub's `/meta` API over HTTPS, so no unverified `ssh-keyscan` is needed.
4. Adds a `Host github.com-<owner>-<repo>` block to `~/.ssh/config` that uses the key. An existing block with that name is left alone.

Then clone with `git clone git@github.com-<owner>-<repo>:<owner>/<repo>.git`. Each repository gets its own key because GitHub accepts a deploy key on one repository only.

This needs a token with the "Administration: Read and write" permission on that repository (classic token: `repo`). On Linux and macOS, the key, config and known_hosts files are made readable only by you (600). `--no-ssh-config` leaves `~/.ssh/config` and known_hosts alone; `--ssh-config`, `--known-hosts`, `--key`, `--host-alias` and `--title` change the defaults.

### 3.10 Token (optional, except for deploy-key)

Without a token, only public repositories are visible, and GitHub allows 60 requests per hour per IP address. With a token:

- Listing your own account **includes your private repositories**.
- Listing an organization includes the private repositories you can see.
- The `visibility` setting can then be `private` (section 3.3.1).
- The limit rises to 5000 requests per hour.

gitz reads `GITZ_GITHUB_TOKEN`, `GITHUB_TOKEN` and `GH_TOKEN`, in that order, and uses the first one that is set. The token is never written to any file.

```powershell
$env:GITHUB_TOKEN = "<your token>"
gitz list rojarsmith
```

#### Taking the token from the GitHub CLI: `token-source`

If you are signed in with the GitHub CLI (`gh auth login`), gitz can ask it for the token, so no window needs `$env:GH_TOKEN = gh auth token` first. Turn it on once per workspace:

```powershell
gitz config token-source gh
gitz list --save        # header: "token from gh, your own account, includes private"
```

| `token-source` | Where the token comes from |
| --- | --- |
| `env` (default) | Only the three environment variables, as before this setting existed |
| `gh` | The three environment variables first; when none is set, gitz runs `gh auth token --hostname <host>`, with the host of the workspace's `api-url` (`github.com`, or your GitHub Enterprise host) |

- An environment variable still wins over `gh`, and `--no-token` still means no token (gh is not asked).
- gitz asks `gh` only when it calls GitHub. Commands that use the saved list (for example `gitz pull --ff-only`) do not run `gh`. `deploy-key --dry-run` does not run it either.
- If `gh` is not installed or not signed in to that host, gitz stops with an error that says how to sign in (`gh auth login --hostname github.com`). It never falls back to an anonymous, public-only list.
- gitz keeps the token in memory only: it is not printed, not shown in errors and not written to any file. `gh`'s own messages are not shown either.

Create a token on GitHub under Settings → Developer settings → Personal access tokens. A fine-grained token needs only "Metadata: read"; to list private repositories, give it access to those repositories. `gitz deploy-key` also needs "Administration: Read and write" on the repository. Cloning and pulling use git's own credentials (your SSH key or credential helper), not this token.

## 4. Debugging in VS Code

1. Choose a preset as in section 2.
2. Set a breakpoint in `GitHubClient::listRepos` in `src/github.cpp`.
3. In Run and Debug, pick a configuration and press `F5`:
   - `gitz list (MSVC)`, `gitz init (MSVC)`, `gitz clone/pull/check/local (MSVC)`, `gitz unit tests (MSVC)`
   - `gitz list (MinGW gdb)`, `gitz init (MinGW gdb)`, `gitz clone/pull/check/local (MinGW gdb)`
   - `gitz list (Linux gdb)`, `gitz init (Linux gdb)`, `gitz clone/pull/check/local (Linux gdb)`, `gitz unit tests (Linux gdb)`
4. It builds first, then asks for the account to list (default `rojarsmith`), the folder to initialize (default `build/try-workspace`), or the workspace and the command to run.

To debug with a token, start VS Code with `code .` from a terminal where `GITHUB_TOKEN` is set, so the variable is passed through.

To stop at the first failing unit test, set a breakpoint in `testFailed()` in `tests/tests.cpp`. To run only some tests, `gitz_tests list` runs the tests whose names contain `list`; `gitz_tests --list` prints all test names.

## 5. Code layout

```
src/
  main.cpp            entry point: wires in the real environment, current folder and HTTP
  cli.h / cli.cpp     argument parsing and every command
  workspace.*         creating a workspace, finding it from sub-folders, config.json
  github.*            GitHub API: user vs. organization, pagination, deploy keys, /meta, error messages
  repolist.*          reading and writing repository lists, parsing GitHub URLs
  localrepos.*        clone / pull / check over a folder, and the report format
  terminal.*          colors on the screen, and short explanations of git's errors
  deploykey.*         ssh key files, ~/.ssh/config and known_hosts
  runner.h / runner.cpp  running git and ssh-keygen (interface, Windows argument quoting)
  runner_win.cpp      Windows implementation (CreateProcessW)
  runner_posix.cpp    Linux / macOS implementation (fork + execvp)
  http.h              HTTP interface
  http_winhttp.cpp    Windows implementation (WinHTTP)
  http_curl.cpp       Linux / macOS implementation (libcurl)
  http_common.cpp     shared header parsing
  utf8.*              conversions between UTF-8, Windows wide strings and paths
tests/tests.cpp       unit tests (fake HTTP and fake git, no network) and one test with real git
                      on local repositories (Linux / macOS)
third_party/nlohmann  JSON library
docs/logo/            the logo: gitz-logo.svg and PNGs (512, 256, 128, 64)
resources/            Windows icon (gitz.ico) and gitz.rc.in for the exe's icon and version
```

GitHub API calls made by `gitz list`:

1. `GET /users/<account>`: checks the account exists and whether it is a user or an organization.
2. With a token, `GET /user`: checks whether the account is the token's own.
3. One of these endpoints, 100 per page, following the `Link` header's `rel="next"` to the last page:
   - your own account: `/user/repos?affiliation=owner` (includes private; `--affiliation` or the `affiliation` setting changes `owner`)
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
| 1 | The command failed (account not found, network error, rate limit, and so on). For `clone` and `pull`: at least one repository FAILED. For `check --strict`: something is not OK |
| 2 | Wrong command or options |

## 8. License

gitz is licensed under the [Apache License 2.0](LICENSE). Copyright 2026 NEUHEX (https://neuhex.com); see [NOTICE](NOTICE).

gitz includes [nlohmann/json](https://github.com/nlohmann/json) (MIT License, `third_party/nlohmann/LICENSE.MIT`).
