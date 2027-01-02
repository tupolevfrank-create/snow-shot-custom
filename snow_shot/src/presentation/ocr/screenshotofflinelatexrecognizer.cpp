// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotofflinelatexrecognizer.h"

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
#include "onnxruntimebridge_p.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace snow_shot::presentation {
namespace {

bool isCancelled(const std::atomic_bool* cancelled) {
    return cancelled != nullptr && cancelled->load(std::memory_order_acquire);
}

int estimateBorderMedianLuma(const QImage& gray) {
    const int width = gray.width();
    const int height = gray.height();
    std::vector<int> samples;
    samples.reserve(static_cast<size_t>(2 * width + 2 * height));
    const int stepX = std::max(1, width / 128);
    const int stepY = std::max(1, height / 128);
    const uchar* topRow = gray.constScanLine(0);
    const uchar* bottomRow = gray.constScanLine(height - 1);
    for (int x = 0; x < width; x += stepX) {
        samples.push_back(static_cast<int>(topRow[x]));
        samples.push_back(static_cast<int>(bottomRow[x]));
    }
    for (int y = 0; y < height; y += stepY) {
        const uchar* row = gray.constScanLine(y);
        samples.push_back(static_cast<int>(row[0]));
        samples.push_back(static_cast<int>(row[width - 1]));
    }
    if (samples.empty()) {
        return 255;
    }
    const auto mid = samples.begin() + static_cast<std::ptrdiff_t>(samples.size() / 2);
    std::nth_element(samples.begin(), mid, samples.end());
    return *mid;
}

QImage prepareFormulaImage(const QImage& source, bool trimMargins) {
    if (source.isNull() || source.width() < 4 || source.height() < 4) {
        return source;
    }
    const QImage gray = source.convertToFormat(QImage::Format_Grayscale8);
    const int width = gray.width();
    const int height = gray.height();
    const int bgLuma = estimateBorderMedianLuma(gray);

    QImage working = source;
    if (trimMargins) {
        int maxDiff = 0;
        for (int y = 0; y < height; ++y) {
            const uchar* row = gray.constScanLine(y);
            for (int x = 0; x < width; ++x) {
                maxDiff = std::max(maxDiff, std::abs(static_cast<int>(row[x]) - bgLuma));
            }
        }
        const int threshold = std::clamp(maxDiff / 5, 16, 28);
        int minX = width;
        int minY = height;
        int maxX = -1;
        int maxY = -1;
        for (int y = 0; y < height; ++y) {
            const uchar* row = gray.constScanLine(y);
            for (int x = 0; x < width; ++x) {
                if (std::abs(static_cast<int>(row[x]) - bgLuma) >= threshold) {
                    minX = std::min(minX, x);
                    minY = std::min(minY, y);
                    maxX = std::max(maxX, x);
                    maxY = std::max(maxY, y);
                }
            }
        }
        if (maxX >= minX && maxY >= minY) {
            const int pad = std::clamp(std::min(width, height) / 16, 8, 24);
            const int x0 = std::max(0, minX - pad);
            const int y0 = std::max(0, minY - pad);
            const int x1 = std::min(width, maxX + pad + 1);
            const int y1 = std::min(height, maxY + pad + 1);
            if (x1 - x0 >= 4 && y1 - y0 >= 4) {
                working = source.copy(QRect(x0, y0, x1 - x0, y1 - y0));
            }
        }
    }

    if (bgLuma < 140) {
        // Dark-mode screenshot: invert so vision formula encoders trained on dark-ink-on-white
        // receive canonical contrast.
        working = working.convertToFormat(QImage::Format_RGB888);
        working.invertPixels(QImage::InvertRgb);
    }
    return working;
}

ocr::OnnxTensor preprocessFormulaImage(const QImage& source, const OfflineLatexModelConfig& config,
                                       const QString& inputName, bool trimMargins) {
    const QImage prepared = prepareFormulaImage(source, trimMargins);
    const QImage rgb = prepared.convertToFormat(QImage::Format_RGB888);

    const int targetW = std::clamp(config.inputWidth, 32, 2048);
    const int targetH = std::clamp(config.inputHeight, 32, 2048);
    QImage canvas(targetW, targetH, QImage::Format_RGB888);
    canvas.fill(Qt::white);

    const QSize fitted = rgb.size().scaled(targetW, targetH, Qt::KeepAspectRatio);
    const QImage scaled =
        rgb.scaled(fitted, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QPainter painter(&canvas);
    const int offsetX = (targetW - scaled.width()) / 2;
    const int offsetY = (targetH - scaled.height()) / 2;
    painter.drawImage(offsetX, offsetY, scaled);
    painter.end();

    const int channels = config.grayscale ? 1 : 3;
    const size_t plane = static_cast<size_t>(targetW) * static_cast<size_t>(targetH);
    ocr::OnnxTensor tensor;
    tensor.name = inputName;
    tensor.type = ocr::OnnxTensorElementType::Float32;
    tensor.shape = {1, channels, targetH, targetW};
    tensor.floatData.resize(static_cast<size_t>(channels) * plane);

    for (int y = 0; y < targetH; ++y) {
        const uchar* line = canvas.constScanLine(y);
        for (int x = 0; x < targetW; ++x) {
            const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(targetW) +
                                  static_cast<size_t>(x);
            if (config.grayscale) {
                const float r = static_cast<float>(line[x * 3]) / 255.0f;
                const float g = static_cast<float>(line[x * 3 + 1]) / 255.0f;
                const float b = static_cast<float>(line[x * 3 + 2]) / 255.0f;
                const float gray = 0.299f * r + 0.587f * g + 0.114f * b;
                tensor.floatData[offset] = (gray - config.mean[0]) / config.stdDev[0];
            } else {
                for (int c = 0; c < 3; ++c) {
                    const float pixel = static_cast<float>(line[x * 3 + c]) / 255.0f;
                    tensor.floatData[static_cast<size_t>(c) * plane + offset] =
                        (pixel - config.mean[static_cast<size_t>(c)]) /
                        config.stdDev[static_cast<size_t>(c)];
                }
            }
        }
    }
    return tensor;
}

QString unicodeMathToLatex(const QString& input) {
    struct SymbolRule {
        QChar unicode;
        const char* latex;
    };
    static constexpr SymbolRule kSymbols[] = {
        {QChar(0x03B1), "\\alpha "},     {QChar(0x03B2), "\\beta "},
        {QChar(0x03B3), "\\gamma "},     {QChar(0x03B4), "\\delta "},
        {QChar(0x03B5), "\\epsilon "},   {QChar(0x03B6), "\\zeta "},
        {QChar(0x03B7), "\\eta "},       {QChar(0x03B8), "\\theta "},
        {QChar(0x03BB), "\\lambda "},    {QChar(0x03BC), "\\mu "},
        {QChar(0x03BD), "\\nu "},        {QChar(0x03BE), "\\xi "},
        {QChar(0x03C0), "\\pi "},        {QChar(0x03C1), "\\rho "},
        {QChar(0x03C3), "\\sigma "},     {QChar(0x03C4), "\\tau "},
        {QChar(0x03C6), "\\phi "},       {QChar(0x03C7), "\\chi "},
        {QChar(0x03C8), "\\psi "},       {QChar(0x03C9), "\\omega "},
        {QChar(0x0393), "\\Gamma "},     {QChar(0x0394), "\\Delta "},
        {QChar(0x0398), "\\Theta "},     {QChar(0x039B), "\\Lambda "},
        {QChar(0x039E), "\\Xi "},        {QChar(0x03A0), "\\Pi "},
        {QChar(0x03A3), "\\Sigma "},     {QChar(0x03A6), "\\Phi "},
        {QChar(0x03A8), "\\Psi "},       {QChar(0x03A9), "\\Omega "},
        {QChar(0x2211), "\\sum "},       {QChar(0x220F), "\\prod "},
        {QChar(0x222B), "\\int "},       {QChar(0x2202), "\\partial "},
        {QChar(0x2207), "\\nabla "},     {QChar(0x221E), "\\infty "},
        {QChar(0x2264), "\\leq "},       {QChar(0x2265), "\\geq "},
        {QChar(0x2260), "\\neq "},       {QChar(0x2248), "\\approx "},
        {QChar(0x2261), "\\equiv "},     {QChar(0x00B1), "\\pm "},
        {QChar(0x2213), "\\mp "},        {QChar(0x00D7), "\\times "},
        {QChar(0x00F7), "\\div "},       {QChar(0x00B7), "\\cdot "},
        {QChar(0x221A), "\\sqrt "},      {QChar(0x2208), "\\in "},
        {QChar(0x2209), "\\notin "},     {QChar(0x2282), "\\subset "},
        {QChar(0x2286), "\\subseteq "},  {QChar(0x222A), "\\cup "},
        {QChar(0x2229), "\\cap "},       {QChar(0x2192), "\\to "},
        {QChar(0x21D2), "\\Rightarrow "},{QChar(0x21D4), "\\Leftrightarrow "},
        {QChar(0x2200), "\\forall "},    {QChar(0x2203), "\\exists "},
        {QChar(0x2212), "-"},            {QChar(0x2013), "-"},
        {QChar(0x00B2), "^{2}"},         {QChar(0x00B3), "^{3}"},
        {QChar(0x00B9), "^{1}"},
    };

    QString out;
    out.reserve(input.size() * 2);
    for (const QChar ch : input) {
        bool replaced = false;
        for (const auto& rule : kSymbols) {
            if (ch == rule.unicode) {
                out += QLatin1StringView(rule.latex);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            out += ch;
        }
    }
    return out;
}

struct FormulaTokenBox {
    QRectF rect;
    QString text;
};

struct FractionBar {
    qreal y = 0.0;
    qreal left = 0.0;
    qreal right = 0.0;
};

QVector<FractionBar> detectFractionBars(const QImage& source) {
    QVector<FractionBar> bars;
    if (source.isNull() || source.width() < 12 || source.height() < 12) {
        return bars;
    }
    const QImage gray = source.convertToFormat(QImage::Format_Grayscale8);
    const int width = gray.width();
    const int height = gray.height();
    const int bgLuma = (gray.constScanLine(0)[0] + gray.constScanLine(0)[width - 1] +
                        gray.constScanLine(height - 1)[0] +
                        gray.constScanLine(height - 1)[width - 1]) /
                       4;
    const int minBarWidth = std::max(14, width / 10);

    struct RawBar {
        int minY = 0;
        int maxY = 0;
        int left = 0;
        int right = 0;
    };
    QVector<RawBar> rawBars;
    for (int y = 2; y < height - 2; ++y) {
        const uchar* row = gray.constScanLine(y);
        int start = -1;
        for (int x = 0; x <= width; ++x) {
            const bool ink = x < width && std::abs(static_cast<int>(row[x]) - bgLuma) >= 36;
            if (ink) {
                if (start < 0) {
                    start = x;
                }
            } else if (start >= 0) {
                const int end = x - 1;
                if (end - start + 1 >= minBarWidth) {
                    bool merged = false;
                    for (auto& bar : rawBars) {
                        if (y <= bar.maxY + 2 && start <= bar.right + 2 && end >= bar.left - 2) {
                            bar.maxY = y;
                            bar.left = std::min(bar.left, start);
                            bar.right = std::max(bar.right, end);
                            merged = true;
                            break;
                        }
                    }
                    if (!merged) {
                        rawBars.push_back({y, y, start, end});
                    }
                }
                start = -1;
            }
        }
    }
    for (const auto& bar : rawBars) {
        if (bar.maxY - bar.minY <= 5) {
            bars.push_back({(bar.minY + bar.maxY) * 0.5, static_cast<qreal>(bar.left),
                            static_cast<qreal>(bar.right)});
        }
    }
    return bars;
}

QString composeLinearMathSequence(QVector<FormulaTokenBox> boxes) {
    if (boxes.isEmpty()) {
        return {};
    }
    std::sort(boxes.begin(), boxes.end(), [](const auto& a, const auto& b) {
        return a.rect.left() < b.rect.left();
    });

    QVector<qreal> heights;
    heights.reserve(boxes.size());
    for (const auto& b : boxes) {
        heights.push_back(b.rect.height());
    }
    std::sort(heights.begin(), heights.end());
    const qreal baseHeight = std::max<qreal>(4.0, heights[heights.size() / 2]);

    QString out;
    qreal baselineY = boxes.front().rect.center().y();
    for (qsizetype i = 0; i < boxes.size(); ++i) {
        const auto& box = boxes.at(i);
        const QString token = unicodeMathToLatex(box.text.trimmed()).trimmed();
        if (token.isEmpty()) {
            continue;
        }
        if (i == 0) {
            out = token;
            baselineY = box.rect.center().y();
            continue;
        }
        const qreal dy = box.rect.center().y() - baselineY;
        const bool smaller = box.rect.height() <= baseHeight * 0.82;
        if (smaller && dy <= -baseHeight * 0.28) {
            out += QStringLiteral("^{%1}").arg(token);
        } else if (smaller && dy >= baseHeight * 0.28) {
            out += QStringLiteral("_{%1}").arg(token);
        } else {
            out += QLatin1Char(' ') + token;
            baselineY = (baselineY + box.rect.center().y()) * 0.5;
        }
    }
    return OfflineLatexTokenizer::normalizeLatex(out);
}

struct CachedOnnxLatexBundle {
    QString key;
    std::shared_ptr<ocr::OnnxRuntimeLibrary> runtime;
    std::unique_ptr<ocr::OnnxSession> encoder;
    std::unique_ptr<ocr::OnnxSession> decoder;
    OfflineLatexTokenizer tokenizer;
    OfflineLatexModelConfig config;
};

struct CachedOnnxLatexState {
    std::mutex mutex;
    std::unique_ptr<CachedOnnxLatexBundle> bundle;
};

CachedOnnxLatexState& cachedOnnxLatexState() {
    static CachedOnnxLatexState state;
    return state;
}

bool hasTrailingRepetitionLoop(const QVector<int64_t>& tokens) {
    const qsizetype count = tokens.size();
    if (count >= 16) {
        const int64_t last = tokens.constLast();
        bool allSame = true;
        for (qsizetype i = count - 16; i < count; ++i) {
            if (tokens.at(i) != last) {
                allSame = false;
                break;
            }
        }
        if (allSame) {
            return true;
        }
    }
    for (qsizetype period = 2; period <= 6; ++period) {
        const qsizetype required = period * 6;
        if (count < required) {
            continue;
        }
        bool repeating = true;
        for (qsizetype i = 0; i < required - period; ++i) {
            if (tokens.at(count - 1 - i) != tokens.at(count - 1 - i - period)) {
                repeating = false;
                break;
            }
        }
        if (repeating) {
            return true;
        }
    }
    return false;
}

OfflineLatexModelConfig resolveEffectiveConfig(const OfflineLatexModelConfig& raw,
                                               const OfflineLatexTokenizer& tokenizer) {
    OfflineLatexModelConfig resolved = raw;
    if (const auto tokEos = tokenizer.eosTokenId()) {
        const QString cfgEosToken = tokenizer.tokenForId(resolved.eosTokenId);
        if (cfgEosToken != QStringLiteral("</s>") && cfgEosToken != QStringLiteral("[EOS]") &&
            cfgEosToken != QStringLiteral("<|endoftext|>")) {
            resolved.eosTokenId = *tokEos;
        }
    }
    if (const auto tokPad = tokenizer.padTokenId()) {
        const QString cfgPadToken = tokenizer.tokenForId(resolved.padTokenId);
        if (cfgPadToken != QStringLiteral("<pad>") && cfgPadToken != QStringLiteral("[PAD]")) {
            resolved.padTokenId = *tokPad;
        }
    }
    if (const auto tokBos = tokenizer.bosTokenId()) {
        const QString cfgBosToken = tokenizer.tokenForId(resolved.bosTokenId);
        // Self-heal misconfigured configs where bos_token_id points to <pad>/<unk> instead of <s>.
        if (cfgBosToken != QStringLiteral("<s>") && cfgBosToken != QStringLiteral("[BOS]") &&
            cfgBosToken != QStringLiteral("[CLS]")) {
            resolved.bosTokenId = *tokBos;
        }
    }
    return resolved;
}

OfflineLatexRecognitionResult
runSingleOnnxLatexPass(const QImage& image, CachedOnnxLatexBundle& bundle, bool trimMargins,
                       const std::atomic_bool* cancelled) {
    QString error;
    const OfflineLatexModelConfig config = resolveEffectiveConfig(bundle.config, bundle.tokenizer);
    const ocr::OnnxTensor pixelValues =
        preprocessFormulaImage(image, config, bundle.encoder->inputNames().front(), trimMargins);
    QVector<ocr::OnnxTensor> encoderOutputs;
    if (!bundle.encoder->run({pixelValues}, {bundle.encoder->outputNames().front()},
                             &encoderOutputs, &error) ||
        encoderOutputs.isEmpty()) {
        return {{}, QStringLiteral("onnx_encoder_decoder"), false,
                error.isEmpty() ? QStringLiteral("Offline LaTeX encoder failed") : error};
    }

    ocr::OnnxTensor hiddenStates = std::move(encoderOutputs.front());
    const QStringList decInputs = bundle.decoder->inputNames();
    QString idsName = decInputs.at(0);
    QString hiddenName = decInputs.at(1);
    QString maskName;
    for (const QString& name : decInputs) {
        const QString lower = name.toLower();
        if (lower.contains(QStringLiteral("input_ids")) || lower.contains(QStringLiteral("tokens"))) {
            idsName = name;
        } else if (lower.contains(QStringLiteral("encoder_hidden")) ||
                   lower.contains(QStringLiteral("context")) ||
                   lower.contains(QStringLiteral("memory"))) {
            hiddenName = name;
        } else if (lower.contains(QStringLiteral("attention_mask"))) {
            maskName = name;
        }
    }
    hiddenStates.name = hiddenName;

    QVector<int64_t> generated;
    generated.reserve(config.maxLength);
    generated.push_back(config.bosTokenId);

    const QString logitsOutput = bundle.decoder->outputNames().front();
    for (int step = 0; step < config.maxLength; ++step) {
        if (isCancelled(cancelled)) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false, QStringLiteral("Cancelled")};
        }
        ocr::OnnxTensor idsTensor;
        idsTensor.name = idsName;
        idsTensor.type = ocr::OnnxTensorElementType::Int64;
        idsTensor.shape = {1, static_cast<int64_t>(generated.size())};
        idsTensor.int64Data.assign(generated.cbegin(), generated.cend());

        QVector<ocr::OnnxTensor> stepInputs;
        stepInputs.push_back(std::move(idsTensor));
        stepInputs.push_back(hiddenStates);
        if (!maskName.isEmpty()) {
            ocr::OnnxTensor maskTensor;
            maskTensor.name = maskName;
            maskTensor.type = ocr::OnnxTensorElementType::Int64;
            maskTensor.shape = {1, static_cast<int64_t>(generated.size())};
            maskTensor.int64Data.assign(static_cast<size_t>(generated.size()), 1);
            stepInputs.push_back(std::move(maskTensor));
        }

        QVector<ocr::OnnxTensor> stepOutputs;
        if (!bundle.decoder->run(stepInputs, {logitsOutput}, &stepOutputs, &error) ||
            stepOutputs.isEmpty()) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false,
                    error.isEmpty() ? QStringLiteral("Offline LaTeX decoder failed") : error};
        }
        const auto& logits = stepOutputs.front();
        if (logits.type != ocr::OnnxTensorElementType::Float32 || logits.shape.size() < 2 ||
            logits.floatData.empty()) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false,
                    QStringLiteral("Offline LaTeX decoder returned invalid logits")};
        }

        const int64_t vocabSize = logits.shape.back();
        if (vocabSize <= 0 ||
            static_cast<int64_t>(logits.floatData.size()) < vocabSize) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false,
                    QStringLiteral("Offline LaTeX logits vocabulary dimension is invalid")};
        }
        const size_t offset = logits.floatData.size() - static_cast<size_t>(vocabSize);
        const float* lastLogits = logits.floatData.data() + offset;
        int64_t bestToken = -1;
        float bestScore = -std::numeric_limits<float>::infinity();
        for (int64_t v = 0; v < vocabSize; ++v) {
            if (step == 0 && (v == config.eosTokenId || v == config.padTokenId ||
                              v == config.bosTokenId)) {
                continue;
            }
            if (lastLogits[v] > bestScore) {
                bestScore = lastLogits[v];
                bestToken = v;
            }
        }
        if (bestToken < 0 || bestToken == config.eosTokenId) {
            break;
        }
        generated.push_back(bestToken);
        if (hasTrailingRepetitionLoop(generated)) {
            break;
        }
    }

    const QString decoded = bundle.tokenizer.decode(generated);
    if (decoded.isEmpty()) {
        return {{}, QStringLiteral("onnx_encoder_decoder"), false,
                QStringLiteral("Offline LaTeX model produced an empty formula")};
    }
    return {decoded, QStringLiteral("onnx_encoder_decoder"), false, {}};
}

OfflineLatexRecognitionResult
runOnnxEncoderDecoderLatex(const QImage& image, const OfflineLatexModelPaths& models,
                           const std::atomic_bool* cancelled) {
    if (isCancelled(cancelled)) {
        return {{}, QStringLiteral("onnx_encoder_decoder"), false, QStringLiteral("Cancelled")};
    }
    auto& cache = cachedOnnxLatexState();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (isCancelled(cancelled)) {
        return {{}, QStringLiteral("onnx_encoder_decoder"), false, QStringLiteral("Cancelled")};
    }

    const QString cacheKey = models.onnxRuntimePath + QLatin1Char('|') + models.encoderModelPath +
                             QLatin1Char('|') + models.decoderModelPath + QLatin1Char('|') +
                             models.tokenizerPath + QLatin1Char('|') + models.configPath;
    if (!cache.bundle || cache.bundle->key != cacheKey) {
        QString error;
        OfflineLatexTokenizer tokenizer =
            OfflineLatexTokenizer::fromJsonFile(models.tokenizerPath, &error);
        if (!tokenizer.isValid()) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false,
                    error.isEmpty() ? QStringLiteral("Offline LaTeX tokenizer is invalid") : error};
        }
        auto runtime = ocr::OnnxRuntimeLibrary::load(models.onnxRuntimePath, &error);
        if (!runtime) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false, error};
        }
        auto encoder = runtime->createSession(models.encoderModelPath, 4, &error);
        if (!encoder || !encoder->isValid() || encoder->inputNames().isEmpty()) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false, error};
        }
        auto decoder = runtime->createSession(models.decoderModelPath, 4, &error);
        if (!decoder || !decoder->isValid() || decoder->inputNames().size() < 2) {
            return {{}, QStringLiteral("onnx_encoder_decoder"), false, error};
        }
        auto bundle = std::make_unique<CachedOnnxLatexBundle>();
        bundle->key = cacheKey;
        bundle->runtime = std::move(runtime);
        bundle->encoder = std::move(encoder);
        bundle->decoder = std::move(decoder);
        bundle->tokenizer = std::move(tokenizer);
        bundle->config = loadOfflineLatexModelConfig(models.configPath);
        cache.bundle = std::move(bundle);
    }

    auto firstPass =
        runSingleOnnxLatexPass(image, *cache.bundle, cache.bundle->config.trimMargins, cancelled);
    if (firstPass.succeeded() || isCancelled(cancelled) || !cache.bundle->config.trimMargins) {
        return firstPass;
    }
    // Retry once without margin trimming in case thin glyphs or borders were over-cropped.
    auto secondPass = runSingleOnnxLatexPass(image, *cache.bundle, false, cancelled);
    return secondPass.succeeded() ? secondPass : firstPass;
}

} // namespace

OfflineLatexTokenizer OfflineLatexTokenizer::fromJsonFile(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error != nullptr) {
            *error = QStringLiteral("Unable to open tokenizer file: %1").arg(file.errorString());
        }
        return {};
    }
    return fromJsonBytes(file.readAll(), error);
}

OfflineLatexTokenizer OfflineLatexTokenizer::fromJsonBytes(const QByteArray& bytes,
                                                           QString* error) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (error != nullptr) {
            *error = QStringLiteral("Invalid tokenizer JSON: %1").arg(parseError.errorString());
        }
        return {};
    }

    OfflineLatexTokenizer tokenizer;
    const auto recordSpecialRole = [&tokenizer](int64_t id, const QString& content) {
        if (content == QStringLiteral("<s>") || content == QStringLiteral("[BOS]")) {
            tokenizer.m_bosTokenId = id;
        } else if (content == QStringLiteral("</s>") || content == QStringLiteral("[EOS]") ||
                   content == QStringLiteral("<|endoftext|>")) {
            tokenizer.m_eosTokenId = id;
        } else if (content == QStringLiteral("<pad>") || content == QStringLiteral("[PAD]")) {
            tokenizer.m_padTokenId = id;
        }
    };

    const QJsonObject root = document.object();
    const QJsonObject model = root.value(QStringLiteral("model")).toObject();
    const QJsonValue vocabValue = model.value(QStringLiteral("vocab"));
    if (vocabValue.isObject()) {
        const QJsonObject vocabObj = vocabValue.toObject();
        for (auto it = vocabObj.cbegin(); it != vocabObj.cend(); ++it) {
            if (it.value().isDouble()) {
                const int64_t id = it.value().toInteger();
                tokenizer.m_idToToken.insert(id, it.key());
                recordSpecialRole(id, it.key());
            }
        }
    } else if (vocabValue.isArray()) {
        const QJsonArray vocabArr = vocabValue.toArray();
        for (qsizetype i = 0; i < vocabArr.size(); ++i) {
            const QJsonValue entry = vocabArr.at(i);
            const int64_t id = static_cast<int64_t>(i);
            if (entry.isArray() && !entry.toArray().isEmpty()) {
                const QString token = entry.toArray().at(0).toString();
                tokenizer.m_idToToken.insert(id, token);
                recordSpecialRole(id, token);
            } else if (entry.isString()) {
                const QString token = entry.toString();
                tokenizer.m_idToToken.insert(id, token);
                recordSpecialRole(id, token);
            }
        }
    }

    const QJsonArray addedTokens = root.value(QStringLiteral("added_tokens")).toArray();
    for (const QJsonValue& item : addedTokens) {
        if (!item.isObject()) {
            continue;
        }
        const QJsonObject obj = item.toObject();
        if (!obj.value(QStringLiteral("id")).isDouble()) {
            continue;
        }
        const int64_t id = obj.value(QStringLiteral("id")).toInteger();
        const QString content = obj.value(QStringLiteral("content")).toString();
        tokenizer.m_idToToken.insert(id, content);
        recordSpecialRole(id, content);
        if (obj.value(QStringLiteral("special")).toBool(false)) {
            tokenizer.m_specialTokenIds.insert(id);
        }
    }

    if (!tokenizer.isValid() && error != nullptr) {
        *error = QStringLiteral("Tokenizer JSON contains no vocabulary entries");
    }
    return tokenizer;
}

QString OfflineLatexTokenizer::decode(const QVector<int64_t>& tokenIds) const {
    QString raw;
    for (int64_t id : tokenIds) {
        if (m_specialTokenIds.contains(id)) {
            continue;
        }
        const auto it = m_idToToken.constFind(id);
        if (it == m_idToToken.cend()) {
            continue;
        }
        const QString& piece = it.value();
        if (piece == QStringLiteral("<s>") || piece == QStringLiteral("</s>") ||
            piece == QStringLiteral("<pad>") || piece == QStringLiteral("[CLS]") ||
            piece == QStringLiteral("[SEP]") || piece == QStringLiteral("[PAD]") ||
            piece == QStringLiteral("[BOS]") || piece == QStringLiteral("[EOS]")) {
            continue;
        }
        if (piece.startsWith(QStringLiteral("##"))) {
            raw += piece.mid(2);
        } else {
            raw += piece;
        }
    }
    // Unescape SentencePiece U+2581 ("▁") and GPT2/ByteLevel U+0120 ("Ġ") / U+010A ("Ċ").
    raw.replace(QChar(0x2581), QLatin1Char(' '));
    raw.replace(QChar(0x0120), QLatin1Char(' '));
    raw.replace(QChar(0x010A), QLatin1Char('\n'));
    return normalizeLatex(raw);
}

QString OfflineLatexTokenizer::normalizeLatex(QString latex) {
    latex = latex.trimmed();
    // Collapse redundant whitespace while preserving command separation.
    static const QRegularExpression multiSpace(QStringLiteral("[ \\t]{2,}"));
    latex.replace(multiSpace, QStringLiteral(" "));
    static const QRegularExpression spaceBeforeBrace(QStringLiteral("\\s+([}\\]])"));
    latex.replace(spaceBeforeBrace, QStringLiteral("\\1"));
    static const QRegularExpression spaceAfterOpenBrace(QStringLiteral("([{\\[])\\s+"));
    latex.replace(spaceAfterOpenBrace, QStringLiteral("\\1"));
    static const QRegularExpression spaceAroundSubSup(QStringLiteral("\\s*([_^])\\s*"));
    latex.replace(spaceAroundSubSup, QStringLiteral("\\1"));
    return latex.trimmed();
}

OfflineLatexModelPaths discoverOfflineLatexModels(const QString& cacheRoot) {
    OfflineLatexModelPaths result;
    QStringList candidateDirs;
    const QString envDir = qEnvironmentVariable("SNOW_SHOT_OFFLINE_MODELS_DIR").trimmed();
    if (!envDir.isEmpty()) {
        candidateDirs.push_back(QDir(envDir).filePath(QStringLiteral("latex")));
        candidateDirs.push_back(envDir);
    }
    if (!cacheRoot.trimmed().isEmpty()) {
        candidateDirs.push_back(QDir(cacheRoot).filePath(QStringLiteral("offline_models/latex")));
    }
    const QString appLocalData =
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (!appLocalData.isEmpty()) {
        candidateDirs.push_back(QDir(appLocalData).filePath(QStringLiteral("offline_models/latex")));
    }
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) {
        candidateDirs.push_back(QDir(appData).filePath(QStringLiteral("offline_models/latex")));
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidateDirs.push_back(QDir(appDir).filePath(QStringLiteral("offline_models/latex")));
        candidateDirs.push_back(
            QDir(appDir).filePath(QStringLiteral("assets/offline_models/latex")));
    }

    const QStringList encoderNames = {QStringLiteral("encoder_model.onnx"),
                                      QStringLiteral("encoder.onnx")};
    const QStringList decoderNames = {QStringLiteral("decoder_model.onnx"),
                                      QStringLiteral("decoder.onnx")};
    const QStringList configNames = {QStringLiteral("model_config.json"),
                                     QStringLiteral("generation_config.json"),
                                     QStringLiteral("config.json")};

    for (const QString& dirPath : candidateDirs) {
        const QDir dir(dirPath);
        if (!dir.exists()) {
            continue;
        }
        QString encoderPath;
        for (const QString& name : encoderNames) {
            const QString candidate = dir.filePath(name);
            if (QFileInfo::exists(candidate) && QFileInfo(candidate).isFile()) {
                encoderPath = candidate;
                break;
            }
        }
        QString decoderPath;
        for (const QString& name : decoderNames) {
            const QString candidate = dir.filePath(name);
            if (QFileInfo::exists(candidate) && QFileInfo(candidate).isFile()) {
                decoderPath = candidate;
                break;
            }
        }
        const QString tokenizerPath = dir.filePath(QStringLiteral("tokenizer.json"));
        if (!encoderPath.isEmpty() && !decoderPath.isEmpty() &&
            QFileInfo::exists(tokenizerPath) && QFileInfo(tokenizerPath).isFile()) {
            result.encoderModelPath = encoderPath;
            result.decoderModelPath = decoderPath;
            result.tokenizerPath = tokenizerPath;
            for (const QString& name : configNames) {
                const QString candidate = dir.filePath(name);
                if (QFileInfo::exists(candidate) && QFileInfo(candidate).isFile()) {
                    result.configPath = candidate;
                    break;
                }
            }
            result.onnxRuntimePath = ocr::OnnxRuntimeLibrary::findRuntimeLibrary(dirPath, cacheRoot);
            return result;
        }
    }
    return result;
}

OfflineLatexModelConfig loadOfflineLatexModelConfig(const QString& configPath) {
    OfflineLatexModelConfig config;
    if (configPath.trimmed().isEmpty()) {
        return config;
    }
    QFile file(configPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return config;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return config;
    }
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("input_width")).isDouble()) {
        config.inputWidth = obj.value(QStringLiteral("input_width")).toInt(config.inputWidth);
    }
    if (obj.value(QStringLiteral("input_height")).isDouble()) {
        config.inputHeight = obj.value(QStringLiteral("input_height")).toInt(config.inputHeight);
    }
    if (obj.value(QStringLiteral("grayscale")).isBool()) {
        config.grayscale = obj.value(QStringLiteral("grayscale")).toBool(config.grayscale);
    }
    if (obj.value(QStringLiteral("trim_margins")).isBool()) {
        config.trimMargins = obj.value(QStringLiteral("trim_margins")).toBool(config.trimMargins);
    }
    if (obj.value(QStringLiteral("bos_token_id")).isDouble()) {
        config.bosTokenId = obj.value(QStringLiteral("bos_token_id")).toInteger(config.bosTokenId);
    } else if (obj.value(QStringLiteral("decoder_start_token_id")).isDouble()) {
        config.bosTokenId =
            obj.value(QStringLiteral("decoder_start_token_id")).toInteger(config.bosTokenId);
    }
    if (obj.value(QStringLiteral("eos_token_id")).isDouble()) {
        config.eosTokenId = obj.value(QStringLiteral("eos_token_id")).toInteger(config.eosTokenId);
    }
    if (obj.value(QStringLiteral("pad_token_id")).isDouble()) {
        config.padTokenId = obj.value(QStringLiteral("pad_token_id")).toInteger(config.padTokenId);
    }
    if (obj.value(QStringLiteral("max_length")).isDouble()) {
        config.maxLength =
            std::clamp(obj.value(QStringLiteral("max_length")).toInt(config.maxLength), 16, 2048);
    }
    auto readTriple = [](const QJsonValue& value, std::array<float, 3>& target) {
        if (!value.isArray()) {
            return;
        }
        const QJsonArray arr = value.toArray();
        if (arr.size() == 1 && arr.at(0).isDouble()) {
            const float v = static_cast<float>(arr.at(0).toDouble());
            target = {v, v, v};
        } else if (arr.size() >= 3) {
            for (int i = 0; i < 3; ++i) {
                if (arr.at(i).isDouble()) {
                    target[static_cast<size_t>(i)] = static_cast<float>(arr.at(i).toDouble());
                }
            }
        }
    };
    readTriple(obj.value(QStringLiteral("mean")), config.mean);
    readTriple(obj.value(QStringLiteral("std")), config.stdDev);
    return config;
}

OfflineLatexRecognitionResult
reconstructOfflineLatexFromOcr(const QImage& image, const ScreenshotOcrPresentation& ocr,
                               const QRectF& canvasRect) {
    if (image.isNull()) {
        return {{}, QStringLiteral("structural_fallback"), true,
                QStringLiteral("No screenshot image is available for offline LaTeX recognition")};
    }

    const bool scaleFromCanvas =
        canvasRect.isValid() && canvasRect.width() > 0.0 && canvasRect.height() > 0.0;
    const qreal scaleX = scaleFromCanvas ? image.width() / canvasRect.width() : 1.0;
    const qreal scaleY = scaleFromCanvas ? image.height() / canvasRect.height() : 1.0;

    QVector<FormulaTokenBox> tokens;
    tokens.reserve(ocr.lines.size());
    for (const ScreenshotOcrLine& line : ocr.lines) {
        const QString trimmed = line.text.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        const QRectF bounds = line.quad.boundingRect();
        if (!bounds.isValid() || bounds.isEmpty()) {
            continue;
        }
        QRectF pixelRect = bounds;
        if (scaleFromCanvas) {
            pixelRect = QRectF((bounds.left() - canvasRect.left()) * scaleX,
                               (bounds.top() - canvasRect.top()) * scaleY, bounds.width() * scaleX,
                               bounds.height() * scaleY);
        }
        tokens.push_back({pixelRect, trimmed});
    }
    if (tokens.isEmpty()) {
        return {{}, QStringLiteral("structural_fallback"), true,
                QStringLiteral("No formula symbols were recognized offline")};
    }

    // Detect horizontal fraction bars and fold matching numerator/denominator boxes into \frac{}{}.
    const QVector<FractionBar> bars = detectFractionBars(image);
    QVector<bool> consumed(tokens.size(), false);
    QVector<FormulaTokenBox> composedTokens;

    for (const auto& bar : bars) {
        const qreal barWidth = bar.right - bar.left;
        QVector<FormulaTokenBox> numerator;
        QVector<FormulaTokenBox> denominator;
        QVector<qsizetype> numIndices;
        QVector<qsizetype> denIndices;
        for (qsizetype i = 0; i < tokens.size(); ++i) {
            if (consumed[i]) {
                continue;
            }
            const QRectF& r = tokens.at(i).rect;
            const qreal overlapX = std::min(r.right(), bar.right) - std::max(r.left(), bar.left);
            if (overlapX < std::min(r.width(), barWidth) * 0.45) {
                continue;
            }
            const qreal verticalReach = std::max<qreal>(r.height() * 2.2, 24.0);
            if (r.center().y() < bar.y && bar.y - r.bottom() <= verticalReach) {
                numerator.push_back(tokens.at(i));
                numIndices.push_back(i);
            } else if (r.center().y() > bar.y && r.top() - bar.y <= verticalReach) {
                denominator.push_back(tokens.at(i));
                denIndices.push_back(i);
            }
        }
        if (!numerator.isEmpty() && !denominator.isEmpty()) {
            QRectF combined(QPointF(bar.left, bar.y), QPointF(bar.right, bar.y));
            for (qsizetype idx : numIndices) {
                consumed[idx] = true;
                combined = combined.united(tokens.at(idx).rect);
            }
            for (qsizetype idx : denIndices) {
                consumed[idx] = true;
                combined = combined.united(tokens.at(idx).rect);
            }
            const QString numLatex = composeLinearMathSequence(std::move(numerator));
            const QString denLatex = composeLinearMathSequence(std::move(denominator));
            composedTokens.push_back(
                {combined, QStringLiteral("\\frac{%1}{%2}").arg(numLatex, denLatex)});
        }
    }

    for (qsizetype i = 0; i < tokens.size(); ++i) {
        if (!consumed[i]) {
            composedTokens.push_back(tokens.at(i));
        }
    }

    // Group remaining tokens into visual equation lines when multiple lines exist.
    std::sort(composedTokens.begin(), composedTokens.end(), [](const auto& a, const auto& b) {
        return a.rect.center().y() < b.rect.center().y();
    });
    QVector<QVector<FormulaTokenBox>> equationLines;
    for (const auto& token : composedTokens) {
        bool placed = false;
        for (auto& eqLine : equationLines) {
            qreal top = eqLine.front().rect.top();
            qreal bottom = eqLine.front().rect.bottom();
            for (const auto& existing : eqLine) {
                top = std::min(top, existing.rect.top());
                bottom = std::max(bottom, existing.rect.bottom());
            }
            const qreal lineHeight = std::max<qreal>(8.0, bottom - top);
            const qreal overlap = std::min(bottom, token.rect.bottom()) -
                                  std::max(top, token.rect.top());
            if (overlap > -lineHeight * 0.25) {
                eqLine.push_back(token);
                placed = true;
                break;
            }
        }
        if (!placed) {
            equationLines.push_back({token});
        }
    }

    QStringList renderedLines;
    for (auto& eqLine : equationLines) {
        const QString lineLatex = composeLinearMathSequence(std::move(eqLine));
        if (!lineLatex.isEmpty()) {
            renderedLines.push_back(lineLatex);
        }
    }
    const QString result = renderedLines.size() <= 1
                               ? renderedLines.join(QString())
                               : renderedLines.join(QStringLiteral(" \\\\\n"));
    if (result.trimmed().isEmpty()) {
        return {{}, QStringLiteral("structural_fallback"), true,
                QStringLiteral("No formula symbols were recognized offline")};
    }
    return {result, QStringLiteral("structural_fallback"), true, {}};
}

OfflineLatexRecognitionResult
recognizeOfflineLatex(const QImage& image, const ScreenshotOcrPresentation* ocrFallback,
                      const QRectF& canvasRect, const OfflineLatexModelPaths& models,
                      const std::atomic_bool* cancelled) {
    if (isCancelled(cancelled)) {
        return {{}, {}, false, QStringLiteral("Cancelled")};
    }
    if (image.isNull()) {
        return {{}, {}, false,
                QStringLiteral("No screenshot image is available for offline LaTeX recognition")};
    }
    const OfflineLatexModelPaths resolved =
        models.hasOnnxModel() ? models : discoverOfflineLatexModels();
    if (resolved.hasOnnxModel()) {
        auto onnxResult = runOnnxEncoderDecoderLatex(image, resolved, cancelled);
        if (onnxResult.succeeded() || isCancelled(cancelled)) {
            return onnxResult;
        }
        if (ocrFallback == nullptr) {
            return onnxResult;
        }
    }
    if (ocrFallback != nullptr) {
        return reconstructOfflineLatexFromOcr(image, *ocrFallback, canvasRect);
    }
    return {{}, QStringLiteral("onnx_encoder_decoder"), false,
            QStringLiteral("Offline LaTeX ONNX model is not installed")};
}

} // namespace snow_shot::presentation
#endif
