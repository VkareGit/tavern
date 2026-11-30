// SPDX-License-Identifier: GPL-3.0-or-later
#include "commandline.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QJsonObject>

#include <algorithm>
#include <span>

#include "installplan.h"
#include "objectstore.h"
#include "tactsource.h"
#include "version.h"

namespace tavern {

namespace {

using Invocation = CommandContext;

struct Command {
    QLatin1StringView name;
    QLatin1StringView summary;
    int (*run)(const Invocation &invocation);
    std::span<const CommandOption> options{};
};

int fail(const Invocation &invocation, const QString &message, const QJsonObject &details = {})
{
    if (invocation.json) {
        QJsonObject object = details;
        object.insert(QStringLiteral("error"), message);
        invocation.err << QJsonDocument(object).toJson(QJsonDocument::Compact) << '\n';
    } else {
        invocation.err << "tavern: " << message << '\n';
    }
    invocation.err.flush();
    return 1;
}

// Prints a successful result: the JSON object with --json, the text otherwise.
int succeed(const Invocation &invocation, const QJsonObject &json, const QString &text)
{
    if (invocation.json)
        invocation.out << QJsonDocument(json).toJson(QJsonDocument::Compact) << '\n';
    else
        invocation.out << text;
    invocation.out.flush();
    return 0;
}

// Commands that take no arguments refuse extra ones rather than ignore them,
// so a mistyped option is never silently dropped.
bool refuseArguments(const Invocation &invocation, QLatin1StringView command, int *status)
{
    if (invocation.arguments.isEmpty())
        return false;
    *status = fail(invocation, QStringLiteral("'%1' takes no arguments, got '%2'")
                                   .arg(command, invocation.arguments.join(QLatin1Char(' '))));
    return true;
}

int runVersion(const Invocation &invocation);
int runHelp(const Invocation &invocation);
// The extra commands of the running command line, for help to list, and
// the work of `version --check`; set by runCommandLine before any command
// runs.
std::span<const ExtraCommand> extraCommands;
VersionCheck versionCheckWork = nullptr;
int runPlan(const Invocation &invocation);
int runStore(const Invocation &invocation);

constexpr CommandOption planOptions[] = {
    {QLatin1StringView("--region"), QLatin1StringView("R"), QLatin1StringView("the region of the build: eu, us, kr, cn (required)")},
    {QLatin1StringView("--locale"), QLatin1StringView("L"), QLatin1StringView("the language, e.g. enUS, plPL (required)")},
    {QLatin1StringView("--fixtures"), QLatin1StringView("DIR"),
     QLatin1StringView("a recorded build (build/recordings/<build>), read instead of the network (required)")},
};
constexpr CommandOption versionOptions[] = {
    {QLatin1StringView("--check"), {},
     QLatin1StringView("ask the project's page on GitHub whether a newer Tavern is out; exit 0 this one is the newest, "
                       "3 a newer one is out (its version and release page are printed), 1 the check failed")},
    {QLatin1StringView("--api-url"), QLatin1StringView("URL"),
     QLatin1StringView("--check, testing aid: this GitHub API instead of api.github.com (https, or http to this machine)")},
};
constexpr CommandOption storeOptions[] = {
    {QLatin1StringView("status"), {}, QLatin1StringView("what the store holds")},
    {QLatin1StringView("prune"), {}, QLatin1StringView("delete everything but the kept configurations")},
    {QLatin1StringView("verify"), {}, QLatin1StringView("hash every stored object")},
    {QLatin1StringView("--store"), QLatin1StringView("DIR"), QLatin1StringView("the store (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file that names the Tavern folder")},
    {QLatin1StringView("--keep-build"), QLatin1StringView("KEY"), QLatin1StringView("prune: the build configuration to keep")},
    {QLatin1StringView("--keep-cdn"), QLatin1StringView("KEY"), QLatin1StringView("prune: the CDN configuration to keep")},
};

// Every command Tavern knows, in the order help lists them. A new command is
// one more line here and one function.
constexpr Command commands[] = {
    {QLatin1StringView("help"), QLatin1StringView("Show the commands and the options they take"), runHelp},
    {QLatin1StringView("version"), QLatin1StringView("Print Tavern's version (--check: whether a newer one is out)"), runVersion,
     versionOptions},
    {QLatin1StringView("plan"), QLatin1StringView("List the files an install needs, from a recorded build"), runPlan, planOptions},
    {QLatin1StringView("store"), QLatin1StringView("The download store: status | prune | verify"), runStore, storeOptions},
};

int runVersion(const Invocation &invocation)
{
    if (invocation.arguments.value(0) == QLatin1StringView("--check")) {
        if (!versionCheckWork)
            return fail(invocation, QStringLiteral("this program cannot check for a newer Tavern"));
        Invocation rest{invocation.arguments.mid(1), invocation.json, invocation.out, invocation.err};
        return versionCheckWork(rest);
    }
    int status = 0;
    if (refuseArguments(invocation, QLatin1StringView("version"), &status))
        return status;
    const QString text = QString::fromLatin1(version);
    return succeed(invocation,
                   QJsonObject{{QStringLiteral("name"), QStringLiteral("tavern")},
                               {QStringLiteral("version"), text}},
                   QStringLiteral("tavern %1\n").arg(text));
}

int runHelp(const Invocation &invocation)
{
    int status = 0;
    if (refuseArguments(invocation, QLatin1StringView("help"), &status))
        return status;

    QJsonArray list;
    QString text = QStringLiteral("Usage: tavern <command> [options] [--json]\n\n"
                                  "Installs, updates and starts Hearthstone on Linux.\n\n"
                                  "Commands:\n");
    const auto describe = [&](QLatin1StringView name, QLatin1StringView summary, std::span<const CommandOption> options) {
        QJsonArray optionList;
        text += QStringLiteral("  %1  %2\n").arg(QString(name), -10).arg(summary);
        for (const CommandOption &option : options) {
            optionList.append(QJsonObject{{QStringLiteral("name"), QString(option.name)},
                                          {QStringLiteral("argument"), QString(option.argument)},
                                          {QStringLiteral("description"), QString(option.description)}});
            const QString spelled = option.argument.isEmpty() ? QString(option.name) : QString(option.name) + u' ' + option.argument;
            text += spelled.size() <= 22 ? QStringLiteral("      %1  %2\n").arg(spelled, -22).arg(option.description)
                                         : QStringLiteral("      %1\n      %2  %3\n").arg(spelled, QString(22, u' '), option.description);
        }
        list.append(QJsonObject{{QStringLiteral("name"), QString(name)},
                                {QStringLiteral("summary"), QString(summary)},
                                {QStringLiteral("options"), optionList}});
    };
    for (const Command &command : std::span(commands))
        describe(command.name, command.summary, command.options);
    for (const ExtraCommand &command : extraCommands)
        describe(command.name, command.summary, command.options);
    text += QStringLiteral("\nOptions of every command:\n"
                           "  --json      Print the result as one JSON object (install and verify:\n"
                           "              one object per line as they go, the result last)\n"
                           "  --help      Same as 'tavern help'\n"
                           "  --version   Same as 'tavern version'\n\n"
                           "Errors go to standard error and exit with status 1 (with --json as\n"
                           "{\"error\": ...}, plus \"kind\" where the error has one).\n");
    return succeed(invocation, QJsonObject{{QStringLiteral("commands"), list}}, text);
}

// Reads `--name value` options into `values`; every name must be one of
// `known`, given once, and followed by a value.
bool readOptions(const Invocation &invocation, QLatin1StringView command, std::span<const QLatin1StringView> known,
                 QHash<QString, QString> &values, int *status)
{
    const QStringList &arguments = invocation.arguments;
    qsizetype i = 0;
    while (i < arguments.size()) {
        const QString &argument = arguments.at(i);
        const bool isKnown = std::any_of(known.begin(), known.end(), [&argument](QLatin1StringView name) { return argument == name; });
        if (!isKnown) {
            *status = fail(invocation, QStringLiteral("'%1' does not take '%2'; run 'tavern help'").arg(command, argument));
            return false;
        }
        if (values.contains(argument)) {
            *status = fail(invocation, QStringLiteral("'%1' is given twice").arg(argument));
            return false;
        }
        if (i + 1 >= arguments.size() || arguments.at(i + 1).startsWith(QLatin1Char('-'))) {
            *status = fail(invocation, QStringLiteral("'%1' needs a value").arg(argument));
            return false;
        }
        values.insert(argument, arguments.at(i + 1));
        i += 2;
    }
    return true;
}

QJsonObject planJson(const InstallPlan &plan)
{
    QJsonArray files;
    for (const PlannedFile &file : plan.files) {
        QJsonObject object{{QStringLiteral("path"), file.path},
                           {QStringLiteral("source"), file.source},
                           {QStringLiteral("rule"), QString(installRuleName(file.rule))},
                           {QStringLiteral("size"), double(file.size)},
                           {QStringLiteral("contentKey"), toHex(file.contentKey)},
                           {QStringLiteral("encodingKey"), toHex(file.encodingKey)}};
        if (file.encodedSize)
            object.insert(QStringLiteral("encodedSize"), double(*file.encodedSize));
        files.append(object);
    }
    QJsonArray dropped;
    for (const DroppedEntry &entry : plan.dropped)
        dropped.append(QJsonObject{{QStringLiteral("source"), entry.source},
                                   {QStringLiteral("rule"), QString(installRuleName(entry.rule))},
                                   {QStringLiteral("size"), double(entry.size)},
                                   {QStringLiteral("contentKey"), toHex(entry.contentKey)}});
    return QJsonObject{
        {QStringLiteral("product"), plan.product},
        {QStringLiteral("region"), plan.request.region},
        {QStringLiteral("locale"), plan.request.locale},
        {QStringLiteral("version"), plan.version.versionsName},
        {QStringLiteral("buildId"), double(plan.version.buildId)},
        {QStringLiteral("buildConfig"), toHex(plan.version.buildConfig)},
        {QStringLiteral("cdnConfig"), toHex(plan.version.cdnConfig)},
        {QStringLiteral("cdnHosts"), QJsonArray::fromStringList(plan.cdn.hosts)},
        {QStringLiteral("cdnPath"), plan.cdn.path},
        {QStringLiteral("archives"), double(plan.cdnConfig.archives.size())},
        {QStringLiteral("tags"), QJsonArray::fromStringList(plan.tags)},
        {QStringLiteral("manifestEntries"), double(plan.manifestEntries)},
        {QStringLiteral("selectedEntries"), double(plan.selectedEntries)},
        {QStringLiteral("totals"),
         QJsonObject{{QStringLiteral("files"), double(plan.files.size())},
                     {QStringLiteral("bytes"), double(plan.installBytes())},
                     {QStringLiteral("droppedEntries"), double(plan.dropped.size())},
                     {QStringLiteral("droppedBytes"), double(plan.droppedBytes())},
                     {QStringLiteral("downloadObjects"), double(plan.downloadObjects())},
                     {QStringLiteral("downloadBytes"), double(plan.downloadBytes())}}},
        {QStringLiteral("files"), files},
        {QStringLiteral("dropped"), dropped},
    };
}

QString planText(const InstallPlan &plan)
{
    QString text;
    QTextStream out(&text);
    out << "Hearthstone " << plan.version.versionsName << " (build " << plan.version.buildId << "), region "
        << plan.request.region << ", locale " << plan.request.locale << '\n';
    out << "build config " << toHex(plan.version.buildConfig) << ", CDN config " << toHex(plan.version.cdnConfig)
        << ", CDN " << plan.cdn.hosts.join(QLatin1String(", ")) << " under " << plan.cdn.path << '\n';
    out << "manifest: " << plan.manifestEntries << " entries, " << plan.selectedEntries << " tagged "
        << plan.tags.join(QLatin1String(" + ")) << '\n';
    out << "install: " << plan.files.size() << " files, " << plan.installBytes() << " bytes; download "
        << plan.downloadObjects() << " objects, " << plan.downloadBytes() << " bytes\n";
    out << "left out: " << plan.dropped.size() << " entries, " << plan.droppedBytes() << " bytes (macOS app shell and launcher)\n";
    out << '\n';
    for (const PlannedFile &file : plan.files)
        out << file.size << '\t' << toHex(file.contentKey) << '\t' << file.path << '\n';
    out.flush();
    return text;
}

int runPlan(const Invocation &invocation)
{
    static constexpr QLatin1StringView known[] = {QLatin1StringView("--region"), QLatin1StringView("--locale"),
                                                  QLatin1StringView("--fixtures")};
    QHash<QString, QString> options;
    int status = 0;
    if (!readOptions(invocation, QLatin1StringView("plan"), std::span(known), options, &status))
        return status;
    for (const QLatin1StringView required : {QLatin1StringView("--region"), QLatin1StringView("--locale")}) {
        if (!options.contains(required))
            return fail(invocation, QStringLiteral("'plan' needs %1").arg(required));
    }
    // Downloading is not part of the engine yet, so the plan reads a build
    // recorded by bin/record-fixtures.
    if (!options.contains(QStringLiteral("--fixtures")))
        return fail(invocation, QStringLiteral("'plan' cannot download yet; pass --fixtures <dir> with a build recorded by bin/record-fixtures"));

    RecordedSource source(options.value(QStringLiteral("--fixtures")));
    const auto plan = planInstall(source, PlanRequest{options.value(QStringLiteral("--region")), options.value(QStringLiteral("--locale"))});
    if (!plan)
        return fail(invocation, plan.error().message);
    return succeed(invocation, planJson(*plan), planText(*plan));
}

QJsonObject usageJson(const StoreAreaUsage &usage)
{
    return QJsonObject{{QStringLiteral("objects"), double(usage.objects)}, {QStringLiteral("bytes"), double(usage.bytes)}};
}

QJsonObject usageJson(const StoreUsage &usage)
{
    return QJsonObject{{QStringLiteral("content"), usageJson(usage.content)},
                       {QStringLiteral("config"), usageJson(usage.config)},
                       {QStringLiteral("blte"), usageJson(usage.encoded)},
                       {QStringLiteral("index"), usageJson(usage.index)},
                       {QStringLiteral("temporary"), usageJson(usage.temporary)},
                       {QStringLiteral("strays"), usageJson(usage.strays)}};
}

QString usageText(const StoreUsage &usage)
{
    QString text;
    const auto line = [&text](const char *name, const StoreAreaUsage &area) {
        text += QStringLiteral("  %1 %2 objects, %3 bytes\n").arg(QLatin1String(name), -10).arg(area.objects).arg(area.bytes);
    };
    line("content", usage.content);
    line("config", usage.config);
    line("blte", usage.encoded);
    line("index", usage.index);
    line("temporary", usage.temporary);
    line("strays", usage.strays);
    return text;
}

// tavern store status|prune|verify [--store DIR]: the content store of
// objectstore.h. prune keeps only the metadata of the build named by
// --keep-build and --keep-cdn (both config keys), or all metadata when
// neither is given, and never any content.
int runStore(const Invocation &invocation)
{
    if (invocation.arguments.isEmpty())
        return fail(invocation, QStringLiteral("'store' needs one of: status, prune, verify"));
    const QString action = invocation.arguments.front();
    Invocation rest{invocation.arguments.mid(1), invocation.json, invocation.out, invocation.err};
    static constexpr QLatin1StringView plain[] = {QLatin1StringView("--store")};
    static constexpr QLatin1StringView pruning[] = {QLatin1StringView("--store"), QLatin1StringView("--keep-build"),
                                                    QLatin1StringView("--keep-cdn")};
    QHash<QString, QString> options;
    int status = 0;
    const bool isPrune = action == QLatin1StringView("prune");
    if (action != QLatin1StringView("status") && !isPrune && action != QLatin1StringView("verify"))
        return fail(invocation, QStringLiteral("'store' does not know '%1'; use status, prune or verify").arg(action));
    if (!readOptions(rest, QLatin1StringView("store"), isPrune ? std::span<const QLatin1StringView>(pruning) : std::span<const QLatin1StringView>(plain),
                     options, &status))
        return status;
    StoreKeep keep;
    for (const auto &[option, list] : {std::pair{QStringLiteral("--keep-build"), &keep.buildConfigs},
                                       std::pair{QStringLiteral("--keep-cdn"), &keep.cdnConfigs}}) {
        if (!options.contains(option))
            continue;
        const auto key = md5FromHex(options.value(option));
        if (!key)
            return fail(invocation, QStringLiteral("'%1' needs a 32-digit hex key").arg(option));
        list->append(*key);
    }
    const QString root = options.value(QStringLiteral("--store"), defaultStoreRoot());
    // status only reads: no lock, nothing created or cleaned.
    auto store = action == QLatin1String("status") ? ObjectStore::openReadOnly(root) : ObjectStore::open(root);
    if (!store)
        return fail(invocation, store.error().message);

    if (action == QLatin1StringView("status")) {
        const auto usage = store->usage();
        if (!usage)
            return fail(invocation, usage.error().message);
        return succeed(invocation, QJsonObject{{QStringLiteral("store"), store->root()}, {QStringLiteral("usage"), usageJson(*usage)}},
                       QStringLiteral("store %1\n").arg(store->root()) + usageText(*usage));
    }
    if (isPrune) {
        const auto pruned = store->prune(keep);
        if (!pruned)
            return fail(invocation, pruned.error().message);
        return succeed(invocation,
                       QJsonObject{{QStringLiteral("store"), store->root()},
                                   {QStringLiteral("removed"), usageJson(pruned->removed)},
                                   {QStringLiteral("kept"), usageJson(pruned->kept)}},
                       QStringLiteral("store %1\nremoved:\n").arg(store->root()) + usageText(pruned->removed) + QStringLiteral("kept:\n")
                           + usageText(pruned->kept));
    }
    const auto verified = store->verify();
    if (!verified)
        return fail(invocation, verified.error().message);
    QString text = QStringLiteral("store %1: %2 objects checked, %3 removed\n").arg(store->root()).arg(verified->checked).arg(verified->removed.size());
    for (const QString &path : verified->removed)
        text += QStringLiteral("removed %1\n").arg(path);
    return succeed(invocation,
                   QJsonObject{{QStringLiteral("store"), store->root()},
                               {QStringLiteral("checked"), double(verified->checked)},
                               {QStringLiteral("removed"), QJsonArray::fromStringList(verified->removed)}},
                   text);
}

const Command *findCommand(const QString &name)
{
    for (const Command &command : std::span(commands))
        if (name == command.name)
            return &command;
    return nullptr;
}

} // namespace

int commandFailed(const CommandContext &context, const QString &message)
{
    return fail(context, message);
}

int commandFailed(const CommandContext &context, const QString &message, const QJsonObject &details)
{
    return fail(context, message, details);
}

int commandSucceeded(const CommandContext &context, const QJsonObject &json, const QString &text)
{
    return succeed(context, json, text);
}

int runCommandLine(const QStringList &arguments, QTextStream &out, QTextStream &err, std::span<const ExtraCommand> extra,
                   VersionCheck versionCheck)
{
    extraCommands = extra;
    versionCheckWork = versionCheck;
    // --json may stand anywhere and also decides how errors are reported, so
    // it is looked for before anything else can fail.
    Invocation invocation{{}, arguments.contains(QLatin1StringView("--json")), out, err};
    QString name;

    // The first other word names the command; --help and --version are
    // spellings of the help and version commands. An option before the
    // command is an error rather than something to guess about.
    for (const QString &argument : arguments) {
        if (argument == QLatin1StringView("--json")) {
            continue;
        } else if (!name.isEmpty()) {
            invocation.arguments.append(argument);
        } else if (argument == QLatin1StringView("--help") || argument == QLatin1StringView("-h")) {
            name = QStringLiteral("help");
        } else if (argument == QLatin1StringView("--version")) {
            name = QStringLiteral("version");
        } else if (argument.startsWith(QLatin1Char('-'))) {
            return fail(invocation, QStringLiteral("unknown option '%1'; run 'tavern help' for the list").arg(argument));
        } else {
            name = argument;
        }
    }

    // With nothing to do, show what can be done.
    if (name.isEmpty())
        name = QStringLiteral("help");

    if (const Command *command = findCommand(name))
        return command->run(invocation);
    for (const ExtraCommand &command : extra)
        if (name == command.name)
            return command.run(invocation);
    return fail(invocation, QStringLiteral("unknown command '%1'; run 'tavern help' for the list").arg(name));
}

} // namespace tavern
