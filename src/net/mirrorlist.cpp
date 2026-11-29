// SPDX-License-Identifier: GPL-3.0-or-later
#include "mirrorlist.h"

#include <algorithm>

namespace tavern::net {

MirrorList::MirrorList(QList<QUrl> bases) : m_bases(std::move(bases))
{
    for (int i = 0; i < int(m_bases.size()); ++i)
        m_order.push_back(i);
}

void MirrorList::demote(int mirror)
{
    const auto it = std::find(m_order.begin(), m_order.end(), mirror);
    if (it == m_order.end())
        return;
    std::rotate(it, it + 1, m_order.end());
}

QList<QUrl> MirrorList::orderedBases() const
{
    QList<QUrl> bases;
    for (int mirror : m_order)
        bases.append(m_bases.at(mirror));
    return bases;
}

} // namespace tavern::net
