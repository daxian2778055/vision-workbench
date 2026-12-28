#pragma once

// 防止 Windows.h 的 min/max 宏破坏 OpenCV 头文件中的 std::min/std::max
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <opencv2/core.hpp>
#include <QImage>
#include "FlowRuntimeStats.h"
#include "ImageFrame.h"

namespace OpencvUtil {

/// 可选的 ImageFrame↔Mat 转换画像。默认关闭；关闭时每次转换只多一次原子读。
/// 开启后按微秒记录样本（由调用方汇总分位数），用于区分节点耗时里的转换/拷贝成本。
void setConversionProfilingEnabled(bool enabled);
bool conversionProfilingEnabled();
/// 线程安全地取一份原始画像副本（仅开启期间有样本）。
PhaseProfile conversionPhaseProfile();
/// 按方向分别取画像副本（键为 ASCII：image_to_mat / mat_to_image）。
QHash<QString, PhaseProfile> conversionDirectionProfiles();
/// 分配/复制细项画像（仅开启期间有样本）。
/// 阶段键（ASCII）：image_to_mat_copy（imageToMat 的 clone）、image_to_mat_view（只读视图调用）。
QHash<QString, PhaseProfile> conversionCopyProfiles();

/// 与 conversionCopyProfiles() 同键的分配/拷贝字节核算（逻辑缓冲口径）。
struct ConversionCopyAccounting {
    quint64 allocations = 0;
    quint64 allocatedBytes = 0;
    quint64 copiedBytes = 0;
    quint64 calls = 0;   ///< 调用次数（视图阶段用：allocations 恒 0，只累计调用）
};
QHash<QString, ConversionCopyAccounting> conversionCopyAccounting();

/// 清空合计、方向、拷贝阶段画像与分配/拷贝核算。
void resetConversionPhaseProfile();

/// ImageFrame → cv::Mat：返回**深拷贝**，保证下游就地修改不会污染已发布输入帧。
/// 仅用于需要独立工作副本的节点（就地改像素、画框、写掩膜）；只读算子用 imageToMatView。
cv::Mat imageToMat(const ImageFrame &img);

/// ImageFrame → 只读视图（不复制像素）：与 imageToMat 同口径，单/三通道以外返回空矩阵。
/// 返回的引用指向 img 内部矩阵；调用方不得借它修改已发布帧（需要改像素请显式 clone）。
const cv::Mat &imageToMatView(const ImageFrame &img);

/// cv::Mat → ImageFrame：引用计数浅包装（不复制像素）。
/// 调用方发布后不得再就地修改原 Mat。
ImageFrame matToImage(const cv::Mat &mat);

/// 判断图像帧是否可用（非空且有像素指针）。
bool isImageValid(const ImageFrame &img);

/// ImageFrame → QImage（像素独立拷贝，UI 线程可安全持有；不支持的格式返回空 QImage）。
QImage imageToQImage(const ImageFrame &img);

/// WS-22：ImageFrame → 显示用 QImage（按 targetSize 等比缩小、不放大；彩色输出 Format_RGB32、
/// 灰度输出 Format_Grayscale8，便于界面线程直接贴图）。16 位灰度按帧信息里的有效位深换算。
/// 供后台转换线程调用；不支持的格式返回空 QImage。
QImage imageToDisplayQImage(const ImageFrame &img, const QSize &targetSize);

/// 非 8 位输入的显式策略：只放行 8 位单/三通道，其余返回 false 并在 why 给出建议。
bool requireGray8(const cv::Mat &mat, QString *why);

/// 将灰度掩膜（白=保留）按最近邻缩放到 bin 尺寸后做按位与
void applyGrayMask(cv::Mat &bin, const QImage &mask);

/// 允许处理区域（255=允许）：矩形 ROI（宽高 <=0 表示全图）+ 编辑掩膜（白=允许）。
cv::Mat allowedMask(const cv::Size &size, const cv::Rect &roiRect, const QImage &mask);

/// ROI 与图像是否有交集：未指定 ROI（宽或高 <=0）视为通过；指定了却完全越界时返回 false。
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
AlignInfo alignToReference(const cv::Mat &ref, const cv::Mat &cur, int mode,
                           int maxShift, double minResponse, double angleRangeDeg,
                           cv::Mat &aligned);

} // namespace OpencvUtil
