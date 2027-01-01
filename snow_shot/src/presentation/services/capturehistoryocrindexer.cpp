// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/capturehistoryocrindexer.h"

#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/storage/capturehistoryocrindex.h"

#include <QSet>
#include <utility>

namespace snow_shot::presentation {

CaptureHistoryOcrIndexer::CaptureHistoryOcrIndexer(storage::CaptureHistoryOcrIndex* index,
                                                   ScreenshotOcrRecognitionPort* ocrPort,
                                                   ImageLoader imageLoader, QObject* parent)
    : QObject(parent), m_index(index), m_ocrPort(ocrPort), m_imageLoader(std::move(imageLoader)) {
    m_pumpTimer.setSingleShot(true);
    m_pumpTimer.setInterval(250);
    connect(&m_pumpTimer, &QTimer::timeout, this, &CaptureHistoryOcrIndexer::pumpNext);
}

CaptureHistoryOcrIndexer::~CaptureHistoryOcrIndexer() {
    cancelAll();
    if (m_index != nullptr && m_dirtyWrites > 0) {
        static_cast<void>(m_index->save());
        m_dirtyWrites = 0;
    }
}

void CaptureHistoryOcrIndexer::setOcrPort(ScreenshotOcrRecognitionPort* ocrPort) {
    if (m_ocrPort == ocrPort) {
        return;
    }
    if (m_ocrPort != nullptr && m_activeToken != 0) {
        m_ocrPort->cancel(m_activeToken);
        m_activeToken = 0;
        m_activeRecordId.clear();
    }
    m_ocrPort = ocrPort;
    if (m_ocrPort != nullptr && !m_queue.empty() && !m_pumpTimer.isActive()) {
        m_pumpTimer.start();
    }
}

void CaptureHistoryOcrIndexer::enqueueRecords(
    const QVector<storage::CaptureHistoryRecord>& records) {
    if (m_index == nullptr) {
        return;
    }
    QSet<QString> validIds;
    validIds.reserve(records.size());
    for (const auto& record : records) {
        validIds.insert(record.id);
    }
    if (m_index->pruneExcept(validIds) > 0) {
        ++m_dirtyWrites;
    }

    for (const auto& record : records) {
        if (record.id.isEmpty() || m_index->contains(record.id) ||
            m_queuedIds.contains(record.id) || record.id == m_activeRecordId) {
            continue;
        }
        m_queuedIds.insert(record.id);
        m_queue.push_back(record);
    }
    emit progressChanged(m_index->indexedCount(), pendingCount());
    if (m_activeToken == 0 && !m_queue.empty() && m_ocrPort != nullptr && !m_pumpTimer.isActive()) {
        m_pumpTimer.start();
    } else if (m_dirtyWrites > 0 && m_queue.empty() && m_activeToken == 0) {
        static_cast<void>(m_index->save());
        m_dirtyWrites = 0;
    }
}

void CaptureHistoryOcrIndexer::cancelAll() {
    m_pumpTimer.stop();
    m_queue.clear();
    m_queuedIds.clear();
    if (m_ocrPort != nullptr && m_activeToken != 0) {
        m_ocrPort->cancel(m_activeToken);
    }
    m_activeToken = 0;
    m_activeRecordId.clear();
}

void CaptureHistoryOcrIndexer::pumpNext() {
    if (m_index == nullptr || m_ocrPort == nullptr || m_activeToken != 0) {
        return;
    }
    while (!m_queue.empty()) {
        const auto record = std::move(m_queue.front());
        m_queue.pop_front();
        m_queuedIds.remove(record.id);

        if (m_index->contains(record.id) || !m_imageLoader) {
            continue;
        }
        const QImage image = m_imageLoader(record);
        if (image.isNull() || !screenshotOcrImageWithinPixelLimit(image.size())) {
            // Mark empty so unindexable images are not retried indefinitely.
            m_index->upsert(record.id, {});
            ++m_dirtyWrites;
            continue;
        }

        m_activeRecordId = record.id;
        ScreenshotOcrRequest request;
        request.image = image;
        request.canvasRect = QRectF(0.0, 0.0, image.width(), image.height());
        request.priority = ScreenshotOcrRequestPriority::Prefetch;
        request.rendering = ScreenshotOcrRendering::None;

        const QPointer<CaptureHistoryOcrIndexer> guard(this);
        const QString recordId = record.id;
        const auto token = m_ocrPort->recognize(
            std::move(request), this,
            [this, guard, recordId](ScreenshotOcrRecognitionResult result) {
                if (!guard) {
                    return;
                }
                if (m_activeRecordId == recordId) {
                    m_activeToken = 0;
                    m_activeRecordId.clear();
                }
                if (m_index != nullptr && result.error.isEmpty()) {
                    QString text;
                    if (result.presentation != nullptr) {
                        QStringList lines;
                        lines.reserve(result.presentation->lines.size());
                        for (const auto& line : result.presentation->lines) {
                            lines.push_back(line.text);
                        }
                        text = lines.join(QLatin1Char('\n'));
                    }
                    m_index->upsert(recordId, text);
                    ++m_dirtyWrites;
                    if (m_dirtyWrites >= 5 || m_queue.empty()) {
                        static_cast<void>(m_index->save());
                        m_dirtyWrites = 0;
                    }
                    emit recordIndexed(recordId, text);
                }
                emit progressChanged(m_index != nullptr ? m_index->indexedCount() : 0,
                                     pendingCount());
                if (!m_queue.empty()) {
                    m_pumpTimer.start();
                }
            });
        if (token != 0) {
            m_activeToken = token;
            return;
        }
        m_activeRecordId.clear();
    }

    if (m_dirtyWrites > 0) {
        static_cast<void>(m_index->save());
        m_dirtyWrites = 0;
    }
    emit progressChanged(m_index->indexedCount(), 0);
}

} // namespace snow_shot::presentation
