// SPDX-License-Identifier: GPL-3.0-or-later
#include "fakebackend.h"

#include "tavernrelease.h"

#include <QFile>
#include <QJsonDocument>
#include <QMetaEnum>
#include <QSet>

#include <algorithm>

namespace tavern::app {

namespace {

const QStringList handlerNames{"start", "install", "verify", "cancelInstall", "logIn",
                               "cancelLogIn", "logOut", "play", "stop", "checkFolder", "chooseFolder",
                               "keepFound", "moveFolder", "cancelMove",
                               "forgetMove", "findMissing", "replaceMissing", "selfInstall", "selfRemove",
                               "tavernUpdate", "cancelTavernUpdate", "checkTavern"};

const QStringList folderTextKeys{"current", "proposed", "candidate", "candidatePath", "real", "foundFolder", "foundVersion",
                                 "failure", "failureDetail", "movedNote", "pendingWaitingFor", "pendingLeftBehind", "pendingDetail",
                                 "missingDetail", "suggestion", "suggestionPath", "movedFrom"};
const QStringList folderListKeys{"kept", "movedKept"};
const QStringList folderFlagKeys{"firstRun", "custom", "temporary", "holdsGame", "found", "foundLogin", "moving", "moveCopies", "moved",
                                 "pendingMove", "missing"};
const QStringList folderCountKeys{"freeBytes", "neededBytes", "downloadBytes", "moveDone", "moveTotal"};

template <typename Enum>
bool parseEnum(const QJsonValue &value, Enum *out)
{
    if (!value.isString())
        return false;
    bool ok = false;
    const int parsed = QMetaEnum::fromType<Enum>().keyToValue(value.toString().toLatin1().constData(), &ok);
    if (ok && out)
        *out = Enum(parsed);
    return ok;
}

// Counts in a script are whole, non-negative and fit in 53 bits, so they
// survive the trip through a JSON double unchanged.
bool isCount(const QJsonValue &value)
{
    if (!value.isDouble())
        return false;
    const double d = value.toDouble();
    return d >= 0 && d <= 9007199254740992.0 && d == double(qint64(d));
}

} // namespace

FakeBackend::FakeBackend(QObject *parent) : Backend(parent)
{
    settings()->load({}, gameLocales());
    applyFolder({});
    applyThisTavern({});
    // Installing and removing Tavern run the scripts' "selfInstall" and
    // "selfRemove" handlers; the calls say which removal was asked for.
    thisTavern()->setWorker([this](ThisTavern::Work work) {
        if (work == ThisTavern::Work::RemovingWithGame)
            m_calls.append("selfRemoveWithGame");
        call(work == ThisTavern::Work::Installing || work == ThisTavern::Work::Updating ? "selfInstall" : "selfRemove");
    });
    // Updating Tavern itself runs "tavernUpdate", Cancel "cancelTavernUpdate";
    // the restart that follows a done update is only noted.
    tavernUpdate()->setWorker([this] { call("tavernUpdate"); }, [this] { call("cancelTavernUpdate"); });
    connect(tavernUpdate(), &TavernUpdate::restartWanted, this, [this] { m_calls.append("restartTavern"); });
}

QStringList FakeBackend::gameLocales()
{
    return {"deDE", "enGB", "enUS", "esES", "esMX", "frFR", "itIT", "jaJP",
            "koKR", "plPL", "ptBR", "ruRU", "thTH", "zhCN", "zhTW"};
}

void FakeBackend::writeSettings(const SettingsValues &values)
{
    // At once, as a disk that never waits would.
    if (m_writeFailure.isEmpty())
        m_written.append(values);
    settingsWritten(m_writeFailure);
}

namespace {

const QStringList settingsTextKeys{"region", "gameLocale", "commandPrefix", "environment", "illustration", "windowSize"};
const QStringList settingsBoolKeys{"updateBeforePlaying", "vsync", "closeOnLaunch", "firelight", "loginPageStyle",
                                   "tavernReleaseNotice"};

} // namespace

QString FakeBackend::checkSettings(const QJsonObject &settings)
{
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        const QString &key = it.key();
        if (key == "unreadable" || key == "failWrites") {
            if (!it.value().isString())
                return QString("\"%1\" in settings is not a string").arg(key);
        } else if (key == "values") {
            if (!it.value().isObject())
                return "\"values\" in settings is not an object";
            const QJsonObject values = it.value().toObject();
            for (auto v = values.begin(); v != values.end(); ++v) {
                const QString &name = v.key();
                bool ok = false;
                if (settingsTextKeys.contains(name))
                    ok = v.value().isString();
                else if (settingsBoolKeys.contains(name))
                    ok = v.value().isBool();
                else if (name == "graphicsQuality")
                    ok = parseEnum<SettingsValues::GraphicsQuality>(v.value(), nullptr);
                else if (name == "frameRateLimit")
                    ok = isCount(v.value());
                else if (name == "screenMode")
                    ok = parseEnum<SettingsValues::ScreenMode>(v.value(), nullptr);
                else if (name == "game") {
                    ok = v.value().isObject();
                    const QJsonObject game = v.value().toObject();
                    for (auto g = game.begin(); ok && g != game.end(); ++g)
                        ok = g.value().isDouble() && Settings::gameValueValid(g.key(), g.value().toInt());
                } else
                    return QString("unknown setting \"%1\"").arg(name);
                if (!ok)
                    return QString("bad value for setting \"%1\"").arg(name);
            }
        } else {
            return QString("unknown field \"%1\" in settings").arg(key);
        }
    }
    return {};
}

void FakeBackend::applySettings(const QJsonObject &step)
{
    if (step.contains("failWrites"))
        m_writeFailure = step.value("failWrites").toString();
    if (!step.contains("values") && !step.contains("unreadable"))
        return;
    SettingsValues next = settings()->values();
    const QJsonObject values = step.value("values").toObject();
    auto text = [&values](const char *key, QString &into) {
        if (values.contains(key))
            into = values.value(key).toString();
    };
    auto flag = [&values](const char *key, bool &into) {
        if (values.contains(key))
            into = values.value(key).toBool();
    };
    text("region", next.region);
    text("gameLocale", next.gameLocale);
    text("commandPrefix", next.commandPrefix);
    text("environment", next.environment);
    text("illustration", next.illustration);
    flag("updateBeforePlaying", next.updateBeforePlaying);
    flag("vsync", next.vsync);
    flag("closeOnLaunch", next.closeOnLaunch);
    flag("firelight", next.firelight);
    parseEnum<SettingsValues::GraphicsQuality>(values.value("graphicsQuality"), &next.graphicsQuality);
    if (values.contains("frameRateLimit"))
        next.frameRateLimit = values.value("frameRateLimit").toInt();
    text("windowSize", next.windowSize);
    flag("loginPageStyle", next.loginPageStyle);
    flag("tavernReleaseNotice", next.tavernReleaseNotice);
    parseEnum<SettingsValues::ScreenMode>(values.value("screenMode"), &next.screenMode);
    if (values.contains("game")) {
        next.game.clear();
        const QJsonObject game = values.value("game").toObject();
        for (auto g = game.begin(); g != game.end(); ++g)
            next.game.insert(g.key(), g.value().toInt());
    }
    settings()->load(next, gameLocales(), step.value("unreadable").toString());
}

FakeBackend::~FakeBackend() = default;

QString FakeBackend::checkSet(const QJsonObject &set)
{
    static const QSet<QString> counts{"bytesDone", "bytesTotal", "filesDone", "filesTotal", "bytesPerSecond"};
    for (auto it = set.begin(); it != set.end(); ++it) {
        const QString &key = it.key();
        const QJsonValue value = it.value();
        bool ok = true;
        if (key == "install")
            ok = parseEnum<InstallState>(value, nullptr);
        else if (key == "login")
            ok = parseEnum<LoginState>(value, nullptr);
        else if (key == "game")
            ok = parseEnum<GameState>(value, nullptr);
        else if (key == "installedVersion" || key == "availableVersion")
            ok = value.isString();
        else if (key == "progressStage")
            ok = parseEnum<ProgressStage>(value, nullptr);
        else if (key == "loginRefused")
            ok = value.isBool();
        else if (counts.contains(key))
            ok = isCount(value);
        else
            return QString("unknown field \"%1\" in set").arg(key);
        if (!ok)
            return QString("bad value for \"%1\" in set").arg(key);
    }
    return {};
}

QString FakeBackend::checkStep(const QJsonValue &value)
{
    if (!value.isObject())
        return "a step is not an object";
    const QJsonObject step = value.toObject();
    for (auto it = step.begin(); it != step.end(); ++it) {
        const QString &key = it.key();
        const QJsonValue field = it.value();
        if (key == "after") {
            if (!isCount(field))
                return "\"after\" is not a whole number of milliseconds";
        } else if (key == "set") {
            if (!field.isObject())
                return "\"set\" is not an object";
            if (const QString problem = checkSet(field.toObject()); !problem.isEmpty())
                return problem;
        } else if (key == "ramp") {
            const QJsonObject ramp = field.toObject();
            if (!field.isObject() || !isCount(ramp.value("ms")) || !isCount(ramp.value("ticks")) ||
                ramp.value("ticks").toInt() < 1)
                return "\"ramp\" needs whole \"ms\" and \"ticks\" (at least 1)";
            for (auto r = ramp.begin(); r != ramp.end(); ++r)
                if (r.key() != "ms" && r.key() != "ticks" &&
                    ((r.key() != "bytesDone" && r.key() != "filesDone") || !isCount(r.value())))
                    return QString("bad field \"%1\" in ramp").arg(r.key());
        } else if (key == "error") {
            const QJsonObject error = field.toObject();
            if (!field.isObject() || !parseEnum<ErrorKind>(error.value("kind"), nullptr) ||
                !error.value("message").isString() || error.size() != 2)
                return "\"error\" needs a known \"kind\" and a \"message\"";
        } else if (key == "settings") {
            if (!field.isObject())
                return "\"settings\" is not an object";
            if (const QString problem = checkSettings(field.toObject()); !problem.isEmpty())
                return problem;
        } else if (key == "folder") {
            if (!field.isObject())
                return "\"folder\" is not an object";
            const QJsonObject folder = field.toObject();
            for (auto f = folder.begin(); f != folder.end(); ++f) {
                const QString &name = f.key();
                bool ok = false;
                if (folderTextKeys.contains(name))
                    ok = f.value().isString();
                else if (folderFlagKeys.contains(name))
                    ok = f.value().isBool();
                else if (folderCountKeys.contains(name))
                    ok = isCount(f.value());
                else if (folderListKeys.contains(name))
                    ok = f.value().isArray() && std::ranges::all_of(f.value().toArray(), [](const QJsonValue &v) { return v.isString(); });
                else if (name == "purpose")
                    ok = parseEnum<FolderState::Purpose>(f.value(), nullptr);
                else if (name == "finding" || name == "warning")
                    ok = parseEnum<FolderState::Finding>(f.value(), nullptr);
                else if (name == "checking")
                    ok = f.value().isBool();
                else if (name == "moveStage")
                    ok = parseEnum<FolderState::MoveStage>(f.value(), nullptr);
                else
                    return QString("unknown field \"%1\" in folder").arg(name);
                if (!ok)
                    return QString("bad value for folder field \"%1\"").arg(name);
            }
        } else if (key == "tavernRelease") {
            const QJsonObject release = field.toObject();
            if (!field.isObject())
                return "\"tavernRelease\" is not an object";
            for (auto r = release.begin(); r != release.end(); ++r) {
                if (r.key() == "checks") {
                    if (!r.value().isBool())
                        return "\"checks\" in tavernRelease is not true or false";
                } else if (r.key() == "newer") {
                    if (!r.value().isString() || (!r.value().toString().isEmpty() && !releasecheck::parseVersion(r.value().toString())))
                        return "\"newer\" in tavernRelease is not a version X.Y.Z";
                } else {
                    return QString("unknown field \"%1\" in tavernRelease").arg(r.key());
                }
            }
        } else if (key == "gameLogs") {
            if (!field.isObject())
                return "\"gameLogs\" is not an object";
            const QJsonObject logs = field.toObject();
            for (auto l = logs.begin(); l != logs.end(); ++l) {
                if (l.key() == "netLog") {
                    if (!parseEnum<NetLog>(l.value(), nullptr))
                        return "\"netLog\" in gameLogs is not a state of the switch";
                } else if (l.key() == "folder") {
                    if (!l.value().isString())
                        return "\"folder\" in gameLogs is not text";
                } else {
                    return QString("unknown field \"%1\" in gameLogs").arg(l.key());
                }
            }
        } else if (key == "tavernCheck") {
            if (!field.isObject())
                return "\"tavernCheck\" is not an object";
            const QJsonObject check = field.toObject();
            for (auto c = check.begin(); c != check.end(); ++c) {
                if (c.key() == "state") {
                    if (!parseEnum<TavernCheck>(c.value(), nullptr))
                        return "\"state\" in tavernCheck is not a state of the check";
                } else if (c.key() == "version") {
                    if (!c.value().isString() || (!c.value().toString().isEmpty() && !releasecheck::parseVersion(c.value().toString())))
                        return "\"version\" in tavernCheck is not a version X.Y.Z";
                } else {
                    return QString("unknown field \"%1\" in tavernCheck").arg(c.key());
                }
            }
        } else if (key == "thisTavern") {
            if (const QString wrong = checkThisTavern(field); !wrong.isEmpty())
                return wrong;
        } else if (key == "tavernUpdate") {
            if (!field.isObject())
                return "\"tavernUpdate\" is not an object";
            const QJsonObject fields = field.toObject();
            for (auto f = fields.begin(); f != fields.end(); ++f) {
                const QString name = f.key();
                bool ok = false;
                if (name == "stage")
                    ok = parseEnum<TavernUpdate::Stage>(f.value(), nullptr);
                else if (name == "step")
                    ok = parseEnum<TavernUpdate::Step>(f.value(), nullptr);
                else if (name == "finish")
                    ok = parseEnum<TavernUpdate::Stage>(f.value(), nullptr) && f.value().toString() != "Idle" && f.value().toString() != "Working";
                else if (name == "bytesDone" || name == "bytesTotal" || name == "bytesPerSecond")
                    ok = isCount(f.value());
                else if (name == "version")
                    ok = f.value().isString() && (f.value().toString().isEmpty() || releasecheck::parseVersion(f.value().toString()));
                else if (name == "kind" || name == "detail")
                    ok = f.value().isString();
                else
                    return QString("unknown field \"%1\" in tavernUpdate").arg(name);
                if (!ok)
                    return QString("bad value for tavernUpdate field \"%1\"").arg(name);
            }
        } else if (key == "stop") {
            if (!field.isArray())
                return "\"stop\" is not a list";
            for (const QJsonValue name : field.toArray())
                if (!handlerNames.contains(name.toString()))
                    return QString("\"stop\" names an unknown track \"%1\"").arg(name.toString());
        } else {
            return QString("unknown field \"%1\" in a step").arg(key);
        }
    }
    return {};
}

QString FakeBackend::check(const QJsonObject &script)
{
    for (auto it = script.begin(); it != script.end(); ++it) {
        if (!handlerNames.contains(it.key()))
            return QString("unknown handler \"%1\"").arg(it.key());
        if (!it.value().isArray())
            return QString("handler \"%1\" is not a list of steps").arg(it.key());
        const QJsonArray steps = it.value().toArray();
        for (qsizetype i = 0; i < steps.size(); ++i)
            if (const QString problem = checkStep(steps.at(i)); !problem.isEmpty())
                return QString("%1, step %2: %3").arg(it.key()).arg(i + 1).arg(problem);
    }
    return {};
}

QString FakeBackend::load(const QJsonObject &script)
{
    if (QString problem = check(script); !problem.isEmpty())
        return problem;
    m_script = script;
    return {};
}

QString FakeBackend::loadFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString("cannot read %1").arg(path);
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return QString("%1 is not a JSON object: %2").arg(path, error.errorString());
    return load(document.object());
}

QString FakeBackend::apply(const QJsonObject &step)
{
    if (QString problem = checkStep(step); !problem.isEmpty())
        return problem;
    if (step.contains("ramp") || step.contains("after"))
        return "apply takes no \"ramp\" or \"after\"; they need a track";
    execute(step, nullptr);
    return {};
}

void FakeBackend::begin()
{
    startTrack("start");
}

bool FakeBackend::idle() const
{
    return std::all_of(m_tracks.begin(), m_tracks.end(),
                       [](const auto &entry) { return entry.second->next >= entry.second->steps.size(); });
}

void FakeBackend::call(const QString &handler)
{
    m_calls.append(handler);
    startTrack(handler);
}

void FakeBackend::startInstall() { call("install"); }
void FakeBackend::startVerify() { call("verify"); }
void FakeBackend::cancelInstall() { call("cancelInstall"); }
void FakeBackend::setLoginProvider(std::unique_ptr<LoginProvider> provider)
{
    m_login = std::move(provider);
    if (!m_login)
        return;
    connect(m_login.get(), &LoginProvider::finished, this, [this](const LoginOutcome &outcome) {
        setLoginState(outcome.end == LoginOutcome::End::LoggedIn ? LoginState::LoggedIn : LoginState::LoggedOut);
        // A new login is not the one the game refused.
        if (outcome.end == LoginOutcome::End::LoggedIn)
            setLoginRefused(false);
        if (outcome.end == LoginOutcome::End::Failed && !outcome.explained)
            reportError(ErrorKind::Login, outcome.message);
    });
    emit stateChanged();
}

void FakeBackend::logIn()
{
    if (!m_login) {
        call("logIn");
        return;
    }
    m_calls.append("logIn");
    setLoginState(LoginState::LoggingIn);
    m_login->start();
}

void FakeBackend::cancelLogIn()
{
    if (!m_login) {
        call("cancelLogIn");
        return;
    }
    m_calls.append("cancelLogIn");
    m_login->cancel();
}
void FakeBackend::logOut() { call("logOut"); }
void FakeBackend::play() { call("play"); }
void FakeBackend::stop() { call("stop"); }

void FakeBackend::startTrack(const QString &name)
{
    // Starting a handler again replaces its earlier run, as a second click
    // on a real command would restart it.
    auto &slot = m_tracks[name];
    if (!slot) {
        slot = std::make_unique<Track>();
        slot->timer.setSingleShot(true);
        connect(&slot->timer, &QTimer::timeout, this, [this, name] { runNext(name); });
    }
    slot->timer.stop();
    slot->steps = m_script.value(name).toArray();
    slot->next = 0;
    schedule(*slot);
}

void FakeBackend::stopTrack(const QString &name)
{
    const auto found = m_tracks.find(name);
    if (found == m_tracks.end())
        return;
    found->second->timer.stop();
    found->second->next = found->second->steps.size();
}

void FakeBackend::schedule(Track &track)
{
    if (track.next >= track.steps.size())
        return;
    track.timer.start(track.steps.at(track.next).toObject().value("after").toInt(0));
}

void FakeBackend::runNext(const QString &name)
{
    Track *track = m_tracks.at(name).get();
    if (track->next >= track->steps.size())
        return;
    const QJsonObject step = track->steps.at(track->next).toObject();
    ++track->next;
    execute(step, track);
    schedule(*track);
}

void FakeBackend::applyFolder(const QJsonObject &fields)
{
    // The whole folder state, over its defaults: a chosen folder, nothing
    // looked at, no move.
    FolderState &state = *folder();
    const auto text = [&fields](const char *key, const QString &fallback = {}) {
        return fields.contains(key) ? fields.value(key).toString() : fallback;
    };
    const auto flag = [&fields](const char *key) { return fields.value(key).toBool(); };
    const auto list = [&fields](const char *key) {
        QStringList names;
        for (const QJsonValue &value : fields.value(key).toArray())
            names << value.toString();
        return names;
    };
    state.setWhere(FolderState::Where{flag("firstRun"), flag("custom"), text("current", "~/Games/Tavern"),
                                      text("proposed", "~/Games/Tavern"), flag("temporary")});
    state.setFound(FolderState::Found{flag("found"), text("foundFolder"), text("foundVersion"), flag("foundLogin")});
    FolderState::Purpose purpose = FolderState::Purpose::Choose;
    parseEnum<FolderState::Purpose>(fields.value("purpose"), &purpose);
    if (fields.contains("candidate")) {
        if (flag("checking")) {
            state.setChecking(text("candidate"), text("candidatePath", text("candidate")), purpose);
        } else {
            FolderState::Check check;
            check.candidate = text("candidate");
            check.candidatePath = text("candidatePath", check.candidate);
            check.realPath = text("real");
            parseEnum<FolderState::Finding>(fields.value("finding"), &check.finding);
            parseEnum<FolderState::Finding>(fields.value("warning"), &check.warning);
            check.freeBytes = fields.contains("freeBytes") ? fields.value("freeBytes").toDouble() : -1;
            check.neededBytes = fields.value("neededBytes").toDouble();
            check.downloadBytes = fields.value("downloadBytes").toDouble();
            check.holdsGame = flag("holdsGame");
            check.kept = list("kept");
            check.suggestion = text("suggestion");
            check.suggestionPath = text("suggestionPath", check.suggestion);
            state.setCheck(check, purpose);
        }
    } else {
        state.forget();
    }
    state.setMoving(flag("moving"), flag("moveCopies"));
    FolderState::MoveStage stage = FolderState::MoveStage::Preparing;
    parseEnum<FolderState::MoveStage>(fields.value("moveStage"), &stage);
    state.setMoveProgress(stage, fields.value("moveDone").toDouble(), fields.value("moveTotal").toDouble());
    state.setFailure(text("failure"), text("failureDetail"));
    state.setMoved(flag("moved"), text("movedNote"), list("movedKept"), text("movedFrom"));
    state.setPending(FolderState::Pending{flag("pendingMove"), text("pendingWaitingFor"), text("pendingLeftBehind"), text("pendingDetail")});
    state.setMissing(flag("missing"), text("missingDetail"));
}

void FakeBackend::openAddress(const QUrl &url)
{
    m_opened.append(url);
}

void FakeBackend::tavernReleaseDismissed(const QString &version)
{
    m_dismissedReleases.append(version);
    setTavernRelease(tavernReleaseChecks(), {}, {});
}

void FakeBackend::startTavernCheck()
{
    call("checkTavern");
}

void FakeBackend::changeNetLog(bool on)
{
    setGameLogs(on ? NetLog::On : NetLog::Off, logsFolder(), logsFolderShown());
    call(on ? "netLogOn" : "netLogOff");
}

void FakeBackend::showLogsFolder()
{
    call("openLogs");
}

void FakeBackend::checkFolder(const QString &, FolderState::Purpose) { call("checkFolder"); }
void FakeBackend::chooseFolder(const QString &) { call("chooseFolder"); }
void FakeBackend::keepEarlierInstall() { call("keepFound"); }
void FakeBackend::moveFolder(const QString &) { call("moveFolder"); }
void FakeBackend::cancelFolderMove() { call("cancelMove"); }
void FakeBackend::forgetFolderMove() { call("forgetMove"); }
void FakeBackend::findMissingFolder(const QString &) { call("findMissing"); }
void FakeBackend::replaceMissingFolder(const QString &) { call("replaceMissing"); }

void FakeBackend::execute(const QJsonObject &step, Track *track)
{
    if (step.contains("folder"))
        applyFolder(step.value("folder").toObject());
    if (step.contains("settings"))
        applySettings(step.value("settings").toObject());
    if (step.contains("tavernRelease")) {
        // A newer version's page is built as the real one is, under the
        // project's address.
        const QJsonObject release = step.value("tavernRelease").toObject();
        const auto version = releasecheck::parseVersion(release.value("newer").toString());
        setTavernRelease(release.value("checks").toBool(true), version ? version->text() : QString(),
                         version ? releasecheck::releasePage(releasecheck::builtInProject(), *version) : QUrl());
    }
    if (step.contains("tavernCheck")) {
        const QJsonObject check = step.value("tavernCheck").toObject();
        TavernCheck state = TavernCheck::Idle;
        if (check.contains("state"))
            parseEnum<TavernCheck>(check.value("state"), &state);
        setTavernCheck(state, check.value("version").toString());
    }
    if (step.contains("gameLogs")) {
        const QJsonObject logs = step.value("gameLogs").toObject();
        NetLog state = NetLog::Unknown;
        parseEnum<NetLog>(logs.value("netLog"), &state);
        setGameLogs(state, logs.value("folder").toString());
    }
    if (step.contains("thisTavern"))
        applyThisTavern(step.value("thisTavern").toObject());
    if (step.contains("tavernUpdate"))
        applyTavernUpdate(step.value("tavernUpdate").toObject());
    if (step.contains("set"))
        applySet(step.value("set").toObject());
    if (step.contains("error")) {
        const QJsonObject error = step.value("error").toObject();
        ErrorKind kind = ErrorKind::Internal;
        parseEnum<ErrorKind>(error.value("kind"), &kind);
        reportError(kind, error.value("message").toString());
    }
    if (step.contains("ramp") && track) {
        // The ramp becomes ordinary "set" steps right after this one, so it
        // starts from wherever the progress is when the step runs.
        const QJsonObject ramp = step.value("ramp").toObject();
        const int ticks = ramp.value("ticks").toInt();
        const int interval = ramp.value("ms").toInt() / ticks;
        const Progress from = progress();
        const qint64 bytesTo = ramp.contains("bytesDone") ? qint64(ramp.value("bytesDone").toDouble()) : from.bytesDone;
        const qint64 filesTo = ramp.contains("filesDone") ? qint64(ramp.value("filesDone").toDouble()) : from.filesDone;
        QJsonArray generated;
        for (int tick = 1; tick <= ticks; ++tick) {
            const double share = double(tick) / ticks;
            generated.append(QJsonObject{
                {"after", interval},
                {"set", QJsonObject{
                            {"bytesDone", double(from.bytesDone + qint64(double(bytesTo - from.bytesDone) * share))},
                            {"filesDone", double(from.filesDone + qint64(double(filesTo - from.filesDone) * share))},
                        }},
            });
        }
        for (qsizetype i = 0; i < generated.size(); ++i)
            track->steps.insert(track->next + i, generated.at(i));
    }
    // Last, so a step that ends its own track also drops a ramp it started.
    if (step.contains("stop"))
        for (const QJsonValue name : step.value("stop").toArray())
            stopTrack(name.toString());
}

void FakeBackend::applySet(const QJsonObject &set)
{
    InstallState install = installState();
    LoginState login = loginState();
    GameState game = gameState();
    parseEnum<InstallState>(set.value("install"), &install);
    parseEnum<LoginState>(set.value("login"), &login);
    parseEnum<GameState>(set.value("game"), &game);
    setVersions(set.value("installedVersion").toString(installedVersion()),
                set.value("availableVersion").toString(availableVersion()));

    Progress next = progress();
    auto count = [&set](const char *key, qint64 current) {
        return set.contains(key) ? qint64(set.value(key).toDouble()) : current;
    };
    next.bytesDone = count("bytesDone", next.bytesDone);
    next.bytesTotal = count("bytesTotal", next.bytesTotal);
    next.filesDone = count("filesDone", next.filesDone);
    next.filesTotal = count("filesTotal", next.filesTotal);
    next.bytesPerSecond = count("bytesPerSecond", next.bytesPerSecond);
    parseEnum<ProgressStage>(set.value("progressStage"), &next.stage);
    setProgress(next);
    setInstallState(install);
    setLoginState(login);
    setGameState(game);
    if (set.contains("loginRefused"))
        setLoginRefused(set.value("loginRefused").toBool());
}

QString FakeBackend::checkThisTavern(const QJsonValue &field)
{
    if (!field.isObject())
        return "\"thisTavern\" is not an object";
    static const QStringList texts{"version", "runningPath", "installedPath", "installedVersion", "failureDetail"};
    static const QStringList flags{"commandAvailable", "packageToo", "canRemove", "answered", "finish"};
    const QJsonObject fields = field.toObject();
    if (fields.contains("expect"))
        return fields.size() == 1 && fields.value("expect").isDouble() && fields.value("expect").toInt(-1) >= 0
                   ? QString()
                   : QString("\"expect\" in thisTavern takes milliseconds and stands alone");
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const QString &name = it.key();
        bool ok = true;
        if (texts.contains(name))
            ok = it.value().isString();
        else if (flags.contains(name))
            ok = it.value().isBool();
        else if (name == "leftAlone")
            ok = it.value().isArray();
        else if (name == "kind")
            ok = parseEnum<ThisTavern::Kind>(it.value(), nullptr);
        else if (name == "offer")
            ok = parseEnum<ThisTavern::Offer>(it.value(), nullptr);
        else if (name == "stage")
            ok = parseEnum<ThisTavern::Stage>(it.value(), nullptr);
        else if (name == "work")
            ok = parseEnum<ThisTavern::Work>(it.value(), nullptr);
        else
            return QString("unknown field \"%1\" in thisTavern").arg(name);
        if (!ok)
            return QString("bad value for thisTavern field \"%1\"").arg(name);
    }
    return {};
}

void FakeBackend::applyThisTavern(const QJsonObject &fields)
{
    ThisTavern *self = thisTavern();
    // "expect": the facts are being looked for, as RealBackend's check
    // does; the window waits at most that many milliseconds for a later
    // step to give them.
    if (fields.contains("expect")) {
        self->expectFacts(std::chrono::milliseconds(fields.value("expect").toInt()));
        return;
    }
    QStringList leftAlone;
    for (const QJsonValue path : fields.value("leftAlone").toArray())
        leftAlone.append(path.toString());
    // "finish": the running work ends (true: it worked), as the engine's
    // answer would end it; the facts given change with it.
    if (fields.contains("finish")) {
        ThisTavern::Facts facts{self->kind(), self->version(), self->runningPath(), self->installedPath(), self->installedVersion(),
                                self->offer(), self->commandAvailable(), self->packageToo()};
        parseEnum<ThisTavern::Kind>(fields.value("kind"), &facts.kind);
        parseEnum<ThisTavern::Offer>(fields.value("offer"), &facts.offer);
        facts.installedPath = fields.value("installedPath").toString(facts.installedPath);
        facts.installedVersion = fields.value("installedVersion").toString(facts.installedVersion);
        facts.commandAvailable = fields.value("commandAvailable").toBool(facts.commandAvailable);
        self->setFacts(facts);
        self->finished(self->work(), {fields.value("finish").toBool(), fields.value("failureDetail").toString(), leftAlone});
        return;
    }
    // Otherwise the whole state, every field not given at its default: a
    // package, nothing offered, nothing running.
    ThisTavern::Facts facts;
    parseEnum<ThisTavern::Kind>(fields.value("kind"), &facts.kind);
    parseEnum<ThisTavern::Offer>(fields.value("offer"), &facts.offer);
    facts.version = fields.value("version").toString(QString::fromLatin1(tavern::version));
    facts.runningPath = fields.value("runningPath").toString();
    facts.installedPath = fields.value("installedPath").toString();
    facts.installedVersion = fields.value("installedVersion").toString();
    facts.commandAvailable = fields.value("commandAvailable").toBool();
    facts.packageToo = fields.value("packageToo").toBool();
    self->setFacts(facts);
    ThisTavern::Stage stage = ThisTavern::Stage::Idle;
    ThisTavern::Work work = ThisTavern::Work::Installing;
    parseEnum<ThisTavern::Stage>(fields.value("stage"), &stage);
    parseEnum<ThisTavern::Work>(fields.value("work"), &work);
    self->setState(stage, work, fields.value("failureDetail").toString(), leftAlone, fields.value("answered").toBool());
    if (fields.contains("canRemove"))
        self->setCanRemove(fields.value("canRemove").toBool());
}

// "finish": the running update ends that way (Done restarts); otherwise
// the step, the progress and the end as given, each field not given as it
// is now.
void FakeBackend::applyTavernUpdate(const QJsonObject &fields)
{
    TavernUpdate *update = tavernUpdate();
    if (fields.contains("bytesDone") || fields.contains("bytesTotal") || fields.contains("bytesPerSecond"))
        update->setProgress(fields.value("bytesDone").toDouble(update->bytesDone()), fields.value("bytesTotal").toDouble(update->bytesTotal()),
                            fields.value("bytesPerSecond").toDouble(update->bytesPerSecond()));
    if (fields.contains("finish")) {
        TavernUpdate::Stage stage = TavernUpdate::Stage::Failed;
        parseEnum<TavernUpdate::Stage>(fields.value("finish"), &stage);
        update->finished(stage, fields.value("kind").toString(), fields.value("detail").toString());
        return;
    }
    if (fields.contains("stage")) {
        TavernUpdate::Stage stage = update->stage();
        TavernUpdate::Step step = update->step();
        parseEnum<TavernUpdate::Stage>(fields.value("stage"), &stage);
        parseEnum<TavernUpdate::Step>(fields.value("step"), &step);
        update->setState(stage, step, fields.value("version").toString(), fields.value("kind").toString(), fields.value("detail").toString());
    } else if (fields.contains("step")) {
        TavernUpdate::Step step = update->step();
        parseEnum<TavernUpdate::Step>(fields.value("step"), &step);
        update->setStep(step);
    }
}

} // namespace tavern::app
