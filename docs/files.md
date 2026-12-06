<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Where Tavern keeps things

For anyone who wants to know what Tavern writes where on their computer,
how the Tavern folder is chosen and moved, and how to remove everything.

## The Tavern folder

Everything Tavern downloads or writes for the game lives in one folder, the
Tavern folder. The window asks for it the first time Tavern opens and
proposes `~/Games/Tavern` (or `~/Games/Tavern-2` and so on when that name
already holds something else); `tavern folder --set DIR` chooses it
without the window, and `tavern folder` prints it.

| In the Tavern folder | What |
| --- | --- |
| `hearthstone/` | the game |
| `.hearthstone.tavern-token` | the saved login, readable only by you; `hearthstone/token` is a link to it, so an update can neither bring back an old login nor lose a new one |
| `.hearthstone.tavern/` | only while an install runs: the next version being put together, and the lock that keeps two Tavern windows (or the game and an update) apart |
| `game-home/` | the game's own home: its settings, caches and logs |
| `game-home/.local/state/tavern/` | what the game printed in each run (`game-<time>.log`), and a copy of the game's own log (`player-<time>.log`, Unity's `Player.log`) of each of the last five games; older copies are removed, and each copy holds at most the last 16 MiB of its log. Settings, Game logs shows this folder and opens it |
| `game-home/Library/Preferences/Blizzard/Hearthstone/log.config` | only while the detailed network log is on (Settings, Game logs, or `tavern net-log --on`): the game's logger settings, Tavern's one `[GameNetLogger]` section. A `log.config` you wrote yourself is never changed or removed |
| `store/` | the download store: between installs only the build's metadata |
| `.tavern-folder` | marks the folder as Tavern's |

The game takes about 13.2 GB once installed, and the first install needs
about 0.8 GB more while it downloads (the files in flight and Unity's 81 MB
player package), so about 14 GB free on that disk.

## Choosing a folder

The folder you choose is always the one that holds the game folder, never
the game folder itself, so nothing Tavern makes lands beside your choice.
Tavern checks the folder before it creates anything there and says plainly
when it cannot use it:

- too little room for the game (about 14 GB, the game plus the download
  while it runs; it warns when only the download's share is missing and
  lets you go on);
- no permission to write;
- your home folder itself or `/`, or a folder that holds your home;
- a folder inside the game or the store;
- a folder with other files in it (a folder is taken as an earlier Tavern
  folder only on Tavern's own marks: its marker, an install's state, the
  store's marker or the saved login, not because it has a folder named
  `hearthstone`, `game-home` or `store`);
- a path that leads through a link to somewhere else (it shows the real
  place);
- a disk that cannot hold hard links or symbolic links (FAT and exFAT
  sticks), which updates and the login need.

For a folder with other files in it, your home folder itself, or a disk's
own top folder, Tavern offers a new folder inside it instead (`Tavern`, or
`Tavern-2` and so on when that name is taken), once that folder has passed
the same checks: the window as a button, the command line at the end of its
refusal with the exact command to run (`"suggestion"` in `--json`).

## Moving the folder

Settings, Game folder, **Move…** moves the folder later (`tavern folder
--move DIR` does the same), and the game is never downloaded again for it.

- On the same disk it is one rename.
- To another disk Tavern copies everything into a private folder of its own
  beside the new place, with each file's permissions, access lists and
  times, reads the copy back and compares it, puts it under the new name,
  and only then switches over and removes from the old folder exactly what
  was copied, and only while it is unchanged: a file that changed or
  appeared after the check stays there and is named.
- The old folder stays complete until the copy is in use, and a Tavern
  stopped at any moment finishes or undoes the move the next time it
  starts. Each rename is flushed to the disk before the settings name the
  new place.
- When one side of a stopped move cannot be reached (a disk that is not
  connected, an empty mount point in its place), Tavern changes nothing
  there and keeps the record of the move: every start says what waits and
  where (`tavern folder`, a note on every command, a notice in the window),
  the folder in use keeps working, and no other move starts. Once the disk
  is back, the next start finishes the job by itself; `tavern folder
  --forget-move` (or **Stop waiting** in the window) drops the record
  instead and says what stays where, which may include a copy of the saved
  login. Leaving an empty folder that was there before, an undone move puts
  back that very folder.

The logs Tavern keeps and its `log.config` are inside `game-home/`, so a
move takes them along, removing the game's entries removes them, and
**Check files** never looks at them (it checks only the game's own files).

Your own files and folders in the Tavern folder stay where they are: Tavern
moves only its own entries (the game, the installer's side folder, the
saved login, the game's home, the store and its marker), says in one
sentence what stays before the move and again after it (`"kept"` in
`--json`), and never opens, follows or changes anything else there. On the
same disk each of its entries is renamed into a hidden folder beside the
new place, which then takes the new name; to another disk only its entries
are copied, checked and removed. The old folder then stays with your
entries in it, and is no longer a Tavern folder. A stopped move of this
kind is put right by the next start like any other.

A move refuses a link or a mounted disk inside Tavern's own entries, and a
settings file kept inside the folder. The game cannot run during a move. A
window started with `--folder DIR` shows that folder for the one run and
does not move it.

## When the folder is missing

When the folder the settings name is not there, or another folder has taken
its place (a disk mounted under another name, a folder moved by hand),
Tavern says so and installs nothing into the empty place. `tavern folder
--set DIR` (the window's **Find it**) takes the folder back from DIR only
when DIR is the folder Tavern chose (its `.tavern-folder` carries the same
id); `--set DIR --replace` (the window's **Start over**) uses another
folder instead, and a game that is not in it is downloaded again.

## Installs from before the Tavern folder

An install from before the Tavern folder (the game in
`~/.local/share/tavern/hearthstone`, the store in `~/.cache/tavern/store`)
is found on the first run and kept where it is; its store moves into the
folder. A settings file that names separate places keeps working: if they
make up one folder's layout, that folder is taken as the Tavern folder
(other files in it stay where they are and are named, as long as the
folder holds an install, the store or the saved login), otherwise the three
places are used as they are.

## Outside the Tavern folder

| What | Where | Option |
| --- | --- | --- |
| Settings, and which folder is the Tavern folder | `$XDG_CONFIG_HOME/tavern/settings.json` (`~/.config/tavern`) | `--settings` |
| The login's field names, written once after the first login in the window (never the token) | `$XDG_STATE_HOME/tavern/login-callback-shape.json` (`~/.local/state/tavern`) | |
| Whether Battle.net took the saved login when the game last started: the answer, when, and the saved login file's time and size (never the login, never a line of the game's log) | `$XDG_STATE_HOME/tavern/game-login.json` | |
| When Tavern last looked for a newer version (also by hand, with **Check for Tavern updates** or `tavern self-check`), what it found, and the version "Not now" was pressed for | `$XDG_STATE_HOME/tavern/release-check.json` | |
| A newer Tavern while **Update Tavern** downloads and checks it; empty again when the update ends | `$XDG_CACHE_HOME/tavern/self-update` (`~/.cache/tavern`) | |
| A Tavern installed from its AppImage: the copy, and the record of every file it wrote ([packaging.md](packaging.md#the-appimage)) | `~/.local/lib/tavern/Tavern.AppImage`, `$XDG_STATE_HOME/tavern/self-install.json` | |
| Stand-in libraries | `stubs/` next to the program: `build/stubs` in a checkout, `/usr/lib/tavern/stubs` from the Arch package | `--stand-ins` |

Each place in the folder can still be named on its own (`--game-dir`,
`--home`, `--store`, and for `tavern open` too), which tests and test
installs use; `--folder DIR` uses another Tavern folder for one run.

## Removing everything

- **Installed from the AppImage:** Settings, About, **Remove Tavern from
  this computer…** asks whether to keep the game. `tavern self-uninstall`
  removes exactly the files its record lists, and only while each is still
  as written (anything changed by hand stays and is named); with
  `--remove-game` it also removes the Tavern folder's own entries (your
  other files in it stay) and Tavern's settings, state and cache.
- **The Arch package:** `sudo pacman -R tavern` removes only the program's
  files (add `tavern-debug` if `bin/install` put its debug symbols there
  too). It leaves everything that is yours: the Tavern folder
  (the game, its own home, the saved login and the download store), the
  small settings file in `~/.config/tavern`, and, if you logged in through
  the window, the record of the login's field names in
  `~/.local/state/tavern`. Delete the Tavern folder and those two folders by
  hand to remove Tavern completely (the folder holds many gigabytes and the
  login token). An upgrade keeps them too.
