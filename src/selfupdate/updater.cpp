// SPDX-License-Identifier: GPL-3.0-or-later
// Tavern updating itself (updater.h, which names the steps; the sources
// are in releaseassets.h and selfinstall.h).
#include "updater.h"

#include "downloader.h"
#include "installlock.h"
#include "netresult.h"
#include "releasewatch.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QProcessEnvironment>
#include <QStorageInfo>
#include <QTimer>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcUpdate, "tavern.selfupdate")

namespace tavern::selfupdate {

namespace {

using releasecheck::ReleaseVersion;

// Room left over beside the download, so the update never fills a disk.
constexpr qint64 spareBytes = 16 * 1024 * 1024;

QString shown(qint64 bytes)
{
    return QStringLiteral("%1 MB").arg(double(bytes) / 1e6, 0, 'f', 1);
}

bool syncDirectory(const QString &directory)
{
    const int fd = ::open(QFile::encodeName(directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
}

QByteArray sha256OfFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file))
        return {};
    return hash.result();
}

// The last line of `bytes` that is a JSON object.
QJsonObject lastJsonObject(const QByteArray &bytes)
{
    const QList<QByteArray> lines = bytes.split('\n');
    for (qsizetype i = lines.size() - 1; i >= 0; --i) {
        const QJsonDocument document = QJsonDocument::fromJson(lines.at(i).trimmed());
        if (document.isObject())
            return document.object();
    }
    return {};
}

QString sentenceFor(const QString &kind, const Outcome &outcome)
{
    if (kind == u"busy")
        return QStringLiteral("Tavern can update itself once the game is closed and no download or check of the game is running.");
    if (kind == u"network")
        return QStringLiteral("The download did not finish; this Tavern was not changed and keeps working.");
    if (kind == u"release")
        return QStringLiteral("The newest release does not offer a Tavern AppImage that can be used; this Tavern was not changed.");
    if (kind == u"address")
        return QStringLiteral("The release named a download outside Tavern's own repository, so nothing was taken from it; this Tavern "
                              "was not changed.");
    if (kind == u"too-large")
        return QStringLiteral("The release's file is larger than Tavern accepts, so it was not downloaded; this Tavern was not changed.");
    if (kind == u"no-space")
        return QStringLiteral("There is not enough free space for the download; this Tavern was not changed.");
    if (kind == u"checksum")
        return QStringLiteral("The downloaded file did not match the release's checksum, so it was deleted; this Tavern was not changed.");
    if (kind == u"not-appimage")
        return QStringLiteral("The downloaded file is not a Tavern AppImage, so it was deleted; this Tavern was not changed.");
    if (kind == u"install")
        return QStringLiteral("Tavern %1 could not install itself; this Tavern keeps working.").arg(outcome.to);
    return QStringLiteral("The update could not be saved on this computer; this Tavern was not changed.");
}

} // namespace

// --- the AppImage as it arrives ----------------------------------------------

// Writes the body to the .part file (mode 0600: nobody runs it, nobody
// else reads it) and hashes it on the way, so the proof costs no second
// read. A broken connection continues where the file ends; the hash
// proves the glued file whole afterwards (request.h, BodySink::resume).
class Updater::ImageSink final : public net::BodySink {
public:
    explicit ImageSink(QString path) : m_path(std::move(path)) {}
    ~ImageSink() override { m_file.close(); }

    net::NetError begin(QString &message) override
    {
        m_file.close();
        m_file.setFileName(m_path);
        if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
            message = QStringLiteral("cannot write %1: %2").arg(m_path, m_file.errorString());
            return net::NetError::FileError;
        }
        m_hash.reset();
        m_written = 0;
        m_head.clear();
        return net::NetError::None;
    }
    net::NetError write(QByteArrayView bytes, QString &message) override
    {
        if (m_file.write(bytes.data(), bytes.size()) != bytes.size()) {
            message = QStringLiteral("cannot write %1: %2").arg(m_path, m_file.errorString());
            return net::NetError::FileError;
        }
        m_hash.addData(bytes);
        if (m_head.size() < 16)
            m_head.append(bytes.first(std::min<qsizetype>(bytes.size(), 16 - m_head.size())));
        m_written += bytes.size();
        return net::NetError::None;
    }
    net::NetError end(QString &message) override
    {
        if (!m_file.flush() || ::fsync(m_file.handle()) != 0) {
            message = QStringLiteral("cannot write %1: %2").arg(m_path, m_file.errorString());
            m_file.close();
            return net::NetError::FileError;
        }
        m_file.close();
        m_done = true;
        return net::NetError::None;
    }
    void abort() override
    {
        m_file.close();
        QFile::remove(m_path);
    }
    bool resume(qint64 offset) override { return m_file.isOpen() && offset == m_written; }

    bool done() const { return m_done; }
    QByteArray digest() const { return m_hash.result(); }
    QByteArray head() const { return m_head; }
    qint64 written() const { return m_written; }

private:
    QString m_path;
    QFile m_file;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    QByteArray m_head;
    qint64 m_written = 0;
    bool m_done = false;
};

struct Updater::Lock {
    std::optional<launch::InstallLock> held;
};

// --- names -------------------------------------------------------------------

QString nameOf(Mode mode)
{
    switch (mode) {
    case Mode::Replace: return QStringLiteral("replace");
    case Mode::Beside: return QStringLiteral("beside");
    case Mode::Package: return QStringLiteral("package");
    case Mode::Source: return QStringLiteral("source");
    }
    return {};
}

QString nameOf(Step step)
{
    switch (step) {
    case Step::Checking: return QStringLiteral("check");
    case Step::Downloading: return QStringLiteral("download");
    case Step::Verifying: return QStringLiteral("verify");
    case Step::Installing: return QStringLiteral("install");
    }
    return {};
}

QString nameOf(Outcome::End end)
{
    switch (end) {
    case Outcome::End::Updated: return QStringLiteral("updated");
    case Outcome::End::UpToDate: return QStringLiteral("up-to-date");
    case Outcome::End::Manual: return QStringLiteral("manual");
    case Outcome::End::Failed: return QStringLiteral("failed");
    case Outcome::End::Cancelled: return QStringLiteral("cancelled");
    }
    return {};
}

Mode modeOf(const selfinstall::Status &status)
{
    switch (status.kind) {
    case selfinstall::Status::Kind::Package: return Mode::Package;
    case selfinstall::Status::Kind::Source: return Mode::Source;
    case selfinstall::Status::Kind::InstalledCopy: return Mode::Replace;
    case selfinstall::Status::Kind::OtherImage: break;
    }
    // A file run while a copy is installed: the copy is what the
    // applications menu starts, so that is what is brought up to date.
    return status.copy == selfinstall::Status::Copy::Installed ? Mode::Replace : Mode::Beside;
}

net::Settings downloadNetwork()
{
    net::Settings settings;
    settings.parallel = 1;
    settings.connectTimeout = std::chrono::milliseconds(15'000);
    settings.stallTimeout = std::chrono::milliseconds(30'000);
    settings.retries = 3;
    settings.maxBodyBytes = maxImageBytes;
    settings.maxMemoryBytes = std::max(maxSumsBytes, maxAnswerBytes);
    settings.maxRedirects = 3;
    settings.userAgent = releasecheck::checkNetwork().userAgent;
    return settings;
}

QJsonObject Outcome::toJson() const
{
    QJsonObject json{{QStringLiteral("result"), nameOf(end)},
                     {QStringLiteral("mode"), nameOf(mode)},
                     {QStringLiteral("version"), from},
                     {QStringLiteral("sentence"), sentence}};
    if (!to.isEmpty())
        json.insert(QStringLiteral("latest"), to);
    if (!page.isEmpty())
        json.insert(QStringLiteral("page"), page.toString());
    if (!program.isEmpty())
        json.insert(QStringLiteral("program"), program);
    if (!kind.isEmpty())
        json.insert(QStringLiteral("kind"), kind);
    if (!detail.isEmpty())
        json.insert(QStringLiteral("detail"), detail);
    if (!notes.isEmpty())
        json.insert(QStringLiteral("notes"), QJsonArray::fromStringList(notes));
    return json;
}

// --- the update --------------------------------------------------------------

Updater::Updater(UpdateSettings settings, QObject *parent)
    : QObject(parent), m_settings(std::move(settings)), m_lock(std::make_unique<Lock>())
{
    m_work = m_settings.workDirectory.isEmpty() ? m_settings.places.cacheHome + QStringLiteral("/tavern/self-update")
                                                : QDir::cleanPath(m_settings.workDirectory);
    m_settings.network.redirectAllowed = [origins = m_settings.origins](const QUrl &url) { return addressAllowed(url, origins); };
}

Updater::~Updater()
{
    // Deleting the Downloader drops its requests; the sink's file goes with
    // the work directory's other leftovers.
    delete m_downloader;
    m_downloader = nullptr;
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(5000);
    }
    if (m_running && !m_ended)
        clearWork();
}

void Updater::start()
{
    if (m_running)
        return;
    m_running = true;
    QTimer::singleShot(0, this, &Updater::begin);
}

bool Updater::cancel()
{
    if (!m_running || m_ended || m_step == Step::Installing)
        return false;
    if (m_downloader)
        m_downloader->cancelAll();
    // Nothing in flight (between steps): the end comes at once.
    else
        QTimer::singleShot(0, this, [this] {
            if (m_ended)
                return;
            Outcome outcome;
            outcome.end = Outcome::End::Cancelled;
            outcome.sentence = QStringLiteral("The update was stopped; this Tavern was not changed.");
            end(outcome);
        });
    return true;
}

void Updater::setStep(Step step)
{
    m_step = step;
    emit stepChanged(step);
}

QString Updater::imagePath() const
{
    return m_files ? m_work + u'/' + imageName(m_files->version) : QString();
}

void Updater::clearWork()
{
    // The directory holds only one update's files; whatever an earlier,
    // killed update left goes.
    const QDir dir(m_work);
    for (const QFileInfo &entry : dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        QFile::remove(entry.absoluteFilePath());
}

void Updater::fail(const QString &kind, const QString &detail)
{
    Outcome outcome;
    outcome.end = Outcome::End::Failed;
    outcome.kind = kind;
    outcome.detail = detail;
    if (m_files) {
        outcome.to = m_files->version.text();
        outcome.page = m_files->page;
    }
    outcome.sentence = kind == u"network" && m_step == Step::Checking
                           ? QStringLiteral("Tavern could not ask GitHub for its newest version; this Tavern was not changed.")
                           : sentenceFor(kind, outcome);
    end(outcome);
}

void Updater::end(Outcome outcome)
{
    if (m_ended)
        return;
    m_ended = true;
    if (m_downloader) {
        m_downloader->disconnect(this);
        m_downloader->deleteLater();
        m_downloader = nullptr;
    }
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    // Nothing of the update stays behind in the work directory: a proven
    // file has been put in place or handed over by now.
    clearWork();
    m_lock->held.reset();
    outcome.mode = m_mode;
    outcome.from = m_settings.running.version;
    if (outcome.to.isEmpty() && m_files)
        outcome.to = m_files->version.text();
    if (outcome.page.isEmpty() && m_files)
        outcome.page = m_files->page;
    qCInfo(lcUpdate).noquote() << "update" << nameOf(outcome.end) << outcome.kind << outcome.detail;
    m_running = false;
    emit finished(outcome);
}

void Updater::begin()
{
    m_status = selfinstall::inspect(m_settings.places, m_settings.running);
    m_mode = modeOf(m_status);
    setStep(Step::Checking);
    if (m_settings.busy) {
        if (const QString why = m_settings.busy(); !why.isEmpty())
            return fail(QStringLiteral("busy"), why);
    }
    // The game's lock, so the game cannot start, update or be repaired
    // while Tavern itself changes (and the other way round).
    const QString game = m_settings.gameDirectory;
    if (!game.isEmpty() && QFileInfo(QFileInfo(game).absolutePath()).isDir()) {
        auto lock = launch::InstallLock::acquire(game, launch::LockPurpose::Install, QStringLiteral("tavern self-update"));
        if (!lock) {
            const bool io = lock.failure().kind == launch::LaunchError::FileError;
            return fail(io ? QStringLiteral("io") : QStringLiteral("busy"), lock.failure().message);
        }
        m_lock->held.emplace(std::move(lock).value());
    }
    askRelease();
}

void Updater::askRelease()
{
    const Origins &origins = m_settings.origins;
    const QUrl api = QUrl(origins.apiBase.toString(QUrl::FullyEncoded) + u'/' + releasecheck::latestReleasePath(origins.project));
    if (!addressAllowed(api, origins))
        return fail(QStringLiteral("address"), QStringLiteral("the release API address %1 is not allowed").arg(api.toString()));
    net::Settings network = releasecheck::checkNetwork();
    network.redirectAllowed = m_settings.network.redirectAllowed;
    m_downloader = new net::Downloader({origins.apiBase}, network, this);
    connect(m_downloader, &net::Downloader::finished, this, [this](net::RequestId, const net::Outcome &outcome) { onRelease(outcome); });
    m_downloader->enqueue(releasecheck::latestReleaseRequest(origins.project));
}

void Updater::onRelease(const net::Outcome &answer)
{
    m_downloader->deleteLater();
    m_downloader = nullptr;
    if (answer.error == net::NetError::Cancelled) {
        Outcome outcome;
        outcome.end = Outcome::End::Cancelled;
        outcome.sentence = QStringLiteral("The update was stopped; this Tavern was not changed.");
        return end(outcome);
    }
    if (!answer.ok())
        return fail(answer.error == net::NetError::HttpError && answer.message.contains(QLatin1String("not allowed")) ? QStringLiteral("address")
                                                                                                                       : QStringLiteral("network"),
                    QStringLiteral("asking for the latest release: %1: %2").arg(net::nameOf(answer.error), answer.message));
    const auto parsed = parseLatestFiles(answer.body, m_settings.origins);
    const ReleaseVersion running = releasecheck::parseVersion(m_settings.running.version).value_or(ReleaseVersion{});
    if (!parsed) {
        // A release that does not name a newer version is no reason to
        // fail: nothing is taken from it anyway.
        const auto version = releasecheck::parseLatestRelease(answer.body, m_settings.origins.project);
        if (version && version->version && *version->version <= running) {
            Outcome outcome;
            outcome.end = Outcome::End::UpToDate;
            outcome.to = version->version->text();
            outcome.page = version->page;
            outcome.sentence = QStringLiteral("Tavern %1 is the newest version.").arg(m_settings.running.version);
            return end(outcome);
        }
        const ErrorKind kind = parsed.error().kind;
        if (version && version->version)
            m_files = ReleaseFiles{*version->version, version->page, {}, {}};
        return fail(kind == ErrorKind::TooLarge ? QStringLiteral("too-large")
                    : kind == ErrorKind::Malformed && parsed.error().message.contains(QLatin1String("address"))
                        ? QStringLiteral("address")
                        : QStringLiteral("release"),
                    parsed.error().message);
    }
    if (!parsed->files) {
        Outcome outcome;
        outcome.end = Outcome::End::UpToDate;
        outcome.detail = parsed->notOffered;
        outcome.sentence = QStringLiteral("Tavern %1 is the newest version.").arg(m_settings.running.version);
        return end(outcome);
    }
    const ReleaseFiles &files = *parsed->files;
    // Never back, never the same again: newer than this Tavern, and in
    // Replace than the installed copy too.
    ReleaseVersion have = running;
    if (m_mode == Mode::Replace)
        if (const auto copy = releasecheck::parseVersion(m_status.copyVersion); copy && *copy > have)
            have = *copy;
    if (!(files.version > have)) {
        Outcome outcome;
        outcome.end = Outcome::End::UpToDate;
        outcome.to = files.version.text();
        outcome.page = files.page;
        outcome.sentence = have > running ? QStringLiteral("The installed Tavern is already %1; start it from your applications.").arg(have.text())
                                          : QStringLiteral("Tavern %1 is the newest version.").arg(running.text());
        return end(outcome);
    }
    m_files = files;
    if (m_mode == Mode::Package || m_mode == Mode::Source) {
        Outcome outcome;
        outcome.end = Outcome::End::Manual;
        outcome.sentence =
            m_mode == Mode::Package
                ? QStringLiteral("Tavern %1 is out; install its package with your package manager, or get it from the release page.")
                      .arg(files.version.text())
                : QStringLiteral("Tavern %1 is out; this Tavern was built from source code, so build the new version to update it.")
                      .arg(files.version.text());
        return end(outcome);
    }

    // The work directory: Tavern's own, and empty but for this update.
    if (!QDir().mkpath(m_work) || ::chmod(QFile::encodeName(m_work).constData(), 0700) != 0)
        return fail(QStringLiteral("io"), QStringLiteral("cannot make the directory %1").arg(m_work));
    clearWork();
    const QStorageInfo storage(m_work);
    if (storage.isValid() && storage.bytesAvailable() >= 0 && storage.bytesAvailable() < files.image.size + spareBytes)
        return fail(QStringLiteral("no-space"), QStringLiteral("%1 has %2 free; the download needs %3")
                                                    .arg(m_work, shown(storage.bytesAvailable()), shown(files.image.size + spareBytes)));

    setStep(Step::Downloading);
    m_downloader = new net::Downloader({downloadBase(m_settings.origins.project, files.version)}, m_settings.network, this);
    connect(m_downloader, &net::Downloader::finished, this, [this](net::RequestId, const net::Outcome &outcome) { onSums(outcome); });
    net::Request sums;
    sums.path = files.sums.name;
    sums.expectedSize = files.sums.size;
    sums.maxBytes = maxSumsBytes;
    m_downloader->enqueue(sums);
}

void Updater::onSums(const net::Outcome &answer)
{
    m_downloader->disconnect(this);
    if (answer.error == net::NetError::Cancelled) {
        Outcome outcome;
        outcome.end = Outcome::End::Cancelled;
        outcome.sentence = QStringLiteral("The update was stopped; this Tavern was not changed.");
        return end(outcome);
    }
    if (!answer.ok())
        return fail(answer.message.contains(QLatin1String("not allowed")) ? QStringLiteral("address") : QStringLiteral("network"),
                    QStringLiteral("downloading %1: %2: %3").arg(QLatin1String(sumsName), net::nameOf(answer.error), answer.message));
    const auto sum = sumFor(answer.body, m_files->image.name);
    if (!sum)
        return fail(QStringLiteral("checksum"), sum.error().message);
    m_expected = *sum;

    connect(m_downloader, &net::Downloader::finished, this, [this](net::RequestId, const net::Outcome &outcome) { onImage(outcome); });
    connect(m_downloader, &net::Downloader::progress, this, [this](net::RequestId, qint64 received, qint64 total) { onProgress(received, total); });
    m_sink = std::make_shared<ImageSink>(imagePath() + QStringLiteral(".part"));
    net::Request image;
    image.path = m_files->image.name;
    image.expectedSize = m_files->image.size;
    image.maxBytes = maxImageBytes;
    image.sink = m_sink;
    m_clock.start();
    m_windowStart = 0;
    m_windowBytes = 0;
    m_speed = 0;
    emit progress(0, m_files->image.size, 0);
    m_downloader->enqueue(image);
}

void Updater::onProgress(qint64 received, qint64 total)
{
    const qint64 now = m_clock.elapsed();
    const qint64 span = now - m_windowStart;
    if (span >= 1000) {
        m_speed = (received - m_windowBytes) * 1000 / span;
        if (span >= 3000) {
            m_windowStart = now;
            m_windowBytes = received;
        }
    }
    emit progress(received, total > 0 ? total : m_files->image.size, std::max<qint64>(0, m_speed));
}

void Updater::onImage(const net::Outcome &answer)
{
    if (answer.error == net::NetError::Cancelled) {
        Outcome outcome;
        outcome.end = Outcome::End::Cancelled;
        outcome.sentence = QStringLiteral("The update was stopped; this Tavern was not changed.");
        return end(outcome);
    }
    if (!answer.ok())
        return fail(answer.message.contains(QLatin1String("not allowed")) ? QStringLiteral("address")
                    : answer.error == net::NetError::FileError        ? QStringLiteral("io")
                                                                       : QStringLiteral("network"),
                    QStringLiteral("downloading %1: %2: %3").arg(m_files->image.name, net::nameOf(answer.error), answer.message));
    emit progress(m_files->image.size, m_files->image.size, m_speed);
    verify();
}

void Updater::verify()
{
    setStep(Step::Verifying);
    const QString part = imagePath() + QStringLiteral(".part");
    // The bytes on disk are the bytes hashed: the sink wrote and hashed
    // each piece once, and the file's size is the release's.
    if (!m_sink || !m_sink->done() || QFileInfo(part).size() != m_files->image.size)
        return fail(QStringLiteral("network"), QStringLiteral("%1 is not complete").arg(part));
    if (m_sink->digest() != m_expected)
        return fail(QStringLiteral("checksum"), QStringLiteral("%1 has SHA-256 %2, SHA256SUMS says %3")
                                                    .arg(m_files->image.name, QString::fromLatin1(m_sink->digest().toHex()),
                                                         QString::fromLatin1(m_expected.toHex())));
    if (!looksLikeAppImage(m_sink->head()))
        return fail(QStringLiteral("not-appimage"),
                    QStringLiteral("%1 does not start like an AppImage of type 2 (ELF, then 'AI' 2 at byte 8)").arg(m_files->image.name));
    // Proven: only now a name without ".part", and only now executable.
    const QString path = imagePath();
    if (::rename(QFile::encodeName(part).constData(), QFile::encodeName(path).constData()) != 0
        || ::chmod(QFile::encodeName(path).constData(), 0755) != 0 || !syncDirectory(m_work))
        return fail(QStringLiteral("io"), QStringLiteral("cannot make %1 ready: %2").arg(path, QString::fromLocal8Bit(std::strerror(errno))));
    m_sink.reset();
    if (m_mode == Mode::Beside)
        return placeBeside();
    install();
}

void Updater::install()
{
    setStep(Step::Installing);
    // The new Tavern installs itself, with an environment of its own: the
    // AppImage runtime sets APPIMAGE and APPDIR for the new file, and none
    // of this one's may reach it.
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    for (const char *name : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"})
        environment.remove(QString::fromLatin1(name));
    if (m_settings.running.extractAndRun)
        environment.insert(QStringLiteral("APPIMAGE_EXTRACT_AND_RUN"), QStringLiteral("1"));
    m_process = new QProcess(this);
    m_process->setProcessEnvironment(environment);
    m_process->setWorkingDirectory(m_work);
    m_process->setStandardInputFile(QProcess::nullDevice());
    connect(m_process, &QProcess::finished, this, &Updater::onInstalled);
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            fail(QStringLiteral("install"), QStringLiteral("could not start %1: %2").arg(imagePath(), m_process->errorString()));
    });
    QTimer::singleShot(m_settings.installTimeout, m_process, [this] {
        qCInfo(lcUpdate).noquote() << "the new Tavern's install takes too long; stopping it";
        m_process->kill();
    });
    qCInfo(lcUpdate).noquote() << "handing over to" << imagePath() << "self-install";
    m_process->start(imagePath(), {QStringLiteral("self-install"), QStringLiteral("--json")});
}

void Updater::onInstalled(int exitCode, QProcess::ExitStatus status)
{
    const QByteArray out = m_process->readAllStandardOutput();
    const QByteArray err = m_process->readAllStandardError();
    const QJsonObject result = lastJsonObject(out);
    if (status != QProcess::NormalExit || exitCode != 0 || !result.value(QLatin1String("ok")).toBool()) {
        const QJsonObject error = lastJsonObject(err);
        QString why = error.value(QLatin1String("error")).toString();
        if (why.isEmpty())
            why = status != QProcess::NormalExit ? QStringLiteral("it ended without finishing (stopped or crashed)")
                                                 : QString::fromUtf8(err.right(400)).trimmed();
        return fail(QStringLiteral("install"), QStringLiteral("%1 self-install: %2").arg(m_files->image.name, why));
    }
    // What counts is what is on disk now, not what the new file says.
    const selfinstall::Status after = selfinstall::inspect(m_settings.places, m_settings.running);
    if (after.copy != selfinstall::Status::Copy::Installed || after.copyVersion != m_files->version.text())
        return fail(QStringLiteral("install"), QStringLiteral("after the new Tavern's install, %1 holds %2")
                                                   .arg(after.copyPath, after.copyVersion.isEmpty() ? QStringLiteral("no recorded version")
                                                                                                    : QStringLiteral("version %1").arg(after.copyVersion)));
    Outcome outcome;
    outcome.end = Outcome::End::Updated;
    outcome.program = after.copyPath;
    outcome.sentence = QStringLiteral("Tavern is updated to %1.").arg(m_files->version.text());
    for (const QJsonValue &note : result.value(QLatin1String("notes")).toArray()) {
        // The downloaded file is removed with the work directory; its
        // install's note that it "can be deleted" would only confuse.
        if (!note.toString().contains(imagePath()))
            outcome.notes << note.toString();
    }
    end(outcome);
}

void Updater::placeBeside()
{
    setStep(Step::Installing);
    const QString directory = QFileInfo(m_settings.running.image).absolutePath();
    const QString target = directory + u'/' + m_files->image.name;
    const QString source = imagePath();
    Outcome outcome;
    outcome.end = Outcome::End::Updated;
    outcome.program = target;
    outcome.sentence = QStringLiteral("Tavern %1 is saved as %2, next to this file, which stays as it is.").arg(m_files->version.text(), target);
    if (QFileInfo::exists(target)) {
        // Already there from an earlier try, or from a download by hand:
        // used when it is the same file, never replaced when it is not.
        if (sha256OfFile(target) != m_expected)
            return fail(QStringLiteral("io"), QStringLiteral("%1 is there already and is not the release's file; it was left as it is").arg(target));
        ::chmod(QFile::encodeName(target).constData(), 0755);
        return end(outcome);
    }
    // A rename where the two directories share a file system; a copy under
    // a temporary name and a rename where they do not.
    if (::rename(QFile::encodeName(source).constData(), QFile::encodeName(target).constData()) != 0) {
        const QString part = target + QStringLiteral(".part");
        QFile::remove(part);
        if (errno != EXDEV || !QFile::copy(source, part) || sha256OfFile(part) != m_expected
            || ::chmod(QFile::encodeName(part).constData(), 0755) != 0
            || ::rename(QFile::encodeName(part).constData(), QFile::encodeName(target).constData()) != 0) {
            const QString why = QString::fromLocal8Bit(std::strerror(errno));
            QFile::remove(part);
            return fail(QStringLiteral("io"), QStringLiteral("cannot save %1: %2").arg(target, why));
        }
    }
    syncDirectory(directory);
    end(outcome);
}

} // namespace tavern::selfupdate
