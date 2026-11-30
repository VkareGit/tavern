<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Launcher measurements

Build once with `bin/build --dir "$PWD/build/measure"`. Run each command from the Tavern repository. The comparisons are with an earlier launcher this one was measured against; set `EARLIER_NAME` to the name of its executable under `dist/bin` (it also names its XDG data and cache directories). The commands `verify`, `repair`, `start`, `startup` and `traffic` need it; there is no default. Each successful command writes one JSON object on stdout. Timings use milliseconds unless the field name says otherwise. The recorded outputs are in `results-2026-11-29.jsonl`. The inputs prepared for the report are in the ignored `build/measure-inputs/` directory.

| Command | Measurement |
| --- | --- |
| `tools/measure/run history` | Parse the two historical installs and repeat installs, read archived Unity response headers, and count allocated cache blocks. |
| `tools/measure/run partial` | Install the Managed and Strings prefixes from Blizzard into an empty tree and sample staging and store sizes. |
| `tools/measure/run verify` | Time Tavern fast and deep verification, then the earlier launcher's headless install on its own intact copy. |
| `tools/measure/run offline` | Recheck Tavern fast and deep with the input mounted read-only and no external network. |
| `tools/measure/run repair` | Remove the same three DLLs from each copy, time repair, and validate every restored file against its original MD5. |
| `tools/measure/run traffic` | Trace HTTP request lines and response headers in a separate verification and repair trial. |
| `tools/measure/run start` | Adopt a copy in enUS, then alternate five headless starts per install. Report both startup markers, missing markers and the median and range. |
| `tools/measure/run startup` | Time 15 invocations after one warm-up per command, measure child peak RSS, and inspect ELF dependencies. |
| `tools/measure/run evidence` | Summarize existing fuzz, interruption and referee logs without executing their test suites. |

## Inputs and isolation

Use Python 3, bash, GNU coreutils, binutils, glibc's `ldd`, Bubblewrap with unprivileged namespaces, and a filesystem that supports reflink copies. The traffic command also requires `strace` installed under `/usr/bin` or supplied as `build/measure-inputs/strace`. Network trials need access to the patch service, CDN or Battle.net. Live trials follow the currently served build. A later build or a changed fixture can change the results.

To reproduce on a different checkout, stage the following **detached, token-free fixtures** under `build/measure-inputs/`. Keep original modification times and modes with `cp -a --reflink=always`. Never seed the fixture by copying an entire signed-in profile. The game copies used here contained only the listed roots, and no symbolic links.

| Input | Contents |
| --- | --- |
| `tavern/` | `Bin/`, `BlizzardBrowser/`, `Data/`, `Strings/`, `client.config`, `.tavern/`, `.tavern-stand-ins.json`, `.tavern-unity-player.json` from an intact Tavern build. For a paired comparison, match the region, build and locale of the earlier fixture. |
| `earlier/` | The same four game directories and `client.config`, plus the earlier launcher's `.unity` and `.ngdp-installed.json`. |
| `store/`, `cache/` | Detached Tavern store and earlier launcher's cache for those builds, including its cached Unity player. |
| `dist/` | Earlier launcher's built `bin/` and `share/` distribution. |
| `logs/tavern.log` | First install's text output, including the plan, download summary, Unity package size and elapsed time. |
| `logs/earlier.log` | Timestamped install events from the earlier launcher. Retain lines containing `starting command-line install`, `NGDP install finished`, `downloading Unity archive`, `copying Unity player files` or `install/update completed`. Omit account and login events. |
| `logs/unity-head.txt` | HTTP response headers from a HEAD request to the exact Unity editor archive URL in the earlier install log. |
| `logs/{fuzz,unityfuzz,referee,killtest}.log` | Completed logs from the same prior Tavern check, copied from its `logs/` directory. |

The runner only mounts the fixtures, the measurement build, system runtime files and the measurement scripts read-only. It binds one newly created directory below `build/` for writable trial data. The host home, display sockets and session environment are outside the sandbox. The earlier install command receives separate XDG roots and must report the expected private game directory. No profile, game log or token is needed as input. On exit the runner removes its temporary directory.

Disk samples sum allocated regular-file blocks (`st_blocks * 512`). The side directory contains the future game until the final rename. Sequential scans approximately every 50 ms can miss a transient or count a moving object in two successive components. File extents shared by Btrfs and filesystem metadata are not separately attributed. The partial trial omits the Unity package. Historical wire totals, whole-install disk peaks and the time to an authenticated menu require evidence beyond these samples.

The traffic command counts visible HTTP/1 request lines on TCP sockets. A CDN data path can carry a manifest or encoding table as well as game content. Declared response lengths are summed only when every observed success header supplies a length. TLS may conceal requests, so the result separately reports connection attempts to port 443. Tracing runs separately from timing. The headless stages measure game-process startup at approximately 100 ms resolution. Tavern includes its verdict and number of attempts for each run. The earlier game has a 60 s deadline and stops after the login challenge.
