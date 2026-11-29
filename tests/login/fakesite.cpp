#include "fakesite.h"

#include <QRandomGenerator>
#include <QTcpSocket>

namespace tavern::test {

namespace {

QByteArray randomHex(int bytes)
{
    QByteArray raw(bytes, '\0');
    for (char &c : raw)
        c = static_cast<char>(QRandomGenerator::global()->bounded(256));
    return raw.toHex().toUpper();
}

QByteArray page(const QByteArray &title, const QByteArray &body, const QByteArray &script = {})
{
    // Light text on a transparent ground, as Blizzard's form draws it.
    return "<!doctype html><html><head><meta charset=utf-8><title>" + title
         + "</title><style>body{background:transparent;color:#eee;font-family:sans-serif;margin:40px}"
           "form{max-width:420px;margin:auto;padding:28px;border-radius:12px;background:#161a22}"
           "input{display:block;width:100%;margin:8px 0 16px;padding:10px;border-radius:6px;border:1px solid #445;"
           "background:#0b0d12;color:#eee}button{width:100%;padding:12px;border:0;border-radius:6px;"
           "background:#0074e0;color:#fff;font-weight:bold}</style></head><body>"
         + body + (script.isEmpty() ? QByteArray() : "<script>" + script + "</script>") + "</body></html>";
}

const QByteArray loginForm =
    "<form onsubmit='return false'><h1>Fake login</h1><label>E-mail or phone</label><input name=email>"
    "<label>Password</label><input name=password type=password><button>Continue</button>"
    "<p><a id=privacy target=_blank href='https://example.invalid/privacy'>Privacy Policy</a></p></form>";

} // namespace

FakeSite::FakeSite(QObject *parent) : QObject(parent)
{
    // One made-up token per variant; "plus" carries a %2B that must arrive
    // as "+" (doc-7 check 2).
    for (const char *variant : {"redirect302", "redirectjs", "windowopen", "linkclick", "idp", "plus", "accountb",
                                "browser", "wtcg", "twost", "frame"}) {
        const QByteArray token = "EU-FAKE-" + QByteArray(variant).toUpper() + "-" + randomHex(12);
        m_tokens.insert(variant, token);
    }
    m_tokens.insert("plus", "EU-FAKE+PLUS-" + randomHex(12));
    auto callback = [](const QByteArray &scheme, const QByteArray &query) {
        return scheme + "://localhost:0/?" + query;
    };
    for (const char *variant : {"redirect302", "redirectjs", "windowopen", "linkclick", "idp", "accountb", "browser",
                                "frame"})
        m_callbacks.insert(variant, callback("blizzard-hearthstone",
                                             "accountId=17&ST=" + m_tokens.value(variant) + "&flow_type=fake_login"));
    m_callbacks.insert("plus", callback("blizzard-hearthstone",
                                        "accountId=17&ST=" + QByteArray(m_tokens.value("plus")).replace("+", "%2B")
                                            + "&flow_type=fake_login"));
    m_callbacks.insert("nost", callback("blizzard-hearthstone", "accountId=17&flow_type=fake_login"));
    m_callbacks.insert("twost", callback("blizzard-hearthstone", "ST=" + m_tokens.value("twost") + "&ST="
                                                                     + m_tokens.value("twost")));
    m_callbacks.insert("wtcg", callback("wtcg", "accountId=17&ST=" + m_tokens.value("wtcg")));
}

QList<QByteArray> FakeSite::allTokenSpellings() const
{
    QList<QByteArray> all;
    for (const QByteArray &token : m_tokens) {
        all.append(token);
        all.append(QByteArray(token).replace("+", "%2B"));
        // The random part alone is unique enough to find in any output.
        all.append(token.right(24));
    }
    return all;
}

bool FakeSite::start()
{
    connect(&m_server, &QTcpServer::newConnection, this, &FakeSite::serve);
    return m_server.listen(QHostAddress::LocalHost, 0);
}

QString FakeSite::url(const QString &host, const QString &path) const
{
    return QStringLiteral("http://%1.localhost:%2%3").arg(host).arg(port()).arg(path);
}

bool FakeSite::sawHost(const QByteArray &host) const
{
    for (const SiteHit &hit : m_hits)
        if (hit.host.startsWith(host + ".localhost") || hit.host.startsWith(host + ":"))
            return true;
    return false;
}

void FakeSite::serve()
{
    while (QTcpSocket *socket = m_server.nextPendingConnection()) {
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
            QByteArray request = socket->property("request").toByteArray() + socket->readAll();
            socket->setProperty("request", request);
            const qsizetype end = request.indexOf("\r\n\r\n");
            if (end < 0)
                return;
            const QList<QByteArray> lines = request.first(end).split('\n');
            const QList<QByteArray> first = lines.value(0).trimmed().split(' ');
            SiteHit hit;
            hit.path = first.value(1);
            for (const QByteArray &line : lines.mid(1)) {
                const qsizetype colon = line.indexOf(':');
                if (colon < 0)
                    continue;
                const QByteArray name = line.first(colon).trimmed().toLower();
                const QByteArray value = line.sliced(colon + 1).trimmed();
                if (name == "host")
                    hit.host = value;
                else if (name == "cookie")
                    hit.cookie = value;
            }
            m_hits.append(hit);
            socket->write(respond(hit.host, hit.path));
            socket->disconnectFromHost();
        });
    }
}

QByteArray FakeSite::respond(const QByteArray &host, const QByteArray &rawPath)
{
    const QByteArray path = rawPath.split('?').value(0);
    const QByteArray port = QByteArray::number(m_server.serverPort());
    auto ok = [](const QByteArray &body, const QByteArray &extra = {}) {
        return "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n" + extra
             + "Content-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    };
    auto redirect = [](const QByteArray &location) {
        return "HTTP/1.1 302 Found\r\nLocation: " + location + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    };
    const QByteArray variant = path.mid(1);

    if (host.startsWith("idp.localhost"))
        return redirect(m_callbacks.value("idp"));
    if (host.startsWith("evil.localhost") || host.startsWith("account.battle.localhost"))
        return ok(page("Must not load", "<h1>This page must never be loaded</h1>"));

    if (variant == "sequence") {
        // Three logins in a row on one address: account A, a login that is
        // cancelled, account B. Each answer sets a session cookie, so the
        // next login shows whether the previous session was kept.
        const int step = m_sequenceStep++;
        const QByteArray cookie = "Set-Cookie: fakesession=" + randomHex(8) + "; Path=/\r\n";
        if (step == 1)
            return ok(page("Fake login", loginForm), cookie);
        const QByteArray location = m_callbacks.value(step == 0 ? "redirect302" : "accountb");
        return "HTTP/1.1 302 Found\r\nLocation: " + location + "\r\n" + cookie
             + "Content-Length: 0\r\nConnection: close\r\n\r\n";
    }
    if (variant == "form" || variant == "never")
        return ok(page("Fake login", loginForm), "Set-Cookie: fakesession=" + randomHex(8) + "; Path=/\r\n");
    if (variant == "redirect302" || variant == "nost" || variant == "plus" || variant == "accountb"
        || variant == "wtcg")
        return redirect(m_callbacks.value(variant));
    if (variant == "redirectjs")
        return ok(page("Fake login", loginForm,
                       "setTimeout(function(){location.replace('" + m_callbacks.value(variant) + "')},150)"));
    if (variant == "windowopen")
        return ok(page("Fake login", loginForm, "setTimeout(function(){window.open('" + m_callbacks.value(variant) + "')},150)"));
    if (variant == "linkclick")
        return ok(page("Fake login", loginForm + "<a id=done href='" + m_callbacks.value(variant) + "'>done</a>",
                       "setTimeout(function(){document.getElementById('done').click()},150)"));
    if (variant == "frame")
        return ok(page("Fake login", loginForm + "<iframe src='" + m_callbacks.value(variant) + "'></iframe>"));
    if (variant == "twost")
        return ok(page("Fake login", loginForm,
                       "setTimeout(function(){location.href='" + m_callbacks.value(variant) + "'},150)"));
    if (variant == "idp")
        return redirect("http://idp.localhost:" + port + "/signin");
    if (variant == "blocked")
        return ok(page("Fake login", loginForm,
                       "setTimeout(function(){location.href='http://evil.localhost:" + port + "/steal'},150)"));
    if (variant == "popup")
        return ok(page("Fake login", loginForm, "setTimeout(function(){document.getElementById('privacy').click()},150)"));
    if (variant == "linking")
        return redirect("http://account.battle.localhost:" + port + "/creation/flow/linking?fake=1");
    if (variant == "creation")
        return redirect("http://account.battle.localhost:" + port + "/creation/flow/creation-full");
    if (variant == "download")
        return ok(page("Fake login", loginForm + "<a id=dl href='/file.bin'>file</a>",
                       "setTimeout(function(){document.getElementById('dl').click()},150)"));
    if (variant == "file.bin") {
        const QByteArray body(4096, 'x');
        return "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; "
               "filename=fake.bin\r\nContent-Length: "
             + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    }
    return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
}

} // namespace tavern::test
