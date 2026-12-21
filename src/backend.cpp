#include "backend.h"

#include <QClipboard>
#include <QtConcurrent/QtConcurrentRun>
#include <QColor>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QMimeData>
#include <QProcess>
#include <QPrintDialog>
#include <QPrinter>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QRegularExpression>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextStream>
#include <QUrl>
#include <QVariantMap>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <iterator>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "markdownhighlighter.h"

constexpr qreal typoraLineHeightPercent = 140;

static QTextBlockFormat lineHeightFormat() {
    QTextBlockFormat format;
    format.setLineHeight(typoraLineHeightPercent, QTextBlockFormat::ProportionalHeight);
    return format;
}
const QString lastSaveDirectorySetting = QStringLiteral("file/lastSaveDirectory");
const QString textZoomSetting = QStringLiteral("text/zoom");

// The user's own text size, multiplied onto the desktop's text scale.
// Browser-sized steps, with a wider range for small and large displays.
constexpr qreal textZoomSteps[] = {0.5, 0.67, 0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0};
constexpr int textZoomStepCount = int(std::size(textZoomSteps));

const QString editorFontSetting = QStringLiteral("editor/font");

// Noto ships a separate family per script, which buries every other font in
// the picker. Offer only the core Latin families; the rest still serve as
// fallbacks for whatever scripts a document contains.
const QStringList keptNotoFamilies = {QStringLiteral("Noto Sans"),
                                      QStringLiteral("Noto Sans Mono"),
                                      QStringLiteral("Noto Serif")};

// Fontconfig's generic aliases just point at another listed family.
const QStringList genericFontAliases = {QStringLiteral("Monospace"), QStringLiteral("Mono"),
                                        QStringLiteral("Sans Serif"), QStringLiteral("Sans"),
                                        QStringLiteral("Serif"), QStringLiteral("System-ui")};

// Symbol fonts often claim Latin coverage because they map their glyphs onto
// ASCII, so they can only be told apart by name. D050000L is URW's Dingbats.
const QRegularExpression symbolFontName(
    QStringLiteral("symbol|dingbat|emoji|icon|awesome|^D050000L$"),
    QRegularExpression::CaseInsensitiveOption);

namespace {

// A shade of `from` carried part of the way towards `to`.
QColor blend(const QColor &from, const QColor &to, qreal amount) {
    return QColor::fromRgbF(from.redF() + (to.redF() - from.redF()) * amount,
                            from.greenF() + (to.greenF() - from.greenF()) * amount,
                            from.blueF() + (to.blueF() - from.blueF()) * amount);
}

struct DecodedFile {
    QByteArray contents;
    QString text;
    bool savesUnchanged = false;
};

void trimAllocator() {
#if defined(__GLIBC__)
    malloc_trim(0);
#endif
}

QByteArray hashBytes(QByteArrayView bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

QByteArray hashUtf16(const QString &text) {
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    if (!text.isEmpty()) {
        hasher.addData(QByteArrayView(reinterpret_cast<const char *>(text.constData()),
                                      text.size() * qsizetype(sizeof(QChar))));
    }
    return hasher.result();
}

qsizetype documentTextLength(const QTextDocument *doc) {
    return doc ? qMax<qsizetype>(0, doc->characterCount() - 1) : 0;
}

QByteArray hashDocumentText(const QTextDocument *doc) {
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    if (!doc)
        return hasher.result();
    static constexpr char16_t kNewline = u'\n';
    bool first = true;
    for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
        if (!first) {
            hasher.addData(QByteArrayView(reinterpret_cast<const char *>(&kNewline),
                                          qsizetype(sizeof(char16_t))));
        }
        first = false;
        const QString text = block.text();
        if (!text.isEmpty()) {
            hasher.addData(QByteArrayView(reinterpret_cast<const char *>(text.constData()),
                                          text.size() * qsizetype(sizeof(QChar))));
        }
    }
    return hasher.result();
}

// Streams UTF-8 bytes as JSON string content (without surrounding quotes) so
// recovery writes never materialize a full-document QJsonObject + QByteArray.
void writeJsonEscapedUtf8(QIODevice &out, QByteArrayView utf8) {
    static constexpr char kHex[] = "0123456789abcdef";
    QByteArray chunk;
    chunk.reserve(qMin<qsizetype>(utf8.size() + 64, 8192));
    auto flushChunk = [&] {
        if (!chunk.isEmpty()) {
            out.write(chunk);
            chunk.clear();
        }
    };
    for (const char raw : utf8) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (chunk.size() >= 8000)
            flushChunk();
        switch (c) {
        case '"':  chunk.append("\\\"", 2); break;
        case '\\': chunk.append("\\\\", 2); break;
        case '\b': chunk.append("\\b", 2); break;
        case '\f': chunk.append("\\f", 2); break;
        case '\n': chunk.append("\\n", 2); break;
        case '\r': chunk.append("\\r", 2); break;
        case '\t': chunk.append("\\t", 2); break;
        default:
            if (c < 0x20) {
                const char esc[6] = {'\\', 'u', '0', '0', kHex[(c >> 4) & 0xF], kHex[c & 0xF]};
                chunk.append(esc, 6);
            } else {
                chunk.append(raw);
            }
            break;
        }
    }
    flushChunk();
}

// Strips carriage returns to match QIODevice::Text (sharing the buffer when
// none exist), decodes UTF-8 once, and reports whether saving back as plain
// UTF-8 would preserve every byte on disk.
DecodedFile decodeFileContents(const QByteArray &raw) {
    const bool hasCarriageReturn = raw.contains('\r');
    QByteArray contents = raw;
    if (hasCarriageReturn)
        contents.replace("\r", "");
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    QString text = decoder.decode(contents);
    const bool hasBom = raw.startsWith("\xEF\xBB\xBF");
    return {std::move(contents), std::move(text),
            !hasCarriageReturn && !hasBom && !decoder.hasError()};
}

enum class WordCharKind { Other, Joiner, Word, Cjk };

// Characters with Script=Common whose Unicode Script_Extensions include Han,
// Hiragana, or Katakana (e.g. U+30FC "ー" in "コーヒー"), matching PCRE2's
// (?=[\p{L}\p{N}])[\p{Han}\p{Hiragana}\p{Katakana}].
bool isCjkCommonLetterOrNumber(char32_t cp) {
    return cp == 0x3006 || (cp >= 0x3031 && cp <= 0x3035) || cp == 0x303C || cp == 0x30FC
        || (cp >= 0x3192 && cp <= 0x3195) || (cp >= 0x3220 && cp <= 0x3229)
        || (cp >= 0x3280 && cp <= 0x3289) || cp == 0xFF70
        || cp == 0xFF9E || cp == 0xFF9F || (cp >= 0x1D360 && cp <= 0x1D371);
}

WordCharKind classifyWordChar(char32_t cp) {
    if (cp < 0x80) {
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9'))
            return WordCharKind::Word;
        if (cp == '\'' || cp == '-')
            return WordCharKind::Joiner;
        return WordCharKind::Other;
    }
    if (!QChar::isLetterOrNumber(cp))
        return WordCharKind::Other;
    const QChar::Script script = QChar::script(cp);
    if (script == QChar::Script_Han || script == QChar::Script_Hiragana
            || script == QChar::Script_Katakana || isCjkCommonLetterOrNumber(cp))
        return WordCharKind::Cjk;
    return WordCharKind::Word;
}

char32_t decodeCodePoint(const QChar *data, qsizetype size, qsizetype &index) {
    const char16_t unit = data[index++].unicode();
    if (QChar::isHighSurrogate(unit) && index < size && data[index].isLowSurrogate())
        return QChar::surrogateToUcs4(unit, data[index++].unicode());
    return unit;
}

}

QString Backend::normalizedLinkUrl(const QString &clipboardText) {
    QString candidate = clipboardText.trimmed();
    static const QRegularExpression lineBreakRe(QStringLiteral("[\\r\\n]"));
    const int lineBreak = candidate.indexOf(lineBreakRe);
    if (lineBreak >= 0)
        candidate = candidate.left(lineBreak).trimmed();

    if (candidate.isEmpty())
        return {};

    if (candidate.startsWith(QStringLiteral("www."), Qt::CaseInsensitive))
        candidate.prepend(QStringLiteral("https://"));

    static const QRegularExpression schemeRe(
        QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*:"));
    if (!schemeRe.match(candidate).hasMatch())
        return {};

    const QUrl url(candidate);
    if (!url.isValid() || url.scheme().isEmpty())
        return {};

    const QString scheme = url.scheme().toLower();
    const bool webUrl = scheme == QStringLiteral("http")
        || scheme == QStringLiteral("https")
        || scheme == QStringLiteral("ftp");
    if (webUrl && url.host().isEmpty())
        return {};

    if (!webUrl && scheme != QStringLiteral("mailto"))
        return {};

    return url.toString();
}

Backend::Backend(QObject *parent) : QObject(parent) {
    // A settings file truncated by a crash reads back as an empty value, and
    // both that and a NaN would clamp to the smallest size rather than fall
    // back to the default.
    bool zoomOk = false;
    const qreal storedZoom = QSettings().value(textZoomSetting, 1.0).toDouble(&zoomOk);
    m_textZoom = zoomOk && storedZoom > 0 ? qBound(textZoomSteps[0], storedZoom,
                                                   textZoomSteps[textZoomStepCount - 1])
                                          : 1.0;

    const QString savedFont = QSettings().value(editorFontSetting).toString();
    m_editorFont = !savedFont.isEmpty() && QFontDatabase::hasFamily(savedFont)
        ? savedFont
        : defaultEditorFont();

    const QString stateDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(stateDirectory);
    // Claim an orphaned snapshot before taking an empty slot. This ensures a
    // crash in window 2 is still recovered even if window 1 exited normally.
    for (int pass = 0; pass < 2 && !m_recoveryLock; ++pass) {
        for (int slot = 0; slot < 100; ++slot) {
            const QString base = QDir(stateDirectory).filePath(
                QStringLiteral("recovery-%1").arg(slot));
            const bool snapshotExists = QFileInfo::exists(base + QStringLiteral(".json"));
            if ((pass == 0) != snapshotExists)
                continue;
            auto lock = std::make_unique<QLockFile>(base + QStringLiteral(".lock"));
            if (lock->tryLock()) {
                m_recoveryPath = base + QStringLiteral(".json");
                m_recoveryLock = std::move(lock);
                break;
            }
        }
    }
    m_wordCountTimer.setSingleShot(true);
    m_wordCountTimer.setInterval(120);
    connect(&m_wordCountTimer, &QTimer::timeout, this, &Backend::refreshWordCount);
    connect(&m_wordCountWatcher, &QFutureWatcher<int>::finished, this, [this] {
        if (!m_wordCountStale)
            setWordCount(m_wordCountWatcher.result());
        if (m_wordCountAgain) {
            m_wordCountAgain = false;
            refreshWordCount();
        }
    });
    m_recoveryTimer.setSingleShot(true);
    m_recoveryTimer.setInterval(750);
    connect(&m_recoveryTimer, &QTimer::timeout, this, &Backend::writeRecovery);
    m_autoSaveTimer.setSingleShot(true);
    m_autoSaveTimer.setInterval(500);
    connect(&m_autoSaveTimer, &QTimer::timeout, this, &Backend::autoSave);
    // Tools that replace a file by removing it and writing it again leave it
    // briefly missing, so let the burst settle before deciding what happened.
    m_fileCheckTimer.setSingleShot(true);
    m_fileCheckTimer.setInterval(100);
    connect(&m_fileCheckTimer, &QTimer::timeout, this, &Backend::checkWatchedFile);
    connect(&m_fileWatcher, &QFileSystemWatcher::fileChanged, &m_fileCheckTimer,
            qOverload<>(&QTimer::start));
    connect(&m_fileWatcher, &QFileSystemWatcher::directoryChanged, &m_fileCheckTimer,
            qOverload<>(&QTimer::start));

    clearKnownFileContents();
    m_lastDocumentHash = m_knownTextHash;
    m_lastDocumentLength = 0;
    m_lastDocumentHashValid = true;

    loadOmarchyTheme();
    watchOmarchyTheme();
    // Switching themes touches several watched paths in a row, and the theme
    // folder can be briefly missing, so reload once the burst has settled.
    m_themeReloadTimer.setSingleShot(true);
    m_themeReloadTimer.setInterval(100);
    connect(&m_themeReloadTimer, &QTimer::timeout, this, [this]() {
        loadOmarchyTheme();
        watchOmarchyTheme();
    });
    connect(&m_themeWatcher, &QFileSystemWatcher::fileChanged, &m_themeReloadTimer,
            qOverload<>(&QTimer::start));
    connect(&m_themeWatcher, &QFileSystemWatcher::directoryChanged, &m_themeReloadTimer,
            qOverload<>(&QTimer::start));
}

Backend::~Backend() = default;

void Backend::setParentWindow(QWindow *window) {
    m_parentWindow = window;
}

// The name an untitled document goes by, which a save suggests too.
QString Backend::untitledName() {
    return tr("Untitled") + QStringLiteral(".md");
}

void Backend::retranslate() {
    emit fileUrlChanged();
}

QString Backend::fileName() const {
    if (!m_fileUrl.isValid() || m_fileUrl.isEmpty())
        return untitledName();

    if (m_fileUrl.isLocalFile()) {
        const QFileInfo info(m_fileUrl.toLocalFile());
        if (!info.fileName().isEmpty())
            return info.fileName();
    }

    const QString name = m_fileUrl.fileName();
    return name.isEmpty() ? untitledName() : name;
}

void Backend::setDarkMode(bool darkMode) {
    m_systemDarkMode = darkMode;
    loadOmarchyTheme();
}

void Backend::setDesktopTextScale(qreal textScale) {
    if (qFuzzyCompare(m_desktopTextScale, textScale))
        return;

    m_desktopTextScale = textScale;
    emit textScaleChanged();
}

void Backend::increaseTextSize() {
    setTextZoom(steppedTextZoom(1));
}

void Backend::decreaseTextSize() {
    setTextZoom(steppedTextZoom(-1));
}

void Backend::resetTextSize() {
    setTextZoom(1.0);
}

// The neighbouring rung, starting from whichever rung the current zoom sits
// closest to; the ends of the ladder hold.
qreal Backend::steppedTextZoom(int direction) const {
    int closest = 0;
    for (int step = 1; step < textZoomStepCount; ++step) {
        if (qAbs(textZoomSteps[step] - m_textZoom) < qAbs(textZoomSteps[closest] - m_textZoom))
            closest = step;
    }

    return textZoomSteps[qBound(0, closest + direction, textZoomStepCount - 1)];
}

void Backend::setTextZoom(qreal zoom) {
    if (qFuzzyCompare(m_textZoom, zoom))
        return;

    m_textZoom = zoom;
    QSettings().setValue(textZoomSetting, zoom);
    emit textScaleChanged();
}

void Backend::attachDocument(QObject *textDocument) {
    auto *quickDocument = qobject_cast<QQuickTextDocument *>(textDocument);
    if (!quickDocument || !quickDocument->textDocument()) {
        setStatus(tr("Could not attach the Markdown renderer."));
        return;
    }

    if (m_document)
        disconnect(m_document, &QTextDocument::contentsChange, this, nullptr);
    if (m_highlighter)
        delete m_highlighter.data();

    // Qt Quick draws only the visible part of a long text, but turns that on
    // only for text set through TextEdit.text, never through its document.
    if (auto *editor = qobject_cast<QQuickItem *>(quickDocument->parent()))
        editor->setFlag(QQuickItem::ItemObservesViewport);

    m_document = quickDocument->textDocument();
    m_lastDocumentLength = documentTextLength(m_document);
    m_lastDocumentHash = hashDocumentText(m_document);
    m_lastDocumentHashValid = true;
    m_documentDirty = false;
    m_highlighter = new MarkdownHighlighter(m_document);
    m_highlighter->setTheme(m_darkMode, m_themeBackground, m_themeForeground, m_themeAccent,
                            m_themePanelBackground);
    m_highlighter->setCaret(m_caretPosition);

    connect(m_document, &QTextDocument::contentsChange, this,
            [this](int position, int charsRemoved, int charsAdded) {
                if (m_formattingTypography || m_loading)
                    return;
                m_lastChangePos = position;
                m_lastChangeAdded = charsAdded;
                if (charsRemoved > 0 || charsAdded > 0)
                    m_documentDirty = true;
            });

    applyDocumentTypography();
    restoreRecovery();
}

void Backend::openDialog() {
    emit openDialogRequested();
}

QString Backend::suggestedOpenDirectory() const {
    if (m_fileUrl.isLocalFile()) {
        const QString folder = QFileInfo(m_fileUrl.toLocalFile()).absolutePath();
        if (QDir(folder).exists())
            return folder;
    }

    const QString savedDirectory = QSettings().value(lastSaveDirectorySetting).toString();
    if (!savedDirectory.isEmpty() && QDir(savedDirectory).exists())
        return savedDirectory;

    return QDir::homePath();
}

void Backend::open(const QUrl &url) {
    if (!url.isLocalFile()) {
        setStatus(tr("Only local files can be opened."));
        return;
    }

    const QString targetName = QFileInfo(url.toLocalFile()).fileName();
    QFile file(url.toLocalFile());
    if (!file.open(QIODevice::ReadOnly)) {
        setStatus(tr("Could not open %1.").arg(targetName));
        return;
    }

    QByteArray fileHash;
    qint64 fileByteSize = 0;
    QByteArray textHash;
    qsizetype textLength = 0;
    bool savesUnchanged = false;
    {
        QByteArray raw = file.readAll();
        if (file.error() != QFileDevice::NoError) {
            setStatus(tr("Could not open %1.").arg(targetName));
            return;
        }
        DecodedFile decoded = decodeFileContents(raw);
        raw.clear();
        raw.squeeze();
        fileHash = hashBytes(decoded.contents);
        fileByteSize = decoded.contents.size();
        decoded.contents.clear();
        decoded.contents.squeeze();
        textHash = hashUtf16(decoded.text);
        textLength = decoded.text.size();
        savesUnchanged = decoded.savesUnchanged;
        loadDocumentText(decoded.text);
    }
    emit fileOpened();
    clearRecovery();
    setKnownFileFingerprint(fileHash, fileByteSize, textHash, textLength);
    m_autoSaveSuspended = false;
    setFileUrl(url);
    watchCurrentFile();
    setModified(false);
    if (savesUnchanged) {
        setStatus(tr("Opened %1").arg(fileName()));
    } else {
        // Saving writes UTF-8 with plain line endings, which would change
        // bytes this file holds. Leave that to an explicit save.
        suspendAutoSave();
        setStatus(tr("Opened %1. Auto-save is off to keep its encoding and line endings.")
                      .arg(fileName()));
    }
}

void Backend::save() {
    if (!m_fileUrl.isValid() || m_fileUrl.isEmpty()) {
        saveAsDialog();
        return;
    }

    saveTo(m_fileUrl);
}

void Backend::saveAsDialog() {
    emit saveDialogRequested(suggestedSaveUrl());
}

void Backend::saveAs(const QUrl &url) {
    saveTo(url);
}

void Backend::discardRecovery() {
    clearRecovery();
    // Discarded changes must never reach the file, even if the open or close
    // that follows fails and leaves them in the editor. Opening a file or an
    // explicit save lifts this.
    suspendAutoSave();
}

// A file named on the command line need not exist yet: `omawrite new.md`
// starts a blank document that the first save writes to that path. Opening
// from the file picker or reloading still requires the file to be there.
void Backend::openOrStartFile(const QUrl &requestedUrl) {
    // A relative path names a file in the directory Omawrite was started
    // from; a recovery draft must not resolve it against another one later.
    const QFileInfo info(requestedUrl.toLocalFile());
    const QUrl url = requestedUrl.isLocalFile()
        ? QUrl::fromLocalFile(info.absoluteFilePath()) : requestedUrl;
    if (m_modified) {
        // A recovered draft fills this window; opening over it would lose it.
        setStatus(tr("Recovered unsaved changes; %1 was not opened.")
                      .arg(info.fileName()));
        return;
    }
    if (!url.isLocalFile() || info.exists() || !info.absoluteDir().exists()) {
        open(url);
        return;
    }

    loadDocumentText(QString());
    clearRecovery();
    // Nothing has been read, so no text counts as saved, and auto-save holds
    // off until an explicit save creates the file (see autoSave()).
    clearKnownFileContents();
    setFileUrl(url);
    watchCurrentFile();
    setModified(false);
    setStatus(tr("New file %1").arg(fileName()));
}

void Backend::reloadFromDisk() {
    if (m_fileUrl.isLocalFile())
        open(m_fileUrl);
}

void Backend::keepExternalVersion() {
    QFile file(m_fileUrl.toLocalFile());
    if (file.open(QIODevice::ReadOnly)) {
        const DecodedFile decoded = decodeFileContents(file.readAll());
        setKnownFileFingerprint(hashBytes(decoded.contents), decoded.contents.size(),
                                hashUtf16(decoded.text), decoded.text.size());
        // Keeping our text over an edited file is a deliberate choice to
        // overwrite it, so auto-save may resume, unless saving would change
        // the file's encoding or line endings. A removed file stays removed
        // until the writer saves it again.
        m_autoSaveSuspended = !decoded.savesUnchanged;
    } else {
        clearKnownFileContents();
    }
    setModified(true);
    scheduleRecovery();
    scheduleAutoSave();
    watchCurrentFile();
    setStatus(tr("Kept your version"));
}

QFont Backend::printFont(const QFont &editorFont, qreal screenDpi) {
    // The editor sizes its font in pixels, which a printer takes as device dots.
    // Convert to points at the screen's DPI so the page matches the editor.
    QFont font = editorFont;
    if (font.pixelSize() <= 0)
        return font;

    const qreal dpi = screenDpi > 0.0 ? screenDpi : 96.0;
    font.setPointSizeF(font.pixelSize() * 72.0 / dpi);
    return font;
}

void Backend::printDocument() {
    if (!m_document) {
        setStatus(tr("There is no document to print."));
        return;
    }

    QPrinter printer(QPrinter::HighResolution);
    QPrintDialog dialog(&printer);
    dialog.setWindowTitle(tr("Print %1").arg(fileName()));
    dialog.winId();
    if (dialog.windowHandle() && m_parentWindow)
        dialog.windowHandle()->setTransientParent(m_parentWindow);

    if (dialog.exec() == QDialog::Accepted) {
        {
            QTextDocument rendered;
            const QScreen *screen = m_parentWindow ? m_parentWindow->screen()
                                                   : QGuiApplication::primaryScreen();
            rendered.setDefaultFont(printFont(m_document->defaultFont(),
                                              screen ? screen->logicalDotsPerInchY() : 0.0));
            rendered.setMarkdown(currentDocumentText());
            rendered.print(&printer);
        }
        trimAllocator();
    }
}

void Backend::newWindow() {
    const bool started = QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                                 QStringList());
    if (!started)
        setStatus(tr("Could not open a new window."));
}

void Backend::copyAsHtml() {
    {
        QTextDocument rendered;
        rendered.setMarkdown(currentDocumentText());

        // Drop Qt's fixed fonts and margins from the body and blocks, so the pasted
        // text takes on the destination's own typeface and paragraph spacing.
        QString html = rendered.toHtml();
        static const QRegularExpression blockStyle(
            QStringLiteral("<(body|p|h[1-6]|ul|ol|li)\\s+style=\"[^\"]*\""));
        html.replace(blockStyle, QStringLiteral("<\\1"));

        auto *mimeData = new QMimeData;
        mimeData->setHtml(html);
        mimeData->setText(rendered.toPlainText());
        QGuiApplication::clipboard()->setMimeData(mimeData);
    }
    trimAllocator();
    setStatus(tr("Copied as HTML."));
}

QString Backend::clipboardUrl() const {
    const QClipboard *clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return {};

    const QMimeData *mimeData = clipboard->mimeData();
    if (!mimeData)
        return {};

    if (mimeData->hasUrls()) {
        const QList<QUrl> urls = mimeData->urls();
        for (const QUrl &url : urls) {
            const QString normalized = normalizedLinkUrl(url.toString());
            if (!normalized.isEmpty())
                return normalized;
        }
    }

    if (!mimeData->hasText())
        return {};

    return normalizedLinkUrl(mimeData->text());
}

QString Backend::clipboardText() const {
    const QClipboard *clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return {};

    const QMimeData *mimeData = clipboard->mimeData();
    return mimeData && mimeData->hasText() ? mimeData->text() : QString();
}

QString Backend::textRange(int start, int end) const {
    if (!m_document)
        return {};
    const int docLen = int(documentTextLength(m_document));
    start = qBound(0, start, docLen);
    end = qBound(start, end, docLen);
    if (start >= end)
        return {};

    QString out;
    out.reserve(end - start);
    for (QTextBlock block = m_document->findBlock(start);
         block.isValid() && block.position() < end; block = block.next()) {
        const int blockStart = block.position();
        const QString blockText = block.text();
        const int localStart = qMax(0, start - blockStart);
        const int localEnd = qMin(int(blockText.size()), end - blockStart);
        if (localEnd > localStart)
            out.append(QStringView(blockText).sliced(localStart, localEnd - localStart));
        const int blockEnd = blockStart + int(blockText.size());
        if (blockEnd < end && block.next().isValid())
            out.append(QLatin1Char('\n'));
    }
    return out;
}

int Backend::lineStart(int position) const {
    if (!m_document)
        return 0;
    const int docLen = int(documentTextLength(m_document));
    position = qBound(0, position, docLen);
    const QTextBlock block = m_document->findBlock(position);
    if (!block.isValid())
        return 0;
    const int blockStart = block.position();
    const int local = position - blockStart;
    if (local > 0) {
        const int sep = block.text().lastIndexOf(QChar::LineSeparator, local - 1);
        if (sep >= 0)
            return blockStart + sep + 1;
    }
    return blockStart;
}

int Backend::lineEnd(int position) const {
    if (!m_document)
        return 0;
    const int docLen = int(documentTextLength(m_document));
    position = qBound(0, position, docLen);
    const QTextBlock block = m_document->findBlock(position);
    if (!block.isValid())
        return docLen;
    const int blockStart = block.position();
    const QString blockText = block.text();
    const int local = position - blockStart;
    const int sep = blockText.indexOf(QChar::LineSeparator, local);
    if (sep >= 0)
        return blockStart + sep;
    return blockStart + int(blockText.size());
}

bool Backend::editorTextChanged() {
    if (m_loading || m_formattingTypography || !m_document)
        return false;

    if (!m_documentDirty)
        return false;
    m_documentDirty = false;

    const qsizetype currentLength = documentTextLength(m_document);
    if (currentLength == m_lastDocumentLength && m_lastDocumentHashValid) {
        const QByteArray currentHash = hashDocumentText(m_document);
        if (currentHash == m_lastDocumentHash)
            return false;
        m_lastDocumentHash = currentHash;
    } else {
        m_lastDocumentLength = currentLength;
        m_lastDocumentHashValid = false;
    }

    reapplyTypographyToChange();

    scheduleWordCount();

    // An empty baseline means a pristine untitled document, but only when there
    // is no file behind it. Once there is one, an unknown baseline is unknown
    // rather than empty, and emptying the editor is a change like any other.
    const bool baselineKnown = m_hasKnownFileContents
        || !m_fileUrl.isValid() || m_fileUrl.isEmpty();

    bool matchesBaseline = false;
    if (baselineKnown && currentLength == m_knownTextLength) {
        if (!m_lastDocumentHashValid) {
            m_lastDocumentHash = hashDocumentText(m_document);
            m_lastDocumentHashValid = true;
        }
        matchesBaseline = (m_lastDocumentHash == m_knownTextHash);
    }

    if (matchesBaseline) {
        setModified(false);
        clearRecovery();
        if (m_hasKnownFileContents)
            setStatus(tr("Saved %1").arg(fileName()));
        else
            setStatus(QString());
    } else {
        setModified(true);
        setStatus(QString());
        scheduleRecovery();
        scheduleAutoSave();
    }

    return true;
}

void Backend::setCaretPosition(int position) {
    m_caretPosition = position;
    if (m_highlighter)
        m_highlighter->setCaret(position);
}

// The emphasis span of the marker's kind that the caret sits in or against,
// in document positions, so a toggle with nothing selected can act on it.
QVariantMap Backend::emphasisSpanAt(int position, const QString &marker) const {
    if (!m_document)
        return {};

    const int clamped = qBound(0, position, m_document->characterCount() - 1);
    const QTextBlock block = m_document->findBlock(clamped);
    if (!block.isValid() || block.userState() >= MarkdownHighlighter::InsideFence
            || block.previous().userState() >= MarkdownHighlighter::InsideFence)
        return {};

    using Kind = MarkdownHighlighter::InlineKind;
    const Kind kind = marker == QStringLiteral("**") ? Kind::Bold
        : marker == QStringLiteral("~~")              ? Kind::Strikethrough
                                                      : Kind::Italic;
    const int offset = clamped - block.position();
    const QList<MarkdownHighlighter::InlineMarkup> markup =
        MarkdownHighlighter::inlineMarkup(block.text());
    for (const auto &item : markup) {
        const int start = item.markers[0].start;
        const int end = item.markers[1].start + item.markers[1].length;
        if (item.kind != kind || offset < start || offset > end)
            continue;
        // The visible text ends before the chain of nested emphasis closing
        // with it, as the italic "*" inside "***word***".
        const int contentEnd = item.content.start + item.content.length;
        int textEnd = contentEnd;
        for (bool moved = true; moved;) {
            moved = false;
            for (const auto &nested : markup) {
                const auto &closing = nested.markers[1];
                if (closing.start >= item.content.start && closing.length > 0
                        && closing.start + closing.length == textEnd) {
                    textEnd = closing.start;
                    moved = true;
                }
            }
        }
        const int base = block.position();
        return {{QStringLiteral("start"), base + start},
                {QStringLiteral("end"), base + end},
                {QStringLiteral("contentStart"), base + item.content.start},
                {QStringLiteral("contentEnd"), base + contentEnd},
                {QStringLiteral("textEnd"), base + textEnd}};
    }
    return {};
}

QString Backend::linkUrlAt(int position) const {
    if (!m_document)
        return {};

    const int clamped = qBound(0, position, m_document->characterCount() - 1);
    const QTextBlock block = m_document->findBlock(clamped);
    if (!block.isValid())
        return {};

    // Fenced code is literal, so nothing in it is a link.
    if (block.userState() >= MarkdownHighlighter::InsideFence
            || block.previous().userState() >= MarkdownHighlighter::InsideFence)
        return {};

    return MarkdownHighlighter::linkUrlAt(block.text(), clamped - block.position());
}

int Backend::cursorPositionStep(int position, int direction) const
{
    if (!m_document || direction == 0)
        return position;

    const int documentLength = m_document->characterCount() - 1;
    position = qBound(0, position, documentLength);

    if (direction > 0) {
        if (position >= documentLength)
            return documentLength;
    } else if (position <= 0) {
        return 0;
    }

    const QTextBlock block = m_document->findBlock(position);
    if (!block.isValid())
        return position;

    const int blockStart = block.position();
    const int blockTextLength = block.text().size();
    // A block's text excludes its paragraph separator, so this is the last
    // cursor position inside the block, just before the separator.
    const int blockEnd = blockStart + blockTextLength;

    if (direction > 0) {
        // The separator is the next valid cursor position past a block; the
        // layout only knows the block's own characters.
        if (position >= blockEnd)
            return position + 1;
    } else if (position <= blockStart) {
        return position - 1;
    }

    // A fresh layout over the block's own text is always in sync with the
    // document, unlike the document's display layout, whose text() cannot be
    // checked for staleness. Building lines is unnecessary for cursor
    // stepping and dominates the cost, so the layout is left unformatted.
    // QTextLayout steps by whole grapheme clusters, so surrogate pairs, skin
    // tone modifiers and ZWJ sequences are crossed in a single move.
    QTextLayout layout(block.text());
    const int local = position - blockStart;
    const int stepped = direction > 0
        ? layout.nextCursorPosition(local, QTextLayout::SkipCharacters)
        : layout.previousCursorPosition(local, QTextLayout::SkipCharacters);
    return blockStart + qBound(0, stepped, blockTextLength);
}

void Backend::setSearchHighlight(const QString &query, int currentMatchStart) {
    if (m_highlighter)
        m_highlighter->setSearch(query, currentMatchStart);
}

// Found by the highlighter's own matcher, so the offsets agree with what it
// paints, diacritics and all.
QVariantList Backend::searchMatches(const QString &query) const {
    QVariantList matches;
    if (!m_document || query.isEmpty())
        return matches;
    for (const int start : MarkdownHighlighter::findMatches(m_document, query))
        matches.append(start);
    return matches;
}

// One edit command, so a single undo takes the whole replacement back.
void Backend::replaceRange(int start, int end, const QString &text) {
    if (!m_document)
        return;
    const int last = m_document->characterCount() - 1;
    QTextCursor cursor(m_document);
    cursor.beginEditBlock();
    cursor.setPosition(qBound(0, start, last));
    cursor.setPosition(qBound(0, end, last), QTextCursor::KeepAnchor);
    cursor.insertText(text);
    cursor.endEditBlock();
}

// Replaces every match in one edit block, touching only the matched ranges so
// untouched blocks keep their layout and a single undo reverts them all.
void Backend::replaceAll(const QString &query, const QString &replacement) {
    if (!m_document || query.isEmpty())
        return;
    const QList<int> matches = MarkdownHighlighter::findMatches(m_document, query);
    if (matches.isEmpty())
        return;

    QString normalized = replacement;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const int queryLength = query.length();
    const int last = m_document->characterCount() - 1;
    QTextCursor cursor(m_document);
    cursor.beginEditBlock();
    for (qsizetype i = matches.size() - 1; i >= 0; --i) {
        const int start = qBound(0, matches.at(i), last);
        const int end = qBound(start, start + queryLength, last);
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);
        cursor.insertText(normalized);
    }
    cursor.endEditBlock();
}

// A block's state says what follows its line, so a fence line itself is only
// code on its inner side: past an opening fence's backticks or tildes, or anywhere
// before the end of a closing one.
bool Backend::insideFence(int position) const {
    if (!m_document)
        return false;
    const int clamped = qBound(0, position, m_document->characterCount() - 1);
    const QTextBlock block = m_document->findBlock(clamped);
    if (!block.isValid())
        return false;
    const bool opensOrContinues = block.userState() >= MarkdownHighlighter::InsideFence;
    const bool afterOpening = block.previous().userState() >= MarkdownHighlighter::InsideFence;
    const int offset = clamped - block.position();
    if (opensOrContinues && !afterOpening) {
        const int fence = block.userState() - MarkdownHighlighter::InsideFence;
        const int length = fence / 2 + 3;
        const QChar marker = fence % 2 ? QLatin1Char('~') : QLatin1Char('`');
        return offset >= block.text().indexOf(marker) + length;
    }
    if (afterOpening && !opensOrContinues)
        return offset < block.text().length();
    return opensOrContinues;
}

QVariantMap Backend::windowGeometry() const {
    QSettings settings;
    const int width = settings.value(QStringLiteral("window/width"), 1280).toInt();
    const int height = settings.value(QStringLiteral("window/height"), 820).toInt();
    return {{QStringLiteral("x"), settings.value(QStringLiteral("window/x"), -1)},
            {QStringLiteral("y"), settings.value(QStringLiteral("window/y"), -1)},
            {QStringLiteral("width"), width > 0 ? width : 1280},
            {QStringLiteral("height"), height > 0 ? height : 820},
            {QStringLiteral("maximized"), settings.value(QStringLiteral("window/maximized"), false)}};
}

void Backend::saveWindowGeometry(int x, int y, int width, int height, bool maximized) {
    QSettings settings;
    if (!maximized) {
        settings.setValue(QStringLiteral("window/x"), x);
        settings.setValue(QStringLiteral("window/y"), y);
        settings.setValue(QStringLiteral("window/width"), width);
        settings.setValue(QStringLiteral("window/height"), height);
    }
    settings.setValue(QStringLiteral("window/maximized"), maximized);
}

QString Backend::defaultEditorFont() {
    return QStringLiteral("IBM Plex Mono");
}

void Backend::setEditorFont(const QString &family) {
    if (family.isEmpty() || family == m_editorFont)
        return;

    m_editorFont = family;
    QSettings().setValue(editorFontSetting, family);
    emit editorFontChanged();
}

QStringList Backend::availableFonts() const {
    if (m_availableFontsLoaded)
        return m_cachedAvailableFonts;

    // Leave out icon, emoji, and other symbol fonts, along with anything that
    // cannot set the Latin text the editor is written in.
    QStringList families;
    for (const QString &family : QFontDatabase::families(QFontDatabase::Latin)) {
        if (QFontDatabase::isPrivateFamily(family)
                || QFontDatabase::writingSystems(family).contains(QFontDatabase::Symbol))
            continue;
        families.append(family);
    }
    m_cachedAvailableFonts = selectableFontFamilies(families);
    m_availableFontsLoaded = true;
    return m_cachedAvailableFonts;
}

QStringList Backend::selectableFontFamilies(const QStringList &families) {
    QStringList selectable;
    static const QRegularExpression foundrySuffix(QStringLiteral("\\s*\\[[^\\]]*\\]$"));
    for (QString family : families) {
        // The same family from two foundries is listed as "Name [Foundry]".
        family.remove(foundrySuffix);
        if (family.startsWith(QStringLiteral("Noto ")) && !keptNotoFamilies.contains(family))
            continue;
        if (genericFontAliases.contains(family, Qt::CaseInsensitive)
                || family.contains(symbolFontName))
            continue;
        if (family == defaultEditorFont() || selectable.contains(family, Qt::CaseInsensitive))
            continue;
        selectable.append(family);
    }
    std::sort(selectable.begin(), selectable.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    selectable.prepend(defaultEditorFont());
    return selectable;
}

void Backend::documentFontChanged() {
    if (m_highlighter)
        m_highlighter->refreshFont();
}

void Backend::loadDocumentText(const QString &text) {
    if (!m_document) {
        setStatus(tr("Could not attach the Markdown renderer."));
        return;
    }

    const qsizetype previousLength = documentTextLength(m_document);

    // Inserting under the line height already set styles the text once, where
    // setPlainText and a typography pass after it would restyle it twice.
    if (m_highlighter)
        m_highlighter->clearCurrentMatch();
    m_loading = true;
    const bool undoEnabled = m_document->isUndoRedoEnabled();
    m_document->setUndoRedoEnabled(false);
    QTextCursor cursor(m_document);
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.removeSelectedText();
    cursor.setBlockFormat(lineHeightFormat());
    cursor.insertText(text);
    cursor.endEditBlock();
    m_document->setUndoRedoEnabled(undoEnabled);
    m_lastDocumentLength = text.size();
    m_lastDocumentHash = hashUtf16(text);
    m_lastDocumentHashValid = true;
    m_documentDirty = false;
    m_loading = false;

    m_wordCountTimer.stop();
    m_wordCountStale = true;
    m_wordCountAgain = false;
    setWordCount(countWords(text));

    if (previousLength > 256 * 1024)
        trimAllocator();
}

void Backend::setFileUrl(const QUrl &url) {
    if (m_fileUrl == url)
        return;

    m_fileUrl = url;
    emit fileUrlChanged();
}

void Backend::setModified(bool modified) {
    if (m_modified == modified)
        return;

    m_modified = modified;
    emit modifiedChanged();
}

void Backend::setStatus(const QString &status) {
    if (m_status == status)
        return;

    m_status = status;
    emit statusChanged();
}

void Backend::saveTo(const QUrl &url) {
    if (!url.isLocalFile()) {
        setStatus(tr("Only local files can be saved."));
        emit saveFailed();
        return;
    }

    const QString targetName = QFileInfo(url.toLocalFile()).fileName();
    QSaveFile file(url.toLocalFile());
    // Without a temporary file beside it, as in a folder only the file itself
    // may be written in, write the file in place rather than fail.
    file.setDirectWriteFallback(true);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        setStatus(tr("Could not save %1.").arg(targetName));
        emit saveFailed();
        return;
    }

    QCryptographicHash utf8Hasher(QCryptographicHash::Sha256);
    QCryptographicHash utf16Hasher(QCryptographicHash::Sha256);
    qint64 utf8Bytes = 0;
    qsizetype utf16Length = 0;
    static constexpr char16_t kNewline16 = u'\n';
    if (m_document) {
        bool first = true;
        for (QTextBlock block = m_document->begin(); block.isValid(); block = block.next()) {
            if (!first) {
                file.write("\n", 1);
                utf8Hasher.addData(QByteArrayView("\n", 1));
                ++utf8Bytes;
                utf16Hasher.addData(QByteArrayView(reinterpret_cast<const char *>(&kNewline16),
                                                   qsizetype(sizeof(char16_t))));
                ++utf16Length;
            }
            first = false;
            const QString blockText = block.text();
            if (!blockText.isEmpty()) {
                utf16Hasher.addData(
                    QByteArrayView(reinterpret_cast<const char *>(blockText.constData()),
                                   blockText.size() * qsizetype(sizeof(QChar))));
                utf16Length += blockText.size();
                const QByteArray utf8 = blockText.toUtf8();
                file.write(utf8);
                utf8Hasher.addData(utf8);
                utf8Bytes += utf8.size();
            }
        }
    }

    // QSaveFile commits by replacing the target. Stop watching the old inode
    // before that replacement so our own write is not classified as external.
    unwatchFiles();

    // commit() flushes, fsyncs, and atomically renames the temp file into place,
    // returning false (and leaving the original untouched) on any write error.
    if (!file.commit()) {
        watchCurrentFile();
        setStatus(tr("Could not write %1.").arg(targetName));
        emit saveFailed();
        return;
    }

    const QByteArray textHash = utf16Hasher.result();
    setKnownFileFingerprint(utf8Hasher.result(), utf8Bytes, textHash, utf16Length);
    m_lastDocumentHash = textHash;
    m_lastDocumentLength = utf16Length;
    m_lastDocumentHashValid = true;
    m_autoSaveSuspended = false;
    m_autoSaveTimer.stop();
    setFileUrl(url);
    watchCurrentFile();
    QSettings().setValue(lastSaveDirectorySetting,
                         QFileInfo(url.toLocalFile()).absolutePath());
    setModified(false);
    setStatus(tr("Saved %1").arg(fileName()));
    clearRecovery();
    emit saveSucceeded();
}

void Backend::scheduleRecovery() {
    m_recoveryTimer.start();
}

void Backend::scheduleAutoSave() {
    // Only auto-save documents with a file name. Untitled drafts are left to
    // manual save so auto-save never silently opens a file picker or creates a
    // file the writer did not name; crash recovery still covers them. A named
    // file that does not exist yet waits for an explicit save (see autoSave()).
    if (m_fileUrl.isLocalFile() && !m_autoSaveSuspended && !m_autoSaveHeld)
        m_autoSaveTimer.start();
}

void Backend::holdAutoSave(bool held) {
    m_autoSaveHeld = held;
    if (held)
        m_autoSaveTimer.stop();
    else if (m_modified)
        scheduleAutoSave();
}

void Backend::autoSave() {
    if (!m_modified || !m_fileUrl.isLocalFile() || m_autoSaveSuspended || m_autoSaveHeld)
        return;

    // Never write over a version we have not seen. The watcher normally
    // catches outside edits first, but it can miss some (or fire late), so
    // check the file itself right before replacing it.
    const bool exists = QFileInfo::exists(m_fileUrl.toLocalFile());
    if (!m_hasKnownFileContents) {
        // A removed file, a new one not yet saved, or a recovered draft whose
        // file was gone waits for an explicit save rather than being created.
        suspendAutoSave();
        if (exists)
            emit externalChangeDetected(false, m_modified);
        return;
    }
    if (!diskMatchesKnownContents()) {
        reportExternalChange(!exists);
        return;
    }

    saveTo(m_fileUrl);
}

void Backend::suspendAutoSave() {
    // Held until the writer reloads, keeps their version, or saves explicitly.
    m_autoSaveTimer.stop();
    m_autoSaveSuspended = true;
}

// Whether the file still holds what we last read or wrote, stripping carriage
// returns in chunks to match open() without buffering the whole file in RAM.
bool Backend::diskMatchesKnownContents() const {
    if (!m_hasKnownFileContents)
        return false;
    QFile file(m_fileUrl.toLocalFile());
    if (!file.open(QIODevice::ReadOnly))
        return false;

    QCryptographicHash hasher(QCryptographicHash::Sha256);
    qint64 totalBytes = 0;
    char buffer[64 * 1024];
    QByteArray stripped;
    while (true) {
        const qint64 n = file.read(buffer, sizeof(buffer));
        if (n < 0)
            return false;
        if (n == 0)
            break;
        const QByteArrayView chunk(buffer, qsizetype(n));
        if (chunk.indexOf('\r') < 0) {
            hasher.addData(chunk);
            totalBytes += n;
        } else {
            stripped.clear();
            stripped.reserve(qsizetype(n));
            for (qint64 i = 0; i < n; ++i) {
                if (buffer[i] != '\r')
                    stripped.append(buffer[i]);
            }
            if (!stripped.isEmpty()) {
                hasher.addData(stripped);
                totalBytes += stripped.size();
            }
        }
    }
    return totalBytes == m_knownFileByteSize && hasher.result() == m_knownFileHash;
}

void Backend::reportExternalChange(bool deleted) {
    // Whatever is on disk now, it is not what we last read, so the baseline is
    // unknown until the writer picks a version. A deletion counts: the old
    // text is not saved anywhere either.
    clearKnownFileContents();
    suspendAutoSave();
    emit externalChangeDetected(deleted, m_modified);
}

void Backend::setKnownFileFingerprint(const QByteArray &fileHash, qint64 fileByteSize,
                                      const QByteArray &textHash, qsizetype textLength) {
    m_knownFileHash = fileHash;
    m_knownFileByteSize = fileByteSize;
    m_hasKnownFileContents = true;
    m_knownTextHash = textHash;
    m_knownTextLength = textLength;
}

void Backend::clearKnownFileContents() {
    m_knownFileHash.clear();
    m_knownFileByteSize = 0;
    m_hasKnownFileContents = false;
    m_knownTextHash = hashUtf16(QString());
    m_knownTextLength = 0;
}

void Backend::writeRecovery() {
    if (!m_modified)
        return;
    const QString path = m_recoveryPath;
    if (path.isEmpty())
        return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return;
    file.write("{\"fileUrl\":\"");
    writeJsonEscapedUtf8(file, m_fileUrl.toString().toUtf8());
    file.write("\",\"text\":\"");
    if (m_document) {
        bool first = true;
        for (QTextBlock block = m_document->begin(); block.isValid(); block = block.next()) {
            if (!first)
                file.write("\\n", 2);
            first = false;
            const QString blockText = block.text();
            if (!blockText.isEmpty())
                writeJsonEscapedUtf8(file, blockText.toUtf8());
        }
    }
    file.write("\"}");
    file.commit();
}

void Backend::restoreRecovery() {
    QFile file(m_recoveryPath);
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument json = QJsonDocument::fromJson(file.readAll());
    if (!json.isObject() || !json.object().contains(QStringLiteral("text"))) {
        // Unreadable now means unreadable every launch; do not keep claiming it.
        file.remove();
        return;
    }
    const QJsonObject recovery = json.object();
    loadDocumentText(recovery.value(QStringLiteral("text")).toString());
    const QUrl recoveredUrl(recovery.value(QStringLiteral("fileUrl")).toString());
    QFile diskFile(recoveredUrl.toLocalFile());
    if (recoveredUrl.isLocalFile() && diskFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QByteArray contents = diskFile.readAll();
        const QString text = QString::fromUtf8(contents);
        setKnownFileFingerprint(hashBytes(contents), contents.size(),
                                hashUtf16(text), text.size());
    } else {
        clearKnownFileContents();
    }
    setFileUrl(recoveredUrl);
    // The file may have moved on since this draft was written, and the draft
    // alone cannot tell. Leave overwriting it to an explicit save.
    m_autoSaveSuspended = recoveredUrl.isLocalFile();
    watchCurrentFile();
    setModified(true);
    setStatus(tr("Recovered unsaved changes"));
}

void Backend::clearRecovery() {
    m_recoveryTimer.stop();
    QFile::remove(m_recoveryPath);
}

void Backend::unwatchFiles() {
    m_fileCheckTimer.stop();
    const QStringList watched = m_fileWatcher.files() + m_fileWatcher.directories();
    if (!watched.isEmpty())
        m_fileWatcher.removePaths(watched);
}

// A missing file cannot be watched, so watch its folder instead to notice it
// coming back.
void Backend::watchCurrentFile() {
    unwatchFiles();
    if (!m_fileUrl.isLocalFile())
        return;
    const QFileInfo info(m_fileUrl.toLocalFile());
    m_fileMissing = !info.exists();
    if (info.exists())
        m_fileWatcher.addPath(info.filePath());
    else if (info.dir().exists())
        m_fileWatcher.addPath(info.dir().path());
}

void Backend::checkWatchedFile() {
    // Atomic saves replace the watched inode, which drops it from the
    // watcher, so re-arm it either way. Our own save is not an outside edit.
    const bool wasMissing = m_fileMissing;
    watchCurrentFile();
    if (diskMatchesKnownContents())
        return;
    // A file that was already missing has been reported, or was never there.
    // One that turns up again is an outside edit like any other, even while
    // the writer is still looking at the removal.
    if (m_fileMissing && wasMissing)
        return;
    reportExternalChange(m_fileMissing);
}

// Black or white, whichever reads on the color (WCAG relative luminance).
QString Backend::readableOn(const QString &color) {
    const QColor c(color);
    auto linear = [](double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); };
    const double luminance = .2126 * linear(c.redF()) + .7152 * linear(c.greenF()) + .0722 * linear(c.blueF());
    return luminance > .179 ? QStringLiteral("black") : QStringLiteral("white");
}

// A quoted TOML value ends at its closing quote; whatever trails it is an inline comment.
QString Backend::tomlValue(const QString &text) {
    const QString value = text.trimmed();
    if (value.isEmpty())
        return value;

    const QChar quote = value.front();
    if (quote != QLatin1Char('"') && quote != QLatin1Char('\''))
        return value;

    const int close = value.indexOf(quote, 1);
    return close < 0 ? value : value.mid(1, close - 1);
}

void Backend::loadOmarchyTheme() {
    const QString colorsPath = QDir::homePath()
        + QStringLiteral("/.local/state/omarchy/current/theme/colors.toml");
    QString themeMode;
    QString background;
    QString foreground;
    QString accent;
    QString selection;
    QString selectionBackground;
    QString selectionForeground;
    QString brightForeground;
    QString lighterBackground;
    QFile file(colorsPath);
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&file);
        while (!in.atEnd()) {
            const QString line = in.readLine().trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
                continue;

            const int equals = line.indexOf(QLatin1Char('='));
            if (equals < 0)
                continue;

            const QString key = line.left(equals).trimmed();
            const QString value = tomlValue(line.mid(equals + 1));

            if (key == QStringLiteral("mode"))
                themeMode = value;
            else if (key == QStringLiteral("background"))
                background = value;
            else if (key == QStringLiteral("foreground"))
                foreground = value;
            else if (key == QStringLiteral("accent"))
                accent = value;
            else if (key == QStringLiteral("selection"))
                selection = value;
            else if (key == QStringLiteral("selection_background"))
                selectionBackground = value;
            else if (key == QStringLiteral("selection_foreground"))
                selectionForeground = value;
            else if (key == QStringLiteral("bright_foreground"))
                brightForeground = value;
            else if (key == QStringLiteral("lighter_background"))
                lighterBackground = value;
        }
    }

    const bool wasDark = m_darkMode;
    const QStringList previousColors{m_themeBackground, m_themeForeground, m_themeAccent,
                                     m_themeSelection, m_themeSelectionForeground,
                                     m_themePanelBackground};

    bool themeIsDark = m_systemDarkMode;
    if (themeMode == QStringLiteral("dark")) {
        themeIsDark = true;
    } else if (themeMode == QStringLiteral("light")) {
        themeIsDark = false;
    } else {
        const QColor parsedBackground(background);
        if (parsedBackground.isValid()) {
            const double luminance = 0.299 * parsedBackground.redF()
                + 0.587 * parsedBackground.greenF() + 0.114 * parsedBackground.blueF();
            themeIsDark = luminance < 0.5;
        }
    }
    m_darkMode = themeIsDark;

    // The defaults follow the mode the theme resolved to, so a colour we cannot
    // read costs that one colour rather than the contrast of the whole editor.
    m_themeBackground = m_darkMode ? QStringLiteral("#101010") : QStringLiteral("#ffffff");
    m_themeForeground = m_darkMode ? QStringLiteral("#eeeeee") : QStringLiteral("#222324");
    m_themeAccent = m_darkMode ? QStringLiteral("#5584aa") : QStringLiteral("#2077b2");
    m_themeSelection = m_darkMode ? QStringLiteral("#186a9a") : QStringLiteral("#2077b2");

    // An unparseable colour reaches QML as black, so keep the default instead.
    // Later calls win, so each fallback is applied before what it falls back from.
    const auto applyColor = [](QString &target, const QString &value) {
        if (QColor(value).isValid())
            target = value;
    };
    applyColor(m_themeBackground, background);
    applyColor(m_themeForeground, foreground);
    applyColor(m_themeAccent, accent);
    applyColor(m_themeSelection, selectionBackground);
    applyColor(m_themeSelection, selection);
    m_themeSelectionForeground = m_themeForeground;
    applyColor(m_themeSelectionForeground, brightForeground);
    applyColor(m_themeSelectionForeground, selectionForeground);

    // Omarchy themes name a lighter background for panels like the one code
    // sits on, so use the shade the theme chose. Not every theme sets the key,
    // and a few set it to the page background, which would leave code with no
    // panel at all: mix a shade of the page towards the text for those. Mixing,
    // unlike lightening, still moves on a pure black background.
    const QColor page(m_themeBackground);
    const QColor lighter(lighterBackground);
    m_themePanelBackground = (lighter.isValid() && lighter != page
                                 ? lighter
                                 : blend(page, QColor(m_themeForeground), 0.06)).name();

    if (m_highlighter) {
        m_highlighter->setTheme(m_darkMode, m_themeBackground, m_themeForeground,
                                m_themeAccent, m_themePanelBackground);
    }

    if (m_darkMode != wasDark)
        emit darkModeChanged();
    const QStringList colors{m_themeBackground, m_themeForeground, m_themeAccent,
                             m_themeSelection, m_themeSelectionForeground,
                             m_themePanelBackground};
    if (colors != previousColors)
        emit themeColorsChanged();
}

void Backend::watchOmarchyTheme() {
    const QStringList watched = m_themeWatcher.files() + m_themeWatcher.directories();
    if (!watched.isEmpty())
        m_themeWatcher.removePaths(watched);

    const QString currentDir = QDir::homePath()
        + QStringLiteral("/.local/state/omarchy/current");
    const QString themeDir = currentDir + QStringLiteral("/theme");
    const QString colorsPath = themeDir + QStringLiteral("/colors.toml");

    if (QDir(currentDir).exists())
        m_themeWatcher.addPath(currentDir);
    if (QDir(themeDir).exists())
        m_themeWatcher.addPath(themeDir);
    if (QFile::exists(colorsPath))
        m_themeWatcher.addPath(colorsPath);
}

QUrl Backend::suggestedSaveUrl() const {
    if (m_fileUrl.isLocalFile())
        return m_fileUrl;

    const QString savedDirectory = QSettings().value(lastSaveDirectorySetting).toString();
    const QDir directory = savedDirectory.isEmpty() || !QDir(savedDirectory).exists()
        ? QDir::home()
        : QDir(savedDirectory);
    const QString firstLine = m_document ? m_document->firstBlock().text() : QString();
    return QUrl::fromLocalFile(
        directory.filePath(suggestedFileName(firstLine)));
}

// toPlainText() turns non-breaking spaces into spaces and line separators
// into newlines, which saving would write over the file's own characters.
QString Backend::currentDocumentText() const {
    if (!m_document)
        return {};
    QString text = m_document->toRawText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    return text;
}

int Backend::countWords(const QString &text) {
    const QChar *data = text.constData();
    const qsizetype size = text.size();
    int count = 0;
    bool inWord = false;
    bool pendingJoiner = false;

    // Count unspaced Han and kana characters individually, acting as boundaries
    // between surrounding space-delimited words, in a single allocation-free pass.
    for (qsizetype i = 0; i < size;) {
        switch (classifyWordChar(decodeCodePoint(data, size, i))) {
        case WordCharKind::Word:
            if (!inWord)
                ++count;
            inWord = true;
            pendingJoiner = false;
            break;
        case WordCharKind::Joiner:
            if (inWord && !pendingJoiner) {
                pendingJoiner = true;
            } else {
                inWord = false;
                pendingJoiner = false;
            }
            break;
        case WordCharKind::Cjk:
            ++count;
            inWord = false;
            pendingJoiner = false;
            break;
        case WordCharKind::Other:
            inWord = false;
            pendingJoiner = false;
            break;
        }
    }
    return count;
}

QString Backend::suggestedFileName(const QString &text) {
    QString name = text.section(QLatin1Char('\n'), 0, 0).trimmed();
    name.replace(QRegularExpression(QStringLiteral("[/\\x00-\\x1f\\x7f]")),
                 QStringLiteral("-"));
    name = name.left(120).trimmed();
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral(".."))
        name = tr("Untitled");
    if (!name.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive))
        name += QStringLiteral(".md");
    return name;
}

void Backend::setWordCount(int words) {
    if (m_wordCount == words)
        return;

    m_wordCount = words;
    emit wordCountChanged();
}

void Backend::refreshWordCount() {
    // One count at a time; edits made while it runs get one more after it.
    if (m_wordCountWatcher.isRunning()) {
        m_wordCountAgain = true;
        return;
    }
    // Snapshot only when the debounce timer fires instead of keeping a permanent
    // full-document copy in RAM across idle time.
    m_wordCountStale = false;
    m_wordCountWatcher.setFuture(QtConcurrent::run(&Backend::countWords, currentDocumentText()));
}

void Backend::scheduleWordCount() {
    m_wordCountTimer.start();
}

void Backend::applyDocumentTypography() {
    if (!m_document)
        return;

    // A full pass is only used for a freshly attached document, so it is safe
    // to drop undo history here (re-enabling clears the stack anyway). A loaded
    // file gets the line height as it is inserted, in loadDocumentText.
    const bool undoEnabled = m_document->isUndoRedoEnabled();
    m_document->setUndoRedoEnabled(false);

    m_formattingTypography = true;
    QTextCursor cursor(m_document);
    cursor.select(QTextCursor::Document);
    cursor.mergeBlockFormat(lineHeightFormat());
    m_formattingTypography = false;

    m_document->setUndoRedoEnabled(undoEnabled);
}

void Backend::reapplyTypographyToChange() {
    if (!m_document)
        return;

    // Format only the block(s) touched by the last edit instead of the whole
    // document, and fold the change into the preceding edit command so a single
    // undo reverts both the text and its formatting.
    const int maxPos = m_document->characterCount() - 1;
    const int start = qBound(0, m_lastChangePos, maxPos);
    const int end = qBound(start, m_lastChangePos + m_lastChangeAdded, maxPos);

    // Blocks that already have it are left alone: an undo brings their format
    // back with the text, and merging anyway would push a command that clears
    // the redo stack.
    bool needed = false;
    for (QTextBlock block = m_document->findBlock(start);
         block.isValid() && block.position() <= end; block = block.next()) {
        const QTextBlockFormat format = block.blockFormat();
        if (format.lineHeightType() != QTextBlockFormat::ProportionalHeight
                || format.lineHeight() != typoraLineHeightPercent) {
            needed = true;
            break;
        }
    }
    if (!needed)
        return;

    m_formattingTypography = true;
    QTextCursor cursor(m_document);
    cursor.joinPreviousEditBlock();
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    cursor.mergeBlockFormat(lineHeightFormat());
    cursor.endEditBlock();
    m_formattingTypography = false;
}
