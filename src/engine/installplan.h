// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The install plan: for one region and locale, the build to install and
// every file it needs, with its target path in the game directory, its size,
// its content key and the encoding key it is fetched by. Nothing is
// downloaded or written. Written from behaviour cards doc-2 ("Karta: usługa
// wersji, CDN i pliki konfiguracyjne": versions row, cdns row, the two
// configs), doc-3 ("Karta: BLTE, tabela kodowania, manifest instalacji,
// indeks archiwum": decoding the encoding table and the install manifest,
// the tag filter, the size check against the encoding table) and doc-4
// ("Karta: układ plików po instalacji": the target paths, see
// installlayout.h); public sources: https://wowdev.wiki/TACT and
// https://cascette-rs.readthedocs.io/en/latest/.
//
// The steps, each checked before the next uses it:
//
// 1. versions and cdns: the row of the region in each;
// 2. the build config and the CDN config, each against the MD5 its name is;
// 3. the encoding table, BLTE-decoded against both keys and both sizes the
//    build config gives, then parsed;
// 4. the install manifest, the same way (its encoding key from the build
//    config, or looked up in the encoding table for the older variant that
//    gives only a content key);
// 5. the entries carrying OSX, the locale and Production; each must be in
//    the encoding table with the same size, and its target must be a safe
//    path that no other entry also maps to.

#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <optional>

#include "installlayout.h"
#include "md5.h"
#include "result.h"
#include "tactconfig.h"
#include "tactsource.h"
#include "versionservice.h"

namespace tavern {

struct PlanRequest {
    QString region;
    QString locale;
};

struct PlannedFile {
    // Relative to the game directory.
    QString path;
    // The path in the install manifest.
    QString source;
    InstallRule rule = InstallRule::SamePath;
    quint64 size = 0;
    Md5 contentKey{};
    // The first encoding key the encoding table gives for the content.
    Md5 encodingKey{};
    // The size of that BLTE object, when the encoding table lists it.
    std::optional<quint64> encodedSize;
};

// A selected manifest entry the install leaves out.
struct DroppedEntry {
    QString source;
    InstallRule rule = InstallRule::DropAppShell;
    quint64 size = 0;
    Md5 contentKey{};
};

struct InstallPlan {
    QString product;
    PlanRequest request;
    VersionRecord version;
    CdnRecord cdn;
    BuildConfig buildConfig;
    CdnConfig cdnConfig;
    // The tags the entries were selected with.
    QStringList tags;
    qsizetype manifestEntries = 0;
    qsizetype selectedEntries = 0;
    // Sorted by target path.
    QList<PlannedFile> files;
    // In manifest order.
    QList<DroppedEntry> dropped;

    quint64 installBytes() const;
    quint64 droppedBytes() const;
    // The distinct BLTE objects behind the files (two paths with the same
    // content share one) and their encoded bytes, as far as known.
    qsizetype downloadObjects() const;
    quint64 downloadBytes() const;
};

// Hearthstone's product code on the patch service.
inline constexpr char hearthstoneProduct[] = "hsb";

Result<InstallPlan> planInstall(TactSource &source, const PlanRequest &request);

// Steps 2 to 5 for a build already known (the one an install recorded, so
// verifying it needs neither the patch service nor a current build): only
// the two config keys of `version` are used to fetch; the rest of `version`
// and `cdn` are copied into the plan as given.
Result<InstallPlan> planBuild(TactSource &source, const PlanRequest &request, const VersionRecord &version,
                              const CdnRecord &cdn = {});

} // namespace tavern
