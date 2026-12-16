#pragma once

// 防止 Windows.h 的 min/max 宏破坏 OpenCV 头文件中的 std::min/std::max
// （主程序因 Qt 头文件已定义 NOMINMAX 而幸免；独立测试程序必须在此定义）
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <opencv2/core.hpp>
#include <QImage>
#include "FlowRuntimeStats.h"

namespace HalconCpp {
class HImage;
}

namespace OpencvUtil {

/// OP-070：可选的 HImage↔Mat 转换画像。默认关闭；关闭时每次转换只多一次原子读。
/// 开启后按微秒记录样本（由调用方汇总分位数），用于区分节点耗时里的转换/拷贝成本。
void setConversionProfilingEnabled(bool enabled);
bool conversionProfilingEnabled();
/// 线程安全地取一份原始画像副本（仅开启期间有样本）。
PhaseProfile conversionPhaseProfile();
/// OP-070 细分：按方向分别取画像副本（键为 ASCII：himage_to_mat / mat_to_himage）。
/// 与 conversionPhaseProfile() 合计口径同时记录；仅开启期间有样本。
QHash<QString, PhaseProfile> conversionDirectionProfiles();

/// OP-070 分配/复制细项：转换内部显式拷贝/分配阶段画像（仅开启期间有样本）。
/// 阶段键（ASCII）：himage_to_mat_copy（clone/cv::merge）、mat_to_himage_split（cv::split）、
/// mat_to_himage_gen（GenImage1/GenImage3）。深度转换/非连续 clone 不计入这些阶段。
QHash<QString, PhaseProfile> conversionCopyProfiles();

/// 与 conversionCopyProfiles() 同键的分配/拷贝字节核算（逻辑缓冲口径）：
/// allocations 为新分配缓冲个数（split 按 3 个平面计），allocatedBytes/copiedBytes 为字节数。
struct ConversionCopyAccounting {
    quint64 allocations = 0;
    quint64 allocatedBytes = 0;
    quint64 copiedBytes = 0;
};
QHash<QString, ConversionCopyAccounting> conversionCopyAccounting();

/// 清空合计、方向、拷贝阶段画像与分配/拷贝核算。
void resetConversionPhaseProfile();

/// HALCON HImage → cv::Mat（单通道/三通道 8bit；其他类型转为 CV_8U）
/// 替换版环境下 HALCON 图像层已实测正常（GetImagePointer1/3 读写一致）。
/// 返回的 Mat 是**深拷贝**（r19 P1-10 修正注释：原写"共享内存"，实现是 clone）。
/// 三通道走 cv::merge（SIMD），仍是拷贝——HALCON 平面与 OpenCV 交织布局不同，无法零拷贝。
cv::Mat himageToMat(const HalconCpp::HImage &img);

/// cv::Mat → HALCON HImage（8bit 单/三通道；其他类型先转换）
HalconCpp::HImage matToHimage(const cv::Mat &mat);

/// 判断 HALCON 图像是否可用（含像素指针校验），用于桥接失败时的日志
bool isImageValid(const HalconCpp::HImage &img);

/// 非 8 位输入的显式策略（2026-10-25 复核 P2）：桥接修好后会如实返回 CV_16U（Mono10/12/16），
/// 而阈值的 0-255 区间、`at<uchar>` 访问、Tesseract/ZXing 的 8 位入口都按 8 位写死——不拦就是
/// 静默错值。本判据只放行 8 位（单/三通道），其余一律返回 false 并在 `why` 里给出可直接照做的
/// 建议（前级接「类型转换」）。**不在这里偷偷缩放**：缩放比例取决于相机位深与用途，猜错比拒绝更糟。
bool requireGray8(const cv::Mat &mat, QString *why);

/// 将灰度掩膜（白=保留）按最近邻缩放到 bin 尺寸后做按位与
void applyGrayMask(cv::Mat &bin, const QImage &mask);

/// 允许处理区域（255=允许）：矩形 ROI（宽高 <=0 表示全图）+ 编辑掩膜（白=允许）。
/// 多个图像处理算子共用同一个 ROI/掩膜口径。
cv::Mat allowedMask(const cv::Size &size, const cv::Rect &roiRect, const QImage &mask);

/// ROI 与图像是否有交集：未指定 ROI（宽或高 <=0）视为通过；指定了却完全越界时
/// 返回 false 并写 why（不得静默退化成全图/原图）。
bool roiOverlapsImage(const cv::Size &size, const cv::Rect &roiRect, QString *why);

/// ROI/掩膜外保留原图：把 processed 中 allowed=0 的像素替换为 src 的原值。
void keepOriginalOutside(cv::Mat &processed, const cv::Mat &src, const cv::Mat &allowed);

/// VM 仿射变换口径：锁定时输出保持原尺寸；不锁定时扩展画布容纳完整结果。
/// interpIdx 0=最近邻 1=双线性；extensionType 0=常量填充 1=邻近复制。
cv::Mat warpAffineVm(const cv::Mat &src, cv::Mat m, bool lockSize,
                     int interpIdx, int extensionType, int fillValue);

/// 对齐结果（节点直接把这些值写进参数供回显与排查）
struct AlignInfo {
    bool applied = false;
    double dx = 0.0;
    double dy = 0.0;
    double angle = 0.0;      ///< 估计旋转角（度，正值=逆时针，沿用 getRotationMatrix2D 约定）
    double response = 0.0;   ///< 相位相关置信度
};

/// 把当前图对回参考图（G-P1-1 起用于黄金差影，G-P1-2 复用于异常检测）。
/// `mode`：0=不对齐 / 1=平移 / 2=平移+旋转。
/// `aligned` 一定拿到与 `cur` 同尺寸的图；闸门未通过（低置信度、位移超限、尺寸不符）时
/// 就是 `cur` 的拷贝而**不做任何变换**——低纹理图上"乱移"比"不移"危险得多（不移只是漏对齐，
/// 乱移会把整圈轮廓点亮成缺陷）。
AlignInfo alignToReference(const cv::Mat &ref, const cv::Mat &cur, int mode,
                           int maxShift, double minResponse, double angleRangeDeg,
                           cv::Mat &aligned);

} // namespace OpencvUtil
