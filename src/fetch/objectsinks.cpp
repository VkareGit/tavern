// SPDX-License-Identifier: GPL-3.0-or-later
#include "objectsinks.h"

#include <algorithm>

namespace tavern {

using net::NetError;

NetError netErrorOf(const Error &error)
{
    return error.kind == ErrorKind::Io ? NetError::FileError : NetError::Mismatch;
}

// --- ObjectSink -----------------------------------------------------------

ObjectSink::ObjectSink(ObjectStore &store, ObjectRequest object, std::function<void(qint64)> received)
    : m_store(store), m_object(object), m_received(std::move(received))
{
}

ObjectSink::~ObjectSink()
{
    abort();
}

NetError ObjectSink::begin(QString &message)
{
    abort();
    m_stored = false;
    auto writer = m_store.beginContent(m_object.contentKey, m_object.contentSize);
    if (!writer) {
        message = writer.error().message;
        return netErrorOf(writer.error());
    }
    m_writer = std::move(*writer);
    m_decoder = std::make_unique<BlteStreamDecoder>(
        BlteExpected{m_object.encodingKey, m_object.contentKey, m_object.encodedSize, m_object.contentSize}, *m_writer);
    m_fed = 0;
    m_failed = false;
    return NetError::None;
}

bool ObjectSink::resume(qint64 offset)
{
    return m_decoder && m_writer && !m_failed && !m_stored && offset == m_fed;
}

NetError ObjectSink::write(QByteArrayView bytes, QString &message)
{
    if (!m_decoder) {
        message = QStringLiteral("object %1: write without begin").arg(toHex(m_object.encodingKey));
        return NetError::FileError;
    }
    const Status fed = m_decoder->feed(bytes);
    m_fed += bytes.size();
    if (m_received)
        m_received(bytes.size());
    if (!fed) {
        m_failed = true;
        message = QStringLiteral("object %1: %2").arg(toHex(m_object.encodingKey), fed.error().message);
        return netErrorOf(fed.error());
    }
    return NetError::None;
}

NetError ObjectSink::end(QString &message)
{
    if (!m_decoder) {
        message = QStringLiteral("object %1: end without begin").arg(toHex(m_object.encodingKey));
        return NetError::FileError;
    }
    const auto decoded = m_decoder->finish();
    if (!decoded) {
        message = QStringLiteral("object %1: %2").arg(toHex(m_object.encodingKey), decoded.error().message);
        return netErrorOf(decoded.error());
    }
    // The decoder proved the encoding key, every chunk and the content key;
    // the writer proves the content key once more over what it wrote.
    const Status committed = m_writer->commit();
    if (!committed) {
        message = QStringLiteral("object %1: %2").arg(toHex(m_object.encodingKey), committed.error().message);
        return netErrorOf(committed.error());
    }
    m_decoder.reset();
    m_writer.reset();
    m_stored = true;
    return NetError::None;
}

void ObjectSink::abort()
{
    m_decoder.reset();
    // Deletes the temporary file unless it was committed.
    m_writer.reset();
}

// --- SpanSink -------------------------------------------------------------

SpanSink::SpanSink(QList<Member> members) : m_members(std::move(members)) {}

NetError SpanSink::begin(QString &)
{
    abort();
    m_position = 0;
    m_current = 0;
    m_failed = false;
    return NetError::None;
}

bool SpanSink::resume(qint64 offset)
{
    // The member being written goes on where it stopped; members stored
    // before stay stored, the bytes between members are skipped as before.
    if (m_failed || offset < 0 || quint64(offset) != m_position)
        return false;
    if (m_open && m_current < m_members.size()) {
        const Member &member = m_members.at(m_current);
        return member.sink->resume(qint64(m_position - member.offset));
    }
    return true;
}

NetError SpanSink::write(QByteArrayView bytes, QString &message)
{
    while (!bytes.isEmpty()) {
        if (m_current >= m_members.size())
            // The Downloader holds the body to the span's length, which ends
            // with the last member; bytes past it cannot come.
            return NetError::None;
        Member &member = m_members[m_current];
        if (m_position < member.offset) {
            const auto skip = qsizetype(std::min(quint64(bytes.size()), member.offset - m_position));
            bytes = bytes.sliced(skip);
            m_position += quint64(skip);
            continue;
        }
        const auto take = qsizetype(std::min(quint64(bytes.size()), member.offset + member.size - m_position));
        // A member stored by an earlier attempt of this span is skipped.
        if (!member.sink->stored()) {
            if (!m_open) {
                const NetError begun = member.sink->begin(message);
                if (begun != NetError::None)
                    return m_failed = true, begun;
                m_open = true;
            }
            const NetError written = member.sink->write(bytes.first(take), message);
            if (written != NetError::None)
                return m_failed = true, written;
        }
        bytes = bytes.sliced(take);
        m_position += quint64(take);
        if (m_position == member.offset + member.size) {
            if (m_open) {
                m_open = false;
                const NetError ended = member.sink->end(message);
                if (ended != NetError::None)
                    return m_failed = true, ended;
            }
            ++m_current;
        }
    }
    return NetError::None;
}

NetError SpanSink::end(QString &message)
{
    for (const Member &member : std::as_const(m_members))
        if (!member.sink->stored()) {
            message = QStringLiteral("span ended before object %1").arg(toHex(member.sink->object().encodingKey));
            return NetError::LengthMismatch;
        }
    return NetError::None;
}

void SpanSink::abort()
{
    if (m_open && m_current < m_members.size())
        m_members[m_current].sink->abort();
    m_open = false;
}

// --- ProvingMemorySink ----------------------------------------------------

ProvingMemorySink::ProvingMemorySink(qint64 maxBytes, Proof proof) : m_maxBytes(maxBytes), m_proof(std::move(proof)) {}

NetError ProvingMemorySink::begin(QString &)
{
    m_body.clear();
    m_failed = false;
    return NetError::None;
}

bool ProvingMemorySink::resume(qint64 offset)
{
    return !m_failed && offset == m_body.size();
}

NetError ProvingMemorySink::write(QByteArrayView bytes, QString &message)
{
    if (m_body.size() + bytes.size() > m_maxBytes) {
        message = QStringLiteral("more than %1 bytes").arg(m_maxBytes);
        m_failed = true;
        return NetError::TooLarge;
    }
    m_body.append(bytes);
    return NetError::None;
}

NetError ProvingMemorySink::end(QString &message)
{
    const Status proven = m_proof(m_body);
    if (!proven) {
        message = proven.error().message;
        m_body.clear();
        return netErrorOf(proven.error());
    }
    return NetError::None;
}

void ProvingMemorySink::abort()
{
    m_body.clear();
}

} // namespace tavern
