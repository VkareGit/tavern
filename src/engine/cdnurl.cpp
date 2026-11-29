// SPDX-License-Identifier: GPL-3.0-or-later
#include "cdnurl.h"

#include "textfields.h"

namespace tavern {

namespace {

QLatin1StringView areaName(CdnArea area)
{
    switch (area) {
    case CdnArea::Config: return QLatin1StringView("config");
    case CdnArea::Data: return QLatin1StringView("data");
    case CdnArea::Patch: return QLatin1StringView("patch");
    }
    return QLatin1StringView("data");
}

// The suffix is chosen by our own code, never read from a server, but it
// still goes into a URL, so it is held to the same characters as a path.
bool isValidSuffix(QStringView suffix)
{
    if (suffix.isEmpty())
        return true;
    return suffix.startsWith(u'.') && suffix.size() > 1 && isValidCdnPath(suffix.sliced(1));
}

} // namespace

Result<QString> cdnUrl(QStringView host, QStringView path, CdnArea area, const Md5 &key, QStringView suffix)
{
    if (!isValidHost(host))
        return makeError(ErrorKind::Malformed, QStringLiteral("'%1' is not a CDN host").arg(host.left(64)));
    auto relative = cdnPath(path, area, key, suffix);
    if (!relative)
        return relative.error();
    return QStringLiteral("http://%1/%2").arg(host, *relative);
}

Result<QString> cdnPath(QStringView path, CdnArea area, const Md5 &key, QStringView suffix)
{
    if (!isValidCdnPath(path))
        return makeError(ErrorKind::Malformed, QStringLiteral("'%1' is not a CDN path").arg(path.left(64)));
    if (!isValidSuffix(suffix) || suffix.contains(u'/'))
        return makeError(ErrorKind::Malformed, QStringLiteral("'%1' is not a CDN suffix").arg(suffix.left(64)));
    const QString hex = toHex(key);
    return QStringLiteral("%1/%2/%3/%4/%5%6")
        .arg(path, areaName(area), QStringView(hex).first(2), QStringView(hex).sliced(2, 2), hex, suffix);
}

} // namespace tavern
