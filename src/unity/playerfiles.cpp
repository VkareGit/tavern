// SPDX-License-Identifier: GPL-3.0-or-later
#include "playerfiles.h"

namespace tavern::unity {

int playerFileIndex(const QString &source)
{
    for (std::size_t i = 0; i < playerFiles.size(); ++i)
        if (source == QLatin1String(playerFiles[i].source))
            return int(i);
    return -1;
}

} // namespace tavern::unity
