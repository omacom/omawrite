#pragma once

#include <QChar>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantMap>

class QTextBlock;
class QTextDocument;
class QTextLayout;

class VimMode : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(Mode mode READ mode NOTIFY modeChanged)
    Q_PROPERTY(QString modeLabel READ modeLabel NOTIFY stateChanged)
    Q_PROPERTY(bool blockCursor READ blockCursor NOTIFY stateChanged)

public:
    enum class Mode {
        Normal,
        Insert,
        Visual,
        VisualLine
    };
    Q_ENUM(Mode)

    explicit VimMode(QObject *parent = nullptr);

    void setDocument(QTextDocument *document);

    bool enabled() const { return m_enabled; }
    void setEnabled(bool enabled);

    Mode mode() const { return m_mode; }
    QString modeLabel() const;
    bool blockCursor() const;

    void resetState();

    Q_INVOKABLE int clampNormalPosition(int position) const;
    Q_INVOKABLE QVariantMap handleKey(int key, int modifiers, const QString &text,
                                      int cursorPosition, int selectionStart, int selectionEnd);

signals:
    void enabledChanged();
    void modeChanged();
    void stateChanged();
    void findRequested();

private:
    enum class CharClass { Space, Newline, Word, Punct };

    static CharClass classifyChar(QChar c);
    static QString commandCharForKey(int key, Qt::KeyboardModifiers modifiers, const QString &text);
    static bool isModifierOnlyKey(int key);
    static int firstNonBlank(const QTextBlock &block);
    static int nextCharPos(const QString &text, int pos);
    static int prevCharPos(const QString &text, int pos);

    int docLength() const;
    QString documentText() const;
    QTextLayout *ensureBlockLayout(const QTextBlock &block) const;
    void setMode(Mode mode);
    void beginCoalescedInsert(int baseUndoSteps);
    void finishCoalescedInsert();
    void clearPending();
    void resetPreferredColumn();

    int moveLeft(int pos, int count);
    int moveRight(int pos, int count, bool allowLineEnd);
    int moveVertical(int pos, int delta);
    int moveWordForward(const QString &text, int pos, int count, bool forOperator) const;
    int moveWordBackward(const QString &text, int pos, int count) const;
    int moveWordEnd(const QString &text, int pos, int count) const;
    int moveChangeWordEnd(const QString &text, int pos, int count) const;
    int moveLineStart(int pos) const;
    int moveLineFirstNonBlank(int pos) const;
    int moveLineEnd(int pos, int count, bool forOperator) const;
    int moveToLine(int lineNumber) const;

    void yankToClipboard(const QString &text, bool linewise);
    QString readClipboard(bool *linewise) const;
    void replaceRange(int start, int end, const QString &replacement);
    int applyLinewiseOperator(QChar op, int firstBlockNum, int lastBlockNum, int originalPos);
    int applyCharwiseOperator(QChar op, int start, int end);
    int applyPaste(int pos, int count, bool before);
    int deleteChars(int pos, int count);

    void syncVisualSelection(int cursorPosition, int selectionStart, int selectionEnd);
    QVariantMap visualResult();
    QVariantMap handleVisualKey(const QString &cmd, int count, bool hasCount);
    QVariantMap handleMotion(const QString &cmd, int pos, int count, bool hasCount);
    QVariantMap handleOperatorMotion(QChar op, const QString &cmd, int pos, int count, bool hasCount);

    QPointer<QTextDocument> m_document;
    bool m_enabled = false;
    Mode m_mode = Mode::Normal;
    int m_count = 0;
    int m_operatorCount = 0;
    QChar m_pendingOperator;
    bool m_pendingG = false;

    int m_visualAnchor = 0;
    int m_visualCursor = 0;
    int m_lastVisualSelStart = -1;
    int m_lastVisualSelEnd = -1;

    bool m_coalesceInsertPending = false;
    int m_coalesceBaseUndoSteps = 0;
    bool m_coalescing = false;

    bool m_hasPreferredX = false;
    qreal m_preferredX = 0.0;
    bool m_hasPreferredCol = false;
    int m_preferredCol = 0;

    QString m_lastYankText;
    bool m_lastYankLinewise = false;
};
