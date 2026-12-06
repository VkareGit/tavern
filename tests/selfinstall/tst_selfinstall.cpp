// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of a Tavern AppImage installing and removing itself
// (src/selfinstall). Everything happens under throwaway home and XDG
// directories: a stand-in for the image (a file with a type 2 AppImage
// header, as tests/login makes one), a stand-in AppDir with icons, and a
// stand-in system data directory where a package's entry may be. Kills at
// every named point run this same program as a helper process
// (TAVERN_SELFINSTALL_HELPER), started by QProcess. The tavern program
// itself (TAVERN_BINARY) runs the commands with the variables an AppImage's
// runtime sets, its build directory standing in for the mounted image.

#include "appimageentry.h"
#include "installlock.h"
#include "places.h"
#include "selfinstall.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <optional>

#include <sys/stat.h>
#include <unistd.h>

using namespace tavern;
namespace si = tavern::selfinstall;

namespace {

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A stand-in image: the type 2 header, then bytes that tell versions apart.
QByteArray imageBytes(const QByteArray &tag)
{
    QByteArray bytes("\x7f" "ELF\x02\x01\x01\x00" "AI\x02", 11);
    bytes += QByteArray(53, '\0');
    for (int i = 0; i < 3000; ++i)
        bytes += tag;
    return bytes;
}

// Every file, link and directory below `root` (relative), with the bytes
// of files and the targets of links, for comparing trees.
QMap<QString, QByteArray> treeOf(const QString &root)
{
    QMap<QString, QByteArray> tree;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info(path);
        const QString relative = QDir(root).relativeFilePath(path);
        if (info.isSymLink())
            tree.insert(relative, "link:" + QFile::encodeName(info.symLinkTarget()));
        else if (info.isDir())
            tree.insert(relative, "dir");
        else
            tree.insert(relative, QCryptographicHash::hash(readFile(path), QCryptographicHash::Sha256).toHex());
    }
    return tree;
}

QString describe(const QMap<QString, QByteArray> &a, const QMap<QString, QByteArray> &b)
{
    QStringList lines;
    for (auto it = a.begin(); it != a.end(); ++it)
        if (!b.contains(it.key()) || b.value(it.key()) != it.value())
            lines << QStringLiteral("- %1").arg(it.key());
    for (auto it = b.begin(); it != b.end(); ++it)
        if (!a.contains(it.key()))
            lines << QStringLiteral("+ %1").arg(it.key());
    return lines.join(u'\n');
}

// One throwaway world: a home (with a path that needs quoting), its XDG
// directories, a system data directory, a downloads folder and an AppDir.
struct World {
    QTemporaryDir dir;
    QString root;
    si::Places places;
    QString appDir;
    QString downloads;

    explicit World(bool withBin = true)
    {
        root = dir.path();
        const QString home = root + QStringLiteral("/my home 'q' \"d\" $x \\b");
        places = si::Places::under(home);
        places.dataDirs = {root + QStringLiteral("/usr/share")};
        places.path = {places.commandDirectory(), QStringLiteral("/usr/bin")};
        QDir().mkpath(home);
        if (withBin)
            QDir().mkpath(places.commandDirectory());
        appDir = root + QStringLiteral("/appdir");
        for (const char *size : {"16x16", "48x48", "256x256"})
            writeFile(appDir + QStringLiteral("/usr/share/icons/hicolor/") + QLatin1String(size) + QStringLiteral("/apps/tavern.png"),
                      QByteArray("png ") + size);
        writeFile(appDir + QStringLiteral("/usr/share/icons/hicolor/scalable/apps/tavern.svg"), "<svg/>");
        // The image's own launcher entry, as the AppImage carries it.
        writeFile(appDir + QStringLiteral("/usr/share/applications/tavern.desktop"),
                  readFile(QStringLiteral(TAVERN_SOURCE_ROOT "/pkgbuild/tavern.desktop")));
        downloads = root + QStringLiteral("/Downloads with space");
        QDir().mkpath(downloads);
        // The game removal and the login entries read the XDG variables.
        qputenv("HOME", QFile::encodeName(home));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(places.configHome));
        qputenv("XDG_DATA_HOME", QFile::encodeName(places.dataHome));
        qputenv("XDG_STATE_HOME", QFile::encodeName(places.stateHome));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(places.cacheHome));
        qputenv("XDG_DATA_DIRS", QFile::encodeName(places.dataDirs.join(u':')));
    }

    QString image(const QByteArray &tag, const QString &name = QStringLiteral("Tavern-x86_64.AppImage"))
    {
        const QString path = downloads + u'/' + name;
        writeFile(path, imageBytes(tag));
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        return path;
    }

    si::Running running(const QString &image, const QString &version) const
    {
        si::Running r;
        r.image = QFileInfo(image).canonicalFilePath();
        r.appDir = appDir;
        r.version = version;
        return r;
    }

    QMap<QString, QByteArray> tree() const { return treeOf(places.home); }
};

constexpr char noBus[] = "unix:path=/nonexistent/tavern-test-no-bus";

si::Options quiet()
{
    si::Options options;
    options.refreshCaches = false;
    return options;
}

} // namespace

class SelfInstallTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // The real update-desktop-database and the session bus are never
        // reached: no caches refreshed, and a bus address where no bus is
        // (so nothing autolaunches one either).
        qputenv("DBUS_SESSION_BUS_ADDRESS", noBus);
        qunsetenv("DISPLAY");
    }

    // Install, status, the files as written, and removal back to the tree
    // as it was.
    void installStatusAndRemove()
    {
        World world;
        const auto before = world.tree();
        const QString image = world.image("A");
        const si::Running running = world.running(image, QStringLiteral("0.1.0"));

        si::Status status = si::inspect(world.places, running);
        QCOMPARE(status.kind, si::Status::Kind::OtherImage);
        QCOMPARE(status.copy, si::Status::Copy::None);
        QCOMPARE(status.offer, si::Status::Offer::Install);

        const si::Outcome outcome = si::install(world.places, running, quiet());
        QVERIFY2(outcome.ok, qPrintable(outcome.error));
        QVERIFY(outcome.leftAlone.isEmpty());
        const QString copy = world.places.copyPath();
        QCOMPARE(readFile(copy), readFile(image));
        QCOMPARE(QFileInfo(copy).permissions() & (QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther),
                 QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther);
        // Never inside the Tavern folder's places.
        QVERIFY(!copy.startsWith(world.places.dataHome + QStringLiteral("/tavern")));

        // The entry: Exec and TryExec name the copy, quoted by the Desktop
        // Entry Specification (the home's path has a space, quotes, $ and
        // a backslash).
        const QByteArray entry = readFile(world.places.desktopPath());
        QVERIFY(entry.contains("# Written by Tavern when it installed itself"));
        QVERIFY2(entry.contains("\nExec=" + login::desktopExecArgument(copy).toUtf8() + '\n'), entry.constData());
        QVERIFY(login::desktopExecArgument(copy).startsWith(u'"'));
        QVERIFY(entry.contains("\\\\b/.local/lib/tavern/Tavern.AppImage"));
        QVERIFY(entry.contains("\nIcon=tavern\n"));
        // The image's own keys, its translations among them; only Exec and
        // TryExec are the copy's.
        QVERIFY(entry.contains("\nGenericName[pl]="));
        QVERIFY(entry.contains("\nCategories=Game;CardGame;\n"));
        QVERIFY(!entry.contains("\nExec=tavern\n"));
        QCOMPARE(entry.count("\nExec="), 1);
        if (!QStandardPaths::findExecutable(QStringLiteral("desktop-file-validate")).isEmpty()) {
            QProcess validate;
            validate.start(QStringLiteral("desktop-file-validate"), {world.places.desktopPath()});
            QVERIFY(validate.waitForFinished());
            QVERIFY2(validate.exitCode() == 0 && validate.readAll().trimmed().isEmpty(), "desktop-file-validate complained");
        }
        // The icons from the image's own files.
        QCOMPARE(readFile(world.places.iconsRoot() + QStringLiteral("/48x48/apps/tavern.png")), QByteArray("png 48x48"));
        QCOMPARE(readFile(world.places.iconsRoot() + QStringLiteral("/scalable/apps/tavern.svg")), QByteArray("<svg/>"));
        // The login's files name the copy.
        const login::AppImageEntries loginEntries = login::inspectAppImageEntries(world.places.dataHome, copy, false);
        QCOMPARE(loginEntries.desktop, login::AppImageEntries::File::Current);
        QCOMPARE(loginEntries.service, login::AppImageEntries::File::Current);
        // The command.
        QCOMPARE(QFileInfo(world.places.commandPath()).symLinkTarget(), copy);

        status = si::inspect(world.places, running);
        QCOMPARE(status.copy, si::Status::Copy::Installed);
        QCOMPARE(status.copyVersion, QStringLiteral("0.1.0"));
        QVERIFY(status.entry);
        QCOMPARE(status.icons, 4);
        QVERIFY(status.loginEntries);
        QVERIFY(status.command);
        QVERIFY(status.commandOnPath);
        QCOMPARE(status.offer, si::Status::Offer::None);
        QVERIFY(status.changed.isEmpty());
        QVERIFY(status.packageEntry.isEmpty());

        // Installing again changes nothing.
        const si::Outcome again = si::install(world.places, running, quiet());
        QVERIFY(again.ok);
        QVERIFY2(again.changed.isEmpty(), qPrintable(again.changed.join(u' ')));

        // The installed copy runs: it is not offered anything.
        const si::Running fromCopy = world.running(copy, QStringLiteral("0.1.0"));
        QCOMPARE(si::inspect(world.places, fromCopy).kind, si::Status::Kind::InstalledCopy);
        QCOMPARE(si::inspect(world.places, fromCopy).offer, si::Status::Offer::None);

        // Removed from the copy itself, back to the tree as it was.
        const si::Outcome removed = si::uninstall(world.places, fromCopy, quiet());
        QVERIFY2(removed.ok, qPrintable(removed.error));
        QVERIFY(removed.leftAlone.isEmpty());
        const auto after = world.tree();
        QVERIFY2(after == before, qPrintable(describe(before, after)));
        QCOMPARE(si::inspect(world.places, running).copy, si::Status::Copy::None);
    }

    // A newer image replaces the copy and keeps everything else; an older
    // one is refused unless forced.
    void updateAndRefuseDowngrade()
    {
        World world;
        const si::Running older = world.running(world.image("A", QStringLiteral("old.AppImage")), QStringLiteral("0.1.0"));
        const si::Running newer = world.running(world.image("B", QStringLiteral("new.AppImage")), QStringLiteral("0.2.0"));
        QVERIFY(si::install(world.places, older, quiet()).ok);
        const QByteArray entry = readFile(world.places.desktopPath());

        si::Status status = si::inspect(world.places, newer);
        QCOMPARE(status.offer, si::Status::Offer::Update);
        QCOMPARE(status.copyVersion, QStringLiteral("0.1.0"));
        const si::Outcome updated = si::install(world.places, newer, quiet());
        QVERIFY2(updated.ok, qPrintable(updated.error));
        QCOMPARE(updated.changed, QStringList{world.places.copyPath()});
        QCOMPARE(readFile(world.places.copyPath()), imageBytes("B"));
        QCOMPARE(readFile(world.places.desktopPath()), entry);
        status = si::inspect(world.places, newer);
        QCOMPARE(status.copyVersion, QStringLiteral("0.2.0"));
        QCOMPARE(status.offer, si::Status::Offer::None);
        QCOMPARE(si::inspect(world.places, older).offer, si::Status::Offer::None);

        const si::Outcome refused = si::install(world.places, older, quiet());
        QVERIFY(!refused.ok);
        QCOMPARE(refused.kind, QStringLiteral("downgrade"));
        QCOMPARE(readFile(world.places.copyPath()), imageBytes("B"));

        si::Options force = quiet();
        force.force = true;
        QVERIFY(si::install(world.places, older, force).ok);
        QCOMPARE(readFile(world.places.copyPath()), imageBytes("A"));
        QCOMPARE(si::inspect(world.places, older).copyVersion, QStringLiteral("0.1.0"));
        // Removed after all of that: nothing of either is left.
        QVERIFY(si::uninstall(world.places, newer, quiet()).ok);
        QVERIFY(!QFileInfo::exists(world.places.copyPath()));
        QVERIFY(!QFileInfo::exists(world.places.manifestPath()));
    }

    // Files Tavern did not write, at each of its names, stay as they are.
    void foreignFilesAreLeftAlone()
    {
        World world;
        const si::Running running = world.running(world.image("A"), QStringLiteral("0.1.0"));
        const QString icon = world.places.iconsRoot() + QStringLiteral("/48x48/apps/tavern.png");
        const QString loginEntry = login::appImageDesktopPath(world.places.dataHome);
        QVERIFY(writeFile(world.places.copyPath(), "someone's program"));
        QVERIFY(writeFile(world.places.desktopPath(), "[Desktop Entry]\nType=Application\nName=Other\nExec=other\n"));
        QVERIFY(writeFile(icon, "someone's icon"));
        QVERIFY(writeFile(loginEntry, "[Desktop Entry]\nName=Other login\n"));
        QVERIFY(QFile::link(QStringLiteral("/usr/bin/true"), world.places.commandPath()));
        const auto before = world.tree();

        // The copy's place is taken: nothing at all is written.
        si::Outcome outcome = si::install(world.places, running, quiet());
        QVERIFY(!outcome.ok);
        QCOMPARE(outcome.kind, QStringLiteral("foreign-copy"));
        QVERIFY2(world.tree() == before, qPrintable(describe(before, world.tree())));

        // Without it, the rest is installed around the others' files.
        QVERIFY(QFile::remove(world.places.copyPath()));
        outcome = si::install(world.places, running, quiet());
        QVERIFY2(outcome.ok, qPrintable(outcome.error));
        for (const QString &path : {world.places.desktopPath(), icon, loginEntry, world.places.commandPath()})
            QVERIFY2(outcome.leftAlone.contains(path), qPrintable(path + u'\n' + outcome.leftAlone.join(u'\n')));
        QCOMPARE(readFile(world.places.desktopPath()), QByteArray("[Desktop Entry]\nType=Application\nName=Other\nExec=other\n"));
        QCOMPARE(readFile(icon), QByteArray("someone's icon"));
        QCOMPARE(readFile(loginEntry), QByteArray("[Desktop Entry]\nName=Other login\n"));
        QCOMPARE(QFileInfo(world.places.commandPath()).symLinkTarget(), QStringLiteral("/usr/bin/true"));
        const si::Status status = si::inspect(world.places, running);
        QVERIFY(!status.entry);
        QVERIFY(!status.command);
        QCOMPARE(status.commandFirstOnPath, world.places.commandPath());

        // Removal leaves them too.
        QVERIFY(si::uninstall(world.places, running, quiet()).ok);
        QCOMPARE(readFile(world.places.desktopPath()), QByteArray("[Desktop Entry]\nType=Application\nName=Other\nExec=other\n"));
        QCOMPARE(readFile(icon), QByteArray("someone's icon"));
        QCOMPARE(readFile(loginEntry), QByteArray("[Desktop Entry]\nName=Other login\n"));
        QCOMPARE(QFileInfo(world.places.commandPath()).symLinkTarget(), QStringLiteral("/usr/bin/true"));
        QVERIFY(!QFileInfo::exists(world.places.copyPath()));
    }

    // What was changed by hand after the install stays, and is named.
    void removalLeavesWhatWasChanged()
    {
        World world;
        const si::Running running = world.running(world.image("A"), QStringLiteral("0.1.0"));
        QVERIFY(si::install(world.places, running, quiet()).ok);
        const QString icon = world.places.iconsRoot() + QStringLiteral("/16x16/apps/tavern.png");
        QVERIFY(writeFile(world.places.desktopPath(), readFile(world.places.desktopPath()) + "NoDisplay=true\n"));
        QVERIFY(writeFile(icon, "my own drawing"));
        QVERIFY(QFile::remove(world.places.commandPath()));
        QVERIFY(writeFile(world.places.commandPath(), "#!/bin/sh\n"));
        si::Status status = si::inspect(world.places, running);
        QVERIFY(status.changed.contains(world.places.desktopPath()));
        QVERIFY(status.changed.contains(icon));

        const si::Outcome removed = si::uninstall(world.places, running, quiet());
        QVERIFY2(removed.ok, qPrintable(removed.error));
        for (const QString &path : {world.places.desktopPath(), icon, world.places.commandPath()})
            QVERIFY2(removed.leftAlone.contains(path), qPrintable(path));
        QVERIFY(readFile(world.places.desktopPath()).endsWith("NoDisplay=true\n"));
        QCOMPARE(readFile(icon), QByteArray("my own drawing"));
        QCOMPARE(readFile(world.places.commandPath()), QByteArray("#!/bin/sh\n"));
        QVERIFY(!QFileInfo::exists(world.places.copyPath()));
        QVERIFY(!QFileInfo::exists(world.places.iconsRoot() + QStringLiteral("/48x48/apps/tavern.png")));
        QVERIFY(!QFileInfo::exists(login::appImageDesktopPath(world.places.dataHome)));

        // A copy replaced by hand is not removed either.
        World other;
        const si::Running r = other.running(other.image("A"), QStringLiteral("0.1.0"));
        QVERIFY(si::install(other.places, r, quiet()).ok);
        QVERIFY(QFile::remove(other.places.copyPath()));
        QVERIFY(writeFile(other.places.copyPath(), "a newer one, from elsewhere"));
        QCOMPARE(si::inspect(other.places, r).copy, si::Status::Copy::Changed);
        QCOMPARE(si::install(other.places, r, quiet()).kind, QStringLiteral("foreign-copy"));
        const si::Outcome kept = si::uninstall(other.places, r, quiet());
        QVERIFY(kept.ok);
        QVERIFY(kept.leftAlone.contains(other.places.copyPath()));
        QCOMPARE(readFile(other.places.copyPath()), QByteArray("a newer one, from elsewhere"));
    }

    // A package's entries in the system data directory: hidden while the
    // copy is installed, never touched, and serving again after removal.
    void packageInstalledToo()
    {
        World world;
        const QString systemEntry = world.places.dataDirs.first() + QStringLiteral("/applications/tavern.desktop");
        const QString systemLogin = world.places.dataDirs.first() + QStringLiteral("/applications/local.tavern.Login.desktop");
        QVERIFY(writeFile(systemEntry, "[Desktop Entry]\nType=Application\nName=Tavern\nExec=tavern\n"));
        QVERIFY(writeFile(systemLogin, "[Desktop Entry]\nType=Application\nName=Tavern login\nExec=tavern login --callback %u\n"));
        const auto system = treeOf(world.places.dataDirs.first());
        const si::Running running = world.running(world.image("A"), QStringLiteral("0.1.0"));
        QCOMPARE(si::inspect(world.places, running).packageEntry, systemEntry);
        const si::Outcome outcome = si::install(world.places, running, quiet());
        QVERIFY(outcome.ok);
        QVERIFY(outcome.notes.join(u' ').contains(QStringLiteral("package")));
        // The user's entry has the same desktop file ID: it hides the
        // package's in every launcher (XDG data directory order).
        QVERIFY(login::desktopEntryExists(world.places.dataHome, {}, QStringLiteral("tavern.desktop")));
        QVERIFY(si::uninstall(world.places, running, quiet()).ok);
        QVERIFY(treeOf(world.places.dataDirs.first()) == system);
        QVERIFY(!QFileInfo::exists(world.places.desktopPath()));

        // Outside an AppImage both commands refuse in plain words: a
        // package's program lies below /usr, anything else was built from
        // the sources, and each says which.
        si::Running package;
        package.version = QStringLiteral("0.1.0");
        package.program = QStringLiteral("/usr/lib/tavern/tavern");
        const si::Outcome refused = si::install(world.places, package, quiet());
        QCOMPARE(refused.kind, QStringLiteral("not-appimage"));
        QVERIFY(refused.error.contains(QStringLiteral("installed by your system's packages")));
        QCOMPARE(si::uninstall(world.places, package, quiet()).kind, QStringLiteral("not-appimage"));
        QCOMPARE(si::inspect(world.places, package).kind, si::Status::Kind::Package);
        QCOMPARE(si::inspect(world.places, package).toJson().value("running").toObject().value("kind").toString(), QStringLiteral("package"));

        si::Running built = package;
        built.program = world.root + QStringLiteral("/src/tavern/build/tavern");
        const si::Outcome refusedBuild = si::install(world.places, built, quiet());
        QCOMPARE(refusedBuild.kind, QStringLiteral("not-appimage"));
        QVERIFY2(refusedBuild.error.contains(QStringLiteral("built from the sources")), qPrintable(refusedBuild.error));
        QVERIFY(!refusedBuild.error.contains(QStringLiteral("packages")));
        QCOMPARE(si::uninstall(world.places, built, quiet()).kind, QStringLiteral("not-appimage"));
        QCOMPARE(si::inspect(world.places, built).kind, si::Status::Kind::Source);
        QCOMPARE(si::inspect(world.places, built).toJson().value("running").toObject().value("kind").toString(), QStringLiteral("source"));
        QCOMPARE(si::inspect(world.places, built).offer, si::Status::Offer::None);
        QVERIFY(si::fromSystemPackage(QStringLiteral("/usr/bin/../lib/tavern/tavern")));
        QVERIFY(!si::fromSystemPackage(QStringLiteral("/usr")));
        QVERIFY(!si::fromSystemPackage(QStringLiteral("/usrlocal/tavern")));
        QVERIFY(!si::fromSystemPackage(QString()));
    }

    // Started without FUSE, by the variable or by the option
    // --appimage-extract-and-run (which leaves no variable): both the
    // self-install and the login's entries see it, through the one
    // decision (appimageentry.h runningExtractedAndRun), and the files one
    // writes are the files the other expects.
    void extractAndRunEitherWay_data()
    {
        QTest::addColumn<QString>("appDir");
        QTest::addColumn<bool>("variable");
        QTest::addColumn<int>("onFuse");
        QTest::addColumn<bool>("expected");
        const QString extracted = QStringLiteral("/tmp/appimage_extracted_87043c310f5f8965bb3d9c698e2f03ae");
        const QString mounted = QStringLiteral("/tmp/.mount_TavernAbC123");
        QTest::newRow("mounted") << mounted << false << 1 << false;
        QTest::newRow("the option") << extracted << false << 0 << true;
        QTest::newRow("the variable") << extracted << true << 0 << true;
        QTest::newRow("unpacked by hand, run with the variables") << QStringLiteral("/home/u/squashfs-root") << false << 0 << true;
        QTest::newRow("no statfs, the option") << extracted << false << -1 << true;
        QTest::newRow("no statfs, the variable") << QStringLiteral("/somewhere") << true << -1 << true;
        QTest::newRow("no statfs, mounted") << mounted << false << -1 << false;
    }
    void extractAndRunEitherWay()
    {
        QFETCH(QString, appDir);
        QFETCH(bool, variable);
        QFETCH(int, onFuse);
        QFETCH(bool, expected);
        const std::optional<bool> fuse = onFuse < 0 ? std::nullopt : std::optional<bool>(onFuse == 1);
        QCOMPARE(login::extractedAndRunFrom(QStringLiteral("/home/u/Tavern.AppImage"), appDir, variable, fuse), expected);
        // No image: never.
        QVERIFY(!login::extractedAndRunFrom(QString(), appDir, variable, fuse));
    }

    // The same with this process as the image's program: the stand-in
    // image as APPIMAGE and the build directory, which holds this test, as
    // APPDIR, a plain directory as the runtime's unpacked
    // appimage_extracted_* is. No variable: the option's case.
    void extractAndRunSeenFromTheProcess()
    {
        World world;
        const QString image = world.image("A");
        const auto restore = qScopeGuard([] {
            qunsetenv("APPIMAGE");
            qunsetenv("APPDIR");
            qunsetenv("APPIMAGE_EXTRACT_AND_RUN");
        });
        qputenv("APPIMAGE", QFile::encodeName(image));
        qputenv("APPDIR", TAVERN_BUILD_ROOT);
        qunsetenv("APPIMAGE_EXTRACT_AND_RUN");
        QCOMPARE(login::runningAppImage(), QFileInfo(image).canonicalFilePath());
        QCOMPARE(login::onFuse(QStringLiteral(TAVERN_BUILD_ROOT)), std::optional<bool>(false));
        QVERIFY(!login::onFuse(world.root + QStringLiteral("/not there")));
        QVERIFY(login::runningExtractedAndRun());
        si::Running running = si::Running::fromProcess();
        QVERIFY(running.extractAndRun);
        running.appDir = world.appDir;
        QVERIFY2(si::install(world.places, running, quiet()).ok, "install");
        QVERIFY(readFile(world.places.desktopPath()).contains("\nExec=env APPIMAGE_EXTRACT_AND_RUN=1 "));
        QVERIFY(readFile(login::appImageDesktopPath(world.places.dataHome)).contains("\nExec=env APPIMAGE_EXTRACT_AND_RUN=1 "));
        // What the login's button sees on the next start of the copy:
        // its own files, current, nothing to repair.
        const login::AppImageEntries entries
            = login::inspectAppImageEntries(world.places.dataHome, world.places.copyPath(), login::runningExtractedAndRun());
        QCOMPARE(entries.desktop, login::AppImageEntries::File::Current);
        QCOMPARE(entries.service, login::AppImageEntries::File::Current);
        QVERIFY(si::uninstall(world.places, running, quiet()).ok);

        // The variable alone says it too.
        qputenv("APPIMAGE_EXTRACT_AND_RUN", "1");
        QVERIFY(login::runningExtractedAndRun());

        // A FUSE mount, where this machine has one (the runtime's own
        // mounts are FUSE; so are the desktop portal's): statfs says so.
        QFile mounts(QStringLiteral("/proc/self/mounts"));
        QVERIFY(mounts.open(QIODevice::ReadOnly));
        for (const QByteArray &line : mounts.readAll().split('\n')) {
            const QList<QByteArray> fields = line.split(' ');
            if (fields.size() > 2 && (fields.at(2) == "fuse" || fields.at(2).startsWith("fuse."))) {
                const QString where = QString::fromUtf8(fields.at(1)).replace(QStringLiteral("\\040"), QStringLiteral(" "));
                if (login::onFuse(where) == std::optional<bool>(true)) {
                    QVERIFY(!login::extractedAndRunFrom(image, where, false, login::onFuse(where)));
                    return;
                }
            }
        }
        QSKIP("no FUSE mount on this machine to look at");
    }

    // No ~/.local/bin: no command, and the result says so.
    void noCommandDirectory()
    {
        World world(false);
        const si::Running running = world.running(world.image("A"), QStringLiteral("0.1.0"));
        const si::Outcome outcome = si::install(world.places, running, quiet());
        QVERIFY(outcome.ok);
        QVERIFY(!QFileInfo::exists(world.places.commandDirectory()));
        QVERIFY(!outcome.status.command);
        QVERIFY(!outcome.toJson().value("status").toObject().value("command").toObject().value("ours").toBool());
    }

    // --remove-game: the Tavern folder's own entries, the folder when it is
    // left empty, and the settings, state and cache; the person's files
    // stay. Not while the game's lock is held.
    void removeTheGameToo()
    {
        World world;
        const si::Running running = world.running(world.image("A"), QStringLiteral("0.1.0"));
        const QString folder = world.places.home + QStringLiteral("/Games/Tavern");
        QVERIFY(QDir().mkpath(folder));
        const QString id = locations::newId();
        QCOMPARE(locations::writeMarker(folder, {}, id), QString());
        QVERIFY(writeFile(folder + QStringLiteral("/hearthstone/Bin/game.bin"), "game"));
        QVERIFY(writeFile(folder + QStringLiteral("/store/.tavern-store"), "{}"));
        QVERIFY(writeFile(folder + QStringLiteral("/game-home/save.txt"), "save"));
        // The logs Tavern keeps, its log.config and its login record.
        QVERIFY(writeFile(folder + QStringLiteral("/game-home/.local/state/tavern/player-20261206-175117-000.log"), "log"));
        QVERIFY(writeFile(folder + QStringLiteral("/game-home/Library/Preferences/Blizzard/Hearthstone/log.config"),
                          "[GameNetLogger]\nLogLevel=1\nFilePrinting=true\nConsolePrinting=false\nScreenPrinting=false\n"));
        QVERIFY(writeFile(world.places.stateHome + QStringLiteral("/tavern/game-login.json"), R"({"format": 1, "lastGame": "refused"})"));
        QVERIFY(writeFile(folder + QStringLiteral("/my notes.txt"), "mine"));
        QVERIFY(writeFile(world.places.configHome + QStringLiteral("/tavern/settings.json"),
                          QJsonDocument(QJsonObject{{"tavernFolder", folder}, {"tavernFolderId", id}}).toJson()));
        QVERIFY(writeFile(world.places.cacheHome + QStringLiteral("/tavern/x"), "cache"));
        QVERIFY(writeFile(world.places.cacheHome + QStringLiteral("/other/y"), "not Tavern's"));
        QVERIFY(si::install(world.places, running, quiet()).ok);

        {
            auto lock = launch::InstallLock::acquire(folder + QStringLiteral("/hearthstone"), launch::LockPurpose::Play, QStringLiteral("test"));
            QVERIFY(lock.ok());
            si::Options options = quiet();
            options.removeGame = true;
            const auto before = world.tree();
            const si::Outcome refused = si::uninstall(world.places, running, options);
            QVERIFY(!refused.ok);
            QCOMPARE(refused.kind, QStringLiteral("busy"));
            QVERIFY2(world.tree() == before, qPrintable(describe(before, world.tree())));
        }

        si::Options options = quiet();
        options.removeGame = true;
        const si::Outcome removed = si::uninstall(world.places, running, options);
        QVERIFY2(removed.ok, qPrintable(removed.error));
        QCOMPARE(QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{QStringLiteral("my notes.txt")});
        QVERIFY(removed.leftAlone.contains(folder + QStringLiteral("/my notes.txt")));
        for (const QString &gone : {world.places.configHome, world.places.cacheHome, world.places.stateHome})
            QVERIFY2(!QFileInfo::exists(gone + QStringLiteral("/tavern")), qPrintable(gone));
        QCOMPARE(readFile(world.places.cacheHome + QStringLiteral("/other/y")), QByteArray("not Tavern's"));
        QVERIFY(!QFileInfo::exists(world.places.copyPath()));

        // A folder with nothing of the person's goes as a whole.
        World clean;
        const si::Running r = clean.running(clean.image("A"), QStringLiteral("0.1.0"));
        const QString folder2 = clean.places.dataHome + QStringLiteral("/tavern");
        QVERIFY(QDir().mkpath(folder2));
        const QString id2 = locations::newId();
        QCOMPARE(locations::writeMarker(folder2, {}, id2), QString());
        QVERIFY(writeFile(folder2 + QStringLiteral("/hearthstone/x"), "game"));
        QVERIFY(writeFile(clean.places.configHome + QStringLiteral("/tavern/settings.json"),
                          QJsonDocument(QJsonObject{{"tavernFolder", folder2}, {"tavernFolderId", id2}}).toJson()));
        const auto before = clean.tree();
        QVERIFY(si::install(clean.places, r, quiet()).ok);
        QVERIFY(si::uninstall(clean.places, r, options).ok);
        QVERIFY(!QFileInfo::exists(folder2));
        QVERIFY(!QFileInfo::exists(clean.places.configHome + QStringLiteral("/tavern")));
        // Only what was there before Tavern, less Tavern's own.
        const auto after = clean.tree();
        for (auto it = after.cbegin(); it != after.cend(); ++it)
            QVERIFY2(before.contains(it.key()), qPrintable(it.key()));
    }

    // The login entry follows the installed copy while another image runs.
    void loginNamesTheInstalledCopy()
    {
        World world;
        const QString downloaded = QFileInfo(world.image("B")).canonicalFilePath();
        QCOMPARE(login::loginAppImageFrom(downloaded, world.places.copyPath()), downloaded);
        QVERIFY(si::install(world.places, world.running(world.image("A", QStringLiteral("a.AppImage")), QStringLiteral("0.1.0")), quiet()).ok);
        const QString copy = QFileInfo(world.places.copyPath()).canonicalFilePath();
        QCOMPARE(login::loginAppImageFrom(downloaded, world.places.copyPath()), copy);
        QCOMPARE(login::loginAppImageFrom(copy, world.places.copyPath()), copy);
        QCOMPARE(login::loginAppImageFrom({}, world.places.copyPath()), QString());
        QCOMPARE(login::installedAppImagePath(world.places.home), world.places.copyPath());
    }

    void versions()
    {
        QVERIFY(si::compareVersions("0.2.0", "0.10.0") < 0);
        QVERIFY(si::compareVersions("1.0.0", "0.99.99") > 0);
        QCOMPARE(si::compareVersions("0.1.0", "0.1.0"), 0);
        QCOMPARE(si::compareVersions("0.1", "0.2.0"), 0);
        QVERIFY(!si::isVersion("01.2.3"));
        QVERIFY(si::isVersion("10.2.3"));
    }

    // A kill at every named point, in a fresh install, an update and a
    // removal (with and without the game): every file is as it was or as
    // it is meant to be, and running the same thing again finishes.
    void killAtEachPoint_data()
    {
        QTest::addColumn<QString>("scenario");
        QTest::addColumn<QString>("point");
        for (const char *point : {"self-install-recorded", "self-install-copied", "self-install-icon", "self-install-icon:3",
                                  "self-install-entry", "self-install-login", "self-install-command", "self-install-done"}) {
            QTest::newRow(qPrintable(QStringLiteral("fresh %1").arg(QLatin1String(point)))) << "fresh" << point;
            QTest::newRow(qPrintable(QStringLiteral("update %1").arg(QLatin1String(point)))) << "update" << point;
        }
        for (const char *point : {"self-uninstall-recorded", "self-uninstall-entry", "self-uninstall-icon", "self-uninstall-icon:2",
                                  "self-uninstall-login", "self-uninstall-command", "self-uninstall-copy", "self-uninstall-done"})
            QTest::newRow(qPrintable(QStringLiteral("remove %1").arg(QLatin1String(point)))) << "remove" << point;
        for (const char *point : {"self-uninstall-game", "self-uninstall-game:2", "self-uninstall-game:3", "self-uninstall-settings", "self-uninstall-settings:2",
                                  "self-uninstall-done"})
            QTest::newRow(qPrintable(QStringLiteral("remove-game %1").arg(QLatin1String(point)))) << "remove-game" << point;
    }

    void killAtEachPoint()
    {
        QFETCH(QString, scenario);
        QFETCH(QString, point);
        World world;
        const QString imageA = world.image("A", QStringLiteral("a.AppImage"));
        const QString imageB = world.image("B", QStringLiteral("b.AppImage"));
        const auto empty = world.tree();
        QString folder;
        if (scenario == QLatin1String("remove-game")) {
            folder = world.places.home + QStringLiteral("/Tavern");
            QVERIFY(QDir().mkpath(folder));
            const QString id = locations::newId();
            QCOMPARE(locations::writeMarker(folder, {}, id), QString());
            QVERIFY(writeFile(folder + QStringLiteral("/hearthstone/a"), "game"));
            QVERIFY(writeFile(folder + QStringLiteral("/game-home/b"), "home"));
            QVERIFY(writeFile(world.places.configHome + QStringLiteral("/tavern/settings.json"),
                              QJsonDocument(QJsonObject{{"tavernFolder", folder}, {"tavernFolderId", id}}).toJson()));
            QVERIFY(writeFile(world.places.cacheHome + QStringLiteral("/tavern/c"), "cache"));
        }
        const auto helper = [&](const QString &action, const QString &image, const QString &version, const QString &crashAt) {
            QProcess process;
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            environment.insert("TAVERN_SELFINSTALL_HELPER", action);
            environment.insert("TAVERN_TEST_HOME", world.places.home);
            environment.insert("TAVERN_TEST_DATA_DIRS", world.places.dataDirs.join(u':'));
            environment.insert("TAVERN_TEST_IMAGE", QFileInfo(image).canonicalFilePath());
            environment.insert("TAVERN_TEST_APPDIR", world.appDir);
            environment.insert("TAVERN_TEST_VERSION", version);
            if (crashAt.isEmpty())
                environment.remove("TAVERN_CRASH_AT");
            else
                environment.insert("TAVERN_CRASH_AT", crashAt);
            process.setProcessEnvironment(environment);
            process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
            process.start(QCoreApplication::applicationFilePath(), {});
            process.waitForFinished(60000);
            return std::pair{process.exitStatus() == QProcess::CrashExit, process.exitCode()};
        };

        if (scenario == QLatin1String("fresh") || scenario == QLatin1String("update")) {
            if (scenario == QLatin1String("update"))
                QCOMPARE(helper("install", imageA, "0.1.0", {}).second, 0);
            const auto start = world.tree();
            QVERIFY(helper("install", imageB, "0.2.0", point).first);
            // Each file as it was or as it is meant to be.
            const QByteArray copy = readFile(world.places.copyPath());
            QVERIFY(!QFileInfo::exists(world.places.copyPath()) || copy == imageBytes("B")
                    || (scenario == QLatin1String("update") && copy == imageBytes("A")));
            QVERIFY(!QFileInfo::exists(world.places.copyPath() + QStringLiteral(".tavern-part")) || point == QLatin1String("self-install-recorded"));
            for (auto it = start.cbegin(); it != start.cend(); ++it)
                if (!it.key().contains(QStringLiteral(".local/state")))
                    QVERIFY2(world.tree().value(it.key()) == it.value() || it.key().endsWith(QStringLiteral("Tavern.AppImage")),
                             qPrintable(it.key()));
            // A removal now would know what to remove.
            QCOMPARE(helper("status", imageB, "0.2.0", {}).second, 0);
            // Run again: it finishes.
            QCOMPARE(helper("install", imageB, "0.2.0", {}).second, 0);
            const si::Status status = si::inspect(world.places, world.running(imageB, QStringLiteral("0.2.0")));
            QCOMPARE(status.copy, si::Status::Copy::Installed);
            QCOMPARE(status.copyVersion, QStringLiteral("0.2.0"));
            QCOMPARE(readFile(world.places.copyPath()), imageBytes("B"));
            QVERIFY(status.entry && status.command && status.loginEntries);
            QCOMPARE(status.icons, 4);
            // And a removal leaves the tree as it was before any install.
            QCOMPARE(helper("uninstall", imageB, "0.2.0", {}).second, 0);
            QVERIFY2(world.tree() == empty, qPrintable(describe(empty, world.tree())));
            return;
        }
        // Removals.
        QCOMPARE(helper("install", imageA, "0.1.0", {}).second, 0);
        const auto installed = world.tree();
        const QString action = scenario == QLatin1String("remove-game") ? QStringLiteral("uninstall-game") : QStringLiteral("uninstall");
        QVERIFY(helper(action, imageA, "0.1.0", point).first);
        // Every file is still as installed, or gone; beside the game only
        // the lock the killed removal held (src/launch/installlock.h), which
        // the next run takes over.
        const auto now = world.tree();
        for (auto it = now.cbegin(); it != now.cend(); ++it)
            if (!it.key().endsWith(QStringLiteral("self-install.json")) && !it.key().contains(QStringLiteral("/.hearthstone.tavern")))
                QVERIFY2(installed.value(it.key()) == it.value(), qPrintable(it.key()));
        QCOMPARE(helper(action, imageA, "0.1.0", {}).second, 0);
        if (scenario == QLatin1String("remove"))
            QVERIFY2(world.tree() == empty, qPrintable(describe(empty, world.tree())));
        else
            QVERIFY(!QFileInfo::exists(folder) && !QFileInfo::exists(world.places.copyPath())
                    && !QFileInfo::exists(world.places.configHome + QStringLiteral("/tavern")));
    }

    // The tavern program itself: outside an AppImage it refuses; with the
    // runtime's variables (its build directory as the mounted image, a
    // stand-in file as the image) it installs, says so and removes again.
    void theCommands()
    {
        World world;
        const QString image = world.image("A");
        QProcessEnvironment environment;
        environment.insert("PATH", world.places.commandDirectory() + QStringLiteral(":/usr/bin:/bin"));
        environment.insert("HOME", world.places.home);
        environment.insert("XDG_DATA_DIRS", world.places.dataDirs.join(u':'));
        environment.insert("DBUS_SESSION_BUS_ADDRESS", QString::fromLatin1(noBus));
        const auto run = [&](const QStringList &arguments, const QProcessEnvironment &env) {
            QProcess process;
            process.setProcessEnvironment(env);
            process.start(QStringLiteral(TAVERN_BINARY), arguments);
            process.waitForFinished(60000);
            return std::pair{process.exitCode(), QJsonDocument::fromJson(arguments.contains("--json") && process.exitCode() != 0
                                                                              ? process.readAllStandardError()
                                                                              : process.readAllStandardOutput())
                                                     .object()};
        };
        // Run from its build directory: a build of the sources, which says
        // so (not "installed by your system's packages").
        auto [code, json] = run({"self-status", "--json"}, environment);
        QCOMPARE(code, 0);
        QCOMPARE(json.value("running").toObject().value("kind").toString(), QStringLiteral("source"));
        std::tie(code, json) = run({"self-install", "--json"}, environment);
        QCOMPARE(code, 1);
        QCOMPARE(json.value("kind").toString(), QStringLiteral("not-appimage"));
        QVERIFY2(json.value("error").toString().contains(QStringLiteral("built from the sources")), qPrintable(json.value("error").toString()));
        std::tie(code, json) = run({"self-uninstall", "--keep-game", "--remove-game", "--json"}, environment);
        QCOMPARE(json.value("kind").toString(), QStringLiteral("usage"));

        QProcessEnvironment fromImage = environment;
        fromImage.insert("APPIMAGE", image);
        fromImage.insert("APPDIR", QStringLiteral(TAVERN_BUILD_ROOT));
        std::tie(code, json) = run({"self-install", "--json"}, fromImage);
        QCOMPARE(code, 0);
        QCOMPARE(json.value("status").toObject().value("installed").toObject().value("state").toString(), QStringLiteral("installed"));
        QCOMPARE(readFile(world.places.copyPath()), readFile(image));
        QVERIFY(json.value("status").toObject().value("command").toObject().value("onPath").toBool());
        std::tie(code, json) = run({"self-status", "--json"}, fromImage);
        QCOMPARE(json.value("running").toObject().value("kind").toString(), QStringLiteral("appimage"));
        QCOMPARE(json.value("offer").toString(), QStringLiteral("none"));
        std::tie(code, json) = run({"self-uninstall", "--json"}, fromImage);
        QCOMPARE(code, 0);
        QVERIFY(!QFileInfo::exists(world.places.copyPath()));
    }
};

// The helper for the kills: one install, removal or status in a process
// of its own, with TAVERN_CRASH_AT honoured.
static int runHelper(const QString &action)
{
    si::Places places = si::Places::under(qEnvironmentVariable("TAVERN_TEST_HOME"));
    places.dataDirs = qEnvironmentVariable("TAVERN_TEST_DATA_DIRS").split(u':', Qt::SkipEmptyParts);
    places.path = {places.commandDirectory()};
    qputenv("HOME", QFile::encodeName(places.home));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(places.configHome));
    qputenv("XDG_DATA_HOME", QFile::encodeName(places.dataHome));
    qputenv("XDG_STATE_HOME", QFile::encodeName(places.stateHome));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(places.cacheHome));
    qputenv("DBUS_SESSION_BUS_ADDRESS", noBus);
    qunsetenv("DISPLAY");
    si::Running running;
    running.image = qEnvironmentVariable("TAVERN_TEST_IMAGE");
    running.appDir = qEnvironmentVariable("TAVERN_TEST_APPDIR");
    running.version = qEnvironmentVariable("TAVERN_TEST_VERSION");
    si::Options options;
    options.refreshCaches = false;
    options.killPoint = si::crashInjection();
    options.removeGame = action == QLatin1String("uninstall-game");
    if (action == QLatin1String("status"))
        return si::inspect(places, running).copy == si::Status::Copy::None ? 3 : 0;
    const si::Outcome outcome = action == QLatin1String("install") ? si::install(places, running, options) : si::uninstall(places, running, options);
    if (!outcome.ok)
        fprintf(stderr, "helper: %s\n", qPrintable(outcome.error));
    return outcome.ok ? 0 : 1;
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    const QString helper = qEnvironmentVariable("TAVERN_SELFINSTALL_HELPER");
    if (!helper.isEmpty())
        return runHelper(helper);
    SelfInstallTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_selfinstall.moc"
