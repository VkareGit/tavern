// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the game area: the login token (task 34, card doc-7) and
// client.config with the game's own home (task 31, card doc-8, doc-4).
//
// Evidence from outside this code: the token vectors come from
// tools/token_vector.py (tests/game/token-vectors.json, regenerated and
// compared by tests/game/run), a few keys were measured by the card under
// the game's own Mono, and client.config is compared with the reference
// install's file. Every name and token is fictitious.

#include "clientconfig.h"
#include "gamehome.h"
#include "gameprofile.h"
#include "logincallback.h"
#include "secret.h"
#include "tokencipher.h"
#include "tokenfile.h"
#include "tokenplace.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <openssl/evp.h>

#include <chrono>
#include <concepts>
#include <future>
#include <memory>
#include <thread>
#include <ostream>
#include <type_traits>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace tavern::game;

Q_DECLARE_METATYPE(tavern::game::GameError)

// --- The token cannot be printed or converted by accident ----------------

template <typename T>
concept PrintableWithQDebug = requires(QDebug debug, const T &value) { debug << value; };
template <typename T>
concept PrintableWithOstream = requires(std::ostream &stream, const T &value) { stream << value; };

static_assert(!PrintableWithQDebug<LoginToken>);
static_assert(!PrintableWithQDebug<SecretBytes>);
static_assert(!PrintableWithOstream<LoginToken>);
static_assert(!PrintableWithOstream<SecretBytes>);
static_assert(!std::is_convertible_v<const LoginToken &, QString>);
static_assert(!std::is_constructible_v<QString, const LoginToken &>);
static_assert(!std::is_constructible_v<QByteArray, const LoginToken &>);
static_assert(!std::is_constructible_v<QByteArrayView, const LoginToken &>);
static_assert(!std::is_convertible_v<const LoginToken &, bool>);
static_assert(!std::is_convertible_v<const SecretBytes &, QString>);
static_assert(!std::is_copy_constructible_v<LoginToken>);
static_assert(!std::is_copy_constructible_v<SecretBytes>);
// Only tokenFromCallback() makes one.
static_assert(!std::is_default_constructible_v<LoginToken>);
static_assert(!std::is_constructible_v<LoginToken, SecretBytes>);

namespace {

// Every Qt message any code prints while the tests run, so the last test can
// check that none of them holds a token.
QMutex capturedMutex;
QStringList captured;
QtMessageHandler previousHandler = nullptr;

void captureMessages(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    {
        QMutexLocker lock(&capturedMutex);
        captured.append(message);
    }
    if (previousHandler)
        previousHandler(type, context, message);
}

QString sourcePath(const char *relative)
{
    return QStringLiteral(TAVERN_SOURCE_ROOT) + QLatin1Char('/') + QLatin1StringView(relative);
}

QByteArray hex(std::span<const unsigned char> bytes)
{
    return QByteArray(reinterpret_cast<const char *>(bytes.data()), static_cast<qsizetype>(bytes.size())).toHex();
}

QByteArray callbackFor(const QString &token)
{
    return "blizzard-hearthstone://localhost:0/?accountId=17&ST=" + QUrl::toPercentEncoding(token) +
           "&flow_type=hard_account_login";
}

GameUser userNamed(const QString &name)
{
    auto user = gameUserFrom(name.toUtf8(), std::nullopt);
    if (!user)
        qFatal("test user name refused");
    return std::move(user).value();
}

GameProfile profileFor(const QString &gameDirectory, const QString &homeRoot, const QString &userName)
{
    auto profile = makeGameProfile(gameDirectory, homeRoot, userNamed(userName));
    if (!profile)
        qFatal("test profile refused");
    return std::move(profile).value();
}

QByteArray readAll(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

bool writeRaw(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

mode_t modeOf(const QString &path)
{
    struct stat info {};
    if (::lstat(QFile::encodeName(path).constData(), &info) != 0)
        return 07777;
    return info.st_mode & 07777;
}

bool isSymlink(const QString &path)
{
    struct stat info {};
    return ::lstat(QFile::encodeName(path).constData(), &info) == 0 && S_ISLNK(info.st_mode);
}

// A game directory "hs" inside a temporary directory of its own, so the
// token kept beside it (tokenplace.h, <root>/.hs.tavern-token) goes away
// with the test.
struct GameDir {
    QTemporaryDir root;
    QString path;
    GameDir() : path(root.filePath(QStringLiteral("hs"))) { QDir().mkpath(path); }
    QString store() const { return tokenStorePath(path); }
};

// Decryption exists only here, for the round trip: Tavern never reads the
// token back.
QString decrypt(const QByteArray &file, QStringView userName)
{
    const auto key = tokenKey(userName);
    if (!key)
        return {};
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(EVP_CIPHER_CTX_new(),
                                                                            &EVP_CIPHER_CTX_free);
    const unsigned char iv[16] = {};
    QByteArray out(file.size() + 16, '\0');
    int written = 0;
    int last = 0;
    if (EVP_DecryptInit_ex(context.get(), EVP_aes_128_cbc(), nullptr, key->bytes().data(), iv) != 1 ||
        EVP_DecryptUpdate(context.get(), reinterpret_cast<unsigned char *>(out.data()), &written,
                          reinterpret_cast<const unsigned char *>(file.constData()), static_cast<int>(file.size())) !=
            1 ||
        EVP_DecryptFinal_ex(context.get(), reinterpret_cast<unsigned char *>(out.data()) + written, &last) != 1)
        return QStringLiteral("<decryption failed>");
    out.resize(written + last);
    return QString::fromUtf8(out);
}

QJsonArray vectors(const char *group)
{
    QFile file(sourcePath("tests/game/token-vectors.json"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object().value(QLatin1StringView(group)).toArray();
}

// The four lines of reference/game/client.config, for when the reference
// copy (not in git) is absent; the test compares with the real file when it
// is there.
const QByteArray referenceClientConfig = "Aurora.ClientCheck=false\n"
                                         "Aurora.Env.Override=1\n"
                                         "Aurora.Env=eu.actual.battle.net\n"
                                         "Localization.Locale=enUS\n";

// Restores the umask on every exit path of a test.
class UmaskScope {
public:
    explicit UmaskScope(mode_t mask) : m_previous(::umask(mask)) {}
    ~UmaskScope() { ::umask(m_previous); }

private:
    mode_t m_previous;
};

} // namespace

class TestGame : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    // Task 34: the token.
    void tokenVectors_data();
    void tokenVectors();
    void keysMeasuredUnderMono();
    void callbackAccepted_data();
    void callbackAccepted();
    void callbackRefused_data();
    void callbackRefused();
    void gameUserResolution();
    void tokenFileModeAndAtomicity();
    void tokenFileReplacesSymlink();
    void tokenFileFailureKeepsOldFile();
    void accountChangeReplacesFile();
    void logoutAndPresence();
    // Task 74 (second review R5, R6, R19, R23).
    void adoptionTakesOnlyThisUsersToken();
    void adoptionNeverReplacesANewerLogin();
    void loginAndAdoptionKeepOneOrder();
    void logoutAndLoginKeepOneOrder();
    void logoutRefusesAForeignLink();
    void logoutRemovesTokensOfTheEarlierLimit();
    void savedLoginDecryptsWhatItReports();
    // Task 77 (third review T13, T19; second review R19, the rest).
    void adoptionAndLoginRecogniseTheFileBesideTheGame();
    void aLoginThatWaitedForAMovedFolderChangesNothing();
    void aLogoutThatStopsHalfWaySaysWhatWent();
    void longestTokenFitsTheStandIn();
    void noTokenInAnyEmittedString();

    // Task 31: client.config and the game's home.
    void clientConfigMatchesReference();
    void clientConfigRegions();
    void clientConfigRefusesUnknownValues();
    void clientConfigKeepsUserEntries();
    void clientConfigWriteIsAtomicAndReplacesSymlink();
    void gameHomeLayout();
    void gameLaunchEnvironment();
    void launchAndTokenAgreeOnUser();
    void graphicsQualityDefault_data();
    void graphicsQualityDefault();
    void graphicsQualityFile();
};

void TestGame::initTestCase()
{
    previousHandler = qInstallMessageHandler(captureMessages);
    QVERIFY2(!vectors("printed_by_token_vector_py").isEmpty(), "tests/game/token-vectors.json is missing");
}

void TestGame::cleanupTestCase()
{
    qInstallMessageHandler(previousHandler);
    QMutexLocker lock(&capturedMutex);
    for (const char *group : {"printed_by_token_vector_py", "edge_cases"}) {
        for (const auto &entry : vectors(group)) {
            const QString token = entry.toObject().value(QLatin1StringView("token")).toString();
            for (const QString &message : std::as_const(captured))
                QVERIFY2(!message.contains(token), "a Qt message printed a test token");
        }
    }
}

// --- Task 34 ------------------------------------------------------------

void TestGame::tokenVectors_data()
{
    QTest::addColumn<QString>("user");
    QTest::addColumn<QString>("token");
    QTest::addColumn<QByteArray>("password");
    QTest::addColumn<QByteArray>("key");
    QTest::addColumn<QByteArray>("file");

    for (const char *group : {"printed_by_token_vector_py", "edge_cases"}) {
        const QJsonArray entries = vectors(group);
        QVERIFY(!entries.isEmpty());
        int index = 0;
        for (const auto &value : entries) {
            const QJsonObject entry = value.toObject();
            const QString label = entry.contains(QLatin1StringView("case"))
                                      ? entry.value(QLatin1StringView("case")).toString()
                                      : QStringLiteral("printed vector %1").arg(++index);
            QTest::newRow(qPrintable(label))
                << entry.value(QLatin1StringView("username")).toString()
                << entry.value(QLatin1StringView("token")).toString()
                << entry.value(QLatin1StringView("password_hex")).toString().toLatin1()
                << entry.value(QLatin1StringView("key_hex")).toString().toLatin1()
                << entry.value(QLatin1StringView("ciphertext_hex")).toString().toLatin1();
        }
    }
}

void TestGame::tokenVectors()
{
    QFETCH(QString, user);
    QFETCH(QString, token);
    QFETCH(QByteArray, password);
    QFETCH(QByteArray, key);
    QFETCH(QByteArray, file);

    QCOMPARE(hex(tokenPassword(user).bytes()), password);
    const auto derived = tokenKey(user);
    QVERIFY(derived.ok());
    QCOMPARE(hex(derived->bytes()), key);

    // Through the real entry point: the token comes out of a callback.
    auto parsed = tokenFromCallback(callbackFor(token));
    QVERIFY(parsed.ok());
    QCOMPARE(QString::fromUtf8(reinterpret_cast<const char *>(parsed->utf8ForEncryption().data()),
                               static_cast<qsizetype>(parsed->size())),
             token);
    const auto encrypted = encryptToken(parsed.value(), user);
    QVERIFY(encrypted.ok());
    QCOMPARE(hex(encrypted->bytes()), file);

    // And on disk: the file is exactly those bytes and decrypts back.
    GameDir game;
    QTemporaryDir home;
    const GameProfile profile = profileFor(game.path, home.path(), user);
    QVERIFY(writeTokenFile(profile, parsed.value()).ok());
    const QByteArray onDisk = readAll(tokenFilePath(game.path));
    QCOMPARE(onDisk.toHex(), file);
    QCOMPARE(decrypt(onDisk, user), token);
}

void TestGame::keysMeasuredUnderMono()
{
    // Values card doc-7 measured by running the game's own GetEncryptionKey
    // and EncryptStringToBytes under its Mono (checks 3 and 6), independent
    // of the Python script.
    const struct {
        const char *user;
        const char *key;
    } measured[] = {
        {"fixture-11", "06211705bcdbffaa3996eb36ac446bdc"},
        {"Józef-Łódź-fikcja-11", "e1ba0a9ee462e3d13c576cda17b8ccdb"},
        {"zażółć", "ddfc0e8c480211f28235f1f88aa9dd85"},
        {"somebody", "b9a849289a0f330fd0ca7e40889bbaaf"},
        {"", "fc7367b436f448c9bcc52e02536651a8"},
        {"fikcja-😀-x", "a3ffd7cd760f28506c02c22e2284fc93"},
    };
    for (const auto &entry : measured) {
        const auto key = tokenKey(QString::fromUtf8(entry.user));
        QVERIFY(key.ok());
        QCOMPARE(hex(key->bytes()), QByteArray(entry.key));
    }
    QCOMPARE(hex(tokenPassword(QStringLiteral("Józef-Łódź-fikcja-11")).bytes()),
             QByteArray("82858ecb2ab86f0d9680223270abff29"));

    auto token = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-FIXTURE-ONLY-00000000")));
    QVERIFY(token.ok());
    const auto file = encryptToken(token.value(), QStringLiteral("fixture-11"));
    QVERIFY(file.ok());
    QCOMPARE(hex(file->bytes()), QByteArray("4d3fe3f1d8c8347ba34988de4bfe06f86fb0748cb4d24557297fc21e1d87755f"
                                            "f7719ce1bd8a2f55a5beb3aadd382a55"));
    auto third = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-THIRD-VECTOR-0000000000000000000000")));
    QVERIFY(third.ok());
    const auto thirdFile = encryptToken(third.value(), QStringLiteral("zażółć"));
    QVERIFY(thirdFile.ok());
    QCOMPARE(thirdFile->size(), std::size_t(64));
    QVERIFY(hex(thirdFile->bytes()).startsWith("d09c63b52c1d7dbafdffdd4f4336d6a4"));
}

void TestGame::callbackAccepted_data()
{
    QTest::addColumn<QByteArray>("url");
    QTest::addColumn<QString>("token");

    // Card doc-7, check 2.
    QTest::newRow("card example")
        << QByteArray("blizzard-hearthstone://localhost:0/?accountId=17&ST=EU-FICTIONAL%2BONLY&flow_type=hard_account_login")
        << QStringLiteral("EU-FICTIONAL+ONLY");
    QTest::newRow("no region prefix") << QByteArray("blizzard-hearthstone://localhost:0/?ST=FICTIONAL-0001")
                                      << QStringLiteral("FICTIONAL-0001");
    QTest::newRow("STT is another field")
        << QByteArray("blizzard-hearthstone://localhost:0/?STT=OTHER&ST=EU-FICTIONAL-1&st=lower")
        << QStringLiteral("EU-FICTIONAL-1");
    QTest::newRow("literal plus stays plus") << QByteArray("blizzard-hearthstone://localhost:0/?ST=EU-A+B")
                                             << QStringLiteral("EU-A+B");
    QTest::newRow("percent-encoded UTF-8") << QByteArray("blizzard-hearthstone://localhost:0/?ST=EU-%C5%81")
                                           << QStringLiteral("EU-Ł");
    QTest::newRow("scheme and host in capitals") << QByteArray("Blizzard-Hearthstone://LOCALHOST:0/?ST=EU-FICTIONAL-2")
                                                 << QStringLiteral("EU-FICTIONAL-2");
    QTest::newRow("no port, no slash") << QByteArray("blizzard-hearthstone://localhost?ST=EU-FICTIONAL-3")
                                       << QStringLiteral("EU-FICTIONAL-3");
    QTest::newRow("fragment ignored") << QByteArray("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-4#ST=x")
                                      << QStringLiteral("EU-FICTIONAL-4");
    QTest::newRow("empty fields skipped") << QByteArray("blizzard-hearthstone://localhost:0/?&&ST=EU-FICTIONAL-5&")
                                          << QStringLiteral("EU-FICTIONAL-5");
    QTest::newRow("encoded field name") << QByteArray("blizzard-hearthstone://localhost:0/?S%54=EU-FICTIONAL-6")
                                        << QStringLiteral("EU-FICTIONAL-6");
}

void TestGame::callbackAccepted()
{
    QFETCH(QByteArray, url);
    QFETCH(QString, token);
    const auto parsed = tokenFromCallback(url);
    QVERIFY2(parsed.ok(), parsed.ok() ? "" : qPrintable(parsed.failure().message));
    QCOMPARE(QString::fromUtf8(reinterpret_cast<const char *>(parsed->utf8ForEncryption().data()),
                               static_cast<qsizetype>(parsed->size())),
             token);
}

void TestGame::callbackRefused_data()
{
    QTest::addColumn<QByteArray>("url");
    QTest::addColumn<GameError>("kind");

    const QByteArray base = "blizzard-hearthstone://localhost:0/?";
    QTest::newRow("no ST") << base + "accountId=17&flow_type=x" << GameError::NotFound;
    QTest::newRow("only STT") << base + "STT=EU-FICTIONAL" << GameError::NotFound;
    QTest::newRow("empty ST") << base + "ST=&accountId=1" << GameError::NotFound;
    QTest::newRow("ST without value") << base + "ST" << GameError::NotFound;
    QTest::newRow("no query") << QByteArray("blizzard-hearthstone://localhost:0/") << GameError::NotFound;
    QTest::newRow("ST only in fragment") << base + "a=1#ST=EU-FICTIONAL" << GameError::NotFound;
    QTest::newRow("ST twice") << base + "ST=EU-ONE&ST=EU-TWO" << GameError::Ambiguous;
    QTest::newRow("ST twice, one empty") << base + "ST=&ST=EU-TWO" << GameError::Ambiguous;
    QTest::newRow("bad escape") << base + "ST=EU-%G1" << GameError::Malformed;
    QTest::newRow("truncated escape") << base + "ST=EU-%4" << GameError::Malformed;
    QTest::newRow("escaped newline") << base + "ST=EU-A%0AB" << GameError::Malformed;
    QTest::newRow("escaped NUL") << base + "ST=EU-A%00B" << GameError::Malformed;
    QTest::newRow("not UTF-8") << base + "ST=EU-%FF" << GameError::Malformed;
    QTest::newRow("raw space") << base + "ST=EU A" << GameError::Malformed;
    QTest::newRow("raw non-ASCII") << base + "ST=EU-\xc5\x81" << GameError::Malformed;
    QTest::newRow("bad escape in a name") << base + "%ZZ=1&ST=EU-A" << GameError::Malformed;
    QTest::newRow("token too long") << base + "ST=" + QByteArray(int(maxTokenLength) + 1, 'A') << GameError::TooLarge;
    QTest::newRow("address too long") << base + "x=" + QByteArray(int(maxCallbackLength), 'A') + "&ST=EU-A"
                                      << GameError::TooLarge;
    // Card doc-7, check 2: a foreign host, the HTTPS login page with the
    // same parameter, and the account-linking page are no callbacks.
    QTest::newRow("foreign host") << QByteArray("blizzard-hearthstone://evil.example:0/?ST=EU-A")
                                  << GameError::NotCallback;
    QTest::newRow("other port") << QByteArray("blizzard-hearthstone://localhost:1/?ST=EU-A") << GameError::NotCallback;
    QTest::newRow("user info") << QByteArray("blizzard-hearthstone://x@localhost:0/?ST=EU-A") << GameError::NotCallback;
    QTest::newRow("other path") << QByteArray("blizzard-hearthstone://localhost:0/login?ST=EU-A")
                                << GameError::NotCallback;
    QTest::newRow("login page over HTTPS")
        << QByteArray("https://battle.net/login/?ref=blizzard-hearthstone://localhost:0/&app=wtcg&ST=EU-A")
        << GameError::NotCallback;
    QTest::newRow("account linking page") << QByteArray("https://account.battle.net/creation/flow/linking?ST=EU-A")
                                          << GameError::NotCallback;
    QTest::newRow("unconfirmed wtcg alias") << QByteArray("wtcg://localhost:0/?ST=EU-A") << GameError::NotCallback;
    QTest::newRow("no scheme") << QByteArray("localhost:0/?ST=EU-A") << GameError::NotCallback;
    QTest::newRow("empty") << QByteArray() << GameError::NotCallback;
}

void TestGame::callbackRefused()
{
    QFETCH(QByteArray, url);
    QFETCH(GameError, kind);
    const auto parsed = tokenFromCallback(url);
    QVERIFY(!parsed.ok());
    QCOMPARE(nameOf(parsed.failure().kind), nameOf(kind));
}

void TestGame::gameUserResolution()
{
    // Card doc-7, fact 4: USER when set (even empty), else pw_name, else
    // "somebody"; USERNAME plays no part (it is not even an input).
    auto fromUser = gameUserFrom(QByteArray("fixture-11"), QByteArray("passwd-name"));
    QVERIFY(fromUser.ok());
    QCOMPARE(fromUser->name(), QStringLiteral("fixture-11"));
    QVERIFY(fromUser->source() == GameUser::Source::UserVariable);

    auto empty = gameUserFrom(QByteArray(""), QByteArray("passwd-name"));
    QVERIFY(empty.ok());
    QCOMPARE(empty->name(), QString());
    QVERIFY(empty->source() == GameUser::Source::UserVariable);

    auto fromPasswd = gameUserFrom(std::nullopt, QByteArray("zażółć"));
    QVERIFY(fromPasswd.ok());
    QCOMPARE(fromPasswd->name(), QStringLiteral("zażółć"));
    QVERIFY(fromPasswd->source() == GameUser::Source::PasswdEntry);

    auto fallback = gameUserFrom(std::nullopt, std::nullopt);
    QVERIFY(fallback.ok());
    QCOMPARE(fallback->name(), QStringLiteral("somebody"));
    QVERIFY(fallback->source() == GameUser::Source::Fallback);

    auto notUtf8 = gameUserFrom(QByteArray("bad-\xff"), std::nullopt);
    QVERIFY(!notUtf8.ok());
    QVERIFY(notUtf8.failure().kind == GameError::Unsupported);

    // This process: whatever it resolves to is what the game would see.
    const auto current = currentGameUser();
    QVERIFY(current.ok());
    if (qEnvironmentVariableIsSet("USER"))
        QCOMPARE(current->name(), qEnvironmentVariable("USER"));

    QVERIFY(!makeGameProfile(QStringLiteral("relative/game"), QStringLiteral("/tmp/home"), fallback.value()).ok());
    auto clean = makeGameProfile(QStringLiteral("/tmp/x/../game/"), QStringLiteral("/tmp/home//"), fallback.value());
    QVERIFY(clean.ok());
    QCOMPARE(clean->gameDirectory, QStringLiteral("/tmp/game"));
    QCOMPARE(clean->homeRoot, QStringLiteral("/tmp/home"));
}

void TestGame::tokenFileModeAndAtomicity()
{
    for (const mode_t mask : {mode_t(0), mode_t(077), mode_t(0277)}) {
        // The directories first: under umask 0277 they would be read-only.
        GameDir game;
        const UmaskScope umaskScope(mask);
        const GameProfile profile = profileFor(game.path, game.path, QStringLiteral("fixture-11"));
        auto token = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-MODE")));
        QVERIFY(token.ok());
        const auto written = writeTokenFile(profile, token.value());
        QVERIFY2(written.ok(), written.ok() ? "" : qPrintable(written.failure().message));
        // 0600 whatever the umask: neither wider nor narrower.
        QCOMPARE(modeOf(game.store()), mode_t(0600));
        // Beside the game directory, <game>/token the link to it
        // (tokenplace.h), and no temporary file left anywhere.
        QVERIFY(isSymlink(tokenFilePath(game.path)));
        QCOMPARE(QFile::symLinkTarget(tokenFilePath(game.path)), QFileInfo(game.store()).absoluteFilePath());
        QCOMPARE(QDir(game.path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot),
                 QStringList{QStringLiteral("token")});
        QCOMPARE(QDir(game.root.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot),
                 (QStringList{QStringLiteral(".hs.tavern-token"), QStringLiteral("hs")}));
    }
}

void TestGame::tokenFileReplacesSymlink()
{
    GameDir game;
    QTemporaryDir elsewhere;
    const QString victim = elsewhere.filePath(QStringLiteral("victim"));
    QVERIFY(writeRaw(victim, "untouched\n"));
    QVERIFY(QFile::link(victim, tokenFilePath(game.path)));

    const GameProfile profile = profileFor(game.path, game.path, QStringLiteral("fixture-11"));
    auto token = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-LINK")));
    QVERIFY(token.ok());
    QVERIFY(writeTokenFile(profile, token.value()).ok());

    QCOMPARE(readAll(victim), QByteArray("untouched\n"));
    // The foreign link is replaced by the token's own.
    QCOMPARE(QFile::symLinkTarget(tokenFilePath(game.path)), QFileInfo(game.store()).absoluteFilePath());
    QCOMPARE(modeOf(game.store()), mode_t(0600));
    QCOMPARE(decrypt(readAll(tokenFilePath(game.path)), u"fixture-11"), QStringLiteral("EU-FICTIONAL-LINK"));
}

void TestGame::tokenFileFailureKeepsOldFile()
{
    auto token = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-OLD")));
    QVERIFY(token.ok());

    // No game directory yet (a login before the first install): the token
    // is kept beside where it will be, and the game directory is not made.
    QTemporaryDir parent;
    const QString missing = parent.filePath(QStringLiteral("missing"));
    const GameProfile early = profileFor(missing, parent.path(), QStringLiteral("fixture-11"));
    QVERIFY(writeTokenFile(early, token.value()).ok());
    QVERIFY(!QFileInfo::exists(missing));
    QVERIFY(tokenFilePresent(missing));
    // No directory to keep it in: nothing is created anywhere.
    const GameProfile nowhere = profileFor(parent.filePath(QStringLiteral("no/such/hs")), parent.path(), QStringLiteral("fixture-11"));
    const auto noDirectory = writeTokenFile(nowhere, token.value());
    QVERIFY(!noDirectory.ok());
    QVERIFY(noDirectory.failure().kind == GameError::NotFound);
    QVERIFY(!QFileInfo::exists(parent.filePath(QStringLiteral("no"))));

    // The token's name in the game directory is a directory: left alone.
    GameDir blocked;
    QVERIFY(QDir(blocked.path).mkdir(QStringLiteral("token")));
    const GameProfile intoDirectory = profileFor(blocked.path, blocked.path, QStringLiteral("fixture-11"));
    const auto isDirectory = writeTokenFile(intoDirectory, token.value());
    QVERIFY(!isDirectory.ok());
    QVERIFY(isDirectory.failure().kind == GameError::NotTavern);
    QVERIFY(QFileInfo(tokenFilePath(blocked.path)).isDir());

    // A place that cannot be written: the old file stays as it was.
    if (::geteuid() == 0)
        QSKIP("running as root: permissions do not stop writes");
    GameDir game;
    const GameProfile profile = profileFor(game.path, game.path, QStringLiteral("fixture-11"));
    QVERIFY(writeTokenFile(profile, token.value()).ok());
    const QByteArray before = readAll(game.store());
    QVERIFY(QFile::setPermissions(game.root.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    auto second = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-NEW")));
    QVERIFY(second.ok());
    const auto refused = writeTokenFile(profile, second.value());
    QVERIFY(QFile::setPermissions(game.root.path(),
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    QVERIFY(!refused.ok());
    QVERIFY(refused.failure().kind == GameError::FileError);
    QCOMPARE(readAll(game.store()), before);
}

void TestGame::accountChangeReplacesFile()
{
    // Card doc-7, check 5: a successful login for account B replaces A's
    // file in one step; a cancelled one (no callback, so no token) leaves it.
    GameDir game;
    const GameProfile profile = profileFor(game.path, game.path, QStringLiteral("fixture-11"));
    auto first = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-ACCOUNT-A")));
    QVERIFY(first.ok());
    QVERIFY(writeTokenFile(profile, first.value()).ok());
    const QByteArray accountA = readAll(tokenFilePath(game.path));

    QVERIFY(!tokenFromCallback("https://account.battle.net/creation/flow/linking").ok());
    QCOMPARE(readAll(tokenFilePath(game.path)), accountA);

    auto second = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-ACCOUNT-B")));
    QVERIFY(second.ok());
    QVERIFY(writeTokenFile(profile, second.value()).ok());
    QCOMPARE(decrypt(readAll(tokenFilePath(game.path)), u"fixture-11"), QStringLiteral("EU-FICTIONAL-ACCOUNT-B"));
}

void TestGame::logoutAndPresence()
{
    GameDir game;
    const QString path = tokenFilePath(game.path);
    const QString user = QStringLiteral("fixture-11");
    QVERIFY(!tokenFilePresent(game.path));
    // An empty directory: logging out of it removes nothing and is no error.
    QCOMPARE(gameDirectoryKind(game.path), GameDirectoryKind::LoginOnly);
    auto none = removeTokenFile(game.path, user);
    QVERIFY(none.ok());
    QVERIFY(!none.value());

    const GameProfile profile = profileFor(game.path, game.path, user);
    auto token = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-LOGOUT")));
    QVERIFY(token.ok());
    QVERIFY(writeTokenFile(profile, token.value()).ok());
    QVERIFY(tokenFilePresent(game.path));
    QCOMPARE(gameDirectoryKind(game.path), GameDirectoryKind::LoginOnly);
    QCOMPARE(tokenFileKind(game.path, user), TokenFileKind::Tavern);
    // Saved for this user, it is not one for another.
    QCOMPARE(tokenFileKind(game.path, u"someone-else"), TokenFileKind::Other);

    // The presence check never opens the file: it still answers for one
    // nobody may read.
    QVERIFY(QFile::setPermissions(game.store(), QFileDevice::Permissions()));
    QVERIFY(tokenFilePresent(game.path));
    QVERIFY(QFile::setPermissions(game.store(), QFileDevice::ReadOwner | QFileDevice::WriteOwner));

    // DRAFT-41: a token for another user is not removed.
    auto refused = removeTokenFile(game.path, u"someone-else");
    QVERIFY(!refused.ok());
    QCOMPARE(refused.failure().kind, GameError::NotTavern);
    QVERIFY(QFileInfo::exists(game.store()));

    auto removed = removeTokenFile(game.path, user);
    QVERIFY(removed.ok());
    QVERIFY(removed.value());
    QVERIFY(!QFileInfo::exists(game.store()));
    QVERIFY(!tokenFilePresent(game.path));
    // The link stays and leads nowhere.
    QVERIFY(isSymlink(path));
    // Logging out twice is fine, and says nothing was removed.
    removed = removeTokenFile(game.path, user);
    QVERIFY(removed.ok());
    QVERIFY(!removed.value());
    QVERIFY(QFile::remove(path));

    // A regular <game>/token, as saved before tokenplace.h: what is not a
    // token is not one, and is left as it is (DRAFT-41).
    QVERIFY(writeRaw(path, QByteArray()));
    QVERIFY(!tokenFilePresent(game.path));
    QVERIFY(writeRaw(path, QByteArray(17, 'x')));
    QVERIFY(!tokenFilePresent(game.path));
    QVERIFY(writeRaw(path, QByteArray(32, 'x')));
    QVERIFY(tokenFilePresent(game.path));
    QCOMPARE(tokenFileKind(game.path, user), TokenFileKind::Other);
    QCOMPARE(removeTokenFile(game.path, user).failure().kind, GameError::NotTavern);
    QCOMPARE(readAll(path), QByteArray(32, 'x'));
    // A real one there is removed.
    const auto bytes = encryptToken(token.value(), user);
    QVERIFY(bytes.ok());
    QVERIFY(writeRaw(path, QByteArray(reinterpret_cast<const char *>(bytes->bytes().data()), qsizetype(bytes->size()))));
    QCOMPARE(tokenFileKind(game.path, user), TokenFileKind::Tavern);
    removed = removeTokenFile(game.path, user);
    QVERIFY(removed.ok());
    QVERIFY(removed.value());
    QVERIFY(!QFileInfo::exists(path));

    // A symlink where the token's file should be is neither followed nor
    // removed.
    QTemporaryDir elsewhere;
    const QString target = elsewhere.filePath(QStringLiteral("t"));
    QVERIFY(writeRaw(target, QByteArray(32, 'x')));
    QVERIFY(QFile::link(target, game.store()));
    QVERIFY(!tokenFilePresent(game.path));
    QCOMPARE(removeTokenFile(game.path, user).failure().kind, GameError::NotTavern);
    QVERIFY(isSymlink(game.store()));
    QCOMPARE(readAll(target), QByteArray(32, 'x'));
    QVERIFY(QFile::remove(game.store()));
    QVERIFY(QDir(game.path).mkdir(QStringLiteral("token")));
    QVERIFY(!tokenFilePresent(game.path));
    QVERIFY(!removeTokenFile(game.path, user).ok());
    QVERIFY(QDir(game.path).rmdir(QStringLiteral("token")));

    // DRAFT-41: a directory that is not a game directory is not touched,
    // even when its token is a real login: a mistyped --game-dir.
    GameDir other;
    QVERIFY(writeRaw(other.path + QStringLiteral("/notes.txt"), "mine\n"));
    QVERIFY(writeTokenFile(profileFor(other.path, other.path, user), token.value()).ok());
    QCOMPARE(gameDirectoryKind(other.path), GameDirectoryKind::Unrecognised);
    refused = removeTokenFile(other.path, user);
    QVERIFY(!refused.ok());
    QCOMPARE(refused.failure().kind, GameError::NotTavern);
    QVERIFY(refused.failure().message.contains(QStringLiteral("nothing was removed")));
    QVERIFY(QFileInfo::exists(other.store()));
    // The same directory with an install state is a game directory.
    QVERIFY(QDir(other.path).mkpath(QStringLiteral(".tavern")));
    QVERIFY(writeRaw(other.path + QStringLiteral("/.tavern/install.json"), "{}"));
    QCOMPARE(gameDirectoryKind(other.path), GameDirectoryKind::Installed);
    removed = removeTokenFile(other.path, user);
    QVERIFY(removed.ok());
    QVERIFY(removed.value());
    QVERIFY(!QFileInfo::exists(other.store()));

    // A login before the first install: no game directory, the token beside.
    const QString later = other.root.filePath(QStringLiteral("later"));
    QCOMPARE(gameDirectoryKind(later), GameDirectoryKind::Missing);
    QVERIFY(writeTokenFile(profileFor(later, other.path, user), token.value()).ok());
    QVERIFY(tokenFilePresent(later));
    removed = removeTokenFile(later, user);
    QVERIFY(removed.ok());
    QVERIFY(removed.value());
    QVERIFY(!tokenFilePresent(later));
    QCOMPARE(gameDirectoryKind(QStringLiteral("relative/path")), GameDirectoryKind::Unrecognised);
}

// N2 of the review: the longest token the login takes is one the
// CoreFoundation stand-in reads back, which refuses a file of
// TAVERN_TOKEN_MAX bytes or more.
void TestGame::longestTokenFitsTheStandIn()
{
    QFile behaviour(QStringLiteral(TAVERN_SOURCE_ROOT "/stubs/behaviour.toml"));
    QVERIFY(behaviour.open(QIODevice::ReadOnly));
    const QRegularExpression define(QStringLiteral("#define TAVERN_TOKEN_MAX (\\d+)"));
    const auto match = define.match(QString::fromUtf8(behaviour.readAll()));
    QVERIFY(match.hasMatch());
    const std::size_t standInLimit = match.captured(1).toULongLong();
    QCOMPARE(standInLimit, maxTokenFileBytes);
    const QByteArray base = "blizzard-hearthstone://localhost:0/?ST=";
    auto longest = tokenFromCallback(base + QByteArray(qsizetype(maxTokenLength), 'A'));
    QVERIFY(longest.ok());
    const auto file = encryptToken(longest.value(), u"fixture-11");
    QVERIFY(file.ok());
    QVERIFY2(file->size() < standInLimit, qPrintable(QString::number(file->size())));
    QVERIFY(isTokenFileFor(file->bytes(), u"fixture-11"));
    QCOMPARE(tokenFromCallback(base + QByteArray(qsizetype(maxTokenLength) + 1, 'A')).failure().kind, GameError::TooLarge);
}

void TestGame::noTokenInAnyEmittedString()
{
    // Every failure the token code can report, each made with input holding
    // the marker token. No message may hold the token in any spelling.
    const QString marker = QStringLiteral("EU-SECRET-MARKER-7f3a9c");
    const QByteArray encoded = QUrl::toPercentEncoding(marker);
    QStringList messages;
    auto note = [&](const Failure &failure) {
        messages << failure.message << nameOf(failure.kind);
    };

    const QByteArray base = "blizzard-hearthstone://localhost:0/?";
    const QList<QByteArray> refused = {
        "https://battle.net/login/?ST=" + encoded,
        "blizzard-hearthstone://evil.example/?ST=" + encoded,
        "blizzard-hearthstone://localhost:0/other?ST=" + encoded,
        base + "ST=" + encoded + "&ST=" + encoded,
        base + "ST=" + encoded + "%G1",
        base + "ST=" + encoded + "%0A",
        base + "ST=" + encoded + "%FF",
        base + "ST=" + encoded + " x",
        base + "STT=" + encoded,
        base + "%Z" + encoded + "=1",
        base + "ST=" + encoded + QByteArray(int(maxTokenLength), 'A'),
        base + "x=" + QByteArray(int(maxCallbackLength), 'A') + "&ST=" + encoded,
    };
    for (const QByteArray &url : refused) {
        const auto parsed = tokenFromCallback(url);
        QVERIFY(!parsed.ok());
        note(parsed.failure());
    }

    auto token = tokenFromCallback(base + "ST=" + encoded);
    QVERIFY(token.ok());
    const auto encrypted = encryptToken(token.value(), u"fixture-11");
    QVERIFY(encrypted.ok());
    const QByteArray cipherHex = hex(encrypted->bytes());

    QTemporaryDir parent;
    note(writeTokenFile(profileFor(parent.filePath(QStringLiteral("no/such/hs")), parent.path(),
                                   QStringLiteral("fixture-11")),
                        token.value())
             .failure());
    GameDir blocked;
    QVERIFY(QDir(blocked.path).mkdir(QStringLiteral("token")));
    note(writeTokenFile(profileFor(blocked.path, blocked.path, QStringLiteral("fixture-11")), token.value())
             .failure());
    note(removeTokenFile(blocked.path, u"fixture-11").failure());
    if (::geteuid() != 0) {
        GameDir readOnly;
        QVERIFY(QFile::setPermissions(readOnly.root.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const auto failure =
            writeTokenFile(profileFor(readOnly.path, readOnly.path, QStringLiteral("fixture-11")), token.value());
        QVERIFY(QFile::setPermissions(readOnly.root.path(),
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        QVERIFY(!failure.ok());
        note(failure.failure());
    }

    QVERIFY(messages.size() >= 2 * (refused.size() + 3));
    for (const QString &message : std::as_const(messages)) {
        QVERIFY2(!message.contains(marker, Qt::CaseInsensitive), qPrintable(QStringLiteral("token in: ") + message.left(40)));
        QVERIFY(!message.contains(QString::fromLatin1(encoded), Qt::CaseInsensitive));
        QVERIFY(!message.contains(QString::fromLatin1(cipherHex), Qt::CaseInsensitive));
        QVERIFY(!message.contains(QStringLiteral("SECRET-MARKER")));
    }
}

// --- Task 74: the token's three writers ----------------------------------

namespace {

// The file encryptToken makes for `text` and `userName`.
QByteArray tokenFile(const QString &text, QStringView userName)
{
    auto token = tokenFromCallback(callbackFor(text));
    if (!token)
        qFatal("test token refused");
    const auto bytes = encryptToken(token.value(), userName);
    if (!bytes)
        qFatal("test token not encrypted");
    return QByteArray(reinterpret_cast<const char *>(bytes->bytes().data()), qsizetype(bytes->size()));
}

std::span<const unsigned char> spanOf(const QByteArray &bytes)
{
    return {reinterpret_cast<const unsigned char *>(bytes.constData()), std::size_t(bytes.size())};
}

// AES-128-CBC of any plain text with the user's key, as the earlier limit
// let a login write (up to 4096 bytes of token).
QByteArray encryptPlain(const QByteArray &plain, QStringView userName)
{
    const auto key = tokenKey(userName);
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    const unsigned char iv[16] = {};
    QByteArray out(plain.size() + 16, '\0');
    int written = 0;
    int last = 0;
    if (!key || EVP_EncryptInit_ex(context.get(), EVP_aes_128_cbc(), nullptr, key->bytes().data(), iv) != 1
        || EVP_EncryptUpdate(context.get(), reinterpret_cast<unsigned char *>(out.data()), &written,
                             reinterpret_cast<const unsigned char *>(plain.constData()), int(plain.size())) != 1
        || EVP_EncryptFinal_ex(context.get(), reinterpret_cast<unsigned char *>(out.data()) + written, &last) != 1)
        qFatal("test encryption failed");
    out.resize(written + last);
    return out;
}

void setMtime(const QString &path, qint64 secondsAgo)
{
    struct timespec times[2] = {{::time(nullptr) - secondsAgo, 0}, {::time(nullptr) - secondsAgo, 0}};
    ::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, AT_SYMLINK_NOFOLLOW);
}

// Clears the checkpoint on every exit path of a test.
struct CheckpointScope {
    explicit CheckpointScope(std::function<void(QStringView)> hook) { testing::tokenCheckpoint = std::move(hook); }
    ~CheckpointScope() { testing::tokenCheckpoint = nullptr; }
};

} // namespace

void TestGame::adoptionTakesOnlyThisUsersToken()
{
    // Second review R5: the installer adopts a regular <game>/token only
    // when it is a login Tavern saved for this user. Anything else is left
    // where it is and the adoption says so; nothing beside the game
    // directory is written.
    const QString user = QStringLiteral("fixture-11");
    GameDir game;
    const QString legacy = tokenFilePath(game.path);
    for (const QByteArray &foreign : {QByteArray(32, 'x'), tokenFile(QStringLiteral("EU-FICTIONAL-OTHER"), u"someone-else"),
                                      QByteArray("my own notes\n")}) {
        QVERIFY(writeRaw(legacy, foreign));
        const auto refused = adoptLegacyToken(game.path, user);
        QVERIFY2(!refused.ok(), "a file that is not this user's token was adopted");
        QCOMPARE(refused.failure().kind, GameError::NotTavern);
        QCOMPARE(readAll(legacy), foreign);
        QVERIFY(!isSymlink(legacy));
        QVERIFY(!QFileInfo::exists(game.store()));
        // Nor does a login replace it.
        const auto login = storeToken(game.path, spanOf(tokenFile(QStringLiteral("EU-FICTIONAL-NEW"), user)), user);
        QVERIFY2(!login.ok(), "a login removed a file that is not a token");
        QCOMPARE(login.failure().kind, GameError::NotTavern);
        QCOMPARE(readAll(legacy), foreign);
        QVERIFY(!QFileInfo::exists(game.store()));
    }
    // This user's token, readable by others (the earlier rule's umask):
    // adopted, private from its first byte beside the game directory.
    const QByteArray mine = tokenFile(QStringLiteral("EU-FICTIONAL-MINE"), user);
    QVERIFY(writeRaw(legacy, mine));
    QVERIFY(QFile::setPermissions(legacy, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther));
    QVERIFY(adoptLegacyToken(game.path, user).ok());
    QCOMPARE(modeOf(game.store()), mode_t(0600));
    QCOMPARE(readAll(game.store()), mine);
    QVERIFY(isSymlink(legacy));
    QCOMPARE(readAll(legacy), mine);
}

void TestGame::adoptionNeverReplacesANewerLogin()
{
    // Second review R6: a token file beside the game directory newer than
    // the regular <game>/token (a login that was interrupted before it put
    // its link) is the current login; the adoption keeps it and only puts
    // the link in place of the older file.
    const QString user = QStringLiteral("fixture-11");
    GameDir game;
    const QByteArray accountA = tokenFile(QStringLiteral("EU-FICTIONAL-ACCOUNT-A"), user);
    const QByteArray accountB = tokenFile(QStringLiteral("EU-FICTIONAL-ACCOUNT-B"), user);
    QVERIFY(writeRaw(tokenFilePath(game.path), accountA));
    setMtime(tokenFilePath(game.path), 3600);
    QVERIFY(writeFileAtomically(game.store(), spanOf(accountB), 0600).ok());
    QVERIFY(adoptLegacyToken(game.path, user).ok());
    QCOMPARE(decrypt(readAll(tokenFilePath(game.path)), user), QStringLiteral("EU-FICTIONAL-ACCOUNT-B"));
    QVERIFY(isSymlink(tokenFilePath(game.path)));
    // And the other way round: the regular file is the newer one.
    QVERIFY(QFile::remove(tokenFilePath(game.path)));
    QVERIFY(writeRaw(tokenFilePath(game.path), accountA));
    setMtime(game.store(), 3600);
    QVERIFY(adoptLegacyToken(game.path, user).ok());
    QCOMPARE(decrypt(readAll(tokenFilePath(game.path)), user), QStringLiteral("EU-FICTIONAL-ACCOUNT-A"));
    QCOMPARE(modeOf(game.store()), mode_t(0600));
}

void TestGame::loginAndAdoptionKeepOneOrder()
{
    // Second review R6: the user is logged in as A by the earlier rule (a
    // regular <game>/token) and logs in as B while an install adopts the old
    // file. The install's adoption runs exactly while the login is between
    // writing B and putting the link; whatever the order, B must be what
    // the game reads afterwards.
    const QString user = QStringLiteral("fixture-11");
    GameDir game;
    QVERIFY(writeRaw(tokenFilePath(game.path), tokenFile(QStringLiteral("EU-FICTIONAL-ACCOUNT-A"), user)));
    std::thread installer;
    GameStatus adopted;
    const auto joinInstaller = qScopeGuard([&installer] {
        if (installer.joinable())
            installer.join();
    });
    {
        const CheckpointScope scope([&](QStringView point) {
            if (point != u"stored" || installer.joinable())
                return;
            installer = std::thread([&] { adopted = adoptLegacyToken(game.path, user); });
            // Time for the adoption to run if nothing holds it back.
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        });
        const auto login = storeToken(game.path, spanOf(tokenFile(QStringLiteral("EU-FICTIONAL-ACCOUNT-B"), user)), user);
        QVERIFY2(login.ok(), login.ok() ? "" : qPrintable(login.failure().message));
        QVERIFY(installer.joinable());
        installer.join();
    }
    QVERIFY2(adopted.ok(), adopted.ok() ? "" : qPrintable(adopted.failure().message));
    QCOMPARE(decrypt(readAll(tokenFilePath(game.path)), user), QStringLiteral("EU-FICTIONAL-ACCOUNT-B"));
    QVERIFY(isSymlink(tokenFilePath(game.path)));
}

void TestGame::logoutAndLoginKeepOneOrder()
{
    // Second review R19: a login runs while logout is between checking the
    // file and removing it. The two happen one after the other: logout
    // removes the file it checked and says so, the login's token stays.
    const QString user = QStringLiteral("fixture-11");
    GameDir game;
    const GameProfile profile = profileFor(game.path, game.path, user);
    QVERIFY(storeToken(game.path, spanOf(tokenFile(QStringLiteral("EU-FICTIONAL-ACCOUNT-A"), user)), user).ok());
    std::thread login;
    GameStatus stored;
    const auto joinLogin = qScopeGuard([&login] {
        if (login.joinable())
            login.join();
    });
    GameResult<bool> removed = false;
    {
        const CheckpointScope scope([&](QStringView point) {
            if (point != u"checked" || login.joinable())
                return;
            login = std::thread([&] { stored = storeToken(game.path, spanOf(tokenFile(QStringLiteral("EU-FICTIONAL-ACCOUNT-B"), user)), user); });
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        });
        removed = removeTokenFile(game.path, user);
        QVERIFY(login.joinable());
        login.join();
    }
    QVERIFY2(removed.ok(), removed.ok() ? "" : qPrintable(removed.failure().message));
    QVERIFY(removed.value());
    QVERIFY(stored.ok());
    QCOMPARE(decrypt(readAll(tokenFilePath(game.path)), user), QStringLiteral("EU-FICTIONAL-ACCOUNT-B"));
}

void TestGame::logoutRefusesAForeignLink()
{
    // Second review R19: <game>/token is a link, but not the one Tavern
    // makes: it leads to another saved login. With no token file of its
    // own beside the game directory, logout must not report a clean logout
    // while the game still reads a token; it refuses and removes nothing.
    const QString user = QStringLiteral("fixture-11");
    GameDir game;
    const QString other = game.root.filePath(QStringLiteral(".other.tavern-token"));
    QVERIFY(writeRaw(other, tokenFile(QStringLiteral("EU-FICTIONAL-ELSEWHERE"), user)));
    QVERIFY(QFile::link(QStringLiteral("../.other.tavern-token"), tokenFilePath(game.path)));
    QVERIFY(!readAll(tokenFilePath(game.path)).isEmpty());
    QCOMPARE(tokenFileKind(game.path, user), TokenFileKind::Other);
    const auto refused = removeTokenFile(game.path, user);
    QVERIFY2(!refused.ok(), "logout reported success while the game still reads a token");
    QCOMPARE(refused.failure().kind, GameError::NotTavern);
    QVERIFY(isSymlink(tokenFilePath(game.path)));
    QVERIFY(QFileInfo::exists(other));
    // Tavern's own link, leading nowhere, is no token and no refusal.
    QVERIFY(QFile::remove(tokenFilePath(game.path)));
    QVERIFY(QFile::link(QStringLiteral("../.hs.tavern-token"), tokenFilePath(game.path)));
    const auto clean = removeTokenFile(game.path, user);
    QVERIFY(clean.ok());
    QVERIFY(!clean.value());
}

void TestGame::savedLoginDecryptsWhatItReports()
{
    // Task 57 and DRAFT-80: the one answer for `tavern login --status` and
    // the window. A file of a token's size is not yet a login: it must
    // decrypt for this user, at the place the game reads.
    const QString user = QStringLiteral("fixture-11");
    const auto check = [&](const QString &gameDir, SavedLoginState state, const QString &reason, const QString &path,
                           QStringView who = u"fixture-11") {
        const SavedLogin got = savedLogin(gameDir, who);
        if (got.state != state || got.reason != reason || got.path != path)
            qWarning().noquote() << "savedLogin:" << int(got.state) << got.reason << got.path;
        return got.state == state && got.reason == reason && got.path == path;
    };
    GameDir game;
    const QString link = tokenFilePath(game.path);
    // Absent.
    QVERIFY(check(game.path, SavedLoginState::None, {}, game.store()));
    // Good: written as a login writes it.
    const QByteArray good = tokenFile(QStringLiteral("EU-FICTIONAL-STATUS-GOOD-0001"), user);
    QCOMPARE(good.size(), 32);
    auto token = tokenFromCallback(callbackFor(QStringLiteral("EU-FICTIONAL-STATUS-GOOD-0001")));
    QVERIFY(token.ok());
    QVERIFY(writeTokenFile(profileFor(game.path, game.path, user), token.value()).ok());
    QCOMPARE(readAll(game.store()), good);
    QVERIFY(check(game.path, SavedLoginState::Saved, {}, game.store()));
    // The same file is no login for another user name: the key differs.
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("unreadable"), game.store(), u"someone-else"));
    // The link gone: still saved, and the launch check puts it back.
    QVERIFY(QFile::remove(link));
    QVERIFY(check(game.path, SavedLoginState::Saved, QStringLiteral("link-missing"), game.store()));
    QVERIFY(placeTokenLink(game.path, game.path).ok());
    QVERIFY(check(game.path, SavedLoginState::Saved, {}, game.store()));

    // Truncated: inside a block, by whole blocks, to nothing. The cheap
    // presence check still says "stored" for the whole-block case; this
    // one does not.
    QVERIFY(writeRaw(game.store(), good.first(24)));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("cut-short"), game.store()));
    QVERIFY(writeRaw(game.store(), good.first(16)));
    QVERIFY(tokenFilePresent(game.path));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("unreadable"), game.store()));
    QVERIFY(writeRaw(game.store(), QByteArray()));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("cut-short"), game.store()));
    // Bytes of a token's size that are no token (DRAFT-80's case).
    QVERIFY(writeRaw(game.store(), QByteArray(32, 'x')));
    QVERIFY(tokenFilePresent(game.path));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("unreadable"), game.store()));
    // Saved for another user.
    QVERIFY(writeRaw(game.store(), tokenFile(QStringLiteral("EU-FICTIONAL-STATUS-OTHER-01"), u"someone-else")));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("unreadable"), game.store()));
    // A file nobody may read is not one this user can read either.
    QVERIFY(writeRaw(game.store(), good));
    QVERIFY(QFile::setPermissions(game.store(), QFileDevice::Permissions()));
    if (::geteuid() != 0)
        QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("unreadable"), game.store()));
    QVERIFY(QFile::setPermissions(game.store(), QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    QVERIFY(check(game.path, SavedLoginState::Saved, {}, game.store()));

    // A foreign link at <game>/token: the game would read whatever it leads
    // to, not Tavern's file; with Tavern's file there and without it.
    const QString other = game.root.filePath(QStringLiteral(".other.tavern-token"));
    QVERIFY(writeRaw(other, tokenFile(QStringLiteral("EU-FICTIONAL-STATUS-ELSEWHERE"), user)));
    QVERIFY(QFile::remove(link));
    QVERIFY(QFile::link(QStringLiteral("../.other.tavern-token"), link));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("foreign-link"), link));
    QVERIFY(QFile::remove(game.store()));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("foreign-link"), link));
    // Something else in the game's place: a directory, bytes of no login.
    QVERIFY(QFile::remove(link));
    QVERIFY(QDir(game.path).mkdir(QStringLiteral("token")));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("not-a-file"), link));
    QVERIFY(QDir(game.path).rmdir(QStringLiteral("token")));
    QVERIFY(writeRaw(link, QByteArray(48, 'y')));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("unreadable"), link));
    // A login of the earlier rule (a regular <game>/token) is a login.
    QVERIFY(writeRaw(link, good));
    QVERIFY(check(game.path, SavedLoginState::Saved, {}, link));
    QVERIFY(QFile::remove(link));
    // A link or a directory where Tavern's own file should be.
    QVERIFY(QFile::link(other, game.store()));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("not-a-file"), game.store()));
    QVERIFY(QFile::remove(game.store()));
    QVERIFY(QDir().mkdir(game.store()));
    QVERIFY(check(game.path, SavedLoginState::Damaged, QStringLiteral("not-a-file"), game.store()));
    QVERIFY(QDir().rmdir(game.store()));
    QVERIFY(check(game.path, SavedLoginState::None, {}, game.store()));

    // A login before the first install: no game directory yet.
    const QString later = game.root.filePath(QStringLiteral("later"));
    QVERIFY(writeTokenFile(profileFor(later, game.path, user), token.value()).ok());
    QVERIFY(check(later, SavedLoginState::Saved, {}, tokenStorePath(later)));
    QVERIFY(QFile::remove(tokenStorePath(later)));
    QVERIFY(check(later, SavedLoginState::None, {}, tokenStorePath(later)));
}

void TestGame::logoutRemovesTokensOfTheEarlierLimit()
{
    // Second review R23: the earlier limit let a login save up to 4096
    // bytes of token (4112 encrypted); logout must still recognise and
    // remove such a file, in both places.
    const QString user = QStringLiteral("fixture-11");
    for (const qsizetype length : {qsizetype(maxTokenLength) + 1, qsizetype(4095), qsizetype(4096)}) {
        const QByteArray file = encryptPlain(QByteArray(length, 'A'), user);
        QVERIFY(file.size() > qsizetype(maxTokenFileBytes) || length > qsizetype(maxTokenLength));
        for (const bool beside : {false, true}) {
            GameDir game;
            QVERIFY(writeRaw(beside ? game.store() : tokenFilePath(game.path), file));
            QVERIFY(tokenFilePresent(game.path));
            QCOMPARE(tokenFileKind(game.path, user), TokenFileKind::Tavern);
            const auto removed = removeTokenFile(game.path, user);
            QVERIFY2(removed.ok(), removed.ok() ? "" : qPrintable(removed.failure().message));
            QVERIFY(removed.value());
            QVERIFY(!tokenFilePresent(game.path));
        }
    }
    // Past the earlier limit it is no token Tavern ever saved.
    GameDir game;
    QVERIFY(writeRaw(game.store(), encryptPlain(QByteArray(4097, 'A'), user)));
    QCOMPARE(tokenFileKind(game.path, user), TokenFileKind::Other);
}

void TestGame::adoptionAndLoginRecogniseTheFileBesideTheGame()
{
    // Third review T19: the name beside the game directory holds something
    // that is not a login of this user (a file of mine, bytes of a token's
    // size, someone else's token, a link) while <game>/token is a valid
    // login of the earlier rule. Neither adoption nor login changes either
    // place, whichever of the two files is newer, and both say what is in
    // the way.
    const QString user = QStringLiteral("fixture-11");
    const QByteArray legacyToken = tokenFile(QStringLiteral("EU-FICTIONAL-LEGACY"), user);
    QTemporaryDir elsewhere;
    const QString victim = elsewhere.filePath(QStringLiteral("victim"));
    QVERIFY(writeRaw(victim, "a file of mine elsewhere\n"));
    const QList<QByteArray> foreigns{QByteArray("my own notes\n"), QByteArray(32, 'x'), tokenFile(QStringLiteral("EU-FICTIONAL-OTHER"), u"someone-else"),
                                     QByteArray()};
    for (const QByteArray &foreign : foreigns) {
        for (const bool legacyNewer : {true, false}) {
            GameDir game;
            const QString legacy = tokenFilePath(game.path);
            const bool link = foreign.isEmpty();
            QVERIFY(link ? QFile::link(victim, game.store()) : writeRaw(game.store(), foreign));
            QVERIFY(writeRaw(legacy, legacyToken));
            setMtime(legacyNewer ? game.store() : legacy, 3600);
            const auto unchanged = [&] {
                return readAll(legacy) == legacyToken && !isSymlink(legacy) && isSymlink(game.store()) == link
                       && (link ? readAll(victim) == "a file of mine elsewhere\n" : readAll(game.store()) == foreign);
            };
            const QString label = QStringLiteral("%1, %2 newer").arg(link ? QStringLiteral("a link") : QString::fromLatin1(foreign.left(12).toHex()),
                                                                     legacyNewer ? QStringLiteral("legacy") : QStringLiteral("beside"));
            const auto adopted = adoptLegacyToken(game.path, user);
            QVERIFY2(!adopted.ok(), qPrintable(label + QStringLiteral(": adopted over a file that is not a login")));
            QCOMPARE(adopted.failure().kind, GameError::NotTavern);
            QVERIFY2(adopted.failure().message.contains(game.store()), qPrintable(adopted.failure().message));
            QVERIFY2(unchanged(), qPrintable(label + QStringLiteral(": the adoption changed a place")));
            const auto login = storeToken(game.path, spanOf(tokenFile(QStringLiteral("EU-FICTIONAL-NEW"), user)), user);
            QVERIFY2(!login.ok(), qPrintable(label + QStringLiteral(": a login replaced a file that is not a login")));
            QCOMPARE(login.failure().kind, GameError::NotTavern);
            QVERIFY2(unchanged(), qPrintable(label + QStringLiteral(": the login changed a place")));
        }
    }
}

void TestGame::aLoginThatWaitedForAMovedFolderChangesNothing()
{
    // Third review T13: a login waits for the token lock while the folder
    // is moved; the mover holds the old folder's lock until the old
    // contents are gone. Once the login has the lock it must not write into
    // the old place: it fails with Moved, and the login in the folder's new
    // place is the one it was. Moved by a rename, by a rename with a new
    // empty folder under the old name, and by a copy whose old contents
    // were removed.
    const QString user = QStringLiteral("fixture-11");
    for (const QString &how : {QStringLiteral("renamed"), QStringLiteral("renamed, the name made again"), QStringLiteral("emptied")}) {
        QTemporaryDir root;
        const QString folder = root.filePath(QStringLiteral("folder"));
        const QString game = folder + QStringLiteral("/hs");
        const QString moved = root.filePath(QStringLiteral("moved"));
        QVERIFY(QDir().mkpath(game));
        QVERIFY(storeToken(game, spanOf(tokenFile(QStringLiteral("EU-FICTIONAL-A"), user)), user).ok());
        const QByteArray before = readAll(tokenStorePath(game));
        // The mover's lock on the old folder.
        const int held = ::open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        QVERIFY(held >= 0 && ::flock(held, LOCK_EX) == 0);
        std::promise<void> waiting;
        auto waited = waiting.get_future();
        bool told = false;
        GameStatus stored;
        std::thread login;
        {
            const CheckpointScope scope([&](QStringView point) {
                if (point == u"locking" && !told) {
                    told = true;
                    waiting.set_value();
                }
            });
            login = std::thread([&] { stored = storeToken(game, spanOf(tokenFile(QStringLiteral("EU-FICTIONAL-B"), user)), user); });
            waited.wait_for(std::chrono::seconds(2));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (how == QLatin1String("emptied")) {
                QVERIFY(QDir().mkpath(moved));
                QVERIFY(QDir().rename(game, moved + QStringLiteral("/hs")));
                QVERIFY(QDir().rename(tokenStorePath(game), tokenStorePath(moved + QStringLiteral("/hs"))));
            } else {
                QVERIFY(QDir().rename(folder, moved));
                if (how != QLatin1String("renamed"))
                    QVERIFY(QDir().mkpath(game));
            }
            ::flock(held, LOCK_UN);
            ::close(held);
            login.join();
        }
        QVERIFY2(!stored.ok(), qPrintable(how + QStringLiteral(": the login acted on the old place")));
        QCOMPARE(nameOf(stored.failure().kind), QStringLiteral("moved"));
        QVERIFY2(stored.failure().message.contains(QStringLiteral("moved")), qPrintable(stored.failure().message));
        QCOMPARE(readAll(tokenStorePath(moved + QStringLiteral("/hs"))), before);
        QVERIFY2(!QFileInfo::exists(tokenStorePath(game)), qPrintable(how + QStringLiteral(": a token was written into the old place")));
    }
}

void TestGame::aLogoutThatStopsHalfWaySaysWhatWent()
{
    // Second review R19, the rest: logout finds a login in both places and
    // removes the one beside the game directory, but cannot remove the one
    // in it. The message must say that the first one is gone, not that
    // nothing was removed.
    if (::geteuid() == 0)
        QSKIP("running as root: permissions do not stop the removal");
    const QString user = QStringLiteral("fixture-11");
    for (const bool viaFile : {false, true}) {
        GameDir game;
        QVERIFY(writeRaw(game.store(), tokenFile(QStringLiteral("EU-FICTIONAL-BESIDE"), user)));
        QVERIFY(writeRaw(tokenFilePath(game.path), tokenFile(QStringLiteral("EU-FICTIONAL-IN"), user)));
        QVERIFY(::chmod(QFile::encodeName(game.path).constData(), 0500) == 0);
        const auto restore = qScopeGuard([&game] { ::chmod(QFile::encodeName(game.path).constData(), 0700); });
        QString message;
        if (viaFile) {
            const auto removed = removeTokenFile(game.path, user);
            QVERIFY(!removed.ok());
            message = removed.failure().message;
        } else {
            QVERIFY(qEnvironmentVariableIsSet("USER"));
            const QString current = qEnvironmentVariable("USER");
            QVERIFY(writeRaw(game.store(), tokenFile(QStringLiteral("EU-FICTIONAL-BESIDE"), current)));
            ::chmod(QFile::encodeName(game.path).constData(), 0700);
            QVERIFY(writeRaw(tokenFilePath(game.path), tokenFile(QStringLiteral("EU-FICTIONAL-IN"), current)));
            ::chmod(QFile::encodeName(game.path).constData(), 0500);
            const auto removed = forgetToken(game.path);
            QVERIFY(!removed.ok());
            message = removed.failure().message;
        }
        QVERIFY(!QFileInfo::exists(game.store()));
        QVERIFY(QFileInfo::exists(tokenFilePath(game.path)));
        QVERIFY2(message.contains(game.store()) && message.contains(QStringLiteral("was removed")) && !message.contains(QStringLiteral("nothing was removed")),
                 qPrintable(message));
    }
}

// --- Task 31 ------------------------------------------------------------

void TestGame::clientConfigMatchesReference()
{
    const auto text = clientConfigText(Region::Eu, u"enUS", {});
    QVERIFY(text.ok());
    QCOMPARE(text.value(), referenceClientConfig);

    const QString reference = sourcePath("reference/game/client.config");
    if (!QFileInfo::exists(reference))
        QSKIP("reference/game/client.config is not here (it is not in git); compared with the embedded copy only");
    QCOMPARE(text.value(), readAll(reference));

    // Written to a game directory, the file is byte for byte the same.
    QTemporaryDir game;
    QVERIFY(writeClientConfig(game.path(), Region::Eu, u"enUS").ok());
    QCOMPARE(readAll(clientConfigPath(game.path())), readAll(reference));
    QCOMPARE(modeOf(clientConfigPath(game.path())), mode_t(0644));
}

void TestGame::clientConfigRegions()
{
    const struct {
        const char *name;
        Region region;
        const char *host;
    } regions[] = {{"eu", Region::Eu, "eu.actual.battle.net"},
                   {"us", Region::Us, "us.actual.battle.net"},
                   {"kr", Region::Kr, "kr.actual.battle.net"}};
    for (const auto &entry : regions) {
        QVERIFY(regionFromName(QString::fromLatin1(entry.name)) == entry.region);
        QCOMPARE(nameOf(entry.region), QLatin1StringView(entry.name));
        const auto text = clientConfigText(entry.region, u"koKR", {});
        QVERIFY(text.ok());
        QCOMPARE(text.value(), QByteArray("Aurora.ClientCheck=false\nAurora.Env.Override=1\nAurora.Env=") +
                                   entry.host + "\nLocalization.Locale=koKR\n");
    }
    for (const QString &locale : knownLocales())
        QVERIFY(clientConfigText(Region::Us, locale, {}).ok());
    QCOMPARE(knownLocales().size(), 15);
}

void TestGame::clientConfigRefusesUnknownValues()
{
    QVERIFY(!regionFromName(u"EU"));
    QVERIFY(!regionFromName(u"cn"));
    QVERIFY(!regionFromName(u""));
    for (const QString &locale : {QStringLiteral("enus"), QStringLiteral("xxXX"), QStringLiteral(""),
                                  QStringLiteral("enUS\nAurora.Env=evil")}) {
        const auto text = clientConfigText(Region::Eu, locale, {});
        QVERIFY(!text.ok());
        QVERIFY(text.failure().kind == GameError::Unsupported);
    }
    QTemporaryDir game;
    QVERIFY(!writeClientConfig(game.path(), Region::Eu, u"xxXX").ok());
    QVERIFY(!QFileInfo::exists(clientConfigPath(game.path())));
}

void TestGame::clientConfigKeepsUserEntries()
{
    const QByteArray existing = "Aurora.ClientCheck=false\n"
                                "Aurora.Env.Override=1\n"
                                "Aurora.Env=eu.actual.battle.net\n"
                                "Localization.Locale=enUS\n"
                                "Aurora.Port=1119\r\n"
                                "\n"
                                " aurora.env = custom.example\n"
                                "Localization.OverrideBnetLocale=true\n"
                                "a line without an equals sign\n"
                                "Aurora.Env.DisableOverrideOnDevices=1";
    const QByteArray expected = "Aurora.ClientCheck=false\n"
                                "Aurora.Env.Override=1\n"
                                "Aurora.Env=us.actual.battle.net\n"
                                "Localization.Locale=deDE\n"
                                "Aurora.Port=1119\n"
                                "Localization.OverrideBnetLocale=true\n"
                                "a line without an equals sign\n"
                                "Aurora.Env.DisableOverrideOnDevices=1\n";
    const auto text = clientConfigText(Region::Us, u"deDE", existing);
    QVERIFY(text.ok());
    QCOMPARE(text.value(), expected);

    // Regenerating again changes nothing; switching back keeps the extras.
    const auto again = clientConfigText(Region::Us, u"deDE", text.value());
    QVERIFY(again.ok());
    QCOMPARE(again.value(), expected);
    const auto back = clientConfigText(Region::Eu, u"enUS", again.value());
    QVERIFY(back.ok());
    QCOMPARE(back.value(), referenceClientConfig + "Aurora.Port=1119\nLocalization.OverrideBnetLocale=true\n"
                                                   "a line without an equals sign\n"
                                                   "Aurora.Env.DisableOverrideOnDevices=1\n");

    // Stray carriage returns before a line end are line-end bytes too: the
    // result has LF line ends only and a second regeneration changes
    // nothing (found by fuzz_gamefiles: "x\r\r\n" came out as "x\r\n").
    const auto stray = clientConfigText(Region::Eu, u"enUS", "Aurora.Port=1119\r\r\nA=1\r\r\r\nB=2\r");
    QVERIFY(stray.ok());
    QCOMPARE(stray.value(), referenceClientConfig + "Aurora.Port=1119\nA=1\nB=2\n");
    const auto strayAgain = clientConfigText(Region::Eu, u"enUS", stray.value());
    QVERIFY(strayAgain.ok());
    QCOMPARE(strayAgain.value(), stray.value());

    // The same through the file.
    QTemporaryDir game;
    QVERIFY(writeRaw(clientConfigPath(game.path()), existing));
    QVERIFY(writeClientConfig(game.path(), Region::Us, u"deDE").ok());
    QCOMPARE(readAll(clientConfigPath(game.path())), expected);

    // Too large to be a client.config: refused, the file is left alone.
    const QByteArray huge(int(maxClientConfigSize) + 1, 'x');
    QVERIFY(writeRaw(clientConfigPath(game.path()), huge));
    const auto refused = writeClientConfig(game.path(), Region::Eu, u"enUS");
    QVERIFY(!refused.ok());
    QVERIFY(refused.failure().kind == GameError::TooLarge);
    QCOMPARE(readAll(clientConfigPath(game.path())).size(), huge.size());
}

void TestGame::clientConfigWriteIsAtomicAndReplacesSymlink()
{
    const UmaskScope umaskScope(077);
    QTemporaryDir game;
    QTemporaryDir elsewhere;
    const QString victim = elsewhere.filePath(QStringLiteral("victim"));
    QVERIFY(writeRaw(victim, "Aurora.Port=1\n"));
    QVERIFY(QFile::link(victim, clientConfigPath(game.path())));

    QVERIFY(writeClientConfig(game.path(), Region::Eu, u"enUS").ok());
    // The link's target was read for the user's entries but not written.
    QCOMPARE(readAll(victim), QByteArray("Aurora.Port=1\n"));
    QVERIFY(!isSymlink(clientConfigPath(game.path())));
    QCOMPARE(readAll(clientConfigPath(game.path())), referenceClientConfig + "Aurora.Port=1\n");
    QCOMPARE(modeOf(clientConfigPath(game.path())), mode_t(0644));
    QCOMPARE(QDir(game.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
             QStringList{QStringLiteral("client.config")});

    QVERIFY(!writeClientConfig(game.filePath(QStringLiteral("missing")), Region::Eu, u"enUS").ok());
}

void TestGame::gameHomeLayout()
{
    const UmaskScope umaskScope(0);
    QTemporaryDir data;
    const QString root = data.filePath(QStringLiteral("tavern/home"));
    const auto prepared = prepareGameHome(root);
    QVERIFY(prepared.ok());
    QCOMPARE(prepared->home, root);
    QCOMPARE(prepared->configHome, root + QStringLiteral("/.config"));
    QCOMPARE(prepared->cacheHome, root + QStringLiteral("/.cache"));
    QCOMPARE(prepared->dataHome, root + QStringLiteral("/.local/share"));
    QCOMPARE(prepared->stateHome, root + QStringLiteral("/.local/state"));
    for (const QString &directory : {data.filePath(QStringLiteral("tavern")), root, prepared->configHome,
                                     prepared->cacheHome, root + QStringLiteral("/.local"), prepared->dataHome,
                                     prepared->stateHome}) {
        QVERIFY2(QFileInfo(directory).isDir(), qPrintable(directory));
        QCOMPARE(modeOf(directory), mode_t(0700));
    }
    // Preparing again is harmless.
    QVERIFY(prepareGameHome(root + QStringLiteral("/")).ok());

    QVERIFY(writeRaw(data.filePath(QStringLiteral("file")), "x"));
    const auto inTheWay = prepareGameHome(data.filePath(QStringLiteral("file")));
    QVERIFY(!inTheWay.ok());
    QVERIFY(inTheWay.failure().kind == GameError::FileError);
    QVERIFY(!prepareGameHome(QStringLiteral("relative/home")).ok());
}

void TestGame::gameLaunchEnvironment()
{
    QProcessEnvironment session;
    session.insert(QStringLiteral("HOME"), QStringLiteral("/home/owner"));
    session.insert(QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral("/home/owner/.config"));
    session.insert(QStringLiteral("XDG_STATE_HOME"), QStringLiteral("/home/owner/.local/state"));
    session.insert(QStringLiteral("USER"), QStringLiteral("owner"));
    session.insert(QStringLiteral("DISPLAY"), QStringLiteral(":0"));
    session.insert(QStringLiteral("WAYLAND_DISPLAY"), QStringLiteral("wayland-1"));
    session.insert(QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("/run/user/1000"));
    session.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin"));

    const GameProfile profile =
        profileFor(QStringLiteral("/data/tavern/game"), QStringLiteral("/data/tavern/home"), QStringLiteral("fixture-11"));
    const GameLaunch launch = gameLaunch(profile, session);
    QCOMPARE(launch.program, QStringLiteral("/data/tavern/game/Bin/Hearthstone.x86_64"));
    QCOMPARE(launch.workingDirectory, QStringLiteral("/data/tavern/game"));
    QVERIFY(launch.arguments.isEmpty());

    const QProcessEnvironment &environment = launch.environment;
    QCOMPARE(environment.value(QStringLiteral("HOME")), QStringLiteral("/data/tavern/home"));
    QCOMPARE(environment.value(QStringLiteral("XDG_CONFIG_HOME")), QStringLiteral("/data/tavern/home/.config"));
    QCOMPARE(environment.value(QStringLiteral("XDG_CACHE_HOME")), QStringLiteral("/data/tavern/home/.cache"));
    QCOMPARE(environment.value(QStringLiteral("XDG_DATA_HOME")), QStringLiteral("/data/tavern/home/.local/share"));
    QCOMPARE(environment.value(QStringLiteral("XDG_STATE_HOME")), QStringLiteral("/data/tavern/home/.local/state"));
    QCOMPARE(environment.value(QStringLiteral("USER")), QStringLiteral("fixture-11"));
    QCOMPARE(environment.value(QStringLiteral("DISPLAY")), QStringLiteral(":0"));
    QCOMPARE(environment.value(QStringLiteral("WAYLAND_DISPLAY")), QStringLiteral("wayland-1"));
    QCOMPARE(environment.value(QStringLiteral("XDG_RUNTIME_DIR")), QStringLiteral("/run/user/1000"));
    QCOMPARE(environment.value(QStringLiteral("PATH")), QStringLiteral("/usr/bin"));
    QCOMPARE(environment.keys().size(), session.keys().size() + 2);

    // An empty USER is a value, not an absence: it is passed on as empty.
    const GameLaunch empty = gameLaunch(profileFor(QStringLiteral("/g"), QStringLiteral("/h"), QString()), session);
    QVERIFY(empty.environment.contains(QStringLiteral("USER")));
    QCOMPARE(empty.environment.value(QStringLiteral("USER"), QStringLiteral("<absent>")), QString());
}

void TestGame::launchAndTokenAgreeOnUser()
{
    // The game derives the key from the USER it is started with; the file
    // written for the same profile must decrypt with exactly that USER.
    QProcessEnvironment session;
    session.insert(QStringLiteral("USER"), QStringLiteral("someone-else"));
    GameDir game;
    QTemporaryDir home;
    const GameProfile profile = profileFor(game.path, home.path(), QStringLiteral("Józef-Łódź-fikcja-11"));
    auto token = tokenFromCallback(callbackFor(QStringLiteral("US-FICTIONAL-SECOND-VECTOR-000000000001")));
    QVERIFY(token.ok());
    QVERIFY(writeTokenFile(profile, token.value()).ok());

    const GameLaunch launch = gameLaunch(profile, session);
    const QString gameUser = launch.environment.value(QStringLiteral("USER"));
    QCOMPARE(gameUser, QStringLiteral("Józef-Łódź-fikcja-11"));
    const QByteArray file = readAll(tokenFilePath(launch.workingDirectory));
    QCOMPARE(decrypt(file, gameUser), QStringLiteral("US-FICTIONAL-SECOND-VECTOR-000000000001"));
    // With the session's own name it would not decrypt to the token.
    QVERIFY(decrypt(file, u"someone-else") != QStringLiteral("US-FICTIONAL-SECOND-VECTOR-000000000001"));
}

void TestGame::graphicsQualityDefault_data()
{
    QTest::addColumn<bool>("exists");
    QTest::addColumn<QByteArray>("existing");
    QTest::addColumn<bool>("changes");
    QTest::addColumn<QByteArray>("expected");

    QTest::newRow("no file") << false << QByteArray() << true << QByteArray("graphicsquality=0\n");
    QTest::newRow("empty file") << true << QByteArray() << true << QByteArray("graphicsquality=0\n");
    QTest::newRow("fresh first-start file")
        << true << QByteArray("clientOptionsVersion=2\nlaunchCount=1\nExceptionHash=\n") << true
        << QByteArray("clientOptionsVersion=2\nlaunchCount=1\nExceptionHash=\ngraphicsquality=0\n");
    QTest::newRow("no final line end") << true << QByteArray("launchCount=1") << true
                                       << QByteArray("launchCount=1\ngraphicsquality=0\n");
    QTest::newRow("user chose High") << true << QByteArray("a=1\ngraphicsquality=2\nb=2\n") << false << QByteArray();
    QTest::newRow("user chose Medium, other case") << true << QByteArray("GraphicsQuality = 1\n") << false
                                                   << QByteArray();
    QTest::newRow("unknown value is still a choice") << true << QByteArray("graphicsquality=7\n") << false
                                                     << QByteArray();
    QTest::newRow("empty value replaced in place")
        << true << QByteArray("a=1\r\ngraphicsquality=\r\nb=2\r\n") << true
        << QByteArray("a=1\r\ngraphicsquality=0\r\nb=2\r\n");
    QTest::newRow("empty value on the last line") << true << QByteArray("a=1\ngraphicsquality=") << true
                                                  << QByteArray("a=1\ngraphicsquality=0");
    QTest::newRow("empty and chosen") << true << QByteArray("graphicsquality=\ngraphicsquality=1\n") << false
                                      << QByteArray();
    QTest::newRow("similar key is not it") << true << QByteArray("graphicsqualityX=2\n") << true
                                           << QByteArray("graphicsqualityX=2\ngraphicsquality=0\n");
}

void TestGame::graphicsQualityDefault()
{
    QFETCH(bool, exists);
    QFETCH(QByteArray, existing);
    QFETCH(bool, changes);
    QFETCH(QByteArray, expected);
    const auto updated = optionsWithDefaultQuality(exists ? std::optional<QByteArray>(existing) : std::nullopt);
    QCOMPARE(updated.has_value(), changes);
    if (changes)
        QCOMPARE(*updated, expected);
}

void TestGame::graphicsQualityFile()
{
    QTemporaryDir data;
    const auto home = prepareGameHome(data.path());
    QVERIFY(home.ok());
    const QString options = optionsFilePath(home.value());
    QCOMPARE(options, data.path() + QStringLiteral("/Library/Preferences/Blizzard/Hearthstone/options.txt"));

    // First start: the directory and the file are created with Low.
    const auto first = ensureDefaultGraphicsQuality(home.value());
    QVERIFY(first.ok());
    QVERIFY(first.value() == GraphicsQualityChange::SetToLow);
    QCOMPARE(readAll(options), QByteArray("graphicsquality=0\n"));

    // The user picks High in the game; Tavern leaves it, byte for byte.
    const QByteArray chosen = "launchCount=3\ngraphicsquality=2\nsound=True\n";
    QVERIFY(writeRaw(options, chosen));
    const auto second = ensureDefaultGraphicsQuality(home.value());
    QVERIFY(second.ok());
    QVERIFY(second.value() == GraphicsQualityChange::Kept);
    QCOMPARE(readAll(options), chosen);
}

QTEST_GUILESS_MAIN(TestGame)
#include "tst_game.moc"
