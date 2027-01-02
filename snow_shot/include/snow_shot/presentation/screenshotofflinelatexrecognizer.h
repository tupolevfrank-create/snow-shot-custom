// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOFFLINELATEXRECOGNIZER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOFFLINELATEXRECOGNIZER_H

#include "snow_shot/app/edition.h"

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
#include <QHash>
#include <QImage>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QVector>

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>

class ScreenshotOcrPresentation;

namespace snow_shot::presentation {

struct OfflineLatexModelPaths {
    QString onnxRuntimePath;
    QString encoderModelPath;
    QString decoderModelPath;
    QString tokenizerPath;
    QString configPath;

    [[nodiscard]] bool hasOnnxModel() const {
        return !onnxRuntimePath.isEmpty() && !encoderModelPath.isEmpty() &&
               !decoderModelPath.isEmpty() && !tokenizerPath.isEmpty();
    }
};

struct OfflineLatexModelConfig {
    int inputWidth = 384;
    int inputHeight = 384;
    bool grayscale = false;
    std::array<float, 3> mean = {0.5f, 0.5f, 0.5f};
    std::array<float, 3> stdDev = {0.5f, 0.5f, 0.5f};
    int64_t bosTokenId = 1;
    int64_t eosTokenId = 2;
    int64_t padTokenId = 0;
    int maxLength = 512;
    bool trimMargins = true;
};

class OfflineLatexTokenizer final {
  public:
    [[nodiscard]] static OfflineLatexTokenizer fromJsonFile(const QString& path,
                                                            QString* error = nullptr);
    [[nodiscard]] static OfflineLatexTokenizer fromJsonBytes(const QByteArray& bytes,
                                                             QString* error = nullptr);

    [[nodiscard]] bool isValid() const {
        return !m_idToToken.isEmpty();
    }
    [[nodiscard]] std::optional<int64_t> bosTokenId() const {
        return m_bosTokenId;
    }
    [[nodiscard]] std::optional<int64_t> eosTokenId() const {
        return m_eosTokenId;
    }
    [[nodiscard]] std::optional<int64_t> padTokenId() const {
        return m_padTokenId;
    }
    [[nodiscard]] QString tokenForId(int64_t id) const {
        return m_idToToken.value(id);
    }
    [[nodiscard]] QString decode(const QVector<int64_t>& tokenIds) const;
    [[nodiscard]] static QString normalizeLatex(QString latex);

  private:
    QHash<int64_t, QString> m_idToToken;
    QSet<int64_t> m_specialTokenIds;
    std::optional<int64_t> m_bosTokenId;
    std::optional<int64_t> m_eosTokenId;
    std::optional<int64_t> m_padTokenId;
};

struct OfflineLatexRecognitionResult {
    QString latex;
    QString backend;
    bool usedFallback = false;
    QString error;

    [[nodiscard]] bool succeeded() const {
        return error.isEmpty() && !latex.trimmed().isEmpty();
    }
};

[[nodiscard]] OfflineLatexModelPaths
discoverOfflineLatexModels(const QString& cacheRoot = {});

[[nodiscard]] OfflineLatexModelConfig loadOfflineLatexModelConfig(const QString& configPath);

[[nodiscard]] OfflineLatexRecognitionResult
reconstructOfflineLatexFromOcr(const QImage& image, const ScreenshotOcrPresentation& ocr,
                               const QRectF& canvasRect);

[[nodiscard]] OfflineLatexRecognitionResult
recognizeOfflineLatex(const QImage& image, const ScreenshotOcrPresentation* ocrFallback,
                      const QRectF& canvasRect, const OfflineLatexModelPaths& models = {},
                      const std::atomic_bool* cancelled = nullptr);

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_ENABLE_LATEX_RECOGNITION

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOFFLINELATEXRECOGNIZER_H
