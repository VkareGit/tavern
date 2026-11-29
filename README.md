# Tavern

A launcher that installs, updates and starts Hearthstone on Linux without
Battle.net and without Wine. Unofficial, not affiliated with Blizzard, local
use only.

Status: Tavern installs, checks, updates and starts the game, from the
command line and from its window. `tavern` (or `tavern open`) opens the
window; every other command works without a display. Logging in from Tavern is
still being built: until then the game uses a login token already present in
the game folder. See the board (`backlog board`) for where the project stands.

## Commands

```sh
tavern                      # open the window
tavern status               # what is installed, the newest version, login and game state
tavern install --game-dir DIR
tavern verify  --game-dir DIR [--deep]
tavern launch  --game-dir DIR
tavern selftest --game-dir DIR   # start the game headless and check a healthy start
tavern help                 # every command with its options; --json works for all
```

## Where Tavern keeps things

| What | Default | Option of `tavern open` |
| --- | --- | --- |
| Settings | `$XDG_CONFIG_HOME/tavern/settings.json` | `--settings` |
| Game | `$XDG_DATA_HOME/tavern/hearthstone` | `--game-dir` |
| The game's own home | `$XDG_DATA_HOME/tavern/game-home` | `--home` |
| Download store | `$XDG_CACHE_HOME/tavern/store` | `--store` |
| Stand-in libraries | `stubs/` next to `tavern` | `--stand-ins` |

## How it will work

Blizzard does not ship Hearthstone for Linux. Tavern downloads the macOS game
files from Blizzard's servers, pairs them with the Linux Unity player of the
same version, supplies stand-ins for the macOS system libraries the game
calls, handles the Battle.net login and starts the game.

## Layout

| Path | Contents |
| --- | --- |
| `backlog/` | tasks, decisions and documents (Backlog.md) |
| `bin/` | scripts: `build`, `test`, `check`, `reference-manifest`, `record-fixtures` |
| `tavern.pro` | top-level qmake project: the engine, the command line, the tests |
| `common.pri`, `.qmake.conf` | settings every project shares: C++20, warnings as errors, sanitizer switch |
| `mkspecs/features/` | qmake feature that passes Qt's headers as system headers |
| `src/engine/` | the headless engine, a static library: byte reader, command line |
| `src/cli/` | `main.cpp` of the `tavern` command, which only calls the engine |
| `tests/<area>/` | Qt Test binaries, `tst_<area>`, linked against the engine |
| `tests/fuzz/` | libFuzzer harnesses, built with clang by `bin/check` |
| `fixtures/ngdp/` | recorded server responses, one directory per game build |
| `fixtures/reference-manifest.tsv` | every file of the reference install: MD5, size, path |
| `reference/` | copy of a working install and the Unity player (not in git) |
| `build/` | everything the build writes (not in git) |

The code departs from the flat `src/` of the Omarchy app layout in one way:
the engine is a static library in `src/engine/` that the `tavern` command,
the tests and, later, the window all link. Everything Tavern does is an
engine command, so the window stays a thin client and the tests exercise
exactly the code the command line runs, without compiling the sources a
second time.

## Building and checking

Needs `qmake6` (Qt 6), `make` and `g++`; `clang++` with libFuzzer for the
fuzz stage of the gate.

```sh
bin/build                  # build into build/; the program is build/tavern
bin/test                   # build, run every Qt Test binary offscreen, smoke-run tavern without a display
bin/check                  # the gate: clean -Werror build, tests, tests under ASan+UBSan, 20 s of fuzzing
FUZZ_SECONDS=300 bin/check # the same with a longer fuzz run
build/tavern --help        # the commands; each one takes --json
```

`bin/check` prints one line per stage and exits 0 only if every stage that
ran passed; a stage it cannot run (no libFuzzer) is shown as `SKIP` with the
reason. Full logs are in `build/check/logs/`, the fuzz corpus grows in
`build/fuzz-corpus/`, and inputs that crashed the fuzzer land in
`build/fuzz-crashes/`.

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
