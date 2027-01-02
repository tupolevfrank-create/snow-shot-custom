// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_OCR_ONNXRUNTIMEBRIDGE_P_H
#define SNOW_SHOT_PRESENTATION_OCR_ONNXRUNTIMEBRIDGE_P_H

#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <memory>
#include <vector>

namespace snow_shot::presentation::ocr {

enum class OnnxTensorElementType {
    Float32,
    Int64,
};

struct OnnxTensor {
    QString name;
    OnnxTensorElementType type = OnnxTensorElementType::Float32;
    std::vector<int64_t> shape;
    std::vector<float> floatData;
    std::vector<int64_t> int64Data;

    [[nodiscard]] bool valid() const {
        if (name.isEmpty() || shape.empty()) {
            return false;
        }
        int64_t count = 1;
        for (int64_t dim : shape) {
            if (dim < 0) {
                return false;
            }
            count *= dim;
        }
        if (type == OnnxTensorElementType::Float32) {
            return static_cast<int64_t>(floatData.size()) == count;
        }
        return static_cast<int64_t>(int64Data.size()) == count;
    }
};

class OnnxSession final {
  public:
    ~OnnxSession();
    OnnxSession(const OnnxSession&) = delete;
    OnnxSession& operator=(const OnnxSession&) = delete;
    OnnxSession(OnnxSession&&) noexcept;
    OnnxSession& operator=(OnnxSession&&) noexcept;

    [[nodiscard]] bool isValid() const;
    [[nodiscard]] QStringList inputNames() const;
    [[nodiscard]] QStringList outputNames() const;
    [[nodiscard]] bool run(const QVector<OnnxTensor>& inputs, const QStringList& requestedOutputs,
                           QVector<OnnxTensor>* outputs, QString* error) const;

  private:
    friend class OnnxRuntimeLibrary;
    struct Impl;
    explicit OnnxSession(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

class OnnxRuntimeLibrary final {
  public:
    ~OnnxRuntimeLibrary();
    OnnxRuntimeLibrary(const OnnxRuntimeLibrary&) = delete;
    OnnxRuntimeLibrary& operator=(const OnnxRuntimeLibrary&) = delete;

    [[nodiscard]] static std::shared_ptr<OnnxRuntimeLibrary>
    load(const QString& explicitLibraryPath, QString* error);
    [[nodiscard]] static QString findRuntimeLibrary(const QString& preferredDirectory = {},
                                                    const QString& cacheRoot = {});

    [[nodiscard]] std::unique_ptr<OnnxSession>
    createSession(const QString& modelPath, int intraOpThreads, QString* error) const;

  private:
    friend class OnnxSession;
    struct Impl;
    explicit OnnxRuntimeLibrary(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> m_impl;
};

} // namespace snow_shot::presentation::ocr

#endif // SNOW_SHOT_PRESENTATION_OCR_ONNXRUNTIMEBRIDGE_P_H
