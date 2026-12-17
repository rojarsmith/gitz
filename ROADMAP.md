# gitz roadmap

Work planned for coming versions. Nothing here is released yet; what each release contains is in `.github/release-notes/`.

## Next version (after 1.1.0)

### Done on main: choose public, private or both with the `visibility` setting

A workspace setting `visibility` (`all`, `public` or `private`; default `all`, which keeps the old behaviour) and a `--visibility` option on `list`, `clone`, `pull` and `check`. `private` stops with an error when there is no token or the account is another user's, instead of returning public repositories. Saved lists record the visibility they were saved with, and gitz fetches again when a saved list does not hold what the setting asks for. Details in README section 3.3.1.

### Take the GitHub token from the gh CLI: `token-source` setting

Today gitz reads a token only from `GITZ_GITHUB_TOKEN`, `GITHUB_TOKEN` or `GH_TOKEN`. Someone signed in with `gh` still gets a list of public repositories only, unless they first run `$env:GH_TOKEN = gh auth token` (or `export GH_TOKEN=$(gh auth token)`) in that window.

Plan: a workspace setting `token-source`.

- `env` (default, today's behaviour): only the three environment variables.
- `gh`: when none of the three is set, gitz runs `gh auth token` itself, with `--hostname` matching the workspace's `api-url` for GitHub Enterprise.

Details:

- An environment variable still wins over `gh`, and `--no-token` still turns the token off.
- If `gh` is missing or not signed in, gitz stops with an error. It does not fall back to an anonymous, public-only list.
- The `gitz list` header names the source, for example `token from gh`.
- The token itself is still never written to a file. The setting only says where to get it, so the README sentence "the token is not a setting" becomes "the token itself is not a setting".
- Update both READMEs (sections 3.3 and 3.10), the `gitz config` key list and `--help`.

### Do not let a list without private repositories replace one with them

`gitz list --save`, `--refresh` on `clone`, `pull` and `check`, and any fetch after the saved list was deleted write `.gitz/cache/<account>.json` without asking. When that fetch has no token, the new list holds public repositories only, and the private ones quietly drop out: `pull` stops updating them and `check` reports them as EXTRA.

Plan: when the saved list has `"includes_private": true` and the new fetch does not include private repositories, gitz stops and says why. `--force` replaces the list anyway. This is fixed behaviour, not a setting.

With the `visibility` setting: a list saved with `visibility` `public` (in the cache file's `"visibility"` field) has `"includes_private": false` on purpose. The guard must not stop that save, so it only applies when the new list was asked for with `all` or `private`. `private` already stops before saving when there is no token.
