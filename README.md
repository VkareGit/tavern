<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<p align="center">
  <img src="design/icon/tavern-256.png" width="128" height="128" alt="Tavern's icon: a blue-green clay mug with a playing card on its side">
</p>

# Tavern

Tavern lets you play Hearthstone on Linux: one small window that installs
the game, keeps it up to date, logs you in to Battle.net and starts it.

<!-- picture:main -->
![Tavern's main window: "Ready to play" with a yellow Play button, beside a painting of a tavern with a fire and cards on a table](docs/screenshots/main.png)
<!-- end picture:main -->

## What you get

- Hearthstone on Linux without the Battle.net app and without Wine or
  Proton. The game runs on Unity's own Linux player.
- One window for everything: install, update, log in, play.
- Your game where you want it: `~/Games/Tavern` is proposed, and you can
  move it later, to another disk too, without downloading it again.
- The game's own settings before you start: screen, graphics, sound,
  gameplay and language.
- A button that opens Blizzard's Battle.net shop in your browser.
- The game kept up to date: each time you press Play, Tavern looks for a
  new version and installs it first, checking every file against
  Blizzard's own checksums.

## Start playing

You need 64-bit (x86-64) Linux with glibc 2.39 or newer (Debian 13,
Ubuntu 24.04 and anything newer, or a current Fedora or Arch), your own
Battle.net account and about 14 GB of free disk space.

**1. Download Tavern.** From the
[Releases page](https://github.com/VkareGit/tavern/releases), download
`Tavern-<version>-x86_64.AppImage`: one file, nothing to unpack. On Arch
Linux, download the package file `tavern-<version>-1-x86_64.pkg.tar.zst`
instead, install it, start Tavern from your app launcher and go on with
step 3:

```sh
sudo pacman -U tavern-0.1.4-1-x86_64.pkg.tar.zst
```

**2. Run it, and install Tavern.** In your file manager, open the file's
properties, allow it to run as a program (usually under "Permissions") and
double-click it. Or in a terminal:

```sh
cd ~/Downloads
chmod +x Tavern-0.1.4-x86_64.AppImage
./Tavern-0.1.4-x86_64.AppImage
```

Press **Install Tavern on this computer**: Tavern joins your applications
menu, all inside your home folder and without a password, and you can
delete the downloaded file. **Just run it this time** uses the file as it
is.

<!-- picture:step-install-tavern -->
![The first window of a downloaded Tavern: "Welcome to Tavern" and a yellow button, marked, to install Tavern on this computer, above a smaller one to just run it this time](docs/screenshots/step-install-tavern.png)
<!-- end picture:step-install-tavern -->

**3. Choose where the game goes.** Tavern keeps the game and everything it
needs in one folder, with about 14 GB free.

<!-- picture:step-folder -->
![The first-run page asking where Tavern keeps the game, proposing ~/Games/Tavern, with numbered marks on the folder card and the Continue button](docs/screenshots/step-folder.png)

1. The proposed folder, `~/Games/Tavern`, with the room the game needs and the room free there. **Choose another folder** picks a different one, on another disk if you like.
2. **Continue** with this folder. Tavern checks it first and says plainly if it will not do.
<!-- end picture:step-folder -->

**4. Install the game.** Press **Install**. Tavern downloads the game
straight from Blizzard's servers.

<!-- picture:step-installing -->
![The main window while Hearthstone downloads: a progress card at 40 percent with the speed, the files and the time left, and numbered marks on it, on Cancel and on Log in](docs/screenshots/step-installing.png)

1. How far the download is, how fast it goes and about how long is left.
2. **Cancel** stops it. Nothing is lost: the next start goes on where it stopped.
3. **Log in** while you wait.
<!-- end picture:step-installing -->

**5. Log in to Battle.net.** Press **Log in**, and Battle.net's login page
opens inside the window. The login page is Blizzard's own, loaded from
Battle.net; Tavern only shows it. Tavern's code never reads what you type
there: it sees only the addresses the page goes to, and keeps only the
login Battle.net hands back.

<!-- picture:step-login -->
![Tavern's login view with Battle.net's own login page inside the window on the right, and on the left a button to log in with the system browser and a help button about Google and Apple accounts, all numbered](docs/screenshots/step-login.png)

1. Battle.net's own login page, loaded from Battle.net and shown inside Tavern's window.
2. **Log in with the system browser** opens the same page in your browser instead; Tavern moves on by itself when you finish there.
3. Help for Google, Apple and other sign-ins.
<!-- end picture:step-login -->

**6. Press Play.** Tavern checks once more that the game is complete and up
to date, then starts it, and stays out of the way while you play.

<!-- picture:step-playing -->
![The main window while the game runs: "Hearthstone is running", the status chips and a Stop button](docs/screenshots/step-playing.png)
<!-- end picture:step-playing -->

## A tour of the window

<!-- picture:main-tour -->
![The main window with numbered marks on Play, the two status chips, Check files, Log out, Shop, Settings and the help button](docs/screenshots/main-tour.png)

1. **Play** starts Hearthstone. When something is missing or out of date, the same button says **Install**, **Update** or **Log in** instead.
2. The status chips: whether the game is installed and up to date, and whether you are logged in.
3. **Check files** looks for damaged or missing game files and downloads them again from Blizzard.
4. **Log out** deletes the saved Battle.net login from this computer.
5. **Shop** opens Blizzard's own Battle.net shop in your browser.
6. **Settings** holds the region, the game's language, its display, graphics and sound, the Tavern folder, and more.
7. **?** lists the keyboard shortcuts: everything in the window works from the keyboard too.
<!-- end picture:main-tour -->

<!-- picture:settings-game -->
![The top of the Settings page with numbered marks on the region, the game language, the update switch and the shop button](docs/screenshots/settings-game.png)

1. **Region**: the Battle.net region your account plays in.
2. **Game language**: the language of the cards and menus.
3. **Update before playing**: look for a new version each time you press Play.
4. **Open the Battle.net shop** in your browser; the shop inside the game is closed.
<!-- end picture:settings-game -->

Further down Settings: the game's display, graphics, sound and gameplay
options, and a command to start the game through (for example `gamescope`).

<!-- picture:settings-folder -->
![The Game folder section of Settings with numbered marks on the Tavern folder and the Move button](docs/screenshots/settings-folder.png)

1. The Tavern folder: the game, its own settings, your saved login and the download store, together.
2. **Move…** puts it somewhere else, on the same disk or another one, without downloading the game again.
<!-- end picture:settings-folder -->

<!-- picture:settings-this-tavern -->
![The About section of Settings with numbered marks on the switch that looks for a newer Tavern, the button that looks right away and the button that removes Tavern from this computer](docs/screenshots/settings-this-tavern.png)

1. **Tell me when a new version of Tavern is out**: once a day, the AppImage asks GitHub whether there is one.
2. **Check for Tavern updates** asks right away, also with the switch off, and says in one sentence whether a new version is out.
3. **Remove Tavern from this computer…** asks whether to keep the game, then removes exactly what the install wrote.
<!-- end picture:settings-this-tavern -->

## Good to know

- Tavern is unofficial: not affiliated with or endorsed by Blizzard
  Entertainment. Hearthstone and Battle.net are trademarks of Blizzard
  Entertainment, Inc.
- You need your own Battle.net account; Tavern does not get around a login
  or a purchase. It ships no game files: your computer downloads the game
  from Blizzard's servers.
- The shop inside the game is closed, also for gold: it needs a library
  Blizzard makes only for macOS. The **Shop** button opens Blizzard's own
  shop in your browser, and what you buy there, on a phone or on Windows
  shows up in the game.
- Tested on Arch Linux, Debian 13, Ubuntu 24.04, Ubuntu 26.04 and
  Fedora 45.
- Tavern talks to Blizzard's servers for the game and the login (and to
  Google or Apple if you sign in with them), to Unity's servers for the
  game's Linux player, and once a day to GitHub to see whether a newer
  Tavern is out (also when you press **Check for Tavern updates**, and,
  when you press **Update Tavern**, to download it).
  Nothing else is sent; see [docs/privacy.md](docs/privacy.md).

## Questions

**Can I get banned for using Tavern?** Nobody can promise either way.
Blizzard has not authorised Tavern, and using a third-party launcher is at
your own risk under Blizzard's terms of use. Tavern leaves every file that
comes from Blizzard exactly as Blizzard publishes it (**Check files** shows
it against Blizzard's checksums), adds Unity's Linux player and small
stand-ins for macOS-only libraries, writes the game's own settings files,
and does not read or change the game's memory
([how it works](docs/how-it-works.md)).

**Where is my game?** In the Tavern folder you chose on the first run,
`~/Games/Tavern` unless you picked another. Settings shows it, and
`tavern folder` prints it.

**How do I update?** The game updates when you press Play. For Tavern
itself, a line at the foot of the window tells you when a new version is
out: press **Update Tavern**. Tavern downloads the new version from its
GitHub release, checks it against the release's checksums, installs it
and restarts in it; your game, login and settings stay as they are. The
same in a terminal: `tavern self-update`. Run from a downloaded file you
did not install, the new file is saved next to the old one and opens from
there. To look right away, press **Check for Tavern updates** in
Settings, About (in a terminal, `tavern self-check`): it says whether a
new version is out, also when the daily check is off, and a new one shows
with its **Update Tavern** button. On Arch, the window says when a new
package is out, and its button opens the release page: install it with
`sudo pacman -U`, as in step 1. Tavern 0.1.2 and older cannot update
themselves yet: download the new AppImage and run it once, and it offers
to update the installed Tavern.

**How do I remove it?** Settings, About, **Remove Tavern from this
computer…** asks whether to keep the game. On Arch, `sudo pacman -R tavern`
removes the program and keeps your game; [docs/files.md](docs/files.md)
lists what else to delete.

**Does it work on my distribution?** Probably, if it is 64-bit with glibc
2.39 or newer (`ldd --version` prints it). It is tested on Arch Linux,
Debian 13, Ubuntu 24.04, Ubuntu 26.04 and Fedora 45. If something does not
work on yours, please
[open an issue](https://github.com/VkareGit/tavern/issues).

**Why is the shop closed?** The game's shop calls Blizzard's commerce
library, which exists only for macOS. Buy in the Battle.net shop instead.

**The game says it cannot log me in.** When Battle.net does not accept
the saved login, Tavern says so after the game closes and offers **Log in
again**; **Play anyway** next to it tries the saved login once more. Tavern
never deletes your login for this.

**A match did not resume after my connection dropped. How do I find out
why?** Turn on Settings, Game logs, **Detailed network log** before the
next game: the game then writes how it loses and finds its match again.
**Open folder** in the same place shows the logs Tavern keeps of your last
five games ([docs/files.md](docs/files.md)).

**Where is my login stored?** In `.hearthstone.tavern-token` in the Tavern
folder, readable only by you. It is encrypted the way the game reads it,
which keeps it from a glance, not from someone who can read your files:
treat it like a password. **Log out** deletes it ([docs/login.md](docs/login.md)).

## For the curious

Blizzard publishes Hearthstone for macOS as a Unity game. Tavern installs
that build's data, adds Unity's Linux player of exactly the version the
game was built with, and puts small generated libraries where the game
expects macOS ones. Read more in [how it works](docs/how-it-works.md),
[commands](docs/commands.md) (everything the window does also works from a
terminal), [where Tavern keeps things](docs/files.md),
[logging in](docs/login.md), [privacy](docs/privacy.md),
[building and checking](docs/building.md),
[packages and releases](docs/packaging.md) and the
[changelog](CHANGELOG.md).

## Licence

Tavern is free software under the GNU General Public License, version 3 or
later ([LICENSE](LICENSE)); [docs/building.md](docs/building.md#licences)
lists what it is built on.
