#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>

class QSettings;

// A folder of Markdown notes the writer jumps around in, Obsidian style:
// Ctrl+O searches every note in it, and the notes opened from it stay open
// as tabs. The folder, the tabs, and the recently opened notes are kept in
// the settings, so the next window starts where the last one left off.
class Vault : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString folder READ folder WRITE setFolder NOTIFY folderChanged)
    Q_PROPERTY(QString folderName READ folderName NOTIFY folderChanged)
    // Everything here is off until a notes folder is chosen, and Omawrite
    // then behaves exactly as it does without it.
    Q_PROPERTY(bool enabled READ enabled NOTIFY folderChanged)
    Q_PROPERTY(QStringList tabs READ tabs NOTIFY tabsChanged)
    Q_PROPERTY(int currentTab READ currentTab WRITE setCurrentTab NOTIFY currentTabChanged)

public:
    // Tests pass their own settings file; the app uses the default one.
    explicit Vault(QObject *parent = nullptr, QSettings *settings = nullptr);
    ~Vault() override;

    QString folder() const { return m_folder; }
    void setFolder(const QString &folder);
    QString folderName() const;
    bool enabled() const { return !m_folder.isEmpty(); }

    QStringList tabs() const { return m_tabs; }
    int currentTab() const { return m_currentTab; }
    void setCurrentTab(int index);

    // Every Markdown file under the folder, relative to it, skipping hidden
    // folders such as .obsidian, .git and .trash.
    QStringList notes() const { return m_notes; }
    Q_INVOKABLE void rescan();

    // The best matches for a query, best first. Each entry has `path`
    // (absolute), `name` (file name without .md), `folder` (relative), and
    // `nameMatches` / `folderMatches`, the matched character positions. An
    // empty query lists the recently opened notes, then the rest by name.
    Q_INVOKABLE QVariantList search(const QString &query, int limit = 50) const;

    // Fuzzy score of a query against a note's relative path, or -1 when not
    // every query character appears in order. Positions are filled with the
    // matched characters of the path.
    static int score(const QString &query, const QString &relativePath,
                     QList<int> *positions = nullptr);

    // A tab for the file, reusing the one that already shows it. An empty
    // path is an untitled draft. Returns the tab's index.
    Q_INVOKABLE int openTab(const QString &path);
    // The tab at the index now shows another file, as after Save As.
    Q_INVOKABLE void setTabPath(int index, const QString &path);
    // Returns the tab that becomes current, or -1 when none are left.
    Q_INVOKABLE int closeTab(int index);
    // Turning the notes folder off leaves just the document on screen.
    Q_INVOKABLE void closeOtherTabs();
    Q_INVOKABLE int indexOfTab(const QString &path) const;
    Q_INVOKABLE QString tabTitle(int index) const;

    // A window opened with Ctrl+N starts with no tabs and keeps its own,
    // leaving the remembered ones to the window they came from.
    void forgetTabs();

    // Creates an empty note named after the query in the vault's top
    // folder. Returns its path, or an empty string when the name is unusable,
    // taken, or the file could not be written.
    Q_INVOKABLE QString createNote(const QString &name);

    // Where an untitled draft written in a tab is saved: the vault's top
    // folder, named after its first line without the heading marks, with a
    // number added when that name is taken. Empty when no folder is set.
    Q_INVOKABLE QString draftPath(const QString &text) const;
    // Claims that name by creating the file empty, taking the next number
    // when another window got there first, so two drafts never share a file.
    Q_INVOKABLE QString reserveDraftPath(const QString &text);
    // Removes a reserved file the save did not fill.
    Q_INVOKABLE void releaseDraftPath(const QString &path);

    Q_INVOKABLE void noteOpened(const QString &path);

    // Path and URL conversions QML has no tidy way to do itself.
    Q_INVOKABLE static QUrl urlForPath(const QString &path);
    Q_INVOKABLE static QString pathForUrl(const QUrl &url);
    Q_INVOKABLE static QString cleanPath(const QString &path);

signals:
    void folderChanged();
    void tabsChanged();
    void currentTabChanged();

private:
    void saveTabs();
    QString relativeToFolder(const QString &path) const;

    QSettings *m_settings;
    bool m_ownsSettings;
    QString m_folder;
    QStringList m_notes;
    QStringList m_tabs;
    int m_currentTab = -1;
    bool m_remembersTabs = true;
    QStringList m_recent;
};
