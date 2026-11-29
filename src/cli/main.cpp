// tavern: installs, updates and starts Hearthstone on Linux.
//
// The program only sets up Qt and hands its arguments to the engine, with the
// installer's commands (src/install) added. It uses
// QCoreApplication rather than QGuiApplication, so no command needs a display
// or a platform plugin.

#include <QCoreApplication>
#include <QTextStream>

#include <cstdio>

#include "commandline.h"
#include "installcommands.h"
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
    return tavern::runCommandLine(arguments, out, err, tavern::install::installCommands());
}
