#pragma once

#include <QString>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include <vector>

/// 图像文件读写的唯一入口。
///
/// cv::imwrite / cv::imread 在 Windows 上按 ANSI 代码页解释路径：喂 UTF-8 时中文目录直接失败，
/// 只有文件名含中文时则写到乱码文件名并返回成功。工位电脑的方案目录、产品名常含中文，
/// 因此产品代码一律走这里：路径由 Qt 按 Unicode 处理，OpenCV 只负责编解码。
namespace ImageFileIO {

/// 按扩展名编码并写盘。失败返回 false，why 给出可读原因；不向外抛 OpenCV 异常。
/// 目标已存在时原子替换（失败保留原文件）；目标不存在时直接新建，失败不留下半张图。
/// encodeParams 同 cv::imencode（如 JPEG 质量），留空用默认。
bool write(const QString &path, const cv::Mat &image, QString *why = nullptr,
           const std::vector<int> &encodeParams = {});

/// 读取并解码；失败返回空 Mat，why 给出可读原因。flags 同 cv::ImreadModes。
cv::Mat read(const QString &path, int flags = cv::IMREAD_COLOR, QString *why = nullptr);

/// 命名规则 %n 自动序号用尽（1~99999 均被占用）时的统一判红原因。
/// 「输出图像」与「写入文件」共用同一文案，避免两处漂移。
QString nameSequenceExhaustedReason();

} // namespace ImageFileIO
