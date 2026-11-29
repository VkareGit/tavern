// tavern: installs, updates and starts Hearthstone on Linux.
//
// The program only sets up Qt and hands its arguments to the engine, with the
// installer's commands (src/install) and the launch area's (src/launch)
// added. It uses
// QCoreApplication rather than QGuiApplication, so no command needs a display
// or a platform plugin.

#include <QCoreApplication>
#include <QTextStream>

#include <cstdio>

#include <vector>

#include "commandline.h"
#include "installcommands.h"
#include "launchcommands.h"
#include "version.h"

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("tavern"));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(tavern::version));

    QStringList arguments = QCoreApplication::arguments();
    arguments.removeFirst();

    QTextStream out(stdout);
    QTextStream err(stderr);
    std::vector<tavern::ExtraCommand> commands;
    for (const auto &list : {tavern::install::installCommands(), tavern::launch::launchCommands()})
        commands.insert(commands.end(), list.begin(), list.end());
    return tavern::runCommandLine(arguments, out, err, commands);
}
