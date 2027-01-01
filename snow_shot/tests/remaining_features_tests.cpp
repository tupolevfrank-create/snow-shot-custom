// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/components/screenshotcornertoast.h"
#include "snow_shot/presentation/screenshotocrtexttransform.h"
#include "snow_shot/presentation/screenshotomnidirectionalstitcher.h"

#include <QApplication>
#include <QColor>
#include <QImage>
#include <QPainter>
#include <QPushButton>
#include <QRect>

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

using snow_shot::presentation::OmnidirectionalCanvasStitcher;
using snow_shot::presentation::OmnidirectionalStitchOutcome;
using snow_shot::presentation::ScreenshotCornerToast;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testEnglishCrossLineHyphenationMerge() {
    using snow_shot::presentation::applyOcrTextTransforms;
    using snow_shot::presentation::mergeEnglishCrossLineHyphenation;
    using snow_shot::presentation::removeOcrLineBreaks;

    require(mergeEnglishCrossLineHyphenation(QStringLiteral("infor-\nmation")) ==
                QStringLiteral("information"),
            "merge simple English hyphenated word");
    require(mergeEnglishCrossLineHyphenation(QStringLiteral("multi-\n  line text")) ==
                QStringLiteral("multiline text"),
            "merge indented hyphenated continuation");
    require(mergeEnglishCrossLineHyphenation(QStringLiteral("re-\r\nquirement")) ==
                QStringLiteral("requirement"),
            "merge CRLF hyphenated continuation");
    require(mergeEnglishCrossLineHyphenation(QStringLiteral("TCP-\nIP")) ==
                QStringLiteral("TCP-\nIP"),
            "preserve capitalized compound across line break");
    require(mergeEnglishCrossLineHyphenation(QStringLiteral("hello--\nworld")) ==
                QStringLiteral("hello--\nworld"),
            "preserve double hyphen");

    require(removeOcrLineBreaks(QStringLiteral("Hello\nworld")) == QStringLiteral("Hello world"),
            "insert space between wrapped English words");
    require(removeOcrLineBreaks(QStringLiteral("transfor-\nmation\nmodel")) ==
                QStringLiteral("transformation model"),
            "combine hyphenation merge with English word spacing");
    require(removeOcrLineBreaks(QStringLiteral("A,B!\nC?")) == QStringLiteral("A,B!C?"),
            "preserve punctuation-adjacent line-break removal behavior");
    require(removeOcrLineBreaks(QStringLiteral("中文\n换行测试")) ==
                QStringLiteral("中文换行测试"),
            "do not insert spaces between CJK lines");

    require(applyOcrTextTransforms(QStringLiteral("algo-\nrithm\nsecond line"),
                                   QStringLiteral("keep"), QStringLiteral("none")) ==
                QStringLiteral("algorithm\nsecond line"),
            "keep mode heals hyphenation while preserving paragraph newlines");
    require(applyOcrTextTransforms(QStringLiteral("algo-\nrithm"), QStringLiteral("none"),
                                   QStringLiteral("none")) == QStringLiteral("algo-\nrithm"),
            "none mode leaves raw OCR text unchanged");
}

void testCornerToastBehavior() {
    const QRect screen(0, 0, 1920, 1040);
    const QSize size(340, 80);
    const QPoint first = ScreenshotCornerToast::computeCornerPosition(screen, size, 0, 16);
    const QPoint stacked = ScreenshotCornerToast::computeCornerPosition(screen, size, 90, 16);
    require(first == QPoint(1920 - 340 - 16, 1040 - 80 - 16),
            "bottom-right toast aligns with screen available geometry");
    require(stacked.x() == first.x() && stacked.y() == first.y() - 90,
            "stacked toasts grow upward from bottom-right");

    ScreenshotCornerToast::Request req;
    req.title = QStringLiteral("Video export completed");
    req.message = QStringLiteral("C:/Videos/demo.mp4");
    req.filePath = QStringLiteral("C:/Videos/demo.mp4");
    req.severity = ScreenshotCornerToast::Severity::Success;
    req.durationMs = 4000;

    ScreenshotCornerToast* toast = ScreenshotCornerToast::show(req);
    require(toast != nullptr, "toast created");
    require(toast->testAttribute(Qt::WA_ShowWithoutActivating), "toast never steals focus");
    require(toast->titleText() == req.title && toast->messageText() == req.message &&
                toast->filePath() == req.filePath,
            "toast preserves title, message, and file path");
    require(toast->findChild<QPushButton*>(QStringLiteral("screenshotCornerToastOpen")) != nullptr,
            "file toast renders Open button");
    require(toast->findChild<QPushButton*>(QStringLiteral("screenshotCornerToastFolder")) != nullptr,
            "file toast renders Show in folder button");

    bool primaryTriggered = false;
    ScreenshotCornerToast::Request startupReq;
    startupReq.title = QStringLiteral("Snow Shot is running");
    startupReq.message = QStringLiteral("Ready in the background.");
    startupReq.severity = ScreenshotCornerToast::Severity::Info;
    startupReq.primaryActionLabel = QStringLiteral("Open main window");
    startupReq.onPrimaryAction = [&primaryTriggered]() { primaryTriggered = true; };
    ScreenshotCornerToast* startupToast = ScreenshotCornerToast::show(startupReq);
    require(startupToast != nullptr, "startup toast created");
    auto* primaryBtn =
        startupToast->findChild<QPushButton*>(QStringLiteral("screenshotCornerToastPrimaryAction"));
    require(primaryBtn != nullptr && primaryBtn->text() == QStringLiteral("Open main window"),
            "startup toast renders primary action button");
    primaryBtn->click();
    require(primaryTriggered, "clicking startup toast action invokes callback");

    ScreenshotCornerToast::dismissAll();
    QApplication::processEvents();
}

QImage buildTexturedWorld(int width, int height) {
    QImage world(width, height, QImage::Format_RGBA8888);
    world.fill(QColor(245, 247, 250));
    QPainter p(&world);
    p.setRenderHint(QPainter::Antialiasing, false);

    // Distinct non-periodic colored tiles and diagonal marks so every 2D crop has a unique signature.
    for (int y = 0; y < height; y += 24) {
        for (int x = 0; x < width; x += 24) {
            const int r = (x * 7 + y * 3 + 40) % 210 + 20;
            const int g = (x * 5 + y * 11 + 70) % 210 + 20;
            const int b = (x * 13 + y * 2 + 100) % 210 + 20;
            p.fillRect(x + 2, y + 2, 18, 18, QColor(r, g, b));
            p.setPen(QColor((r + 90) % 255, (g + 120) % 255, (b + 60) % 255));
            p.drawLine(x + 3, y + 3, x + 19, y + 19);
            if (((x / 24) + (y / 24) * 3) % 2 == 0) {
                p.fillRect(x + 7, y + 7, 6, 6, QColor(20, 25, 35));
            }
        }
    }
    p.end();
    return world;
}

void testOmnidirectional2DStitching() {
    const QImage world = buildTexturedWorld(420, 340);
    const int vw = 180;
    const int vh = 140;

    OmnidirectionalCanvasStitcher stitcher;

    // 1. Initial frame at (100, 80)
    const auto o0 = stitcher.pushFrame(world.copy(100, 80, vw, vh));
    require(o0.event == OmnidirectionalStitchOutcome::Event::Initial &&
                o0.canvasSize == QSize(vw, vh),
            "initial frame initializes 2D canvas");

    // 2. Duplicate frame
    const auto oDup = stitcher.pushFrame(world.copy(100, 80, vw, vh));
    require(oDup.event == OmnidirectionalStitchOutcome::Event::Duplicate,
            "identical frame detected as duplicate");

    // 3. Pan right + down diagonally: (100, 80) -> (160, 120), delta = (+60, +40)
    const auto o1 = stitcher.pushFrame(world.copy(160, 120, vw, vh));
    require(o1.event == OmnidirectionalStitchOutcome::Event::Extended &&
                o1.delta == QPoint(60, 40) && o1.canvasSize == QSize(vw + 60, vh + 40),
            "diagonal down-right pan expands canvas in both X and Y");

    // 4. Pan further right: (160, 120) -> (220, 120), delta = (+60, 0)
    const auto o2 = stitcher.pushFrame(world.copy(220, 120, vw, vh));
    require(o2.event == OmnidirectionalStitchOutcome::Event::Extended &&
                o2.delta == QPoint(60, 0) && o2.canvasSize == QSize(vw + 120, vh + 40),
            "horizontal right pan extends canvas width");

    // 5. Pan diagonally up-left back across: (220, 120) -> (160, 70) -> (100, 30) -> (40, 30)
    const auto o3 = stitcher.pushFrame(world.copy(160, 70, vw, vh));
    require(o3.event == OmnidirectionalStitchOutcome::Event::Extended &&
                o3.delta == QPoint(-60, -50),
            "up-left diagonal pan expands top edge");

    const auto o4 = stitcher.pushFrame(world.copy(100, 30, vw, vh));
    require(o4.event == OmnidirectionalStitchOutcome::Event::Extended &&
                o4.delta == QPoint(-60, -40),
            "second up-left pan expands top edge further");

    const auto o5 = stitcher.pushFrame(world.copy(40, 30, vw, vh));
    require(o5.event == OmnidirectionalStitchOutcome::Event::Extended &&
                o5.delta == QPoint(-60, 0),
            "left pan expands left edge");

    // Total spanned world bounds: x in [40, 220 + 180 = 400] -> width 360;
    // y in [30, 120 + 140 = 260] -> height 230.
    require(stitcher.canvasSize() == QSize(360, 230),
            "final 2D canvas matches exact union of all visited viewports");

    const QImage preview = stitcher.renderScaledPreview(128);
    require(!preview.isNull() && preview.width() == 128, "2D preview scales cleanly to 128px");

    const QImage trimmed = stitcher.trimmedImage(20, 180);
    require(!trimmed.isNull() && trimmed.width() == 360 && trimmed.height() == 160,
            "trimmed 2D canvas preserves width and requested vertical slice");
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    testEnglishCrossLineHyphenationMerge();
    testCornerToastBehavior();
    testOmnidirectional2DStitching();
    std::cout << "Remaining features tests passed\n";
    return 0;
}
