# gitz roadmap

Work planned for coming versions. Nothing here is released yet; what each release contains is in `.github/release-notes/`.

## Next version (after 1.1.0)

### Done on main: choose public, private or both with the `visibility` setting

A workspace setting `visibility` (`all`, `public` or `private`; default `all`, which keeps the old behaviour) and a `--visibility` option on `list`, `clone`, `pull` and `check`. `private` stops with an error when there is no token or the account is another user's, instead of returning public repositories. Saved lists record the visibility they were saved with, and gitz fetches again when a saved list does not hold what the setting asks for. Details in README section 3.3.1.

### Done on main: take the GitHub token from the gh CLI with the `token-source` setting

A workspace setting `token-source`: `env` (default, the three environment variables only, as before) or `gh`. With `gh`, when none of `GITZ_GITHUB_TOKEN`, `GITHUB_TOKEN` and `GH_TOKEN` is set, gitz runs `gh auth token --hostname <host>` itself, with the host of the workspace's `api-url`. A variable still wins and `--no-token` still turns the token off. If `gh` is missing or not signed in, gitz stops with an error instead of listing public repositories only. The `gitz list` header says `token from gh`. The token is kept in memory only. `gh` runs only when gitz calls GitHub, so commands that use the saved list never run it. Details in README section 3.10.

### Done on main: a list without private repositories does not replace one with them

When the saved list has `"includes_private": true` and a new fetch has no private repositories (no token, `--no-token`, or a token of another account), gitz does not save it and stops with an explanation. This covers `gitz list --save`, `--refresh` on `clone`, `pull` and `check`, and the fetch after a saved list does not hold what `visibility` asks for. `--force` replaces the list anyway. `visibility` `public` is never stopped: `list --save` saves the public list on purpose, and `clone`, `pull` and `check` use the fetched list for that run while keeping the saved one. Lists saved by 1.1.0 (no `"visibility"` field) count as `all`. Details in README section 3.4.1.

### Done on main: easier-to-read clone, pull and check output

Status tags are colored on a terminal (OK green, FAILED red, warnings yellow), with `--color auto|always|never` and `NO_COLOR`; output redirected to a file or a pipe gets no colors, and on Windows gitz turns on the console's color mode. A FAILED row puts its reason on indented lines below it, shortened to the key line of git's message plus a hint, and the failed repositories are listed again after the summary. Report files stay plain text and now keep git's whole message under each FAILED row. ASCII only. Details in README section 3.6.
