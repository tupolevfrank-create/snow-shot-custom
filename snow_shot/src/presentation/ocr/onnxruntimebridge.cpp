// SPDX-License-Identifier: GPL-3.0-or-later
#include "onnxruntimebridge_p.h"

#ifdef _MSC_VER
#pragma warning(push, 0)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#include "third_party/onnxruntime_c_api.h"
#ifdef _MSC_VER
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QStandardPaths>

#include <algorithm>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <utility>

namespace snow_shot::presentation::ocr {
namespace {

using OrtGetApiBaseFn = const OrtApiBase*(ORT_API_CALL*)();

QString platformLibraryFileName() {
#if defined(Q_OS_WIN)
    return QStringLiteral("onnxruntime.dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("libonnxruntime.dylib");
#else
    return QStringLiteral("libonnxruntime.so");
#endif
}

QString consumeStatus(const OrtApi* api, OrtStatus* status) {
    if (status == nullptr) {
        return {};
    }
    const char* message = api != nullptr ? api->GetErrorMessage(status) : nullptr;
    const QString text = message != nullptr ? QString::fromUtf8(message)
                                            : QStringLiteral("ONNX Runtime operation failed");
    if (api != nullptr) {
        api->ReleaseStatus(status);
    }
    return text;
}

bool computeElementCount(const std::vector<int64_t>& shape, size_t* outCount) {
    if (outCount == nullptr || shape.empty()) {
        return false;
    }
    size_t total = 1;
    for (int64_t dim : shape) {
        if (dim < 0) {
            return false;
        }
        const auto udim = static_cast<size_t>(dim);
        if (udim != 0 && total > (std::numeric_limits<size_t>::max() / udim)) {
            return false;
        }
        total *= udim;
    }
    *outCount = total;
    return true;
}

} // namespace

struct OnnxRuntimeLibrary::Impl {
    QLibrary library;
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtMemoryInfo* cpuMemoryInfo = nullptr;
    OrtAllocator* defaultAllocator = nullptr;

    ~Impl() {
        if (api != nullptr) {
            if (cpuMemoryInfo != nullptr) {
                api->ReleaseMemoryInfo(cpuMemoryInfo);
                cpuMemoryInfo = nullptr;
            }
            if (env != nullptr) {
                api->ReleaseEnv(env);
                env = nullptr;
            }
        }
    }
};

struct OnnxSession::Impl {
    std::shared_ptr<OnnxRuntimeLibrary::Impl> runtime;
    OrtSession* session = nullptr;
    QStringList inputNames;
    QStringList outputNames;

    ~Impl() {
        if (runtime != nullptr && runtime->api != nullptr && session != nullptr) {
            runtime->api->ReleaseSession(session);
            session = nullptr;
        }
    }
};

OnnxSession::OnnxSession(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
OnnxSession::~OnnxSession() = default;
OnnxSession::OnnxSession(OnnxSession&&) noexcept = default;
OnnxSession& OnnxSession::operator=(OnnxSession&&) noexcept = default;

bool OnnxSession::isValid() const {
    return m_impl != nullptr && m_impl->runtime != nullptr && m_impl->runtime->api != nullptr &&
           m_impl->session != nullptr;
}

QStringList OnnxSession::inputNames() const {
    return m_impl != nullptr ? m_impl->inputNames : QStringList{};
}

QStringList OnnxSession::outputNames() const {
    return m_impl != nullptr ? m_impl->outputNames : QStringList{};
}

bool OnnxSession::run(const QVector<OnnxTensor>& inputs, const QStringList& requestedOutputs,
                      QVector<OnnxTensor>* outputs, QString* error) const {
    if (!isValid() || outputs == nullptr || inputs.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX session or input tensors are invalid");
        }
        return false;
    }
    const OrtApi* api = m_impl->runtime->api;
    const QStringList outputList =
        requestedOutputs.isEmpty() ? m_impl->outputNames : requestedOutputs;
    if (outputList.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX session has no declared outputs");
        }
        return false;
    }

    std::vector<QByteArray> inputNameBytes;
    std::vector<const char*> inputNamePtrs;
    std::vector<OrtValue*> inputValues;
    inputNameBytes.reserve(static_cast<size_t>(inputs.size()));
    inputNamePtrs.reserve(static_cast<size_t>(inputs.size()));
    inputValues.reserve(static_cast<size_t>(inputs.size()));

    auto releaseInputs = [&]() {
        for (OrtValue* value : inputValues) {
            if (value != nullptr) {
                api->ReleaseValue(value);
            }
        }
        inputValues.clear();
    };

    for (const OnnxTensor& tensor : inputs) {
        if (!tensor.valid()) {
            releaseInputs();
            if (error != nullptr) {
                *error = QStringLiteral("Invalid ONNX input tensor: %1").arg(tensor.name);
            }
            return false;
        }
        OrtValue* value = nullptr;
        OrtStatus* status = nullptr;
        if (tensor.type == OnnxTensorElementType::Float32) {
            status = api->CreateTensorWithDataAsOrtValue(
                m_impl->runtime->cpuMemoryInfo,
                const_cast<float*>(tensor.floatData.data()),
                tensor.floatData.size() * sizeof(float), tensor.shape.data(),
                tensor.shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &value);
        } else {
            status = api->CreateTensorWithDataAsOrtValue(
                m_impl->runtime->cpuMemoryInfo,
                const_cast<int64_t*>(tensor.int64Data.data()),
                tensor.int64Data.size() * sizeof(int64_t), tensor.shape.data(),
                tensor.shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &value);
        }
        if (status != nullptr || value == nullptr) {
            releaseInputs();
            if (error != nullptr) {
                *error = consumeStatus(api, status);
            } else if (status != nullptr) {
                api->ReleaseStatus(status);
            }
            return false;
        }
        inputNameBytes.push_back(tensor.name.toUtf8());
        inputNamePtrs.push_back(inputNameBytes.back().constData());
        inputValues.push_back(value);
    }

    std::vector<QByteArray> outputNameBytes;
    std::vector<const char*> outputNamePtrs;
    std::vector<OrtValue*> outputValues(static_cast<size_t>(outputList.size()), nullptr);
    outputNameBytes.reserve(static_cast<size_t>(outputList.size()));
    outputNamePtrs.reserve(static_cast<size_t>(outputList.size()));
    for (const QString& name : outputList) {
        outputNameBytes.push_back(name.toUtf8());
        outputNamePtrs.push_back(outputNameBytes.back().constData());
    }

    auto releaseOutputs = [&]() {
        for (OrtValue* value : outputValues) {
            if (value != nullptr) {
                api->ReleaseValue(value);
            }
        }
        outputValues.clear();
    };

    OrtStatus* runStatus = api->Run(m_impl->session, nullptr, inputNamePtrs.data(),
                                    inputValues.data(), inputValues.size(),
                                    outputNamePtrs.data(), outputNamePtrs.size(),
                                    outputValues.data());
    releaseInputs();
    if (runStatus != nullptr) {
        releaseOutputs();
        if (error != nullptr) {
            *error = consumeStatus(api, runStatus);
        } else {
            api->ReleaseStatus(runStatus);
        }
        return false;
    }

    QVector<OnnxTensor> results;
    results.reserve(outputList.size());
    for (qsizetype i = 0; i < outputList.size(); ++i) {
        OrtValue* outValue = outputValues[static_cast<size_t>(i)];
        if (outValue == nullptr) {
            releaseOutputs();
            if (error != nullptr) {
                *error = QStringLiteral("ONNX model returned null output tensor: %1")
                             .arg(outputList.at(i));
            }
            return false;
        }
        OrtTensorTypeAndShapeInfo* typeInfo = nullptr;
        OrtStatus* infoStatus = api->GetTensorTypeAndShape(outValue, &typeInfo);
        if (infoStatus != nullptr || typeInfo == nullptr) {
            releaseOutputs();
            if (error != nullptr) {
                *error = consumeStatus(api, infoStatus);
            } else if (infoStatus != nullptr) {
                api->ReleaseStatus(infoStatus);
            }
            return false;
        }
        ONNXTensorElementDataType elemType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
        size_t dimCount = 0;
        OrtStatus* typeStatus = api->GetTensorElementType(typeInfo, &elemType);
        OrtStatus* dimStatus =
            typeStatus == nullptr ? api->GetDimensionsCount(typeInfo, &dimCount) : nullptr;
        std::vector<int64_t> dims(dimCount, 0);
        OrtStatus* shapeStatus =
            (typeStatus == nullptr && dimStatus == nullptr && dimCount > 0)
                ? api->GetDimensions(typeInfo, dims.data(), dimCount)
                : nullptr;
        api->ReleaseTensorTypeAndShapeInfo(typeInfo);
        if (typeStatus != nullptr || dimStatus != nullptr || shapeStatus != nullptr) {
            releaseOutputs();
            if (error != nullptr) {
                *error = consumeStatus(api, typeStatus != nullptr
                                                ? typeStatus
                                                : (dimStatus != nullptr ? dimStatus : shapeStatus));
            } else {
                if (typeStatus != nullptr)
                    api->ReleaseStatus(typeStatus);
                if (dimStatus != nullptr)
                    api->ReleaseStatus(dimStatus);
                if (shapeStatus != nullptr)
                    api->ReleaseStatus(shapeStatus);
            }
            return false;
        }
        size_t elementCount = 0;
        if (!computeElementCount(dims, &elementCount)) {
            releaseOutputs();
            if (error != nullptr) {
                *error = QStringLiteral("ONNX output tensor has invalid dimensions");
            }
            return false;
        }

        OnnxTensor outTensor;
        outTensor.name = outputList.at(i);
        outTensor.shape = std::move(dims);
        if (elemType == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
            outTensor.type = OnnxTensorElementType::Float32;
            float* raw = nullptr;
            OrtStatus* dataStatus =
                api->GetTensorMutableData(outValue, reinterpret_cast<void**>(&raw));
            if (dataStatus != nullptr || (elementCount > 0 && raw == nullptr)) {
                releaseOutputs();
                if (error != nullptr) {
                    *error = consumeStatus(api, dataStatus);
                } else if (dataStatus != nullptr) {
                    api->ReleaseStatus(dataStatus);
                }
                return false;
            }
            outTensor.floatData.assign(raw, raw + elementCount);
        } else if (elemType == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) {
            outTensor.type = OnnxTensorElementType::Int64;
            int64_t* raw = nullptr;
            OrtStatus* dataStatus =
                api->GetTensorMutableData(outValue, reinterpret_cast<void**>(&raw));
            if (dataStatus != nullptr || (elementCount > 0 && raw == nullptr)) {
                releaseOutputs();
                if (error != nullptr) {
                    *error = consumeStatus(api, dataStatus);
                } else if (dataStatus != nullptr) {
                    api->ReleaseStatus(dataStatus);
                }
                return false;
            }
            outTensor.int64Data.assign(raw, raw + elementCount);
        } else {
            releaseOutputs();
            if (error != nullptr) {
                *error = QStringLiteral("Unsupported ONNX output element type (%1)")
                             .arg(static_cast<int>(elemType));
            }
            return false;
        }
        results.push_back(std::move(outTensor));
    }

    releaseOutputs();
    *outputs = std::move(results);
    return true;
}

OnnxRuntimeLibrary::OnnxRuntimeLibrary(std::shared_ptr<Impl> impl) : m_impl(std::move(impl)) {}
OnnxRuntimeLibrary::~OnnxRuntimeLibrary() = default;

QString OnnxRuntimeLibrary::findRuntimeLibrary(const QString& preferredDirectory,
                                               const QString& cacheRoot) {
    const QString fileName = platformLibraryFileName();
    QStringList candidateDirs;
    const QString envDir = qEnvironmentVariable("SNOW_SHOT_OFFLINE_MODELS_DIR").trimmed();
    if (!preferredDirectory.trimmed().isEmpty()) {
        candidateDirs.push_back(preferredDirectory);
        candidateDirs.push_back(QDir(preferredDirectory).filePath(QStringLiteral("..")));
    }
    if (!envDir.isEmpty()) {
        candidateDirs.push_back(envDir);
        candidateDirs.push_back(QDir(envDir).filePath(QStringLiteral("runtime")));
    }
    if (!cacheRoot.trimmed().isEmpty()) {
        candidateDirs.push_back(QDir(cacheRoot).filePath(QStringLiteral("offline_models")));
        candidateDirs.push_back(
            QDir(cacheRoot).filePath(QStringLiteral("offline_models/runtime")));
    }
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) {
        candidateDirs.push_back(QDir(appData).filePath(QStringLiteral("offline_models")));
        candidateDirs.push_back(QDir(appData).filePath(QStringLiteral("offline_models/runtime")));
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidateDirs.push_back(QDir(appDir).filePath(QStringLiteral("assets/offline_models")));
        candidateDirs.push_back(
            QDir(appDir).filePath(QStringLiteral("assets/offline_models/runtime")));
        candidateDirs.push_back(appDir);
    }

    for (const QString& dir : candidateDirs) {
        const QString path = QDir::cleanPath(QDir(dir).filePath(fileName));
        if (QFileInfo::exists(path) && QFileInfo(path).isFile()) {
            return path;
        }
    }
    return {};
}

std::shared_ptr<OnnxRuntimeLibrary>
OnnxRuntimeLibrary::load(const QString& explicitLibraryPath, QString* error) {
    static std::mutex cacheMutex;
    static QString cachedPath;
    static std::weak_ptr<OnnxRuntimeLibrary> cachedRuntime;

    const QString targetPath =
        explicitLibraryPath.trimmed().isEmpty() ? findRuntimeLibrary() : explicitLibraryPath;
    if (targetPath.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX Runtime library (%1) was not found")
                         .arg(platformLibraryFileName());
        }
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(cacheMutex);
    if (cachedPath == targetPath) {
        if (auto existing = cachedRuntime.lock()) {
            return existing;
        }
    }

    auto impl = std::make_shared<Impl>();
    impl->library.setFileName(targetPath);
    if (!impl->library.load()) {
        if (error != nullptr) {
            *error = QStringLiteral("Unable to load ONNX Runtime library (%1): %2")
                         .arg(targetPath, impl->library.errorString());
        }
        return nullptr;
    }

    auto getApiBase = reinterpret_cast<OrtGetApiBaseFn>(impl->library.resolve("OrtGetApiBase"));
    if (getApiBase == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX Runtime library does not export OrtGetApiBase");
        }
        return nullptr;
    }
    const OrtApiBase* apiBase = getApiBase();
    if (apiBase == nullptr || apiBase->GetApi == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX Runtime OrtGetApiBase returned null");
        }
        return nullptr;
    }
    impl->api = apiBase->GetApi(ORT_API_VERSION);
    if (impl->api == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX Runtime library does not support API version %1")
                         .arg(ORT_API_VERSION);
        }
        return nullptr;
    }

    OrtStatus* status =
        impl->api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "snow_shot_offline", &impl->env);
    if (status != nullptr || impl->env == nullptr) {
        if (error != nullptr) {
            *error = consumeStatus(impl->api, status);
        } else if (status != nullptr) {
            impl->api->ReleaseStatus(status);
        }
        return nullptr;
    }
    status = impl->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault,
                                            &impl->cpuMemoryInfo);
    if (status != nullptr || impl->cpuMemoryInfo == nullptr) {
        if (error != nullptr) {
            *error = consumeStatus(impl->api, status);
        } else if (status != nullptr) {
            impl->api->ReleaseStatus(status);
        }
        return nullptr;
    }
    status = impl->api->GetAllocatorWithDefaultOptions(&impl->defaultAllocator);
    if (status != nullptr || impl->defaultAllocator == nullptr) {
        if (error != nullptr) {
            *error = consumeStatus(impl->api, status);
        } else if (status != nullptr) {
            impl->api->ReleaseStatus(status);
        }
        return nullptr;
    }

    auto runtime = std::shared_ptr<OnnxRuntimeLibrary>(new OnnxRuntimeLibrary(std::move(impl)));
    cachedPath = targetPath;
    cachedRuntime = runtime;
    return runtime;
}

std::unique_ptr<OnnxSession>
OnnxRuntimeLibrary::createSession(const QString& modelPath, int intraOpThreads,
                                  QString* error) const {
    if (m_impl == nullptr || m_impl->api == nullptr || m_impl->env == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX Runtime is not initialized");
        }
        return nullptr;
    }
    if (!QFileInfo::exists(modelPath) || !QFileInfo(modelPath).isFile()) {
        if (error != nullptr) {
            *error = QStringLiteral("ONNX model file does not exist: %1").arg(modelPath);
        }
        return nullptr;
    }

    const OrtApi* api = m_impl->api;
    OrtSessionOptions* options = nullptr;
    OrtStatus* status = api->CreateSessionOptions(&options);
    if (status != nullptr || options == nullptr) {
        if (error != nullptr) {
            *error = consumeStatus(api, status);
        } else if (status != nullptr) {
            api->ReleaseStatus(status);
        }
        return nullptr;
    }
    const auto releaseOptions = [&]() {
        if (options != nullptr) {
            api->ReleaseSessionOptions(options);
            options = nullptr;
        }
    };

    const int threads = std::clamp(intraOpThreads, 1, 8);
    if (OrtStatus* s = api->SetIntraOpNumThreads(options, threads); s != nullptr) {
        api->ReleaseStatus(s);
    }
    if (OrtStatus* s = api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_EXTENDED);
        s != nullptr) {
        api->ReleaseStatus(s);
    }

    OrtSession* session = nullptr;
#ifdef Q_OS_WIN
    const std::wstring nativePath = QDir::toNativeSeparators(modelPath).toStdWString();
    status = api->CreateSession(m_impl->env, nativePath.c_str(), options, &session);
#else
    const QByteArray nativePath = QFile::encodeName(modelPath);
    status = api->CreateSession(m_impl->env, nativePath.constData(), options, &session);
#endif
    releaseOptions();
    if (status != nullptr || session == nullptr) {
        if (error != nullptr) {
            *error = consumeStatus(api, status);
        } else if (status != nullptr) {
            api->ReleaseStatus(status);
        }
        return nullptr;
    }

    std::unique_ptr<OnnxSession::Impl> sessionImpl(new OnnxSession::Impl());
    sessionImpl->runtime = m_impl;
    sessionImpl->session = session;

    size_t inputCount = 0;
    size_t outputCount = 0;
    if (OrtStatus* s = api->SessionGetInputCount(session, &inputCount); s != nullptr) {
        if (error != nullptr) {
            *error = consumeStatus(api, s);
        } else {
            api->ReleaseStatus(s);
        }
        return nullptr;
    }
    if (OrtStatus* s = api->SessionGetOutputCount(session, &outputCount); s != nullptr) {
        if (error != nullptr) {
            *error = consumeStatus(api, s);
        } else {
            api->ReleaseStatus(s);
        }
        return nullptr;
    }

    for (size_t i = 0; i < inputCount; ++i) {
        char* rawName = nullptr;
        if (OrtStatus* s =
                api->SessionGetInputName(session, i, m_impl->defaultAllocator, &rawName);
            s != nullptr || rawName == nullptr) {
            if (error != nullptr) {
                *error = consumeStatus(api, s);
            } else if (s != nullptr) {
                api->ReleaseStatus(s);
            }
            return nullptr;
        }
        sessionImpl->inputNames.push_back(QString::fromUtf8(rawName));
        if (OrtStatus* freeStatus = api->AllocatorFree(m_impl->defaultAllocator, rawName);
            freeStatus != nullptr) {
            api->ReleaseStatus(freeStatus);
        }
    }
    for (size_t i = 0; i < outputCount; ++i) {
        char* rawName = nullptr;
        if (OrtStatus* s =
                api->SessionGetOutputName(session, i, m_impl->defaultAllocator, &rawName);
            s != nullptr || rawName == nullptr) {
            if (error != nullptr) {
                *error = consumeStatus(api, s);
            } else if (s != nullptr) {
                api->ReleaseStatus(s);
            }
            return nullptr;
        }
        sessionImpl->outputNames.push_back(QString::fromUtf8(rawName));
        if (OrtStatus* freeStatus = api->AllocatorFree(m_impl->defaultAllocator, rawName);
            freeStatus != nullptr) {
            api->ReleaseStatus(freeStatus);
        }
    }

    return std::unique_ptr<OnnxSession>(new OnnxSession(std::move(sessionImpl)));
}

} // namespace snow_shot::presentation::ocr
