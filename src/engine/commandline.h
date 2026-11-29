#pragma once

// Tavern's command line. Everything the launcher does is a command here, run
// without a display, so scripts and the tests drive exactly the code
// the window will call.
//
// The contract every command keeps:
// - `--json` anywhere on the line switches the output to one JSON object on
//   standard output.
// - Success exits with 0. Any error exits with 1 and is reported on standard
//   error, as plain text or, with `--json`, as {"error": "..."}.

#include <QStringList>
#include <QTextStream>

namespace tavern {

// Runs one command line. `arguments` excludes the program name; output and
// errors go to the given streams so the tests can capture them.
int runCommandLine(const QStringList &arguments, QTextStream &out, QTextStream &err);

} // namespace tavern
