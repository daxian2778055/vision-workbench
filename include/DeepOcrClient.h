#pragma once

// ADR-20261223：DeepOCR 是产品内唯一允许触碰 HALCON 运行库的能力。
// 核心只通过本纯 Qt/ImageFrame 客户端按需加载独立插件 vfp_deepocr_halcon，
// 不包含任何 HALCON 头文件、类型或链接依赖；非 OCR 路径绝不调用本模块。

#include <QString>
#include <QStringList>
#include <QVector>
#include "ImageFrame.h"

/// 插件返回的原始识别结果（过滤/拼接由核心节点负责，保持旧节点口径）。
struct DeepOcrRawResult {
    bool ok = false;
    QString error;
    bool hasDict = false;        ///< HALCON 结果 dict 是否存在
    bool hasWordKey = false;     ///< dict 是否含 word 数组
    bool hasConfidence = false;  ///< dict 是否含与 word 等长的 confidence 数组
    QStringList words;
    QVector<double> confidences;
};

namespace DeepOcrClient {

/// 插件文件路径（只做路径解析与文件存在检查，不加载 DLL/HALCON）。
QString pluginPath();
/// 插件文件是否存在于可搜索路径（不加载运行库）。
bool isPluginAvailable(QString *detail = nullptr);

/// 按需加载插件并执行一次 DeepOCR；插件或 HALCON 运行库缺失时返回 ok=false 且 error 可读。
DeepOcrRawResult recognize(const ImageFrame &image, const QString &mode, const QString &runtime);

} // namespace DeepOcrClient
