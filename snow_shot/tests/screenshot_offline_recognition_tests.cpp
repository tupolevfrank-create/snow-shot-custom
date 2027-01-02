// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotofflinelatexrecognizer.h"
#include "snow_shot/presentation/screenshotofflinetablerecognizer.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotrecognitionfileexport.h"
#include "snow_shot/presentation/screenshotrecognitionmodel.h"
#include "snow_shot/presentation/screenshottabledocument.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

ScreenshotOcrLine makeOcrLine(const QString& text, const QRectF& rect) {
    ScreenshotOcrLine line;
    line.text = text;
    line.confidence = 0.99f;
    line.quad = QPolygonF({rect.topLeft(), rect.topRight(), rect.bottomRight(), rect.bottomLeft()});
    return line;
}

void testTableMarkdownExportAndFileExport() {
    const QString html = QStringLiteral(
        "<table>"
        "<tr><th>Metric | Unit</th><th colspan=\"2\">Score</th></tr>"
        "<tr><td rowspan=\"2\">Model A</td><td>Line 1<br/>Line 2</td><td>98.5</td></tr>"
        "<tr><td>F1</td><td>97.2</td></tr>"
        "</table>");
    const ScreenshotTableDocument doc = ScreenshotTableDocument::fromHtml(html, true);
    require(!doc.empty() && doc.rowCount() == 3 && doc.columnCount() == 3,
            "complex table HTML must parse with expected dimensions");

    const QString md = doc.toMarkdown();
    require(md.contains(QStringLiteral("| Metric \\| Unit | Score |  |")),
            "Markdown header must escape pipe characters and align colspan columns");
    require(md.contains(QStringLiteral("| --- | --- | --- |")),
            "Markdown table must emit GFM separator row");
    require(md.contains(QStringLiteral("| Model A | Line 1<br>Line 2 | 98.5 |")),
            "Markdown body must preserve multiline cells using <br>");
    require(md.contains(QStringLiteral("|  | F1 | 97.2 |")),
            "Markdown body must leave rowspan continuation cells empty cleanly");

    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temporary directory must be created");

    ScreenshotRecognitionFileSnapshot snapshot;
    snapshot.kind = ScreenshotRecognitionFileKind::Table;
    snapshot.table = doc;

    require(ScreenshotRecognitionFileExport::kindForPath(ScreenshotRecognitionFileKind::Table,
                                                         QStringLiteral("out.md")) ==
                ScreenshotRecognitionFileKind::TableMarkdown,
            "saving a Table snapshot to .md must select TableMarkdown kind");
    require(ScreenshotRecognitionFileExport::kindForPath(ScreenshotRecognitionFileKind::Table,
                                                         QStringLiteral("out.xlsx")) ==
                ScreenshotRecognitionFileKind::Table,
            "saving a Table snapshot to .xlsx must keep Table Excel kind");

    const QString mdPath = tempDir.filePath(QStringLiteral("result.md"));
    const auto mdSaved = ScreenshotRecognitionFileExport::saveToPath(snapshot, mdPath);
    require(mdSaved.succeeded() && mdSaved.path == mdPath,
            "Table snapshot must save directly to Markdown (.md)");
    QFile mdFile(mdPath);
    require(mdFile.open(QIODevice::ReadOnly), "saved Markdown file must be readable");
    require(QString::fromUtf8(mdFile.readAll()) == md,
            "saved Markdown file must match ScreenshotTableDocument::toMarkdown()");

    const QString xlsxPath = tempDir.filePath(QStringLiteral("result.xlsx"));
    const auto xlsxSaved = ScreenshotRecognitionFileExport::saveToPath(snapshot, xlsxPath);
    require(xlsxSaved.succeeded() && xlsxSaved.path == xlsxPath,
            "Table snapshot must continue to save directly to Excel (.xlsx)");
    require(QFileInfo(xlsxPath).size() > 100, "saved Excel workbook must be non-empty");
}

void testOfflineBorderedComplexTableMergedCells(bool darkMode) {
    // Draw a 3x3 grid with merged header (0,1)-(0,2) colspan=2 and merged left cell (1,0)-(2,0)
    // rowspan=2.
    QImage image(360, 220, QImage::Format_RGB32);
    const QColor bg = darkMode ? QColor(24, 26, 30) : QColor(255, 255, 255);
    const QColor fg = darkMode ? QColor(220, 225, 232) : QColor(30, 30, 30);
    image.fill(bg);

    QPainter painter(&image);
    painter.setPen(QPen(fg, 2));
    // Outer rectangle: x in [20, 320], y in [20, 200]
    // Columns at x = 20, 120, 220, 320; Rows at y = 20, 80, 140, 200
    painter.drawRect(20, 20, 300, 180);
    // Horizontal internal lines:
    // y = 80 spans full width [20, 320]
    painter.drawLine(20, 80, 320, 80);
    // y = 140 only spans [120, 320] -> left cell (1,0)-(2,0) is merged (rowspan=2)!
    painter.drawLine(120, 140, 320, 140);
    // Vertical internal lines:
    // x = 120 spans full height [20, 200]
    painter.drawLine(120, 20, 120, 200);
    // x = 220 only spans [80, 200] -> top-right header (0,1)-(0,2) is merged (colspan=2)!
    painter.drawLine(220, 80, 220, 200);
    painter.end();

    ScreenshotOcrPresentation ocr;
    ocr.lines.push_back(makeOcrLine(QStringLiteral("Method"), QRectF(35, 40, 70, 20)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("Benchmarks"), QRectF(170, 40, 100, 20)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("Snow-"), QRectF(35, 115, 65, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("shot"), QRectF(35, 138, 60, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("99.1"), QRectF(145, 100, 50, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("98.4"), QRectF(245, 100, 50, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("99.5"), QRectF(145, 160, 50, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("98.9"), QRectF(245, 160, 50, 18)));

    const auto result = snow_shot::presentation::reconstructOfflineTableFromOcr(
        image, ocr, QRectF(0, 0, image.width(), image.height()));
    require(result.succeeded(), "offline bordered table reconstruction must succeed");
    require(result.document.rowCount() == 3 && result.document.columnCount() == 3,
            "reconstructed bordered table must have 3x3 dimensions");
    const auto* headerSpan = result.document.anchorCellAt(0, 1);
    require(headerSpan != nullptr && headerSpan->columnSpan == 2 && headerSpan->rowSpan == 1 &&
                headerSpan->text == QStringLiteral("Benchmarks"),
            "missing vertical divider in header row must produce colspan=2");
    const auto* leftSpan = result.document.anchorCellAt(1, 0);
    require(leftSpan != nullptr && leftSpan->rowSpan == 2 && leftSpan->columnSpan == 1 &&
                leftSpan->text == QStringLiteral("Snowshot"),
            "missing horizontal divider must produce rowspan=2 and join hyphenated English words");
    require(result.document.cellText(2, 2) == QStringLiteral("98.9"),
            "bottom-right cell text must be mapped accurately");
}

void testOfflineThreeLineAcademicTable() {
    // Classic academic 3-line table: top rule, mid header rule, bottom rule, no vertical lines.
    QImage image(420, 200, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setPen(QPen(Qt::black, 2));
    painter.drawLine(20, 20, 400, 20);
    painter.drawLine(20, 90, 400, 90);
    painter.drawLine(20, 180, 400, 180);
    painter.end();

    ScreenshotOcrPresentation ocr;
    // Row 0 (header): "Model" over col 0, "Accuracy (%)" spanning col 1 & col 2
    ocr.lines.push_back(makeOcrLine(QStringLiteral("Model"), QRectF(30, 30, 60, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("Accuracy (%)"), QRectF(170, 30, 180, 18)));
    // Row 1 (sub-header above mid-rule): "Top-1", "Top-5"
    ocr.lines.push_back(makeOcrLine(QStringLiteral("Top-1"), QRectF(165, 60, 55, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("Top-5"), QRectF(295, 60, 55, 18)));
    // Body rows below mid-rule
    ocr.lines.push_back(makeOcrLine(QStringLiteral("ResNet-50"), QRectF(30, 105, 85, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("76.1"), QRectF(170, 105, 45, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("92.9"), QRectF(300, 105, 45, 18)));

    ocr.lines.push_back(makeOcrLine(QStringLiteral("ViT-Base"), QRectF(30, 140, 80, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("84.5"), QRectF(170, 140, 45, 18)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("97.2"), QRectF(300, 140, 45, 18)));

    const auto result = snow_shot::presentation::reconstructOfflineTableFromOcr(
        image, ocr, QRectF(0, 0, image.width(), image.height()));
    require(result.succeeded(), "offline three-line academic table must succeed");
    require(result.document.rowCount() == 4 && result.document.columnCount() == 3,
            "three-line table must reconstruct 4 rows and 3 columns");
    const auto* spanningHeader = result.document.anchorCellAt(0, 1);
    require(spanningHeader != nullptr && spanningHeader->header &&
                spanningHeader->columnSpan == 2 &&
                spanningHeader->text == QStringLiteral("Accuracy (%)"),
            "spanning header above mid-rule must be detected as th colspan=2");
    require(result.document.cellText(2, 0) == QStringLiteral("ResNet-50") &&
                result.document.cellText(3, 2) == QStringLiteral("97.2"),
            "body cells of three-line table must align to their columns");
}

void testSlanetHtmlFusion() {
    const QStringList tokens = {QStringLiteral("<thead>"), QStringLiteral("<tr>"),
                                QStringLiteral("<td></td>"), QStringLiteral("<td"),
                                QStringLiteral(" colspan=\"2\""), QStringLiteral(">"),
                                QStringLiteral("</td>"), QStringLiteral("</tr>"),
                                QStringLiteral("</thead>"), QStringLiteral("<tbody>"),
                                QStringLiteral("<tr>"), QStringLiteral("<td></td>"),
                                QStringLiteral("<td></td>"), QStringLiteral("<td></td>"),
                                QStringLiteral("</tr>"), QStringLiteral("</tbody>")};
    const QVector<QRectF> cellBoxes = {
        QRectF(0, 0, 100, 40), QRectF(100, 0, 200, 40), QRectF(0, 40, 100, 40),
        QRectF(100, 40, 100, 40), QRectF(200, 40, 100, 40)};
    const QVector<snow_shot::presentation::OfflineTableTextBox> textBoxes = {
        {QRectF(10, 10, 60, 20), QStringLiteral("Item")},
        {QRectF(150, 10, 100, 20), QStringLiteral("Values")},
        {QRectF(10, 50, 50, 20), QStringLiteral("Alpha")},
        {QRectF(120, 50, 40, 20), QStringLiteral("1.0")},
        {QRectF(220, 50, 40, 20), QStringLiteral("2.0")}};
    const QString html =
        snow_shot::presentation::mergeOcrBoxesIntoSlanetHtml(tokens, cellBoxes, textBoxes);
    const ScreenshotTableDocument doc = ScreenshotTableDocument::fromHtml(html, true);
    require(!doc.empty() && doc.rowCount() == 2 && doc.columnCount() == 3,
            "SLANet structure + OCR box fusion must yield a valid 2x3 table");
    require(doc.anchorCellAt(0, 1)->columnSpan == 2 &&
                doc.cellText(0, 1) == QStringLiteral("Values") &&
                doc.cellText(1, 2) == QStringLiteral("2.0"),
            "SLANet fusion must preserve colspan and map OCR text into cells");
}

void testOfflineLatexTokenizerAndConfig() {
    const QByteArray tokenizerJson = R"json({
        "model": {
            "vocab": {
                "<s>": 0,
                "<pad>": 1,
                "</s>": 2,
                "\\frac": 3,
                "{": 4,
                "a": 5,
                "}": 6,
                "b": 7,
                "Ġ+": 8,
                "▁x": 9,
                "^": 10,
                "2": 11
            }
        },
        "added_tokens": [
            {"id": 0, "content": "<s>", "special": true},
            {"id": 1, "content": "<pad>", "special": true},
            {"id": 2, "content": "</s>", "special": true}
        ]
    })json";
    QString error;
    const auto tokenizer =
        snow_shot::presentation::OfflineLatexTokenizer::fromJsonBytes(tokenizerJson, &error);
    require(tokenizer.isValid() && error.isEmpty(), "offline LaTeX tokenizer JSON must load");
    const QString decoded = tokenizer.decode({0, 3, 4, 5, 6, 4, 7, 6, 8, 9, 10, 4, 11, 6, 2});
    require(decoded == QStringLiteral("\\frac{a}{b} + x^{2}"),
            "offline LaTeX tokenizer must decode special tokens, spaces, and superscripts cleanly");
    require(tokenizer.bosTokenId() == 0 && tokenizer.padTokenId() == 1 &&
                tokenizer.eosTokenId() == 2,
            "offline LaTeX tokenizer must detect <s>/<pad>/</s> IDs from JSON");

    // Verify Pix2Text-MFR 1.5 real vocabulary layout where 0=<pad>, 1=<s>, 2=</s>.
    const QByteArray pix2TextTokenizerJson = R"json({
        "model": {"vocab": {"<pad>": 0, "<s>": 1, "</s>": 2, "x": 3}},
        "added_tokens": [
            {"id": 0, "content": "<pad>", "special": true},
            {"id": 1, "content": "<s>", "special": true},
            {"id": 2, "content": "</s>", "special": true}
        ]
    })json";
    const auto pix2TextTokenizer =
        snow_shot::presentation::OfflineLatexTokenizer::fromJsonBytes(pix2TextTokenizerJson,
                                                                      &error);
    require(pix2TextTokenizer.isValid() && pix2TextTokenizer.bosTokenId() == 1 &&
                pix2TextTokenizer.padTokenId() == 0 && pix2TextTokenizer.eosTokenId() == 2,
            "Pix2Text-MFR tokenizer must auto-detect bos=1 (<s>) and pad=0 (<pad>)");

    const snow_shot::presentation::OfflineLatexModelConfig defaultCfg;
    require(defaultCfg.bosTokenId == 1 && defaultCfg.padTokenId == 0 && defaultCfg.eosTokenId == 2,
            "default OfflineLatexModelConfig must use bos=1, pad=0, eos=2");

    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temp dir for model config must be created");
    const QString cfgPath = tempDir.filePath(QStringLiteral("model_config.json"));
    QFile cfg(cfgPath);
    require(cfg.open(QIODevice::WriteOnly), "must write model_config.json");
    cfg.write(R"json({
        "input_width": 672,
        "input_height": 192,
        "grayscale": true,
        "bos_token_id": 0,
        "eos_token_id": 2,
        "max_length": 256,
        "mean": [0.5],
        "std": [0.5]
    })json");
    cfg.close();
    const auto loaded = snow_shot::presentation::loadOfflineLatexModelConfig(cfgPath);
    require(loaded.inputWidth == 672 && loaded.inputHeight == 192 && loaded.grayscale &&
                loaded.maxLength == 256,
            "model_config.json parameters must override defaults");
}

void testOfflineLatexStructuralFallback() {
    // Draw a horizontal fraction bar at y = 55 across x = [60, 150]
    QImage image(240, 120, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setPen(QPen(Qt::black, 2));
    painter.drawLine(60, 55, 150, 55);
    painter.end();

    ScreenshotOcrPresentation ocr;
    // Left side: "α ="
    ocr.lines.push_back(makeOcrLine(QStringLiteral("\u03B1 ="), QRectF(10, 42, 40, 24)));
    // Numerator above fraction bar: "x" + superscript "2"
    ocr.lines.push_back(makeOcrLine(QStringLiteral("x"), QRectF(75, 24, 20, 24)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("2"), QRectF(98, 18, 14, 15)));
    // Denominator below fraction bar: "y" + subscript "i"
    ocr.lines.push_back(makeOcrLine(QStringLiteral("y"), QRectF(80, 66, 20, 24)));
    ocr.lines.push_back(makeOcrLine(QStringLiteral("i"), QRectF(102, 78, 12, 15)));

    const auto result = snow_shot::presentation::reconstructOfflineLatexFromOcr(
        image, ocr, QRectF(0, 0, image.width(), image.height()));
    require(result.succeeded() && result.usedFallback,
            "structural offline LaTeX fallback must succeed on fraction + scripts");
    require(result.latex.contains(QStringLiteral("\\alpha")) &&
                result.latex.contains(QStringLiteral("\\frac{x^{2}}{y_{i}}")),
            "structural fallback must convert Greek symbols, fraction bar, and sub/superscripts");
}

void testOfflineRecognitionModelIdentity() {
    require(screenshotOfflineRecognitionModelId() == QStringLiteral("local_offline") &&
                isScreenshotOfflineRecognitionModelId(screenshotOfflineRecognitionModelId()) &&
                !isScreenshotOfflineRecognitionModelId(screenshotDedicatedRecognitionModelId()),
            "offline recognition model identity must stay distinct from dedicated cloud identity");
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    try {
        testOfflineRecognitionModelIdentity();
        testTableMarkdownExportAndFileExport();
        testOfflineBorderedComplexTableMergedCells(false);
        testOfflineBorderedComplexTableMergedCells(true);
        testOfflineThreeLineAcademicTable();
        testSlanetHtmlFusion();
        testOfflineLatexTokenizerAndConfig();
        testOfflineLatexStructuralFallback();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
