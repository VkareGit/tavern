// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The state of an install: which build is in a game directory and every
// file Tavern put there, in one small file, <game>/.tavern/install.json
// It is written atomically (a new file renamed over the old
// one) and only ever as part of the tree it describes: the installer writes
// it into the staged tree before the tree is switched in, so the state and
// the files always belong to the same transaction.
//
// Per file it records what `tavern verify` needs for its fast path:
// the size and modification time it had when Tavern placed it, and the MD5
// of its bytes (for a Blizzard file, its content key from the install
// manifest). A file whose size and time are unchanged is taken as intact;
// any other is hashed again; `--deep` hashes all of them.
//
// Written from no outside source: the format is the project's own,
// JSON as RFC 8259 defines it (https://www.rfc-editor.org/rfc/rfc8259); a
// Blizzard file's MD5 is its content key from the install manifest
// (installmanifest.h), and the measured 0.8 MB is the state of the recorded build.
//
// What is not in it: client.config (the user may add lines to it,
// src/game/clientconfig.h), the login token, the Unity player's
// own marker (ensurePlayer checks the player against it), and every file
// the game or the user created. Those are
// carried from one version of the tree to the next unchanged.
//
// Format (compact JSON, about 140 bytes per file, 0.8 MB for the game):
//
//   {"format": 1, "generation": 3, "transaction": "<hex>",
//    "installId": "<hex>",             // the same for every transaction of
//                                      // one game directory
//    "product": "hsb", "region": "eu", "locale": "enUS",
//    "version": "37.0.2.256589.255790", "buildId": 256589,
//    "buildConfig": "<hex>", "cdnConfig": "<hex>",
//    "only": [],                       // the --only prefixes (testing aid)
//    "selectedFiles": 5389,            // Blizzard files the plan selected
//    "unityVersion": "6000.3.11f1",    // empty when no player was installed
//    "files": [[path, size, md5, mtimeNs (decimal text), mode, origin], ...]}
//
// The modification time is text because nanoseconds since 1970 do not fit
// a JSON number's 53 bits.
//
// Parsing is strict, so a damaged state is never taken for an install with
// less to check: every field must be there
// with its type, "files" too, no path may appear twice, and a state that
// names a Unity version must list the player's six files and the stand-in
// record. A state that breaks a rule is damage the caller reports, never an
// install with nothing to check. "selectedFiles", written since the second
// review, is the number of the game's files the plan selected when the
// install was made; the rows of origin "blizzard" must be exactly that many.
// So a selection that matched nothing (0, a genuine empty install) differs
// from a list that lost its rows. A state without the field (written
// before) must list at least one of the game's files; one that lists none
// is read again without the row rules (readInstallState, checkRows) and
// is sound when the recorded build's plan selects nothing for its "only".

#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <optional>

#include "md5.h"
#include "result.h"

namespace tavern::install {

inline constexpr char stateDirectoryName[] = ".tavern";
inline constexpr char stateFileName[] = "install.json";
inline constexpr int stateFormat = 1;

enum class FileOrigin : quint8 {
    // A file of Blizzard's install manifest; md5 is its content key.
    Blizzard,
    // One of the Linux Unity player's files (src/unity/playerfiles.h).
    UnityPlayer,
    // Mono's config from the Unity package with Tavern's dllmap block:
    // the one file of the player Tavern changes; no Blizzard file is changed.
    MonoConfig,
    // A built stand-in library in Plugins/ (stubs/).
    StandIn,
    // Bin/Hearthstone_Data/Resources/UnityPlayer.png, cut out of
    // Blizzard's PlayerIcon.icns (playericon.h).
    PlayerIcon,
    // <game>/.tavern-stand-ins.json, the stand-in installer's record that
    // the launch check reads (src/launch/standins.h).
    StandInRecord,
};

QString nameOf(FileOrigin origin);
std::optional<FileOrigin> originFromName(QStringView name);

struct StateFile {
    QString path;
    quint64 size = 0;
    Md5 md5{};
    qint64 mtimeNs = 0;
    quint32 mode = 0644;
    FileOrigin origin = FileOrigin::Blizzard;
};

struct InstallState {
    int generation = 0;
    QString transaction;
    // Empty in states written before install ids existed.
    QString installId;
    QString product;
    QString region;
    QString locale;
    QString version;
    quint32 buildId = 0;
    Md5 buildConfig{};
    Md5 cdnConfig{};
    QStringList only;
    // The Blizzard files the plan selected; -1 in states written before
    // the field (not written then).
    qint64 selectedFiles = -1;
    QString unityVersion;
    QList<StateFile> files;
};

QString stateDirectory(const QString &gameDir);
QString statePath(const QString &gameDir);

// The state of `gameDir`; nullopt when it has none (a first install, or a
// directory Tavern did not make). A file that is there but does not parse is
// an error: the caller decides whether to treat the directory as unknown.
//
// `checkRows` false skips the rules on the number and kind of the rows (the
// count of "selectedFiles", at least one game file in a state without it,
// the player's files of a state that names Unity) and keeps every other
// rule: the recorded selection, build and region of a state whose rows were
// lost are known apart from them. tavern verify reads a
// state that fails those rules this way, and decides against the recorded
// build's plan whether rows were lost or the selection is genuinely empty.
Result<std::optional<InstallState>> readInstallState(const QString &gameDir, bool checkRows = true);
Status writeInstallState(const QString &gameDir, const InstallState &state);
// The same into the tree open at `tree` (src/engine/dirhandle.h: its
// .tavern directory is reached and made beneath the handle, the file
// written through it); `where` names the tree in messages.
Status writeInstallStateAt(int tree, const QString &where, const InstallState &state);

QByteArray serializeState(const InstallState &state);
Result<InstallState> parseState(QByteArrayView bytes, bool checkRows = true);

// The largest state file read; the recorded build needs 0.8 MB.
inline constexpr qint64 maxStateBytes = qint64(32) << 20;

} // namespace tavern::install
