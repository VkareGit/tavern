// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The URLs of objects on a TACT CDN. Written from behaviour card doc-2
// ("Karta: usługa wersji, CDN i pliki konfiguracyjne"), fact 4, checked
// against all five CDN URLs recorded in
// fixtures/ngdp/37.0.2.256589.255790-eu/index.json; public sources:
// https://wowdev.wiki/TACT#Data_Files and
// https://cascette-rs.readthedocs.io/en/latest/protocols/cdn.html.
//
//   http://{host}/{path}/{area}/{k[0:2]}/{k[2:4]}/{k}{suffix}
//
// with k the key in lowercase hex.

#include <QString>
#include <QStringView>

#include "md5.h"
#include "result.h"

namespace tavern {

enum class CdnArea : quint8 {
    // Build and CDN configs.
    Config,
    // The encoding table, the install manifest, archives, their indexes and
    // loose objects.
    Data,
    // The separate set of patch objects.
    Patch,
};

// The URL of the object `key` in `area`, followed by `suffix` (".index" for
// an archive index, nothing otherwise). `host` and `path` come from a
// CdnRecord; they are checked again here, because they are pasted into the
// URL, and a host or path that is not safe gives an error.
Result<QString> cdnUrl(QStringView host, QStringView path, CdnArea area, const Md5 &key, QStringView suffix = {});

// The same object as a path below a mirror's base URL, without the host:
// "{path}/{area}/{k[0:2]}/{k[2:4]}/{k}{suffix}". The download layer appends
// it to each mirror in turn.
Result<QString> cdnPath(QStringView path, CdnArea area, const Md5 &key, QStringView suffix = {});

// The two shapes the installer needs, for readability at the call site.
inline Result<QString> configUrl(QStringView host, QStringView path, const Md5 &key)
{
    return cdnUrl(host, path, CdnArea::Config, key);
}
inline Result<QString> dataUrl(QStringView host, QStringView path, const Md5 &key)
{
    return cdnUrl(host, path, CdnArea::Data, key);
}
inline Result<QString> archiveIndexUrl(QStringView host, QStringView path, const Md5 &archive)
{
    return cdnUrl(host, path, CdnArea::Data, archive, u".index");
}

} // namespace tavern
