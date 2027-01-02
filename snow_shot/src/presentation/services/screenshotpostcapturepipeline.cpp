// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotpostcapturepipeline.h"

#include "snow_shot/network/s3uploadprotocol.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/internalpaths.h"

#include <QBuffer>
#include <QClipboard>
#include <QColor>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPen>
#include <QPointer>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <QtConcurrent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace snow_shot::presentation {
namespace {

constexpr int kUploadTimeoutMs = 30000;

QString trPipeline(const char* text) {
    return QCoreApplication::translate("ScreenshotPostCapturePipeline", text);
}

QNetworkAccessManager* sharedPipelineNetworkManager() {
    auto* application = QCoreApplication::instance();
    if (application == nullptr || QThread::currentThread() != application->thread())
        return nullptr;

    const auto managerName = QStringLiteral("snow-shot-post-capture-pipeline-network-manager");
    auto* manager =
        application->findChild<QNetworkAccessManager*>(managerName, Qt::FindDirectChildrenOnly);
    if (manager == nullptr) {
        manager = new QNetworkAccessManager(application);
        manager->setObjectName(managerName);
    }
    return manager;
}

QString sanitizePathSegment(QString text) {
    static const QString kInvalidChars = QStringLiteral("\\/:*?\"<>|");
    for (QChar& ch : text) {
        if (ch.unicode() < 32 || kInvalidChars.contains(ch))
            ch = u'_';
    }
    text = text.trimmed();
    while (text.endsWith(u'.'))
        text.chop(1);
    if (text == QStringLiteral(".") || text == QStringLiteral(".."))
        text.clear();
    return text;
}

QString normalizeSubfolderPath(const QString& raw) {
    QString normalized = raw;
    normalized.replace(u'\\', u'/');
    const QStringList parts = normalized.split(u'/', Qt::SkipEmptyParts);
    QStringList safeParts;
    safeParts.reserve(parts.size());
    for (const QString& part : parts) {
        const QString clean = sanitizePathSegment(part);
        if (!clean.isEmpty())
            safeParts.push_back(clean);
    }
    return safeParts.join(u'/');
}

QString normalizedCompressFormat(const QString& value) {
    const QString lower = value.trimmed().toLower();
    if (lower == QStringLiteral("jpg") || lower == QStringLiteral("jpeg"))
        return QStringLiteral("jpeg");
    if (lower == QStringLiteral("png"))
        return QStringLiteral("png");
    return QStringLiteral("webp");
}

QString normalizedWatermarkPosition(const QString& value) {
    const QString lower = value.trimmed().toLower();
    if (lower == QStringLiteral("bottom_left") || lower == QStringLiteral("top_right") ||
        lower == QStringLiteral("top_left") || lower == QStringLiteral("tiled"))
        return lower;
    return QStringLiteral("bottom_right");
}

QString normalizedUploadProvider(const QString& value) {
    const QString lower = value.trimmed().toLower();
    if (lower == QStringLiteral("s3") || lower == QStringLiteral("github"))
        return lower;
    return QStringLiteral("picgo");
}

bool isManagedArchiveImageExtension(const QString& suffix) {
    static const QSet<QString> kExtensions{
        QStringLiteral("png"),  QStringLiteral("jpg"),  QStringLiteral("jpeg"),
        QStringLiteral("webp"), QStringLiteral("avif"), QStringLiteral("jxl"),
        QStringLiteral("bmp"),  QStringLiteral("tif"),  QStringLiteral("tiff")};
    return kExtensions.contains(suffix.toLower());
}

QString uniqueFilePath(const QDir& dir, const QString& baseName, const QString& extension) {
    const QString safeBase =
        baseName.isEmpty() ? QStringLiteral("SnowShot") : sanitizePathSegment(baseName);
    const QString effectiveBase = safeBase.isEmpty() ? QStringLiteral("SnowShot") : safeBase;
    QString candidate = dir.filePath(effectiveBase + u'.' + extension);
    if (!QFileInfo::exists(candidate))
        return candidate;
    for (int index = 1; index <= 9999; ++index) {
        candidate =
            dir.filePath(effectiveBase + u'-' + QString::number(index) + u'.' + extension);
        if (!QFileInfo::exists(candidate))
            return candidate;
    }
    return dir.filePath(effectiveBase + u'-' + QUuid::createUuid().toString(QUuid::WithoutBraces) +
                        u'.' + extension);
}

QByteArray encodeImageFormat(const QImage& image, const QByteArray& qtFormat, int quality) {
    QByteArray output;
    QBuffer buffer(&output);
    if (!buffer.open(QIODevice::WriteOnly))
        return {};
    QImageWriter writer(&buffer, qtFormat);
    if (quality >= 0)
        writer.setQuality(quality);
    if (!writer.write(image))
        return {};
    return output;
}

QImage flattenAlphaForOpaqueFormat(const QImage& image) {
    if (!image.hasAlphaChannel())
        return image;
    QImage flattened(image.size(), QImage::Format_RGB32);
    flattened.fill(Qt::white);
    QPainter painter(&flattened);
    painter.drawImage(0, 0, image);
    painter.end();
    return flattened;
}

bool imageRegionIsDark(const QImage& image, const QRect& region) {
    const QRect clamped = region.intersected(image.rect());
    if (clamped.isEmpty())
        return false;
    const int stepX = std::max(1, clamped.width() / 16);
    const int stepY = std::max(1, clamped.height() / 8);
    double sum = 0.0;
    int samples = 0;
    for (int y = clamped.top(); y <= clamped.bottom(); y += stepY) {
        for (int x = clamped.left(); x <= clamped.right(); x += stepX) {
            const QRgb pixel = image.pixel(x, y);
            const double luma =
                0.299 * qRed(pixel) + 0.587 * qGreen(pixel) + 0.114 * qBlue(pixel);
            sum += luma;
            ++samples;
        }
    }
    return samples > 0 && (sum / static_cast<double>(samples)) < 128.0;
}

void copyTextToClipboard(const QString& text) {
    if (text.isEmpty())
        return;
    if (auto* clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
}

struct PreparedPipelinePayload final {
    PostCaptureEncodedImage encoded;
    PostCaptureArchiveResult archived;
    QString uploadLocalPath;
    std::shared_ptr<QTemporaryDir> tempUploadDir;
    ArchiveCleanupReport cleanup;
    QString error;
};

void dispatchUpload(QObject* owner, const PostCapturePipelineConfig& config,
                    const std::optional<snow_shot::CloudUploadConfiguration>& s3Config,
                    std::shared_ptr<PreparedPipelinePayload> payload,
                    const QDateTime& requestedAt,
                    ScreenshotPostCapturePipeline::ErrorCallback reportError) {
    if (!config.uploadEnabled)
        return;

    auto* manager = sharedPipelineNetworkManager();
    if (manager == nullptr) {
        if (reportError)
            reportError(trPipeline("Post-capture upload failed: network manager is unavailable"));
        return;
    }

    const QPointer<QObject> guard(owner);
    const auto activity = std::make_shared<snow_shot::runtime::RuntimeActivityLease>(
        snow_shot::runtime::RuntimeActivityTracker::shared().acquire());
    const QString fileName = !payload->archived.fileName.isEmpty()
                                 ? payload->archived.fileName
                                 : (QStringLiteral("SnowShot_") +
                                    requestedAt.toString(QStringLiteral("yyyyMMdd_HHmmss")) + u'.' +
                                    payload->encoded.extension);
    const QString altText = QFileInfo(fileName).completeBaseName();

    const auto finishWithUrl = [config, altText, fileName, guard, reportError](const QUrl& url,
                                                                               const QString& err) {
        if (!err.isEmpty()) {
            if (guard && reportError)
                reportError(err);
            return;
        }
        if (config.copyMarkdownLink && url.isValid()) {
            copyTextToClipboard(ScreenshotPostCapturePipeline::formatMarkdownLink(
                config.markdownTemplate, url, altText, fileName));
        }
    };

    if (config.uploadProvider == QStringLiteral("picgo")) {
        const QUrl endpoint(config.picgoEndpoint.trimmed(), QUrl::StrictMode);
        if (!endpoint.isValid() ||
            (endpoint.scheme() != QStringLiteral("http") &&
             endpoint.scheme() != QStringLiteral("https"))) {
            finishWithUrl({}, trPipeline("Post-capture upload failed: invalid PicGo endpoint URL"));
            return;
        }
        if (payload->uploadLocalPath.isEmpty() || !QFileInfo::exists(payload->uploadLocalPath)) {
            finishWithUrl({},
                          trPipeline("Post-capture upload failed: local image file unavailable"));
            return;
        }
        QNetworkRequest request(endpoint);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setTransferTimeout(kUploadTimeoutMs);
        const QByteArray body =
            ScreenshotPostCapturePipeline::buildPicGoRequestBody(payload->uploadLocalPath);
        QNetworkReply* reply = manager->post(request, body);
        QObject::connect(reply, &QNetworkReply::finished, reply,
                         [reply, payload, activity, finishWithUrl]() {
                             const int status =
                                 reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                             const QByteArray responseBytes = reply->readAll();
                             const auto netError = reply->error();
                             const QString netErrorText = reply->errorString();
                             reply->deleteLater();
                             if (netError != QNetworkReply::NoError && status == 0) {
                                 finishWithUrl({}, trPipeline("PicGo upload failed: %1")
                                                       .arg(netErrorText));
                                 return;
                             }
                             const auto parsed = ScreenshotPostCapturePipeline::parsePicGoResponse(
                                 status, responseBytes);
                             if (parsed.succeeded)
                                 finishWithUrl(parsed.url, {});
                             else
                                 finishWithUrl({}, parsed.error);
                         });
        return;
    }

    if (config.uploadProvider == QStringLiteral("github")) {
        if (config.githubOwner.trimmed().isEmpty() || config.githubRepo.trimmed().isEmpty() ||
            config.githubToken.trimmed().isEmpty()) {
            finishWithUrl(
                {}, trPipeline("GitHub upload failed: owner, repository, and token are required"));
            return;
        }
        const QString objectPath =
            ScreenshotPostCapturePipeline::buildGitHubObjectPath(config, fileName);
        const QUrl apiUrl = ScreenshotPostCapturePipeline::buildGitHubApiUrl(config, objectPath);
        if (!apiUrl.isValid()) {
            finishWithUrl({}, trPipeline("GitHub upload failed: invalid repository API URL"));
            return;
        }
        QNetworkRequest request(apiUrl);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/vnd.github+json");
        request.setRawHeader("Authorization", "Bearer " + config.githubToken.trimmed().toUtf8());
        request.setRawHeader("User-Agent", "SnowShot-PostCapturePipeline");
        request.setTransferTimeout(kUploadTimeoutMs);

        const QString branch = config.githubBranch.trimmed().isEmpty()
                                   ? QStringLiteral("main")
                                   : config.githubBranch.trimmed();
        const QByteArray body = ScreenshotPostCapturePipeline::buildGitHubUploadBody(
            payload->encoded.bytes, branch,
            QStringLiteral("Upload screenshot %1 via Snow Shot").arg(fileName));
        QNetworkReply* reply = manager->put(request, body);
        QObject::connect(
            reply, &QNetworkReply::finished, reply,
            [reply, config, objectPath, payload, activity, finishWithUrl]() {
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray responseBytes = reply->readAll();
                const auto netError = reply->error();
                const QString netErrorText = reply->errorString();
                reply->deleteLater();
                if (netError == QNetworkReply::NoError && status >= 200 && status < 300) {
                    const QUrl publicUrl = ScreenshotPostCapturePipeline::buildGitHubPublicUrl(
                        config, objectPath, responseBytes);
                    if (publicUrl.isValid())
                        finishWithUrl(publicUrl, {});
                    else
                        finishWithUrl(
                            {}, trPipeline("GitHub upload succeeded but returned no public URL"));
                    return;
                }
                const QString detail = status > 0 ? QStringLiteral("HTTP %1").arg(status)
                                                  : netErrorText;
                finishWithUrl({}, trPipeline("GitHub upload failed (%1)").arg(detail));
            });
        return;
    }

    // S3 / Cloudflare R2 / compatible object storage
    if (!s3Config.has_value() || !snow_shot::cloudUploadConfigurationUsable(*s3Config)) {
        finishWithUrl(
            {},
            trPipeline(
                "S3 / R2 upload failed: configure and select a default cloud upload profile"));
        return;
    }
    QString prefix = s3Config->keyPrefix;
    while (prefix.startsWith(u'/'))
        prefix.remove(0, 1);
    while (prefix.endsWith(u'/'))
        prefix.chop(1);
    const QString uniqueKeyName =
        QFileInfo(fileName).completeBaseName() + u'-' +
        QUuid::createUuid().toString(QUuid::WithoutBraces).left(8) + u'.' +
        payload->encoded.extension;
    const QString key = prefix.isEmpty() ? uniqueKeyName : prefix + u'/' + uniqueKeyName;
    const QByteArray hash =
        QCryptographicHash::hash(payload->encoded.bytes, QCryptographicHash::Sha256).toHex();
    QNetworkRequest request = snow_shot::s3_upload::signedPut(
        *s3Config, key, hash, payload->encoded.mimeType, QDateTime::currentDateTimeUtc());
    request.setHeader(QNetworkRequest::ContentLengthHeader, payload->encoded.bytes.size());
    request.setTransferTimeout(kUploadTimeoutMs);

    QNetworkReply* reply = manager->put(request, payload->encoded.bytes);
    QObject::connect(reply, &QNetworkReply::finished, reply,
                     [reply, s3 = *s3Config, key, payload, activity, finishWithUrl]() {
                         const int status =
                             reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                         const auto netError = reply->error();
                         const QString netErrorText = reply->errorString();
                         reply->deleteLater();
                         if (netError == QNetworkReply::NoError && status >= 200 && status < 300) {
                             finishWithUrl(snow_shot::s3_upload::objectUrl(s3, key, true), {});
                             return;
                         }
                         const QString detail = status > 0 ? QStringLiteral("HTTP %1").arg(status)
                                                           : netErrorText;
                         finishWithUrl({}, trPipeline("S3 / R2 upload failed (%1)").arg(detail));
                     });
}

} // namespace

PostCapturePipelineStore::PostCapturePipelineStore(QObject* parent) : QObject(parent) {}

PostCapturePipelineStore& PostCapturePipelineStore::instance() {
    static PostCapturePipelineStore store;
    return store;
}

QString PostCapturePipelineStore::defaultStoragePath() {
    auto& appStorage = snow_shot::storage::ApplicationStorage::instance();
    if (appStorage.isInitialized()) {
        const QString root = appStorage.status().effectiveDirectory;
        if (!root.isEmpty())
            return QDir(root).filePath(QStringLiteral("post_capture_pipeline.json"));
    }
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty())
        base = QDir::tempPath();
    return QDir(base).filePath(QStringLiteral("post_capture_pipeline.json"));
}

PostCapturePipelineConfig PostCapturePipelineStore::normalized(PostCapturePipelineConfig config) {
    config.compressFormat = normalizedCompressFormat(config.compressFormat);
    config.compressQuality = std::clamp(config.compressQuality, 1, 100);
    config.maxDimension = std::clamp(config.maxDimension, 0, 16384);

    if (config.watermarkTemplate.trimmed().isEmpty())
        config.watermarkTemplate = QStringLiteral("{yyyy}-{MM}-{dd} {HH}:{mm}:{ss}");
    config.watermarkPosition = normalizedWatermarkPosition(config.watermarkPosition);
    config.watermarkOpacity = std::clamp(config.watermarkOpacity, 10, 100);
    config.watermarkFontSize = std::clamp(config.watermarkFontSize, 8, 96);

    config.archiveDirectory = config.archiveDirectory.trimmed();
    config.archiveSubfolderFormat = config.archiveSubfolderFormat.trimmed();
    if (config.archiveFilenameFormat.trimmed().isEmpty())
        config.archiveFilenameFormat = QStringLiteral("SnowShot_{yyyy}{MM}{dd}_{HH}{mm}{ss}");
    config.autoDeleteOlderThanDays = std::clamp(config.autoDeleteOlderThanDays, 1, 3650);

    config.uploadProvider = normalizedUploadProvider(config.uploadProvider);
    config.picgoEndpoint = config.picgoEndpoint.trimmed();
    if (config.picgoEndpoint.isEmpty())
        config.picgoEndpoint = QStringLiteral("http://127.0.0.1:36677/upload");
    config.githubOwner = config.githubOwner.trimmed();
    config.githubRepo = config.githubRepo.trimmed();
    config.githubBranch = config.githubBranch.trimmed();
    if (config.githubBranch.isEmpty())
        config.githubBranch = QStringLiteral("main");
    config.githubPathPrefix = config.githubPathPrefix.trimmed();
    config.githubToken = config.githubToken.trimmed();
    config.githubCdnBaseUrl = config.githubCdnBaseUrl.trimmed();

    if (config.markdownTemplate.trimmed().isEmpty())
        config.markdownTemplate = QStringLiteral("![{alt}]({url})");

    return config;
}

PostCapturePipelineConfig PostCapturePipelineStore::fromJson(const QJsonObject& object) {
    PostCapturePipelineConfig config;
    config.enabled = object.value(QStringLiteral("enabled")).toBool(config.enabled);
    config.triggerOnCopy =
        object.value(QStringLiteral("trigger_on_copy")).toBool(config.triggerOnCopy);
    config.triggerOnSave =
        object.value(QStringLiteral("trigger_on_save")).toBool(config.triggerOnSave);
    config.triggerOnPin =
        object.value(QStringLiteral("trigger_on_pin")).toBool(config.triggerOnPin);

    config.compressEnabled =
        object.value(QStringLiteral("compress_enabled")).toBool(config.compressEnabled);
    config.compressFormat =
        object.value(QStringLiteral("compress_format")).toString(config.compressFormat);
    config.compressQuality =
        object.value(QStringLiteral("compress_quality")).toInt(config.compressQuality);
    config.maxDimension = object.value(QStringLiteral("max_dimension")).toInt(config.maxDimension);

    config.watermarkEnabled =
        object.value(QStringLiteral("watermark_enabled")).toBool(config.watermarkEnabled);
    config.watermarkTemplate =
        object.value(QStringLiteral("watermark_template")).toString(config.watermarkTemplate);
    config.watermarkPosition =
        object.value(QStringLiteral("watermark_position")).toString(config.watermarkPosition);
    config.watermarkOpacity =
        object.value(QStringLiteral("watermark_opacity")).toInt(config.watermarkOpacity);
    config.watermarkFontSize =
        object.value(QStringLiteral("watermark_font_size")).toInt(config.watermarkFontSize);

    config.archiveEnabled =
        object.value(QStringLiteral("archive_enabled")).toBool(config.archiveEnabled);
    config.archiveDirectory =
        object.value(QStringLiteral("archive_directory")).toString(config.archiveDirectory);
    config.archiveSubfolderFormat = object.value(QStringLiteral("archive_subfolder_format"))
                                        .toString(config.archiveSubfolderFormat);
    config.archiveFilenameFormat = object.value(QStringLiteral("archive_filename_format"))
                                       .toString(config.archiveFilenameFormat);
    config.autoDeleteExpiredEnabled = object.value(QStringLiteral("auto_delete_expired_enabled"))
                                          .toBool(config.autoDeleteExpiredEnabled);
    config.autoDeleteOlderThanDays = object.value(QStringLiteral("auto_delete_older_than_days"))
                                         .toInt(config.autoDeleteOlderThanDays);

    config.uploadEnabled =
        object.value(QStringLiteral("upload_enabled")).toBool(config.uploadEnabled);
    config.uploadProvider =
        object.value(QStringLiteral("upload_provider")).toString(config.uploadProvider);
    config.picgoEndpoint =
        object.value(QStringLiteral("picgo_endpoint")).toString(config.picgoEndpoint);
    config.githubOwner = object.value(QStringLiteral("github_owner")).toString(config.githubOwner);
    config.githubRepo = object.value(QStringLiteral("github_repo")).toString(config.githubRepo);
    config.githubBranch =
        object.value(QStringLiteral("github_branch")).toString(config.githubBranch);
    config.githubPathPrefix =
        object.value(QStringLiteral("github_path_prefix")).toString(config.githubPathPrefix);
    config.githubToken = object.value(QStringLiteral("github_token")).toString(config.githubToken);
    config.githubCdnBaseUrl =
        object.value(QStringLiteral("github_cdn_base_url")).toString(config.githubCdnBaseUrl);

    config.copyMarkdownLink =
        object.value(QStringLiteral("copy_markdown_link")).toBool(config.copyMarkdownLink);
    config.markdownTemplate =
        object.value(QStringLiteral("markdown_template")).toString(config.markdownTemplate);

    return normalized(std::move(config));
}

QJsonObject PostCapturePipelineStore::toJson(const PostCapturePipelineConfig& rawConfig) {
    const PostCapturePipelineConfig config = normalized(rawConfig);
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("enabled"), config.enabled},
        {QStringLiteral("trigger_on_copy"), config.triggerOnCopy},
        {QStringLiteral("trigger_on_save"), config.triggerOnSave},
        {QStringLiteral("trigger_on_pin"), config.triggerOnPin},
        {QStringLiteral("compress_enabled"), config.compressEnabled},
        {QStringLiteral("compress_format"), config.compressFormat},
        {QStringLiteral("compress_quality"), config.compressQuality},
        {QStringLiteral("max_dimension"), config.maxDimension},
        {QStringLiteral("watermark_enabled"), config.watermarkEnabled},
        {QStringLiteral("watermark_template"), config.watermarkTemplate},
        {QStringLiteral("watermark_position"), config.watermarkPosition},
        {QStringLiteral("watermark_opacity"), config.watermarkOpacity},
        {QStringLiteral("watermark_font_size"), config.watermarkFontSize},
        {QStringLiteral("archive_enabled"), config.archiveEnabled},
        {QStringLiteral("archive_directory"), config.archiveDirectory},
        {QStringLiteral("archive_subfolder_format"), config.archiveSubfolderFormat},
        {QStringLiteral("archive_filename_format"), config.archiveFilenameFormat},
        {QStringLiteral("auto_delete_expired_enabled"), config.autoDeleteExpiredEnabled},
        {QStringLiteral("auto_delete_older_than_days"), config.autoDeleteOlderThanDays},
        {QStringLiteral("upload_enabled"), config.uploadEnabled},
        {QStringLiteral("upload_provider"), config.uploadProvider},
        {QStringLiteral("picgo_endpoint"), config.picgoEndpoint},
        {QStringLiteral("github_owner"), config.githubOwner},
        {QStringLiteral("github_repo"), config.githubRepo},
        {QStringLiteral("github_branch"), config.githubBranch},
        {QStringLiteral("github_path_prefix"), config.githubPathPrefix},
        {QStringLiteral("github_token"), config.githubToken},
        {QStringLiteral("github_cdn_base_url"), config.githubCdnBaseUrl},
        {QStringLiteral("copy_markdown_link"), config.copyMarkdownLink},
        {QStringLiteral("markdown_template"), config.markdownTemplate},
    };
}

PostCapturePipelineConfig PostCapturePipelineStore::loadFromPath(const QString& path) {
    if (path.isEmpty())
        return normalized({});
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return normalized({});
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return normalized({});
    return fromJson(doc.object());
}

bool PostCapturePipelineStore::saveToPath(const PostCapturePipelineConfig& config,
                                          const QString& path) {
    if (path.isEmpty())
        return false;
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray bytes = QJsonDocument(toJson(config)).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

PostCapturePipelineConfig PostCapturePipelineStore::config() const {
    const QString path = defaultStoragePath();
    if (!m_loaded || m_loadedPath != path) {
        m_config = loadFromPath(path);
        m_loadedPath = path;
        m_loaded = true;
    }
    return m_config;
}

bool PostCapturePipelineStore::save(const PostCapturePipelineConfig& rawConfig) {
    const PostCapturePipelineConfig clean = normalized(rawConfig);
    const QString path = defaultStoragePath();
    if (!saveToPath(clean, path))
        return false;
    m_config = clean;
    m_loadedPath = path;
    m_loaded = true;
    emit configChanged(m_config);
    return true;
}

bool PostCapturePipelineStore::setEnabled(bool enabled) {
    PostCapturePipelineConfig current = config();
    if (current.enabled == enabled)
        return true;
    current.enabled = enabled;
    return save(current);
}

void PostCapturePipelineStore::reload() {
    m_loaded = false;
    const PostCapturePipelineConfig reloaded = config();
    emit configChanged(reloaded);
}

bool ScreenshotPostCapturePipeline::shouldRunForTrigger(snow_shot::storage::ExportTrigger trigger) {
    return shouldRunForTrigger(PostCapturePipelineStore::instance().config(), trigger);
}

bool ScreenshotPostCapturePipeline::shouldRunForTrigger(const PostCapturePipelineConfig& config,
                                                        snow_shot::storage::ExportTrigger trigger) {
    if (!config.enabled)
        return false;
    if (!config.archiveEnabled && !config.uploadEnabled)
        return false;

    using Trigger = snow_shot::storage::ExportTrigger;
    switch (trigger) {
    case Trigger::ScreenshotCopy:
    case Trigger::PinnedCopy:
        return config.triggerOnCopy;
    case Trigger::ScreenshotSave:
    case Trigger::PinnedSave:
        return config.triggerOnSave;
    case Trigger::ScreenshotPin:
        return config.triggerOnPin;
    case Trigger::ScreenshotPrint:
    case Trigger::ScreenshotAirDrop:
    case Trigger::ScreenshotUpload:
    case Trigger::PinnedPrint:
    case Trigger::PinnedAirDrop:
    case Trigger::PinnedUpload:
        return false;
    }
    return false;
}

QString ScreenshotPostCapturePipeline::formatTimestampTemplate(const QString& pattern,
                                                               const QDateTime& timestamp) {
    const QDateTime effective = timestamp.isValid() ? timestamp : QDateTime::currentDateTime();
    QString result = pattern;
    result.replace(QStringLiteral("{yyyy}"), effective.toString(QStringLiteral("yyyy")));
    result.replace(QStringLiteral("{YYYY}"), effective.toString(QStringLiteral("yyyy")));
    result.replace(QStringLiteral("{MM}"), effective.toString(QStringLiteral("MM")));
    result.replace(QStringLiteral("{dd}"), effective.toString(QStringLiteral("dd")));
    result.replace(QStringLiteral("{DD}"), effective.toString(QStringLiteral("dd")));
    result.replace(QStringLiteral("{HH}"), effective.toString(QStringLiteral("HH")));
    result.replace(QStringLiteral("{mm}"), effective.toString(QStringLiteral("mm")));
    result.replace(QStringLiteral("{ss}"), effective.toString(QStringLiteral("ss")));
    result.replace(QStringLiteral("{timestamp}"), QString::number(effective.toSecsSinceEpoch()));
    return result;
}

QString ScreenshotPostCapturePipeline::resolvedArchiveDirectory(
    const PostCapturePipelineConfig& config) {
    if (!config.archiveDirectory.trimmed().isEmpty())
        return QDir::cleanPath(config.archiveDirectory.trimmed());
    QString installDir = snow_shot::storage::storageLayout().executableDirectory;
    if (installDir.isEmpty()) {
        installDir = snow_shot::storage::inspectStorageLayout().executableDirectory;
    }
    if (!installDir.isEmpty() && snow_shot::storage::canWriteExistingDirectory(installDir)) {
        return QDir::cleanPath(QDir(installDir).filePath(QStringLiteral("screenshots/archive")));
    }
    QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (pictures.isEmpty())
        pictures = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (pictures.isEmpty())
        pictures = QDir::tempPath();
    return QDir(pictures).filePath(QStringLiteral("SnowShotArchive"));
}

QImage ScreenshotPostCapturePipeline::applyTimestampWatermark(
    const QImage& source, const PostCapturePipelineConfig& rawConfig, const QDateTime& timestamp) {
    if (source.isNull())
        return {};
    const PostCapturePipelineConfig config = PostCapturePipelineStore::normalized(rawConfig);
    if (!config.watermarkEnabled)
        return source;

    const QString text = formatTimestampTemplate(config.watermarkTemplate, timestamp).trimmed();
    if (text.isEmpty())
        return source;

    QImage result = source.format() == QImage::Format_ARGB32_Premultiplied
                        ? source.copy()
                        : source.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    QPainter painter(&result);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const double scaleHint =
        std::clamp(static_cast<double>(std::min(result.width(), result.height())) / 720.0, 0.75,
                   2.5);
    QFont font;
    font.setPixelSize(
        std::clamp(static_cast<int>(std::lround(config.watermarkFontSize * scaleHint)), 10, 120));
    font.setWeight(QFont::DemiBold);
    painter.setFont(font);

    const QFontMetrics metrics(font);
    const QRect textBounds = metrics.boundingRect(text);
    const int padX = std::max(8, font.pixelSize() / 2);
    const int padY = std::max(4, font.pixelSize() / 4);
    const int badgeWidth = textBounds.width() + padX * 2;
    const int badgeHeight = metrics.height() + padY * 2;
    const int margin = std::max(12, font.pixelSize());
    const double opacity = static_cast<double>(config.watermarkOpacity) / 100.0;

    if (config.watermarkPosition == QStringLiteral("tiled")) {
        painter.save();
        const int stepX = std::max(badgeWidth + margin * 2, 160);
        const int stepY = std::max(badgeHeight + margin * 3, 110);
        const int diagonal = static_cast<int>(
            std::hypot(static_cast<double>(result.width()), static_cast<double>(result.height())));
        painter.translate(result.width() / 2.0, result.height() / 2.0);
        painter.rotate(-24.0);
        const bool dark = imageRegionIsDark(result, result.rect());
        QColor fg = dark ? QColor(255, 255, 255) : QColor(20, 20, 24);
        fg.setAlphaF(std::clamp(opacity * 0.45, 0.08, 0.65));
        painter.setPen(fg);
        for (int y = -diagonal; y <= diagonal; y += stepY) {
            for (int x = -diagonal; x <= diagonal; x += stepX) {
                painter.drawText(QPoint(x, y), text);
            }
        }
        painter.restore();
        painter.end();
        return result;
    }

    int left = result.width() - badgeWidth - margin;
    int top = result.height() - badgeHeight - margin;
    if (config.watermarkPosition == QStringLiteral("bottom_left")) {
        left = margin;
        top = result.height() - badgeHeight - margin;
    } else if (config.watermarkPosition == QStringLiteral("top_right")) {
        left = result.width() - badgeWidth - margin;
        top = margin;
    } else if (config.watermarkPosition == QStringLiteral("top_left")) {
        left = margin;
        top = margin;
    }
    left = std::clamp(left, 4, std::max(4, result.width() - badgeWidth - 4));
    top = std::clamp(top, 4, std::max(4, result.height() - badgeHeight - 4));

    const QRect badgeRect(left, top, std::min(badgeWidth, std::max(1, result.width() - 8)),
                          std::min(badgeHeight, std::max(1, result.height() - 8)));
    const bool darkBackground = imageRegionIsDark(result, badgeRect);

    QColor pillColor = darkBackground ? QColor(15, 23, 42) : QColor(255, 255, 255);
    pillColor.setAlphaF(std::clamp(opacity * 0.72, 0.15, 0.85));
    QColor borderColor = darkBackground ? QColor(255, 255, 255) : QColor(15, 23, 42);
    borderColor.setAlphaF(std::clamp(opacity * 0.22, 0.08, 0.35));
    QColor textColor = darkBackground ? QColor(248, 250, 252) : QColor(15, 23, 42);
    textColor.setAlphaF(std::clamp(opacity, 0.25, 1.0));

    painter.setBrush(pillColor);
    painter.setPen(QPen(borderColor, 1.0));
    const qreal radius = std::min<qreal>(badgeRect.height() / 2.0, 8.0);
    painter.drawRoundedRect(QRectF(badgeRect), radius, radius);

    painter.setPen(textColor);
    painter.drawText(badgeRect, Qt::AlignCenter, text);
    painter.end();
    return result;
}

PostCaptureEncodedImage ScreenshotPostCapturePipeline::encodeCompressedImage(
    const QImage& source, const PostCapturePipelineConfig& rawConfig) {
    PostCaptureEncodedImage output;
    if (source.isNull()) {
        output.error = trPipeline("Source image is empty");
        return output;
    }

    const PostCapturePipelineConfig config = PostCapturePipelineStore::normalized(rawConfig);
    QImage working = source;
    if (config.compressEnabled && config.maxDimension > 0 &&
        (working.width() > config.maxDimension || working.height() > config.maxDimension)) {
        working = working.scaled(QSize(config.maxDimension, config.maxDimension),
                                 Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    output.pixelSize = working.size();

    const QString targetFormat =
        config.compressEnabled ? config.compressFormat : QStringLiteral("png");
    const int quality = config.compressEnabled ? config.compressQuality : -1;

    if (targetFormat == QStringLiteral("webp")) {
        QByteArray bytes = encodeImageFormat(working, QByteArrayLiteral("webp"), quality);
        if (!bytes.isEmpty()) {
            output.bytes = std::move(bytes);
            output.format = QStringLiteral("webp");
            output.extension = QStringLiteral("webp");
            output.mimeType = QByteArrayLiteral("image/webp");
            return output;
        }
        // Fall back to JPEG if WebP writer plugin is absent in this Qt build.
        bytes = encodeImageFormat(flattenAlphaForOpaqueFormat(working), QByteArrayLiteral("jpeg"),
                                  quality);
        if (!bytes.isEmpty()) {
            output.bytes = std::move(bytes);
            output.format = QStringLiteral("jpeg");
            output.extension = QStringLiteral("jpg");
            output.mimeType = QByteArrayLiteral("image/jpeg");
            return output;
        }
    } else if (targetFormat == QStringLiteral("jpeg")) {
        QByteArray bytes = encodeImageFormat(flattenAlphaForOpaqueFormat(working),
                                             QByteArrayLiteral("jpeg"), quality);
        if (!bytes.isEmpty()) {
            output.bytes = std::move(bytes);
            output.format = QStringLiteral("jpeg");
            output.extension = QStringLiteral("jpg");
            output.mimeType = QByteArrayLiteral("image/jpeg");
            return output;
        }
    }

    // PNG default or ultimate lossless fallback
    const int pngQuality = config.compressEnabled ? std::clamp(100 - config.compressQuality, 0, 99)
                                                  : -1;
    QByteArray bytes = encodeImageFormat(working, QByteArrayLiteral("png"), pngQuality);
    if (bytes.isEmpty()) {
        output.error = trPipeline("Failed to encode image bytes");
        return output;
    }
    output.bytes = std::move(bytes);
    output.format = QStringLiteral("png");
    output.extension = QStringLiteral("png");
    output.mimeType = QByteArrayLiteral("image/png");
    return output;
}

PostCaptureArchiveResult ScreenshotPostCapturePipeline::saveToArchive(
    const QByteArray& bytes, const QString& extension, const PostCapturePipelineConfig& rawConfig,
    const QDateTime& timestamp) {
    PostCaptureArchiveResult result;
    if (bytes.isEmpty()) {
        result.error = trPipeline("No encoded image data to archive");
        return result;
    }

    const PostCapturePipelineConfig config = PostCapturePipelineStore::normalized(rawConfig);
    const QString rootPath = resolvedArchiveDirectory(config);
    QDir targetDir(rootPath);
    if (!config.archiveSubfolderFormat.isEmpty()) {
        const QString relativeSub = normalizeSubfolderPath(
            formatTimestampTemplate(config.archiveSubfolderFormat, timestamp));
        if (!relativeSub.isEmpty())
            targetDir = QDir(targetDir.filePath(relativeSub));
    }

    if (!QDir().mkpath(targetDir.absolutePath())) {
        result.error =
            trPipeline("Could not create archive directory: %1").arg(targetDir.absolutePath());
        return result;
    }

    const QString ext = extension.trimmed().isEmpty() ? QStringLiteral("png")
                                                      : extension.trimmed().toLower();
    const QString baseName = formatTimestampTemplate(config.archiveFilenameFormat, timestamp);
    const QString fullPath = uniqueFilePath(targetDir, baseName, ext);

    QSaveFile file(fullPath);
    if (!file.open(QIODevice::WriteOnly)) {
        result.error = trPipeline("Could not open archive file for writing: %1").arg(fullPath);
        return result;
    }
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        result.error = trPipeline("Failed to write archive image data");
        return result;
    }
    if (!file.commit()) {
        result.error = trPipeline("Failed to commit archive image file");
        return result;
    }

    result.savedPath = fullPath;
    result.fileName = QFileInfo(fullPath).fileName();
    result.byteCount = bytes.size();
    return result;
}

ArchiveCleanupReport ScreenshotPostCapturePipeline::pruneExpiredArchiveFiles(
    const QString& directory, int olderThanDays, const QDateTime& nowUtc) {
    ArchiveCleanupReport report;
    const QString trimmedRoot = directory.trimmed();
    if (trimmedRoot.isEmpty() || olderThanDays <= 0)
        return report;

    const QDir rootDir(trimmedRoot);
    if (!rootDir.exists())
        return report;

    const QDateTime effectiveNow = nowUtc.isValid() ? nowUtc.toUTC() : QDateTime::currentDateTimeUtc();
    const QDateTime cutoffUtc = effectiveNow.addDays(-olderThanDays);

    QStringList candidateDirs;
    QDirIterator it(rootDir.absolutePath(),
                    QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString entryPath = it.next();
        const QFileInfo info = it.fileInfo();
        if (info.isSymLink())
            continue;
        if (info.isDir()) {
            candidateDirs.push_back(entryPath);
            continue;
        }
        if (!info.isFile() || !isManagedArchiveImageExtension(info.suffix()))
            continue;

        ++report.scannedFiles;
        const QDateTime modifiedUtc = info.lastModified().toUTC();
        if (modifiedUtc.isValid() && modifiedUtc < cutoffUtc) {
            const qint64 bytes = std::max<qint64>(0, info.size());
            if (QFile::remove(entryPath)) {
                ++report.deletedFiles;
                report.reclaimedBytes += bytes;
                report.deletedPaths.push_back(entryPath);
            }
        }
    }

    // Remove empty subdirectories bottom-up without ever removing rootDir.
    std::sort(candidateDirs.begin(), candidateDirs.end(),
              [](const QString& a, const QString& b) { return a.size() > b.size(); });
    for (const QString& subdirPath : candidateDirs) {
        QDir subdir(subdirPath);
        if (subdir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)
                .isEmpty()) {
            QDir().rmdir(subdirPath);
        }
    }

    return report;
}

QByteArray ScreenshotPostCapturePipeline::buildPicGoRequestBody(const QString& localFilePath) {
    const QJsonObject payload{{QStringLiteral("list"), QJsonArray{QDir::toNativeSeparators(localFilePath)}}};
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

PostCaptureUploadParseResult ScreenshotPostCapturePipeline::parsePicGoResponse(
    int httpStatus, const QByteArray& body) {
    PostCaptureUploadParseResult parsed;
    if (httpStatus < 200 || httpStatus >= 300) {
        parsed.error = trPipeline("PicGo upload failed (HTTP %1)").arg(httpStatus);
        return parsed;
    }
    QJsonParseError jsonError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &jsonError);
    if (jsonError.error != QJsonParseError::NoError || !doc.isObject()) {
        parsed.error = trPipeline("PicGo returned an invalid JSON response");
        return parsed;
    }
    const QJsonObject root = doc.object();
    if (!root.value(QStringLiteral("success")).toBool(false)) {
        const QString msg = root.value(QStringLiteral("message")).toString().trimmed();
        parsed.error = msg.isEmpty() ? trPipeline("PicGo rejected the upload request")
                                     : trPipeline("PicGo upload failed: %1").arg(msg);
        return parsed;
    }
    const QJsonArray results = root.value(QStringLiteral("result")).toArray();
    if (results.isEmpty() || !results.first().isString()) {
        parsed.error = trPipeline("PicGo did not return an uploaded image URL");
        return parsed;
    }
    const QUrl url(results.first().toString().trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.scheme().isEmpty()) {
        parsed.error = trPipeline("PicGo returned an invalid image URL");
        return parsed;
    }
    parsed.succeeded = true;
    parsed.url = url;
    return parsed;
}

QString ScreenshotPostCapturePipeline::buildGitHubObjectPath(
    const PostCapturePipelineConfig& rawConfig, const QString& fileName) {
    const PostCapturePipelineConfig config = PostCapturePipelineStore::normalized(rawConfig);
    QString prefix = config.githubPathPrefix;
    prefix.replace(u'\\', u'/');
    while (prefix.startsWith(u'/'))
        prefix.remove(0, 1);
    while (prefix.endsWith(u'/'))
        prefix.chop(1);
    const QString safeName = sanitizePathSegment(QFileInfo(fileName).fileName());
    const QString finalName = safeName.isEmpty() ? QStringLiteral("screenshot.png") : safeName;
    return prefix.isEmpty() ? finalName : prefix + u'/' + finalName;
}

QUrl ScreenshotPostCapturePipeline::buildGitHubApiUrl(const PostCapturePipelineConfig& rawConfig,
                                                      const QString& objectPath) {
    const PostCapturePipelineConfig config = PostCapturePipelineStore::normalized(rawConfig);
    if (config.githubOwner.isEmpty() || config.githubRepo.isEmpty() || objectPath.isEmpty())
        return {};
    const QByteArray encodedOwner = QUrl::toPercentEncoding(config.githubOwner);
    const QByteArray encodedRepo = QUrl::toPercentEncoding(config.githubRepo);
    const QByteArray encodedPath = QUrl::toPercentEncoding(objectPath, QByteArrayLiteral("/"));
    return QUrl::fromEncoded("https://api.github.com/repos/" + encodedOwner + '/' + encodedRepo +
                                 "/contents/" + encodedPath,
                             QUrl::StrictMode);
}

QByteArray ScreenshotPostCapturePipeline::buildGitHubUploadBody(const QByteArray& imageBytes,
                                                                const QString& branch,
                                                                const QString& commitMessage) {
    const QJsonObject payload{
        {QStringLiteral("message"),
         commitMessage.isEmpty() ? QStringLiteral("Upload screenshot via Snow Shot")
                                 : commitMessage},
        {QStringLiteral("branch"),
         branch.trimmed().isEmpty() ? QStringLiteral("main") : branch.trimmed()},
        {QStringLiteral("content"), QString::fromLatin1(imageBytes.toBase64())}};
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

QUrl ScreenshotPostCapturePipeline::buildGitHubPublicUrl(const PostCapturePipelineConfig& rawConfig,
                                                         const QString& objectPath,
                                                         const QByteArray& responseBody) {
    const PostCapturePipelineConfig config = PostCapturePipelineStore::normalized(rawConfig);
    const QString encodedPath =
        QString::fromLatin1(QUrl::toPercentEncoding(objectPath, QByteArrayLiteral("/")));

    if (!config.githubCdnBaseUrl.isEmpty()) {
        QString cdn = config.githubCdnBaseUrl;
        if (cdn.contains(QStringLiteral("{path}")) || cdn.contains(QStringLiteral("{owner}")) ||
            cdn.contains(QStringLiteral("{repo}")) || cdn.contains(QStringLiteral("{branch}"))) {
            cdn.replace(QStringLiteral("{owner}"), config.githubOwner);
            cdn.replace(QStringLiteral("{repo}"), config.githubRepo);
            cdn.replace(QStringLiteral("{branch}"), config.githubBranch);
            cdn.replace(QStringLiteral("{path}"), encodedPath);
            return QUrl(cdn, QUrl::StrictMode);
        }
        while (cdn.endsWith(u'/'))
            cdn.chop(1);
        return QUrl(cdn + u'/' + encodedPath, QUrl::StrictMode);
    }

    if (!responseBody.isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(responseBody);
        const QString downloadUrl = doc.object()
                                        .value(QStringLiteral("content"))
                                        .toObject()
                                        .value(QStringLiteral("download_url"))
                                        .toString()
                                        .trimmed();
        if (!downloadUrl.isEmpty()) {
            const QUrl parsed(downloadUrl, QUrl::StrictMode);
            if (parsed.isValid())
                return parsed;
        }
    }

    if (config.githubOwner.isEmpty() || config.githubRepo.isEmpty() || objectPath.isEmpty())
        return {};
    return QUrl(QStringLiteral("https://raw.githubusercontent.com/%1/%2/%3/%4")
                    .arg(config.githubOwner, config.githubRepo, config.githubBranch, encodedPath),
                QUrl::StrictMode);
}

QString ScreenshotPostCapturePipeline::formatMarkdownLink(const QString& templateText,
                                                          const QUrl& url, const QString& altText,
                                                          const QString& fileName) {
    QString result =
        templateText.trimmed().isEmpty() ? QStringLiteral("![{alt}]({url})") : templateText;
    const QString urlString = url.toString(QUrl::FullyEncoded);
    const QString resolvedAlt =
        altText.trimmed().isEmpty() ? QStringLiteral("screenshot") : altText.trimmed();
    const QString resolvedFile =
        fileName.trimmed().isEmpty() ? resolvedAlt : fileName.trimmed();
    result.replace(QStringLiteral("{url}"), urlString);
    result.replace(QStringLiteral("{alt}"), resolvedAlt);
    result.replace(QStringLiteral("{filename}"), resolvedFile);
    return result;
}

void ScreenshotPostCapturePipeline::executeForImage(
    QObject* owner, QImage image, const PostCapturePipelineConfig& rawConfig,
    const std::optional<snow_shot::CloudUploadConfiguration>& s3Config,
    const QDateTime& requestedAt, ErrorCallback reportError) {
    if (owner == nullptr || image.isNull())
        return;

    const PostCapturePipelineConfig config = PostCapturePipelineStore::normalized(rawConfig);
    if (!config.enabled)
        return;
    if (!config.archiveEnabled && !config.uploadEnabled)
        return;

    const QPointer<QObject> guard(owner);
    auto* watcher = new QFutureWatcher<std::shared_ptr<PreparedPipelinePayload>>(owner);
    QObject::connect(
        watcher, &QFutureWatcher<std::shared_ptr<PreparedPipelinePayload>>::finished, owner,
        [guard, watcher, config, s3Config, requestedAt, reportError = std::move(reportError)]() {
            const auto payload = watcher->result();
            watcher->deleteLater();
            if (!guard || !payload)
                return;
            if (!payload->error.isEmpty()) {
                if (reportError)
                    reportError(payload->error);
                return;
            }
            if (config.uploadEnabled) {
                dispatchUpload(guard, config, s3Config, payload, requestedAt, reportError);
            }
        });

    watcher->setFuture(QtConcurrent::run(snow_shot::runtime::trackRuntimeWork(
        [image = std::move(image), config, requestedAt]() -> std::shared_ptr<PreparedPipelinePayload> {
            auto payload = std::make_shared<PreparedPipelinePayload>();
            const QImage watermarked = applyTimestampWatermark(image, config, requestedAt);
            payload->encoded = encodeCompressedImage(watermarked, config);
            if (!payload->encoded.succeeded()) {
                payload->error = payload->encoded.error;
                return payload;
            }

            if (config.archiveEnabled) {
                payload->archived =
                    saveToArchive(payload->encoded.bytes, payload->encoded.extension, config,
                                  requestedAt);
                if (!payload->archived.succeeded()) {
                    payload->error = payload->archived.error;
                    return payload;
                }
                payload->uploadLocalPath = payload->archived.savedPath;

                if (config.autoDeleteExpiredEnabled && config.autoDeleteOlderThanDays > 0) {
                    payload->cleanup = pruneExpiredArchiveFiles(
                        resolvedArchiveDirectory(config), config.autoDeleteOlderThanDays,
                        QDateTime::currentDateTimeUtc());
                }
            }

            // PicGo requires a real file on disk even when local archiving is disabled.
            if (config.uploadEnabled && config.uploadProvider == QStringLiteral("picgo") &&
                payload->uploadLocalPath.isEmpty()) {
                auto tempDir = std::make_shared<QTemporaryDir>(
                    snow_shot::storage::temporaryTemplate(QStringLiteral("pipeline")));
                if (!tempDir->isValid()) {
                    payload->error = tempDir->errorString();
                    return payload;
                }
                const QString tempFile = tempDir->filePath(
                    QStringLiteral("SnowShot_") +
                    requestedAt.toString(QStringLiteral("yyyyMMdd_HHmmss")) + u'.' +
                    payload->encoded.extension);
                QSaveFile writer(tempFile);
                if (!writer.open(QIODevice::WriteOnly) ||
                    writer.write(payload->encoded.bytes) != payload->encoded.bytes.size() ||
                    !writer.commit()) {
                    payload->error = trPipeline("Failed to stage image file for PicGo upload");
                    return payload;
                }
                payload->tempUploadDir = std::move(tempDir);
                payload->uploadLocalPath = tempFile;
            }

            return payload;
        })));
}

} // namespace snow_shot::presentation
