<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Logging in

For anyone who wants to know how Tavern logs in to Battle.net, what it
keeps afterwards, and how a login finished in the browser comes back.

## In the window

The window's **Log in** button shows Blizzard's own login page inside
Tavern. The page runs in a private session that keeps nothing on disk, and
Tavern's code sees only the addresses the page goes to and what the page
asks for (a new window, a download, a permission, each turned down), never
what you type. You can log in while the game downloads.

**Logging in with Google or Apple?** explains the one case that cannot
finish inside the window: the buttons for Google, Apple and other services
work there, but if Battle.net then asks you to link that sign-in to a
Battle.net account, it sends that step to its account site. Link it once at
account.battle.net in your browser, then log in in the window with your
Battle.net e-mail and password, or log in with the system browser, where the
whole flow works.

## In the system browser

**Log in with the system browser** opens the same page in your browser
instead. When you finish there, the browser hands the address it comes back
with to Tavern's login entry, `local.tavern.Login.desktop`, which passes it
to the waiting window:

- A launcher that supports D-Bus activation (GIO, which GTK programs use,
  does) sends the address inside a D-Bus message to `tavern login
  --dbus-activated`, started by the session bus from
  `local.tavern.Login.service`, so it never appears in Tavern's command
  line.
- Any other launcher runs `tavern login --callback ADDRESS`, which clears
  the address from its command line as the first thing it does. A browser
  that hands the address to `xdg-open` instead of opening it through GIO
  itself still shows it in `xdg-open`'s own command line for a moment;
  Tavern cannot change that.

Either way, an address is taken only while a window waits for one, only
from your own user, and only in the form a Battle.net login comes back in.

The Arch package and an installed AppImage put the login's entry in place
themselves. An AppImage run as a file has none: the login view's **Send
browser logins to Tavern** button writes the entry and D-Bus service file
with the image's path into your data folder, and offers to again when the
image has moved; `tavern login --remove-appimage-entry` removes them.
Logging in inside the window needs none of it.

If another program also handles `blizzard-hearthstone://` addresses, or a
copy of an earlier entry (`tavern-login.desktop`) is left in
`~/.local/share/applications`, the login view says so while it waits for
the browser; **Send browser logins to Tavern** fixes it, as does

```sh
xdg-mime default local.tavern.Login.desktop x-scheme-handler/blizzard-hearthstone x-scheme-handler/wtcg
```

## The saved login

After you log in, Tavern keeps only the login token Battle.net hands back,
in `.hearthstone.tavern-token` in the Tavern folder, a file only your user
can read (mode 0600). It is encrypted the way the game expects to read it,
with a key made from your user name and a constant in the game: that keeps
it from being read at a glance, not from anyone who can read your files.
Treat it like a password. **Log out** (or `tavern logout`) deletes it.

`tavern login --status` says whether a login is saved for the Tavern folder
in use and whether it can be read for you, without showing any of it: exit
status 0 when it is, 3 when no login is saved, and 4 when something is
there that the game would not read for you (saved under another user name,
cut short, not Tavern's, or a link in the game folder that leads
elsewhere). `--json` gives `{"state": "saved" | "none" | "damaged",
"reason": ..., "path": ...}`. The window's "Logged in" uses the same check.
