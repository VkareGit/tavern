// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only adapter. Every format is read by the same library as tavern plan.
#include "archiveindex.h"
#include "blte.h"
#include "encodingtable.h"
#include "installmanifest.h"
#include "tactconfig.h"

#include <QCryptographicHash>
#include <QFile>
#include <QTextStream>
#include <cstdlib>

using namespace tavern;

template<class T>
static T checked(Result<T> result)
{
    if (!result) {
        fprintf(stderr, "%s\n", qPrintable(result.error().message));
        std::exit(1);
    }
    return std::move(result).value();
}

static QString field(const Md5 &key) { return toHex(key); }
static QString field(quint64 size) { return QString::number(size); }

template<class T>
static QString fields(const QList<T> &values)
{
    QStringList list;
    for (const auto &value : values)
        list << field(value);
    return list.join(u'\t');
}

int main(int argc, char **argv)
{
    if (argc != 4)
        return 2;
    const QByteArray action(argv[1]);
    QFile input(QString::fromLocal8Bit(argv[2]));
    const auto key = md5FromHex(QString::fromLatin1(argv[3]));
    if (!key || !input.open(QIODevice::ReadOnly))
        return 1;
    const auto data = input.readAll();
    QTextStream out(stdout);
    out.setEncoding(QStringConverter::Utf8);
    if (action == "decode") {
        BlteExpected expected{};
        expected.encodingKey = *key;
        const auto bytes = checked(decodeBlte(data, expected)).content;
        return fwrite(bytes.constData(), 1, bytes.size(), stdout) == size_t(bytes.size()) ? 0 : 1;
    }
    if (action == "pairs") {
        const auto table = checked(parseEncodingTable(data));
        for (qsizetype i = 0; i < table.contentCount(); ++i) {
            const auto row = table.contentAt(i);
            for (const auto &encodingKey : row.encodingKeys)
                out << toHex(row.contentKey) << '\t' << toHex(encodingKey) << '\n';
        }
    } else if (action == "tags") {
        const auto manifest = checked(parseInstallManifest(data));
        qsizetype i = 0;
        for (const auto &tag : manifest.tags())
            out << i++ << '\t' << tag.name << '\t' << tag.type << '\t'
                << QCryptographicHash::hash(tag.mask, QCryptographicHash::Sha256).toHex() << '\n';
    } else if (action == "index") {
        const auto index = checked(parseArchiveIndex(data, *key));
        for (const auto &entry : index.entries())
            out << toHex(entry.encodingKey) << '\t' << entry.offset << '\t' << entry.size << '\n';
    } else if (action == "buildconfig") {
        const auto b = checked(readBuildConfig(data, *key));
        out << "encoding\t" << toHex(b.encoding.contentKey) << '\t' << toHex(b.encoding.encodingKey) << '\n'
            << "encoding-size\t" << b.encodingDecodedSize << '\t' << b.encodingEncodedSize << '\n'
            << "install\t" << toHex(b.installContentKey) << '\t' << toHex(b.installEncodingKey.value()) << '\n'
            << "install-size\t" << b.installDecodedSize.value() << '\t' << b.installEncodedSize.value() << '\n'
            << "root\t" << toHex(b.root.value()) << '\n' << "build-name\t" << b.buildName << '\n'
            << "build-product\t" << b.buildProduct << '\n' << "build-uid\t" << b.buildUid << '\n';
    } else if (action == "cdnconfig") {
        const auto c = checked(readCdnConfig(data, *key));
        out << "archives\t" << fields(c.archives) << '\n'
            << "archives-index-size\t" << fields(c.archiveIndexSizes) << '\n'
            << "archive-group\t" << toHex(c.archiveGroup.value()) << '\n'
            << "file-index\t" << toHex(c.fileIndex.value()) << '\n'
            << "file-index-size\t" << c.fileIndexSize.value() << '\n'
            << "patch-archives\t" << fields(c.patchArchives) << '\n'
            << "patch-archives-index-size\t" << fields(c.patchArchiveIndexSizes) << '\n'
            << "patch-archive-group\t" << toHex(c.patchArchiveGroup.value()) << '\n'
            << "patch-file-index\t" << toHex(c.patchFileIndex.value()) << '\n'
            << "patch-file-index-size\t" << c.patchFileIndexSize.value() << '\n';
    } else {
        return 2;
    }
    out.flush();
    return out.status() == QTextStream::Ok ? 0 : 1;
}
