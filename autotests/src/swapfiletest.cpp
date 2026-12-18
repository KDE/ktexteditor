/*
    This file is part of the KDE libraries
    SPDX-FileCopyrightText: 2024 Waqar Ahmed <waqar.17a@gmail.com

    SPDX-License-Identifier: LGPL-2.0-or-later
*/
#include "swapfiletest.h"

#include <katedocument.h>
#include <kateundomanager.h>
#include <kateview.h>

#include <QDataStream>
#include <QFileInfo>
#include <QProcess>
#include <QTest>

QTEST_MAIN(SwapFileTest)

QString SwapFileTest::createFile(const QByteArray &content)
{
    const QString path = QDir(m_testDir->path()).absoluteFilePath(QStringLiteral("file"));
    QFile file(path);
    if (file.open(QFile::WriteOnly)) {
        file.write(content.data(), content.size());
        file.flush();
        file.close();
        return file.fileName();
    }
    return QString();
}

void SwapFileTest::initTestCase()
{
    // fresh clean dir per test
    m_testDir.reset(new QTemporaryDir());
}

void SwapFileTest::testSwapFileIsCreatedAndDestroyed()
{
    QVERIFY(m_testDir->isValid());
    QString file = createFile("This is a test file");
    auto doc = new KTextEditor::DocumentPrivate();
    doc->openUrl(QUrl::fromLocalFile(file));
    auto view = new KTextEditor::ViewPrivate(doc, nullptr);
    view->setCursorPosition({0, 5});
    view->keyReturn();

    QFileInfo fi(file);
    QString fileName = fi.fileName();
    QString swapFileName = QStringLiteral(".%1.kate-swp").arg(fileName);
    QTRY_VERIFY(fi.absoluteDir().exists(swapFileName));

    doc->undo();
    delete doc;
    QTRY_VERIFY(!fi.absoluteDir().exists(swapFileName));
}

void SwapFileTest::testInvalidHeader()
{
    const QString path = createFile("abc");
    QVERIFY(!path.isEmpty());
    QFile swap(m_testDir->filePath(QStringLiteral(".file.kate-swp")));
    QVERIFY(swap.open(QIODevice::WriteOnly));
    QDataStream out(&swap);
    out.setVersion(QDataStream::Qt_4_6);
    // The checksum length is present, but its data is missing.
    out << QByteArray("Kate Swap File 2.0") << quint32(32);
    QCOMPARE(out.status(), QDataStream::Ok);
    swap.close();

    KTextEditor::DocumentPrivate doc;
    QVERIFY(doc.openUrl(QUrl::fromLocalFile(path)));
    QVERIFY(!doc.isDataRecoveryAvailable());
    QCOMPARE(doc.text(), QStringLiteral("abc"));
}

#include "moc_swapfiletest.cpp"
