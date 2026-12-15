#include "vault.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QVariantMap>

#include <algorithm>

namespace {
const QString folderSetting = QStringLiteral("vault/folder");
const QString tabsSetting = QStringLiteral("vault/tabs");
const QString currentTabSetting = QStringLiteral("vault/currentTab");
const QString recentSetting = QStringLiteral("vault/recent");
constexpr int recentLimit = 30;

bool isMarkdown(const QString &fileName) {
    const QString suffix = QFileInfo(fileName).suffix().toLower();
    return suffix == QStringLiteral("md") || suffix == QStringLiteral("markdown");
}

bool isWordStart(const QString &text, int index) {
    if (index == 0)
        return true;
    const QChar previous = text.at(index - 1);
    const QChar current = text.at(index);
    if (!previous.isLetterOrNumber())
        return true;
    // "meetingNotes": the N starts a word too.
    return previous.isLower() && current.isUpper();
}

// The best alignment of the query in text[from..], trying every place the
// first character appears and matching the rest greedily from there. Greedy
// from a single start would score "nt" in "a note on things" by its first n.
int bestAlignment(const QString &query, const QString &text, int from, QList<int> *positions) {
    bool matched = false;
    int best = 0;
    QList<int> bestPositions;
    for (int start = from; start < text.size(); ++start) {
        if (text.at(start).toLower() != query.at(0))
            continue;
        QList<int> found{start};
        int t = start + 1;
        for (int q = 1; q < query.size(); ++q) {
            while (t < text.size() && text.at(t).toLower() != query.at(q))
                ++t;
            if (t == text.size())
                break;
            found.append(t++);
        }
        if (found.size() != query.size())
            break; // Later starts only have less text to match in.

        int score = 0;
        for (int i = 0; i < found.size(); ++i) {
            if (isWordStart(text, found.at(i)))
                score += 8;
            if (i > 0) {
                const int gap = found.at(i) - found.at(i - 1) - 1;
                // A long gap costs more than any bonus, so letters strewn
                // over a long title lose to a run of them in a folder name.
                score += gap == 0 ? 10 : -std::min(gap, 15);
            }
        }
        if (!matched || score > best) {
            matched = true;
            best = score;
            bestPositions = found;
        }
    }
    if (!matched)
        return -1;
    if (positions)
        *positions = bestPositions;
    // Negative scores are reserved for "no match".
    return std::max(best, 0);
}
} // namespace

Vault::Vault(QObject *parent, QSettings *settings)
    : QObject(parent),
      m_settings(settings ? settings : new QSettings),
      m_ownsSettings(!settings) {
    m_folder = m_settings->value(folderSetting).toString();
    if (!m_folder.isEmpty() && !QDir(m_folder).exists())
        m_folder.clear();
    m_recent = m_settings->value(recentSetting).toStringList();

    // Tabs whose files are gone are dropped rather than reopened empty.
    const QStringList saved = m_settings->value(tabsSetting).toStringList();
    const int savedCurrent = m_settings->value(currentTabSetting, 0).toInt();
    QString currentPath = saved.value(savedCurrent);
    for (const QString &path : saved) {
        if (!path.isEmpty() && QFileInfo::exists(path) && !m_tabs.contains(path))
            m_tabs.append(path);
    }
    m_currentTab = m_tabs.isEmpty() ? -1 : std::max(0, static_cast<int>(m_tabs.indexOf(currentPath)));
    rescan();
}

Vault::~Vault() {
    if (m_ownsSettings)
        delete m_settings;
}

void Vault::setFolder(const QString &folder) {
    const QString cleaned = folder.isEmpty() ? QString() : QDir(folder).absolutePath();
    if (cleaned == m_folder)
        return;
    m_folder = cleaned;
    m_settings->setValue(folderSetting, m_folder);
    rescan();
    emit folderChanged();
}

QString Vault::folderName() const {
    return m_folder.isEmpty() ? QString() : QDir(m_folder).dirName();
}

void Vault::rescan() {
    m_notes.clear();
    if (m_folder.isEmpty())
        return;

    // Hidden folders hold app state (.obsidian, .git, .trash), not notes.
    QStringList pending{m_folder};
    const QDir root(m_folder);
    while (!pending.isEmpty()) {
        const QString dir = pending.takeFirst();
        const QFileInfoList entries = QDir(dir).entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &entry : entries) {
            if (entry.fileName().startsWith(QLatin1Char('.')))
                continue;
            if (entry.isDir()) {
                // A symlinked folder could loop back on itself.
                if (!entry.isSymLink())
                    pending.append(entry.absoluteFilePath());
            } else if (isMarkdown(entry.fileName())) {
                m_notes.append(root.relativeFilePath(entry.absoluteFilePath()));
            }
        }
    }
}

int Vault::score(const QString &query, const QString &relativePath, QList<int> *positions) {
    QString needle;
    for (const QChar c : query) {
        if (!c.isSpace())
            needle.append(c.toLower());
    }
    if (needle.isEmpty())
        return 0;

    QString path = relativePath;
    if (isMarkdown(path))
        path.chop(QFileInfo(path).suffix().size() + 1);
    const int nameStart = path.lastIndexOf(QLatin1Char('/')) + 1;
    const QString name = path.mid(nameStart);

    // A match inside the file name is worth more than the same match in the
    // folders, but a tidy match in a folder still beats a scattered one in
    // the name: both are scored and the better one counts.
    QList<int> found;
    int result = bestAlignment(needle, path, 0, &found);
    if (result < 0)
        return -1;
    QList<int> inName;
    int nameResult = bestAlignment(needle, path, nameStart, &inName);
    if (nameResult >= 0) {
        nameResult += 40;
        if (name.compare(needle, Qt::CaseInsensitive) == 0)
            nameResult += 200;
        else if (name.startsWith(needle, Qt::CaseInsensitive))
            nameResult += 60;
        if (nameResult >= result) {
            result = nameResult;
            found = inName;
        }
    }
    // Shorter paths win ties, so "Inbox" ranks above "Archive/Old/Inbox copy".
    result -= std::min(static_cast<int>(path.size()) / 8, 20);
    if (positions)
        *positions = found;
    // A weak match is still a match; -1 alone means none.
    return std::max(result, 0);
}

QVariantList Vault::search(const QString &query, int limit) const {
    struct Hit {
        QString relative;
        int score;
        QList<int> positions;
    };
    QList<Hit> hits;

    if (query.trimmed().isEmpty()) {
        // Only the first `limit` are shown, so stop there; a set keeps the
        // duplicate check cheap in a large folder.
        const QSet<QString> notes(m_notes.cbegin(), m_notes.cend());
        QSet<QString> listed;
        for (const QString &path : m_recent) {
            const QString relative = relativeToFolder(path);
            if (hits.size() < limit && notes.contains(relative) && !listed.contains(relative)) {
                listed.insert(relative);
                hits.append({relative, 0, {}});
            }
        }
        for (const QString &relative : m_notes) {
            if (hits.size() >= limit)
                break;
            if (!listed.contains(relative))
                hits.append({relative, 0, {}});
        }
    } else {
        for (const QString &relative : m_notes) {
            QList<int> positions;
            const int s = score(query, relative, &positions);
            if (s >= 0)
                hits.append({relative, s, positions});
        }
        std::stable_sort(hits.begin(), hits.end(),
                         [](const Hit &a, const Hit &b) { return a.score > b.score; });
    }

    QVariantList results;
    const QDir root(m_folder);
    for (const Hit &hit : hits) {
        if (results.size() >= limit)
            break;
        QString path = hit.relative;
        if (isMarkdown(path))
            path.chop(QFileInfo(path).suffix().size() + 1);
        const int nameStart = path.lastIndexOf(QLatin1Char('/')) + 1;
        QVariantList nameMatches;
        QVariantList folderMatches;
        for (const int position : hit.positions) {
            if (position >= nameStart)
                nameMatches.append(position - nameStart);
            else
                folderMatches.append(position);
        }
        QVariantMap entry;
        entry.insert(QStringLiteral("path"), root.absoluteFilePath(hit.relative));
        entry.insert(QStringLiteral("name"), path.mid(nameStart));
        entry.insert(QStringLiteral("folder"), nameStart > 0 ? path.left(nameStart - 1) : QString());
        entry.insert(QStringLiteral("nameMatches"), nameMatches);
        entry.insert(QStringLiteral("folderMatches"), folderMatches);
        results.append(entry);
    }
    return results;
}

int Vault::openTab(const QString &path) {
    const QString cleaned = path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath();
    int index = m_tabs.indexOf(cleaned);
    if (index < 0) {
        // A new tab goes right after the current one, as in a browser.
        index = m_currentTab < 0 ? m_tabs.size() : m_currentTab + 1;
        m_tabs.insert(index, cleaned);
        emit tabsChanged();
    }
    setCurrentTab(index);
    saveTabs();
    return index;
}

void Vault::setTabPath(int index, const QString &path) {
    if (index < 0 || index >= m_tabs.size())
        return;
    const QString cleaned = path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath();
    if (m_tabs.at(index) == cleaned)
        return;
    // Saving as a file that another tab shows leaves one tab for it.
    const int other = m_tabs.indexOf(cleaned);
    m_tabs[index] = cleaned;
    if (other >= 0 && other != index && !cleaned.isEmpty()) {
        m_tabs.removeAt(other);
        if (other < index)
            --index;
        m_currentTab = index;
        emit currentTabChanged();
    }
    emit tabsChanged();
    saveTabs();
}

int Vault::closeTab(int index) {
    if (index < 0 || index >= m_tabs.size())
        return m_currentTab;
    m_tabs.removeAt(index);
    emit tabsChanged();
    int next = m_currentTab;
    if (m_tabs.isEmpty())
        next = -1;
    else if (index < m_currentTab || (index == m_currentTab && index >= m_tabs.size()))
        next = m_currentTab - 1;
    m_currentTab = -2; // Forces the change signal even when the index stays.
    setCurrentTab(next);
    saveTabs();
    return next;
}

void Vault::closeOtherTabs() {
    if (m_tabs.size() <= 1)
        return;
    const QString kept = m_tabs.value(m_currentTab);
    m_tabs = QStringList{kept};
    emit tabsChanged();
    m_currentTab = -2;
    setCurrentTab(0);
    saveTabs();
}

int Vault::indexOfTab(const QString &path) const {
    return m_tabs.indexOf(path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath());
}

QString Vault::tabTitle(int index) const {
    const QString path = m_tabs.value(index);
    if (path.isEmpty())
        return tr("Untitled");
    return QFileInfo(path).completeBaseName();
}

QString Vault::draftPath(const QString &text) const {
    if (m_folder.isEmpty())
        return {};
    QString name = text.trimmed().section(QLatin1Char('\n'), 0, 0).trimmed();
    name.remove(QRegularExpression(QStringLiteral("^#+\\s*")));
    name.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|\\x00-\\x1f\\x7f]")),
                 QStringLiteral("-"));
    name = name.left(100).trimmed();
    while (name.startsWith(QLatin1Char('.')))
        name.remove(0, 1);
    if (name.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive))
        name.chop(3);
    if (name.isEmpty())
        name = tr("Untitled");

    const QDir root(m_folder);
    QString path = root.absoluteFilePath(name + QStringLiteral(".md"));
    for (int n = 2; QFileInfo::exists(path); ++n)
        path = root.absoluteFilePath(QStringLiteral("%1 %2.md").arg(name).arg(n));
    return path;
}

QString Vault::reserveDraftPath(const QString &text) {
    for (int attempt = 0; attempt < 20; ++attempt) {
        const QString path = draftPath(text);
        if (path.isEmpty())
            return {};
        QFile file(path);
        if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return path;
        if (!QFileInfo::exists(path))
            return {}; // Not a name clash: the folder cannot be written.
    }
    return {};
}

void Vault::releaseDraftPath(const QString &path) {
    if (QFileInfo(path).size() == 0)
        QFile::remove(path);
}

QString Vault::createNote(const QString &name) {
    QString cleaned = name.trimmed();
    if (m_folder.isEmpty() || cleaned.isEmpty() || cleaned.contains(QLatin1Char('/'))
        || cleaned.startsWith(QLatin1Char('.')))
        return {};
    if (!isMarkdown(cleaned))
        cleaned += QStringLiteral(".md");
    const QString path = QDir(m_folder).absoluteFilePath(cleaned);
    QFile file(path);
    // NewOnly never truncates a note that appeared since the last scan.
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return {};
    file.close();
    noteOpened(path);
    return path;
}

void Vault::noteOpened(const QString &path) {
    if (path.isEmpty())
        return;
    const QString cleaned = QFileInfo(path).absoluteFilePath();
    m_recent.removeAll(cleaned);
    m_recent.prepend(cleaned);
    while (m_recent.size() > recentLimit)
        m_recent.removeLast();
    m_settings->setValue(recentSetting, m_recent);
    // A note created from the switcher joins the search right away.
    const QString relative = relativeToFolder(cleaned);
    if (!relative.isEmpty() && !m_notes.contains(relative) && isMarkdown(relative))
        m_notes.append(relative);
}

void Vault::setCurrentTab(int index) {
    if (index < -1 || index >= m_tabs.size() || index == m_currentTab)
        return;
    m_currentTab = index;
    emit currentTabChanged();
    saveTabs();
}

void Vault::forgetTabs() {
    m_remembersTabs = false;
    m_tabs.clear();
    m_currentTab = -1;
    emit tabsChanged();
    emit currentTabChanged();
}

void Vault::saveTabs() {
    if (!m_remembersTabs)
        return;
    // An untitled draft lives in crash recovery, not in the tab list.
    QStringList named;
    int current = 0;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (i == m_currentTab)
            current = named.size();
        if (!m_tabs.at(i).isEmpty())
            named.append(m_tabs.at(i));
    }
    m_settings->setValue(tabsSetting, named);
    m_settings->setValue(currentTabSetting, current);
}

QString Vault::relativeToFolder(const QString &path) const {
    if (m_folder.isEmpty())
        return {};
    const QString relative = QDir(m_folder).relativeFilePath(path);
    if (relative.startsWith(QStringLiteral("..")) || QFileInfo(relative).isAbsolute())
        return {};
    return relative;
}

QUrl Vault::urlForPath(const QString &path) {
    return QUrl::fromLocalFile(QFileInfo(path).absoluteFilePath());
}

QString Vault::pathForUrl(const QUrl &url) {
    return url.isLocalFile() ? QFileInfo(url.toLocalFile()).absoluteFilePath() : QString();
}

QString Vault::cleanPath(const QString &path) {
    return path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath();
}
