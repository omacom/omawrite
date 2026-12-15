#include "omarchytextscale.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringConverter>
#include <QTextStream>

OmarchyTextScale::OmarchyTextScale(QObject *parent)
    : OmarchyTextScale(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/omarchy",
                       parent) {}

OmarchyTextScale::OmarchyTextScale(const QString &configDirectory, QObject *parent)
    : QObject(parent), m_configDirectory(configDirectory) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_debounce, &QTimer::timeout, this, &OmarchyTextScale::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        watchConfig();
        m_debounce.start();
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] {
        watchConfig();
        m_debounce.start();
    });
    watchConfig();
    reload();
}

void OmarchyTextScale::watchConfig() {
    const QString configRoot = QFileInfo(m_configDirectory).absolutePath();
    const QString file = m_configDirectory + "/shell.toml";
    for (const QString &path : m_watcher.files() + m_watcher.directories())
        m_watcher.removePath(path);
    QString existingAncestor = configRoot;
    while (!QDir(existingAncestor).exists()) {
        const QString parent = QFileInfo(existingAncestor).absolutePath();
        if (parent == existingAncestor)
            break;
        existingAncestor = parent;
    }
    if (QDir(existingAncestor).exists())
        m_watcher.addPath(existingAncestor);
    if (QDir(m_configDirectory).exists())
        m_watcher.addPath(m_configDirectory);
    if (QFile::exists(file))
        m_watcher.addPath(file);
}

void OmarchyTextScale::reload() {
    const QString fileName = m_configDirectory + "/shell.toml";
    QFile file(fileName);
    qreal scale = 1.0;
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream stream(&file);
        stream.setEncoding(QStringConverter::Utf8);
        bool inFont = false;
        while (!stream.atEnd()) {
            QString line = stream.readLine().section(QLatin1Char('#'), 0, 0).trimmed();
            if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
                inFont = line.mid(1, line.size() - 2).trimmed() == QStringLiteral("font");
                continue;
            }
            if (!inFont)
                continue;
            const qsizetype equals = line.indexOf(QLatin1Char('='));
            if (equals < 0 || line.left(equals).trimmed() != QStringLiteral("base-size"))
                continue;
            bool ok = false;
            const int pixels = line.mid(equals + 1).trimmed().toInt(&ok);
            if (ok)
                scale = qBound(0.75, qreal(pixels) / 12.0, 20.0 / 12.0);
            break;
        }
    }
    if (qFuzzyCompare(m_scale, scale))
        return;
    m_scale = scale;
    emit changed();
}
