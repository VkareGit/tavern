// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The patch service's two tables, read as typed records: `versions` (which
// build a region runs and its two config keys) and `cdns` (where that
// region's files are). Written from the public sources
// https://wowdev.wiki/TACT#HTTP_URLs, https://wowdev.wiki/TACT#File_types and
// https://cascette-rs.readthedocs.io/en/latest/formats/bpsv.html, checked
// against the synthetic builds of tests/synthetic and the versions and cdns
// of a recording of build 37.0.2.256589.255790-eu (build/recordings by
// default; not in the repository).
//
// Only the row for the asked region is turned into a record, so a broken
// row of another region (an empty key for a mobile build, say) does not stop
// the PC client; the BPSV syntax of every row is still checked by parseBpsv.

#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include <optional>

#include "bpsv.h"
#include "md5.h"
#include "result.h"

namespace tavern {

// One row of `versions`.
struct VersionRecord {
    QString region;
    // The two independent config keys; each is also the MD5 of its file.
    Md5 buildConfig{};
    Md5 cdnConfig{};
    quint32 buildId = 0;
    QString versionsName;
    // Optional columns: empty in the recorded EU row (KeyRing) or not
    // needed for an install (ProductConfig).
    std::optional<Md5> keyRing;
    std::optional<Md5> productConfig;
};

// One row of `cdns`.
struct CdnRecord {
    QString name;
    // The product's data path on every host, e.g. "tpr/hs".
    QString path;
    // Host names in the server's order; the first is tried first, the next
    // ones are fallbacks for the same region. Never empty.
    QStringList hosts;
    // Full base URLs with distribution parameters, kept as given.
    QStringList servers;
    // The product configuration space, e.g. "tpr/configs/data"; empty when
    // the column is missing.
    QString configPath;
};

// The `versions` row whose Region is exactly `region`. NotFound when no row
// has it, Ambiguous when several do, Malformed when the table lacks a
// required column, the column has the wrong type, or the row's required
// field is empty.
Result<VersionRecord> findVersion(const BpsvTable &versions, QStringView region);

// The `cdns` row whose Name is exactly `region`, with the same errors as
// findVersion. Hosts and Path are checked to be safe to paste into a URL.
Result<CdnRecord> findCdn(const BpsvTable &cdns, QStringView region);

} // namespace tavern
