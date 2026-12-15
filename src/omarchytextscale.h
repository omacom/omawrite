#pragma once

#include <QObject>
#include <QFileSystemWatcher>
#include <QTimer>

class OmarchyTextScale : public QObject {
    Q_OBJECT
    Q_PROPERTY(qreal scale READ scale NOTIFY changed)

public:
    explicit OmarchyTextScale(QObject *parent = nullptr);
    OmarchyTextScale(const QString &configDirectory, QObject *parent = nullptr);
    qreal scale() const { return m_scale; }

signals:
    void changed();

private:
    void reload();
    void watchConfig();

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_configDirectory;
    qreal m_scale = 1.0;
};
