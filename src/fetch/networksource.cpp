// SPDX-License-Identifier: GPL-3.0-or-later
#include "networksource.h"

#include <QSet>

#include <algorithm>

#include "bpsv.h"
#include "cdnurl.h"
#include "fetch.h"
#include "objectsinks.h"
#include "tactconfig.h"

namespace tavern {

namespace {

Error fromOutcome(const net::Outcome &outcome, const QString &what)
{
    ErrorKind kind = ErrorKind::Mismatch;
    switch (outcome.error) {
    case net::NetError::NotFound: kind = ErrorKind::NotFound; break;
    case net::NetError::TooLarge: kind = ErrorKind::TooLarge; break;
    case net::NetError::FileError: kind = ErrorKind::Io; break;
    case net::NetError::InvalidRequest: kind = ErrorKind::Malformed; break;
    case net::NetError::Timeout:
    case net::NetError::Stalled:
    case net::NetError::TooSlow:
    case net::NetError::Network:
    case net::NetError::ServerError:
    case net::NetError::Cancelled: kind = ErrorKind::Network; break;
    default: break;
    }
    return makeError(kind, QStringLiteral("%1: %2 (%3)").arg(what, outcome.message, net::nameOf(outcome.error)));
}

struct Kind {
    StoreArea area = StoreArea::Content;
    CdnArea cdnArea = CdnArea::Data;
    QStringView suffix;
    bool cached = false;
    QLatin1StringView name;
};

Kind kindOf(TactObject object)
{
    switch (object) {
    case TactObject::BuildConfig: return Kind{StoreArea::Config, CdnArea::Config, {}, true, QLatin1StringView("build config")};
    case TactObject::CdnConfig: return Kind{StoreArea::Config, CdnArea::Config, {}, true, QLatin1StringView("CDN config")};
    case TactObject::EncodingTable: return Kind{StoreArea::Encoded, CdnArea::Data, {}, true, QLatin1StringView("encoding table")};
    case TactObject::InstallManifest: return Kind{StoreArea::Encoded, CdnArea::Data, {}, true, QLatin1StringView("install manifest")};
    case TactObject::ArchiveIndex: return Kind{StoreArea::Index, CdnArea::Data, u".index", true, QLatin1StringView("archive index")};
    case TactObject::LooseObject: break;
    }
    return Kind{StoreArea::Content, CdnArea::Data, {}, false, QLatin1StringView("loose object")};
}

} // namespace

QList<QUrl> defaultPatchService()
{
    QList<QUrl> urls;
    for (const char *host : {"us", "eu", "kr"})
        urls.append(QUrl(QStringLiteral("https://%1.version.battle.net/v2/products").arg(QLatin1String(host))));
    return urls;
}

bool patchServiceAuthenticated(const QList<QUrl> &patchService)
{
    if (patchService.isEmpty())
        return false;
    for (const QUrl &url : patchService)
        if (url.scheme() != QLatin1String("https"))
            return false;
    return true;
}

NetworkSource::NetworkSource(NetworkSourceOptions options, ObjectStore *store) : m_options(std::move(options)), m_store(store)
{
    if (m_options.patchService.isEmpty())
        m_options.patchService = defaultPatchService();
    m_patch = std::make_unique<net::Downloader>(m_options.patchService, m_options.settings);
    // Every downloader of the source stops at once: queued and retrying
    // requests too (downloader.h, cancelAll).
    m_cancelSubscription = std::make_unique<CancelSubscription>(m_options.cancel, [this] {
        m_patch->cancelAll();
        if (m_cdn)
            m_cdn->cancelAll();
    });
}

NetworkSource::~NetworkSource()
{
    m_cancelSubscription.reset();
}

std::optional<Error> NetworkSource::cancelled(const QString &what) const
{
    if (!isCancelled(m_options.cancel))
        return std::nullopt;
    return makeError(ErrorKind::Network, QStringLiteral("%1: cancelled").arg(what));
}

Result<QByteArray> NetworkSource::patchTable(QStringView name)
{
    if (name != u"versions" && name != u"cdns")
        return makeError(ErrorKind::NotFound, QStringLiteral("patch service: there is no table '%1'").arg(name));
    if (name == u"cdns" && m_cdnsTable)
        return *m_cdnsTable;
    if (const auto stop = cancelled(QStringLiteral("patch service %1").arg(name)))
        return *stop;
    net::Request request;
    request.path = m_options.product + u'/' + name.toString();
    request.maxBytes = m_options.maxObjectBytes;
    const net::Outcome outcome = net::fetch(*m_patch, request);
    ++m_networkRequests;
    if (!outcome.ok())
        return fromOutcome(outcome, QStringLiteral("patch service %1").arg(name));
    if (name == u"cdns")
        m_cdnsTable = outcome.body;
    return outcome.body;
}

Status NetworkSource::setUpCdn()
{
    if (m_cdn)
        return {};
    QList<QUrl> mirrors = m_options.cdnMirrors;
    QString path = m_options.cdnPath;
    if (mirrors.isEmpty() || path.isEmpty()) {
        const auto table = patchTable(u"cdns");
        if (!table)
            return table.error();
        const auto parsed = parseBpsv(*table);
        if (!parsed)
            return parsed.error().within(QStringLiteral("cdns"));
        const auto row = findCdn(*parsed, m_options.region);
        if (!row)
            return row.error().within(QStringLiteral("cdns"));
        if (mirrors.isEmpty())
            for (const QString &host : row->hosts)
                mirrors.append(QUrl(QStringLiteral("http://") + host));
        if (path.isEmpty())
            path = row->path;
    }
    m_cdnPath = path;
    m_cdn = std::make_unique<net::Downloader>(mirrors, m_options.settings);
    return {};
}

Result<net::Downloader *> NetworkSource::cdnDownloader()
{
    if (const Status ready = setUpCdn(); !ready)
        return ready.error();
    return m_cdn.get();
}

Result<QString> NetworkSource::cdnPath()
{
    if (const Status ready = setUpCdn(); !ready)
        return ready.error();
    return m_cdnPath;
}

net::Request NetworkSource::provenRequest(const QString &path, StoreArea area, const Md5 &key) const
{
    net::Request request;
    request.path = path;
    request.maxBytes = m_options.maxObjectBytes;
    request.sink = std::make_shared<ProvingMemorySink>(m_options.maxObjectBytes,
                                                       [area, key](QByteArrayView bytes) { return proveObject(area, key, bytes); });
    return request;
}

Result<QByteArray> NetworkSource::object(TactObject object, const Md5 &key)
{
    const Kind kind = kindOf(object);
    // A CDN config names the build's loose-object index (locateArchives).
    const auto remember = [this, object, &key](const QByteArray &body) {
        if (object != TactObject::CdnConfig)
            return;
        if (const auto config = readCdnConfig(body, key))
            if (!m_looseIndexOf.contains(std::pair{config->archives, config->fileIndex}))
                m_looseIndexOf.append({config->archives, config->fileIndex});
    };
    if (kind.cached && m_store && m_store->contains(kind.area, key)) {
        auto stored = m_store->read(kind.area, key, m_options.maxObjectBytes);
        if (stored) {
            ++m_storeHits;
            remember(*stored);
            return stored;
        }
    }
    if (const Status ready = setUpCdn(); !ready)
        return ready.error();
    const auto path = tavern::cdnPath(m_cdnPath, kind.cdnArea, key, kind.suffix);
    if (!path)
        return path.error();
    net::Request request;
    if (kind.cached) {
        request = provenRequest(*path, kind.area, key);
    } else {
        request.path = *path;
        request.maxBytes = m_options.maxObjectBytes;
    }
    const auto sink = std::static_pointer_cast<ProvingMemorySink>(request.sink);
    if (const auto stop = cancelled(QStringLiteral("%1 %2").arg(kind.name, toHex(key))))
        return *stop;
    const net::Outcome outcome = net::fetch(*m_cdn, request);
    ++m_networkRequests;
    if (!outcome.ok())
        return fromOutcome(outcome, QStringLiteral("%1 %2").arg(kind.name, toHex(key)));
    if (!kind.cached)
        return outcome.body;
    if (m_store && m_store->writable())
        if (const Status stored = m_store->put(kind.area, key, sink->body()); !stored)
            return stored.error();
    remember(sink->body());
    return sink->body();
}

Result<QByteArray> NetworkSource::archiveRange(const Md5 &archive, quint64 offset, quint64 size)
{
    if (size == 0 || size > quint64(m_options.maxObjectBytes) || offset > quint64(std::numeric_limits<qint64>::max()) - size)
        return makeError(ErrorKind::Malformed, QStringLiteral("archive %1: the range %2+%3 is not one this source fetches")
                                                   .arg(toHex(archive))
                                                   .arg(offset)
                                                   .arg(size));
    if (const Status ready = setUpCdn(); !ready)
        return ready.error();
    const auto path = tavern::cdnPath(m_cdnPath, CdnArea::Data, archive);
    if (!path)
        return path.error();
    net::Request request;
    request.path = *path;
    request.range = net::ByteRange{qint64(offset), qint64(size)};
    if (const auto stop = cancelled(QStringLiteral("archive %1").arg(toHex(archive))))
        return *stop;
    const net::Outcome outcome = net::fetch(*m_cdn, request);
    ++m_networkRequests;
    if (!outcome.ok())
        return fromOutcome(outcome, QStringLiteral("archive %1 bytes %2+%3").arg(toHex(archive)).arg(offset).arg(size));
    return outcome.body;
}

namespace {

// The bytes of all archive indexes of one locateArchives together, charged as they arrive: every write of every index in
// flight, and every index read from the store, before anything is kept.
struct IndexBudget {
    qint64 limit = 0;
    qint64 used = 0;
};

QString overBudget(qint64 limit)
{
    return QStringLiteral("the archive indexes are larger than %1 bytes together").arg(limit);
}

// An index's sink, charging each write to the budget: past it the download
// stops at once (TooLarge), so at most the budget and one read of each
// download in flight are ever held. A new attempt or an abandoned one gives
// back what its attempt was charged.
class BudgetedSink final : public net::BodySink {
public:
    BudgetedSink(std::shared_ptr<net::BodySink> inner, IndexBudget &budget) : m_inner(std::move(inner)), m_budget(budget) {}
    ~BudgetedSink() override = default;

    net::NetError begin(QString &message) override
    {
        refund();
        return m_inner->begin(message);
    }
    net::NetError write(QByteArrayView bytes, QString &message) override
    {
        m_charged += bytes.size();
        m_budget.used += bytes.size();
        if (m_budget.used > m_budget.limit) {
            message = overBudget(m_budget.limit);
            return net::NetError::TooLarge;
        }
        return m_inner->write(bytes, message);
    }
    net::NetError end(QString &message) override { return m_inner->end(message); }
    void abort() override
    {
        refund();
        m_inner->abort();
    }
    // The bytes kept stay charged: they are still held.
    bool resume(qint64 offset) override { return m_charged == offset && m_inner->resume(offset); }

private:
    void refund()
    {
        m_budget.used -= m_charged;
        m_charged = 0;
    }
    std::shared_ptr<net::BodySink> m_inner;
    IndexBudget &m_budget;
    qint64 m_charged = 0;
};

} // namespace

Result<ArchiveLocator> NetworkSource::locateArchives(const QList<Md5> &archives)
{
    // The latest such config, should two list the same archives.
    for (auto it = m_looseIndexOf.crbegin(); it != m_looseIndexOf.crend(); ++it)
        if (it->first == archives)
            return locate(archives, it->second);
    return locate(archives, std::nullopt);
}

Result<FileIndex> NetworkSource::looseIndex(const Md5 &name, qint64 &budgetUsed, qsizetype entriesUsed)
{
    const QString what = QStringLiteral("loose-object index %1").arg(toHex(name));
    IndexBudget budget{m_options.maxIndexBytesTotal, budgetUsed};
    QByteArray body;
    bool fromStore = false;
    if (m_store && m_store->contains(StoreArea::Index, name)) {
        // No more than what is left of the budget is read; a larger stored
        // copy would not fit fetched either.
        const qint64 left = std::max<qint64>(0, budget.limit - budget.used);
        auto stored = m_store->read(StoreArea::Index, name, std::min(m_options.maxObjectBytes, left));
        if (!stored && stored.error().kind == ErrorKind::TooLarge && left < m_options.maxObjectBytes)
            return makeError(ErrorKind::TooLarge, overBudget(budget.limit));
        if (stored) {
            ++m_storeHits;
            body = std::move(*stored);
            budget.used += body.size();
            fromStore = true;
        }
    }
    if (!fromStore) {
        const auto path = tavern::cdnPath(m_cdnPath, CdnArea::Data, name, u".index");
        if (!path)
            return path.error();
        net::Request request = provenRequest(*path, StoreArea::Index, name);
        const auto sink = std::static_pointer_cast<ProvingMemorySink>(request.sink);
        request.sink = std::make_shared<BudgetedSink>(std::move(request.sink), budget);
        if (const auto stop = cancelled(what))
            return *stop;
        const net::Outcome outcome = net::fetch(*m_cdn, std::move(request));
        ++m_networkRequests;
        if (!outcome.ok())
            return fromOutcome(outcome, what);
        body = sink->body();
    }
    if (budget.used > budget.limit)
        return makeError(ErrorKind::TooLarge, overBudget(budget.limit));
    // The entries its proven footer counts, before the parse allocates.
    if (quint64(entriesUsed) + archiveIndexEntryCount(body).value_or(0) > quint64(m_options.maxIndexEntriesTotal))
        return makeError(ErrorKind::TooLarge, QStringLiteral("the archive indexes and the loose-object index list more than %1 "
                                                             "entries together")
                                                  .arg(m_options.maxIndexEntriesTotal));
    auto index = parseFileIndex(body, name);
    if (!index)
        return index.error().within(what);
    if (!fromStore && m_store && m_store->writable())
        if (const Status stored = m_store->put(StoreArea::Index, name, body); !stored)
            return stored.error();
    budgetUsed = budget.used;
    return index;
}

Result<ArchiveLocator> NetworkSource::locate(const QList<Md5> &archives, const std::optional<Md5> &fileIndex)
{
    if (const Status ready = setUpCdn(); !ready)
        return ready.error();
    QSet<QString> seen;
    for (const Md5 &archive : archives) {
        if (seen.contains(toHex(archive)))
            return makeError(ErrorKind::Ambiguous, QStringLiteral("archive %1 is listed twice").arg(toHex(archive)));
        seen.insert(toHex(archive));
    }
    // In batches, so the whole build's indexes are never in memory at once:
    // a batch's bodies are fetched in
    // parallel (or read from the store), each is parsed and its entries go
    // into the locator, and the bodies and the parsed index are dropped
    // before the next batch. The totals of bytes and entries are bounded;
    // the bytes are charged as they arrive (IndexBudget), so a batch over
    // the budget is stopped in flight and none of it is stored.
    ArchiveLocatorBuilder builder(archives);
    IndexBudget budget{m_options.maxIndexBytesTotal, 0};
    const qsizetype batch = std::max(1, m_options.indexBatch);
    for (qsizetype start = 0; start < archives.size(); start += batch) {
        const qsizetype end = std::min(archives.size(), start + batch);
        QList<std::optional<QByteArray>> bodies(end - start);
        std::vector<net::Request> requests;
        std::vector<std::shared_ptr<ProvingMemorySink>> sinks;
        QList<qsizetype> fetched;
        for (qsizetype i = start; i < end; ++i) {
            if (m_store && m_store->contains(StoreArea::Index, archives.at(i))) {
                // What is left of the budget is the most that is read: a larger stored index is refused by
                // its size, before its bytes are in memory.
                const qint64 left = std::max<qint64>(0, budget.limit - budget.used);
                auto stored = m_store->read(StoreArea::Index, archives.at(i), std::min(m_options.maxObjectBytes, left));
                if (!stored && stored.error().kind == ErrorKind::TooLarge && left < m_options.maxObjectBytes)
                    return makeError(ErrorKind::TooLarge, overBudget(budget.limit));
                if (stored) {
                    ++m_storeHits;
                    budget.used += stored->size();
                    if (budget.used > budget.limit)
                        return makeError(ErrorKind::TooLarge, overBudget(budget.limit));
                    bodies[i - start] = std::move(*stored);
                    continue;
                }
            }
            const auto path = tavern::cdnPath(m_cdnPath, CdnArea::Data, archives.at(i), u".index");
            if (!path)
                return path.error();
            net::Request request = provenRequest(*path, StoreArea::Index, archives.at(i));
            sinks.push_back(std::static_pointer_cast<ProvingMemorySink>(request.sink));
            request.sink = std::make_shared<BudgetedSink>(std::move(request.sink), budget);
            requests.push_back(std::move(request));
            fetched.append(i);
        }
        if (const auto stop = cancelled(QStringLiteral("archive indexes")))
            return *stop;
        const std::vector<net::Outcome> outcomes = net::fetchAll(*m_cdn, std::move(requests));
        m_networkRequests += qint64(outcomes.size());
        // The whole batch is checked before any of it goes to the store: a
        // batch that went over the budget leaves nothing there.
        for (std::size_t n = 0; n < outcomes.size(); ++n)
            if (!outcomes[n].ok())
                return fromOutcome(outcomes[n], QStringLiteral("archive index %1").arg(toHex(archives.at(fetched.at(qsizetype(n))))));
        // And the entries the batch's footers count, before any of it is
        // parsed (the parse allocates per entry) or stored. A proven footer is the archive's name, so its count is the
        // index's or the index does not parse.
        quint64 batchEntries = 0;
        for (qsizetype i = start; i < end; ++i) {
            const QByteArray body = bodies[i - start] ? *bodies[i - start] : sinks[std::size_t(fetched.indexOf(i))]->body();
            batchEntries += archiveIndexEntryCount(body).value_or(0);
        }
        if (quint64(builder.entries()) + batchEntries > quint64(m_options.maxIndexEntriesTotal))
            return makeError(ErrorKind::TooLarge, QStringLiteral("the archive indexes list more than %1 entries together")
                                                      .arg(m_options.maxIndexEntriesTotal));
        for (std::size_t n = 0; n < outcomes.size(); ++n) {
            const qsizetype i = fetched.at(qsizetype(n));
            const QByteArray body = sinks[n]->body();
            if (m_store && m_store->writable())
                if (const Status stored = m_store->put(StoreArea::Index, archives.at(i), body); !stored)
                    return stored.error();
            bodies[i - start] = body;
        }
        sinks.clear();
        for (qsizetype i = start; i < end; ++i) {
            QByteArray body = std::move(*bodies[i - start]);
            bodies[i - start].reset();
            // Proven already (by the sink or when it entered the store);
            // parsed once more here because the parse is the lookup table.
            auto index = parseArchiveIndex(body, archives.at(i));
            if (!index)
                return index.error().within(QStringLiteral("archive index %1").arg(toHex(archives.at(i))));
            if (builder.entries() + index->entries().size() > m_options.maxIndexEntriesTotal)
                return makeError(ErrorKind::TooLarge, QStringLiteral("the archive indexes list more than %1 entries together")
                                                          .arg(m_options.maxIndexEntriesTotal));
            builder.add(i, *index);
        }
    }
    // The loose-object index, with what is left of both budgets. Without
    // it the lookup works as it always did: a key in no archive index is
    // asked for as a loose object.
    const QString without = QStringLiteral("so objects in no archive are asked for as loose objects without knowing that they are there");
    if (!fileIndex) {
        builder.setLooseNote(QStringLiteral("No loose-object index is named for these archives, %1.").arg(without));
        return builder.finish();
    }
    qint64 used = budget.used;
    const auto loose = looseIndex(*fileIndex, used, builder.entries());
    if (isCancelled(m_options.cancel))
        return makeError(ErrorKind::Network, QStringLiteral("loose-object index %1: cancelled").arg(toHex(*fileIndex)));
    if (!loose) {
        builder.setLooseNote(QStringLiteral("The loose-object index %1 could not be used (%2), %3.")
                                 .arg(toHex(*fileIndex), loose.error().message, without));
        return builder.finish();
    }
    builder.setLoose(*loose);
    return builder.finish();
}

} // namespace tavern
