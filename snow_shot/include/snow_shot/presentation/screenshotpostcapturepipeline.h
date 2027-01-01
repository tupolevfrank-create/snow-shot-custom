// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTPOSTCAPTUREPIPELINE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTPOSTCAPTUREPIPELINE_H

#include "snow_shot/clouduploadconfiguration.h"
#include "snow_shot/storage/exporttasks.h"

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>

class ScreenshotExportArtifact;

namespace snow_shot::presentation {

struct PostCapturePipelineConfig final {
    bool enabled = false;

    // Trigger toggles
    bool triggerOnCopy = true;
    bool triggerOnSave = true;
    bool triggerOnPin = false;

    // Stage 1: Compression
    bool compressEnabled = true;
    QString compressFormat = QStringLiteral("webp"); // webp, jpeg, png
    int compressQuality = 82;                        // 1..100
    int maxDimension = 0;                            // 0 = keep original

    // Stage 2: Dynamic timestamp watermark
    bool watermarkEnabled = false;
    QString watermarkTemplate = QStringLiteral("{yyyy}-{MM}-{dd} {HH}:{mm}:{ss}");
    QString watermarkPosition = QStringLiteral("bottom_right"); // bottom_right, bottom_left,
                                                                // top_right, top_left, tiled
    int watermarkOpacity = 72;                                  // 10..100
    int watermarkFontSize = 16;                                 // 8..96

    // Stage 3: Local archive & expired photo cleanup
    bool archiveEnabled = true;
    QString archiveDirectory;
    QString archiveSubfolderFormat = QStringLiteral("{yyyy}-{MM}");
    QString archiveFilenameFormat = QStringLiteral("SnowShot_{yyyy}{MM}{dd}_{HH}{mm}{ss}");
    bool autoDeleteExpiredEnabled = false;
    int autoDeleteOlderThanDays = 30; // 1..3650

    // Stage 4: Custom image host upload
    bool uploadEnabled = false;
    QString uploadProvider = QStringLiteral("picgo"); // picgo, s3, github
    QString picgoEndpoint = QStringLiteral("http://127.0.0.1:36677/upload");
    QString githubOwner;
    QString githubRepo;
    QString githubBranch = QStringLiteral("main");
    QString githubPathPrefix = QStringLiteral("screenshots");
    QString githubToken;
    QString githubCdnBaseUrl;

    // Stage 5: Markdown link copy
    bool copyMarkdownLink = true;
    QString markdownTemplate = QStringLiteral("![{alt}]({url})");

    friend bool operator==(const PostCapturePipelineConfig&,
                           const PostCapturePipelineConfig&) = default;
};

struct PostCaptureEncodedImage final {
    QByteArray bytes;
    QString format;      // normalized lowercase: webp, jpeg, png
    QString extension;   // webp, jpg, png
    QByteArray mimeType; // image/webp, image/jpeg, image/png
    QSize pixelSize;
    QString error;

    [[nodiscard]] bool succeeded() const {
        return !bytes.isEmpty() && error.isEmpty();
    }
};

struct PostCaptureArchiveResult final {
    QString savedPath;
    QString fileName;
    qint64 byteCount = 0;
    QString error;

    [[nodiscard]] bool succeeded() const {
        return !savedPath.isEmpty() && error.isEmpty();
    }
};

struct ArchiveCleanupReport final {
    int scannedFiles = 0;
    int deletedFiles = 0;
    qint64 reclaimedBytes = 0;
    QStringList deletedPaths;
};

struct PostCaptureUploadParseResult final {
    bool succeeded = false;
    QUrl url;
    QString error;
};

class PostCapturePipelineStore final : public QObject {
    Q_OBJECT

  public:
    static PostCapturePipelineStore& instance();

    [[nodiscard]] static QString defaultStoragePath();
    [[nodiscard]] static PostCapturePipelineConfig normalized(PostCapturePipelineConfig config);
    [[nodiscard]] static PostCapturePipelineConfig fromJson(const QJsonObject& object);
    [[nodiscard]] static QJsonObject toJson(const PostCapturePipelineConfig& config);

    [[nodiscard]] static PostCapturePipelineConfig loadFromPath(const QString& path);
    [[nodiscard]] static bool saveToPath(const PostCapturePipelineConfig& config,
                                         const QString& path);

    [[nodiscard]] PostCapturePipelineConfig config() const;
    [[nodiscard]] bool save(const PostCapturePipelineConfig& config);
    [[nodiscard]] bool setEnabled(bool enabled);
    void reload();

  signals:
    void configChanged(const snow_shot::presentation::PostCapturePipelineConfig& config);

  private:
    explicit PostCapturePipelineStore(QObject* parent = nullptr);

    mutable bool m_loaded = false;
    mutable QString m_loadedPath;
    mutable PostCapturePipelineConfig m_config;
};

class ScreenshotPostCapturePipeline final {
  public:
    using ErrorCallback = std::function<void(QString)>;

    [[nodiscard]] static bool shouldRunForTrigger(snow_shot::storage::ExportTrigger trigger);
    [[nodiscard]] static bool shouldRunForTrigger(const PostCapturePipelineConfig& config,
                                                  snow_shot::storage::ExportTrigger trigger);

    [[nodiscard]] static QString formatTimestampTemplate(const QString& pattern,
                                                         const QDateTime& timestamp);
    [[nodiscard]] static QString resolvedArchiveDirectory(const PostCapturePipelineConfig& config);

    [[nodiscard]] static QImage
    applyTimestampWatermark(const QImage& source, const PostCapturePipelineConfig& config,
                            const QDateTime& timestamp = QDateTime::currentDateTime());

    [[nodiscard]] static PostCaptureEncodedImage
    encodeCompressedImage(const QImage& source, const PostCapturePipelineConfig& config);

    [[nodiscard]] static PostCaptureArchiveResult
    saveToArchive(const QByteArray& bytes, const QString& extension,
                  const PostCapturePipelineConfig& config,
                  const QDateTime& timestamp = QDateTime::currentDateTime());

    [[nodiscard]] static ArchiveCleanupReport
    pruneExpiredArchiveFiles(const QString& directory, int olderThanDays,
                             const QDateTime& nowUtc = QDateTime::currentDateTimeUtc());

    [[nodiscard]] static QByteArray buildPicGoRequestBody(const QString& localFilePath);
    [[nodiscard]] static PostCaptureUploadParseResult parsePicGoResponse(int httpStatus,
                                                                         const QByteArray& body);

    [[nodiscard]] static QString buildGitHubObjectPath(const PostCapturePipelineConfig& config,
                                                       const QString& fileName);
    [[nodiscard]] static QUrl buildGitHubApiUrl(const PostCapturePipelineConfig& config,
                                                const QString& objectPath);
    [[nodiscard]] static QByteArray buildGitHubUploadBody(const QByteArray& imageBytes,
                                                          const QString& branch,
                                                          const QString& commitMessage);
    [[nodiscard]] static QUrl buildGitHubPublicUrl(const PostCapturePipelineConfig& config,
                                                   const QString& objectPath,
                                                   const QByteArray& responseBody = {});

    [[nodiscard]] static QString formatMarkdownLink(const QString& templateText, const QUrl& url,
                                                    const QString& altText = {},
                                                    const QString& fileName = {});

    static void executeForImage(QObject* owner, QImage image,
                                const PostCapturePipelineConfig& config,
                                const std::optional<snow_shot::CloudUploadConfiguration>& s3Config,
                                const QDateTime& requestedAt = QDateTime::currentDateTime(),
                                ErrorCallback reportError = {});
};

} // namespace snow_shot::presentation

Q_DECLARE_METATYPE(snow_shot::presentation::PostCapturePipelineConfig)

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTPOSTCAPTUREPIPELINE_H
