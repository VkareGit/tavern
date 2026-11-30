// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The hosts that serve the same files (the "Hosts" column of the cdns
// table, https://wowdev.wiki/TACT#HTTP_URLs, e.g. "level3.blizzard.com eu.cdn.blizzard.com"), in the
// order to try them. A host that fails in a way that says something about the
// host (down, slow, broken answers) moves to the back, so later requests stop
// paying its timeout first. Order only changes by demotion; a demoted host is
// still used when the others are excluded for a request.

#include <QList>
#include <QUrl>

#include <vector>

namespace tavern::net {

class MirrorList {
public:
    // Base URLs ("http://level3.blizzard.com"), each tried with the request
    // path appended. Order is the caller's preference.
    explicit MirrorList(QList<QUrl> bases = {});

    int size() const { return int(m_bases.size()); }
    const QUrl &base(int mirror) const { return m_bases.at(mirror); }

    // Mirror indices (into the constructor's list), best first.
    const std::vector<int> &order() const { return m_order; }

    // The best mirror not in `excluded`, or -1.
    template <typename Set>
    int best(const Set &excluded) const
    {
        for (int mirror : m_order)
            if (!excluded.contains(mirror))
                return mirror;
        return -1;
    }

    // Moves `mirror` to the back of the order.
    void demote(int mirror);

    // Base URLs in the current order, for logs and tests.
    QList<QUrl> orderedBases() const;

private:
    QList<QUrl> m_bases;
    std::vector<int> m_order;
};

} // namespace tavern::net
