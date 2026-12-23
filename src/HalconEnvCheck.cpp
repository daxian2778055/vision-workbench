#include "HalconEnvCheck.h"
#include "DeepOcrClient.h"

namespace {

QString okDetail(const QString &pluginDetail)
{
    return QStringLiteral("DeepOCR 插件检查通过：%1\n"
                          "非 OCR 主程序与日常算法完全不加载 HALCON 运行库；"
                          "HALCON 仅在执行 DeepOCR 时由插件按需加载。")
        .arg(pluginDetail);
}

QString failDetail(const QString &err)
{
    return QStringLiteral("%1\n\n读取图像、显示、OpenCV 算法与通讯均不受影响；"
                          "仅 DeepOCR 节点会因插件缺失而显式判失败。")
        .arg(err);
}

} // namespace

HalconEnvStatus halconEnvironmentCheck(QString *detail)
{
    // ADR-20261223：本检查属于非 OCR 路径，绝不 LoadLibrary 插件/HALCON；
    // 只验证插件文件是否已部署，运行时可用性由 DeepOCR 首次执行时显式校验。
    QString pluginDetail;
    if (DeepOcrClient::isPluginAvailable(&pluginDetail)) {
        if (detail)
            *detail = okDetail(pluginDetail);
        return HalconEnvStatus::Ok;
    }
    if (detail)
        *detail = failDetail(pluginDetail);
    return HalconEnvStatus::Fatal;
}

HalconEnvStatus halconRuntimeProbe(QString *detail)
{
    return halconEnvironmentCheck(detail);
}
