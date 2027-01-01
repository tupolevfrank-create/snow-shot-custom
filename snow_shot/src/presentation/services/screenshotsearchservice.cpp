// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotsearchservice.h"

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QHttpMultiPart>
#include <QHttpPart>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QThread>

#include <utility>

namespace snow_shot::presentation {
namespace {

bool openWithFallback(const QUrl& url, const ScreenshotSearchService::UrlOpener& opener) {
    if (!url.isValid() || url.isEmpty()) {
        return false;
    }
    return opener ? opener(url) : QDesktopServices::openUrl(url);
}

QNetworkAccessManager* sharedSearchNetworkManager() {
    auto* app = QCoreApplication::instance();
    if (app == nullptr || QThread::currentThread() != app->thread()) {
        return nullptr;
    }
    const QString name = QStringLiteral("snow-shot-search-network-manager");
    auto* manager = app->findChild<QNetworkAccessManager*>(name, Qt::FindDirectChildrenOnly);
    if (manager == nullptr) {
        manager = new QNetworkAccessManager(app);
        manager->setObjectName(name);
    }
    return manager;
}

bool copyImageForPortalPaste(const QImage& image) {
    if (image.isNull()) {
        return false;
    }
    if (auto* clipboard = QApplication::clipboard()) {
        clipboard->setImage(image);
        return true;
    }
    return false;
}

} // namespace

ScreenshotSearchService::ScreenshotSearchService(QObject* parent) : QObject(parent) {}

QVector<TextSearchEngine> ScreenshotSearchService::builtInTextSearchEngines() {
    return {
        {QStringLiteral("google"),
         QCoreApplication::translate("ScreenshotSearchService", "Google"),
         QStringLiteral("https://www.google.com/search?q=%s"), true},
        {QStringLiteral("baidu"),
         QCoreApplication::translate("ScreenshotSearchService", "Baidu"),
         QStringLiteral("https://www.baidu.com/s?wd=%s"), true},
        {QStringLiteral("bing"),
         QCoreApplication::translate("ScreenshotSearchService", "Bing"),
         QStringLiteral("https://www.bing.com/search?q=%s"), false},
        {QStringLiteral("youdao"),
         QCoreApplication::translate("ScreenshotSearchService", "Youdao Dictionary"),
         QStringLiteral("https://dict.youdao.com/result?word=%s&lang=en"), true},
        {QStringLiteral("cambridge"),
         QCoreApplication::translate("ScreenshotSearchService", "Cambridge Dictionary"),
         QStringLiteral(
             "https://dictionary.cambridge.org/search/direct/?datasetsearch=english-chinese-simplified&q=%s"),
         false},
        {QStringLiteral("github"),
         QCoreApplication::translate("ScreenshotSearchService", "GitHub"),
         QStringLiteral("https://github.com/search?q=%s"), false},
        {QStringLiteral("wikipedia"),
         QCoreApplication::translate("ScreenshotSearchService", "Wikipedia"),
         QStringLiteral("https://zh.wikipedia.org/w/index.php?search=%s"), false},
    };
}

QStringList ScreenshotSearchService::defaultAggregatedEngineIds() {
    QStringList ids;
    for (const auto& engine : builtInTextSearchEngines()) {
        if (engine.inDefaultAggregate) {
            ids.push_back(engine.id);
        }
    }
    return ids;
}

QUrl ScreenshotSearchService::buildTextSearchUrl(const QString& urlTemplate, const QString& query) {
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty() || urlTemplate.trimmed().isEmpty()) {
        return {};
    }
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(trimmed));
    QString resolved = urlTemplate;
    if (resolved.contains(QStringLiteral("%s"))) {
        resolved.replace(QStringLiteral("%s"), encoded);
    } else if (resolved.contains(QStringLiteral("{query}"))) {
        resolved.replace(QStringLiteral("{query}"), encoded);
    } else {
        resolved += encoded;
    }
    const QUrl url(resolved, QUrl::StrictMode);
    if (!url.isValid() ||
        (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http"))) {
        return {};
    }
    return url;
}

QUrl ScreenshotSearchService::buildTextSearchUrlById(const QString& engineId,
                                                     const QString& query) {
    for (const auto& engine : builtInTextSearchEngines()) {
        if (engine.id == engineId) {
            return buildTextSearchUrl(engine.urlTemplate, query);
        }
    }
    return {};
}

bool ScreenshotSearchService::searchText(const QString& query, const QString& engineId,
                                         const UrlOpener& opener) {
    const QUrl url = buildTextSearchUrlById(engineId, query);
    return openWithFallback(url, opener);
}

int ScreenshotSearchService::searchTextAggregated(const QString& query,
                                                  const QStringList& engineIds,
                                                  const UrlOpener& opener) {
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty()) {
        return 0;
    }
    const QStringList targets = engineIds.isEmpty() ? defaultAggregatedEngineIds() : engineIds;
    int opened = 0;
    for (const QString& id : targets) {
        if (searchText(trimmed, id, opener)) {
            ++opened;
        }
    }
    return opened;
}

QUrl ScreenshotSearchService::buildReverseImageSearchUrl(ReverseImageSearchEngine engine,
                                                         const QString& publicImageUrl) {
    const QString trimmedUrl = publicImageUrl.trimmed();
    const QString encoded =
        trimmedUrl.isEmpty() ? QString{} : QString::fromLatin1(QUrl::toPercentEncoding(trimmedUrl));
    switch (engine) {
    case ReverseImageSearchEngine::GoogleLens:
        return encoded.isEmpty()
                   ? QUrl(QStringLiteral("https://lens.google.com/"))
                   : QUrl(QStringLiteral("https://lens.google.com/uploadbyurl?url=") + encoded);
    case ReverseImageSearchEngine::BaiduImage:
        return encoded.isEmpty()
                   ? QUrl(QStringLiteral("https://graph.baidu.com/pcpage/index?tpl_from=pc"))
                   : QUrl(QStringLiteral(
                              "https://graph.baidu.com/details?isfromtusoupc=1&tn=pc&carousel=0&image=") +
                          encoded);
    case ReverseImageSearchEngine::BingVisual:
        return encoded.isEmpty()
                   ? QUrl(QStringLiteral("https://www.bing.com/visualsearch"))
                   : QUrl(QStringLiteral(
                              "https://www.bing.com/images/search?view=detailv2&iss=sbi&q=imgurl:") +
                          encoded);
    case ReverseImageSearchEngine::YandexImages:
        return encoded.isEmpty()
                   ? QUrl(QStringLiteral("https://yandex.com/images/search?rpt=imageview"))
                   : QUrl(QStringLiteral("https://yandex.com/images/search?rpt=imageview&url=") +
                          encoded);
    }
    return {};
}

QString ScreenshotSearchService::reverseImageSearchEngineName(ReverseImageSearchEngine engine) {
    switch (engine) {
    case ReverseImageSearchEngine::GoogleLens:
        return QCoreApplication::translate("ScreenshotSearchService", "Google Lens");
    case ReverseImageSearchEngine::BaiduImage:
        return QCoreApplication::translate("ScreenshotSearchService", "Baidu Image Search");
    case ReverseImageSearchEngine::BingVisual:
        return QCoreApplication::translate("ScreenshotSearchService", "Bing Visual Search");
    case ReverseImageSearchEngine::YandexImages:
        return QCoreApplication::translate("ScreenshotSearchService", "Yandex Images");
    }
    return {};
}

void ScreenshotSearchService::reverseImageSearch(const QImage& image,
                                                 ReverseImageSearchEngine engine, QObject* context,
                                                 ReverseSearchCallback callback,
                                                 const UrlOpener& opener,
                                                 const QString& publicImageUrl) {
    const auto finish = [&](ReverseImageSearchOutcome outcome) {
        if (callback) {
            callback(std::move(outcome));
        }
    };

    if (!publicImageUrl.trimmed().isEmpty()) {
        const QUrl directUrl = buildReverseImageSearchUrl(engine, publicImageUrl);
        const bool ok = openWithFallback(directUrl, opener);
        finish({ok, directUrl, false,
                ok ? QString{}
                   : QCoreApplication::translate("ScreenshotSearchService",
                                                 "Unable to open browser for image search")});
        return;
    }

    if (image.isNull()) {
        finish({false, {}, false,
                QCoreApplication::translate("ScreenshotSearchService",
                                            "No screenshot image is available for image search")});
        return;
    }

    // Baidu Graph accepts direct multipart upload and returns a live visual search URL.
    if (engine == ReverseImageSearchEngine::BaiduImage) {
        QByteArray pngBytes;
        QBuffer buffer(&pngBytes);
        buffer.open(QIODevice::WriteOnly);
        const bool encodedOk = image.save(&buffer, "PNG");
        auto* manager = sharedSearchNetworkManager();
        if (encodedOk && !pngBytes.isEmpty() && manager != nullptr) {
            auto* multiPart = new QHttpMultiPart(QHttpMultiPart::FormDataType);
            QHttpPart imagePart;
            imagePart.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("image/png"));
            imagePart.setHeader(
                QNetworkRequest::ContentDispositionHeader,
                QStringLiteral("form-data; name=\"image\"; filename=\"screenshot.png\""));
            imagePart.setBody(pngBytes);
            multiPart->append(imagePart);

            QNetworkRequest request(
                QUrl(QStringLiteral("https://graph.baidu.com/upload?from=pc")));
            request.setTransferTimeout(15000);
            QNetworkReply* reply = manager->post(request, multiPart);
            multiPart->setParent(reply);

            const QPointer<QObject> guard(context);
            QObject::connect(
                reply, &QNetworkReply::finished, reply,
                [reply, guard, context, image, opener, callback = std::move(callback)]() mutable {
                    const QByteArray body = reply->readAll();
                    const auto netError = reply->error();
                    reply->deleteLater();
                    if (context != nullptr && guard.isNull()) {
                        return;
                    }
                    QUrl resultUrl;
                    if (netError == QNetworkReply::NoError) {
                        const QJsonDocument doc = QJsonDocument::fromJson(body);
                        const QString rawUrl = doc.object()
                                                   .value(QStringLiteral("data"))
                                                   .toObject()
                                                   .value(QStringLiteral("url"))
                                                   .toString();
                        if (!rawUrl.isEmpty()) {
                            resultUrl = QUrl(rawUrl);
                        }
                    }
                    bool copied = false;
                    if (!resultUrl.isValid() || resultUrl.isEmpty()) {
                        copied = copyImageForPortalPaste(image);
                        resultUrl = buildReverseImageSearchUrl(
                            ReverseImageSearchEngine::BaiduImage);
                    }
                    const bool ok = openWithFallback(resultUrl, opener);
                    if (callback) {
                        callback({ok, resultUrl, copied,
                                  ok ? QString{}
                                     : QCoreApplication::translate(
                                           "ScreenshotSearchService",
                                           "Unable to open browser for image search")});
                    }
                });
            return;
        }
    }

    const bool copied = copyImageForPortalPaste(image);
    const QUrl portalUrl = buildReverseImageSearchUrl(engine);
    const bool ok = openWithFallback(portalUrl, opener);
    finish({ok, portalUrl, copied,
            ok ? QString{}
               : QCoreApplication::translate("ScreenshotSearchService",
                                             "Unable to open browser for image search")});
}

} // namespace snow_shot::presentation
