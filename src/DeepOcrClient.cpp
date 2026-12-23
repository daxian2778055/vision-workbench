#include "DeepOcrClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QMutex>
#include <QMutexLocker>

#include <opencv2/core.hpp>

namespace {

constexpr const char *kPluginBaseName = "vfp_deepocr_halcon";

using RecognizeFn = char *(*)(const unsigned char *data, int width, int height,
                               int channels, int depth, int step,
                               const char *mode, const char *runtime);
using FreeFn = void (*)(char *text);

QString pluginFileName()
{
#ifdef Q_OS_WIN
    return QStringLiteral("%1.dll").arg(QLatin1String(kPluginBaseName));
#elif defined(Q_OS_MAC)
    return QStringLiteral("lib%1.dylib").arg(QLatin1String(kPluginBaseName));
#else
    return QStringLiteral("lib%1.so").arg(QLatin1String(kPluginBaseName));
#endif
}

/// 候选路径按优先级：显式环境变量 → 程序目录 → 当前目录 → 开发期 dist 目录。
QStringList candidatePaths()
{
    QStringList paths;
    const QString envPath = qEnvironmentVariable("VFP_DEEPOCR_PLUGIN");
    if (!envPath.trimmed().isEmpty()) {
        const QFileInfo fi(envPath);
        paths << (fi.isDir() ? QDir(envPath).filePath(pluginFileName()) : envPath);
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        paths << QDir(appDir).filePath(pluginFileName());
        // build/bin/<config> → 源码根/dist/VisionFlowPlatform
        const QString devDist = QDir(appDir).filePath(QStringLiteral("../../../dist/VisionFlowPlatform"));
        paths << QDir(devDist).filePath(pluginFileName());
    }
    paths << QDir::current().filePath(pluginFileName());
    paths.removeDuplicates();
    return paths;
}

QString modeToPluginString(const QString &mode)
{
    return mode.isEmpty() ? QStringLiteral("auto") : mode;
}

struct PluginState {
    QMutex mutex;
    QLibrary *library = nullptr;
    RecognizeFn recognize = nullptr;
    FreeFn freeText = nullptr;
    QString lastError;
};

PluginState &pluginState()
{
    static PluginState state;
    return state;
}

/// 加载失败时不缓存失败状态：现场可能在进程运行期间补装插件/HALCON。
bool ensurePluginLoaded(QString *error)
{
    PluginState &state = pluginState();
    QMutexLocker<QMutex> lock(&state.mutex);
    if (state.library && state.library->isLoaded() && state.recognize && state.freeText)
        return true;

    const QStringList candidates = candidatePaths();
    for (const QString &path : candidates) {
        if (!QFileInfo::exists(path))
            continue;
        auto *lib = new QLibrary(path);
        if (!lib->load()) {
            state.lastError = QStringLiteral("加载 %1 失败: %2").arg(path, lib->errorString());
            delete lib;
            continue;
        }
        auto rec = reinterpret_cast<RecognizeFn>(lib->resolve("vfp_deepocr_recognize"));
        auto rel = reinterpret_cast<FreeFn>(lib->resolve("vfp_deepocr_free"));
        if (!rec || !rel) {
            state.lastError = QStringLiteral("插件 %1 缺少导出符号（vfp_deepocr_recognize/vfp_deepocr_free）")
                                  .arg(path);
            lib->unload();
            delete lib;
            continue;
        }
        if (state.library) {
            state.library->unload();
            delete state.library;
        }
        state.library = lib;
        state.recognize = rec;
        state.freeText = rel;
        state.lastError.clear();
        return true;
    }

    if (state.lastError.isEmpty()) {
        state.lastError = QStringLiteral("未找到 DeepOCR 插件 %1（搜索路径: %2）")
                              .arg(pluginFileName(), candidates.join(QStringLiteral("; ")));
    }
    if (error)
        *error = state.lastError;
    return false;
}

} // namespace

namespace DeepOcrClient {

QString pluginPath()
{
    const QStringList candidates = candidatePaths();
    for (const QString &path : candidates) {
        if (QFileInfo::exists(path) && QFileInfo(path).isFile())
            return path;
    }
    return candidates.isEmpty() ? QString() : candidates.first();
}

bool isPluginAvailable(QString *detail)
{
    const QString path = pluginPath();
    if (!path.isEmpty() && QFileInfo::exists(path)) {
        if (detail)
            *detail = QStringLiteral("DeepOCR 插件文件存在：%1（仅执行 DeepOCR 时按需加载 HALCON）").arg(path);
        return true;
    }
    if (detail)
        *detail = QStringLiteral("未找到 DeepOCR 插件 %1").arg(pluginFileName());
    return false;
}

DeepOcrRawResult recognize(const ImageFrame &image, const QString &mode, const QString &runtime)
{
    DeepOcrRawResult result;
    if (!image.IsInitialized()) {
        result.error = QStringLiteral("DeepOCR 插件调用失败：输入图像为空");
        return result;
    }
    cv::Mat src = image.mat();
    if (!src.isContinuous())
        src = src.clone();
    if (src.depth() != CV_8U && src.depth() != CV_16U && src.depth() != CV_32F) {
        result.error = QStringLiteral("DeepOCR 插件不支持当前像素深度（仅 8U/16U/32F）");
        return result;
    }
    if (src.channels() != 1 && src.channels() != 3) {
        result.error = QStringLiteral("DeepOCR 插件仅支持单通道或三通道图像（当前 %1 通道）")
                           .arg(src.channels());
        return result;
    }

    QString loadError;
    if (!ensurePluginLoaded(&loadError)) {
        result.error = QStringLiteral("DeepOCR 插件不可用（非 OCR 主程序不加载 HALCON）: %1")
                           .arg(loadError);
        return result;
    }

    PluginState &state = pluginState();
    RecognizeFn rec = nullptr;
    FreeFn rel = nullptr;
    {
        QMutexLocker<QMutex> lock(&state.mutex);
        rec = state.recognize;
        rel = state.freeText;
    }
    if (!rec || !rel) {
        result.error = QStringLiteral("DeepOCR 插件尚未就绪");
        return result;
    }

    const QByteArray modeBytes = modeToPluginString(mode).toUtf8();
    const QByteArray runtimeBytes = (runtime.isEmpty() ? QStringLiteral("cpu") : runtime).toUtf8();
    char *rawJson = rec(src.data, src.cols, src.rows, src.channels(), src.depth(),
                        static_cast<int>(src.step), modeBytes.constData(), runtimeBytes.constData());
    if (!rawJson) {
        result.error = QStringLiteral("DeepOCR 插件返回空结果");
        return result;
    }
    const QByteArray payload(rawJson);
    rel(rawJson);

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        result.error = QStringLiteral("DeepOCR 插件结果 JSON 解析失败: %1")
                           .arg(parseError.errorString());
        return result;
    }
    const QJsonObject obj = doc.object();
    if (!obj.value(QStringLiteral("ok")).toBool()) {
        result.error = obj.value(QStringLiteral("error")).toString();
        if (result.error.isEmpty())
            result.error = QStringLiteral("DeepOCR 插件未给出失败原因");
        return result;
    }
    result.hasDict = obj.value(QStringLiteral("hasDict")).toBool();
    result.hasWordKey = obj.value(QStringLiteral("hasWordKey")).toBool();
    result.hasConfidence = obj.value(QStringLiteral("hasConfidence")).toBool();
    const QJsonArray words = obj.value(QStringLiteral("words")).toArray();
    for (const QJsonValue &v : words)
        result.words << v.toString();
    const QJsonArray confs = obj.value(QStringLiteral("confidences")).toArray();
    result.confidences.reserve(confs.size());
    for (const QJsonValue &v : confs)
        result.confidences.append(v.toDouble());
    result.ok = true;
    return result;
}

} // namespace DeepOcrClient
