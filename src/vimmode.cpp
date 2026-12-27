#include "vimmode.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QGuiApplication>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextLine>

#include <algorithm>

namespace {

constexpr int kMaxCount = 100000;

QVariantMap makeUnhandled() {
    return {{QStringLiteral("handled"), false}};
}

QVariantMap makeResult(int cursorPosition) {
    return {{QStringLiteral("handled"), true},
            {QStringLiteral("cursorPosition"), cursorPosition},
            {QStringLiteral("hasSelection"), false},
            {QStringLiteral("selectionAnchor"), cursorPosition}};
}

QVariantMap makeSelectionResult(int anchor, int cursorPosition) {
    return {{QStringLiteral("handled"), true},
            {QStringLiteral("cursorPosition"), cursorPosition},
            {QStringLiteral("hasSelection"), true},
            {QStringLiteral("selectionAnchor"), anchor}};
}

QString normalizeLineEndings(QString text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text;
}

int snapToGraphemeBoundary(const QString &line, int pos) {
    const int len = static_cast<int>(line.size());
    if (len == 0)
        return 0;
    int clamped = qBound(0, pos, len - 1);
    QTextLayout layout(line);
    if (clamped > 0 && !layout.isValidCursorPosition(clamped))
        clamped = layout.previousCursorPosition(clamped, QTextLayout::SkipCharacters);
    return clamped;
}

}

VimMode::VimMode(QObject *parent) : QObject(parent) {}

void VimMode::setDocument(QTextDocument *document) {
    m_coalesceInsertPending = false;
    m_document = document;
    resetState();
}

void VimMode::setEnabled(bool enabled) {
    if (m_enabled == enabled)
        return;

    m_enabled = enabled;
    const Mode previousMode = m_mode;
    m_mode = Mode::Normal;
    m_coalesceInsertPending = false;
    m_lastVisualSelStart = -1;
    m_lastVisualSelEnd = -1;
    clearPending();
    resetPreferredColumn();
    emit enabledChanged();
    if (m_mode != previousMode)
        emit modeChanged();
    emit stateChanged();
}

QString VimMode::modeLabel() const {
    if (!m_enabled)
        return {};
    switch (m_mode) {
    case Mode::Normal:
        return QStringLiteral("-- NORMAL --");
    case Mode::Insert:
        return QStringLiteral("-- INSERT --");
    case Mode::Visual:
        return QStringLiteral("-- VISUAL --");
    case Mode::VisualLine:
        return QStringLiteral("-- VISUAL LINE --");
    }
    return {};
}

bool VimMode::blockCursor() const {
    return m_enabled && m_mode != Mode::Insert;
}

void VimMode::resetState() {
    m_coalesceInsertPending = false;
    clearPending();
    resetPreferredColumn();
    m_visualAnchor = 0;
    m_visualCursor = 0;
    m_lastVisualSelStart = -1;
    m_lastVisualSelEnd = -1;
    setMode(Mode::Normal);
}

VimMode::CharClass VimMode::classifyChar(QChar c) {
    if (c == QLatin1Char('\n'))
        return CharClass::Newline;
    if (c.isSpace())
        return CharClass::Space;
    if (c.isLetterOrNumber() || c == QLatin1Char('_'))
        return CharClass::Word;
    return CharClass::Punct;
}

QString VimMode::commandCharForKey(int key, Qt::KeyboardModifiers modifiers, const QString &text) {
    if (text.size() == 1) {
        const QChar c = text.at(0);
        if (c >= QLatin1Char(' ') && c <= QLatin1Char('~'))
            return text;
    }

    if (key >= Qt::Key_A && key <= Qt::Key_Z) {
        const bool upper = modifiers.testFlag(Qt::ShiftModifier);
        const char base = upper ? 'A' : 'a';
        return QString(QLatin1Char(static_cast<char>(base + (key - Qt::Key_A))));
    }
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return QString(QLatin1Char(static_cast<char>('0' + (key - Qt::Key_0))));

    switch (key) {
    case Qt::Key_Dollar:
        return QStringLiteral("$");
    case Qt::Key_AsciiCircum:
        return QStringLiteral("^");
    case Qt::Key_Slash:
        return QStringLiteral("/");
    default:
        return {};
    }
}

bool VimMode::isModifierOnlyKey(int key) {
    switch (key) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
    case Qt::Key_Meta:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
    case Qt::Key_Hyper_L:
    case Qt::Key_Hyper_R:
    case Qt::Key_CapsLock:
    case Qt::Key_NumLock:
    case Qt::Key_ScrollLock:
        return true;
    default:
        return false;
    }
}

int VimMode::firstNonBlank(const QTextBlock &block) {
    const QString text = block.text();
    const int len = static_cast<int>(text.size());
    for (int i = 0; i < len; ++i) {
        if (!text.at(i).isSpace())
            return block.position() + i;
    }
    return block.position();
}

int VimMode::nextCharPos(const QString &text, int pos) {
    const int len = static_cast<int>(text.size());
    if (pos < 0)
        pos = 0;
    if (pos >= len)
        return len;
    if (text.at(pos) == QLatin1Char('\n'))
        return pos + 1;

    const int lineStart = static_cast<int>(text.lastIndexOf(QLatin1Char('\n'), pos)) + 1;
    const int nextNl = static_cast<int>(text.indexOf(QLatin1Char('\n'), pos));
    const int lineEnd = nextNl < 0 ? len : nextNl;
    const QString line = (lineStart == 0 && lineEnd == len)
        ? text
        : text.mid(lineStart, lineEnd - lineStart);
    QTextLayout layout(line);
    return lineStart + layout.nextCursorPosition(pos - lineStart, QTextLayout::SkipCharacters);
}

int VimMode::prevCharPos(const QString &text, int pos) {
    const int len = static_cast<int>(text.size());
    if (pos <= 0 || len == 0)
        return 0;
    if (pos > len)
        pos = len;
    if (text.at(pos - 1) == QLatin1Char('\n'))
        return pos - 1;

    const int lineStart = static_cast<int>(text.lastIndexOf(QLatin1Char('\n'), pos - 1)) + 1;
    const int nextNl = static_cast<int>(text.indexOf(QLatin1Char('\n'), pos - 1));
    const int lineEnd = nextNl < 0 ? len : nextNl;
    const QString line = (lineStart == 0 && lineEnd == len)
        ? text
        : text.mid(lineStart, lineEnd - lineStart);
    QTextLayout layout(line);
    return lineStart + layout.previousCursorPosition(pos - lineStart, QTextLayout::SkipCharacters);
}

int VimMode::docLength() const {
    return m_document ? qMax(0, m_document->characterCount() - 1) : 0;
}

QString VimMode::documentText() const {
    if (!m_document)
        return {};
    QString text = m_document->toRawText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    return text;
}

QTextLayout *VimMode::ensureBlockLayout(const QTextBlock &block) const {
    QTextLayout *layout = block.layout();
    if (layout && layout->lineCount() == 0 && m_document && m_document->textWidth() > 0) {
        if (auto *docLayout = m_document->documentLayout())
            docLayout->blockBoundingRect(block);
        layout = block.layout();
    }
    return layout;
}

void VimMode::setMode(Mode mode) {
    if (m_mode == mode)
        return;
    if (m_mode == Mode::Insert && mode != Mode::Insert)
        finishCoalescedInsert();
    m_mode = mode;
    if (m_mode != Mode::Visual && m_mode != Mode::VisualLine) {
        m_lastVisualSelStart = -1;
        m_lastVisualSelEnd = -1;
    }
    emit modeChanged();
    emit stateChanged();
}

void VimMode::beginCoalescedInsert(int baseUndoSteps) {
    m_coalesceBaseUndoSteps = baseUndoSteps;
    m_coalesceInsertPending = true;
}

void VimMode::finishCoalescedInsert() {
    if (!m_coalesceInsertPending || !m_document || m_coalescing)
        return;
    m_coalesceInsertPending = false;
    if (m_document->availableUndoSteps() <= m_coalesceBaseUndoSteps + 1)
        return;

    m_coalescing = true;
    const QString finalText = documentText();
    while (m_document->availableUndoSteps() > m_coalesceBaseUndoSteps
           && m_document->isUndoAvailable()) {
        m_document->undo();
    }
    const QString baseText = documentText();
    if (baseText != finalText) {
        const int baseLen = static_cast<int>(baseText.size());
        const int finalLen = static_cast<int>(finalText.size());
        const int minLen = qMin(baseLen, finalLen);
        int prefixLen = 0;
        while (prefixLen < minLen && baseText.at(prefixLen) == finalText.at(prefixLen))
            ++prefixLen;
        const int maxSuffix = minLen - prefixLen;
        int suffixLen = 0;
        while (suffixLen < maxSuffix
               && baseText.at(baseLen - 1 - suffixLen) == finalText.at(finalLen - 1 - suffixLen)) {
            ++suffixLen;
        }
        replaceRange(prefixLen, baseLen - suffixLen,
                     finalText.mid(prefixLen, finalLen - prefixLen - suffixLen));
    } else {
        m_document->clearUndoRedoStacks(QTextDocument::RedoStack);
    }
    m_coalescing = false;
}

void VimMode::clearPending() {
    m_count = 0;
    m_operatorCount = 0;
    m_pendingOperator = QChar();
    m_pendingG = false;
}

void VimMode::resetPreferredColumn() {
    m_hasPreferredX = false;
    m_hasPreferredCol = false;
}

int VimMode::clampNormalPosition(int position) const {
    if (!m_document)
        return qMax(0, position);
    const int len = docLength();
    const int clamped = qBound(0, position, len);
    const QTextBlock block = m_document->findBlock(clamped);
    if (!block.isValid())
        return clamped;
    const int blockStart = block.position();
    const QString bText = block.text();
    if (bText.isEmpty())
        return blockStart;
    return blockStart + snapToGraphemeBoundary(bText, clamped - blockStart);
}

int VimMode::moveLeft(int pos, int count) {
    resetPreferredColumn();
    if (!m_document)
        return 0;
    const QTextBlock block = m_document->findBlock(qBound(0, pos, docLength()));
    if (!block.isValid())
        return 0;
    const int blockStart = block.position();
    const QString bText = block.text();
    const int bLen = static_cast<int>(bText.size());
    int local = qBound(0, pos - blockStart, bLen);
    for (int i = 0; i < count && local > 0; ++i)
        local = prevCharPos(bText, local);
    return blockStart + local;
}

int VimMode::moveRight(int pos, int count, bool allowLineEnd) {
    resetPreferredColumn();
    if (!m_document)
        return 0;
    const QTextBlock block = m_document->findBlock(qBound(0, pos, docLength()));
    if (!block.isValid())
        return 0;
    const int blockStart = block.position();
    const QString bText = block.text();
    const int bLen = static_cast<int>(bText.size());
    if (bLen == 0)
        return blockStart;
    const int limit = allowLineEnd ? bLen : prevCharPos(bText, bLen);
    int local = qBound(0, pos - blockStart, limit);
    for (int i = 0; i < count && local < limit; ++i)
        local = qMin(limit, nextCharPos(bText, local));
    return blockStart + local;
}

int VimMode::moveVertical(int pos, int delta) {
    if (!m_document || delta == 0)
        return clampNormalPosition(pos);

    const int len = docLength();
    pos = qBound(0, pos, len);
    QTextBlock block = m_document->findBlock(pos);
    if (!block.isValid())
        return pos;

    QTextLayout *layout = ensureBlockLayout(block);
    const int localPos = pos - block.position();

    if (layout && layout->lineCount() > 0) {
        QTextLine curLine = layout->lineForTextPosition(localPos);
        if (!curLine.isValid())
            curLine = layout->lineAt(0);
        int lineIdx = curLine.lineNumber();
        if (!m_hasPreferredX) {
            m_preferredX = curLine.cursorToX(localPos);
            m_hasPreferredX = true;
        }
        m_preferredCol = localPos;
        m_hasPreferredCol = true;

        const int steps = qAbs(delta);
        const int dir = delta > 0 ? 1 : -1;
        for (int i = 0; i < steps; ++i) {
            if (dir > 0) {
                if (lineIdx + 1 < layout->lineCount()) {
                    ++lineIdx;
                } else if (block.next().isValid()) {
                    block = block.next();
                    layout = ensureBlockLayout(block);
                    if (!layout || layout->lineCount() == 0)
                        break;
                    lineIdx = 0;
                } else {
                    break;
                }
            } else {
                if (lineIdx > 0) {
                    --lineIdx;
                } else if (block.previous().isValid()) {
                    block = block.previous();
                    layout = ensureBlockLayout(block);
                    if (!layout || layout->lineCount() == 0)
                        break;
                    lineIdx = layout->lineCount() - 1;
                } else {
                    break;
                }
            }
        }

        if (layout && lineIdx >= 0 && lineIdx < layout->lineCount()) {
            const QTextLine dstLine = layout->lineAt(lineIdx);
            const int lineStart = dstLine.textStart();
            const int lineLen = dstLine.textLength();
            if (lineLen == 0)
                return block.position() + lineStart;
            int dstLocal = dstLine.xToCursor(m_preferredX, QTextLine::CursorBetweenCharacters);
            dstLocal = qBound(lineStart, dstLocal, lineStart + lineLen - 1);
            if (dstLocal > lineStart && !layout->isValidCursorPosition(dstLocal))
                dstLocal = qMax(lineStart,
                                layout->previousCursorPosition(dstLocal, QTextLayout::SkipCharacters));
            return block.position() + dstLocal;
        }
    }

    if (!m_hasPreferredCol) {
        m_preferredCol = localPos;
        m_hasPreferredCol = true;
    }
    const int steps = qAbs(delta);
    const int dir = delta > 0 ? 1 : -1;
    for (int i = 0; i < steps; ++i) {
        const QTextBlock next = dir > 0 ? block.next() : block.previous();
        if (!next.isValid())
            break;
        block = next;
    }
    const QString bText = block.text();
    if (bText.isEmpty())
        return block.position();
    return block.position() + snapToGraphemeBoundary(bText, m_preferredCol);
}

int VimMode::moveWordForward(const QString &text, int pos, int count, bool forOperator) const {
    const int len = static_cast<int>(text.size());
    pos = qBound(0, pos, len);
    for (int step = 0; step < count && pos < len; ++step) {
        const bool lastOperatorStep = forOperator && (step == count - 1);
        const int stepStart = pos;
        const CharClass cls = classifyChar(text.at(pos));
        if (cls == CharClass::Word || cls == CharClass::Punct) {
            while (pos < len && classifyChar(text.at(pos)) == cls) {
                const int next = nextCharPos(text, pos);
                if (next <= pos)
                    break;
                pos = next;
            }
        }
        if (lastOperatorStep) {
            // Do not cross onto the next line on the final step of dw/yw.
            while (pos < len && text.at(pos) != QLatin1Char('\n') && text.at(pos).isSpace()) {
                const int next = nextCharPos(text, pos);
                if (next <= pos)
                    break;
                pos = next;
            }
            if (pos > stepStart || (pos < len && text.at(pos) == QLatin1Char('\n')))
                break;
        }
        while (pos < len) {
            if (text.at(pos) == QLatin1Char('\n')) {
                ++pos;
                if (pos < len && text.at(pos) == QLatin1Char('\n'))
                    break;
                continue;
            }
            if (text.at(pos).isSpace()) {
                const int next = nextCharPos(text, pos);
                if (next <= pos)
                    break;
                pos = next;
                continue;
            }
            break;
        }
    }
    return pos;
}

int VimMode::moveWordBackward(const QString &text, int pos, int count) const {
    const int len = static_cast<int>(text.size());
    pos = qBound(0, pos, len);
    for (int step = 0; step < count && pos > 0; ++step) {
        pos = prevCharPos(text, pos);
        while (pos > 0) {
            if (text.at(pos) == QLatin1Char('\n')) {
                if (text.at(pos - 1) == QLatin1Char('\n'))
                    break;
                const int prev = prevCharPos(text, pos);
                if (prev >= pos)
                    break;
                pos = prev;
                continue;
            }
            if (text.at(pos).isSpace()) {
                const int prev = prevCharPos(text, pos);
                if (prev >= pos)
                    break;
                pos = prev;
                continue;
            }
            break;
        }
        if (text.at(pos) == QLatin1Char('\n') || text.at(pos).isSpace())
            continue;
        const CharClass cls = classifyChar(text.at(pos));
        while (pos > 0) {
            const int prev = prevCharPos(text, pos);
            if (prev >= pos || classifyChar(text.at(prev)) != cls)
                break;
            pos = prev;
        }
    }
    return pos;
}

int VimMode::moveWordEnd(const QString &text, int pos, int count) const {
    const int len = static_cast<int>(text.size());
    if (len == 0)
        return 0;
    pos = qBound(0, pos, len - 1);
    for (int step = 0; step < count && pos < len; ++step) {
        const int saved = pos;
        pos = nextCharPos(text, pos);
        while (pos < len && text.at(pos).isSpace()) {
            const int next = nextCharPos(text, pos);
            if (next <= pos)
                break;
            pos = next;
        }
        if (pos >= len) {
            pos = saved;
            break;
        }
        const CharClass cls = classifyChar(text.at(pos));
        for (;;) {
            const int next = nextCharPos(text, pos);
            if (next <= pos || next >= len || classifyChar(text.at(next)) != cls)
                break;
            pos = next;
        }
    }
    return pos;
}

int VimMode::moveChangeWordEnd(const QString &text, int pos, int count) const {
    const int len = static_cast<int>(text.size());
    pos = qBound(0, pos, len);
    if (pos >= len || text.at(pos) == QLatin1Char('\n'))
        return pos;

    int cur = pos;
    if (count > 1) {
        cur = moveWordForward(text, cur, count - 1, false);
        if (cur >= len)
            return len;
    }

    const CharClass cls = classifyChar(text.at(cur));
    if (cls == CharClass::Word || cls == CharClass::Punct) {
        int end = cur;
        while (end < len && text.at(end) != QLatin1Char('\n')
               && classifyChar(text.at(end)) == cls) {
            const int next = nextCharPos(text, end);
            if (next <= end)
                break;
            end = next;
        }
        return end;
    }
    if (cls == CharClass::Space) {
        int end = cur;
        while (end < len && text.at(end) != QLatin1Char('\n') && text.at(end).isSpace()) {
            const int next = nextCharPos(text, end);
            if (next <= end)
                break;
            end = next;
        }
        return end;
    }
    return cur;
}

int VimMode::moveLineStart(int pos) const {
    if (!m_document)
        return 0;
    const QTextBlock block = m_document->findBlock(qBound(0, pos, docLength()));
    return block.isValid() ? block.position() : 0;
}

int VimMode::moveLineFirstNonBlank(int pos) const {
    if (!m_document)
        return 0;
    const QTextBlock block = m_document->findBlock(qBound(0, pos, docLength()));
    return block.isValid() ? firstNonBlank(block) : 0;
}

int VimMode::moveLineEnd(int pos, int count, bool forOperator) const {
    if (!m_document)
        return 0;
    QTextBlock block = m_document->findBlock(qBound(0, pos, docLength()));
    if (!block.isValid())
        return 0;
    for (int i = 1; i < count && block.next().isValid(); ++i)
        block = block.next();
    const int blockStart = block.position();
    const QString bText = block.text();
    const int blockLen = static_cast<int>(bText.size());
    if (forOperator)
        return blockStart + blockLen;
    if (blockLen == 0)
        return blockStart;
    return blockStart + prevCharPos(bText, blockLen);
}

int VimMode::moveToLine(int lineNumber) const {
    if (!m_document)
        return 0;
    const int clamped = qBound(0, lineNumber, qMax(0, m_document->blockCount() - 1));
    const QTextBlock block = m_document->findBlockByNumber(clamped);
    return block.isValid() ? firstNonBlank(block) : 0;
}

void VimMode::yankToClipboard(const QString &text, bool linewise) {
    m_lastYankText = text;
    m_lastYankLinewise = linewise;
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
}

QString VimMode::readClipboard(bool *linewise) const {
    QString text;
    if (const QClipboard *clipboard = QGuiApplication::clipboard())
        text = clipboard->text();
    if (linewise)
        *linewise = m_lastYankLinewise && !text.isEmpty() && text == m_lastYankText;
    return text;
}

void VimMode::replaceRange(int start, int end, const QString &replacement) {
    if (!m_document)
        return;
    const int len = docLength();
    const int from = qBound(0, start, len);
    const int to = qBound(from, end, len);
    QTextCursor cursor(m_document);
    cursor.beginEditBlock();
    cursor.setPosition(from);
    cursor.setPosition(to, QTextCursor::KeepAnchor);
    cursor.insertText(replacement);
    cursor.endEditBlock();
}

int VimMode::applyLinewiseOperator(QChar op, int firstBlockNum, int lastBlockNum, int originalPos) {
    if (!m_document)
        return 0;
    const int maxBlock = qMax(0, m_document->blockCount() - 1);
    const int fromNum = qBound(0, qMin(firstBlockNum, lastBlockNum), maxBlock);
    const int toNum = qBound(fromNum, qMax(firstBlockNum, lastBlockNum), maxBlock);

    const QTextBlock firstBlk = m_document->findBlockByNumber(fromNum);
    const QTextBlock lastBlk = m_document->findBlockByNumber(toNum);
    if (!firstBlk.isValid() || !lastBlk.isValid())
        return 0;

    const int rangeStart = firstBlk.position();
    const int rangeContentEnd = lastBlk.position() + static_cast<int>(lastBlk.text().size());
    const QString yanked = documentText().mid(rangeStart, rangeContentEnd - rangeStart)
        + QLatin1Char('\n');
    yankToClipboard(yanked, true);

    if (op == QLatin1Char('y')) {
        const QTextBlock origBlk = m_document->findBlock(qBound(0, originalPos, docLength()));
        if (origBlk.isValid() && origBlk.blockNumber() == fromNum)
            return clampNormalPosition(originalPos);
        return clampNormalPosition(firstBlk.position());
    }

    if (op == QLatin1Char('c')) {
        const int baseUndoSteps = m_document->availableUndoSteps();
        replaceRange(rangeStart, rangeContentEnd, QString());
        setMode(Mode::Insert);
        beginCoalescedInsert(baseUndoSteps);
        return rangeStart;
    }

    // Delete ('d'): remove trailing newline if a following block exists,
    // otherwise remove the preceding newline if a previous block exists.
    int delStart = rangeStart;
    int delEnd = rangeContentEnd;
    if (lastBlk.next().isValid()) {
        delEnd = lastBlk.next().position();
    } else if (firstBlk.previous().isValid()) {
        delStart = firstBlk.position() - 1;
    }
    replaceRange(delStart, delEnd, QString());

    const int targetBlockNum = qMin(fromNum, qMax(0, m_document->blockCount() - 1));
    const QTextBlock targetBlk = m_document->findBlockByNumber(targetBlockNum);
    return targetBlk.isValid() ? firstNonBlank(targetBlk) : 0;
}

int VimMode::applyCharwiseOperator(QChar op, int start, int end) {
    if (!m_document)
        return 0;
    const int len = docLength();
    const int from = qBound(0, qMin(start, end), len);
    const int to = qBound(from, qMax(start, end), len);
    if (from == to) {
        if (op == QLatin1Char('c'))
            setMode(Mode::Insert);
        return op == QLatin1Char('c') ? from : clampNormalPosition(from);
    }

    yankToClipboard(documentText().mid(from, to - from), false);
    if (op == QLatin1Char('y'))
        return clampNormalPosition(from);

    const int baseUndoSteps = m_document->availableUndoSteps();
    replaceRange(from, to, QString());
    if (op == QLatin1Char('c')) {
        setMode(Mode::Insert);
        beginCoalescedInsert(baseUndoSteps);
        return from;
    }
    return clampNormalPosition(from);
}

int VimMode::applyPaste(int pos, int count, bool before) {
    if (!m_document)
        return 0;
    bool linewise = false;
    const QString raw = readClipboard(&linewise);
    if (raw.isEmpty())
        return clampNormalPosition(pos);

    QString content = normalizeLineEndings(raw);
    const int len = docLength();
    pos = qBound(0, pos, len);
    const QTextBlock block = m_document->findBlock(pos);
    if (!block.isValid())
        return 0;

    if (linewise) {
        if (content.endsWith(QLatin1Char('\n')))
            content.chop(1);
        QString repeated;
        repeated.reserve(content.size() * count + count);
        for (int i = 0; i < count; ++i) {
            if (i > 0)
                repeated += QLatin1Char('\n');
            repeated += content;
        }
        const int blockStart = block.position();
        const int blockEnd = blockStart + static_cast<int>(block.text().size());
        int newLineStart = 0;
        if (before) {
            replaceRange(blockStart, blockStart, repeated + QLatin1Char('\n'));
            newLineStart = blockStart;
        } else {
            replaceRange(blockEnd, blockEnd, QLatin1Char('\n') + repeated);
            newLineStart = blockEnd + 1;
        }
        const QTextBlock pastedBlk = m_document->findBlock(newLineStart);
        return pastedBlk.isValid() ? firstNonBlank(pastedBlk) : clampNormalPosition(newLineStart);
    }

    QString repeated;
    repeated.reserve(content.size() * count);
    for (int i = 0; i < count; ++i)
        repeated += content;

    const int blockStart = block.position();
    const QString bText = block.text();
    const int blockEnd = blockStart + static_cast<int>(bText.size());
    int insertPos = pos;
    if (!before && pos < blockEnd)
        insertPos = blockStart + nextCharPos(bText, pos - blockStart);

    replaceRange(insertPos, insertPos, repeated);
    const int endOfInsert = insertPos + static_cast<int>(repeated.size());
    const int landed = repeated.isEmpty() ? insertPos : prevCharPos(documentText(), endOfInsert);
    return clampNormalPosition(landed);
}

int VimMode::deleteChars(int pos, int count) {
    if (!m_document)
        return 0;
    const QTextBlock block = m_document->findBlock(qBound(0, pos, docLength()));
    if (!block.isValid() || block.text().isEmpty())
        return block.isValid() ? block.position() : 0;

    const int blockStart = block.position();
    const QString bText = block.text();
    const int bLen = static_cast<int>(bText.size());
    const int localStart = qBound(0, pos - blockStart, bLen);
    int localEnd = localStart;
    for (int i = 0; i < count && localEnd < bLen; ++i)
        localEnd = nextCharPos(bText, localEnd);

    if (localEnd <= localStart)
        return clampNormalPosition(pos);

    return applyCharwiseOperator(QLatin1Char('d'), blockStart + localStart, blockStart + localEnd);
}

void VimMode::syncVisualSelection(int cursorPosition, int selectionStart, int selectionEnd) {
    if (m_mode != Mode::Visual && m_mode != Mode::VisualLine)
        return;

    const int selLo = qMin(selectionStart, selectionEnd);
    const int selHi = qMax(selectionStart, selectionEnd);
    if (m_lastVisualSelStart >= 0 && m_lastVisualSelEnd >= 0
        && selLo == m_lastVisualSelStart && selHi == m_lastVisualSelEnd) {
        return;
    }

    const int len = docLength();
    const int lo = qBound(0, selLo, len);
    const int hi = qBound(lo, selHi, len);
    if (lo == hi) {
        m_visualAnchor = clampNormalPosition(cursorPosition);
        m_visualCursor = m_visualAnchor;
        return;
    }

    const QString docText = documentText();
    if (cursorPosition == lo) {
        m_visualCursor = lo;
        m_visualAnchor = prevCharPos(docText, hi);
    } else {
        m_visualAnchor = lo;
        m_visualCursor = prevCharPos(docText, hi);
    }
}

QVariantMap VimMode::visualResult() {
    if (!m_document) {
        m_lastVisualSelStart = -1;
        m_lastVisualSelEnd = -1;
        return makeResult(0);
    }
    const int len = docLength();
    const int anchor = qBound(0, m_visualAnchor, len);
    const int cursor = qBound(0, m_visualCursor, len);

    if (m_mode == Mode::VisualLine) {
        const QTextBlock anchorBlk = m_document->findBlock(anchor);
        const QTextBlock cursorBlk = m_document->findBlock(cursor);
        if (!anchorBlk.isValid() || !cursorBlk.isValid()) {
            m_lastVisualSelStart = -1;
            m_lastVisualSelEnd = -1;
            return makeResult(0);
        }
        const int firstNum = qMin(anchorBlk.blockNumber(), cursorBlk.blockNumber());
        const int lastNum = qMax(anchorBlk.blockNumber(), cursorBlk.blockNumber());
        const QTextBlock firstBlk = m_document->findBlockByNumber(firstNum);
        const QTextBlock lastBlk = m_document->findBlockByNumber(lastNum);
        const int selStart = firstBlk.position();
        const int selEnd = lastBlk.next().isValid()
            ? lastBlk.next().position()
            : lastBlk.position() + static_cast<int>(lastBlk.text().size());
        m_lastVisualSelStart = selStart;
        m_lastVisualSelEnd = selEnd;
        if (cursorBlk.blockNumber() >= anchorBlk.blockNumber())
            return makeSelectionResult(selStart, selEnd);
        return makeSelectionResult(selEnd, selStart);
    }

    if (len == 0) {
        m_lastVisualSelStart = -1;
        m_lastVisualSelEnd = -1;
        return makeResult(0);
    }

    const QString text = documentText();
    if (cursor >= anchor) {
        const int selEnd = qMin(len, nextCharPos(text, cursor));
        m_lastVisualSelStart = anchor;
        m_lastVisualSelEnd = selEnd;
        return makeSelectionResult(anchor, selEnd);
    }
    const int selEnd = qMin(len, nextCharPos(text, anchor));
    m_lastVisualSelStart = cursor;
    m_lastVisualSelEnd = selEnd;
    return makeSelectionResult(selEnd, cursor);
}

QVariantMap VimMode::handleMotion(const QString &cmd, int pos, int count, bool hasCount) {
    const QString text = documentText();
    int target = pos;
    if (cmd == QLatin1String("h")) {
        target = moveLeft(pos, count);
    } else if (cmd == QLatin1String("l")) {
        target = moveRight(pos, count, false);
    } else if (cmd == QLatin1String("j")) {
        target = moveVertical(pos, count);
    } else if (cmd == QLatin1String("k")) {
        target = moveVertical(pos, -count);
    } else if (cmd == QLatin1String("w")) {
        resetPreferredColumn();
        target = clampNormalPosition(moveWordForward(text, pos, count, false));
    } else if (cmd == QLatin1String("b")) {
        resetPreferredColumn();
        target = clampNormalPosition(moveWordBackward(text, pos, count));
    } else if (cmd == QLatin1String("e")) {
        resetPreferredColumn();
        target = clampNormalPosition(moveWordEnd(text, pos, count));
    } else if (cmd == QLatin1String("0")) {
        resetPreferredColumn();
        target = moveLineStart(pos);
    } else if (cmd == QLatin1String("^")) {
        resetPreferredColumn();
        target = moveLineFirstNonBlank(pos);
    } else if (cmd == QLatin1String("$")) {
        resetPreferredColumn();
        target = moveLineEnd(pos, count, false);
    } else if (cmd == QLatin1String("gg")) {
        resetPreferredColumn();
        target = moveToLine(hasCount ? count - 1 : 0);
    } else if (cmd == QLatin1String("G")) {
        resetPreferredColumn();
        target = moveToLine(hasCount ? count - 1 : (m_document ? m_document->blockCount() - 1 : 0));
    }
    return makeResult(target);
}

QVariantMap VimMode::handleOperatorMotion(QChar op, const QString &cmd, int pos, int count, bool hasCount) {
    if (!m_document)
        return makeResult(0);
    const QString text = documentText();
    const QTextBlock startBlk = m_document->findBlock(qBound(0, pos, docLength()));
    if (!startBlk.isValid())
        return makeResult(0);

    resetPreferredColumn();

    if (cmd == QLatin1String("j") || cmd == QLatin1String("k")) {
        const int target = moveVertical(pos, cmd == QLatin1String("j") ? count : -count);
        if (target == pos)
            return makeResult(clampNormalPosition(pos));
        const QTextBlock endBlk = m_document->findBlock(target);
        if (!endBlk.isValid())
            return makeResult(clampNormalPosition(pos));

        QTextLayout *startLayout = ensureBlockLayout(startBlk);
        QTextLayout *endLayout = (endBlk == startBlk) ? startLayout : ensureBlockLayout(endBlk);

        const QTextBlock &topBlk = pos <= target ? startBlk : endBlk;
        const int topPos = pos <= target ? pos : target;
        QTextLayout *topLayout = pos <= target ? startLayout : endLayout;

        const QTextBlock &botBlk = pos <= target ? endBlk : startBlk;
        const int botPos = pos <= target ? target : pos;
        QTextLayout *botLayout = pos <= target ? endLayout : startLayout;

        const bool topWrapped = topLayout && topLayout->lineCount() > 1;
        const bool botWrapped = botLayout && botLayout->lineCount() > 1;

        if (topWrapped || botWrapped) {
            int topLineIdx = 0;
            if (topWrapped) {
                QTextLine topLine = topLayout->lineForTextPosition(topPos - topBlk.position());
                if (!topLine.isValid())
                    topLine = topLayout->lineAt(0);
                topLineIdx = topLine.lineNumber();
            }

            int botLineIdx = 0;
            if (botWrapped) {
                QTextLine botLine = botLayout->lineForTextPosition(botPos - botBlk.position());
                if (!botLine.isValid())
                    botLine = botLayout->lineAt(botLayout->lineCount() - 1);
                botLineIdx = botLine.lineNumber();
            }

            const bool coversTop = !topWrapped || topLineIdx == 0;
            const bool coversBot = !botWrapped || botLineIdx == botLayout->lineCount() - 1;
            if (!coversTop || !coversBot) {
                const int rangeStart = topWrapped
                    ? topBlk.position() + topLayout->lineAt(topLineIdx).textStart()
                    : topBlk.position();
                int rangeEnd = botBlk.position() + static_cast<int>(botBlk.text().size());
                if (botWrapped) {
                    const QTextLine botLine = botLayout->lineAt(botLineIdx);
                    rangeEnd = botBlk.position() + botLine.textStart() + botLine.textLength();
                }
                return makeResult(applyCharwiseOperator(op, rangeStart, rangeEnd));
            }
        }

        return makeResult(applyLinewiseOperator(op, startBlk.blockNumber(), endBlk.blockNumber(), pos));
    }
    if (cmd == QLatin1String("gg")) {
        const int targetLine = hasCount ? count - 1 : 0;
        return makeResult(applyLinewiseOperator(op, startBlk.blockNumber(), targetLine, pos));
    }
    if (cmd == QLatin1String("G")) {
        const int targetLine = hasCount ? count - 1 : qMax(0, m_document->blockCount() - 1);
        return makeResult(applyLinewiseOperator(op, startBlk.blockNumber(), targetLine, pos));
    }
    if (cmd == QLatin1String("h")) {
        const int target = moveLeft(pos, count);
        return makeResult(applyCharwiseOperator(op, target, pos));
    }
    if (cmd == QLatin1String("l")) {
        const int target = moveRight(pos, count, true);
        return makeResult(applyCharwiseOperator(op, pos, target));
    }
    if (cmd == QLatin1String("w")) {
        const int target = op == QLatin1Char('c')
            ? moveChangeWordEnd(text, pos, count)
            : moveWordForward(text, pos, count, true);
        return makeResult(applyCharwiseOperator(op, pos, target));
    }
    if (cmd == QLatin1String("b")) {
        const int target = moveWordBackward(text, pos, count);
        return makeResult(applyCharwiseOperator(op, target, pos));
    }
    if (cmd == QLatin1String("e")) {
        const int end = moveWordEnd(text, pos, count);
        const int len = static_cast<int>(text.size());
        const int exclusiveEnd = len == 0 ? 0 : qMin(len, nextCharPos(text, end));
        return makeResult(applyCharwiseOperator(op, pos, exclusiveEnd));
    }
    if (cmd == QLatin1String("0")) {
        const int target = moveLineStart(pos);
        return makeResult(applyCharwiseOperator(op, target, pos));
    }
    if (cmd == QLatin1String("^")) {
        const int target = moveLineFirstNonBlank(pos);
        return makeResult(applyCharwiseOperator(op, target, pos));
    }
    if (cmd == QLatin1String("$")) {
        const int target = moveLineEnd(pos, count, true);
        return makeResult(applyCharwiseOperator(op, pos, target));
    }
    return makeResult(clampNormalPosition(pos));
}

QVariantMap VimMode::handleVisualKey(const QString &cmd, int count, bool hasCount) {
    if (!m_document)
        return makeResult(0);
    const int len = docLength();
    m_visualAnchor = qBound(0, m_visualAnchor, len);
    m_visualCursor = qBound(0, m_visualCursor, len);

    if (cmd == QLatin1String("v")) {
        clearPending();
        if (m_mode == Mode::Visual) {
            setMode(Mode::Normal);
            return makeResult(clampNormalPosition(m_visualCursor));
        }
        setMode(Mode::Visual);
        return visualResult();
    }
    if (cmd == QLatin1String("V")) {
        clearPending();
        if (m_mode == Mode::VisualLine) {
            setMode(Mode::Normal);
            return makeResult(clampNormalPosition(m_visualCursor));
        }
        setMode(Mode::VisualLine);
        return visualResult();
    }
    if (cmd == QLatin1String("/")) {
        clearPending();
        setMode(Mode::Normal);
        emit findRequested();
        return makeResult(clampNormalPosition(m_visualCursor));
    }

    if (cmd == QLatin1String("d") || cmd == QLatin1String("x")
        || cmd == QLatin1String("y") || cmd == QLatin1String("c")) {
        const QChar op = cmd == QLatin1String("x") ? QLatin1Char('d') : cmd.at(0);
        clearPending();
        resetPreferredColumn();
        const bool linewise = (m_mode == Mode::VisualLine);
        setMode(Mode::Normal);
        if (linewise) {
            const int b1 = m_document->findBlock(m_visualAnchor).blockNumber();
            const int b2 = m_document->findBlock(m_visualCursor).blockNumber();
            const int firstPos = m_document->findBlockByNumber(qMin(b1, b2)).position();
            return makeResult(applyLinewiseOperator(op, b1, b2, firstPos));
        }
        const QString text = documentText();
        const int from = qMin(m_visualAnchor, m_visualCursor);
        const int maxPos = qMax(m_visualAnchor, m_visualCursor);
        const int to = len == 0 ? 0 : qMin(len, nextCharPos(text, maxPos));
        return makeResult(applyCharwiseOperator(op, from, to));
    }

    if (cmd == QLatin1String("p") || cmd == QLatin1String("P")) {
        clearPending();
        resetPreferredColumn();
        bool clipLinewise = false;
        const QString raw = readClipboard(&clipLinewise);
        const bool visualLine = (m_mode == Mode::VisualLine);
        setMode(Mode::Normal);
        if (raw.isEmpty())
            return makeResult(clampNormalPosition(m_visualCursor));
        QString content = normalizeLineEndings(raw);
        if (visualLine) {
            const int b1 = m_document->findBlock(m_visualAnchor).blockNumber();
            const int b2 = m_document->findBlock(m_visualCursor).blockNumber();
            const QTextBlock firstBlk = m_document->findBlockByNumber(qMin(b1, b2));
            const QTextBlock lastBlk = m_document->findBlockByNumber(qMax(b1, b2));
            const int from = firstBlk.position();
            const int to = lastBlk.position() + static_cast<int>(lastBlk.text().size());
            const QString replaced = documentText().mid(from, to - from) + QLatin1Char('\n');
            if (content.endsWith(QLatin1Char('\n')))
                content.chop(1);
            replaceRange(from, to, content);
            yankToClipboard(replaced, true);
            return makeResult(firstNonBlank(m_document->findBlock(from)));
        }
        const QString text = documentText();
        const int from = qMin(m_visualAnchor, m_visualCursor);
        const int maxPos = qMax(m_visualAnchor, m_visualCursor);
        const int to = len == 0 ? 0 : qMin(len, nextCharPos(text, maxPos));
        const QString replaced = text.mid(from, to - from);
        replaceRange(from, to, content);
        yankToClipboard(replaced, false);
        const int landed = content.isEmpty()
            ? from
            : prevCharPos(documentText(), from + static_cast<int>(content.size()));
        return makeResult(clampNormalPosition(landed));
    }

    // Motions extend the visual selection.
    if (cmd == QLatin1String("h") || cmd == QLatin1String("j") || cmd == QLatin1String("k")
        || cmd == QLatin1String("l") || cmd == QLatin1String("w") || cmd == QLatin1String("b")
        || cmd == QLatin1String("e") || cmd == QLatin1String("0") || cmd == QLatin1String("^")
        || cmd == QLatin1String("$") || cmd == QLatin1String("gg") || cmd == QLatin1String("G")) {
        clearPending();
        const QVariantMap moved = handleMotion(cmd, m_visualCursor, count, hasCount);
        m_visualCursor = moved.value(QStringLiteral("cursorPosition")).toInt();
        return visualResult();
    }

    clearPending();
    return visualResult();
}

QVariantMap VimMode::handleKey(int key, int modifiersInt, const QString &text,
                               int cursorPosition, int selectionStart, int selectionEnd) {
    if (!m_enabled || !m_document)
        return makeUnhandled();

    if (isModifierOnlyKey(key))
        return makeUnhandled();

    const Qt::KeyboardModifiers modifiers(modifiersInt);
    const bool hasCtrl = modifiers.testFlag(Qt::ControlModifier);
    const bool hasAlt = modifiers.testFlag(Qt::AltModifier);
    const bool hasMeta = modifiers.testFlag(Qt::MetaModifier);
    const bool hasShift = modifiers.testFlag(Qt::ShiftModifier);

    const bool isEscape = (key == Qt::Key_Escape && !hasCtrl && !hasAlt && !hasMeta)
        || (key == Qt::Key_BracketLeft && hasCtrl && !hasAlt && !hasMeta);

    // Insert mode only intercepts Escape / Ctrl+[.
    if (m_mode == Mode::Insert) {
        if (!isEscape)
            return makeUnhandled();
        finishCoalescedInsert();
        clearPending();
        resetPreferredColumn();
        setMode(Mode::Normal);
        const int len = docLength();
        const int pos = qBound(0, cursorPosition, len);
        const QTextBlock block = m_document->findBlock(pos);
        if (block.isValid() && pos > block.position())
            return makeResult(clampNormalPosition(prevCharPos(documentText(), pos)));
        return makeResult(clampNormalPosition(pos));
    }

    // Escape / Ctrl+[ exits Visual modes or cancels pending Normal-mode state.
    if (isEscape) {
        clearPending();
        resetPreferredColumn();
        if (m_mode == Mode::Visual || m_mode == Mode::VisualLine) {
            syncVisualSelection(cursorPosition, selectionStart, selectionEnd);
            const int target = clampNormalPosition(m_visualCursor);
            setMode(Mode::Normal);
            return makeResult(target);
        }
        return makeResult(clampNormalPosition(cursorPosition));
    }

    // Ctrl+r: redo in Normal mode.
    if (m_mode == Mode::Normal && hasCtrl && !hasAlt && !hasMeta && !hasShift
        && key == Qt::Key_R) {
        const int count = qMax(1, m_count);
        clearPending();
        resetPreferredColumn();
        QTextCursor cursor(m_document);
        cursor.setPosition(qBound(0, cursorPosition, docLength()));
        for (int i = 0; i < count && m_document->isRedoAvailable(); ++i)
            m_document->redo(&cursor);
        return makeResult(clampNormalPosition(cursor.position()));
    }

    // Let all other Ctrl / Alt / Meta shortcuts pass through untouched.
    if (hasCtrl || hasAlt || hasMeta)
        return makeUnhandled();

    // Let navigation / function keys (arrows, PageUp/Down, F-keys, Shift+Insert) pass through.
    switch (key) {
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
    case Qt::Key_Home:
    case Qt::Key_End:
    case Qt::Key_PageUp:
    case Qt::Key_PageDown:
    case Qt::Key_Insert:
        return makeUnhandled();
    default:
        if (key >= Qt::Key_F1 && key <= Qt::Key_F35)
            return makeUnhandled();
        break;
    }

    syncVisualSelection(cursorPosition, selectionStart, selectionEnd);

    const int pos = clampNormalPosition(cursorPosition);
    const QString cmd = commandCharForKey(key, modifiers, text);

    // Swallow non-command editing keys (Enter, Backspace, Delete, Tab, etc.) in Normal/Visual.
    if (cmd.isEmpty()) {
        clearPending();
        return (m_mode == Mode::Visual || m_mode == Mode::VisualLine)
            ? visualResult()
            : makeResult(pos);
    }

    // Handle pending 'g' prefix (gg).
    if (m_pendingG) {
        m_pendingG = false;
        if (cmd == QLatin1String("g")) {
            const bool hasCount = (m_count > 0 || m_operatorCount > 0);
            const int effectiveCount = qMax(1, m_count) * qMax(1, m_operatorCount);
            const QChar op = m_pendingOperator;
            clearPending();
            if (m_mode == Mode::Visual || m_mode == Mode::VisualLine)
                return handleVisualKey(QStringLiteral("gg"), effectiveCount, hasCount);
            if (!op.isNull())
                return handleOperatorMotion(op, QStringLiteral("gg"), pos, effectiveCount, hasCount);
            return handleMotion(QStringLiteral("gg"), pos, effectiveCount, hasCount);
        }
        clearPending();
        return (m_mode == Mode::Visual || m_mode == Mode::VisualLine)
            ? visualResult()
            : makeResult(pos);
    }

    // Accumulate numeric counts ('1'-'9', or '0' when already accumulating a count).
    if (cmd.size() == 1 && cmd.at(0).isDigit()) {
        const int digit = static_cast<int>(cmd.at(0).unicode()) - '0';
        int &activeCount = m_pendingOperator.isNull() ? m_count : m_operatorCount;
        if (digit != 0 || activeCount > 0) {
            activeCount = qMin(kMaxCount, activeCount * 10 + digit);
            return (m_mode == Mode::Visual || m_mode == Mode::VisualLine)
                ? visualResult()
                : makeResult(pos);
        }
    }

    // Start 'g' prefix.
    if (cmd == QLatin1String("g")) {
        m_pendingG = true;
        return (m_mode == Mode::Visual || m_mode == Mode::VisualLine)
            ? visualResult()
            : makeResult(pos);
    }

    // Visual & Visual Line modes.
    if (m_mode == Mode::Visual || m_mode == Mode::VisualLine) {
        const bool hasCount = m_count > 0;
        const int count = qMax(1, m_count);
        return handleVisualKey(cmd, count, hasCount);
    }

    // Operator-pending state (after d, y, or c).
    if (!m_pendingOperator.isNull()) {
        const QChar op = m_pendingOperator;
        const bool hasCount = (m_count > 0 || m_operatorCount > 0);
        const int effectiveCount = qMax(1, m_count) * qMax(1, m_operatorCount);
        clearPending();

        // Doubled operator: dd, yy, cc.
        if (cmd.size() == 1 && cmd.at(0) == op) {
            resetPreferredColumn();
            const QTextBlock startBlk = m_document->findBlock(pos);
            if (!startBlk.isValid())
                return makeResult(0);
            const int firstNum = startBlk.blockNumber();
            const int lastNum = qMin(qMax(0, m_document->blockCount() - 1),
                                     firstNum + effectiveCount - 1);
            return makeResult(applyLinewiseOperator(op, firstNum, lastNum, pos));
        }

        if (cmd == QLatin1String("h") || cmd == QLatin1String("j") || cmd == QLatin1String("k")
            || cmd == QLatin1String("l") || cmd == QLatin1String("w") || cmd == QLatin1String("b")
            || cmd == QLatin1String("e") || cmd == QLatin1String("0") || cmd == QLatin1String("^")
            || cmd == QLatin1String("$") || cmd == QLatin1String("G")) {
            return handleOperatorMotion(op, cmd, pos, effectiveCount, hasCount);
        }

        return makeResult(pos);
    }

    // Normal mode dispatch.
    const bool hasCount = m_count > 0;
    const int count = qMax(1, m_count);

    // Operators: d, y, c enter operator-pending state.
    if (cmd == QLatin1String("d") || cmd == QLatin1String("y") || cmd == QLatin1String("c")) {
        m_pendingOperator = cmd.at(0);
        m_operatorCount = 0;
        return makeResult(pos);
    }

    clearPending();

    // Motions.
    if (cmd == QLatin1String("h") || cmd == QLatin1String("j") || cmd == QLatin1String("k")
        || cmd == QLatin1String("l") || cmd == QLatin1String("w") || cmd == QLatin1String("b")
        || cmd == QLatin1String("e") || cmd == QLatin1String("0") || cmd == QLatin1String("^")
        || cmd == QLatin1String("$") || cmd == QLatin1String("G")) {
        return handleMotion(cmd, pos, count, hasCount);
    }

    // Enter Insert mode.
    if (cmd == QLatin1String("i")) {
        resetPreferredColumn();
        setMode(Mode::Insert);
        return makeResult(pos);
    }
    if (cmd == QLatin1String("a")) {
        resetPreferredColumn();
        setMode(Mode::Insert);
        const QTextBlock block = m_document->findBlock(pos);
        if (!block.isValid() || block.text().isEmpty())
            return makeResult(pos);
        const int blockStart = block.position();
        return makeResult(blockStart + nextCharPos(block.text(), pos - blockStart));
    }
    if (cmd == QLatin1String("I")) {
        resetPreferredColumn();
        setMode(Mode::Insert);
        return makeResult(moveLineFirstNonBlank(pos));
    }
    if (cmd == QLatin1String("A")) {
        resetPreferredColumn();
        setMode(Mode::Insert);
        return makeResult(moveLineEnd(pos, 1, true));
    }
    if (cmd == QLatin1String("o")) {
        resetPreferredColumn();
        const int baseUndoSteps = m_document->availableUndoSteps();
        const int lineEnd = moveLineEnd(pos, 1, true);
        replaceRange(lineEnd, lineEnd, QStringLiteral("\n"));
        setMode(Mode::Insert);
        beginCoalescedInsert(baseUndoSteps);
        return makeResult(lineEnd + 1);
    }
    if (cmd == QLatin1String("O")) {
        resetPreferredColumn();
        const int baseUndoSteps = m_document->availableUndoSteps();
        const int lineStart = moveLineStart(pos);
        replaceRange(lineStart, lineStart, QStringLiteral("\n"));
        setMode(Mode::Insert);
        beginCoalescedInsert(baseUndoSteps);
        return makeResult(lineStart);
    }

    // Visual & Visual Line modes.
    if (cmd == QLatin1String("v")) {
        m_visualAnchor = pos;
        m_visualCursor = pos;
        setMode(Mode::Visual);
        return visualResult();
    }
    if (cmd == QLatin1String("V")) {
        m_visualAnchor = pos;
        m_visualCursor = pos;
        setMode(Mode::VisualLine);
        return visualResult();
    }

    // Edits: x, p, P, u.
    if (cmd == QLatin1String("x")) {
        resetPreferredColumn();
        return makeResult(deleteChars(pos, count));
    }
    if (cmd == QLatin1String("p")) {
        resetPreferredColumn();
        return makeResult(applyPaste(pos, count, false));
    }
    if (cmd == QLatin1String("P")) {
        resetPreferredColumn();
        return makeResult(applyPaste(pos, count, true));
    }
    if (cmd == QLatin1String("u")) {
        resetPreferredColumn();
        QTextCursor cursor(m_document);
        cursor.setPosition(pos);
        for (int i = 0; i < count && m_document->isUndoAvailable(); ++i)
            m_document->undo(&cursor);
        return makeResult(clampNormalPosition(cursor.position()));
    }

    // Search: / opens the existing find bar.
    if (cmd == QLatin1String("/")) {
        emit findRequested();
        return makeResult(pos);
    }

    // Any other unmodified key in Normal mode is swallowed so typing does not insert text.
    return makeResult(pos);
}
