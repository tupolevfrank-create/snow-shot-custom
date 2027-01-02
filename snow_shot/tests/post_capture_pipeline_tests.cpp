// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotpostcapturepipeline.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QTemporaryDir>
#include <QUrl>

#include <cstdlib>
#include <iostream>

namespace {

using snow_shot::presentation::PostCapturePipelineConfig;
using snow_shot::presentation::PostCapturePipelineStore;
using snow_shot::presentation::ScreenshotPostCapturePipeline;
using snow_shot::storage::ExportTrigger;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testConfigPersistenceAndTriggers() {
    QTemporaryDir tempDir;
    require(tempDir.isValid(), "create temp dir for config persistence");
    const QString path = tempDir.filePath(QStringLiteral("pipeline.json"));

    PostCapturePipelineConfig cfg;
    cfg.enabled = true;
    cfg.triggerOnCopy = true;
    cfg.triggerOnSave = false;
    cfg.triggerOnPin = true;
    cfg.compressEnabled = true;
    cfg.compressFormat = QStringLiteral("JPEG");
    cfg.compressQuality = 200; // clamped to 100
    cfg.maxDimension = 1920;
    cfg.watermarkEnabled = true;
    cfg.watermarkTemplate = QStringLiteral("SnowShot {yyyy}-{MM}-{dd} {HH}:{mm}");
    cfg.watermarkPosition = QStringLiteral("top_left");
    cfg.watermarkOpacity = 5; // clamped to 10
    cfg.watermarkFontSize = 22;
    cfg.archiveEnabled = true;
    cfg.archiveDirectory = tempDir.filePath(QStringLiteral("archive"));
    cfg.autoDeleteExpiredEnabled = true;
    cfg.autoDeleteOlderThanDays = 14;
    cfg.uploadEnabled = true;
    cfg.uploadProvider = QStringLiteral("github");
    cfg.githubOwner = QStringLiteral("alice");
    cfg.githubRepo = QStringLiteral("imgbed");
    cfg.githubBranch = QStringLiteral("assets");
    cfg.githubPathPrefix = QStringLiteral("/shots/");
    cfg.githubToken = QStringLiteral("ghp_secret_token");
    cfg.githubCdnBaseUrl = QStringLiteral("https://cdn.jsdelivr.net/gh/{owner}/{repo}@{branch}/{path}");
    cfg.copyMarkdownLink = true;
    cfg.markdownTemplate = QStringLiteral("![{alt}]({url})");

    require(PostCapturePipelineStore::saveToPath(cfg, path), "save pipeline config atomically");
    const PostCapturePipelineConfig loaded = PostCapturePipelineStore::loadFromPath(path);
    require(loaded.enabled, "enabled persisted");
    require(loaded.compressFormat == QStringLiteral("jpeg"), "compress format normalized");
    require(loaded.compressQuality == 100, "compress quality clamped");
    require(loaded.watermarkOpacity == 10, "watermark opacity clamped");
    require(loaded.autoDeleteExpiredEnabled && loaded.autoDeleteOlderThanDays == 14,
            "retention settings persisted");
    require(loaded.uploadProvider == QStringLiteral("github") &&
                loaded.githubOwner == QStringLiteral("alice") &&
                loaded.githubRepo == QStringLiteral("imgbed"),
            "github upload settings persisted");

    require(ScreenshotPostCapturePipeline::shouldRunForTrigger(loaded, ExportTrigger::ScreenshotCopy),
            "trigger on copy enabled");
    require(!ScreenshotPostCapturePipeline::shouldRunForTrigger(loaded, ExportTrigger::ScreenshotSave),
            "trigger on save disabled");
    require(ScreenshotPostCapturePipeline::shouldRunForTrigger(loaded, ExportTrigger::ScreenshotPin),
            "trigger on pin enabled");
    require(!ScreenshotPostCapturePipeline::shouldRunForTrigger(loaded, ExportTrigger::ScreenshotUpload),
            "manual upload does not re-trigger pipeline");

    PostCapturePipelineConfig disabled = loaded;
    disabled.enabled = false;
    require(!ScreenshotPostCapturePipeline::shouldRunForTrigger(disabled, ExportTrigger::ScreenshotCopy),
            "master switch disables pipeline");

    PostCapturePipelineConfig noSideEffects = loaded;
    noSideEffects.archiveEnabled = false;
    noSideEffects.uploadEnabled = false;
    require(!ScreenshotPostCapturePipeline::shouldRunForTrigger(noSideEffects, ExportTrigger::ScreenshotCopy),
            "pipeline skips when both archive and upload are off");
}

void testWatermarkAndCompression() {
    const QDateTime fixedTime =
        QDateTime::fromString(QStringLiteral("2026-04-12T09:30:45"), Qt::ISODate);
    const QString formatted = ScreenshotPostCapturePipeline::formatTimestampTemplate(
        QStringLiteral("Shot {yyyy}-{MM}-{dd} {HH}:{mm}:{ss}"), fixedTime);
    require(formatted == QStringLiteral("Shot 2026-04-12 09:30:45"), "timestamp template expanded");

    QImage darkCanvas(640, 360, QImage::Format_ARGB32_Premultiplied);
    darkCanvas.fill(QColor(18, 22, 30));

    PostCapturePipelineConfig cfg;
    cfg.watermarkEnabled = false;
    const QImage untouched =
        ScreenshotPostCapturePipeline::applyTimestampWatermark(darkCanvas, cfg, fixedTime);
    require(untouched == darkCanvas, "disabled watermark leaves image identical");

    cfg.watermarkEnabled = true;
    cfg.watermarkPosition = QStringLiteral("bottom_right");
    cfg.watermarkOpacity = 85;
    cfg.watermarkFontSize = 18;
    const QImage watermarked =
        ScreenshotPostCapturePipeline::applyTimestampWatermark(darkCanvas, cfg, fixedTime);
    require(watermarked.size() == darkCanvas.size() && watermarked != darkCanvas,
            "corner watermark modifies image pixels");

    cfg.watermarkPosition = QStringLiteral("tiled");
    const QImage tiled =
        ScreenshotPostCapturePipeline::applyTimestampWatermark(darkCanvas, cfg, fixedTime);
    require(tiled.size() == darkCanvas.size() && tiled != darkCanvas,
            "tiled watermark modifies image pixels");

    // Compression + downscaling
    QImage gradient(800, 600, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < gradient.height(); ++y) {
        for (int x = 0; x < gradient.width(); ++x) {
            gradient.setPixelColor(x, y, QColor((x * 255) / 800, (y * 255) / 600, 128, 255));
        }
    }

    cfg.compressEnabled = true;
    cfg.compressFormat = QStringLiteral("jpeg");
    cfg.compressQuality = 75;
    cfg.maxDimension = 400;
    const auto encodedJpeg = ScreenshotPostCapturePipeline::encodeCompressedImage(gradient, cfg);
    require(encodedJpeg.succeeded(), "jpeg compression succeeded");
    require(encodedJpeg.pixelSize == QSize(400, 300), "maxDimension preserved aspect ratio");
    require(encodedJpeg.extension == QStringLiteral("jpg"), "jpeg extension");
    const QImage decodedJpeg = QImage::fromData(encodedJpeg.bytes);
    require(!decodedJpeg.isNull() && decodedJpeg.size() == QSize(400, 300),
            "compressed jpeg decodes cleanly");

    cfg.compressFormat = QStringLiteral("png");
    cfg.maxDimension = 0;
    const auto encodedPng = ScreenshotPostCapturePipeline::encodeCompressedImage(gradient, cfg);
    require(encodedPng.succeeded() && encodedPng.extension == QStringLiteral("png") &&
                encodedPng.pixelSize == QSize(800, 600),
            "png encoding preserves dimensions");
}

void writeFileWithAge(const QString& path, const QByteArray& content, const QDateTime& mtimeUtc) {
    require(QDir().mkpath(QFileInfo(path).absolutePath()), "create parent dir for mock archive file");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "open mock archive file");
    require(file.write(content) == content.size(), "write mock archive file");
    require(file.setFileTime(mtimeUtc, QFileDevice::FileModificationTime),
            "set backdated modification time");
    file.close();
}

void testArchiveSaveAndExpiredCleanup() {
    QTemporaryDir tempDir;
    require(tempDir.isValid(), "create temp dir for archive tests");

    PostCapturePipelineConfig cfg;
    cfg.archiveEnabled = true;
    cfg.archiveDirectory = tempDir.filePath(QStringLiteral("shots"));
    cfg.archiveSubfolderFormat = QStringLiteral("{yyyy}-{MM}");
    cfg.archiveFilenameFormat = QStringLiteral("Shot_{yyyy}{MM}{dd}_{HH}{mm}{ss}");

    const QDateTime ts = QDateTime::fromString(QStringLiteral("2026-04-12T10:15:20"), Qt::ISODate);
    const QByteArray dummyImage(512, 'A');

    const auto first =
        ScreenshotPostCapturePipeline::saveToArchive(dummyImage, QStringLiteral("png"), cfg, ts);
    require(first.succeeded() && QFileInfo::exists(first.savedPath), "first archive save succeeded");
    require(first.savedPath.contains(QStringLiteral("2026-04")), "dated subfolder created");

    const auto second =
        ScreenshotPostCapturePipeline::saveToArchive(dummyImage, QStringLiteral("png"), cfg, ts);
    require(second.succeeded() && second.savedPath != first.savedPath,
            "duplicate timestamp gets unique filename");

    // Seed expired & fresh files for retention cleanup test
    const QDateTime nowUtc = QDateTime::fromString(QStringLiteral("2026-05-01T12:00:00Z"), Qt::ISODate);
    const QString oldPng = QDir(cfg.archiveDirectory).filePath(QStringLiteral("2025-12/old_1.png"));
    const QString oldJpg = QDir(cfg.archiveDirectory).filePath(QStringLiteral("2025-12/old_2.jpg"));
    const QString oldNote = QDir(cfg.archiveDirectory).filePath(QStringLiteral("notes.txt"));
    const QString freshWebp = QDir(cfg.archiveDirectory).filePath(QStringLiteral("2026-04/recent.webp"));

    writeFileWithAge(oldPng, QByteArray(300, '1'), nowUtc.addDays(-45));
    writeFileWithAge(oldJpg, QByteArray(400, '2'), nowUtc.addDays(-31));
    writeFileWithAge(oldNote, QByteArray(200, '3'), nowUtc.addDays(-90));
    writeFileWithAge(freshWebp, QByteArray(500, '4'), nowUtc.addDays(-5));

    // Also backdate first/second archived files to fresh so they are not counted as expired.
    {
        QFile f1(first.savedPath);
        require(f1.open(QIODevice::ReadWrite), "reopen first archive");
        require(f1.setFileTime(nowUtc.addDays(-2), QFileDevice::FileModificationTime),
                "update first archive mtime");
        QFile f2(second.savedPath);
        require(f2.open(QIODevice::ReadWrite), "reopen second archive");
        require(f2.setFileTime(nowUtc.addDays(-2), QFileDevice::FileModificationTime),
                "update second archive mtime");
    }

    const auto report =
        ScreenshotPostCapturePipeline::pruneExpiredArchiveFiles(cfg.archiveDirectory, 30, nowUtc);
    require(report.deletedFiles == 2, "only the 2 expired image files are deleted");
    require(report.reclaimedBytes == 700, "reclaimed byte count matches deleted images");
    require(!QFileInfo::exists(oldPng) && !QFileInfo::exists(oldJpg), "expired images removed");
    require(!QDir(QDir(cfg.archiveDirectory).filePath(QStringLiteral("2025-12"))).exists(),
            "empty expired subfolder removed");
    require(QFileInfo::exists(oldNote), "non-image file preserved");
    require(QFileInfo::exists(freshWebp), "recent image preserved");
    require(QDir(cfg.archiveDirectory).exists(), "archive root directory preserved");
}

void testUploadProtocolsAndMarkdown() {
    // PicGo request & response
    const QByteArray picgoReq =
        ScreenshotPostCapturePipeline::buildPicGoRequestBody(QStringLiteral("C:/shots/a.png"));
    const QJsonObject reqObj = QJsonDocument::fromJson(picgoReq).object();
    require(reqObj.value(QStringLiteral("list")).toArray().size() == 1,
            "PicGo request contains single file path");

    const auto okPicGo = ScreenshotPostCapturePipeline::parsePicGoResponse(
        200, QByteArrayLiteral(R"({"success":true,"result":["https://img.example.com/a.webp"]})"));
    require(okPicGo.succeeded && okPicGo.url == QUrl(QStringLiteral("https://img.example.com/a.webp")),
            "PicGo success response parsed");

    const auto failPicGo = ScreenshotPostCapturePipeline::parsePicGoResponse(
        200, QByteArrayLiteral(R"({"success":false,"message":"uploader failed"})"));
    require(!failPicGo.succeeded && failPicGo.error.contains(QStringLiteral("uploader failed")),
            "PicGo failure message preserved");

    const auto badHttpPicGo = ScreenshotPostCapturePipeline::parsePicGoResponse(500, {});
    require(!badHttpPicGo.succeeded, "PicGo HTTP 500 rejected");

    // GitHub Contents API
    PostCapturePipelineConfig gh;
    gh.githubOwner = QStringLiteral("octocat");
    gh.githubRepo = QStringLiteral("screenshots");
    gh.githubBranch = QStringLiteral("main");
    gh.githubPathPrefix = QStringLiteral("/2026/april/");

    const QString objPath =
        ScreenshotPostCapturePipeline::buildGitHubObjectPath(gh, QStringLiteral("demo shot.webp"));
    require(objPath == QStringLiteral("2026/april/demo shot.webp"), "GitHub object path normalized");

    const QUrl apiUrl = ScreenshotPostCapturePipeline::buildGitHubApiUrl(gh, objPath);
    require(apiUrl.toString(QUrl::FullyEncoded) ==
                QStringLiteral("https://api.github.com/repos/octocat/screenshots/contents/2026/april/demo%20shot.webp"),
            "GitHub API URL percent-encoded");

    const QByteArray ghBody = ScreenshotPostCapturePipeline::buildGitHubUploadBody(
        QByteArrayLiteral("hello"), QStringLiteral("main"), QStringLiteral("Add image"));
    const QJsonObject ghJson = QJsonDocument::fromJson(ghBody).object();
    require(ghJson.value(QStringLiteral("content")).toString() == QStringLiteral("aGVsbG8=") &&
                ghJson.value(QStringLiteral("branch")).toString() == QStringLiteral("main"),
            "GitHub payload base64-encoded");

    const QUrl rawUrl = ScreenshotPostCapturePipeline::buildGitHubPublicUrl(gh, objPath);
    require(rawUrl.toString(QUrl::FullyEncoded) ==
                QStringLiteral("https://raw.githubusercontent.com/octocat/screenshots/main/2026/april/demo%20shot.webp"),
            "GitHub raw URL fallback");

    gh.githubCdnBaseUrl = QStringLiteral("https://cdn.jsdelivr.net/gh/{owner}/{repo}@{branch}/{path}");
    const QUrl cdnUrl = ScreenshotPostCapturePipeline::buildGitHubPublicUrl(gh, objPath);
    require(cdnUrl.toString(QUrl::FullyEncoded) ==
                QStringLiteral("https://cdn.jsdelivr.net/gh/octocat/screenshots@main/2026/april/demo%20shot.webp"),
            "GitHub jsDelivr CDN template expanded");

    // Markdown link formatting
    const QString md = ScreenshotPostCapturePipeline::formatMarkdownLink(
        QStringLiteral("![{alt}]({url})"), cdnUrl, QStringLiteral("demo shot"),
        QStringLiteral("demo shot.webp"));
    require(md == QStringLiteral("![demo shot](https://cdn.jsdelivr.net/gh/octocat/screenshots@main/2026/april/demo%20shot.webp)"),
            "Markdown link formatted cleanly");
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    testConfigPersistenceAndTriggers();
    testWatermarkAndCompression();
    testArchiveSaveAndExpiredCleanup();
    testUploadProtocolsAndMarkdown();
    std::cout << "Post-capture pipeline tests passed\n";
    return 0;
}
