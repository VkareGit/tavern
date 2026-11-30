// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Follows the language picked under Omarchy's Setup > Language, live. From
// the omarchy-app template. Catalogs are flat JSON objects from the English
// source text to its translation, one per Omarchy language code
// (i18n/pl.json), so QML keeps plain qsTr("Play"). A counted string,
// qsTr("%Ln files", "", count), maps to an object of plural forms keyed by
// CLDR category ({"one": ..., "few": ..., "many": ...}). Tests construct it
// with a temporary language file, so nothing reads the setting of the
// person running them.

#include <QFileSystemWatcher>
#include <QHash>
#include <QJsonValue>
#include <QLocale>
#include <QString>
#include <QTimer>
#include <QTranslator>

namespace tavern::app {

class Translator : public QTranslator {
    Q_OBJECT
    Q_PROPERTY(QString language READ language NOTIFY changed)

public:
    explicit Translator(const QString &languageFile = {}, const QString &catalogDirectory = ":/tavern/app/i18n",
                        QObject *parent = nullptr);

    QString language() const { return m_language; }
    bool isEmpty() const override { return m_strings.isEmpty(); }
    QString translate(const char *context, const char *sourceText, const char *disambiguation = nullptr,
                      int n = -1) const override;

    static QString readLanguage(const QString &path);
    static QString pluralCategory(const QString &language, long long count);
    static QLocale formatLocale(const QString &language);

signals:
    void changed();

private:
    void reload();

    QString m_languageFile;
    QString m_catalogDirectory;
    QString m_language;
    QHash<QString, QJsonValue> m_strings;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
};

} // namespace tavern::app
