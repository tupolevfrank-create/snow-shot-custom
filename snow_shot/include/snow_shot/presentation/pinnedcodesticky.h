// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_PINNEDCODESTICKY_H
#define SNOW_SHOT_PRESENTATION_PINNEDCODESTICKY_H

#include <QColor>
#include <QFont>
#include <QImage>
#include <QRectF>
#include <QSize>
#include <QString>

#include <memory>
#include <optional>

class QPainter;
class QTextDocument;

enum class PinnedCodeLanguage {
    Cpp,
    Rust,
    Python,
    JavaScript,
    TypeScript,
    Json,
    Sql,
    Shell,
    Html,
    Css,
    Go,
    Java,
};

struct PinnedCodeStickyTheme final {
    QColor background;
    QColor border;
    QColor badgeBackground;
    QColor badgeText;
    QColor text;
    QColor keyword;
    QColor typeName;
    QColor stringLiteral;
    QColor comment;
    QColor numberLiteral;
    QColor functionName;
    QColor directive;
    QColor jsonKey;
};

struct PinnedCodeStickyRendering final {
    QImage image;
    std::shared_ptr<QTextDocument> document;
    PinnedCodeLanguage language = PinnedCodeLanguage::Cpp;
};

[[nodiscard]] QString pinnedCodeLanguageDisplayName(PinnedCodeLanguage language);

// Returns a detected programming/data language when the text looks like structured code,
// or std::nullopt for ordinary prose, single words, or color codes.
[[nodiscard]] std::optional<PinnedCodeLanguage> detectPinnedCodeLanguage(const QString& text);

// Selects a One Dark (dark=true) or GitHub Light (dark=false) translucent palette.
[[nodiscard]] PinnedCodeStickyTheme pinnedCodeStickyTheme(bool darkTheme, int alpha = 232);

// Applies monospace font + syntax highlighting to an existing QTextDocument without changing
// its plain text content or selection coordinates.
void highlightPinnedCodeDocument(QTextDocument& document, PinnedCodeLanguage language,
                                 const PinnedCodeStickyTheme& theme);

// Paints a translucent frosted rounded sticky card backdrop and subtle language pill badge
// onto a pre-allocated ARGB32_Premultiplied surface without shifting the document origin.
void paintPinnedCodeStickyBackdrop(QPainter& painter, const QRectF& logicalRect,
                                   PinnedCodeLanguage language,
                                   const PinnedCodeStickyTheme& theme);

// Convenience standalone renderer for unit tests and direct code-sticky previews.
[[nodiscard]] PinnedCodeStickyRendering
renderPinnedCodeSticky(const QString& code, PinnedCodeLanguage language, bool darkTheme, qreal dpr,
                       int fontSize = 14, int maxWidth = 680, int alpha = 232);

#endif // SNOW_SHOT_PRESENTATION_PINNEDCODESTICKY_H
