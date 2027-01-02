// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/capturehistoryocrindexer.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotsearchservice.h"
#include "snow_shot/storage/capturehistoryocrindex.h"

#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QImage>
#include <QTemporaryDir>
#include <QTimer>

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class FakeOcrPort final : public ScreenshotOcrRecognitionPort {
  public:
    explicit FakeOcrPort(QObject* parent = nullptr) : ScreenshotOcrRecognitionPort(parent) {}

    RequestToken recognize(ScreenshotOcrRequest request, QObject* receiver,
                           Completion completion) override {
        ++requestCount;
        lastPriority = request.priority;
        const RequestToken token = ++m_nextToken;
        QTimer::singleShot(0, receiver, [this, completion = std::move(completion)]() mutable {
            auto presentation = std::make_shared<ScreenshotOcrPresentation>();
            ScreenshotOcrLine line;
            line.text = nextText;
            line.confidence = 0.99;
            line.quad = QPolygonF({QPointF(0, 0), QPointF(100, 0), QPointF(100, 20), QPointF(0, 20)});
            presentation->lines.push_back(std::move(line));
            ScreenshotOcrRecognitionResult result;
            result.presentation = std::move(presentation);
            completion(std::move(result));
        });
        return token;
    }

    void cancel(RequestToken) override {}
    bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
        return true;
    }

    QString nextText;
    int requestCount = 0;
    ScreenshotOcrRequestPriority lastPriority = ScreenshotOcrRequestPriority::Interactive;

  private:
    RequestToken m_nextToken = 0;
};

void testOcrIndexSearchAndPersistence() {
    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temp dir for OCR index must be created");
    const QString indexPath = tempDir.filePath(QStringLiteral("capture_history_ocr_index.json"));

    snow_shot::storage::CaptureHistoryOcrIndex index(indexPath);
    index.upsert(QStringLiteral("rec-1"),
                 QStringLiteral("订单编号 INV-20270101 已付款，收件人：张三"));
    index.upsert(QStringLiteral("rec-2"),
                 QStringLiteral("CMake build error: undefined reference to OnnxRuntimeLibrary"));
    index.upsert(QStringLiteral("rec-3"),
                 QStringLiteral("Snow Shot 离线公式识别支持 LaTeX 导出与表格转 Markdown"));

    require(index.indexedCount() == 3, "index must hold all 3 records");

    // Chinese substring search
    const auto zhHits = index.search(QStringLiteral("订单编号"));
    require(zhHits.size() == 1 && zhHits.first().recordId == QStringLiteral("rec-1"),
            "CJK substring search must match exact Chinese record");

    // Mixed CJK + English case-insensitive multi-keyword AND search
    const auto mixedHits = index.search(QStringLiteral("latex 表格"));
    require(mixedHits.size() == 1 && mixedHits.first().recordId == QStringLiteral("rec-3") &&
                mixedHits.first().snippet.contains(QStringLiteral("LaTeX")),
            "mixed CJK+English multi-keyword AND search must match and return snippet");

    // Partial English token search (including 2-char substring and multi-term AND)
    const auto enHits = index.search(QStringLiteral("onnxruntime cmake"));
    require(enHits.size() == 1 && enHits.first().recordId == QStringLiteral("rec-2"),
            "case-insensitive English multi-term search must match");
    const auto shortEnHits = index.search(QStringLiteral("cm library"));
    require(shortEnHits.size() == 1 && shortEnHits.first().recordId == QStringLiteral("rec-2"),
            "2-char English substring and suffix search must match");

    // Save + reload round-trip
    require(index.save(), "OCR index must persist atomically to disk");
    snow_shot::storage::CaptureHistoryOcrIndex reloaded(indexPath);
    require(reloaded.load() && reloaded.indexedCount() == 3,
            "reloaded OCR index must restore all persisted entries");
    require(reloaded.matchingRecordIds(QStringLiteral("INV-20270101")) ==
                QSet<QString>{QStringLiteral("rec-1")},
            "reloaded index must answer queries identically");

    // Prune deleted history IDs
    const int pruned = reloaded.pruneExcept({QStringLiteral("rec-1"), QStringLiteral("rec-3")});
    require(pruned == 1 && !reloaded.contains(QStringLiteral("rec-2")) &&
                reloaded.indexedCount() == 2,
            "pruneExcept must drop removed history record IDs");
}

void testBackgroundOcrIndexer() {
    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temp dir for indexer must be created");
    snow_shot::storage::CaptureHistoryOcrIndex index(
        tempDir.filePath(QStringLiteral("indexer_test.json")));
    index.upsert(QStringLiteral("existing"), QStringLiteral("already indexed"));

    FakeOcrPort port;
    port.nextText = QStringLiteral("项目会议纪要 Q1 Milestone");

    snow_shot::presentation::CaptureHistoryOcrIndexer indexer(
        &index, &port, [](const snow_shot::storage::CaptureHistoryRecord&) {
            QImage img(64, 32, QImage::Format_RGB32);
            img.fill(Qt::white);
            return img;
        });

    QString indexedId;
    QString indexedText;
    QObject::connect(&indexer, &snow_shot::presentation::CaptureHistoryOcrIndexer::recordIndexed,
                     &indexer, [&](const QString& id, const QString& text) {
                         indexedId = id;
                         indexedText = text;
                     });

    snow_shot::storage::CaptureHistoryRecord r1;
    r1.id = QStringLiteral("existing");
    snow_shot::storage::CaptureHistoryRecord r2;
    r2.id = QStringLiteral("new-rec");
    indexer.enqueueRecords({r1, r2});

    // Pump event loop until background timer + fake OCR completion run.
    for (int i = 0; i < 40 && indexedId.isEmpty(); ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
        if (indexedId.isEmpty()) {
            QEventLoop loop;
            QTimer::singleShot(25, &loop, &QEventLoop::quit);
            loop.exec();
        }
    }

    require(port.requestCount == 1, "indexer must skip already-indexed records and OCR new ones");
    require(port.lastPriority == ScreenshotOcrRequestPriority::Prefetch,
            "background history indexing must run at low Prefetch priority");
    require(indexedId == QStringLiteral("new-rec") &&
                indexedText == QStringLiteral("项目会议纪要 Q1 Milestone"),
            "indexer must emit recordIndexed with recognized text");
    require(index.matchingRecordIds(QStringLiteral("会议纪要")).contains(QStringLiteral("new-rec")),
            "newly indexed screenshot must become immediately searchable");
}

void testAggregatedTextAndReverseImageSearch() {
    using snow_shot::presentation::ReverseImageSearchEngine;
    using snow_shot::presentation::ScreenshotSearchService;

    const QUrl googleUrl =
        ScreenshotSearchService::buildTextSearchUrlById(QStringLiteral("google"),
                                                        QStringLiteral("C++ 模板 & LaTeX"));
    require(googleUrl.isValid() &&
                googleUrl.toString().startsWith(QStringLiteral("https://www.google.com/search?q=")) &&
                googleUrl.toString().contains(QStringLiteral("%2B%2B")),
            "text search URL must percent-encode reserved characters properly");

    const QUrl customUrl = ScreenshotSearchService::buildTextSearchUrl(
        QStringLiteral("https://example.org/dict?w={query}"), QStringLiteral("quantum"));
    require(customUrl.toString() == QStringLiteral("https://example.org/dict?w=quantum"),
            "custom {query} placeholder must be supported");

    QList<QUrl> openedUrls;
    const int count = ScreenshotSearchService::searchTextAggregated(
        QStringLiteral("Snow Shot"), {}, [&](const QUrl& url) {
            openedUrls.push_back(url);
            return true;
        });
    require(count == ScreenshotSearchService::defaultAggregatedEngineIds().size() && count >= 3 &&
                openedUrls.size() == count,
            "aggregated text search must launch all default search/dictionary engines");

    // Reverse image search with public URL
    const QUrl lensDirect = ScreenshotSearchService::buildReverseImageSearchUrl(
        ReverseImageSearchEngine::GoogleLens, QStringLiteral("https://cdn.example.com/a.png"));
    require(lensDirect.toString().contains(QStringLiteral("lens.google.com/uploadbyurl?url=")),
            "Google Lens direct URL must encode public image URL");

    // Reverse image search portal fallback with local QImage
    QImage sample(32, 32, QImage::Format_RGB32);
    sample.fill(Qt::blue);
    snow_shot::presentation::ReverseImageSearchOutcome outcome;
    ScreenshotSearchService::reverseImageSearch(
        sample, ReverseImageSearchEngine::GoogleLens, nullptr,
        [&](snow_shot::presentation::ReverseImageSearchOutcome result) { outcome = result; },
        [&](const QUrl&) { return true; });
    require(outcome.succeeded && outcome.copiedToClipboard &&
                outcome.openedUrl.toString() == QStringLiteral("https://lens.google.com/"),
            "portal reverse image search must copy screenshot to clipboard and open portal URL");
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        testOcrIndexSearchAndPersistence();
        testBackgroundOcrIndexer();
        testAggregatedTextAndReverseImageSearch();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
