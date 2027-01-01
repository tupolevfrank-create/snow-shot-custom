// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotofflinetablerecognizer.h"

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
#include "onnxruntimebridge_p.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <vector>

namespace snow_shot::presentation {
namespace {

constexpr int kSlanetInputSize = 488;
constexpr int kMaximumGridLines = 128;

struct LineSegment {
    int coord = 0;
    int start = 0;
    int end = 0;
};

struct DetectedRules {
    QVector<LineSegment> horizontal;
    QVector<LineSegment> vertical;
};

bool isCancelled(const std::atomic_bool* cancelled) {
    return cancelled != nullptr && cancelled->load(std::memory_order_acquire);
}

QString escapeHtmlText(const QString& text) {
    return text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>"));
}

bool shouldDropEnglishHyphen(const QString& previous, const QString& next) {
    if (previous.size() < 2 || next.isEmpty()) {
        return false;
    }
    const QChar last = previous.at(previous.size() - 1);
    const QChar beforeLast = previous.at(previous.size() - 2);
    const QChar firstNext = next.at(0);
    return (last == QLatin1Char('-') || last == QChar(0x2010)) && beforeLast.isLetter() &&
           beforeLast.unicode() < 128 && firstNext.isLetter() && firstNext.isLower() &&
           firstNext.unicode() < 128;
}

QString joinCellTextBoxes(QVector<OfflineTableTextBox> boxes) {
    if (boxes.isEmpty()) {
        return {};
    }
    std::sort(boxes.begin(), boxes.end(), [](const auto& a, const auto& b) {
        const qreal medianHeight = std::max<qreal>(4.0, std::min(a.rect.height(), b.rect.height()));
        if (std::abs(a.rect.center().y() - b.rect.center().y()) <= medianHeight * 0.45) {
            return a.rect.left() < b.rect.left();
        }
        return a.rect.center().y() < b.rect.center().y();
    });

    struct VisualRow {
        qreal centerY = 0.0;
        qreal height = 0.0;
        QString text;
    };
    QVector<VisualRow> rows;
    for (const auto& box : boxes) {
        const QString trimmed = box.text.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        if (!rows.isEmpty() &&
            std::abs(rows.back().centerY - box.rect.center().y()) <=
                std::max<qreal>(4.0, std::min(rows.back().height, box.rect.height())) * 0.45) {
            rows.back().text += QLatin1Char(' ') + trimmed;
            rows.back().centerY = (rows.back().centerY + box.rect.center().y()) * 0.5;
            rows.back().height = std::max(rows.back().height, box.rect.height());
        } else {
            rows.push_back({box.rect.center().y(), box.rect.height(), trimmed});
        }
    }

    QString result;
    for (qsizetype i = 0; i < rows.size(); ++i) {
        if (i == 0) {
            result = rows.at(i).text;
            continue;
        }
        if (shouldDropEnglishHyphen(result, rows.at(i).text)) {
            result.chop(1);
            result += rows.at(i).text;
        } else {
            result += QLatin1Char('\n') + rows.at(i).text;
        }
    }
    return result.trimmed();
}

// Extract horizontal and vertical ruling segments directly from grayscale luminance,
// supporting both light-background dark lines and dark-background light lines.
DetectedRules detectRulingLines(const QImage& source) {
    DetectedRules rules;
    if (source.isNull() || source.width() < 24 || source.height() < 24) {
        return rules;
    }
    const QImage gray = source.convertToFormat(QImage::Format_Grayscale8);
    const int width = gray.width();
    const int height = gray.height();

    // Estimate dominant background luminance from border/sampled pixels.
    std::array<int, 256> histogram{};
    const int stepY = std::max(1, height / 128);
    const int stepX = std::max(1, width / 128);
    for (int y = 0; y < height; y += stepY) {
        const uchar* line = gray.constScanLine(y);
        for (int x = 0; x < width; x += stepX) {
            ++histogram[line[x]];
        }
    }
    int bgLuma = 255;
    int bgCount = -1;
    for (int i = 0; i < 256; ++i) {
        if (histogram[static_cast<size_t>(i)] > bgCount) {
            bgCount = histogram[static_cast<size_t>(i)];
            bgLuma = i;
        }
    }

    constexpr int kMinContrast = 24;
    const int minHorizontalSpan = std::max(24, width / 7);
    const int minVerticalSpan = std::max(18, height / 7);
    constexpr int kAllowedGap = 2;

    auto isLinePixel = [bgLuma](int value) { return std::abs(value - bgLuma) >= kMinContrast; };

    // Horizontal scan for ruling segments with uniform local contrast.
    QVector<LineSegment> rawHorizontal;
    for (int y = 0; y < height; ++y) {
        const uchar* row = gray.constScanLine(y);
        int runStart = -1;
        int lastInk = -1;
        int gap = 0;
        for (int x = 0; x < width; ++x) {
            const bool ink = isLinePixel(row[x]);
            if (ink) {
                if (runStart < 0) {
                    runStart = x;
                }
                lastInk = x;
                gap = 0;
            } else if (runStart >= 0) {
                ++gap;
                if (gap > kAllowedGap) {
                    if (lastInk - runStart + 1 >= minHorizontalSpan) {
                        rawHorizontal.push_back({y, runStart, lastInk});
                    }
                    runStart = -1;
                    lastInk = -1;
                    gap = 0;
                }
            }
        }
        if (runStart >= 0 && lastInk - runStart + 1 >= minHorizontalSpan) {
            rawHorizontal.push_back({y, runStart, lastInk});
        }
    }

    // Vertical scan for ruling segments.
    QVector<LineSegment> rawVertical;
    for (int x = 0; x < width; ++x) {
        int runStart = -1;
        int lastInk = -1;
        int gap = 0;
        for (int y = 0; y < height; ++y) {
            const uchar* row = gray.constScanLine(y);
            const bool ink = isLinePixel(row[x]);
            if (ink) {
                if (runStart < 0) {
                    runStart = y;
                }
                lastInk = y;
                gap = 0;
            } else if (runStart >= 0) {
                ++gap;
                if (gap > kAllowedGap) {
                    if (lastInk - runStart + 1 >= minVerticalSpan) {
                        rawVertical.push_back({x, runStart, lastInk});
                    }
                    runStart = -1;
                    lastInk = -1;
                    gap = 0;
                }
            }
        }
        if (runStart >= 0 && lastInk - runStart + 1 >= minVerticalSpan) {
            rawVertical.push_back({x, runStart, lastInk});
        }
    }

    // Filter out thick solid blocks (like dark header backgrounds) that aren't thin ruling lines:
    // merge adjacent parallel runs within thickness <= 6 px, discard bands thicker than 8 px.
    auto collapseParallelRuns = [](QVector<LineSegment> raw) -> QVector<LineSegment> {
        if (raw.isEmpty()) {
            return {};
        }
        std::sort(raw.begin(), raw.end(), [](const LineSegment& a, const LineSegment& b) {
            if (a.coord != b.coord) {
                return a.coord < b.coord;
            }
            return a.start < b.start;
        });

        struct Band {
            int minCoord = 0;
            int maxCoord = 0;
            int start = 0;
            int end = 0;
        };
        QVector<Band> bands;
        for (const auto& seg : raw) {
            bool merged = false;
            for (auto& band : bands) {
                if (seg.coord <= band.maxCoord + 2 && seg.start <= band.end + 4 &&
                    seg.end >= band.start - 4) {
                    band.maxCoord = std::max(band.maxCoord, seg.coord);
                    band.start = std::min(band.start, seg.start);
                    band.end = std::max(band.end, seg.end);
                    merged = true;
                    break;
                }
            }
            if (!merged) {
                bands.push_back({seg.coord, seg.coord, seg.start, seg.end});
            }
        }
        QVector<LineSegment> collapsed;
        for (const auto& band : bands) {
            if (band.maxCoord - band.minCoord <= 8) {
                collapsed.push_back({(band.minCoord + band.maxCoord) / 2, band.start, band.end});
            }
        }
        return collapsed;
    };

    rules.horizontal = collapseParallelRuns(std::move(rawHorizontal));
    rules.vertical = collapseParallelRuns(std::move(rawVertical));
    return rules;
}

QVector<int> clusterCoordinates(const QVector<LineSegment>& segments, int tolerance) {
    QVector<int> coords;
    coords.reserve(segments.size());
    for (const auto& seg : segments) {
        coords.push_back(seg.coord);
    }
    std::sort(coords.begin(), coords.end());
    QVector<int> clustered;
    for (int value : coords) {
        if (clustered.isEmpty() || value - clustered.back() > tolerance) {
            clustered.push_back(value);
        } else {
            clustered.back() = (clustered.back() + value) / 2;
        }
    }
    if (clustered.size() > kMaximumGridLines) {
        clustered.resize(kMaximumGridLines);
    }
    return clustered;
}

bool hasBorderSegment(const QVector<LineSegment>& segments, int coord, int spanStart, int spanEnd,
                      int coordTolerance) {
    const int spanLength = spanEnd - spanStart;
    if (spanLength <= 2) {
        return true;
    }
    int covered = 0;
    for (const auto& seg : segments) {
        if (std::abs(seg.coord - coord) > coordTolerance) {
            continue;
        }
        const int overlapStart = std::max(spanStart, seg.start);
        const int overlapEnd = std::min(spanEnd, seg.end);
        if (overlapEnd > overlapStart) {
            covered = std::max(covered, overlapEnd - overlapStart);
        }
    }
    return covered >= static_cast<int>(std::round(spanLength * 0.45));
}

struct DisjointSet {
    std::vector<int> parent;
    explicit DisjointSet(int n) : parent(static_cast<size_t>(n)) {
        std::iota(parent.begin(), parent.end(), 0);
    }
    int find(int x) {
        while (parent[static_cast<size_t>(x)] != x) {
            parent[static_cast<size_t>(x)] =
                parent[static_cast<size_t>(parent[static_cast<size_t>(x)])];
            x = parent[static_cast<size_t>(x)];
        }
        return x;
    }
    void unite(int a, int b) {
        a = find(a);
        b = find(b);
        if (a != b) {
            parent[static_cast<size_t>(b)] = a;
        }
    }
};

OfflineTableRecognitionResult reconstructBorderedTable(const DetectedRules& rules,
                                                       const QVector<OfflineTableTextBox>& boxes) {
    const QVector<int> rowLines = clusterCoordinates(rules.horizontal, 5);
    const QVector<int> colLines = clusterCoordinates(rules.vertical, 5);
    if (rowLines.size() < 2 || colLines.size() < 2) {
        return {};
    }
    const int rows = static_cast<int>(rowLines.size()) - 1;
    const int cols = static_cast<int>(colLines.size()) - 1;
    if (rows <= 0 || cols <= 0 || rows * cols > 16384) {
        return {};
    }

    // Verify grid actually encompasses at least one text box or forms a real table.
    const QRectF tableBounds(colLines.front(), rowLines.front(),
                             colLines.back() - colLines.front(),
                             rowLines.back() - rowLines.front());
    if (tableBounds.width() < 20 || tableBounds.height() < 16) {
        return {};
    }

    DisjointSet dsu(rows * cols);
    auto idx = [cols](int r, int c) { return r * cols + c; };

    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            if (c + 1 < cols && !hasBorderSegment(rules.vertical, colLines[c + 1], rowLines[r],
                                                  rowLines[r + 1], 5)) {
                dsu.unite(idx(r, c), idx(r, c + 1));
            }
            if (r + 1 < rows && !hasBorderSegment(rules.horizontal, rowLines[r + 1], colLines[c],
                                                  colLines[c + 1], 5)) {
                dsu.unite(idx(r, c), idx(r + 1, c));
            }
        }
    }

    struct CellBounds {
        int top = 0;
        int left = 0;
        int bottom = 0;
        int right = 0;
        bool valid = false;
        QVector<OfflineTableTextBox> texts;
    };
    QVector<CellBounds> components(rows * cols);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const int root = dsu.find(idx(r, c));
            auto& comp = components[root];
            if (!comp.valid) {
                comp.top = comp.bottom = r;
                comp.left = comp.right = c;
                comp.valid = true;
            } else {
                comp.top = std::min(comp.top, r);
                comp.left = std::min(comp.left, c);
                comp.bottom = std::max(comp.bottom, r);
                comp.right = std::max(comp.right, c);
            }
        }
    }

    // Map each elementary cell to its rectangular owner; non-rectangular unions fall back
    // to unmerged elementary cells so HTML table geometry stays strictly valid.
    QVector<int> owner(rows * cols, -1);
    for (int root = 0; root < rows * cols; ++root) {
        const auto& comp = components[root];
        if (!comp.valid) {
            continue;
        }
        bool rectangular = true;
        for (int r = comp.top; r <= comp.bottom && rectangular; ++r) {
            for (int c = comp.left; c <= comp.right; ++c) {
                if (dsu.find(idx(r, c)) != root) {
                    rectangular = false;
                    break;
                }
            }
        }
        if (rectangular) {
            for (int r = comp.top; r <= comp.bottom; ++r) {
                for (int c = comp.left; c <= comp.right; ++c) {
                    owner[idx(r, c)] = root;
                }
            }
        } else {
            for (int r = comp.top; r <= comp.bottom; ++r) {
                for (int c = comp.left; c <= comp.right; ++c) {
                    if (dsu.find(idx(r, c)) == root) {
                        const int cellId = idx(r, c);
                        components[cellId] = {r, c, r, c, true, {}};
                        owner[cellId] = cellId;
                    }
                }
            }
        }
    }

    // Assign OCR text boxes to their best matching cell component.
    for (const auto& box : boxes) {
        const QPointF center = box.rect.center();
        int bestRoot = -1;
        qreal bestScore = -1.0;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const int root = owner[idx(r, c)];
                if (root < 0 || r != components[root].top || c != components[root].left) {
                    continue;
                }
                const auto& comp = components[root];
                const QRectF cellRect(colLines[comp.left], rowLines[comp.top],
                                      colLines[comp.right + 1] - colLines[comp.left],
                                      rowLines[comp.bottom + 1] - rowLines[comp.top]);
                const QRectF overlap = cellRect.intersected(box.rect);
                qreal score = 0.0;
                if (!overlap.isEmpty()) {
                    score = (overlap.width() * overlap.height()) /
                            std::max<qreal>(1.0, box.rect.width() * box.rect.height());
                }
                if (cellRect.contains(center)) {
                    score += 1.0;
                }
                if (score > bestScore) {
                    bestScore = score;
                    bestRoot = root;
                }
            }
        }
        if (bestRoot >= 0 && bestScore > 0.1) {
            components[bestRoot].texts.push_back(box);
        }
    }

    QString html = QStringLiteral("<table><tbody>");
    for (int r = 0; r < rows; ++r) {
        html += QStringLiteral("<tr>");
        for (int c = 0; c < cols; ++c) {
            const int root = owner[idx(r, c)];
            const auto& comp = components[root];
            if (comp.top != r || comp.left != c) {
                continue;
            }
            const int rowSpan = comp.bottom - comp.top + 1;
            const int colSpan = comp.right - comp.left + 1;
            const QString tag = (r == 0) ? QStringLiteral("th") : QStringLiteral("td");
            html += QLatin1Char('<') + tag;
            if (rowSpan > 1) {
                html += QStringLiteral(" rowspan=\"%1\"").arg(rowSpan);
            }
            if (colSpan > 1) {
                html += QStringLiteral(" colspan=\"%1\"").arg(colSpan);
            }
            html += QLatin1Char('>') + escapeHtmlText(joinCellTextBoxes(comp.texts)) +
                    QStringLiteral("</") + tag + QLatin1Char('>');
        }
        html += QStringLiteral("</tr>");
    }
    html += QStringLiteral("</tbody></table>");

    ScreenshotTableDocument doc = ScreenshotTableDocument::fromHtml(html, true);
    if (doc.empty()) {
        return {};
    }
    return {std::move(doc), html, QStringLiteral("geometric_hybrid"), {}};
}

// Reconstruct three-line academic tables (三线表) and borderless aligned tables from OCR boxes
// + optional horizontal header/footer rules.
OfflineTableRecognitionResult
reconstructBorderlessTable(const DetectedRules& rules, const QVector<OfflineTableTextBox>& boxes,
                           int imageWidth) {
    if (boxes.isEmpty()) {
        return {};
    }

    QVector<qreal> heights;
    heights.reserve(boxes.size());
    for (const auto& box : boxes) {
        if (box.rect.height() > 1.0) {
            heights.push_back(box.rect.height());
        }
    }
    if (heights.isEmpty()) {
        return {};
    }
    std::sort(heights.begin(), heights.end());
    const qreal medianHeight = heights[heights.size() / 2];

    // Sort boxes top-to-bottom, then cluster into logical rows.
    QVector<OfflineTableTextBox> sorted = boxes;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        return a.rect.center().y() < b.rect.center().y();
    });

    struct LogicalRow {
        qreal top = 0.0;
        qreal bottom = 0.0;
        qreal centerY = 0.0;
        QVector<OfflineTableTextBox> items;
    };
    QVector<LogicalRow> rows;
    for (const auto& box : sorted) {
        if (!rows.isEmpty()) {
            auto& last = rows.back();
            const qreal verticalOverlap =
                std::min(last.bottom, box.rect.bottom()) - std::max(last.top, box.rect.top());
            const qreal minH = std::min(last.bottom - last.top, box.rect.height());
            if (verticalOverlap > minH * 0.35 ||
                std::abs(last.centerY - box.rect.center().y()) <= medianHeight * 0.55) {
                last.items.push_back(box);
                last.top = std::min(last.top, box.rect.top());
                last.bottom = std::max(last.bottom, box.rect.bottom());
                last.centerY = (last.top + last.bottom) * 0.5;
                continue;
            }
        }
        rows.push_back({box.rect.top(), box.rect.bottom(), box.rect.center().y(), {box}});
    }
    for (auto& row : rows) {
        std::sort(row.items.begin(), row.items.end(), [](const auto& a, const auto& b) {
            return a.rect.left() < b.rect.left();
        });
    }

    // Identify header separator rule (typical three-line academic table has a mid-rule
    // separating header rows from body rows).
    int headerRowCount = 1;
    const QVector<int> hLines = clusterCoordinates(rules.horizontal, 6);
    if (hLines.size() >= 2 && rows.size() >= 2) {
        // Find a horizontal line that sits cleanly between row 0..k and row k+1..n.
        for (int lineY : hLines) {
            int aboveCount = 0;
            int belowCount = 0;
            for (const auto& row : rows) {
                if (row.centerY < lineY) {
                    ++aboveCount;
                } else {
                    ++belowCount;
                }
            }
            if (aboveCount >= 1 && aboveCount <= 3 && belowCount >= 1) {
                headerRowCount = aboveCount;
                break;
            }
        }
    }

    // Build horizontal occupancy projection from body rows (or all rows if single-row)
    // so multi-column spanning headers do not merge separate body columns.
    const int projWidth = std::max(imageWidth, 1);
    std::vector<int> occupancy(static_cast<size_t>(projWidth), 0);
    const qsizetype projStartRow = rows.size() > headerRowCount ? headerRowCount : 0;
    for (qsizetype r = projStartRow; r < rows.size(); ++r) {
        for (const auto& item : rows.at(r).items) {
            const int x0 = std::clamp(static_cast<int>(std::floor(item.rect.left())), 0,
                                      projWidth - 1);
            const int x1 = std::clamp(static_cast<int>(std::ceil(item.rect.right())), 0,
                                      projWidth - 1);
            for (int x = x0; x <= x1; ++x) {
                ++occupancy[static_cast<size_t>(x)];
            }
        }
    }

    struct ColumnBand {
        qreal left = 0.0;
        qreal right = 0.0;
    };
    QVector<ColumnBand> columns;
    int bandStart = -1;
    int gap = 0;
    const int minColumnGap = std::max(4, static_cast<int>(std::round(medianHeight * 0.35)));
    for (int x = 0; x < projWidth; ++x) {
        if (occupancy[static_cast<size_t>(x)] > 0) {
            if (bandStart < 0) {
                bandStart = x;
            }
            gap = 0;
        } else if (bandStart >= 0) {
            ++gap;
            if (gap >= minColumnGap) {
                columns.push_back({static_cast<qreal>(bandStart),
                                   static_cast<qreal>(x - gap)});
                bandStart = -1;
                gap = 0;
            }
        }
    }
    if (bandStart >= 0) {
        columns.push_back({static_cast<qreal>(bandStart), static_cast<qreal>(projWidth - 1)});
    }
    if (columns.isEmpty()) {
        columns.push_back({0.0, static_cast<qreal>(projWidth)});
    }

    const int numCols = static_cast<int>(columns.size());
    QString html = QStringLiteral("<table><tbody>");
    for (qsizetype r = 0; r < rows.size(); ++r) {
        const bool isHeader = r < headerRowCount;
        const QString tag = isHeader ? QStringLiteral("th") : QStringLiteral("td");
        QVector<QVector<OfflineTableTextBox>> cellBoxes(numCols);
        QVector<int> colSpans(numCols, 1);
        QVector<bool> covered(numCols, false);

        for (const auto& item : rows.at(r).items) {
            // Find all columns overlapped by this item.
            int firstCol = -1;
            int lastCol = -1;
            for (int c = 0; c < numCols; ++c) {
                const qreal overlap =
                    std::min(columns[c].right, item.rect.right()) -
                    std::max(columns[c].left, item.rect.left());
                if (overlap > 2.0) {
                    if (firstCol < 0) {
                        firstCol = c;
                    }
                    lastCol = c;
                }
            }
            if (firstCol < 0) {
                // Assign to nearest column center.
                qreal bestDist = std::numeric_limits<qreal>::max();
                int bestCol = 0;
                const qreal cx = item.rect.center().x();
                for (int c = 0; c < numCols; ++c) {
                    const qreal colCenter = (columns[c].left + columns[c].right) * 0.5;
                    const qreal dist = std::abs(cx - colCenter);
                    if (dist < bestDist) {
                        bestDist = dist;
                        bestCol = c;
                    }
                }
                firstCol = lastCol = bestCol;
            }
            if (isHeader && lastCol > firstCol) {
                bool canSpan = true;
                for (int c = firstCol; c <= lastCol; ++c) {
                    if (covered[c] || !cellBoxes[c].isEmpty()) {
                        canSpan = false;
                        break;
                    }
                }
                if (canSpan) {
                    colSpans[firstCol] = lastCol - firstCol + 1;
                    for (int c = firstCol + 1; c <= lastCol; ++c) {
                        covered[c] = true;
                    }
                }
            }
            cellBoxes[firstCol].push_back(item);
        }

        html += QStringLiteral("<tr>");
        for (int c = 0; c < numCols; ++c) {
            if (covered[c]) {
                continue;
            }
            html += QLatin1Char('<') + tag;
            if (colSpans[c] > 1) {
                html += QStringLiteral(" colspan=\"%1\"").arg(colSpans[c]);
            }
            html += QLatin1Char('>') + escapeHtmlText(joinCellTextBoxes(cellBoxes[c])) +
                    QStringLiteral("</") + tag + QLatin1Char('>');
        }
        html += QStringLiteral("</tr>");
    }
    html += QStringLiteral("</tbody></table>");

    ScreenshotTableDocument doc = ScreenshotTableDocument::fromHtml(html, true);
    if (doc.empty()) {
        return {};
    }
    return {std::move(doc), html, QStringLiteral("geometric_hybrid"), {}};
}

QStringList loadSlanetDictionary(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    QStringList tokens;
    tokens.push_back(QStringLiteral("sos"));
    QTextStream stream(&file);
    while (!stream.atEnd()) {
        const QString line = stream.readLine();
        if (!line.isEmpty()) {
            tokens.push_back(line);
        }
    }
    tokens.push_back(QStringLiteral("eos"));
    return tokens;
}

OfflineTableRecognitionResult
runSlanetOnnxTable(const QImage& image, const QVector<OfflineTableTextBox>& textBoxes,
                   const OfflineTableModelPaths& models, const std::atomic_bool* cancelled) {
    if (isCancelled(cancelled)) {
        return {{}, {}, QStringLiteral("slanet_onnx"), QStringLiteral("Cancelled")};
    }
    const QStringList dict = loadSlanetDictionary(models.dictionaryPath);
    if (dict.size() < 4) {
        return {{}, {}, QStringLiteral("slanet_onnx"),
                QStringLiteral("SLANet structure dictionary is invalid")};
    }
    QString error;
    auto runtime = ocr::OnnxRuntimeLibrary::load(models.onnxRuntimePath, &error);
    if (!runtime) {
        return {{}, {}, QStringLiteral("slanet_onnx"), error};
    }
    auto session = runtime->createSession(models.structureModelPath, 4, &error);
    if (!session || !session->isValid() || session->inputNames().isEmpty()) {
        return {{}, {}, QStringLiteral("slanet_onnx"), error};
    }
    if (isCancelled(cancelled)) {
        return {{}, {}, QStringLiteral("slanet_onnx"), QStringLiteral("Cancelled")};
    }

    // Resize keeping aspect ratio into 488x488 canvas (top-left anchored, zero-padded),
    // normalized with ImageNet mean/std in RGB NCHW order.
    const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
    const int srcW = rgb.width();
    const int srcH = rgb.height();
    const qreal scale =
        static_cast<qreal>(kSlanetInputSize) / static_cast<qreal>(std::max(srcW, srcH));
    const int resizedW = std::clamp(static_cast<int>(std::round(srcW * scale)), 1, kSlanetInputSize);
    const int resizedH = std::clamp(static_cast<int>(std::round(srcH * scale)), 1, kSlanetInputSize);
    const QImage resized =
        rgb.scaled(resizedW, resizedH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    constexpr std::array<float, 3> kMean = {0.485f, 0.456f, 0.406f};
    constexpr std::array<float, 3> kStd = {0.229f, 0.224f, 0.225f};
    const size_t plane = static_cast<size_t>(kSlanetInputSize) * kSlanetInputSize;

    ocr::OnnxTensor input;
    input.name = session->inputNames().front();
    input.type = ocr::OnnxTensorElementType::Float32;
    input.shape = {1, 3, kSlanetInputSize, kSlanetInputSize};
    input.floatData.assign(3 * plane, 0.0f);
    for (int y = 0; y < resizedH; ++y) {
        const uchar* line = resized.constScanLine(y);
        for (int x = 0; x < resizedW; ++x) {
            const size_t offset = static_cast<size_t>(y) * kSlanetInputSize + static_cast<size_t>(x);
            for (int c = 0; c < 3; ++c) {
                const float pixel = static_cast<float>(line[x * 3 + c]) / 255.0f;
                input.floatData[static_cast<size_t>(c) * plane + offset] =
                    (pixel - kMean[static_cast<size_t>(c)]) / kStd[static_cast<size_t>(c)];
            }
        }
    }

    QVector<ocr::OnnxTensor> outputs;
    if (!session->run({input}, session->outputNames(), &outputs, &error) || outputs.size() < 2) {
        return {{}, {}, QStringLiteral("slanet_onnx"),
                error.isEmpty() ? QStringLiteral("SLANet inference returned unexpected outputs")
                                : error};
    }

    // Identify structure_probs [1, T, V] and loc_preds [1, T, 4|8] by trailing dimension.
    const ocr::OnnxTensor* locTensor = nullptr;
    const ocr::OnnxTensor* probTensor = nullptr;
    for (const auto& out : outputs) {
        if (out.shape.size() == 3 && out.type == ocr::OnnxTensorElementType::Float32) {
            const int64_t trailing = out.shape[2];
            if (trailing == 4 || trailing == 8) {
                locTensor = &out;
            } else if (trailing >= 10) {
                probTensor = &out;
            }
        }
    }
    if (locTensor == nullptr || probTensor == nullptr) {
        return {{}, {}, QStringLiteral("slanet_onnx"),
                QStringLiteral("SLANet output tensor shapes are unrecognized")};
    }

    const int64_t steps = std::min(locTensor->shape[1], probTensor->shape[1]);
    const int64_t vocabSize = probTensor->shape[2];
    const int64_t locDims = locTensor->shape[2];
    const int eosIndex = static_cast<int>(dict.size()) - 1;
    const qreal unscaleX = static_cast<qreal>(kSlanetInputSize) / scale;
    const qreal unscaleY = static_cast<qreal>(kSlanetInputSize) / scale;

    QStringList structureTokens;
    QVector<QRectF> cellBoxes;
    for (int64_t t = 0; t < steps; ++t) {
        const float* rowProbs = probTensor->floatData.data() + t * vocabSize;
        int bestIdx = 0;
        float bestVal = rowProbs[0];
        for (int64_t v = 1; v < vocabSize; ++v) {
            if (rowProbs[v] > bestVal) {
                bestVal = rowProbs[v];
                bestIdx = static_cast<int>(v);
            }
        }
        if (bestIdx == eosIndex) {
            break;
        }
        if (bestIdx <= 0 || bestIdx >= dict.size()) {
            continue;
        }
        const QString token = dict.at(bestIdx);
        structureTokens.push_back(token);
        if (token == QStringLiteral("<td></td>") || token == QStringLiteral("<td") ||
            token == QStringLiteral("<td>")) {
            const float* loc = locTensor->floatData.data() + t * locDims;
            qreal x0 = 0.0;
            qreal y0 = 0.0;
            qreal x1 = 0.0;
            qreal y1 = 0.0;
            if (locDims == 8) {
                x0 = std::min({loc[0], loc[2], loc[4], loc[6]}) * unscaleX;
                y0 = std::min({loc[1], loc[3], loc[5], loc[7]}) * unscaleY;
                x1 = std::max({loc[0], loc[2], loc[4], loc[6]}) * unscaleX;
                y1 = std::max({loc[1], loc[3], loc[5], loc[7]}) * unscaleY;
            } else {
                const qreal cx = loc[0] * unscaleX;
                const qreal cy = loc[1] * unscaleY;
                const qreal bw = loc[2] * unscaleX;
                const qreal bh = loc[3] * unscaleY;
                x0 = cx - bw * 0.5;
                y0 = cy - bh * 0.5;
                x1 = cx + bw * 0.5;
                y1 = cy + bh * 0.5;
            }
            cellBoxes.push_back(QRectF(QPointF(std::clamp(x0, 0.0, static_cast<qreal>(srcW)),
                                               std::clamp(y0, 0.0, static_cast<qreal>(srcH))),
                                       QPointF(std::clamp(x1, 0.0, static_cast<qreal>(srcW)),
                                               std::clamp(y1, 0.0, static_cast<qreal>(srcH))))
                                    .normalized());
        }
    }

    const QString html = mergeOcrBoxesIntoSlanetHtml(structureTokens, cellBoxes, textBoxes);
    ScreenshotTableDocument doc = ScreenshotTableDocument::fromHtml(html, true);
    if (doc.empty()) {
        return {{}, {}, QStringLiteral("slanet_onnx"),
                QStringLiteral("SLANet model did not produce a valid table")};
    }
    return {std::move(doc), html, QStringLiteral("slanet_onnx"), {}};
}

} // namespace

OfflineTableModelPaths discoverOfflineTableModels(const QString& cacheRoot) {
    OfflineTableModelPaths result;
    QStringList candidateDirs;
    const QString envDir = qEnvironmentVariable("SNOW_SHOT_OFFLINE_MODELS_DIR").trimmed();
    if (!envDir.isEmpty()) {
        candidateDirs.push_back(QDir(envDir).filePath(QStringLiteral("table")));
        candidateDirs.push_back(envDir);
    }
    if (!cacheRoot.trimmed().isEmpty()) {
        candidateDirs.push_back(QDir(cacheRoot).filePath(QStringLiteral("offline_models/table")));
    }
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) {
        candidateDirs.push_back(QDir(appData).filePath(QStringLiteral("offline_models/table")));
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidateDirs.push_back(
            QDir(appDir).filePath(QStringLiteral("assets/offline_models/table")));
    }

    const QStringList modelNames = {QStringLiteral("slanet_plus.onnx"),
                                    QStringLiteral("slanet.onnx"),
                                    QStringLiteral("table_structure.onnx")};
    const QStringList dictNames = {QStringLiteral("table_structure_dict_ch.txt"),
                                   QStringLiteral("table_structure_dict.txt")};

    for (const QString& dirPath : candidateDirs) {
        const QDir dir(dirPath);
        if (!dir.exists()) {
            continue;
        }
        QString foundModel;
        for (const QString& name : modelNames) {
            const QString candidate = dir.filePath(name);
            if (QFileInfo::exists(candidate) && QFileInfo(candidate).isFile()) {
                foundModel = candidate;
                break;
            }
        }
        QString foundDict;
        for (const QString& name : dictNames) {
            const QString candidate = dir.filePath(name);
            if (QFileInfo::exists(candidate) && QFileInfo(candidate).isFile()) {
                foundDict = candidate;
                break;
            }
        }
        if (!foundModel.isEmpty() && !foundDict.isEmpty()) {
            result.structureModelPath = foundModel;
            result.dictionaryPath = foundDict;
            result.onnxRuntimePath = ocr::OnnxRuntimeLibrary::findRuntimeLibrary(dirPath, cacheRoot);
            return result;
        }
    }
    return result;
}

QVector<OfflineTableTextBox> extractOfflineTableTextBoxes(const ScreenshotOcrPresentation& ocr,
                                                          const QRectF& canvasRect,
                                                          const QSize& imageSize) {
    QVector<OfflineTableTextBox> boxes;
    if (imageSize.isEmpty()) {
        return boxes;
    }
    const bool scaleFromCanvas =
        canvasRect.isValid() && canvasRect.width() > 0.0 && canvasRect.height() > 0.0;
    const qreal scaleX = scaleFromCanvas ? imageSize.width() / canvasRect.width() : 1.0;
    const qreal scaleY = scaleFromCanvas ? imageSize.height() / canvasRect.height() : 1.0;
    boxes.reserve(ocr.lines.size());
    for (const ScreenshotOcrLine& line : ocr.lines) {
        const QString trimmed = line.text.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        const QRectF bounds = line.quad.boundingRect();
        if (!bounds.isValid() || bounds.isEmpty()) {
            continue;
        }
        QRectF pixelRect = bounds;
        if (scaleFromCanvas) {
            pixelRect = QRectF((bounds.left() - canvasRect.left()) * scaleX,
                               (bounds.top() - canvasRect.top()) * scaleY, bounds.width() * scaleX,
                               bounds.height() * scaleY);
        }
        boxes.push_back({pixelRect, trimmed});
    }
    return boxes;
}

QString mergeOcrBoxesIntoSlanetHtml(const QStringList& structureTokens,
                                    const QVector<QRectF>& cellBoxes,
                                    const QVector<OfflineTableTextBox>& textBoxes) {
    if (structureTokens.isEmpty()) {
        return {};
    }
    QVector<QVector<OfflineTableTextBox>> assigned(cellBoxes.size());
    for (const auto& textBox : textBoxes) {
        int bestCell = -1;
        qreal bestScore = -1.0;
        const QPointF center = textBox.rect.center();
        for (qsizetype i = 0; i < cellBoxes.size(); ++i) {
            const QRectF& cell = cellBoxes.at(i);
            const QRectF inter = cell.intersected(textBox.rect);
            const qreal interArea = inter.isEmpty() ? 0.0 : inter.width() * inter.height();
            const qreal boxArea = std::max<qreal>(1.0, textBox.rect.width() * textBox.rect.height());
            qreal score = interArea / boxArea;
            if (cell.contains(center)) {
                score += 1.0;
            }
            if (score > bestScore) {
                bestScore = score;
                bestCell = static_cast<int>(i);
            }
        }
        if (bestCell < 0 || bestScore <= 0.0) {
            // Fall back to nearest cell box by L1 distance if OCR text lies just outside cell box.
            qreal minDistance = std::numeric_limits<qreal>::max();
            for (qsizetype i = 0; i < cellBoxes.size(); ++i) {
                const QPointF c = cellBoxes.at(i).center();
                const qreal dist = std::abs(c.x() - center.x()) + std::abs(c.y() - center.y());
                if (dist < minDistance) {
                    minDistance = dist;
                    bestCell = static_cast<int>(i);
                }
            }
        }
        if (bestCell >= 0 && bestCell < assigned.size()) {
            assigned[bestCell].push_back(textBox);
        }
    }

    QString html;
    qsizetype cellIndex = 0;
    bool openSpanCell = false;
    bool hasTableTag = false;
    for (const QString& token : structureTokens) {
        if (token.startsWith(QStringLiteral("<table"))) {
            hasTableTag = true;
        }
        if (token == QStringLiteral("<td></td>")) {
            const QString cellText = cellIndex < assigned.size()
                                         ? escapeHtmlText(joinCellTextBoxes(assigned[cellIndex]))
                                         : QString{};
            ++cellIndex;
            html += QStringLiteral("<td>") + cellText + QStringLiteral("</td>");
        } else if (token == QStringLiteral("<td")) {
            openSpanCell = true;
            html += token;
        } else if (token == QStringLiteral(">") && openSpanCell) {
            openSpanCell = false;
            const QString cellText = cellIndex < assigned.size()
                                         ? escapeHtmlText(joinCellTextBoxes(assigned[cellIndex]))
                                         : QString{};
            ++cellIndex;
            html += QStringLiteral(">") + cellText;
        } else if (token == QStringLiteral("<td>")) {
            const QString cellText = cellIndex < assigned.size()
                                         ? escapeHtmlText(joinCellTextBoxes(assigned[cellIndex]))
                                         : QString{};
            ++cellIndex;
            html += QStringLiteral("<td>") + cellText;
        } else {
            html += token;
        }
    }
    if (!hasTableTag) {
        html = QStringLiteral("<table>") + html + QStringLiteral("</table>");
    }
    return html;
}

OfflineTableRecognitionResult
reconstructOfflineTableFromOcr(const QImage& image, const ScreenshotOcrPresentation& ocr,
                               const QRectF& canvasRect) {
    if (image.isNull()) {
        return {{}, {}, QStringLiteral("geometric_hybrid"),
                QStringLiteral("No screenshot image is available for offline table recognition")};
    }
    const QVector<OfflineTableTextBox> boxes =
        extractOfflineTableTextBoxes(ocr, canvasRect, image.size());
    const DetectedRules rules = detectRulingLines(image);

    if (rules.horizontal.size() >= 2 && rules.vertical.size() >= 2) {
        auto bordered = reconstructBorderedTable(rules, boxes);
        if (bordered.succeeded()) {
            return bordered;
        }
    }

    auto borderless = reconstructBorderlessTable(rules, boxes, image.width());
    if (borderless.succeeded()) {
        return borderless;
    }

    return {{}, {}, QStringLiteral("geometric_hybrid"),
            QStringLiteral("No table structure or text cells were recognized offline")};
}

OfflineTableRecognitionResult
recognizeOfflineTable(const QImage& image, const ScreenshotOcrPresentation& ocr,
                      const QRectF& canvasRect, const OfflineTableModelPaths& models,
                      const std::atomic_bool* cancelled) {
    if (isCancelled(cancelled)) {
        return {{}, {}, {}, QStringLiteral("Cancelled")};
    }
    if (image.isNull()) {
        return {{}, {}, {},
                QStringLiteral("No screenshot image is available for offline table recognition")};
    }
    const QVector<OfflineTableTextBox> boxes =
        extractOfflineTableTextBoxes(ocr, canvasRect, image.size());
    const OfflineTableModelPaths resolved =
        models.hasOnnxModel() ? models : discoverOfflineTableModels();
    if (resolved.hasOnnxModel()) {
        auto slanet = runSlanetOnnxTable(image, boxes, resolved, cancelled);
        if (slanet.succeeded() || isCancelled(cancelled)) {
            return slanet;
        }
    }
    return reconstructOfflineTableFromOcr(image, ocr, canvasRect);
}

} // namespace snow_shot::presentation
#endif
