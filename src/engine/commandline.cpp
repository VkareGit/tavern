#include "commandline.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QJsonObject>

#include <algorithm>
#include <span>

#include "installplan.h"
#include "tactsource.h"
#include "version.h"

namespace tavern {

namespace {

// What a command gets to work with: its own arguments (the command name and
// --json already removed), the output mode and the two streams.
struct Invocation {
    QStringList arguments;
    bool json = false;
    QTextStream &out;
    QTextStream &err;
};

struct Command {
    QLatin1StringView name;
    QLatin1StringView summary;
    int (*run)(const Invocation &invocation);
};

int fail(const Invocation &invocation, const QString &message)
{
    if (invocation.json)
        invocation.err << QJsonDocument(QJsonObject{{QStringLiteral("error"), message}}).toJson(QJsonDocument::Compact)
                       << '\n';
    else
        invocation.err << "tavern: " << message << '\n';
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
int runPlan(const Invocation &invocation);

// Every command Tavern knows, in the order help lists them. A new command is
// one more line here and one function.
constexpr Command commands[] = {
    {QLatin1StringView("help"), QLatin1StringView("Show the commands and the options they take"), runHelp},
    {QLatin1StringView("version"), QLatin1StringView("Print Tavern's version"), runVersion},
    {QLatin1StringView("plan"), QLatin1StringView("List the files an install needs: --region R --locale L --fixtures DIR"),
     runPlan},
};

int runVersion(const Invocation &invocation)
{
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
    QString text = QStringLiteral("Usage: tavern <command> [--json]\n\n"
                                  "Installs, updates and starts Hearthstone on Linux.\n\n"
                                  "Commands:\n");
    for (const Command &command : std::span(commands)) {
        list.append(QJsonObject{{QStringLiteral("name"), QString(command.name)},
                                {QStringLiteral("summary"), QString(command.summary)}});
        text += QStringLiteral("  %1  %2\n").arg(QString(command.name), -10).arg(command.summary);
    }
    text += QStringLiteral("\nOptions:\n"
                           "  --json      Print the result as one JSON object\n"
                           "  --help      Same as 'tavern help'\n"
                           "  --version   Same as 'tavern version'\n\n"
                           "Errors go to standard error and exit with status 1.\n");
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

const Command *findCommand(const QString &name)
{
    for (const Command &command : std::span(commands))
        if (name == command.name)
            return &command;
    return nullptr;
}

} // namespace

int runCommandLine(const QStringList &arguments, QTextStream &out, QTextStream &err)
{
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

    const Command *command = findCommand(name);
    if (command == nullptr)
        return fail(invocation, QStringLiteral("unknown command '%1'; run 'tavern help' for the list").arg(name));
    return command->run(invocation);
}

} // namespace tavern
