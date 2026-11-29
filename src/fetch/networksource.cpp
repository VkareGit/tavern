#include "networksource.h"

#include "bpsv.h"
#include "cdnurl.h"
#include "fetch.h"
#include "objectsinks.h"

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
    case net::NetError::Network:
    case net::NetError::ServerError: kind = ErrorKind::Network; break;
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

NetworkSource::NetworkSource(NetworkSourceOptions options, ObjectStore *store) : m_options(std::move(options)), m_store(store)
{
    m_patch = std::make_unique<net::Downloader>(m_options.patchService, m_options.settings);
}

NetworkSource::~NetworkSource() = default;

Result<QByteArray> NetworkSource::patchTable(QStringView name)
{
    if (name != u"versions" && name != u"cdns")
        return makeError(ErrorKind::NotFound, QStringLiteral("patch service: there is no table '%1'").arg(name));
    if (name == u"cdns" && m_cdnsTable)
        return *m_cdnsTable;
    net::Request request;
    request.path = m_options.product + u'/' + name;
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
    if (kind.cached && m_store && m_store->contains(kind.area, key)) {
        auto stored = m_store->read(kind.area, key, m_options.maxObjectBytes);
        if (stored) {
            ++m_storeHits;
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
    const net::Outcome outcome = net::fetch(*m_cdn, request);
    ++m_networkRequests;
    if (!outcome.ok())
        return fromOutcome(outcome, QStringLiteral("%1 %2").arg(kind.name, toHex(key)));
    if (!kind.cached)
        return outcome.body;
    if (m_store)
        if (const Status stored = m_store->put(kind.area, key, sink->body()); !stored)
            return stored.error();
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
    const net::Outcome outcome = net::fetch(*m_cdn, request);
    ++m_networkRequests;
    if (!outcome.ok())
        return fromOutcome(outcome, QStringLiteral("archive %1 bytes %2+%3").arg(toHex(archive)).arg(offset).arg(size));
    return outcome.body;
}

Result<ArchiveLocator> NetworkSource::locateArchives(const QList<Md5> &archives)
{
    if (const Status ready = setUpCdn(); !ready)
        return ready.error();
    QList<std::optional<QByteArray>> bodies(archives.size());
    std::vector<net::Request> requests;
    QList<qsizetype> fetched;
    for (qsizetype i = 0; i < archives.size(); ++i) {
        if (m_store && m_store->contains(StoreArea::Index, archives.at(i))) {
            auto stored = m_store->read(StoreArea::Index, archives.at(i), m_options.maxObjectBytes);
            if (stored) {
                ++m_storeHits;
                bodies[i] = std::move(*stored);
                continue;
            }
        }
        const auto path = tavern::cdnPath(m_cdnPath, CdnArea::Data, archives.at(i), u".index");
        if (!path)
            return path.error();
        requests.push_back(provenRequest(*path, StoreArea::Index, archives.at(i)));
        fetched.append(i);
    }
    std::vector<std::shared_ptr<net::BodySink>> sinks;
    for (const net::Request &request : requests)
        sinks.push_back(request.sink);
    const std::vector<net::Outcome> outcomes = net::fetchAll(*m_cdn, std::move(requests));
    m_networkRequests += qint64(outcomes.size());
    for (std::size_t n = 0; n < outcomes.size(); ++n) {
        const qsizetype i = fetched.at(qsizetype(n));
        if (!outcomes[n].ok())
            return fromOutcome(outcomes[n], QStringLiteral("archive index %1").arg(toHex(archives.at(i))));
        const QByteArray body = static_cast<ProvingMemorySink *>(sinks[n].get())->body();
        if (m_store)
            if (const Status stored = m_store->put(StoreArea::Index, archives.at(i), body); !stored)
                return stored.error();
        bodies[i] = body;
    }
    QList<ArchiveIndex> indexes;
    indexes.reserve(archives.size());
    for (qsizetype i = 0; i < archives.size(); ++i) {
        // Proven already (by the sink or when it entered the store); parsed
        // once more here because the parse is the lookup table.
        auto index = parseArchiveIndex(*bodies.at(i), archives.at(i));
        if (!index)
            return index.error().within(QStringLiteral("archive index %1").arg(toHex(archives.at(i))));
        indexes.append(std::move(*index));
    }
    return ArchiveLocator::build(archives, indexes);
}

} // namespace tavern
