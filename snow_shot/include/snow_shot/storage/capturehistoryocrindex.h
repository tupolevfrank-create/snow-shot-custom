// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_STORAGE_CAPTUREHISTORYOCRINDEX_H
#define SNOW_SHOT_STORAGE_CAPTUREHISTORYOCRINDEX_H

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

#include <shared_mutex>

namespace snow_shot::storage {

struct CaptureHistoryOcrSearchHit {
    QString recordId;
    QString snippet;
    int score = 0;

    [[nodiscard]] bool operator==(const CaptureHistoryOcrSearchHit&) const = default;
};

// Thread-safe persistent full-text OCR index for screenshot history entries.
// Supports case-insensitive English/Latin token search and CJK character/bigram
// substring search with multi-keyword AND semantics and context snippet extraction.
class CaptureHistoryOcrIndex final {
  public:
    CaptureHistoryOcrIndex() = default;
    explicit CaptureHistoryOcrIndex(QString indexFilePath);

    void setFilePath(QString indexFilePath);
    [[nodiscard]] QString filePath() const;

    bool load();
    bool save() const;

    void upsert(const QString& recordId, const QString& text);
    bool remove(const QString& recordId);
    int pruneExcept(const QSet<QString>& validIds);
    void clear();

    [[nodiscard]] bool contains(const QString& recordId) const;
    [[nodiscard]] QString textFor(const QString& recordId) const;
    [[nodiscard]] int indexedCount() const;

    [[nodiscard]] QVector<CaptureHistoryOcrSearchHit> search(const QString& query) const;
    [[nodiscard]] QSet<QString> matchingRecordIds(const QString& query) const;
    [[nodiscard]] static QString extractSnippet(const QString& text, const QString& query,
                                                int maxLength = 96);

  private:
    struct Entry {
        QString rawText;
        QString normalizedText;
        QSet<QString> tokens;
    };

    void indexEntryLocked(const QString& recordId, const QString& text);
    void unindexEntryLocked(const QString& recordId);
    [[nodiscard]] static QString normalizeText(const QString& text);
    [[nodiscard]] static QSet<QString> tokenize(const QString& normalized);

    mutable std::shared_mutex m_mutex;
    QString m_filePath;
    QHash<QString, Entry> m_entries;
    QHash<QString, QSet<QString>> m_invertedIndex;
};

} // namespace snow_shot::storage

#endif // SNOW_SHOT_STORAGE_CAPTUREHISTORYOCRINDEX_H
