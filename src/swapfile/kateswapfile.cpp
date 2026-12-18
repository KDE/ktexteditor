/*
    SPDX-FileCopyrightText: 2010-2018 Dominik Haumann <dhaumann@kde.org>
    SPDX-FileCopyrightText: 2010 Diana-Victoria Tiriplica <diana.tiriplica@gmail.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "config.h"

#include "katebuffer.h"
#include "kateconfig.h"
#include "katedocument.h"
#include "katepartdebug.h"
#include "kateswapdiffcreator.h"
#include "kateswapfile.h"
#include "katetextbuffer.h"
#include "kateundomanager.h"
#include "ktexteditor/message.h"
#include <ktexteditor/view.h>

#include <KLocalizedString>
#include <KStandardGuiItem>

#include <limits>

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>

#ifndef Q_OS_WIN
#include <unistd.h>
#else
#include <io.h>
#endif

// swap file version header
const static char swapFileVersionString[] = "Kate Swap File 2.0";

// tokens for swap files
const static qint8 EA_StartEditing = 'S';
const static qint8 EA_FinishEditing = 'E';
const static qint8 EA_WrapLine = 'W';
const static qint8 EA_UnwrapLine = 'U';
const static qint8 EA_InsertText = 'I';
const static qint8 EA_RemoveText = 'R';

namespace Kate
{
QTimer *SwapFile::s_timer = nullptr;

SwapFile::SwapFile(KTextEditor::DocumentPrivate *document)
    : QObject(document)
    , m_document(document)
    , m_trackingEnabled(false)
    , m_recovered(false)
    , m_needSync(false)
{
    // fixed version of serialisation
    m_stream.setVersion(QDataStream::Qt_4_6);

    // connect the timer
    connect(syncTimer(), &QTimer::timeout, this, &Kate::SwapFile::writeFileToDisk, Qt::DirectConnection);

    // connecting the signals
    connect(&m_document->buffer(), &KateBuffer::saved, this, &Kate::SwapFile::fileSaved);
    connect(&m_document->buffer(), &KateBuffer::loaded, this, &Kate::SwapFile::fileLoaded);
    connect(m_document, &KTextEditor::Document::configChanged, this, &SwapFile::configChanged);

    // tracking on!
    setTrackingEnabled(true);
}

SwapFile::~SwapFile()
{
    // only remove swap file after data recovery (bug #304576)
    if (!shouldRecover()) {
        removeSwapFile();
    }
}

void SwapFile::configChanged()
{
}

void SwapFile::setTrackingEnabled(bool enable)
{
    if (m_trackingEnabled == enable) {
        return;
    }

    m_trackingEnabled = enable;

    if (m_trackingEnabled) {
        connect(m_document, &KTextEditor::Document::editingStarted, this, &Kate::SwapFile::startEditing);
        connect(m_document, &KTextEditor::Document::editingFinished, this, &Kate::SwapFile::finishEditing);
        connect(m_document, &KTextEditor::DocumentPrivate::modifiedChanged, this, &SwapFile::modifiedChanged);

        connect(m_document, &KTextEditor::Document::lineWrapped, this, &Kate::SwapFile::wrapLine);
        connect(m_document, &KTextEditor::Document::lineUnwrapped, this, &Kate::SwapFile::unwrapLine);
        connect(m_document, &KTextEditor::Document::textInserted, this, &Kate::SwapFile::insertText);
        connect(m_document, &KTextEditor::Document::textRemoved, this, &Kate::SwapFile::removeText);
    } else {
        disconnect(m_document, &KTextEditor::Document::editingStarted, this, &Kate::SwapFile::startEditing);
        disconnect(m_document, &KTextEditor::Document::editingFinished, this, &Kate::SwapFile::finishEditing);
        disconnect(m_document, &KTextEditor::DocumentPrivate::modifiedChanged, this, &SwapFile::modifiedChanged);

        disconnect(m_document, &KTextEditor::Document::lineWrapped, this, &Kate::SwapFile::wrapLine);
        disconnect(m_document, &KTextEditor::Document::lineUnwrapped, this, &Kate::SwapFile::unwrapLine);
        disconnect(m_document, &KTextEditor::Document::textInserted, this, &Kate::SwapFile::insertText);
        disconnect(m_document, &KTextEditor::Document::textRemoved, this, &Kate::SwapFile::removeText);
    }
}

void SwapFile::fileClosed()
{
    // remove old swap file, file is now closed
    if (!shouldRecover()) {
        removeSwapFile();
    } else {
        m_document->setReadWrite(true);
    }

    // purge filename
    updateFileName();
}

KTextEditor::DocumentPrivate *SwapFile::document()
{
    return m_document;
}

bool SwapFile::openForReading(QFile &file)
{
    // Limit the swap file size to avoid excessive memory consumption during recovery.
    constexpr qint64 maxSwapFileSize = 256 * 1024 * 1024;
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly)) {
        return false;
    }
    if (file.size() > maxSwapFileSize) {
        file.close();
        return false;
    }
    return true;
}

bool SwapFile::isValidSwapFile(QDataStream &stream, bool checkDigest) const
{
    QByteArray header;
    stream >> header;
    if (stream.status() != QDataStream::Ok || header != swapFileVersionString) {
        qCWarning(LOG_KTE) << "Can't open swap file, wrong version";
        return false;
    }

    QByteArray checksum;
    stream >> checksum;
    if (stream.status() != QDataStream::Ok) {
        return false;
    }
    if (checkDigest && checksum != m_document->checksum()) {
        qCWarning(LOG_KTE) << "Can't recover from swap file, checksum of document has changed";
        return false;
    }

    return true;
}

void SwapFile::disableRecovery()
{
    // Clearing the path prevents later edits or cleanup from modifying this file.
    m_swapfile.setFileName(QString());
    if (m_swapMessage) {
        m_swapMessage->deleteLater();
    }
    m_document->postMessage(
        new KTextEditor::Message(i18n("The swap file cannot be read or exceeds 256 MiB. Recovery and swap file recording are disabled for this document."),
                                 KTextEditor::Message::Warning));
}

void SwapFile::fileLoaded(const QString &)
{
    if (!updateFileName()) {
        return;
    }

    if (!m_swapfile.exists()) {
        return;
    }

    QFile peekFile(m_swapfile.fileName());
    if (!openForReading(peekFile)) {
        disableRecovery();
        return;
    }

    QDataStream stream(&peekFile);
    const bool valid = isValidSwapFile(stream, true);
    // Windows may refuse to remove the file while it is still open.
    peekFile.close();
    if (!valid) {
        removeSwapFile();
        return;
    }

    // show swap file message
    m_document->setReadWrite(false);
    showSwapFileMessage();
}

void SwapFile::modifiedChanged()
{
    if (!m_document->isModified() && !shouldRecover()) {
        // the file is not modified and we are not in recover mode
        removeSwapFile();
    }
}

void SwapFile::recover()
{
    m_document->setReadWrite(true);

    // Edits made while the recovery prompt was visible may already be in the swap file.
    if (m_swapfile.isOpen()) {
        qCWarning(LOG_KTE) << "Attempt to recover an already modified document. Aborting";
        removeSwapFile();
        return;
    }

    // The file may have changed since the recovery prompt appeared.
    if (!openForReading(m_swapfile)) {
        if (m_swapfile.exists()) {
            disableRecovery();
        }
        return;
    }

    m_recovered = true;
    m_stream.setDevice(&m_swapfile);
    const bool success = recover(m_stream);

    m_stream.setDevice(nullptr);
    m_swapfile.close();

    if (!success) {
        removeSwapFile();
    }

    // recover can also be called through the KTE::RecoveryInterface.
    // Make sure, the message is hidden in this case as well.
    if (m_swapMessage) {
        m_swapMessage->deleteLater();
    }
}

bool SwapFile::recover(QDataStream &stream, bool checkDigest)
{
    if (!isValidSwapFile(stream, checkDigest)) {
        return false;
    }

    // Do not record replayed edits in the swap file.
    setTrackingEnabled(false);

    bool firstEditInGroup = false;
    KTextEditor::Cursor undoCursor = KTextEditor::Cursor::invalid();
    KTextEditor::Cursor redoCursor = KTextEditor::Cursor::invalid();

    // Even a small swap file can contain many edit records.
    int remainingRecords = 1'000'000;
    const auto validPosition = [this](int line, int column) {
        return line >= 0 && line < m_document->lines() && column >= 0 && column <= m_document->lineLength(line);
    };
    bool editRunning = false;
    bool incompleteRecovery = false;
    while (!incompleteRecovery && !stream.atEnd()) {
        qint8 type = 0;
        stream >> type;
        const bool validGroup = editRunning ? type != EA_StartEditing : type == EA_StartEditing;
        if (stream.status() != QDataStream::Ok || !validGroup || --remainingRecords < 0) {
            incompleteRecovery = true;
            break;
        }
        switch (type) {
        case EA_StartEditing: {
            m_document->editStart();
            editRunning = true;
            firstEditInGroup = true;
            undoCursor = KTextEditor::Cursor::invalid();
            redoCursor = KTextEditor::Cursor::invalid();
            break;
        }
        case EA_FinishEditing: {
            m_document->editEnd();

            // empty editStart() / editEnd() groups exist: only set cursor if required
            if (!firstEditInGroup) {
                // set undo/redo cursor of last KateUndoGroup of the undo manager
                m_document->undoManager()->setUndoRedoCursorsOfLastGroup(undoCursor, redoCursor);
                m_document->undoManager()->undoSafePoint();
            }
            firstEditInGroup = false;
            editRunning = false;
            break;
        }
        case EA_WrapLine: {
            int line = 0;
            int column = 0;
            stream >> line >> column;

            if (stream.status() != QDataStream::Ok || !validPosition(line, column) || !m_document->editWrapLine(line, column, true)) {
                incompleteRecovery = true;
                break;
            }

            if (firstEditInGroup) {
                firstEditInGroup = false;
                undoCursor = KTextEditor::Cursor(line, column);
            }
            redoCursor = KTextEditor::Cursor(line + 1, 0);

            break;
        }
        case EA_UnwrapLine: {
            int line = 0;
            stream >> line;

            if (stream.status() != QDataStream::Ok || line <= 0 || line >= m_document->lines()) {
                incompleteRecovery = true;
                break;
            }

            const int undoColumn = m_document->lineLength(line - 1);

            if (m_document->lineLength(line) > std::numeric_limits<int>::max() - undoColumn || !m_document->editUnWrapLine(line - 1, true, 0)) {
                incompleteRecovery = true;
                break;
            }

            if (firstEditInGroup) {
                firstEditInGroup = false;
                undoCursor = KTextEditor::Cursor(line, 0);
            }
            redoCursor = KTextEditor::Cursor(line - 1, undoColumn);

            break;
        }
        case EA_InsertText: {
            int line;
            int column;
            QByteArray text;
            stream >> line >> column >> text;
            if (stream.status() != QDataStream::Ok || !validPosition(line, column)) {
                incompleteRecovery = true;
                break;
            }
            // Line breaks have dedicated wrap records.
            const QString textStr = QString::fromUtf8(text);
            if (textStr.isEmpty() || textStr.contains(QLatin1Char('\n')) || textStr.size() > std::numeric_limits<int>::max() - m_document->lineLength(line)
                || !m_document->insertText(KTextEditor::Cursor(line, column), textStr)) {
                incompleteRecovery = true;
                break;
            }

            if (firstEditInGroup) {
                firstEditInGroup = false;
                undoCursor = KTextEditor::Cursor(line, column);
            }
            redoCursor = KTextEditor::Cursor(line, column + textStr.length());

            break;
        }
        case EA_RemoveText: {
            int line;
            int startColumn;
            int endColumn;
            stream >> line >> startColumn >> endColumn;
            if (stream.status() != QDataStream::Ok || startColumn < 0 || startColumn >= endColumn || !validPosition(line, endColumn)
                || !m_document->removeText(KTextEditor::Range(line, startColumn, line, endColumn))) {
                incompleteRecovery = true;
                break;
            }

            if (firstEditInGroup) {
                firstEditInGroup = false;
                undoCursor = KTextEditor::Cursor(line, endColumn);
            }
            redoCursor = KTextEditor::Cursor(line, startColumn);

            break;
        }
        default: {
            incompleteRecovery = true;
        }
        }
    }

    // Keep partial edits undoable if replay stopped inside an edit group.
    if (editRunning) {
        incompleteRecovery = true;
        m_document->editEnd();
    }

    if (incompleteRecovery) {
        qCWarning(LOG_KTE) << "Incomplete swap file recovery";
        if (checkDigest) {
            m_document->postMessage(
                new KTextEditor::Message(i18n("Recovery stopped because the swap file is damaged or exceeds recovery limits. Some changes may be missing."),
                                         KTextEditor::Message::Warning));
        }
    } else {
        // set sane final cursor, if possible
        KTextEditor::View *view = m_document->activeView();
        redoCursor = m_document->undoManager()->lastRedoCursor();
        if (view && redoCursor.isValid()) {
            view->setCursorPosition(redoCursor);
        }
    }

    setTrackingEnabled(true);

    return true;
}

void SwapFile::fileSaved(const QString &)
{
    // remove old swap file (e.g. if a file A was "saved as" B)
    removeSwapFile();

    // Saving must not resume recording into a swap file we left untouched.
    if (updateFileName() && m_swapfile.exists()) {
        m_swapfile.setFileName(QString());
    }
}

void SwapFile::startEditing()
{
    // no swap file, no work
    if (m_swapfile.fileName().isEmpty()) {
        return;
    }

    // if swap file doesn't exists, open it in WriteOnly mode
    // if it does, append the data to the existing swap file,
    // in case you recover and start editing again
    if (!m_swapfile.exists()) {
        // create path if not there
        if (KateDocumentConfig::global()->swapFileMode() == KateDocumentConfig::SwapFilePresetDirectory
            && !QDir(KateDocumentConfig::global()->swapDirectory()).exists()) {
            QDir().mkpath(KateDocumentConfig::global()->swapDirectory());
        }

        if (m_swapfile.open(QIODevice::WriteOnly)) {
            m_swapfile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            m_stream.setDevice(&m_swapfile);

            // write file header
            m_stream << QByteArray(swapFileVersionString);

            // write checksum
            m_stream << m_document->checksum();
        } else {
            qCWarning(LOG_KTE, "Failed to open swap file for writing");
            return;
        }
    } else if (m_stream.device() == nullptr) {
        if (m_swapfile.open(QIODevice::Append)) {
            m_swapfile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            m_stream.setDevice(&m_swapfile);
        } else {
            qCWarning(LOG_KTE, "Failed to open swap file for append");
            return;
        }
    }

    // format: qint8
    m_stream << EA_StartEditing;
    m_needSync = true;
}

void SwapFile::finishEditing()
{
    // skip if not open
    if (!m_swapfile.isOpen()) {
        return;
    }

    // write the file to the disk every 15 seconds (default)
    // skip this if we disabled that
    if (m_document->config()->swapSyncInterval() != 0 && !syncTimer()->isActive()) {
        // important: we store the interval as seconds, start wants milliseconds!
        syncTimer()->start(m_document->config()->swapSyncInterval() * 1000);
    }

    // format: qint8
    m_stream << EA_FinishEditing;
    m_needSync = true;
}

void SwapFile::wrapLine(KTextEditor::Document *, const KTextEditor::Cursor position)
{
    // skip if not open
    if (!m_swapfile.isOpen()) {
        return;
    }

    // format: qint8, int, int
    m_stream << EA_WrapLine << position.line() << position.column();
    m_needSync = true;
}

void SwapFile::unwrapLine(KTextEditor::Document *, int line)
{
    // skip if not open
    if (!m_swapfile.isOpen()) {
        return;
    }

    // format: qint8, int
    m_stream << EA_UnwrapLine << line;
    m_needSync = true;
}

void SwapFile::insertText(KTextEditor::Document *, const KTextEditor::Cursor position, const QString &text)
{
    // skip if not open
    if (!m_swapfile.isOpen()) {
        return;
    }

    // format: qint8, int, int, bytearray
    m_stream << EA_InsertText << position.line() << position.column() << text.toUtf8();
    m_needSync = true;
}

void SwapFile::removeText(KTextEditor::Document *, KTextEditor::Range range, const QString &)
{
    // skip if not open
    if (!m_swapfile.isOpen()) {
        return;
    }

    // format: qint8, int, int, int
    Q_ASSERT(range.start().line() == range.end().line());
    m_stream << EA_RemoveText << range.start().line() << range.start().column() << range.end().column();
    m_needSync = true;
}

bool SwapFile::shouldRecover() const
{
    // should not recover if the file has already recovered in another view
    if (m_recovered) {
        return false;
    }

    return !m_swapfile.fileName().isEmpty() && m_swapfile.exists() && m_stream.device() == nullptr;
}

void SwapFile::discard()
{
    m_document->setReadWrite(true);
    removeSwapFile();

    // discard can also be called through the KTE::RecoveryInterface.
    // Make sure, the message is hidden in this case as well.
    if (m_swapMessage) {
        m_swapMessage->deleteLater();
    }
}

void SwapFile::removeSwapFile()
{
    // ensure we have no stray sync
    m_needSync = false;

    if (!m_swapfile.fileName().isEmpty() && m_swapfile.exists()) {
        m_stream.setDevice(nullptr);
        m_swapfile.close();
        m_swapfile.remove();
    }
}

bool SwapFile::updateFileName()
{
    // first clear filename
    m_swapfile.setFileName(QString());

    // get the new path
    QString path = fileName();
    if (path.isNull()) {
        return false;
    }

    m_swapfile.setFileName(path);
    return true;
}

QString SwapFile::fileName()
{
    const QUrl &url = m_document->url();
    if (url.isEmpty() || !url.isLocalFile()) {
        return QString();
    }

    const QString fullLocalPath(url.toLocalFile());
    QString path;
    if (KateDocumentConfig::global()->swapFileMode() == KateDocumentConfig::SwapFilePresetDirectory) {
        path = KateDocumentConfig::global()->swapDirectory();
        path.append(QLatin1Char('/'));

        // append the sha1 sum of the full path + filename, to avoid "too long" paths created
        path.append(QString::fromLatin1(QCryptographicHash::hash(fullLocalPath.toUtf8(), QCryptographicHash::Sha1).toHex()));
        path.append(QLatin1Char('-'));
        path.append(QFileInfo(fullLocalPath).fileName());

        path.append(QLatin1String(".kate-swp"));
    } else {
        path = fullLocalPath;
        int poz = path.lastIndexOf(QLatin1Char('/'));
        path.insert(poz + 1, QLatin1Char('.'));
        path.append(QLatin1String(".kate-swp"));
    }

    return path;
}

QTimer *SwapFile::syncTimer()
{
    if (s_timer == nullptr) {
        s_timer = new QTimer(QApplication::instance());
        s_timer->setSingleShot(true);
    }

    return s_timer;
}

void SwapFile::writeFileToDisk()
{
    if (m_needSync) {
        m_needSync = false;

        // ensure buffers are flushed first
        m_swapfile.flush();

#ifndef Q_OS_WIN
        // ensure that the file is written to disk
#if HAVE_FDATASYNC
        fdatasync(m_swapfile.handle());
#else
        fsync(m_swapfile.handle());
#endif
#else
        _commit(m_swapfile.handle());
#endif
    }
}

void SwapFile::showSwapFileMessage()
{
    m_swapMessage = new KTextEditor::Message(i18n("The file was not closed properly."), KTextEditor::Message::Warning);
    m_swapMessage->setWordWrap(true);

    QAction *diffAction = new QAction(QIcon::fromTheme(QStringLiteral("split")), i18n("View Changes"), nullptr);
    QAction *recoverAction = new QAction(QIcon::fromTheme(QStringLiteral("edit-redo")), i18n("Recover Data"), nullptr);
    QAction *discardAction = new QAction(KStandardGuiItem::discard().icon(), i18n("Discard"), nullptr);

    m_swapMessage->addAction(diffAction, false);
    m_swapMessage->addAction(recoverAction);
    m_swapMessage->addAction(discardAction);

    connect(diffAction, &QAction::triggered, this, &SwapFile::showDiff);
    connect(recoverAction, &QAction::triggered, this, qOverload<>(&Kate::SwapFile::recover), Qt::QueuedConnection);
    connect(discardAction, &QAction::triggered, this, &SwapFile::discard, Qt::QueuedConnection);

    m_document->postMessage(m_swapMessage);
}

void SwapFile::showDiff()
{
    // the diff creator deletes itself through deleteLater() when it's done
    SwapDiffCreator *diffCreator = new SwapDiffCreator(this);
    diffCreator->viewDiff();
}

}
