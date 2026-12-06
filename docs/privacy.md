<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Privacy and security

For anyone who wants to know exactly what Tavern contacts on the internet
and what it stores on their computer.

## What Tavern contacts

- **Blizzard's version service** (`https://<region>.version.battle.net`),
  over HTTPS, to learn which build is current, and **Blizzard's download
  servers** (CDN) for the game's files. The files come over plain HTTP, as
  Blizzard serves them; each is checked before it is used against
  Blizzard's checksums, which follow from what the version service sent
  over HTTPS.
- **Unity's release API** (`https://services.api.unity.com`) and the
  download address it names (`download.unity3d.com`), for the Linux player,
  only when the game needs a Unity version Tavern has not installed yet.
- **Battle.net's login page** and the sign-in providers it offers (Google,
  Apple and others), only while you log in.
- **GitHub's API** (`https://api.github.com`), from an AppImage and from a
  system package: at most once a day, never in its first seconds and never
  while it downloads or checks the game, to ask whether a newer Tavern is
  out. The request carries no cookie and no login, and names neither you
  nor your install, only Tavern's version. Settings, About, "Tell me when a
  new version of Tavern is out" turns it off. Settings, About, **Check for
  Tavern updates** asks the same right away when you press it, also while
  that switch is off; pressed again within a minute it shows the last
  answer and asks nothing. `tavern self-check` does the same in a
  terminal. A Tavern built from the sources never asks on its own;
  `tavern version --check` and `tavern self-check` ask once, for any
  install.
- **Tavern's own GitHub release**, only when you press **Update Tavern**
  (or run `tavern self-update`): the API answer above, then the release's
  `SHA256SUMS` and `Tavern-<version>-x86_64.AppImage` from
  `https://github.com/VkareGit/tavern/releases/download/v<version>/`,
  which GitHub sends on to its file storage
  (`https://release-assets.githubusercontent.com`, measured on 2026-12-01).
  Tavern follows only HTTPS addresses on `github.com`, `api.github.com`
  and hosts below `githubusercontent.com`, and refuses a file the release
  names anywhere else. The requests carry no cookie and no login, only
  Tavern's version as the User-Agent. A system package and a build of the
  sources download nothing: the button opens the release page.

### What the update's checksum does and does not prove

The downloaded AppImage is checked against the line for its exact name in
the release's `SHA256SUMS` before it is made runnable or started. A file
that does not match, is cut short, or is not an AppImage is deleted, and the
running Tavern stays as it was. The checksum comes from the same release
as the file: it proves the file is the one the release holds, undamaged and
not swapped on the way or in GitHub's storage. It does not prove who
published the release: someone who controls Tavern's GitHub repository
could publish a different file with a matching checksum. The update then
hands over to the new file, which installs itself (`tavern self-install`),
so a later version brings its own rules for where it goes.

Nothing else is sent. Addresses such as the Battle.net shop or a release
page open in your browser only when you press their button. The game
itself, once started, talks to Blizzard as it does on any other system;
the stand-in libraries answer its questions as the macOS ones would (for
example free disk space and memory, which the game reports to Blizzard).

## What Tavern stores

- **The saved login**, in `.hearthstone.tavern-token` in the Tavern folder,
  readable only by you (mode 0600). It is encrypted the way the game expects
  to read it, with a key made from your user name and a constant in the
  game: that keeps it from being read at a glance, not from anyone who can
  read your files. Treat it like a password. **Log out** (or `tavern
  logout`) deletes it. [login.md](login.md) has the rest of the login.
- **The login page** runs in a private session that keeps nothing on disk,
  and Tavern's code sees only the addresses the page goes to and what the
  page asks for (a new window, a download, a permission, each turned down),
  never what you type.
- **The login's field names**, written once after the first login in the
  window, never the token, in `$XDG_STATE_HOME/tavern`.
- **Whether Battle.net took the saved login.** After each game Tavern looks
  through the game's own login log of that run only for a few fixed lines
  the game writes (whether it handed a login over, was refused or logged
  in) and keeps the answer, its time and the saved login file's time and
  size in `$XDG_STATE_HOME/tavern/game-login.json`. No line of that log,
  and nothing of the login, is copied, shown, logged or stored.
- **The game's logs.** After each game Tavern keeps a copy of the game's
  own log (Unity's `Player.log`, which the game writes anyway) beside what
  the game printed, in `game-home/.local/state/tavern` in the Tavern folder,
  readable only by you; only the last five stay. They stay on your
  computer: Tavern sends them nowhere. The detailed network log (off by
  default) makes the game write more about its connection to its own log
  files; it never turns on the game's login logger, which at that level
  writes login tokens in plain text. If you write your own `log.config`
  with a `[Login]` section, the game may write tokens into its logs, and
  Tavern's copies of them too: treat those files like the saved login.
- **Settings**, and when Tavern last looked for a newer version.
  While an update downloads, the new AppImage is kept in
  `$XDG_CACHE_HOME/tavern/self-update` and removed when the update ends,
  whether it worked or not. [files.md](files.md) lists every file and
  where it is.
