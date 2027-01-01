// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/pinnedcodesticky.h"
#include "snow_shot/presentation/pinnedcolorswatch.h"

#include <QAbstractTextDocumentLayout>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSet>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextOption>
#include <QThread>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kStickyPadding = 16;

const QSet<QString>& keywordsFor(PinnedCodeLanguage language) {
    switch (language) {
    case PinnedCodeLanguage::Cpp: {
        static const QSet<QString> kWords = {
            QStringLiteral("alignas"),   QStringLiteral("alignof"),  QStringLiteral("auto"),
            QStringLiteral("break"),     QStringLiteral("case"),     QStringLiteral("catch"),
            QStringLiteral("class"),     QStringLiteral("co_await"), QStringLiteral("co_return"),
            QStringLiteral("co_yield"),  QStringLiteral("concept"),  QStringLiteral("const"),
            QStringLiteral("consteval"), QStringLiteral("constexpr"),QStringLiteral("constinit"),
            QStringLiteral("continue"),  QStringLiteral("default"),  QStringLiteral("delete"),
            QStringLiteral("do"),        QStringLiteral("else"),     QStringLiteral("enum"),
            QStringLiteral("explicit"),  QStringLiteral("extern"),   QStringLiteral("false"),
            QStringLiteral("final"),     QStringLiteral("for"),      QStringLiteral("friend"),
            QStringLiteral("if"),        QStringLiteral("inline"),   QStringLiteral("mutable"),
            QStringLiteral("namespace"), QStringLiteral("new"),      QStringLiteral("noexcept"),
            QStringLiteral("nullptr"),   QStringLiteral("operator"), QStringLiteral("override"),
            QStringLiteral("private"),   QStringLiteral("protected"),QStringLiteral("public"),
            QStringLiteral("requires"),  QStringLiteral("return"),   QStringLiteral("sizeof"),
            QStringLiteral("static"),    QStringLiteral("struct"),   QStringLiteral("switch"),
            QStringLiteral("template"),  QStringLiteral("this"),     QStringLiteral("throw"),
            QStringLiteral("true"),      QStringLiteral("try"),      QStringLiteral("typedef"),
            QStringLiteral("typename"),  QStringLiteral("using"),    QStringLiteral("virtual"),
            QStringLiteral("void"),      QStringLiteral("while"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::Rust: {
        static const QSet<QString> kWords = {
            QStringLiteral("as"),     QStringLiteral("async"), QStringLiteral("await"),
            QStringLiteral("break"),  QStringLiteral("const"), QStringLiteral("continue"),
            QStringLiteral("crate"),  QStringLiteral("else"),  QStringLiteral("enum"),
            QStringLiteral("extern"), QStringLiteral("false"), QStringLiteral("fn"),
            QStringLiteral("for"),    QStringLiteral("if"),    QStringLiteral("impl"),
            QStringLiteral("in"),     QStringLiteral("let"),   QStringLiteral("loop"),
            QStringLiteral("match"),  QStringLiteral("mod"),   QStringLiteral("move"),
            QStringLiteral("mut"),    QStringLiteral("pub"),   QStringLiteral("ref"),
            QStringLiteral("return"), QStringLiteral("self"),  QStringLiteral("Self"),
            QStringLiteral("static"), QStringLiteral("struct"),QStringLiteral("super"),
            QStringLiteral("trait"),  QStringLiteral("true"),  QStringLiteral("type"),
            QStringLiteral("unsafe"), QStringLiteral("use"),   QStringLiteral("where"),
            QStringLiteral("while"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::Python: {
        static const QSet<QString> kWords = {
            QStringLiteral("False"),  QStringLiteral("None"),   QStringLiteral("True"),
            QStringLiteral("and"),    QStringLiteral("as"),     QStringLiteral("assert"),
            QStringLiteral("async"),  QStringLiteral("await"),  QStringLiteral("break"),
            QStringLiteral("class"),  QStringLiteral("continue"),QStringLiteral("def"),
            QStringLiteral("del"),    QStringLiteral("elif"),   QStringLiteral("else"),
            QStringLiteral("except"), QStringLiteral("finally"),QStringLiteral("for"),
            QStringLiteral("from"),   QStringLiteral("global"), QStringLiteral("if"),
            QStringLiteral("import"), QStringLiteral("in"),     QStringLiteral("is"),
            QStringLiteral("lambda"), QStringLiteral("nonlocal"),QStringLiteral("not"),
            QStringLiteral("or"),     QStringLiteral("pass"),   QStringLiteral("raise"),
            QStringLiteral("return"), QStringLiteral("try"),    QStringLiteral("while"),
            QStringLiteral("with"),   QStringLiteral("yield"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::JavaScript:
    case PinnedCodeLanguage::TypeScript: {
        static const QSet<QString> kWords = {
            QStringLiteral("as"),       QStringLiteral("async"),    QStringLiteral("await"),
            QStringLiteral("break"),    QStringLiteral("case"),     QStringLiteral("catch"),
            QStringLiteral("class"),    QStringLiteral("const"),    QStringLiteral("continue"),
            QStringLiteral("default"),  QStringLiteral("delete"),   QStringLiteral("do"),
            QStringLiteral("else"),     QStringLiteral("enum"),     QStringLiteral("export"),
            QStringLiteral("extends"),  QStringLiteral("false"),    QStringLiteral("finally"),
            QStringLiteral("for"),      QStringLiteral("from"),     QStringLiteral("function"),
            QStringLiteral("if"),       QStringLiteral("implements"),QStringLiteral("import"),
            QStringLiteral("in"),       QStringLiteral("interface"),QStringLiteral("let"),
            QStringLiteral("new"),      QStringLiteral("null"),     QStringLiteral("of"),
            QStringLiteral("private"),  QStringLiteral("protected"),QStringLiteral("public"),
            QStringLiteral("readonly"), QStringLiteral("return"),   QStringLiteral("static"),
            QStringLiteral("super"),    QStringLiteral("switch"),   QStringLiteral("this"),
            QStringLiteral("throw"),    QStringLiteral("true"),     QStringLiteral("try"),
            QStringLiteral("type"),     QStringLiteral("typeof"),   QStringLiteral("undefined"),
            QStringLiteral("var"),      QStringLiteral("void"),     QStringLiteral("while"),
            QStringLiteral("yield"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::Sql: {
        static const QSet<QString> kWords = {
            QStringLiteral("SELECT"), QStringLiteral("FROM"),   QStringLiteral("WHERE"),
            QStringLiteral("JOIN"),   QStringLiteral("LEFT"),   QStringLiteral("RIGHT"),
            QStringLiteral("INNER"),  QStringLiteral("OUTER"),  QStringLiteral("ON"),
            QStringLiteral("GROUP"),  QStringLiteral("BY"),     QStringLiteral("ORDER"),
            QStringLiteral("LIMIT"),  QStringLiteral("INSERT"), QStringLiteral("INTO"),
            QStringLiteral("VALUES"), QStringLiteral("UPDATE"), QStringLiteral("SET"),
            QStringLiteral("DELETE"), QStringLiteral("CREATE"), QStringLiteral("TABLE"),
            QStringLiteral("INDEX"),  QStringLiteral("ALTER"),  QStringLiteral("DROP"),
            QStringLiteral("AND"),    QStringLiteral("OR"),     QStringLiteral("NOT"),
            QStringLiteral("NULL"),   QStringLiteral("AS"),     QStringLiteral("DISTINCT"),
            QStringLiteral("HAVING"), QStringLiteral("UNION"),  QStringLiteral("CASE"),
            QStringLiteral("WHEN"),   QStringLiteral("THEN"),   QStringLiteral("ELSE"),
            QStringLiteral("END"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::Shell: {
        static const QSet<QString> kWords = {
            QStringLiteral("if"),     QStringLiteral("then"),   QStringLiteral("else"),
            QStringLiteral("elif"),   QStringLiteral("fi"),     QStringLiteral("for"),
            QStringLiteral("in"),     QStringLiteral("do"),     QStringLiteral("done"),
            QStringLiteral("while"),  QStringLiteral("case"),   QStringLiteral("esac"),
            QStringLiteral("function"),QStringLiteral("export"),QStringLiteral("local"),
            QStringLiteral("return"), QStringLiteral("echo"),   QStringLiteral("param"),
            QStringLiteral("foreach"),QStringLiteral("try"),    QStringLiteral("catch"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::Go: {
        static const QSet<QString> kWords = {
            QStringLiteral("break"),   QStringLiteral("case"),      QStringLiteral("chan"),
            QStringLiteral("const"),   QStringLiteral("continue"),  QStringLiteral("default"),
            QStringLiteral("defer"),   QStringLiteral("else"),      QStringLiteral("fallthrough"),
            QStringLiteral("for"),     QStringLiteral("func"),      QStringLiteral("go"),
            QStringLiteral("goto"),    QStringLiteral("if"),        QStringLiteral("import"),
            QStringLiteral("interface"),QStringLiteral("map"),      QStringLiteral("package"),
            QStringLiteral("range"),   QStringLiteral("return"),    QStringLiteral("select"),
            QStringLiteral("struct"),  QStringLiteral("switch"),    QStringLiteral("type"),
            QStringLiteral("var"),     QStringLiteral("true"),      QStringLiteral("false"),
            QStringLiteral("nil"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::Java: {
        static const QSet<QString> kWords = {
            QStringLiteral("abstract"),QStringLiteral("boolean"),   QStringLiteral("break"),
            QStringLiteral("case"),    QStringLiteral("catch"),     QStringLiteral("class"),
            QStringLiteral("continue"),QStringLiteral("default"),   QStringLiteral("else"),
            QStringLiteral("enum"),    QStringLiteral("extends"),   QStringLiteral("false"),
            QStringLiteral("final"),   QStringLiteral("finally"),   QStringLiteral("for"),
            QStringLiteral("if"),      QStringLiteral("implements"),QStringLiteral("import"),
            QStringLiteral("interface"),QStringLiteral("new"),      QStringLiteral("null"),
            QStringLiteral("package"), QStringLiteral("private"),   QStringLiteral("protected"),
            QStringLiteral("public"),  QStringLiteral("record"),    QStringLiteral("return"),
            QStringLiteral("static"),  QStringLiteral("super"),     QStringLiteral("switch"),
            QStringLiteral("this"),    QStringLiteral("throw"),     QStringLiteral("throws"),
            QStringLiteral("true"),    QStringLiteral("try"),       QStringLiteral("var"),
            QStringLiteral("void"),    QStringLiteral("while"),
        };
        return kWords;
    }
    case PinnedCodeLanguage::Json: {
        static const QSet<QString> kWords = {QStringLiteral("true"), QStringLiteral("false"),
                                             QStringLiteral("null")};
        return kWords;
    }
    case PinnedCodeLanguage::Html:
    case PinnedCodeLanguage::Css: {
        static const QSet<QString> kEmpty;
        return kEmpty;
    }
    }
    static const QSet<QString> kFallback;
    return kFallback;
}

const QSet<QString>& builtInTypes() {
    static const QSet<QString> kTypes = {
        QStringLiteral("bool"),    QStringLiteral("char"),    QStringLiteral("double"),
        QStringLiteral("float"),   QStringLiteral("int"),     QStringLiteral("long"),
        QStringLiteral("short"),   QStringLiteral("size_t"),  QStringLiteral("int32_t"),
        QStringLiteral("int64_t"), QStringLiteral("uint32_t"),QStringLiteral("uint64_t"),
        QStringLiteral("i8"),      QStringLiteral("i16"),     QStringLiteral("i32"),
        QStringLiteral("i64"),     QStringLiteral("u8"),      QStringLiteral("u16"),
        QStringLiteral("u32"),     QStringLiteral("u64"),     QStringLiteral("usize"),
        QStringLiteral("f32"),     QStringLiteral("f64"),     QStringLiteral("str"),
        QStringLiteral("String"),  QStringLiteral("Vec"),     QStringLiteral("Option"),
        QStringLiteral("Result"),  QStringLiteral("QString"), QStringLiteral("QImage"),
        QStringLiteral("QVector"), QStringLiteral("QRect"),   QStringLiteral("QRectF"),
        QStringLiteral("number"),  QStringLiteral("string"),  QStringLiteral("boolean"),
        QStringLiteral("any"),     QStringLiteral("unknown"), QStringLiteral("dict"),
        QStringLiteral("list"),    QStringLiteral("tuple"),   QStringLiteral("set"),
    };
    return kTypes;
}

bool isIdentStart(QChar c) {
    return c.isLetter() || c == u'_';
}

bool isIdentPart(QChar c) {
    return c.isLetterOrNumber() || c == u'_';
}

bool usesHashComment(PinnedCodeLanguage language) {
    return language == PinnedCodeLanguage::Python || language == PinnedCodeLanguage::Shell;
}

bool usesSlashComment(PinnedCodeLanguage language) {
    return language == PinnedCodeLanguage::Cpp || language == PinnedCodeLanguage::Rust ||
           language == PinnedCodeLanguage::JavaScript ||
           language == PinnedCodeLanguage::TypeScript || language == PinnedCodeLanguage::Go ||
           language == PinnedCodeLanguage::Java || language == PinnedCodeLanguage::Css;
}

} // namespace

QString pinnedCodeLanguageDisplayName(PinnedCodeLanguage language) {
    switch (language) {
    case PinnedCodeLanguage::Cpp:
        return QStringLiteral("C++");
    case PinnedCodeLanguage::Rust:
        return QStringLiteral("Rust");
    case PinnedCodeLanguage::Python:
        return QStringLiteral("Python");
    case PinnedCodeLanguage::JavaScript:
        return QStringLiteral("JS");
    case PinnedCodeLanguage::TypeScript:
        return QStringLiteral("TS");
    case PinnedCodeLanguage::Json:
        return QStringLiteral("JSON");
    case PinnedCodeLanguage::Sql:
        return QStringLiteral("SQL");
    case PinnedCodeLanguage::Shell:
        return QStringLiteral("Shell");
    case PinnedCodeLanguage::Html:
        return QStringLiteral("HTML");
    case PinnedCodeLanguage::Css:
        return QStringLiteral("CSS");
    case PinnedCodeLanguage::Go:
        return QStringLiteral("Go");
    case PinnedCodeLanguage::Java:
        return QStringLiteral("Java");
    }
    return QStringLiteral("Code");
}

std::optional<PinnedCodeLanguage> detectPinnedCodeLanguage(const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed.size() < 8 || trimmed.size() > 64 * 1024) {
        return std::nullopt;
    }
    // Never steal color swatches from PinnedColorSwatch.
    if (parsePinnedColorSwatch(trimmed).has_value()) {
        return std::nullopt;
    }

    // 1. Strict JSON object/array check.
    if ((trimmed.startsWith(u'{') && trimmed.endsWith(u'}')) ||
        (trimmed.startsWith(u'[') && trimmed.endsWith(u']'))) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
            if (trimmed.contains(u':') || trimmed.contains(u'\n')) {
                return PinnedCodeLanguage::Json;
            }
        }
    }

    // 2. Shebangs.
    if (trimmed.startsWith(QStringLiteral("#!/"))) {
        const QString firstLine = trimmed.section(u'\n', 0, 0).toLower();
        if (firstLine.contains(QStringLiteral("python"))) {
            return PinnedCodeLanguage::Python;
        }
        return PinnedCodeLanguage::Shell;
    }

    // 3. Weighted language signal scoring.
    struct CandidateScore {
        PinnedCodeLanguage language;
        int score = 0;
    };
    CandidateScore scores[] = {
        {PinnedCodeLanguage::Cpp, 0},        {PinnedCodeLanguage::Rust, 0},
        {PinnedCodeLanguage::Python, 0},     {PinnedCodeLanguage::TypeScript, 0},
        {PinnedCodeLanguage::JavaScript, 0}, {PinnedCodeLanguage::Sql, 0},
        {PinnedCodeLanguage::Shell, 0},      {PinnedCodeLanguage::Html, 0},
        {PinnedCodeLanguage::Css, 0},        {PinnedCodeLanguage::Go, 0},
        {PinnedCodeLanguage::Java, 0},
    };
    auto add = [&](PinnedCodeLanguage lang, int points) {
        for (auto& entry : scores) {
            if (entry.language == lang) {
                entry.score += points;
                return;
            }
        }
    };

    const auto has = [&](const QRegularExpression& rx) { return rx.match(trimmed).hasMatch(); };

    // C++
    static const QRegularExpression rxCppInclude(
        QStringLiteral(R"((?m)^\s*#\s*include\s*[<"][^>"]+[>"])"));
    static const QRegularExpression rxCppSyntax(
        QStringLiteral(R"(\b(std::|nullptr|constexpr|template\s*<|namespace\s+\w+|->\w+\())"));
    if (has(rxCppInclude))
        add(PinnedCodeLanguage::Cpp, 5);
    if (has(rxCppSyntax))
        add(PinnedCodeLanguage::Cpp, 4);

    // Rust
    static const QRegularExpression rxRustFn(
        QStringLiteral(R"((?m)^\s*(?:pub\s+)?(?:async\s+)?fn\s+\w+\s*[<(])"));
    static const QRegularExpression rxRustSyntax(
        QStringLiteral(R"(\b(let\s+mut\s+\w+|impl\s+\w+|match\s+\w+\s*\{|println!\(|Result<|Option<))"));
    if (has(rxRustFn))
        add(PinnedCodeLanguage::Rust, 5);
    if (has(rxRustSyntax))
        add(PinnedCodeLanguage::Rust, 4);

    // Python
    static const QRegularExpression rxPyDef(
        QStringLiteral(R"((?m)^\s*(?:async\s+)?(?:def|class)\s+\w+[^:\n]*:\s*$)"));
    static const QRegularExpression rxPyImport(
        QStringLiteral(R"((?m)^\s*(?:from\s+[\w.]+\s+import|import\s+[\w.]+))"));
    static const QRegularExpression rxPyKeywords(
        QStringLiteral(R"(\b(elif\b|__init__|__name__|isinstance\(|None\b|lambda\s+\w+:))"));
    if (has(rxPyDef))
        add(PinnedCodeLanguage::Python, 5);
    if (has(rxPyImport))
        add(PinnedCodeLanguage::Python, 3);
    if (has(rxPyKeywords))
        add(PinnedCodeLanguage::Python, 3);

    // TypeScript / JavaScript
    static const QRegularExpression rxTsTypes(
        QStringLiteral(R"(\b(interface\s+\w+\s*\{|type\s+\w+\s*=|:\s*(?:string|number|boolean|Promise<)))"));
    static const QRegularExpression rxJsSyntax(
        QStringLiteral(R"(\b(const|let)\s+\w+\s*=|=>\s*\{|console\.\w+\(|export\s+(?:default|const|function))"));
    if (has(rxTsTypes))
        add(PinnedCodeLanguage::TypeScript, 5);
    if (has(rxJsSyntax)) {
        add(PinnedCodeLanguage::JavaScript, 4);
        add(PinnedCodeLanguage::TypeScript, 3);
    }

    // SQL
    static const QRegularExpression rxSql(
        QStringLiteral(R"(\b(SELECT\b[\s\S]+\bFROM\b|INSERT\s+INTO\b|CREATE\s+TABLE\b|UPDATE\s+\w+\s+SET\b))"),
        QRegularExpression::CaseInsensitiveOption);
    if (has(rxSql))
        add(PinnedCodeLanguage::Sql, 6);

    // Go
    static const QRegularExpression rxGo(
        QStringLiteral(R"((?m)^\s*(?:package\s+\w+|func\s+(?:\([^)]+\)\s*)?\w+\s*\()|\b:=\s*)"));
    if (has(rxGo))
        add(PinnedCodeLanguage::Go, 5);

    // Java
    static const QRegularExpression rxJava(
        QStringLiteral(R"(\b(public\s+class\s+\w+|public\s+static\s+void\s+main|System\.out\.println))"));
    if (has(rxJava))
        add(PinnedCodeLanguage::Java, 5);

    // Shell / PowerShell
    static const QRegularExpression rxShell(
        QStringLiteral(R"((?m)^\s*(?:export\s+\w+=|sudo\s+|curl\s+-|git\s+\w+|Get-ChildItem|Invoke-RestMethod|\$\w+\s*=))"));
    if (has(rxShell))
        add(PinnedCodeLanguage::Shell, 4);

    // HTML / XML
    static const QRegularExpression rxHtml(
        QStringLiteral(R"(<(?:!DOCTYPE|html|div|span|table|section|script|style)\b[^>]*>[\s\S]*</\w+>)"),
        QRegularExpression::CaseInsensitiveOption);
    if (has(rxHtml))
        add(PinnedCodeLanguage::Html, 5);

    // CSS
    static const QRegularExpression rxCss(
        QStringLiteral(R"((?m)^[.#@]?[\w-]+\s*\{[^}]*:\s*[^;]+;[^}]*\})"));
    if (has(rxCss))
        add(PinnedCodeLanguage::Css, 5);

    const auto best = std::max_element(
        std::begin(scores), std::end(scores),
        [](const CandidateScore& a, const CandidateScore& b) { return a.score < b.score; });
    if (best->score >= 4) {
        return best->language;
    }
    return std::nullopt;
}

PinnedCodeStickyTheme pinnedCodeStickyTheme(bool darkTheme, int alpha) {
    const int clampedAlpha = std::clamp(alpha, 120, 255);
    if (darkTheme) {
        return {
            QColor(30, 34, 42, clampedAlpha),
            QColor(255, 255, 255, 38),
            QColor(255, 255, 255, 24),
            QColor(171, 178, 191, 220),
            QColor(220, 223, 228),
            QColor(198, 120, 221),
            QColor(229, 192, 123),
            QColor(152, 195, 121),
            QColor(127, 132, 142),
            QColor(209, 154, 102),
            QColor(97, 175, 239),
            QColor(86, 182, 194),
            QColor(224, 108, 117),
        };
    }
    return {
        QColor(248, 250, 252, clampedAlpha),
        QColor(15, 23, 42, 32),
        QColor(15, 23, 42, 16),
        QColor(71, 85, 105, 220),
        QColor(36, 41, 47),
        QColor(207, 34, 46),
        QColor(149, 56, 0),
        QColor(10, 48, 105),
        QColor(110, 119, 129),
        QColor(5, 80, 174),
        QColor(130, 80, 223),
        QColor(17, 99, 41),
        QColor(5, 80, 174),
    };
}

void highlightPinnedCodeDocument(QTextDocument& document, PinnedCodeLanguage language,
                                 const PinnedCodeStickyTheme& theme) {
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (document.defaultFont().pixelSize() > 0) {
        mono.setPixelSize(document.defaultFont().pixelSize());
    } else if (document.defaultFont().pointSizeF() > 0.0) {
        mono.setPointSizeF(document.defaultFont().pointSizeF());
    } else {
        mono.setPixelSize(14);
    }
    document.setDefaultFont(mono);
    document.setUndoRedoEnabled(false);

    QTextCursor cursor(&document);
    const auto applyFormat = [&](int start, int length, const QColor& color, bool bold = false,
                                 bool italic = false) {
        if (length <= 0) {
            return;
        }
        QTextCharFormat fmt;
        fmt.setFont(mono);
        fmt.setForeground(color);
        if (bold) {
            fmt.setFontWeight(QFont::DemiBold);
        }
        if (italic) {
            fmt.setFontItalic(true);
        }
        cursor.setPosition(start);
        cursor.setPosition(start + length, QTextCursor::KeepAnchor);
        cursor.setCharFormat(fmt);
    };

    // Baseline format across entire document.
    const int totalChars = std::max(0, document.characterCount() - 1);
    applyFormat(0, totalChars, theme.text);

    const QSet<QString>& keywords = keywordsFor(language);
    const QSet<QString>& types = builtInTypes();
    const bool slashComment = usesSlashComment(language);
    const bool hashComment = usesHashComment(language);
    const bool sqlComment = language == PinnedCodeLanguage::Sql;
    bool inBlockComment = false;

    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        const QString text = block.text();
        const int base = block.position();
        const int len = static_cast<int>(text.size());
        int i = 0;

        while (i < len) {
            if (inBlockComment) {
                const int end = static_cast<int>(text.indexOf(QStringLiteral("*/"), i));
                if (end < 0) {
                    applyFormat(base + i, len - i, theme.comment, false, true);
                    i = len;
                } else {
                    applyFormat(base + i, end + 2 - i, theme.comment, false, true);
                    i = end + 2;
                    inBlockComment = false;
                }
                continue;
            }

            const QChar ch = text.at(i);

            // Preprocessor / attribute directives at start of line
            if ((language == PinnedCodeLanguage::Cpp && ch == u'#') ||
                (language == PinnedCodeLanguage::Python && ch == u'@') ||
                (language == PinnedCodeLanguage::Rust && ch == u'#' && i + 1 < len &&
                 text.at(i + 1) == u'[')) {
                int j = i + 1;
                if (language == PinnedCodeLanguage::Rust) {
                    while (j < len && text.at(j) != u']') {
                        ++j;
                    }
                    if (j < len) {
                        ++j;
                    }
                } else {
                    while (j < len && !text.at(j).isSpace() && text.at(j) != u'(') {
                        ++j;
                    }
                }
                applyFormat(base + i, j - i, theme.directive, true);
                i = j;
                continue;
            }

            // Comments
            if (slashComment && ch == u'/' && i + 1 < len && text.at(i + 1) == u'/') {
                applyFormat(base + i, len - i, theme.comment, false, true);
                break;
            }
            if (slashComment && ch == u'/' && i + 1 < len && text.at(i + 1) == u'*') {
                inBlockComment = true;
                const int end = static_cast<int>(text.indexOf(QStringLiteral("*/"), i + 2));
                if (end < 0) {
                    applyFormat(base + i, len - i, theme.comment, false, true);
                    break;
                }
                applyFormat(base + i, end + 2 - i, theme.comment, false, true);
                i = end + 2;
                inBlockComment = false;
                continue;
            }
            if (hashComment && ch == u'#') {
                applyFormat(base + i, len - i, theme.comment, false, true);
                break;
            }
            if (sqlComment && ch == u'-' && i + 1 < len && text.at(i + 1) == u'-') {
                applyFormat(base + i, len - i, theme.comment, false, true);
                break;
            }

            // Strings (single, double, backtick)
            if (ch == u'"' || ch == u'\'' || ch == u'`') {
                const QChar quote = ch;
                int j = i + 1;
                while (j < len) {
                    if (text.at(j) == u'\\' && j + 1 < len) {
                        j += 2;
                        continue;
                    }
                    if (text.at(j) == quote) {
                        ++j;
                        break;
                    }
                    ++j;
                }
                bool isJsonKey = false;
                if (language == PinnedCodeLanguage::Json && quote == u'"') {
                    int k = j;
                    while (k < len && text.at(k).isSpace()) {
                        ++k;
                    }
                    isJsonKey = k < len && text.at(k) == u':';
                }
                applyFormat(base + i, j - i, isJsonKey ? theme.jsonKey : theme.stringLiteral);
                i = j;
                continue;
            }

            // HTML tags
            if (language == PinnedCodeLanguage::Html && ch == u'<') {
                int j = i + 1;
                if (j < len && text.at(j) == u'/') {
                    ++j;
                }
                while (j < len && (text.at(j).isLetterOrNumber() || text.at(j) == u'-' ||
                                   text.at(j) == u'!')) {
                    ++j;
                }
                applyFormat(base + i, j - i, theme.keyword, true);
                i = j;
                continue;
            }

            // Numeric literals
            if (ch.isDigit() && (i == 0 || !isIdentPart(text.at(i - 1)))) {
                int j = i + 1;
                while (j < len &&
                       (text.at(j).isLetterOrNumber() || text.at(j) == u'.' || text.at(j) == u'_')) {
                    ++j;
                }
                applyFormat(base + i, j - i, theme.numberLiteral);
                i = j;
                continue;
            }

            // Identifiers, keywords, built-in types, function calls
            if (isIdentStart(ch)) {
                int j = i + 1;
                while (j < len && isIdentPart(text.at(j))) {
                    ++j;
                }
                const QString word = text.mid(i, j - i);
                const QString lookup =
                    language == PinnedCodeLanguage::Sql ? word.toUpper() : word;
                if (keywords.contains(lookup)) {
                    applyFormat(base + i, j - i, theme.keyword, true);
                } else if (types.contains(word)) {
                    applyFormat(base + i, j - i, theme.typeName);
                } else if (j < len && text.at(j) == u'(') {
                    applyFormat(base + i, j - i, theme.functionName);
                }
                i = j;
                continue;
            }

            ++i;
        }
    }
}

void paintPinnedCodeStickyBackdrop(QPainter& painter, const QRectF& logicalRect,
                                   PinnedCodeLanguage language,
                                   const PinnedCodeStickyTheme& theme) {
    if (!logicalRect.isValid() || logicalRect.isEmpty()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    constexpr qreal kRadius = 10.0;
    QPainterPath cardPath;
    cardPath.addRoundedRect(logicalRect.adjusted(0.5, 0.5, -0.5, -0.5), kRadius, kRadius);
    painter.fillPath(cardPath, theme.background);
    painter.setPen(QPen(theme.border, 1.0));
    painter.drawPath(cardPath);

    // Paint subtle language badge pill in the top-right corner when space permits.
    if (logicalRect.width() >= 96.0 && logicalRect.height() >= 36.0) {
        const QString badge = pinnedCodeLanguageDisplayName(language);
        QFont badgeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        badgeFont.setPixelSize(10);
        badgeFont.setWeight(QFont::DemiBold);
        painter.setFont(badgeFont);
        const QFontMetricsF fm(badgeFont);
        const qreal pillW = fm.horizontalAdvance(badge) + 12.0;
        const qreal pillH = 16.0;
        const QRectF pillRect(logicalRect.right() - pillW - 8.0, logicalRect.top() + 6.0, pillW,
                              pillH);
        painter.setPen(Qt::NoPen);
        painter.setBrush(theme.badgeBackground);
        painter.drawRoundedRect(pillRect, 4.0, 4.0);
        painter.setPen(theme.badgeText);
        painter.drawText(pillRect, Qt::AlignCenter, badge);
    }

    painter.restore();
}

PinnedCodeStickyRendering renderPinnedCodeSticky(const QString& code, PinnedCodeLanguage language,
                                                 bool darkTheme, qreal dpr, int fontSize,
                                                 int maxWidth, int alpha) {
    PinnedCodeStickyRendering result;
    result.language = language;
    if (code.trimmed().isEmpty() || !std::isfinite(dpr) || dpr <= 0.0 || dpr > 16.0) {
        return result;
    }

    const PinnedCodeStickyTheme theme = pinnedCodeStickyTheme(darkTheme, alpha);
    result.document =
        std::shared_ptr<QTextDocument>(new QTextDocument, [](QTextDocument* document) {
            if (document->thread() == QThread::currentThread()) {
                delete document;
            } else {
                document->deleteLater();
            }
        });

    auto& doc = *result.document;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(std::clamp(fontSize, 10, 48));
    doc.setDefaultFont(font);
    QTextOption option = doc.defaultTextOption();
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    doc.setDefaultTextOption(option);
    doc.setDocumentMargin(kStickyPadding);
    doc.setPlainText(code);
    highlightPinnedCodeDocument(doc, language, theme);

    doc.setTextWidth(-1.0);
    const qreal ideal = std::max<qreal>(120.0, doc.idealWidth());
    doc.setTextWidth(std::ceil(std::min<qreal>(ideal, std::max(160, maxWidth))));
    const QSizeF logicalSize = doc.documentLayout()->documentSize();
    const qreal width = std::ceil(std::max<qreal>(120.0, logicalSize.width()));
    const qreal height = std::ceil(std::max<qreal>(44.0, logicalSize.height()));

    const int pixelW = static_cast<int>(std::ceil(width * dpr));
    const int pixelH = static_cast<int>(std::ceil(height * dpr));
    if (pixelW <= 0 || pixelH <= 0 || pixelW > 16384 || pixelH > 16384) {
        return {};
    }
    result.image = QImage(pixelW, pixelH, QImage::Format_ARGB32_Premultiplied);
    if (result.image.isNull()) {
        return {};
    }
    result.image.setDevicePixelRatio(dpr);
    result.image.fill(Qt::transparent);

    QPainter painter(&result.image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    paintPinnedCodeStickyBackdrop(painter, QRectF(0.0, 0.0, width, height), language, theme);
    doc.drawContents(&painter, QRectF(0.0, 0.0, width, height));
    painter.end();
    return result;
}
