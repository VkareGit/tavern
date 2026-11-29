# Tavern

A launcher that installs, updates and starts Hearthstone on Linux without
Battle.net and without Wine. Unofficial, not affiliated with Blizzard, local
use only.

Status: foundation. No application code yet; see the board (`backlog board`)
for where the project stands.

## How it will work

Blizzard does not ship Hearthstone for Linux. Tavern downloads the macOS game
files from Blizzard's servers, pairs them with the Linux Unity player of the
same version, supplies stand-ins for the macOS system libraries the game
calls, handles the Battle.net login and starts the game.

## Layout

| Path | Contents |
| --- | --- |
| `backlog/` | tasks, decisions and documents (Backlog.md) |
| `bin/` | scripts: `reference-manifest`, `record-fixtures` |
| `fixtures/ngdp/` | recorded server responses, one directory per game build |
| `fixtures/reference-manifest.tsv` | every file of the reference install: MD5, size, path |
| `reference/` | copy of a working install and the Unity player (not in git) |

## Scripts

```sh
bin/record-fixtures        # record what Blizzard's servers send for the current build
bin/reference-manifest     # list the reference install with sizes and MD5 sums
```

## Board

```sh
backlog board              # in the terminal
backlog browser            # in the browser, http://127.0.0.1:6420
```
