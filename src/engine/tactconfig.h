// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The build config and the CDN config, the two text files a `versions` row
// names. Written from the public sources https://wowdev.wiki/TACT#Build_Config,
// https://wowdev.wiki/TACT#CDN_Config and
// https://cascette-rs.readthedocs.io/en/latest/formats/config-formats.html,
// checked against the synthetic builds of tests/synthetic and the
// *.buildconfig and *.cdnconfig of a recording of build
// 37.0.2.256589.255790-eu (build/recordings by default; not in the
// repository).
//
// The order that keeps unproven bytes out of the parser: check the MD5 of the whole downloaded body
// against the key it was asked for first, and only then read it as text.
// readBuildConfig and readCdnConfig do both; the parse* functions read text
// that has already been checked (and are what the fuzzer drives).

#include <QAnyStringView>
#include <QByteArrayView>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include <optional>

#include "md5.h"
#include "result.h"

namespace tavern {

// The `name = value value ...` lines of a config file.
class ConfigFile {
public:
    // The values of field `name`, split on white space, in file order.
    // NotFound when the field is missing, Ambiguous when it is given twice.
    Result<QStringList> values(QAnyStringView name) const;
    bool contains(QAnyStringView name) const;
    qsizetype fieldCount() const { return m_fields.size(); }

private:
    friend Result<ConfigFile> parseConfig(QByteArrayView data);

    QHash<QString, QStringList> m_fields;
    // Fields given more than once. Only a field someone asks for makes that
    // an error, so an unused duplicate does not stop an install.
    QSet<QString> m_duplicates;
};

// Splits a config file into fields: blank lines and `#` comments skipped,
// each other line split at its first '=', the name trimmed. A line without
// '=' or with an empty name is an error, as are invalid UTF-8 and a file
// over maxTextSize.
Result<ConfigFile> parseConfig(QByteArrayView data);

// Success when the full MD5 of `body`, every byte of the HTTP body including
// comments and the final newline, equals `name`; a Mismatch otherwise.
Status verifyConfigName(QByteArrayView body, const Md5 &name);

// A content key and the encoding key of its BLTE object on the CDN.
struct KeyPair {
    Md5 contentKey{};
    Md5 encodingKey{};
};

struct BuildConfig {
    // `encoding = CKey EKey`: the encoding table, fetched by its EKey without
    // first looking anything up. `encoding-size = decoded encoded`.
    KeyPair encoding;
    quint64 encodingDecodedSize = 0;
    quint64 encodingEncodedSize = 0;

    // `install = CKey EKey`, or in the older variant only the CKey, which is
    // then looked up in the encoding table; `install-size` has as many
    // values as `install` has keys, or is absent.
    Md5 installContentKey{};
    std::optional<Md5> installEncodingKey;
    std::optional<quint64> installDecodedSize;
    std::optional<quint64> installEncodedSize;

    // `root = CKey`, when present; a fresh install of Hearthstone needs only
    // the encoding table and the install manifest.
    std::optional<Md5> root;

    // `build-uid` (the product, "hsb"), `build-name`, `build-product`; empty
    // when absent.
    QString buildUid;
    QString buildName;
    QString buildProduct;
};

struct CdnConfig {
    // `archives`: the ordinary archives in file order; each id names an
    // `.index` and an archive under data/. Required, may be empty.
    QList<Md5> archives;
    // `archives-index-size`, in file order. The first value (as measured)
    // differs from the recorded index's real length, so it is diagnostic and
    // not required to have one entry per archive.
    QList<quint64> archiveIndexSizes;
    std::optional<Md5> archiveGroup;
    // `file-index`: the index of loose objects, and its declared size.
    std::optional<Md5> fileIndex;
    std::optional<quint64> fileIndexSize;

    // The separate set of patch archives under patch/.
    QList<Md5> patchArchives;
    QList<quint64> patchArchiveIndexSizes;
    std::optional<Md5> patchArchiveGroup;
    std::optional<Md5> patchFileIndex;
    std::optional<quint64> patchFileIndexSize;
};

// Reads a build config's fields. An `encoding` with only a CKey is
// Unsupported: there is no way to fetch the encoding table without its EKey.
Result<BuildConfig> parseBuildConfig(QByteArrayView data);
Result<CdnConfig> parseCdnConfig(QByteArrayView data);

// verifyConfigName, then the matching parse.
Result<BuildConfig> readBuildConfig(QByteArrayView body, const Md5 &name);
Result<CdnConfig> readCdnConfig(QByteArrayView body, const Md5 &name);

} // namespace tavern
