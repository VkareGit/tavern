#include "commandline.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <span>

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

// Every command Tavern knows, in the order help lists them. A new command is
// one more line here and one function.
constexpr Command commands[] = {
    {QLatin1StringView("help"), QLatin1StringView("Show the commands and the options they take"), runHelp},
    {QLatin1StringView("version"), QLatin1StringView("Print Tavern's version"), runVersion},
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
