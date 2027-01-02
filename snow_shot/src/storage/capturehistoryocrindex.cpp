// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/capturehistoryocrindex.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <mutex>
#include <utility>

namespace snow_shot::storage {
namespace {

constexpr int kOcrIndexSchemaVersion = 1;

bool isCjkCodePoint(char32_t cp) {
    return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
           (cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0xAC00 && cp <= 0xD7AF) ||
           (cp >= 0xF900 && cp <= 0xFAFF);
}

QStringList splitQueryTerms(const QString& normalizedQuery) {
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    return normalizedQuery.split(whitespace, Qt::SkipEmptyParts);
}

} // namespace

CaptureHistoryOcrIndex::CaptureHistoryOcrIndex(QString indexFilePath)
    : m_filePath(std::move(indexFilePath)) {}

void CaptureHistoryOcrIndex::setFilePath(QString indexFilePath) {
    std::unique_lock lock(m_mutex);
    m_filePath = std::move(indexFilePath);
}

QString CaptureHistoryOcrIndex::filePath() const {
    std::shared_lock lock(m_mutex);
    return m_filePath;
}

QString CaptureHistoryOcrIndex::normalizeText(const QString& text) {
    QString normalized = text.normalized(QString::NormalizationForm_KC).toCaseFolded();
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    normalized.replace(whitespace, QStringLiteral(" "));
    return normalized.trimmed();
}

QSet<QString> CaptureHistoryOcrIndex::tokenize(const QString& normalized) {
    QSet<QString> tokens;
    if (normalized.isEmpty()) {
        return tokens;
    }

    QString currentWord;
    QString cjkRun;
    const auto flushWord = [&]() {
        if (currentWord.size() >= 2) {
            // Index all 2-grams and 3-grams so any English/identifier substring of length >= 2
            // narrows candidates without falsely rejecting partial words (e.g. "onnxruntime"
            // inside "onnxruntimelibrary"). Length-1 Latin terms leave candidate narrowing to
            // other terms or fall back to exact substring evaluation.
            for (qsizetype i = 0; i + 2 <= currentWord.size(); ++i) {
                tokens.insert(currentWord.mid(i, 2));
            }
            for (qsizetype i = 0; i + 3 <= currentWord.size(); ++i) {
                tokens.insert(currentWord.mid(i, 3));
            }
        }
        currentWord.clear();
    };
    const auto flushCjk = [&]() {
        for (qsizetype i = 0; i < cjkRun.size(); ++i) {
            tokens.insert(cjkRun.mid(i, 1));
            if (i + 1 < cjkRun.size()) {
                tokens.insert(cjkRun.mid(i, 2));
            }
        }
        cjkRun.clear();
    };

    for (const QChar ch : normalized) {
        const char32_t cp = ch.unicode();
        if (isCjkCodePoint(cp)) {
            flushWord();
            cjkRun.append(ch);
        } else if (ch.isLetterOrNumber() || ch == u'_' || ch == u'-') {
            flushCjk();
            currentWord.append(ch);
        } else {
            flushWord();
            flushCjk();
        }
    }
    flushWord();
    flushCjk();
    return tokens;
}

void CaptureHistoryOcrIndex::indexEntryLocked(const QString& recordId, const QString& text) {
    unindexEntryLocked(recordId);
    Entry entry;
    entry.rawText = text;
    entry.normalizedText = normalizeText(text);
    entry.tokens = tokenize(entry.normalizedText);
    for (const QString& token : std::as_const(entry.tokens)) {
        m_invertedIndex[token].insert(recordId);
    }
    m_entries.insert(recordId, std::move(entry));
}

void CaptureHistoryOcrIndex::unindexEntryLocked(const QString& recordId) {
    const auto it = m_entries.find(recordId);
    if (it == m_entries.end()) {
        return;
    }
    for (const QString& token : std::as_const(it->tokens)) {
        auto posting = m_invertedIndex.find(token);
        if (posting != m_invertedIndex.end()) {
            posting->remove(recordId);
            if (posting->isEmpty()) {
                m_invertedIndex.erase(posting);
            }
        }
    }
    m_entries.erase(it);
}

bool CaptureHistoryOcrIndex::load() {
    std::unique_lock lock(m_mutex);
    if (m_filePath.trimmed().isEmpty()) {
        return false;
    }
    QFile file(m_filePath);
    if (!file.exists()) {
        m_entries.clear();
        m_invertedIndex.clear();
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("version")).toInt() != kOcrIndexSchemaVersion) {
        return false;
    }
    m_entries.clear();
    m_invertedIndex.clear();
    const QJsonObject entriesObj = root.value(QStringLiteral("entries")).toObject();
    for (auto it = entriesObj.cbegin(); it != entriesObj.cend(); ++it) {
        if (!it.key().isEmpty() && it.value().isString()) {
            indexEntryLocked(it.key(), it.value().toString());
        }
    }
    return true;
}

bool CaptureHistoryOcrIndex::save() const {
    QByteArray payload;
    QString targetPath;
    {
        std::shared_lock lock(m_mutex);
        targetPath = m_filePath;
        if (targetPath.trimmed().isEmpty()) {
            return false;
        }
        QJsonObject entriesObj;
        for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
            entriesObj.insert(it.key(), it->rawText);
        }
        QJsonObject root;
        root.insert(QStringLiteral("version"), kOcrIndexSchemaVersion);
        root.insert(QStringLiteral("entries"), entriesObj);
        payload = QJsonDocument(root).toJson(QJsonDocument::Compact);
    }

    const QFileInfo info(targetPath);
    if (!QDir().mkpath(info.absolutePath())) {
        return false;
    }
    QSaveFile file(targetPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

void CaptureHistoryOcrIndex::upsert(const QString& recordId, const QString& text) {
    if (recordId.trimmed().isEmpty()) {
        return;
    }
    std::unique_lock lock(m_mutex);
    indexEntryLocked(recordId, text);
}

bool CaptureHistoryOcrIndex::remove(const QString& recordId) {
    std::unique_lock lock(m_mutex);
    if (!m_entries.contains(recordId)) {
        return false;
    }
    unindexEntryLocked(recordId);
    return true;
}

int CaptureHistoryOcrIndex::pruneExcept(const QSet<QString>& validIds) {
    std::unique_lock lock(m_mutex);
    QStringList obsolete;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
        if (!validIds.contains(it.key())) {
            obsolete.push_back(it.key());
        }
    }
    for (const QString& id : obsolete) {
        unindexEntryLocked(id);
    }
    return static_cast<int>(obsolete.size());
}

void CaptureHistoryOcrIndex::clear() {
    std::unique_lock lock(m_mutex);
    m_entries.clear();
    m_invertedIndex.clear();
}

bool CaptureHistoryOcrIndex::contains(const QString& recordId) const {
    std::shared_lock lock(m_mutex);
    return m_entries.contains(recordId);
}

QString CaptureHistoryOcrIndex::textFor(const QString& recordId) const {
    std::shared_lock lock(m_mutex);
    const auto it = m_entries.constFind(recordId);
    return it == m_entries.cend() ? QString{} : it->rawText;
}

int CaptureHistoryOcrIndex::indexedCount() const {
    std::shared_lock lock(m_mutex);
    return static_cast<int>(m_entries.size());
}

QVector<CaptureHistoryOcrSearchHit> CaptureHistoryOcrIndex::search(const QString& query) const {
    const QString normalizedQuery = normalizeText(query);
    if (normalizedQuery.isEmpty()) {
        return {};
    }
    const QStringList terms = splitQueryTerms(normalizedQuery);
    if (terms.isEmpty()) {
        return {};
    }

    std::shared_lock lock(m_mutex);
    if (m_entries.isEmpty()) {
        return {};
    }

    // Narrow candidate set using inverted index postings for all query tokens.
    QSet<QString> candidates;
    bool initialized = false;
    for (const QString& term : terms) {
        const QSet<QString> termTokens = tokenize(term);
        for (const QString& token : termTokens) {
            const auto posting = m_invertedIndex.constFind(token);
            if (posting == m_invertedIndex.cend()) {
                return {};
            }
            if (!initialized) {
                candidates = *posting;
                initialized = true;
            } else {
                candidates.intersect(*posting);
            }
            if (candidates.isEmpty()) {
                return {};
            }
        }
    }

    QVector<CaptureHistoryOcrSearchHit> hits;
    const auto evaluateCandidate = [&](const QString& id, const Entry& entry) {
        int score = 0;
        for (const QString& term : terms) {
            qsizetype pos = entry.normalizedText.indexOf(term);
            if (pos < 0) {
                return;
            }
            int occurrences = 0;
            while (pos >= 0 && occurrences < 10) {
                ++occurrences;
                pos = entry.normalizedText.indexOf(term, pos + term.size());
            }
            score += 10 + occurrences * 2;
        }
        if (terms.size() > 1 && entry.normalizedText.contains(normalizedQuery)) {
            score += 20;
        }
        hits.push_back({id, extractSnippet(entry.rawText, query), score});
    };

    if (initialized) {
        hits.reserve(candidates.size());
        for (const QString& id : candidates) {
            if (const auto it = m_entries.constFind(id); it != m_entries.cend()) {
                evaluateCandidate(id, *it);
            }
        }
    } else {
        for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
            evaluateCandidate(it.key(), *it);
        }
    }

    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.recordId < b.recordId;
    });
    return hits;
}

QSet<QString> CaptureHistoryOcrIndex::matchingRecordIds(const QString& query) const {
    QSet<QString> ids;
    const auto hits = search(query);
    ids.reserve(hits.size());
    for (const auto& hit : hits) {
        ids.insert(hit.recordId);
    }
    return ids;
}

QString CaptureHistoryOcrIndex::extractSnippet(const QString& text, const QString& query,
                                               int maxLength) {
    QString clean = text;
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    clean.replace(whitespace, QStringLiteral(" "));
    clean = clean.trimmed();
    if (clean.isEmpty()) {
        return {};
    }
    const int limit = std::max(24, maxLength);
    if (clean.size() <= limit) {
        return clean;
    }

    const QStringList terms = splitQueryTerms(normalizeText(query));
    qsizetype matchPos = -1;
    const QString lowered = clean.toCaseFolded();
    for (const QString& term : terms) {
        const qsizetype pos = lowered.indexOf(term);
        if (pos >= 0 && (matchPos < 0 || pos < matchPos)) {
            matchPos = pos;
        }
    }
    if (matchPos < 0) {
        matchPos = 0;
    }

    const qsizetype contextBefore = std::max<qsizetype>(16, limit / 3);
    const qsizetype start = std::max<qsizetype>(0, matchPos - contextBefore);
    const qsizetype length = std::min<qsizetype>(limit, clean.size() - start);
    QString snippet = clean.mid(start, length).trimmed();
    if (start > 0) {
        snippet.prepend(QStringLiteral("…"));
    }
    if (start + length < clean.size()) {
        snippet.append(QStringLiteral("…"));
    }
    return snippet;
}

} // namespace snow_shot::storage
