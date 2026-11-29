# Tavern

A launcher that installs, updates and starts Hearthstone on Linux without
Battle.net and without Wine. Unofficial, not affiliated with Blizzard, local
use only.

Status: the command-line program does the whole job. `tavern install`
downloads the game from Blizzard's servers into an empty directory (13 GB,
checked file by file against Blizzard's manifest), `tavern verify` checks and
repairs it, `tavern launch` starts it and `tavern selftest` proves a healthy
start without a window. The window exists but still runs on a scripted
backend; logging in from Tavern is not there yet. See the board
(`backlog board`) for where the project stands.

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
