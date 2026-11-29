#pragma once

// Follows the Omarchy accent live, hands QML a readable colour to put on it,
// and tracks Hyprland's window rounding as `radius`. From the omarchy-app
// template, after Omacut (MIT, David Heinemeier Hansson). Tests construct it
// with a temporary theme directory and a fake hyprctl, so nothing reads the
// configuration of the person running them.

#include <QFileSystemWatcher>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>

namespace tavern::app {

class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString accent READ accent NOTIFY changed)
    Q_PROPERTY(QString accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)

public:
    // An empty directory means Omarchy's own (~/.local/state/omarchy/current);
    // an empty hyprctl means the real one, and only inside a Hyprland session.
    explicit Theme(const QString &currentDirectory = {}, QObject *parent = nullptr, const QString &hyprctl = {});
    ~Theme() override;

    QString accent() const { return m_accent; }
    QString accentForeground() const;
    int radius() const { return m_radius; }

    static QString readAccent(const QString &path);
    static constexpr const char *fallbackAccent = "#FFD60A";

signals:
    void changed();

private:
    void reload();
    void refreshRounding();

    QString m_directory;
    QString m_accent = fallbackAccent;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_hyprctl;
    int m_radius = 0;
    QProcess m_roundingProcess;
    QTimer m_roundingPoll;
    QTimer m_roundingTimeout;
};

} // namespace tavern::app
