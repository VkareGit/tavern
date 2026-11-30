// SPDX-License-Identifier: GPL-3.0-or-later
#include "netresult.h"

namespace tavern::net {

Disposition dispositionOf(NetError kind)
{
    switch (kind) {
    // Transient by nature: the same request may well work a moment later.
    // A short or corrupted body is counted here too, since a dropped
    // connection is the usual cause.
    case NetError::Timeout:
    case NetError::Stalled:
    case NetError::TooSlow:
    case NetError::Network:
    case NetError::ServerError:
    case NetError::LengthMismatch:
    case NetError::Mismatch:
        return Disposition::Retry;
    // The same host will give the same answer again, but another mirror may
    // have the object or behave correctly: the hosts of a region serve the
    // same files (mirrorlist.h).
    case NetError::NotFound:
    case NetError::HttpError:
    case NetError::RangeNotSatisfied:
    case NetError::TooLarge:
    case NetError::BadResponse:
        return Disposition::NextHost;
    case NetError::None:
    case NetError::Cancelled:
    case NetError::FileError:
    case NetError::InvalidRequest:
        break;
    }
    return Disposition::Stop;
}

bool demotesHost(NetError kind)
{
    switch (kind) {
    case NetError::Timeout:
    case NetError::Stalled:
    case NetError::TooSlow:
    case NetError::Network:
    case NetError::ServerError:
    case NetError::LengthMismatch:
    case NetError::Mismatch:
    case NetError::RangeNotSatisfied:
    case NetError::TooLarge:
    case NetError::BadResponse:
        return true;
    case NetError::None:
    case NetError::NotFound:
    case NetError::HttpError:
    case NetError::Cancelled:
    case NetError::FileError:
    case NetError::InvalidRequest:
        break;
    }
    return false;
}

QString nameOf(NetError kind)
{
    switch (kind) {
    case NetError::None: return QStringLiteral("ok");
    case NetError::Timeout: return QStringLiteral("timeout");
    case NetError::Stalled: return QStringLiteral("stalled");
    case NetError::TooSlow: return QStringLiteral("too-slow");
    case NetError::Network: return QStringLiteral("network");
    case NetError::ServerError: return QStringLiteral("server-error");
    case NetError::NotFound: return QStringLiteral("not-found");
    case NetError::HttpError: return QStringLiteral("http-error");
    case NetError::RangeNotSatisfied: return QStringLiteral("range-not-satisfied");
    case NetError::LengthMismatch: return QStringLiteral("length-mismatch");
    case NetError::Mismatch: return QStringLiteral("mismatch");
    case NetError::TooLarge: return QStringLiteral("too-large");
    case NetError::BadResponse: return QStringLiteral("bad-response");
    case NetError::Cancelled: return QStringLiteral("cancelled");
    case NetError::FileError: return QStringLiteral("file-error");
    case NetError::InvalidRequest: return QStringLiteral("invalid-request");
    }
    return QStringLiteral("unknown");
}

} // namespace tavern::net
