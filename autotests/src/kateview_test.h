/*
    This file is part of the KDE libraries
    SPDX-FileCopyrightText: 2010 Milian Wolff <mail@milianw.de>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#ifndef KATE_VIEW_TEST_H
#define KATE_VIEW_TEST_H

#include <QObject>

class KateViewTest : public QObject
{
    Q_OBJECT

public:
    KateViewTest();
    ~KateViewTest() override;

private Q_SLOTS:
    void testReloadMultipleViews();
    void testTabCursorOnReload();
    void testLowerCaseBlockSelection();

    void testEditorWidget();
    void testCoordinatesToCursor_data();
    void testCoordinatesToCursor();
    void testCursorToCoordinates();
    void testSelection();
    void testLineNumberSelectionWithWordWrap();
    void testDeselectByArrowKeys_data();
    void testDeselectByArrowKeys();
    void testKillline();
    void testKeyDeleteBlockSelection();
    void testScrollPastEndOfDocument();
    void testFoldFirstLine();
    void testDragAndDrop();
    void testGotoMatchingBracket();
    void testFindSelected();
    void testTransposeWord();
    void testIndentBlockSelection();
    void testFindMatchingFoldingMarker();
    void testUpdateFoldingMarkersHighlighting();
    void testDdisplayRangeChangedEmitted();
    void testCrashOnPasteInOverwriteMode();
    void testCommandBarSearchReplace();
    void testSelectedTextFormats();
    void testPasteDifferentLineSeparators();
    void testMinimapScrollbarWidth();
    void testMinimapWithRangeEndingBehindLineEnd();
    void testInputMethodCommitWithPreedit();
    void testNegativeColumnCursorPosition();
    void testTextHintOutsideText();
    void testFirstItemDataBold();
};

#endif // KATE_VIEW_TEST_H
