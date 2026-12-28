#include "OpencvUtil.h"
#include <opencv2/imgproc.hpp>
#include <QImage>
#include <algorithm>
#include <atomic>
#include <QMutex>
#include <QElapsedTimer>
#include <cmath>
#include <vector>

namespace OpencvUtil {

namespace {
void recordConversion(const QString &direction, qint64 us);
void recordCopyStage(const QString &stage, qint64 us, quint64 allocations, quint64 bytes);
void recordViewCall();

cv::Mat imageToMatImpl(const ImageFrame &img, bool profile)
{
    if (!img.isInitialized())
        return cv::Mat();
    const cv::Mat &src = img.mat();
    // 保持节点边界的显式失败契约：日常图像算法只接受单/三通道输入，
    // 2 通道或 4 通道以上返回空矩阵，由调用方判红并写明通道限制（不得静默截断通道）。
    if (src.channels() != 1 && src.channels() != 3)
        return cv::Mat();
    if (!profile)
        return src.clone();
    QElapsedTimer timer;
    timer.start();
    cv::Mat out = src.clone();
    const quint64 bytes = static_cast<quint64>(out.total()) * static_cast<quint64>(out.elemSize());
    recordCopyStage(QStringLiteral("image_to_mat_copy"),
                    timer.nsecsElapsed() / 1000, 1, bytes);
    return out;
}

ImageFrame matToImageImpl(const cv::Mat &mat)
{
    // 引用计数浅包装：不分配、不复制像素；Mat 生命周期由 cv::Mat 引用计数保证。
    if (mat.empty())
        return ImageFrame();
    return ImageFrame(mat);
}
} // namespace

bool requireGray8(const cv::Mat &mat, QString *why)
{
    if (mat.empty()) {
        if (why) *why = QStringLiteral("输入图像为空");
        return false;
    }
    if (mat.depth() == CV_8U) {
        // 头文件契约：只放行单/三通道。多通道 8 位图 downstream 会按单通道 at<uchar>
        // 或 cvtColor 误读，必须在入口拒绝（2 通道图像帧可能到达这里）。
        if (mat.channels() == 1 || mat.channels() == 3)
            return true;
        if (why) {
            *why = QStringLiteral(
                       "该算子只支持单/三通道 8 位图（当前 8 位、%1 通道）："
                       "请先用「通道拆分」或「颜色转换」收成单通道")
                       .arg(mat.channels());
        }
        return false;
    }
    if (why) {
        const int bits = CV_ELEM_SIZE(mat.depth()) * 8;
        // 补救路径必须写对（2026-10-26 复核）：早先指向「类型转换」的 byte 目标，那是
        // convertTo(CV_8U)（scale=1，**饱和截断**）——12 位图会整片变 255。正确做法是先
        // 「灰度拉伸」把值域压到 0-255 再转 8 位。
        *why = QStringLiteral(
                   "该算子只支持 8 位图（当前 %1 位/通道、%2 通道）："
                   "请在前级先接「灰度拉伸」把值域压到 0-255，再接「类型转换」转为 8 位"
                   "（直接转 byte 会饱和截断成一片白）；或改用支持该位深的算子")
                   .arg(bits)
                   .arg(mat.channels());
    }
    return false;
}

void applyGrayMask(cv::Mat &bin, const QImage &mask)
{
    if (bin.empty() || mask.isNull())
        return;
    QImage gray = mask;
    if (gray.format() != QImage::Format_Grayscale8)
        gray = gray.convertToFormat(QImage::Format_Grayscale8);
    cv::Mat src(gray.height(), gray.width(), CV_8UC1,
                const_cast<uchar *>(gray.constBits()), gray.bytesPerLine());
    cv::Mat resized;
    if (src.size() != bin.size())
        cv::resize(src, resized, bin.size(), 0, 0, cv::INTER_NEAREST);
    else
        resized = src;
    cv::bitwise_and(bin, resized, bin);
}

cv::Mat allowedMask(const cv::Size &size, const cv::Rect &roiRect, const QImage &mask)
{
    cv::Mat allowed(size, CV_8U, cv::Scalar(255));
    if (roiRect.width > 0 && roiRect.height > 0) {
        allowed.setTo(0);
        cv::rectangle(allowed, roiRect, cv::Scalar(255), cv::FILLED);
    }
    applyGrayMask(allowed, mask);
    return allowed;
}

bool roiOverlapsImage(const cv::Size &size, const cv::Rect &roiRect, QString *why)
{
    if (roiRect.width <= 0 || roiRect.height <= 0)
        return true;   // 未指定 ROI：全图处理
    const cv::Rect overlap = roiRect & cv::Rect(0, 0, size.width, size.height);
    if (overlap.width > 0 && overlap.height > 0)
        return true;
    if (why) {
        *why = QStringLiteral("检测区域（ROI）超出图像范围：区域 (%1,%2 %3×%4) 与图像 %5×%6 无交集")
                   .arg(roiRect.x).arg(roiRect.y)
                   .arg(roiRect.width).arg(roiRect.height)
                   .arg(size.width).arg(size.height);
    }
    return false;
}

void keepOriginalOutside(cv::Mat &processed, const cv::Mat &src, const cv::Mat &allowed)
{
    if (processed.empty() || src.empty() || allowed.empty()
        || processed.size() != src.size() || allowed.size() != src.size()) {
        return;
    }
    cv::Mat outside;
    cv::compare(allowed, 0, outside, cv::CMP_EQ);
    if (src.type() == processed.type()) {
        src.copyTo(processed, outside);
        return;
    }

    // 位深/通道不一致时不能直接 copyTo：OpenCV 会按 src 的 type 重新分配 processed，
    // 只写掩膜命中的像素 → ROI 内已处理的结果变成未初始化内存（16 位相机图必现）。
    // 先把原图按目标类型转好，再按掩膜拷回；无法安全转换时宁可保留 processed。
    cv::Mat converted;
    if (src.channels() != processed.channels()) {
        if (src.channels() == 3 && processed.channels() == 1)
            cv::cvtColor(src, converted, cv::COLOR_BGR2GRAY);
        else if (src.channels() == 1 && processed.channels() == 3)
            cv::cvtColor(src, converted, cv::COLOR_GRAY2BGR);
        else
            return;
    } else {
        converted = src;
    }
    if (converted.depth() != processed.depth()) {
        // 16U↔8U 按 256 换算，其余深度按 convertTo 的饱和截断
        const double scale =
            (converted.depth() == CV_16U && processed.depth() == CV_8U)
                ? 1.0 / 256.0
                : ((converted.depth() == CV_8U && processed.depth() == CV_16U) ? 256.0 : 1.0);
        converted.convertTo(converted, processed.depth(), scale);
    }
    if (converted.type() != processed.type() || converted.size() != processed.size())
        return;
    converted.copyTo(processed, outside);
}

cv::Mat warpAffineVm(const cv::Mat &src, cv::Mat m, bool lockSize,
                     int interpIdx, int extensionType, int fillValue)
{
    if (src.empty())
        return cv::Mat();
    const int interp = (interpIdx == 0) ? cv::INTER_NEAREST : cv::INTER_LINEAR;
    const int border = (extensionType == 1) ? cv::BORDER_REPLICATE : cv::BORDER_CONSTANT;
    const cv::Scalar borderValue(fillValue);

    cv::Size dsize = src.size();
    if (!lockSize) {
        const std::vector<cv::Point2f> corners = {
            {0.0f, 0.0f},
            {float(src.cols - 1), 0.0f},
            {0.0f, float(src.rows - 1)},
            {float(src.cols - 1), float(src.rows - 1)}
        };
        std::vector<cv::Point2f> moved;
        cv::transform(corners, moved, m);
        // 画布范围 = 原画布 ∪ 变换后画布：平移时保留原画布的空位，旋转时容纳完整结果。
        moved.insert(moved.end(), corners.begin(), corners.end());
        float minX = moved[0].x, maxX = moved[0].x;
        float minY = moved[0].y, maxY = moved[0].y;
        for (const auto &p : moved) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
        m.at<double>(0, 2) -= minX;
        m.at<double>(1, 2) -= minY;
        dsize = cv::Size(int(std::ceil(maxX - minX)) + 1, int(std::ceil(maxY - minY)) + 1);
    }

    cv::Mat dst;
    cv::warpAffine(src, dst, m, dsize, interp, border, borderValue);
    return dst;
}

namespace {

/// 旋转估计：**多角度试探 + 平移相关响应择优**，返回"当前图相对参考图"的旋转角（度），
/// 正负沿用 cv::getRotationMatrix2D 的约定（正值 = 逆时针），符号由 OpencvDefectAlignTest 钉住。
///
/// 为什么不用"对数极坐标 + 相位相关"：cv::warpPolar/warpLogPolar 的角度轴约定极易搞错，
/// 而且**错了不报错、只是静默返回≈0 的估计值**（实测把 2° 旋转估成 0.07°，表面看"没报错"）。
/// 改用本方案后只用已经钉住符号约定的 phaseCorrelate，且天然带置信度（响应值可喂给同一套闸门）。
///
/// 性能：在长边 ≤512 的缩略图上按 0.5° 步长搜索（旋转估计对分辨率不敏感，对耗时极敏感——
/// 2448×2048 原图做 FFT 相关是几十~上百毫秒量级，缩略后整轮搜索只要几十毫秒）。
/// 代价：不做尺度归一化（调用方不处理缩放）。
double estimateRotationSearch(const cv::Mat &goldF, const cv::Mat &curF, double rangeDeg)
{
    const int longSide = std::max(goldF.cols, goldF.rows);
    const double s = (longSide > 512) ? (512.0 / longSide) : 1.0;
    cv::Mat g, c;
    cv::resize(goldF, g, cv::Size(), s, s, cv::INTER_AREA);
    cv::resize(curF, c, cv::Size(), s, s, cv::INTER_AREA);
    if (g.empty() || c.empty() || g.size() != c.size())
        return 0.0;
    const cv::Point2d center(g.cols / 2.0, g.rows / 2.0);

    double bestAngle = 0.0, bestResp = -1.0;
    const double step = 0.5;
    for (double a = -rangeDeg; a <= rangeDeg + 1e-9; a += step) {
        const cv::Mat R = cv::getRotationMatrix2D(center, -a, 1.0);   // 试：按 -a 把当前图转回
        cv::Mat t;
        cv::warpAffine(c, t, R, c.size(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
        double resp = 0.0;
        cv::phaseCorrelate(g, t, cv::noArray(), &resp);
        if (resp > bestResp) {
            bestResp = resp;
            bestAngle = a;
        }
    }
    return bestAngle;
}

/// 8 位灰度图转 32F（phaseCorrelate 要求浮点）
cv::Mat toFloatGray(const cv::Mat &m)
{
    cv::Mat f;
    m.convertTo(f, CV_32F);
    return f;
}

}   // namespace

AlignInfo alignToReference(const cv::Mat &ref, const cv::Mat &cur, int mode,
                           int maxShift, double minResponse, double angleRangeDeg,
                           cv::Mat &aligned)
{
    AlignInfo info;
    aligned = cur.clone();
    if (mode <= 0 || ref.empty() || cur.empty() || ref.size() != cur.size())
        return info;

    const cv::Mat goldF = toFloatGray(ref);
    const cv::Mat inspF = toFloatGray(cur);
    const cv::Point2d center(cur.cols / 2.0, cur.rows / 2.0);

    // ① 旋转（仅"平移+旋转"模式）：绕图像中心估，旋转会带动内容，故平移必须在其后重估
    double angleEst = 0.0;
    if (mode >= 2)
        angleEst = estimateRotationSearch(goldF, inspF, angleRangeDeg);

    // ② 先按估计角把当前图转回，再求残余平移（亚像素）
    cv::Mat deRotated = inspF;
    if (std::abs(angleEst) > 1e-6) {
        const cv::Mat R = cv::getRotationMatrix2D(center, -angleEst, 1.0);
        cv::warpAffine(inspF, deRotated, R, inspF.size(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    }
    double resp = 0.0;
    const cv::Point2d shift = cv::phaseCorrelate(goldF, deRotated, cv::noArray(), &resp);

    // 注意 phaseCorrelate 是**循环相关**：位移超过图像边长一半会折回（例如 80 px ≡ -48 px），
    // 因此 maxShift 只能拦住 (maxShift, 边长/2] 区间的估计值；把上限设成"工件可能的最大位移"
    // 即可（折回区间通常已在物理上不可能）。另外折回后的对齐"碰巧"正确也无害。
    info.response = resp;
    if (resp < minResponse || std::abs(shift.x) > maxShift || std::abs(shift.y) > maxShift)
        return info;

    // ③ 旋转 + 平移合成一次仿射，避免二次插值损失
    cv::Mat M = cv::getRotationMatrix2D(center, -angleEst, 1.0);
    M.at<double>(0, 2) -= shift.x;
    M.at<double>(1, 2) -= shift.y;
    cv::Mat alignedF;
    cv::warpAffine(inspF, alignedF, M, inspF.size(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    alignedF.convertTo(aligned, cur.type());
    info.applied = true;
    info.dx = shift.x;
    info.dy = shift.y;
    info.angle = angleEst;
    return info;
}


// 转换画像（默认关闭）：只在开启时计时与收集样本。
namespace {

std::atomic<bool> s_conversionProfiling{false};
QMutex s_conversionMutex;
PhaseProfile s_conversionProfile;
QHash<QString, PhaseProfile> s_conversionDirectionProfiles;
QHash<QString, PhaseProfile> s_conversionCopyProfiles;
QHash<QString, ConversionCopyAccounting> s_conversionCopyAccounting;
constexpr int kMaxConversionSamples = 200000;

void appendSample(PhaseProfile &p, qint64 us)
{
    ++p.calls;
    p.totalUs += us;
    p.maxUs = qMax(p.maxUs, us);
    if (p.samplesUs.size() < kMaxConversionSamples)
        p.samplesUs.append(us);
    else
        p.samplesTruncated = true;
}

void recordConversion(const QString &direction, qint64 us)
{
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    appendSample(s_conversionProfile, us);
    PhaseProfile &dir = s_conversionDirectionProfiles[direction];
    if (dir.phase.isEmpty())
        dir.phase = direction;
    appendSample(dir, us);
}

void recordCopyStage(const QString &stage, qint64 us, quint64 allocations, quint64 bytes)
{
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    PhaseProfile &profile = s_conversionCopyProfiles[stage];
    if (profile.phase.isEmpty())
        profile.phase = stage;
    appendSample(profile, us);
    ConversionCopyAccounting &accounting = s_conversionCopyAccounting[stage];
    accounting.allocations += allocations;
    accounting.allocatedBytes += bytes;
    accounting.copiedBytes += bytes;
    accounting.calls += 1;
}

void recordViewCall()
{
    // 只读视图：不分配、不复制像素，只累计调用次数（allocations/bytes 恒 0）。
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    const QString stage = QStringLiteral("image_to_mat_view");
    PhaseProfile &profile = s_conversionCopyProfiles[stage];
    if (profile.phase.isEmpty())
        profile.phase = stage;
    ++profile.calls;
    s_conversionCopyAccounting[stage].calls += 1;
}

}   // namespace

void setConversionProfilingEnabled(bool enabled)
{
    s_conversionProfiling.store(enabled, std::memory_order_relaxed);
}

bool conversionProfilingEnabled()
{
    return s_conversionProfiling.load(std::memory_order_relaxed);
}

PhaseProfile conversionPhaseProfile()
{
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    return s_conversionProfile;
}

QHash<QString, PhaseProfile> conversionDirectionProfiles()
{
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    return s_conversionDirectionProfiles;
}

QHash<QString, PhaseProfile> conversionCopyProfiles()
{
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    return s_conversionCopyProfiles;
}

QHash<QString, ConversionCopyAccounting> conversionCopyAccounting()
{
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    return s_conversionCopyAccounting;
}

void resetConversionPhaseProfile()
{
    QMutexLocker<QMutex> locker(&s_conversionMutex);
    s_conversionProfile = PhaseProfile();
    s_conversionDirectionProfiles.clear();
    s_conversionCopyProfiles.clear();
    s_conversionCopyAccounting.clear();
}

cv::Mat imageToMat(const ImageFrame &img)
{
    if (!conversionProfilingEnabled())
        return imageToMatImpl(img, false);
    QElapsedTimer timer;
    timer.start();
    cv::Mat out = imageToMatImpl(img, true);
    recordConversion(QStringLiteral("image_to_mat"), timer.nsecsElapsed() / 1000);
    return out;
}

const cv::Mat &imageToMatView(const ImageFrame &img)
{
    static const cv::Mat kEmpty;
    if (!img.isInitialized())
        return kEmpty;
    const cv::Mat &src = img.mat();
    // 与 imageToMat 同口径：2 通道/4 通道以上返回空矩阵，由调用方判红写原因。
    if (src.channels() != 1 && src.channels() != 3)
        return kEmpty;
    if (conversionProfilingEnabled())
        recordViewCall();
    return src;
}

ImageFrame matToImage(const cv::Mat &mat)
{
    if (!conversionProfilingEnabled())
        return matToImageImpl(mat);
    QElapsedTimer timer;
    timer.start();
    ImageFrame out = matToImageImpl(mat);
    recordConversion(QStringLiteral("mat_to_image"), timer.nsecsElapsed() / 1000);
    return out;
}

bool isImageValid(const ImageFrame &img)
{
    return img.isInitialized() && img.mat().data != nullptr;
}

QImage imageToQImage(const ImageFrame &img)
{
    if (!img.isInitialized())
        return QImage();
    const cv::Mat &src = img.mat();
    try {
        if (src.depth() == CV_8U && src.channels() == 1) {
            const QImage view(src.data, src.cols, src.rows, static_cast<int>(src.step),
                              QImage::Format_Grayscale8);
            return view.copy();
        }
        if (src.depth() == CV_8U && src.channels() == 3) {
            cv::Mat rgb;
            cv::cvtColor(src, rgb, cv::COLOR_BGR2RGB);
            const QImage view(rgb.data, rgb.cols, rgb.rows, static_cast<int>(rgb.step),
                              QImage::Format_RGB888);
            return view.copy();
        }
        if (src.depth() == CV_8U && src.channels() == 4) {
            cv::Mat rgb;
            cv::cvtColor(src, rgb, cv::COLOR_BGRA2RGB);
            const QImage view(rgb.data, rgb.cols, rgb.rows, static_cast<int>(rgb.step),
                              QImage::Format_RGB888);
            return view.copy();
        }
        if (src.depth() == CV_16U && src.channels() == 1) {
            // WS-21：10/12 位相机图装在 16 位容器里（值域 0..1023 / 0..4095），按 1/256 缩放
            // 只剩 0..3 级、显示几乎全黑；按帧信息里的有效位深换算到 0..255。
            const int bits = img.validBits();
            const double scale = (bits >= 1 && bits <= 16)
                                     ? 255.0 / double((1u << bits) - 1u)
                                     : 1.0 / 256.0;
            cv::Mat gray8;
            src.convertTo(gray8, CV_8U, scale);
            const QImage view(gray8.data, gray8.cols, gray8.rows, static_cast<int>(gray8.step),
                              QImage::Format_Grayscale8);
            return view.copy();
        }
        return QImage();
    } catch (const std::exception &) {
        return QImage();
    }
}

QImage imageToDisplayQImage(const ImageFrame &img, const QSize &targetSize)
{
    if (!img.isInitialized())
        return QImage();
    const cv::Mat &src = img.mat();
    try {
        // 等比缩小到不超过 targetSize（不放大：小图保持原尺寸，由绘制端放大显示）。
        double scale = 1.0;
        if (targetSize.width() > 0 && targetSize.height() > 0) {
            scale = (std::min)(double(targetSize.width()) / double(src.cols),
                               double(targetSize.height()) / double(src.rows));
            if (scale > 1.0)
                scale = 1.0;
        }
        cv::Mat resized;
        const cv::Mat *work = &src;
        if (scale < 0.999) {
            const int w = (std::max)(1, int(std::lround(double(src.cols) * scale)));
            const int h = (std::max)(1, int(std::lround(double(src.rows) * scale)));
            cv::resize(src, resized, cv::Size(w, h), 0.0, 0.0, cv::INTER_AREA);
            work = &resized;
        }
        if (work->depth() == CV_8U && work->channels() == 1) {
            const QImage view(work->data, work->cols, work->rows, static_cast<int>(work->step),
                              QImage::Format_Grayscale8);
            return view.copy();
        }
        if (work->depth() == CV_8U && work->channels() == 3) {
            cv::Mat bgra;
            cv::cvtColor(*work, bgra, cv::COLOR_BGR2BGRA);
            const QImage view(bgra.data, bgra.cols, bgra.rows, static_cast<int>(bgra.step),
                              QImage::Format_RGB32);
            return view.copy();
        }
        if (work->depth() == CV_8U && work->channels() == 4) {
            cv::Mat bgr;
            cv::cvtColor(*work, bgr, cv::COLOR_BGRA2BGR);
            cv::Mat bgra;
            cv::cvtColor(bgr, bgra, cv::COLOR_BGR2BGRA);
            const QImage view(bgra.data, bgra.cols, bgra.rows, static_cast<int>(bgra.step),
                              QImage::Format_RGB32);
            return view.copy();
        }
        if (work->depth() == CV_16U && work->channels() == 1) {
            const int bits = img.validBits();
            const double scale8 = (bits >= 1 && bits <= 16)
                                      ? 255.0 / double((1u << bits) - 1u)
                                      : 1.0 / 256.0;
            cv::Mat gray8;
            work->convertTo(gray8, CV_8U, scale8);
            const QImage view(gray8.data, gray8.cols, gray8.rows, static_cast<int>(gray8.step),
                              QImage::Format_Grayscale8);
            return view.copy();
        }
        return QImage();
    } catch (const std::exception &) {
        return QImage();
    }
}

} // namespace OpencvUtil
