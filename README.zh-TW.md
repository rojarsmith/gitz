<p align="center">
  <img src="docs/logo/gitz-logo-256.png" alt="gitz logo" width="128">
</p>

<h1 align="center">gitz</h1>

<p align="center"><a href="README.md">English</a> | <b>繁體中文</b></p>

gitz 是管理「一整個資料夾的 git repo」的命令列工具，用 C++23 寫成，用 CMake 建置，可在 VS Code 裡除錯。

| 指令 | 做什麼 |
| --- | --- |
| `gitz init [資料夾] --owner <帳號>` | 把資料夾初始化成 gitz 工作區 |
| `gitz config [設定名稱 [值]]` | 查看或修改工作區設定 |
| `gitz list [帳號]` | 列出某個 GitHub 使用者或組織的**所有** repo（自動翻頁），可另存或匯出清單 |
| `gitz clone [帳號]` | 把清單上還沒在資料夾裡的 repo 全部 clone 下來（`--dry-run` 先看會做什麼） |
| `gitz pull [帳號]` | 在清單上每個 repo 執行 `git pull` 並寫報告；`--all` 則 pull 資料夾底下所有 git repo；`-j N` 最多同時 pull 12 個 |
| `gitz check [帳號]` | 比對清單和資料夾：缺少的 clone、remote 不對、多出來的 repo |
| `gitz local` | 列出 repos 資料夾裡的資料夾 |
| `gitz deploy-key [擁有者/]REPO` | 用專屬的 deploy key 讓這台電腦可以用 SSH 存取某一個 repo |

`clone`、`pull`、`check` 需要 PATH 上有 `git`；`deploy-key` 需要 `ssh-keygen`（OpenSSH 附的，Windows 11 和 Git for Windows 都有）。gitz 直接執行這些程式，不經過 shell。

## 1. 需要的工具

| 平台 | 編譯器 | 其他 |
| --- | --- | --- |
| Windows 11 | Visual Studio 2022 17.4 以上（或 VS 2026）的 C++ 桌面開發工作負載；或 MSYS2 UCRT64 的 g++ 13 以上 | CMake 3.25 以上、Ninja（VS 已內建） |
| Linux | g++ 13 以上，或 clang 19 以上 | CMake 3.25 以上、Ninja、libcurl 開發套件（Ubuntu：`sudo apt install libcurl4-openssl-dev`） |

預設建置 64 位元（x64）。CMake 偵測到 32 位元編譯器會直接停下並說明原因，例如在 MSYS2 的 MINGW32 終端機或 x86 的 Developer Prompt 裡。真的要 32 位元版，加上 `-DGITZ_ALLOW_32BIT=ON`。`gitz --version`（或 `gitz version`）會顯示目前是幾位元，以及作者和公司，例如：

```
gitz 1.2.0 (windows x64, 64-bit)
Author:  Rojar Smith
Company: NEUHEX (https://neuhex.com)
```

不需要另外下載任何函式庫：

- Windows 用系統內建的 WinHTTP 連網。
- JSON 用 [nlohmann/json 3.11.3](https://github.com/nlohmann/json)（MIT），單一標頭檔已放在 `third_party/nlohmann/`。

為什麼是 C++23：錯誤處理全部用 `std::expected`，這是 C++23 才有的。上面列的編譯器都支援。clang 18 搭配 GCC 13 的標準函式庫時看不到 `std::expected`，所以 clang 要 19 以上。

## 2. 建置

### Windows：VS Code（建議）

1. 安裝 VS Code 擴充套件 **C/C++** 和 **CMake Tools**（打開專案時 VS Code 會提示）。
2. 用 VS Code 開啟 gitz 資料夾。
3. 狀態列選 Configure Preset：`Windows MSVC Debug`（或 `Windows MinGW-w64 Debug`）。
4. 按 `F7`（或狀態列的 Build）建置。

### Windows：命令列

在「Developer PowerShell for VS」裡：

```powershell
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug
ctest --preset windows-msvc-debug
```

產出的程式在 `build\windows-msvc-debug\gitz.exe`。

不想開 Developer PowerShell，也可以讓 CMake 自己找 Visual Studio：

```powershell
cmake -S . -B build\vs -A x64
cmake --build build\vs --config Debug
```

這時程式在 `build\vs\Debug\gitz.exe`。

MSYS2 UCRT64 終端機（g++）：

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

程式在 `build/linux-debug/gitz`。另有 `linux-release`，以及開 AddressSanitizer/UBSan 的 `linux-asan`。

### GitHub Actions

`.github/workflows/build.yml` 會在 GitHub 上編譯 Linux x64、Windows x64（MSVC）和 macOS Apple Silicon（arm64）版，每個平台都跑單元測試。推送 tag 時會自動執行，也可以在 Actions 頁面手動執行（Run workflow，可填 tag、分支或 commit）。編好的檔案（例如 `gitz-1.2.0-macos-arm64.tar.gz`）在那次執行頁面的 Artifacts 底下，下載下來就是那個檔案本身。編譯的是 tag 而且三個平台都成功時，流程還會為那個 tag 發行 GitHub Release，附上三個檔案，說明文字用 `.github/release-notes/<tag>.md`；已經存在的 Release 不會被修改。macOS 版用的是 macOS 內建的 libcurl，需要 macOS 14 以上。

### 發行檔的內容

每個發行檔解開後是一個同名的資料夾，例如：

```text
gitz-1.2.0-windows-x64\            gitz-1.2.0-linux-x64/（macOS 相同）
  LICENSE                            LICENSE
  NOTICE                             NOTICE
  bin\gitz.exe                       bin/gitz
  docs\README.md                     share/doc/gitz/README.md
  docs\README.zh-TW.md               share/doc/gitz/README.zh-TW.md
```

把 `bin` 資料夾加進 PATH，或把程式複製到已經在 PATH 裡的地方。Linux 和 macOS 的結構跟 `/usr/local` 一樣，所以也可以用 `sudo cp -R gitz-1.2.0-linux-x64/bin gitz-1.2.0-linux-x64/share /usr/local/`。從原始碼建置也能得到同樣的結構：`cmake --install build --prefix <資料夾>` 會照這個結構安裝（LICENSE 和 NOTICE 放在說明文件資料夾），在建置資料夾執行 `cpack -C Release` 會做出發行檔（安裝規則在 `CMakeLists.txt`）。

## 3. 試用

以下用 Windows 的路徑示範，Linux 把 `gitz.exe` 換成 `gitz` 即可。先把建好的程式放進 PATH，或直接打完整路徑。

### 3.1 初始化工作區

```powershell
gitz init D:\work\my-repos --owner rojarsmith
```

會建立：

```
D:\work\my-repos\
  .gitz\
    config.json     工作區設定
    cache\          存放 gitz list --save 的清單（clone/pull/check 也會存）
    reports\        gitz pull 和 gitz check 寫的報告
  repos\            gitz clone 把 repo 放這裡
```

`config.json` 內容：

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

其他選項：

- 不給資料夾就初始化目前所在的資料夾。
- `--name` 改工作區名稱（預設用資料夾名）。
- `--repos-dir` 改 clone 存放位置。
- `--api-url` 給 GitHub Enterprise 用。

同一個資料夾初始化兩次會報錯，不會蓋掉原本的設定。在另一個工作區裡面再建工作區也會報錯。

### 3.2 列出帳號的所有 repo

```powershell
cd D:\work\my-repos
gitz list                  # 用工作區的 --owner
gitz list torvalds         # 指定任何使用者
gitz list microsoft        # 組織也可以，會自動翻頁拿到全部
```

在工作區裡任何子資料夾執行都可以，gitz 會往上層找 `.gitz\config.json`，跟 git 找 `.git` 一樣。也可以用 `-C <資料夾>` 指定位置。

#### 用哪個工作區

gitz 依這個順序決定工作區：

1. 有 `-C <資料夾>` 時：用包含該資料夾的工作區，不看 GITZ_WORKSPACE。
2. 包含目前資料夾的工作區。
3. 不在任何工作區裡時：用 `GITZ_WORKSPACE` 環境變數指定的資料夾。相對路徑從目前資料夾算起，指到工作區裡的子資料夾也可以。

`GITZ_WORKSPACE` 有設但找不到工作區時，gitz 會報錯停下，不會默默忽略。設成空字串等於沒設。

```powershell
# 只在這個 PowerShell 視窗有效
$env:GITZ_WORKSPACE = "D:\work\my-repos"
gitz list                  # 在任何資料夾都會用 D:\work\my-repos 和它的 --owner

# 之後開的每個視窗都有效（目前使用者）
[Environment]::SetEnvironmentVariable("GITZ_WORKSPACE", "D:\work\my-repos", "User")

# 在這個視窗取消
Remove-Item Env:GITZ_WORKSPACE
```

Linux：`export GITZ_WORKSPACE=~/work/my-repos`。

輸出範例：

```
GitHub user rojarsmith (no token, public repositories only)

NAME       VISIBILITY  LANGUAGE  LAST PUSH   NOTES
gitz       public      C++       2026-12-15
old-thing  public      -         2021-03-02  fork, archived

2 repositories: 2 public, 0 private, 1 forks, 1 archived
GitHub API requests left this hour: 57
```

選項：

| 選項 | 作用 |
| --- | --- |
| `--json` | 輸出 JSON 陣列（含 clone_url、ssh_url、預設分支等），方便接其他工具 |
| `--no-forks` | 不列出 fork |
| `--no-archived` | 不列出已封存的 |
| `--visibility all\|public\|private` | 只列 public 或只列 private repo（見 3.3.1）。預設：工作區的 `visibility` 設定，沒有就 `all` |
| `--save` | 同時存到工作區的 `.gitz\cache\<帳號>.json`；clone、pull、check 會用它 |
| `--force` | 搭配 `--save`：已存清單含 private、這次卻沒有時，照樣覆寫（見 3.4.1） |
| `--export 檔案` | 另外寫成每行 `public\|private URL` 的檔案 |
| `--protocol ssh\|https` | `--export` 寫哪一種 URL（預設：工作區的 `protocol` 設定，沒有就 ssh） |
| `--affiliation 清單` | 只對自己的帳號有效（需要 token）：`owner`、`collaborator`、`organization_member`，用逗號分隔。預設：工作區的 `affiliation` 設定，沒有就 `owner` |
| `--per-page N` | 每次 API 請求拿幾個 repo，1 到 100（預設 100） |
| `--no-token` | 就算有設 token 也用匿名方式呼叫（也不問 `gh`） |
| `--api-url URL` | 改用其他 GitHub API，例如 GitHub Enterprise |

用 `--json` 時，像「affiliation 被忽略」這類提示會印到 stderr，stdout 保持是合法的 JSON。

### 3.3 工作區設定

```powershell
gitz config                      # 顯示所有設定
gitz config protocol https       # clone 改用 https URL，不用 ssh
gitz config affiliation owner,collaborator
gitz config owner my-org
gitz config pull-jobs 8          # gitz pull 同時更新 8 個 repo
gitz config visibility private   # 只處理 private repo
gitz config token-source gh      # 沒設環境變數時，向 GitHub CLI 拿 token
```

設定名稱：`name`、`owner`、`repos-dir`、`api-url`、`affiliation`、`protocol`、`pull-jobs`（1 到 12，預設 1，見 3.6）、`visibility`（`all`、`public` 或 `private`，預設 `all`，見 3.3.1）、`token-source`（`env` 或 `gh`，預設 `env`，見 3.10）。Token 本身不是設定：`token-source` 只決定 gitz 從哪裡拿 token，token 不會寫進任何檔案（見 3.10）。

#### 3.3.1 只抓 public 或只抓 private repo

`visibility` 設定決定 gitz 處理這個帳號的哪些 repo。`list`、`clone`、`pull`、`check` 都照它走。

| 值 | 處理哪些 repo |
| --- | --- |
| `all`（預設） | public 和 private，以 token 看得到的為準。沒有 token 時就只有 public，跟有這個設定之前一樣 |
| `public` | 只有 public。不需要 token |
| `private` | 只有 private。需要 token（見 3.10） |

```powershell
gitz config visibility private      # 這個工作區：只處理 private repo
gitz list                           # 列出 private 的
gitz clone --visibility public      # 只有這一次：public 的
gitz config visibility all          # 改回全部
```

- `list`、`clone`、`pull`、`check` 加 `--visibility all|public|private` 只對這一次有效，優先於設定。
- `private` 不會默默變成只抓 public：沒有 token，或列的是別人的帳號（GitHub 只給看別人的 public repo）時，gitz 會直接報錯停下。組織可以，只要 token 看得到它的 private repo。
- GitHub Enterprise 的 `internal` repo 算 private。
- `clone`、`pull`、`check` 從 GitHub 抓的清單會整份存起來，用的時候才套用設定，所以改設定不用加 `--refresh`。`gitz list --save` 只存它列出來的那些。存的清單不含設定要的 repo 時（例如當初用 `public` 存的，或沒有 token 時抓的而設定是 `private`），gitz 會重新抓並說明原因。
- `--from` 檔案裡只有 URL 的行沒有標 public 或 private，不管設定為何都會保留，並印出警告。
- 被設定排除、但資料夾裡有 clone 的 repo，`check` 會標成 EXTRA，跟 `--no-forks` 一樣。`pull --all` 不看這個設定，因為它會 pull 資料夾裡所有 repo。

### 3.4 clone、pull、check 的清單從哪裡來

`clone`、`pull`、`check` 都是針對一份 repo 清單。gitz 依序用第一個符合的：

1. `--from 檔案`：清單檔，可以是
   - gitz 存的清單（`.gitz\cache\*.json`），或 `gitz list --json` 的輸出，
   - 每行 `public|private URL` 的純文字檔（`gitz list --export` 寫出的格式），
   - 或每行一個 clone URL 的純文字檔。`#` 開頭的行會略過。
2. 工作區裡為這個帳號存的清單（`.gitz\cache\<帳號>.json`）。
3. GitHub。在工作區裡抓到的清單會存起來，下一個指令就不用再問 GitHub。加 `--refresh` 一定重新抓。

repo 放在工作區的 repos 資料夾，或 `--dir 資料夾` 指定的位置。不在工作區裡時一定要給 `--dir`。每個 repo 的資料夾名稱就是 repo 名稱（`repos\<名稱>`）。不能安全當資料夾名的名稱，以及同名的第二個 repo，會略過並標成 SKIPPED。

`--no-forks`、`--no-archived`、`--visibility`（或 `visibility` 設定，見 3.3.1）跟 `gitz list` 一樣可以過濾清單。

#### 3.4.1 含 private 的已存清單不會被沒有 private 的清單蓋掉

沒有 token（或加了 `--no-token`，或 token 是別的帳號的）時抓到的只有 public repo。如果 gitz 把它存進去蓋掉含 private 的清單，`pull` 就不再更新那些 private repo，`check` 也會把它們的資料夾標成 EXTRA，而且不會說原因。所以當已存清單含 private（檔案裡 `"includes_private": true`），新清單卻沒有時，gitz 不存，直接停下：

```text
gitz: error: the saved list D:\work\.gitz\cache\rojarsmith.json has private repositories, but the list just fetched from GitHub has none (no GitHub token was found, so GitHub showed public repositories only). It was not saved: clone, pull and check would no longer see the private repositories.
  To include them: set GITZ_GITHUB_TOKEN, GITHUB_TOKEN or GH_TOKEN, or let gitz take the token from the GitHub CLI: gitz config token-source gh, then run this again.
  To replace the saved list anyway: run this again with --force.
```

- 適用於 `gitz list --save`、`clone`／`pull`／`check` 的 `--refresh`，以及已存清單不含 `visibility` 設定要的 repo 時 gitz 自動重抓的情況。
- `--force`（`list --save`、`clone`、`pull`、`check` 都可以加）照樣覆寫。
- `public` 是刻意的選擇，所以不會擋：`gitz list --save --visibility public` 會存只有 public 的清單；`visibility` 為 `public` 的 `clone`、`pull`、`check` 這次用新抓的清單，但保留已存的那份。
- gitz 1.1.0 存的清單（沒有 `"visibility"` 欄位）視為 `all`，看 `"includes_private"` 決定要不要保護。
- 直接用已存清單、不重抓的指令（例如 `gitz pull --ff-only`）完全不需要 token。

### 3.5 全部 clone

```powershell
gitz clone --dry-run       # 看會 clone 哪些
gitz clone                 # clone 還沒有的
gitz clone --protocol https
gitz clone --from D:\old\urls.txt --dir D:\src
```

已經存在的資料夾一律不動（EXISTS）。每個 repo 會在目標資料夾執行 `git clone -- <URL> <名稱>`。只要有一個 clone 失敗（FAILED），結束碼就是 1。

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

ssh URL 需要 GitHub 認得你帳號的 SSH 金鑰。沒有的話用 `--protocol https`，或 `gitz config protocol https`。

### 3.6 全部 pull

```powershell
gitz pull                  # 清單上每個已經有資料夾的 repo
gitz pull --ff-only        # 只快轉，不產生 merge commit
gitz pull --all            # 資料夾底下所有 git repo，不需要清單
gitz pull --all --dir D:\src
gitz pull --jobs 8         # 同時 pull 8 個 repo（簡寫 -j 8）
```

報告會印出來，也存到 `.gitz\reports\pull.txt`（`--report 檔案` 改位置，`--no-report` 不存）。狀態有：OK、FAILED、NOT_A_GIT_REPO、MISSING（在清單上但還沒 clone）、SKIPPED。只要有一個 pull 失敗，結束碼就是 1，腳本可以據此判斷。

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

`--all` 也會找子資料夾，略過符號連結，找到 repo 後不再往它裡面找。

#### 同時 pull 多個 repo

預設一次 pull 一個 repo。`gitz config pull-jobs N` 把 N 設成這個工作區的預設，`--jobs N`（或 `-j N`）只對這一次有效，而且優先於設定。兩者都接受 1 到 12；超過 12 會降成 12 並印出提示，0 或非數字是錯誤。

為什麼是 12：GitHub 沒有公布一個使用者同時能開幾條 git 連線。它公布的 git 讀取數字是每個 repo 每秒最多 15 次讀取（clone 或 fetch）的建議上限（[Repository limits](https://docs.github.com/en/repositories/creating-and-managing-repositories/repository-limits)）。gitz 把這個數字當成整次執行的上限，而不是每個 repo 各自的上限，再取 80%，確保明顯留在範圍內：15 × 80% = 12。GitHub 的 API 上限（同時 100 個請求，[REST API rate limits](https://docs.github.com/en/rest/using-the-rest-api/rate-limits-for-the-rest-api)）是針對 API，不是 git；用存好的清單或 `--from` 時，`gitz pull` 完全不呼叫 API。預設維持 1，和 [Antora](https://docs.antora.org/antora/3.1/playbook/git-fetch-concurrency/) 等工具對 GitHub 的建議一致。

多於一個 job 時：

- 每一列在它上面的列都完成後就照清單順序顯示（`--all` 依路徑順序），報告的順序和一次一個時相同。報告開頭會多一行 `Jobs: N at a time`。
- 一個 repo 失敗不會讓其他 repo 停下。只有影響全部 repo 的問題（例如沒裝 git）才會中止。
- git 和 ssh 不能發問，因為好幾個提示同時出現會搶鍵盤。gitz 給 git 空的輸入、設定 `GIT_TERMINAL_PROMPT=0`，並用 `-o BatchMode=yes` 執行 ssh。所以 ssh URL 請用放在 ssh-agent 裡（或沒有 passphrase）的金鑰，https URL 請用 credential helper（Windows 上是 Git Credential Manager）。需要手動輸入密碼的 repo 會失敗並顯示 git 的訊息，gitz 會建議改用 `-j 1`。
- 你自己指定了 ssh 指令時 gitz 不會改動：環境變數 `GIT_SSH_COMMAND` 或 `GIT_SSH`，或該 repo 的 git 設定 `core.sshCommand`。

#### 畫面上顯示什麼，報告檔保留什麼

畫面上每一列的狀態會加顏色：OK 和 CLONED 是綠色，FAILED 是紅色，需要看一下的狀態（SKIPPED、MISSING、NOT_A_GIT_REPO、NO_REMOTE、REMOTE_MISMATCH、EXTRA）是黃色。FAILED 那一列會把原因放在下面幾行，只留 git 訊息中重要的一兩行；gitz 認得問題時再加一行提示（hint）。摘要之後會再列一次失敗的 repo，不用往上捲。以下是在 PowerShell 執行 `gitz pull -j 8` 的畫面（不含顏色）：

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

以前同樣兩個失敗各是一長行，git 的多行訊息用 ` | ` 接在一起。

報告檔（`.gitz\reports\pull.txt`）是純文字，沒有顏色碼，每個 FAILED 列下面保留 git 的完整訊息，如上面的報告範例。

什麼時候有顏色：

- `--color auto`（預設）：只有輸出到終端機時才有。導向檔案（`gitz pull > out.txt`）或用管線交給其他程式時不加。設定環境變數 `NO_COLOR`（非空值）或 `TERM=dumb` 也會關掉。
- `--color always` 或 `--color never` 只對這一次決定（也可寫成 `--color=always`）。它和 `-C` 一樣可以放在命令列任何位置，而且優先於 `NO_COLOR`。

在 Windows 上，gitz 啟動時會開啟主控台的顏色支援（virtual terminal 模式），結束時還原。Windows 10 和 11 上的 Windows PowerShell 5.1、PowerShell 7、cmd.exe 和 Windows Terminal 都支援；不支援的舊主控台會改成不加顏色。在 Git Bash 裡 gitz 也認得它的終端機，一樣有顏色。輸出只用 ASCII 字元（沒有方框線或 emoji），所以任何主控台字碼頁（例如 cp950）都能正確顯示。

gitz 怎麼縮短 git 的訊息：它認得會被覆蓋的本機修改或未追蹤檔案（並列出檔名）、合併衝突、本機和遠端分支分岔、分支沒有 upstream、SSH 金鑰被拒、不認得的主機金鑰、需要密碼卻無法詢問、找不到 repo，以及網路或連線錯誤。其他情況顯示 git 的 `error:` 和 `fatal:` 行。它讀的是 git 的英文訊息；git 設成其他語言時，改顯示 git 自己的前幾行。

### 3.7 比對資料夾和清單

```powershell
gitz check
gitz check --strict        # 只要有一項不是 OK，結束碼就是 1
```

清單上每個 repo 會是：OK、MISSING、NOT_A_GIT_REPO、NO_REMOTE（沒有 `origin`）或 REMOTE_MISMATCH（`origin` 指向別的 repo）。資料夾裡有、清單上沒有的 git repo 標成 EXTRA。remote 比對的是擁有者和名稱，不分大小寫，也不管 URL 是 ssh 還是 https。報告存到 `.gitz\reports\check.txt`。

```
[OK] alpha git@github.com:rojarsmith/alpha.git
[OK] beta  git@github.com:rojarsmith/beta.git

Extra local git repositories not in the list:
[EXTRA] old-copy remote: https://github.com/rojarsmith/gamma.git

Summary: 2 OK, 1 EXTRA
```

### 3.8 列出本機資料夾

```powershell
gitz local                 # 名稱，一行一個
gitz local --long          # 另外顯示是不是 git repo、origin 是什麼
gitz local --output projects.txt
```

### 3.9 為單一 repo 設定 deploy key

在**需要存取的那台電腦上**執行，例如只需要 pull 某個 repo 的伺服器：

```bash
gitz deploy-key rojarsmith/my-app            # 唯讀
gitz deploy-key my-app --write               # 擁有者用工作區設定；允許 push
gitz deploy-key my-app --dry-run             # 只顯示會做什麼
```

它會做這些事：

1. 用 `ssh-keygen` 產生金鑰 `~/.ssh/gitz-deploy-<擁有者>-<repo>`（ed25519；`--type rsa` 則是 RSA 4096）。已經有就沿用。
2. 把公鑰加到該 repo 當 deploy key，除非給 `--write`，否則是**唯讀**。repo 上已經有這把金鑰就不重複加。
3. 把 GitHub 的 SSH 主機金鑰加進 `~/.ssh/known_hosts`。主機金鑰是透過 HTTPS 從 GitHub 的 `/meta` API 取得，不用未經驗證的 `ssh-keyscan`。
4. 在 `~/.ssh/config` 加一段 `Host github.com-<擁有者>-<repo>`，指定用這把金鑰。已有同名的段落就不動。

之後用 `git clone git@github.com-<擁有者>-<repo>:<擁有者>/<repo>.git` clone。每個 repo 各用一把金鑰，因為 GitHub 的 deploy key 只能用在一個 repo。

需要對該 repo 有「Administration: Read and write」權限的 token（classic token 則是 `repo`）。在 Linux 和 macOS 上，金鑰、config、known_hosts 都設成只有你能讀（600）。`--no-ssh-config` 不改 `~/.ssh/config` 和 known_hosts；`--ssh-config`、`--known-hosts`、`--key`、`--host-alias`、`--title` 可以改預設值。

### 3.10 Token（可不設，deploy-key 例外）

沒有 token 時只看得到公開 repo，而且 GitHub 一小時只給同一個 IP 60 次請求。設了 token 後：

- 列自己的帳號時，**私有 repo 也會列出**。
- 列組織時，會包含你有權限看的私有 repo。
- `visibility` 設定這時才能用 `private`（見 3.3.1）。
- 一小時上限變 5000 次。

gitz 依序讀 `GITZ_GITHUB_TOKEN`、`GITHUB_TOKEN`、`GH_TOKEN` 三個環境變數，用第一個有值的。Token 不會寫進任何檔案。

```powershell
$env:GITHUB_TOKEN = "<你的 token>"
gitz list rojarsmith
```

#### 從 GitHub CLI 拿 token：`token-source`

如果你已經用 GitHub CLI 登入（`gh auth login`），gitz 可以直接向它拿 token，不用每個視窗先跑 `$env:GH_TOKEN = gh auth token`。每個工作區設定一次：

```powershell
gitz config token-source gh
gitz list --save        # 標題會顯示 "token from gh, your own account, includes private"
```

| `token-source` | token 從哪裡來 |
| --- | --- |
| `env`（預設） | 只看那三個環境變數，跟有這個設定之前一樣 |
| `gh` | 先看三個環境變數；都沒設時，gitz 執行 `gh auth token --hostname <主機>`，主機取自工作區的 `api-url`（`github.com`，或你的 GitHub Enterprise 主機） |

- 環境變數仍然優先於 `gh`；`--no-token` 仍然代表不用 token（不會問 `gh`）。
- gitz 只在要呼叫 GitHub 時才問 `gh`。用已存清單的指令（例如 `gitz pull --ff-only`）不會執行 `gh`，`deploy-key --dry-run` 也不會。
- `gh` 沒安裝或沒登入那個主機時，gitz 會報錯停下，並告訴你怎麼登入（`gh auth login --hostname github.com`）。絕不會默默改成匿名、只抓 public。
- token 只放在記憶體：不會印出來、不會出現在錯誤訊息、不會寫進檔案。`gh` 自己的訊息也不會顯示。

Token 在 GitHub 的 Settings → Developer settings → Personal access tokens 建立。Fine-grained token 只要給「Metadata: read」，要列私有 repo 就選要讓它看到的 repo。`gitz deploy-key` 另外需要該 repo 的「Administration: Read and write」。clone 和 pull 用的是 git 自己的認證（你的 SSH 金鑰或 credential helper），不是這個 token。

## 4. 在 VS Code 除錯

1. 依第 2 節選好 preset。
2. 在 `src/github.cpp` 的 `GitHubClient::listRepos` 設中斷點。
3. 到「執行與偵錯」選一個設定後按 `F5`：
   - `gitz list (MSVC)`、`gitz init (MSVC)`、`gitz clone/pull/check/local (MSVC)`、`gitz unit tests (MSVC)`
   - `gitz list (MinGW gdb)`、`gitz init (MinGW gdb)`、`gitz clone/pull/check/local (MinGW gdb)`
   - `gitz list (Linux gdb)`、`gitz init (Linux gdb)`、`gitz clone/pull/check/local (Linux gdb)`、`gitz unit tests (Linux gdb)`
4. 會先自動建置，再問你要查的帳號（預設 `rojarsmith`）、要初始化的資料夾（預設 `build/try-workspace`），或要用的工作區和要執行的指令。

除錯時要用 token：在設好 `GITHUB_TOKEN` 的終端機裡執行 `code .` 開 VS Code，環境變數就會帶進去。

單元測試想停在第一個失敗處：在 `tests/tests.cpp` 的 `testFailed()` 設中斷點。只跑部分測試：`gitz_tests list` 只跑名稱含 `list` 的測試，`gitz_tests --list` 列出全部測試名稱。

## 5. 程式結構

```
src/
  main.cpp            進入點：接上真正的環境變數、目前資料夾、HTTP
  cli.h / cli.cpp     指令解析與所有指令
  workspace.*         工作區建立、往上層尋找、config.json 讀寫
  github.*            GitHub API：判斷使用者或組織、翻頁、deploy key、/meta、錯誤訊息
  repolist.*          讀寫 repo 清單、解析 GitHub URL
  localrepos.*        對資料夾做 clone / pull / check，以及報告格式
  terminal.*          畫面上的顏色，以及 git 錯誤訊息的簡短說明
  deploykey.*         ssh 金鑰檔、~/.ssh/config、known_hosts
  runner.h / runner.cpp  執行 git 和 ssh-keygen（介面、Windows 參數加引號）
  runner_win.cpp      Windows 實作（CreateProcessW）
  runner_posix.cpp    Linux / macOS 實作（fork + execvp）
  http.h              HTTP 介面
  http_winhttp.cpp    Windows 實作（WinHTTP）
  http_curl.cpp       Linux / macOS 實作（libcurl）
  http_common.cpp     共用：header 解析
  utf8.*              UTF-8 與 Windows 寬字元、路徑之間的轉換
tests/tests.cpp       單元測試（假的 HTTP 和假的 git，不連網），外加一個在本機 repo 上
                      用真正 git 跑的測試（Linux / macOS）
third_party/nlohmann  JSON 函式庫
docs/logo/            logo：gitz-logo.svg 和各尺寸 PNG（512、256、128、64）
resources/            Windows 圖示（gitz.ico），以及 exe 圖示和版本資訊用的 gitz.rc.in
```

`gitz list` 呼叫的 GitHub API：

1. `GET /users/<帳號>`：確認帳號存在，判斷是使用者還是組織。
2. 有 token 時 `GET /user`：判斷是不是 token 自己的帳號。
3. 依結果選一個端點，每頁 100 筆，照 `Link` header 的 `rel="next"` 一直翻到最後一頁：
   - 自己的帳號：`/user/repos?affiliation=owner`（含私有；`--affiliation` 或 `affiliation` 設定可以改 `owner`）
   - 組織：`/orgs/<組織>/repos?type=all`
   - 其他使用者：`/users/<帳號>/repos?type=owner`

翻頁連結如果指到 API 以外的主機，gitz 會停下來，不會把 token 送出去。

## 6. 代理伺服器

- Windows：預設用系統的 Proxy 設定。有設 `HTTPS_PROXY` 時改用它，`NO_PROXY` 裡的主機和 localhost 不走代理。
- Linux：libcurl 自己讀 `https_proxy` / `no_proxy`。公司網路若會解開 TLS，可用 `SSL_CERT_FILE` 或 `CURL_CA_BUNDLE` 指定 CA 憑證檔。

## 7. 結束碼

| 碼 | 意思 |
| --- | --- |
| 0 | 成功 |
| 1 | 執行失敗（帳號不存在、網路錯誤、超過請求上限等）。`clone` 和 `pull`：至少一個 repo 失敗。`check --strict`：有任何一項不是 OK |
| 2 | 指令或參數寫錯 |

## 8. 授權

gitz 採用 [Apache License 2.0](LICENSE) 授權。Copyright 2026 NEUHEX (https://neuhex.com)，見 [NOTICE](NOTICE)。

gitz 內含 [nlohmann/json](https://github.com/nlohmann/json)（MIT 授權，`third_party/nlohmann/LICENSE.MIT`）。
