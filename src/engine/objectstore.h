#pragma once

// The content-addressed store: where downloaded objects wait until the
// installer places them, so an interrupted install resumes without fetching
// again, and where the small metadata of a build is kept. Written for task 23
// from behaviour cards doc-2 (a config's name is the MD5 of its bytes, fact
// 5), doc-3 (an encoding key proves a whole BLTE object through its header
// and chunk checksums; an archive index proves itself through its footer and
// TOC) and doc-4 (a content key is the MD5 of a file as installed).
//
// The rule that makes it safe: an object enters only after its bytes are
// proven for its key, and only by an atomic rename, so a name in the store
// always holds a complete, proven object.
//
//   <root>/content/<k[0:2]>/<k>   a file's content; MD5 == k (content key)
//   <root>/config/<k>             a build or CDN config; MD5 == k
//   <root>/blte/<k>               a whole BLTE object (the encoding table,
//                                 the install manifest); encoding key k,
//                                 every chunk checked and decoded once
//   <root>/index/<k>.index        an archive index; footer, TOC and blocks
//                                 checked against the archive's name k
//   <root>/tmp/                   writes in progress
//   <root>/lock                   held by the one process using the store
//
// Writing: the bytes go to a new file in tmp/ (O_EXCL), are proven, flushed
// to the disk (fsync) and renamed to their name; then the directory is
// flushed too (for streamed content once per fetch, by sync(): a per-object
// directory flush cost 35 % of the throughput on btrfs, task 24 report). A crash before the rename leaves only a file in tmp/, which
// is never read and is deleted the next time the store is opened; a crash
// after it leaves a complete object. Nothing in the store is ever written in
// place.
//
// What the store holds: content/ is a staging area. An object leaves it when
// the installer has placed it in the game directory (remove()), and prune()
// empties it, so after a successful install the store holds no game file:
// only the metadata of the builds it was told to keep, about 10 MB for the
// recorded build (two configs of 6.6 KB, the encoding table and install
// manifest of 6.6 MB, 97 archive indexes). It never becomes a second copy of
// the game.
//
// One process at a time: open() takes <root>/lock and fails while another
// process holds it. The lock is a flock(2) on that file, which the kernel
// drops when its process ends in any way, so a process killed at any moment
// (even while it was taking the lock) never leaves the store locked. The
// file holds the owner's process number, for the message only. (A QLockFile
// did this before; one killed between creating its file and writing its
// process number into it left a lock that never went stale, measured by
// tst_store's killedAtRandomMoments under load: "in use by process 0".)

#include <QByteArray>
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QtGlobal>

#include <memory>
#include <optional>

#include "bltestream.h"
#include "md5.h"
#include "result.h"


namespace tavern {

enum class StoreArea : quint8 {
    Content,
    Config,
    Encoded,
    Index,
};

// "content", "config", "blte", "index": the directory, and the name used in
// reports.
QLatin1StringView storeAreaName(StoreArea area);

// A streaming write of one content object. Bytes go to a temporary file as
// they come (it is a ContentSink, so a BlteStreamDecoder can write into it);
// commit() proves the MD5 and size and only then makes it an object. If it
// is destroyed without a successful commit, the temporary file is deleted.
class StoreWriter final : public ContentSink {
public:
    ~StoreWriter() override;
    StoreWriter(const StoreWriter &) = delete;
    StoreWriter &operator=(const StoreWriter &) = delete;

    Status write(QByteArrayView bytes) override;
    // Proves the bytes written against the key (and the size, when one was
    // given), flushes them to the disk and renames them into the store.
    Status commit();
    // Deletes the temporary file; a later write or commit fails.
    void abort();

    quint64 written() const { return m_written; }

private:
    friend class ObjectStore;
    StoreWriter(QString temporary, QString final, Md5 key, std::optional<quint64> size, int fd);

    QString m_temporary;
    QString m_final;
    Md5 m_key{};
    std::optional<quint64> m_size;
    int m_fd = -1;
    quint64 m_written = 0;
    QCryptographicHash m_hash{QCryptographicHash::Md5};
    bool m_done = false;
    // Off for objects proven another way before they were written (a BLTE
    // object, an archive index), whose key is not the MD5 of their bytes.
    bool m_checkMd5 = true;
    // Flush the directory after the rename (put() does; streamed content
    // waits for ObjectStore::sync()).
    bool m_syncDirectory = false;
};

struct StoreAreaUsage {
    qint64 objects = 0;
    qint64 bytes = 0;
};

struct StoreUsage {
    StoreAreaUsage content;
    StoreAreaUsage config;
    StoreAreaUsage encoded;
    StoreAreaUsage index;
    // Files in tmp/ and files that are not objects (a wrong name, a
    // directory where a file belongs).
    StoreAreaUsage temporary;
    StoreAreaUsage strays;
};

// What prune() keeps: the metadata of the builds named here. A build config
// keeps itself, its encoding table and its install manifest; a CDN config
// keeps itself and the indexes of its archives. With both sets empty every
// config, BLTE object and index is kept. Content is never kept.
struct StoreKeep {
    QList<Md5> buildConfigs;
    QList<Md5> cdnConfigs;
};

struct PruneReport {
    StoreUsage removed;
    StoreUsage kept;
};

struct VerifyReport {
    qint64 checked = 0;
    // Objects that no longer prove themselves (changed on disk after they
    // were stored); verify() deletes them.
    QList<QString> removed;
};

class ObjectStore {
public:
    // Opens (and creates) the store at `root`, takes its lock and clears
    // tmp/ of writes a crashed process left behind.
    static Result<ObjectStore> open(const QString &root);

    ObjectStore(ObjectStore &&) noexcept;
    ObjectStore &operator=(ObjectStore &&) noexcept;
    ~ObjectStore();

    QString root() const { return m_root; }
    // Where the object `key` of `area` is (or would be).
    QString pathOf(StoreArea area, const Md5 &key) const;
    bool contains(StoreArea area, const Md5 &key) const;
    // The bytes of a stored object, at most `maxSize`.
    Result<QByteArray> read(StoreArea area, const Md5 &key, qint64 maxSize = qint64(64) << 20) const;

    // Proves `bytes` for `key` in `area` and stores them. Storing an object
    // that is already there succeeds without writing.
    Status put(StoreArea area, const Md5 &key, QByteArrayView bytes);
    // A streaming write into content/ for the content key `key`.
    Result<std::unique_ptr<StoreWriter>> beginContent(const Md5 &key, std::optional<quint64> size = std::nullopt);

    // Flushes the renames of streamed content to the disk (one syncfs for
    // the store's file system). The content fetcher calls it when it ends.
    Status sync();

    // Deletes one object (an installer calls it once the object is placed).
    Status remove(StoreArea area, const Md5 &key);

    Result<StoreUsage> usage() const;
    // Deletes tmp/, stray files, every content object and the metadata
    // `keep` does not name. Reading the kept build and CDN configs to find
    // what they reference: a kept config that is not in the store, or does
    // not parse, is an error and nothing is deleted.
    Result<PruneReport> prune(const StoreKeep &keep);
    // Proves every object again and deletes those that fail.
    Result<VerifyReport> verify();

private:
    struct Lock;
    ObjectStore(QString root, std::unique_ptr<Lock> lock);
    Result<int> createTemporary(QString &path) const;

    QString m_root;
    std::unique_ptr<Lock> m_lock;
};

// The proof an object must pass to enter `area` under `key`: the MD5 of the
// bytes for content and configs, a whole BLTE check against the encoding
// key, or a whole archive index check against the archive's name.
Status proveObject(StoreArea area, const Md5 &key, QByteArrayView bytes);

// The default location: $XDG_CACHE_HOME/tavern/store, or
// ~/.cache/tavern/store.
QString defaultStoreRoot();

} // namespace tavern
