// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSEARCHSERVICE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSEARCHSERVICE_H

#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include <functional>

namespace snow_shot::presentation {

struct TextSearchEngine {
    QString id;
    QString displayName;
    QString urlTemplate;
    bool inDefaultAggregate = false;

    [[nodiscard]] bool operator==(const TextSearchEngine&) const = default;
};

enum class ReverseImageSearchEngine {
    GoogleLens,
    BaiduImage,
    BingVisual,
    YandexImages,
};

struct ReverseImageSearchOutcome {
    bool succeeded = false;
    QUrl openedUrl;
    bool copiedToClipboard = false;
    QString error;
};

class ScreenshotSearchService final : public QObject {
    Q_OBJECT

  public:
    using UrlOpener = std::function<bool(const QUrl&)>;
    using ReverseSearchCallback = std::function<void(ReverseImageSearchOutcome)>;

    explicit ScreenshotSearchService(QObject* parent = nullptr);

    [[nodiscard]] static QVector<TextSearchEngine> builtInTextSearchEngines();
    [[nodiscard]] static QStringList defaultAggregatedEngineIds();

    // Builds an RFC-3986 percent-encoded search URL from a template containing "%s" or "{query}".
    [[nodiscard]] static QUrl buildTextSearchUrl(const QString& urlTemplate, const QString& query);
    [[nodiscard]] static QUrl buildTextSearchUrlById(const QString& engineId, const QString& query);

    // Opens a single search engine or dictionary for the selected text.
    [[nodiscard]] static bool searchText(const QString& query, const QString& engineId,
                                         const UrlOpener& opener = {});

    // Opens multiple search/dictionary engines simultaneously (aggregated search).
    [[nodiscard]] static int searchTextAggregated(const QString& query,
                                                  const QStringList& engineIds = {},
                                                  const UrlOpener& opener = {});

    // Builds a reverse image search URL from an optional public image URL (or portal URL when
    // empty).
    [[nodiscard]] static QUrl buildReverseImageSearchUrl(ReverseImageSearchEngine engine,
                                                         const QString& publicImageUrl = {});
    [[nodiscard]] static QString reverseImageSearchEngineName(ReverseImageSearchEngine engine);

    // Launches reverse image search:
    // - For BaiduImage: uploads the PNG directly to Baidu Graph to open the exact match results
    //   URL, automatically falling back to clipboard copy + portal URL on network failure.
    // - For GoogleLens / BingVisual / YandexImages: copies image to clipboard for instant paste
    //   and opens the visual search portal (or direct URL search when publicImageUrl is provided).
    static void reverseImageSearch(const QImage& image, ReverseImageSearchEngine engine,
                                   QObject* context = nullptr,
                                   ReverseSearchCallback callback = {},
                                   const UrlOpener& opener = {},
                                   const QString& publicImageUrl = {});
};

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSEARCHSERVICE_H
