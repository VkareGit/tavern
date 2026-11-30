<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Daily check for a new game version

`tavern-watch-game-version.service` runs `bin/watch-game-version` once; the
timer runs it once a day (a missed day runs at the next start of the user
session). When the patch service serves a build that is not among the
recordings (`$TAVERN_RECORDINGS`, `build/recordings` by default), the command records it into its own directory, writes the
numbers the parser tests are held to (`expected.json`, by
`tools/verify_fixture_formats.py`), and runs the format checker and every
parser on every recorded build. The verdict is written to
`$XDG_STATE_HOME/tavern/game-version-watch.json` (`~/.local/state/tavern/` by
default); a failed check also leaves the unit failed.

Nothing here is installed by the build or the package. To use it, from the
checkout:

```sh
mkdir -p ~/.config/systemd/user && for unit in service timer; do sed "s|@TAVERN_ROOT@|$PWD|g" tools/systemd/tavern-watch-game-version.$unit > ~/.config/systemd/user/tavern-watch-game-version.$unit; done
systemctl --user daemon-reload && systemctl --user enable --now tavern-watch-game-version.timer
```

`systemctl --user list-timers` shows when it runs next;
`systemctl --user start tavern-watch-game-version.service` runs it now;
`journalctl --user -u tavern-watch-game-version` shows its output;
`systemctl --user disable --now tavern-watch-game-version.timer` stops it.

A recorded build is a new directory in the working tree: review its
`expected.json` and commit it.
