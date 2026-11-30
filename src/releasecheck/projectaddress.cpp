// SPDX-License-Identifier: GPL-3.0-or-later
// The project's address as this Tavern was built with it. Source:
// tavern::repositoryUrl (src/engine/version.h), the TAVERN_REPOSITORY_URL
// line of packaging/project.env; nothing here spells the address.
#include "tavernrelease.h"

#include "version.h"

namespace tavern::releasecheck {

const ProjectAddress &builtInProject()
{
    static const ProjectAddress project = [] {
        auto parsed = parseProjectAddress(QString::fromLatin1(tavern::repositoryUrl));
        if (!parsed)
            qFatal("tavern: the project address this program was built with is unusable: %s", qUtf8Printable(parsed.error().message));
        return *parsed;
    }();
    return project;
}

} // namespace tavern::releasecheck
