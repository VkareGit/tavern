// SPDX-License-Identifier: GPL-3.0-or-later
#include "pagestyle.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

namespace tavern::login {

namespace {

QString safeFamily(const QString &family)
{
    QString safe;
    for (const QChar c : family)
        if (c.isLetterOrNumber() || c == QLatin1Char(' ') || c == QLatin1Char('-'))
            safe += c;
    return safe.trimmed().left(64);
}

// A JavaScript string literal for `text` (JSON's quoting is valid
// JavaScript).
QString literal(const QString &text)
{
    const QByteArray array = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    // ["..."] -> "..."
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}

// Adds a <style id=...> with `css` once and again whenever the page's own
// scripts drop it. Where a page's content security policy refuses inline
// styles the element stays empty; the same rules then go in as a
// constructed style sheet, which that policy does not cover.
QString styleScript(const char *id, const QString &css)
{
    return QStringLiteral(
               "(function () {\n"
               "  try {\n"
               "    var id = %1, css = %2;\n"
               "    var adopted = false;\n"
               "    var add = function () {\n"
               "      try {\n"
               "        if (!document.documentElement || document.getElementById(id)) return;\n"
               "        var style = document.createElement('style');\n"
               "        style.id = id;\n"
               "        style.textContent = css;\n"
               "        (document.head || document.documentElement).appendChild(style);\n"
               "        if (!adopted && (!style.sheet || style.sheet.cssRules.length === 0)\n"
               "            && typeof CSSStyleSheet === 'function' && document.adoptedStyleSheets) {\n"
               "          var sheet = new CSSStyleSheet();\n"
               "          sheet.replaceSync(css);\n"
               "          document.adoptedStyleSheets = document.adoptedStyleSheets.concat([sheet]);\n"
               "          adopted = true;\n"
               "        }\n"
               "      } catch (e) {}\n"
               "    };\n"
               "    add();\n"
               "    var watch = new MutationObserver(add);\n"
               "    watch.observe(document.documentElement, { childList: true });\n"
               "    if (document.head) watch.observe(document.head, { childList: true });\n"
               "  } catch (e) {}\n"
               "})();\n")
        .arg(literal(QString::fromLatin1(id)), literal(css));
}

} // namespace

QString colorSchemeCss()
{
    return QStringLiteral(":root { color-scheme: dark; }\n");
}

QString pageStyleCss(const QString &fontFamily)
{
    const QString family = safeFamily(fontFamily);
    const QString stack = family.isEmpty() ? QStringLiteral("sans-serif") : QStringLiteral("\"%1\", sans-serif").arg(family);
    return QStringLiteral(
               // The ground: Tavern's panel shows through.
               "html, body { background: transparent !important; }\n"
               "[class*=\"cobrandBackground\"] { display: none !important; }\n"
               // The chrome around the form: the logo above it, the footer.
               "[class*=\"pageContainer\"] > header { display: none !important; }\n"
               "body > footer, [class*=\"pageShell\"] > footer { display: none !important; }\n"
               // The running text's family.
               "body, h1, h2, h3, h4, p, label, a, span, strong, small { font-family: %1 !important; }\n")
        .arg(stack);
}

QString pageStyleScript(const QString &fontFamily)
{
    return styleScript(pageStyleId, pageStyleCss(fontFamily));
}

QString colorSchemeScript()
{
    return styleScript(colorSchemeStyleId, colorSchemeCss());
}

} // namespace tavern::login
