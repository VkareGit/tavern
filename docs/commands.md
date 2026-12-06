<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Commands

For anyone who wants to use Tavern from a terminal or a script: every
command, its options and what its exit status means.

`tavern` alone opens the window. Every other command runs without a
display, and each takes `--json`. `tavern help` lists them all with every
option; this page is a guided version of it.

## The commands

```sh
tavern                      # open the window (the first time it asks where the game goes)
tavern open                 # the same
tavern folder               # where everything is
tavern folder --set DIR     # choose the Tavern folder without the window
tavern folder --move DIR    # move it later, without downloading the game again
tavern folder --forget-move # stop waiting for a move whose disk is not connected
tavern folder --set DIR --replace  # start over with DIR while the chosen folder is missing
tavern status               # what is installed, the newest version, login and game state
tavern install              # install or update the game
tavern verify [--deep]      # check the install and repair what is wrong
tavern launch               # check the install and start the game; wait until it ends
tavern selftest             # start the game headless and check it reaches Battle.net
tavern net-log [--on|--off] # the game's detailed network log, and where the logs of each game are
tavern login --status       # whether a login is saved and can be read for you
tavern logout               # remove the saved Battle.net login
tavern store status         # what the download store holds (also prune, verify)
tavern version              # Tavern's version
tavern version --check      # whether a newer Tavern is out
tavern self-check           # the same, as the window's Check for Tavern updates does (counts as its daily check)
tavern self-update          # update Tavern to the newest release (what the window's Update Tavern does)
tavern self-status          # how this Tavern is installed (package, installed from the AppImage, or a file)
tavern self-install         # from an AppImage: install it on this computer, or update the installed copy
tavern self-uninstall [--remove-game]  # remove the Tavern installed from an AppImage (keeps the game by default)
tavern plan                 # list the files an install needs, from a recorded build (a testing aid)
tavern help                 # every command with its options
```

Options every command takes:

| Option | What |
| --- | --- |
| `--json` | the result as one JSON object; `install`, `verify` and `self-update` print one object per line as they go, the result last |
| `--help` | the same as `tavern help` |
| `--version` | the same as `tavern version` |

## Where a command looks

Every command finds the game, its home and the download store in the Tavern
folder ([files.md](files.md)): those are the defaults `tavern help` names
for `--game-dir`, `--home` and `--store`. Until a folder is chosen, a
command that needs one says so and stops. `--folder DIR` names a folder for
one command; `--game-dir`, `--home`, `--store` and `--settings` name single
places, as tests and test installs do.

## Useful options

| Command | Option | What |
| --- | --- | --- |
| `install`, `verify` | `--region R` | `eu` (default), `us`, `kr` or `cn` |
| `install`, `verify` | `--locale L` | the game's language, `enUS` by default |
| `install`, `verify` | `--parallel N` | downloads at once, 1 to 32 (default 8) |
| `install` | `--dry-run` | ask and plan only; write nothing |
| `verify` | `--deep` | hash every file instead of trusting an unchanged size and time |
| `verify` | `--no-repair` | only report; change nothing and take no lock (status 1 on a problem) |
| `status` | `--offline` | only what is on disk; ask no server |
| `launch` | `--prefix "CMD --"` | run the game through this, for example `"gamescope -f --"` |
| `launch` | `--env NAME=VALUE` | add to the game's environment (repeatable) |
| `launch` | `--keep-graphics`, `--graphics Q`, `--frame-limit N`, `--vsync on\|off` | leave or set the game's graphics settings |
| `launch` | `--check` | only check that the install can start; start nothing |
| `selftest` | `--timeout SECONDS` | 10 to 3600 (default 90) |
| `net-log` | `--on`, `--off` | switch the game's detailed network log on or off (from the game's next start) |
| `folder` | `--allow-little-room` | with `--set`: choose the folder even if the download needs more room than is free |
| `self-install` | `--force` | replace an installed Tavern that is newer than this one, or a file at its place Tavern did not write |
| `self-uninstall` | `--remove-game` | also remove the Tavern folder's own entries (your other files in it stay) and Tavern's settings, state and cache |
| `login` | `--remove-appimage-entry` | stop sending browser logins to a Tavern AppImage ([login.md](login.md)) |

`install`, `verify` and `open` also take testing aids (`--patch-url`,
`--cdn-url`, `--unity-api`, `--only`) that point Tavern at a local server
instead of Blizzard's or Unity's; `tavern help` lists them.

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | done |
| 1 | an error, written to standard error (with `--json` as `{"error": ...}`, plus `"kind"` where the error has one) |
| 130 | `install`, `verify`, `status` or `self-update` stopped by Ctrl+C or SIGTERM |

Some commands say more through their status:

| Command | Status |
| --- | --- |
| `tavern login --status` | 0 a login is saved and can be read for you, 3 none is saved, 4 something is there the game would not read for you |
| `tavern version --check` | 0 this is the newest, 3 a newer one is out (its version and release page are printed), 1 the check failed |
| `tavern self-check` | the same: 0 this is the newest, 3 a newer one is out (its version and release page are printed), 1 the check failed (`"kind"`: `network`, or `usage`) |
| `tavern self-update` | 0 updated, or already the newest; 3 a newer one is out that this Tavern does not put in place itself (a system package: install the new package; a build of the sources: build it), with the release page printed; 1 failed or refused, nothing changed (`"kind"`: `busy`, `network`, `release`, `address`, `too-large`, `no-space`, `checksum`, `not-appimage`, `io`, `install`, `usage`); 130 stopped, nothing changed |
| `tavern selftest` | 0 passed, 1 failed, 2 inconclusive |
| `tavern net-log --on` or `--off` | 0 switched (or already so); 1 when the game has its own `log.config`, which Tavern leaves as it is (`"kind": "foreign"`) |

## Stopping and slow downloads

Ctrl+C (or SIGTERM) stops `install`, `verify` and `status` cleanly: every
download is cancelled, the game folder stays as it was, the command says it
was stopped on request and ends with status 130, and the next run continues
where it stopped. A second Ctrl+C ends it at once, which is just as safe.
`self-update` stops the same way, with the running Tavern as it was and its
partial download deleted; the next run downloads it again from the start.

Downloads never wait without end: a connection that goes silent for 20
seconds, or brings less than about 1 kB/s on average over 30 seconds, is
dropped and tried again on another server, and a download that broke after
its first 64 KiB goes on from the byte it reached instead of starting over.

## Updating Tavern itself

`tavern self-check` asks GitHub whether a newer Tavern is out, as the
window's **Check for Tavern updates** button in Settings, About does, and
keeps the same rules: it asks whether or not the window's daily check is
switched on; a good answer is written where the window keeps its daily
check (`$XDG_STATE_HOME/tavern/release-check.json`), so the window does not
ask again that day; and within a minute of the last check, by hand or
daily, it prints that check's answer without asking again. A failure is
not counted against the daily check. With `--json` it prints the `version`
running, whether a `newer` one is out, the `latest` release and its `page`,
and `asked`: false when the answer is the last check's. `version --check`
asks every time and writes nothing. `--api-url` is a testing aid that
points either at a local server instead of GitHub.

`tavern self-update` does what the window's **Update Tavern** does
([packaging.md](packaging.md#the-appimage) has every step): it asks GitHub
for the newest release, downloads its AppImage and `SHA256SUMS`, checks the
one against the other, and lets the new AppImage install itself over the
installed copy (run from a file that is not installed, it saves the new
file next to it instead). It refuses while the game runs, is installed or
is checked from the Tavern folder. With `--json` it prints `phase` events
(`check`, `download`, `verify`, `install`), `progress` events while it
downloads (`bytes`, `bytesTotal`, `bytesPerSecond`) and a `result` object
last, whose `result` is `updated`, `up-to-date` or `manual`, with the
`version` running, the `latest` release, its `page` and, after an update,
the `program` to start from now on. `--api-url` and `--repository-url` are
testing aids that point it at a local server instead of GitHub.

## After a game

When a game Tavern started ends (`tavern launch`, or Play in the window),
Tavern looks at the game's login log of that run
(`hearthstone/Logs/Hearthstone_*/Login.log` in the Tavern folder) for
whether Battle.net took the saved login, and keeps a copy of the game's
`Player.log` next to its output ([files.md](files.md#the-tavern-folder)).
Only the answer is kept, never a line of the log. With `--json`, `launch`
says it under `"afterGame"`: `"login"` is `logged-in`, `refused`,
`no-login` (no saved login was there), `no-network` (Battle.net was never
reached) or `unknown`, `"loginRefused"` whether the login saved now is the
refused one, and `"playerLogCopy"` the copy.

`tavern status --json` says the same without a game: `"loginRefused"` is
true while the saved login is the one Battle.net refused when the game
last started, and `"lastGameLogin"` gives that game's `"result"` (`refused`
or `logged-in`), when (`"at"`) and whether the saved login is still the
same file (`"sameLogin"`). A new login, in the window or any other way,
makes it false again without starting the game; a later game that logs in
does too. Tavern never removes or changes the saved login for it.

`tavern net-log` says whether the game writes its detailed network log
(`"state"`: `on`, `off`, or `foreign` when the game has a `log.config`
Tavern did not write), with the file's place (`"file"`) and the folder of
the logs Tavern keeps (`"logs"`). `--on` writes the game's `log.config`
with one section, `[GameNetLogger]` at its most detailed level, which shows
how the game loses and finds its match again; `--off` removes that file,
and only when it is still exactly Tavern's. It never writes the login's
section, which at that level would put fresh login tokens into the game's
logs. The game reads the file when it starts, so a change counts from the
next game.

## Progress

`install` and `verify` print their progress as they go: what is downloaded,
and while files are checked, how many were compared by size and time and how
many bytes were read to compare them with Blizzard's checksums (with
`--json`, `progress` events of phase `fetch`, `check` or `hash`). The window
shows the same in its progress card.
