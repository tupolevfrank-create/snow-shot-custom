// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOFFLINETABLERECOGNIZER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOFFLINETABLERECOGNIZER_H

#include "snow_shot/app/edition.h"

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
#include "snow_shot/presentation/screenshottabledocument.h"

#include <QImage>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>

class ScreenshotOcrPresentation;

namespace snow_shot::presentation {

struct OfflineTableTextBox {
    QRectF rect;
    QString text;
};

struct OfflineTableModelPaths {
    QString onnxRuntimePath;
    QString structureModelPath;
    QString dictionaryPath;

    [[nodiscard]] bool hasOnnxModel() const {
        return !onnxRuntimePath.isEmpty() && !structureModelPath.isEmpty() &&
               !dictionaryPath.isEmpty();
    }
};

struct OfflineTableRecognitionResult {
    ScreenshotTableDocument document;
    QString html;
    QString backend;
    QString error;

    [[nodiscard]] bool succeeded() const {
        return error.isEmpty() && !document.empty();
    }
};

[[nodiscard]] OfflineTableModelPaths
discoverOfflineTableModels(const QString& cacheRoot = {});

[[nodiscard]] QVector<OfflineTableTextBox>
extractOfflineTableTextBoxes(const ScreenshotOcrPresentation& ocr, const QRectF& canvasRect,
                             const QSize& imageSize);

[[nodiscard]] QString mergeOcrBoxesIntoSlanetHtml(const QStringList& structureTokens,
                                                  const QVector<QRectF>& cellBoxes,
                                                  const QVector<OfflineTableTextBox>& textBoxes);

[[nodiscard]] OfflineTableRecognitionResult
reconstructOfflineTableFromOcr(const QImage& image, const ScreenshotOcrPresentation& ocr,
                               const QRectF& canvasRect);

[[nodiscard]] OfflineTableRecognitionResult
recognizeOfflineTable(const QImage& image, const ScreenshotOcrPresentation& ocr,
                      const QRectF& canvasRect, const OfflineTableModelPaths& models = {},
                      const std::atomic_bool* cancelled = nullptr);

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_ENABLE_TABLE_RECOGNITION

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOFFLINETABLERECOGNIZER_H
