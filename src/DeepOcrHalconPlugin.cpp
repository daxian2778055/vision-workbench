// ADR-20261223：唯一允许链接 HALCON 的产品编译单元。
// 编译为独立可选 DLL vfp_deepocr_halcon，仅在核心 DeepOcrNode/自检显式调用时
// 由 DeepOcrClient 通过 QLibrary 按需加载。边界只传原始像素缓冲与 UTF-8 JSON，
// 不跨 DLL 传递任何 HALCON 类型或 Qt 对象。

#include <QtCore/QCoreApplication>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMutex>
#include <QtCore/QMutexLocker>
#include <QtCore/QString>
#include <QtCore/QtGlobal>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <halconcpp/HalconCpp.h>

#include <cstring>
#include <vector>

using namespace HalconCpp;

namespace {

QMutex &deepOcrMutex()
{
    static QMutex mu;
    return mu;
}

/// 引擎按 mode|runtime 缓存（沿用旧 DeepOcrNode 的 r19 P1-7 修复口径）。
HTuple cachedDeepOcrUnlocked(const QString &mode, const QString &runtime)
{
    static QMap<QString, HTuple> s_engines;
    // 便携部署：仅在 DeepOCR 插件真正执行时自举 HALCONROOT（不污染非 OCR 启动路径）。
    // 已显式设置的环境变量优先，不覆盖。
    static bool envBootstrapped = false;
    if (!envBootstrapped) {
        envBootstrapped = true;
        if (qEnvironmentVariableIsEmpty("HALCONROOT") && QCoreApplication::instance()) {
            qputenv("HALCONROOT", QCoreApplication::applicationDirPath().toLocal8Bit());
        }
    }
    const QString key = mode + QLatin1Char('|') + runtime;
    const auto it = s_engines.constFind(key);
    if (it != s_engines.constEnd())
        return it.value();
    HTuple ocrH;
    CreateDeepOcr(HTuple("mode"), HTuple(mode.toUtf8().constData()), &ocrH);
    s_engines.insert(key, ocrH);
    return ocrH;
}

QString hExceptionText(const HException &e)
{
    return QString::fromStdString(e.ErrorMessage().Text());
}

char *allocJson(const QJsonObject &obj)
{
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    char *out = new char[static_cast<size_t>(bytes.size()) + 1];
    std::memcpy(out, bytes.constData(), static_cast<size_t>(bytes.size()));
    out[bytes.size()] = '\0';
    return out;
}

char *errorJson(const QString &message)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), false);
    obj.insert(QStringLiteral("error"), message);
    return allocJson(obj);
}

const char *halTypeForDepth(int depth)
{
    switch (depth) {
    case CV_8U:  return "byte";
    case CV_16U: return "uint2";
    case CV_32F: return "real";
    default:     return nullptr;
    }
}

/// 核心像素缓冲 → HALCON HImage（复制入 HALCON，调用期间核心缓冲保持有效）。
HImage matToHimage(const cv::Mat &mat)
{
    const char *halType = halTypeForDepth(mat.depth());
    if (!halType)
        return HImage();
    cv::Mat work = mat.isContinuous() ? mat : mat.clone();
    if (work.channels() == 1) {
        HImage img;
        GenImage1(&img, halType, work.cols, work.rows,
                  reinterpret_cast<Hlong>(work.data));
        return img;
    }
    if (work.channels() == 3) {
        // 核心 ImageFrame 为 BGR 交织；HALCON 三通道为 R/G/B 平面。
        std::vector<cv::Mat> planes;
        cv::split(work, planes);
        HImage img;
        GenImage3(&img, halType, work.cols, work.rows,
                  reinterpret_cast<Hlong>(planes[2].data),
                  reinterpret_cast<Hlong>(planes[1].data),
                  reinterpret_cast<Hlong>(planes[0].data));
        return img;
    }
    return HImage();
}

} // namespace

extern "C" __declspec(dllexport) char *vfp_deepocr_recognize(
    const unsigned char *data, int width, int height, int channels, int depth, int step,
    const char *modeUtf8, const char *runtimeUtf8)
{
    if (!data || width <= 0 || height <= 0 || step <= 0
        || (channels != 1 && channels != 3) || !halTypeForDepth(depth)) {
        return errorJson(QStringLiteral("DeepOCR 插件收到非法图像参数"));
    }
    const QString mode = QString::fromUtf8(modeUtf8 ? modeUtf8 : "auto");
    const QString runtime = QString::fromUtf8(runtimeUtf8 ? runtimeUtf8 : "cpu");

    try {
        const cv::Mat view(height, width, CV_MAKETYPE(depth, channels),
                           const_cast<unsigned char *>(data), static_cast<size_t>(step));
        const HImage input = matToHimage(view);
        if (!input.IsInitialized())
            return errorJson(QStringLiteral("DeepOCR 输入图像转换失败"));

        // 「取引擎 + 设置 runtime + 推理」同一临界区：HALCON DL 引擎句柄不保证线程安全。
        QMutexLocker<QMutex> locker(&deepOcrMutex());
        HTuple ocrH;
        try {
            ocrH = cachedDeepOcrUnlocked(mode, runtime);
        } catch (const HException &e) {
            return errorJson(QStringLiteral("DeepOCR 创建失败（需 HALCONROOT/dl 下的官方预训练模型）: %1")
                                 .arg(hExceptionText(e)));
        }
        try {
            SetDeepOcrParam(ocrH, "runtime", HTuple(runtime.toUtf8().constData()));
        } catch (const HException &e) {
            return errorJson(QStringLiteral("DeepOCR 设置 runtime 失败: %1").arg(hExceptionText(e)));
        }

        HTuple results;
        try {
            ApplyDeepOcr(input, ocrH, HTuple(mode.toUtf8().constData()), &results);
        } catch (const HException &e) {
            return errorJson(QStringLiteral("DeepOCR 推理失败: %1").arg(hExceptionText(e)));
        }

        bool hasDict = false;
        bool hasWordKey = false;
        bool hasConfidence = false;
        QJsonArray words;
        QJsonArray confidences;
        try {
            hasDict = results.Length() > 0;
            if (hasDict) {
                const HDict dict(results.H());
                hasWordKey = dict.GetDictParam("key_exists", "word").I() == 1;
                if (hasWordKey) {
                    const HTuple ws = dict.GetDictTuple("word");
                    HTuple cs;
                    const bool hasConfKey =
                        dict.GetDictParam("key_exists", "confidence").I() == 1;
                    if (hasConfKey)
                        cs = dict.GetDictTuple("confidence");
                    // 「结果里没有置信度」≠「置信度为 0」：recognition 模式实测不含 confidence。
                    hasConfidence = hasConfKey && cs.Length() == ws.Length() && ws.Length() > 0;
                    for (Hlong i = 0; i < ws.Length(); ++i) {
                        words.append(QString::fromStdString(ws[i].S().Text()));
                        if (hasConfidence)
                            confidences.append(cs[i].D());
                    }
                }
            }
        } catch (const HException &e) {
            return errorJson(QStringLiteral("OCR 结果解析失败: %1").arg(hExceptionText(e)));
        }

        QJsonObject obj;
        obj.insert(QStringLiteral("ok"), true);
        obj.insert(QStringLiteral("hasDict"), hasDict);
        obj.insert(QStringLiteral("hasWordKey"), hasWordKey);
        obj.insert(QStringLiteral("hasConfidence"), hasConfidence);
        obj.insert(QStringLiteral("words"), words);
        obj.insert(QStringLiteral("confidences"), confidences);
        return allocJson(obj);
    } catch (const HException &e) {
        return errorJson(QStringLiteral("DeepOCR 插件异常: %1").arg(hExceptionText(e)));
    } catch (const std::exception &e) {
        return errorJson(QStringLiteral("DeepOCR 插件异常: %1")
                             .arg(QString::fromUtf8(e.what())));
    } catch (...) {
        return errorJson(QStringLiteral("DeepOCR 插件未知异常"));
    }
}

extern "C" __declspec(dllexport) void vfp_deepocr_free(char *text)
{
    delete[] text;
}
