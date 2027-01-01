// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_CAPTUREHISTORYOCRINDEXER_H
#define SNOW_SHOT_PRESENTATION_CAPTUREHISTORYOCRINDEXER_H

#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/storage/capturehistorytypes.h"

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

#include <deque>
#include <functional>

namespace snow_shot::storage {
class CaptureHistoryOcrIndex;
}

namespace snow_shot::presentation {

// Background low-priority OCR indexer for screenshot history records.
// Processes one unindexed screenshot at a time using ScreenshotOcrRequestPriority::Prefetch
// so foreground screenshots and UI remain responsive.
class CaptureHistoryOcrIndexer final : public QObject {
    Q_OBJECT

  public:
    using ImageLoader = std::function<QImage(const storage::CaptureHistoryRecord&)>;

    explicit CaptureHistoryOcrIndexer(storage::CaptureHistoryOcrIndex* index,
                                      ScreenshotOcrRecognitionPort* ocrPort,
                                      ImageLoader imageLoader, QObject* parent = nullptr);
    ~CaptureHistoryOcrIndexer() override;

    void setOcrPort(ScreenshotOcrRecognitionPort* ocrPort);
    void enqueueRecords(const QVector<storage::CaptureHistoryRecord>& records);
    void cancelAll();

    [[nodiscard]] bool busy() const {
        return m_activeToken != 0 || !m_queue.empty();
    }
    [[nodiscard]] int pendingCount() const {
        return static_cast<int>(m_queue.size()) + (m_activeToken != 0 ? 1 : 0);
    }

  signals:
    void recordIndexed(const QString& recordId, const QString& text);
    void progressChanged(int indexedCount, int pendingCount);

  private:
    void pumpNext();

    storage::CaptureHistoryOcrIndex* m_index = nullptr;
    QPointer<ScreenshotOcrRecognitionPort> m_ocrPort;
    ImageLoader m_imageLoader;
    std::deque<storage::CaptureHistoryRecord> m_queue;
    QSet<QString> m_queuedIds;
    ScreenshotOcrRecognitionPort::RequestToken m_activeToken = 0;
    QString m_activeRecordId;
    QTimer m_pumpTimer;
    int m_dirtyWrites = 0;
};

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_CAPTUREHISTORYOCRINDEXER_H
