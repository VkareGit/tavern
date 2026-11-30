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
- **GitHub's API**, only from an AppImage: at most once a day, never in its
  first seconds and never while it downloads or checks the game, to ask
  whether a newer Tavern is out. The request carries no cookie and no
  login, and names neither you nor your install, only Tavern's version.
  Settings, About, "Tell me when a new version of Tavern is out" turns it
  off. A Tavern that is not started from an AppImage never asks;
  `tavern version --check` asks once, for any install.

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
- **Settings**, and for an AppImage when it last looked for a newer
  Tavern. [files.md](files.md) lists every file and where it is.
