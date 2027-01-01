// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/pinnedcodesticky.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"

#include <QApplication>
#include <QImage>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>

#include <iostream>
#include <set>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void testCodeLanguageDetection() {
    require(detectPinnedCodeLanguage(QStringLiteral(
                "#include <iostream>\nint main() { std::cout << \"hi\"; return 0; }")) ==
                PinnedCodeLanguage::Cpp,
            "C++ snippet must be detected as Cpp");
    require(detectPinnedCodeLanguage(QStringLiteral(
                "pub fn add(a: i32, b: i32) -> i32 {\n    let mut sum = a + b;\n    sum\n}")) ==
                PinnedCodeLanguage::Rust,
            "Rust snippet must be detected as Rust");
    require(detectPinnedCodeLanguage(QStringLiteral(
                "def fib(n):\n    if n <= 1:\n        return n\n    return fib(n-1) + fib(n-2)")) ==
                PinnedCodeLanguage::Python,
            "Python snippet must be detected as Python");
    require(detectPinnedCodeLanguage(QStringLiteral(
                "{\"name\": \"Snow Shot\", \"offline\": true, \"count\": 3}")) ==
                PinnedCodeLanguage::Json,
            "JSON object must be detected as Json");
    require(detectPinnedCodeLanguage(QStringLiteral(
                "SELECT id, name FROM screenshots WHERE created_at >= '2026-01-01';")) ==
                PinnedCodeLanguage::Sql,
            "SQL query must be detected as Sql");
    require(detectPinnedCodeLanguage(QStringLiteral(
                "interface User { id: number; name: string; }\nconst greet = (u: User) => { return u.name; };")) ==
                PinnedCodeLanguage::TypeScript,
            "TypeScript snippet must be detected as TypeScript");

    // Plain prose and color swatch codes must NOT be misclassified as code.
    require(!detectPinnedCodeLanguage(QStringLiteral("Hello, this is a normal sticky note.")),
            "ordinary prose must remain plain text");
    require(!detectPinnedCodeLanguage(QStringLiteral("#7DD353")),
            "HEX color swatch must not be classified as code");
    require(!detectPinnedCodeLanguage(QStringLiteral("rgba(255, 128, 0, 0.5)")),
            "RGBA color swatch must not be classified as code");
}

void testSyntaxHighlightedTranslucentCodeSticky() {
    const QString snippet = QStringLiteral(
        "// Compute factorial\n"
        "int factorial(int n) {\n"
        "    if (n <= 1) return 1;\n"
        "    return n * factorial(n - 1);\n"
        "}");
    for (const bool dark : {true, false}) {
        const auto rendered =
            renderPinnedCodeSticky(snippet, PinnedCodeLanguage::Cpp, dark, 1.0, 14, 600, 224);
        require(!rendered.image.isNull() && rendered.document != nullptr,
                "code sticky must render both raster image and selectable QTextDocument");
        require(rendered.document->toPlainText() == snippet,
                "highlighted QTextDocument must preserve exact original code text");
        require(rendered.image.format() == QImage::Format_ARGB32_Premultiplied,
                "code sticky must use premultiplied ARGB32 for translucency");

        // Verify translucent card interior alpha (< 255 and > 0).
        const QColor interior =
            rendered.image.pixelColor(rendered.image.width() / 2, rendered.image.height() - 4);
        require(interior.alpha() > 0 && interior.alpha() < 255,
                "code sticky backdrop must be semi-transparent");

        // Verify syntax highlighting produced multiple distinct token foreground colors.
        std::set<QRgb> colors;
        for (QTextBlock block = rendered.document->begin(); block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const QTextFragment frag = it.fragment();
                if (frag.isValid() && !frag.text().trimmed().isEmpty()) {
                    colors.insert(frag.charFormat().foreground().color().rgb());
                }
            }
        }
        require(colors.size() >= 3,
                "syntax highlighting must colorize comments, keywords, numbers, and identifiers");
    }
}

void testPinnedGroupManagerAllGroupsSignalsAndTotals() {
    snow_shot::presentation::PinnedWindowGroupManager manager(nullptr);
    manager.registerPendingPin(QStringLiteral("pin-a"), QStringLiteral("default"));
    const auto secondGroup = manager.createGroup(QStringLiteral("Project B"));
    require(secondGroup.has_value(), "creating a second pinned window group must succeed");
    manager.registerPendingPin(QStringLiteral("pin-b"), *secondGroup);

    const auto totals = manager.totalWindowCounts();
    require(totals.nonIgnored == 2 && totals.total == 2,
            "totalWindowCounts must aggregate windows across all groups");

    int hideAllCount = 0;
    int restoreAllCount = 0;
    int toggleAllCount = 0;
    QObject::connect(&manager,
                     &snow_shot::presentation::PinnedWindowGroupManager::hideAllGroupsWindowsRequested,
                     &manager, [&]() { ++hideAllCount; });
    QObject::connect(
        &manager,
        &snow_shot::presentation::PinnedWindowGroupManager::restoreAllGroupsWindowsRequested,
        &manager, [&]() { ++restoreAllCount; });
    QObject::connect(
        &manager,
        &snow_shot::presentation::PinnedWindowGroupManager::toggleAllGroupsVisibilityRequested,
        &manager, [&]() { ++toggleAllCount; });

    manager.requestHideAllGroupsWindows();
    manager.requestRestoreAllGroupsWindows();
    manager.requestToggleAllGroupsVisibility();
    require(hideAllCount == 1 && restoreAllCount == 1 && toggleAllCount == 1,
            "all-groups visibility commands must emit their respective manager signals");
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        testCodeLanguageDetection();
        testSyntaxHighlightedTranslucentCodeSticky();
        testPinnedGroupManagerAllGroupsSignalsAndTotals();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
