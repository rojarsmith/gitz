# gitz

[English](README.md) | **繁體中文**

gitz 是管理「一整個資料夾的 git repo」的命令列工具，用 C++23 寫成，用 CMake 建置，可在 VS Code 裡除錯。

目前有兩個功能：

| 指令 | 做什麼 |
| --- | --- |
| `gitz init [資料夾] --owner <帳號>` | 把資料夾初始化成 gitz 工作區 |
| `gitz list [帳號]` | 列出某個 GitHub 使用者或組織的**所有** repo（自動翻頁） |

## 1. 需要的工具

| 平台 | 編譯器 | 其他 |
| --- | --- | --- |
| Windows 11 | Visual Studio 2022 17.4 以上（或 VS 2026）的 C++ 桌面開發工作負載；或 MSYS2 UCRT64 的 g++ 13 以上 | CMake 3.25 以上、Ninja（VS 已內建） |
| Linux | g++ 13 以上，或 clang 19 以上 | CMake 3.25 以上、Ninja、libcurl 開發套件（Ubuntu：`sudo apt install libcurl4-openssl-dev`） |

預設建置 64 位元（x64）。CMake 偵測到 32 位元編譯器會直接停下並說明原因，例如在 MSYS2 的 MINGW32 終端機或 x86 的 Developer Prompt 裡。真的要 32 位元版，加上 `-DGITZ_ALLOW_32BIT=ON`。`gitz --version` 會顯示目前是幾位元，例如 `gitz 0.1.0 (windows x64, 64-bit)`。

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
    cache\          存放 gitz list --save 的清單
  repos\            之後 clone 的 repo 放這裡（下一步功能會用到）
```

`config.json` 內容：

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
| `--save` | 同時存到工作區的 `.gitz\cache\<帳號>.json` |
| `--no-token` | 就算有設 token 也用匿名方式呼叫 |

### 3.3 Token（可不設）

沒有 token 時只看得到公開 repo，而且 GitHub 一小時只給同一個 IP 60 次請求。設了 token 後：

- 列自己的帳號時，**私有 repo 也會列出**。
- 列組織時，會包含你有權限看的私有 repo。
- 一小時上限變 5000 次。

gitz 依序讀 `GITZ_GITHUB_TOKEN`、`GITHUB_TOKEN`、`GH_TOKEN` 三個環境變數，用第一個有值的。Token 不會寫進任何檔案。

```powershell
$env:GITHUB_TOKEN = "<你的 token>"
gitz list rojarsmith
```

Token 在 GitHub 的 Settings → Developer settings → Personal access tokens 建立。Fine-grained token 只要給「Metadata: read」，要列私有 repo 就選要讓它看到的 repo。

## 4. 在 VS Code 除錯

1. 依第 2 節選好 preset。
2. 在 `src/github.cpp` 的 `GitHubClient::listRepos` 設中斷點。
3. 到「執行與偵錯」選一個設定後按 `F5`：
   - `gitz list (MSVC)`、`gitz init (MSVC)`、`gitz unit tests (MSVC)`
   - `gitz list (MinGW gdb)`、`gitz init (MinGW gdb)`
   - `gitz list (Linux gdb)`、`gitz init (Linux gdb)`、`gitz unit tests (Linux gdb)`
4. 會先自動建置，再問你要查的帳號（預設 `rojarsmith`）或要初始化的資料夾（預設 `build/try-workspace`）。

除錯時要用 token：在設好 `GITHUB_TOKEN` 的終端機裡執行 `code .` 開 VS Code，環境變數就會帶進去。

單元測試想停在第一個失敗處：在 `tests/tests.cpp` 的 `testFailed()` 設中斷點。只跑部分測試：`gitz_tests list` 只跑名稱含 `list` 的測試，`gitz_tests --list` 列出全部測試名稱。

## 5. 程式結構

```
src/
  main.cpp            進入點：接上真正的環境變數、目前資料夾、HTTP
  cli.h / cli.cpp     指令解析與 init / list 兩個指令
  workspace.*         工作區建立、往上層尋找、config.json 讀寫
  github.*            GitHub API：判斷使用者或組織、翻頁、錯誤訊息
  http.h              HTTP 介面
  http_winhttp.cpp    Windows 實作（WinHTTP）
  http_curl.cpp       Linux / macOS 實作（libcurl）
  http_common.cpp     共用：header 解析
  utf8.*              UTF-8 與 Windows 寬字元、路徑之間的轉換
tests/tests.cpp       單元測試（用假的 HTTP，不連網）
third_party/nlohmann  JSON 函式庫
```

`gitz list` 呼叫的 GitHub API：

1. `GET /users/<帳號>`：確認帳號存在，判斷是使用者還是組織。
2. 有 token 時 `GET /user`：判斷是不是 token 自己的帳號。
3. 依結果選一個端點，每頁 100 筆，照 `Link` header 的 `rel="next"` 一直翻到最後一頁：
   - 自己的帳號：`/user/repos?affiliation=owner`（含私有）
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
| 1 | 執行失敗（帳號不存在、網路錯誤、超過請求上限等） |
| 2 | 指令或參數寫錯 |
