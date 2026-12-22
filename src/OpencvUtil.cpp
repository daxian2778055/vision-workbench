#include "OpencvUtil.h"
#include <halconcpp/HalconCpp.h>
#include <opencv2/imgproc.hpp>
#include <QImage>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <QMutex>
#include <QElapsedTimer>
#include <cmath>
#include <cstring>
#include <vector>

using namespace HalconCpp;

namespace OpencvUtil {

namespace {
void recordCopyStage(const QString &stage, qint64 us, quint64 allocations, quint64 bytes);

/// OP-071：GenImage3Extern 的 ClearProc。HALCON 释放多通道图像时对每个通道调用一次
/// （实测 3 次、参数为传入的三个平面指针），因此逐平面 free 是安全的。
void freeExternPlane(void *p)
{
    std::free(p);
}
}

// HALCON 像素类型串 → OpenCV 深度（2026-10-25 复核 P1-1：原实现取了 type 却直接按
// CV_8UC1 包像素——uint2（Mono10/12/16、16 位图像文件）会被拆成字节对，45 个调用方
// 全部在错图上跑且判绿）。
static int halconTypeToCvDepth(const QByteArray &type)
{
    if (type == "byte") return CV_8U;
    if (type == "int1") return CV_8S;
    if (type == "uint2") return CV_16U;
    if (type == "int2") return CV_16S;
    if (type == "int4") return CV_32S;
    if (type == "real") return CV_32F;
    return -1;
}

static const char *cvDepthToHalconType(int depth)
{
    switch (depth) {
    case CV_8U:  return "byte";
    case CV_8S:  return "int1";
    case CV_16U: return "uint2";
    case CV_16S: return "int2";
    case CV_32S: return "int4";
    case CV_32F: return "real";
    default:     return nullptr;
    }
}

static cv::Mat himageToMatImpl(const HImage &img, bool profile)
{
    try {
        HTuple width, height;
        GetImageSize(img, &width, &height);
        const int w = width.I();
        const int h = height.I();

        HTuple ch;
        CountChannels(img, &ch);

        HTuple type, pointer;
        if (ch.I() == 1) {
            GetImagePointer1(img, &pointer, &type, &width, &height);
            const int depth = halconTypeToCvDepth(QByteArray(type.S()));
            if (depth < 0) return cv::Mat();
            const uchar *ptr = reinterpret_cast<const uchar *>(pointer.L());
            if (!ptr) return cv::Mat();
            const quint64 bytes = quint64(w) * quint64(h)
                                  * static_cast<quint64>(CV_ELEM_SIZE(depth));
            // 共享像素内存：行对齐按 HALCON 惯例为偶数对齐，多数情况与 Mat 连续一致
            if (profile) {
                QElapsedTimer timer;
                timer.start();
                cv::Mat out = cv::Mat(h, w, CV_MAKETYPE(depth, 1), const_cast<uchar *>(ptr)).clone();
                recordCopyStage(QStringLiteral("himage_to_mat_copy"),
                                timer.nsecsElapsed() / 1000, 1, bytes);
                return out;
            }
            return cv::Mat(h, w, CV_MAKETYPE(depth, 1), const_cast<uchar *>(ptr)).clone();
        }
        // 图像桥接只支持单/三通道；2 通道或 4 通道以上返回空矩阵，
        // 由调用方显式判失败，避免 GetImagePointer3 静默丢掉多余通道。
        if (ch.I() != 3)
            return cv::Mat();
        // 三通道（RGB）
        HTuple pR, pG, pB;
        GetImagePointer3(img, &pR, &pG, &pB, &type, &width, &height);
        const int depth = halconTypeToCvDepth(QByteArray(type.S()));
        if (depth < 0) return cv::Mat();
        const size_t elem = static_cast<size_t>(CV_ELEM_SIZE(depth));
        const uchar *r = reinterpret_cast<const uchar *>(pR.L());
        const uchar *g = reinterpret_cast<const uchar *>(pG.L());
        const uchar *b = reinterpret_cast<const uchar *>(pB.L());
        if (!r || !g || !b) return cv::Mat();
        // HALCON RGB 平面 → OpenCV BGR 交织（r19 P1-10）：改用 cv::merge（SIMD）。
        // 原实现是逐像素三重 memcpy（5MP RGB 一次约 15MB 搬运，全库 59 个调用点都在走它）。
        // 注意这里是**拷贝**：HALCON 的平面与 OpenCV 的交织布局不同，无法零拷贝。
        cv::Mat pr(h, w, CV_MAKETYPE(depth, 1), const_cast<uchar *>(r));
        cv::Mat pg(h, w, CV_MAKETYPE(depth, 1), const_cast<uchar *>(g));
        cv::Mat pb(h, w, CV_MAKETYPE(depth, 1), const_cast<uchar *>(b));
        std::vector<cv::Mat> bgr = {pb, pg, pr};
        cv::Mat rgb;
        if (profile) {
            QElapsedTimer timer;
            timer.start();
            cv::merge(bgr, rgb);
            const quint64 bytes = quint64(w) * quint64(h) * 3 * elem;
            recordCopyStage(QStringLiteral("himage_to_mat_copy"),
                            timer.nsecsElapsed() / 1000, 1, bytes);
        } else {
            cv::merge(bgr, rgb);
        }
        return rgb;
    } catch (const HException &) {
        return cv::Mat();
    }
}

static HImage matToHimageImpl(const cv::Mat &matIn, bool profile)
{
    if (matIn.empty()) return HImage();
    cv::Mat mat = matIn;
    // 深度映射到 HALCON 类型（2026-10-25 复核 P2-1）：原实现把一切非 8UC1/3 都 convertTo
    // CV_8U（scale=1.0，**饱和截断**，注释写"归一化"是错的）——ConvertImageNode 的六个
    // 目标类型全部变成 byte，0/1000/60000 → 0/255/255（真探针实测）。现在保留深度。
    int depth = mat.depth();
    const char *halType = cvDepthToHalconType(depth);
    if (!halType) {
        cv::Mat tmp;
        if (depth == CV_64F) {
            mat.convertTo(tmp, CV_32F);          // 64F → 32F（值域保留）
        } else {
            mat.convertTo(tmp, CV_8U);           // 其余不支持的深度：饱和截断到 byte
        }
        mat = tmp;
        depth = mat.depth();
        halType = cvDepthToHalconType(depth);
    }
    if (!halType) return HImage();
    // 保证连续，避免行对齐问题
    if (!mat.isContinuous()) mat = mat.clone();

    try {
        if (mat.channels() == 1) {
            HImage img;
            const quint64 bytes = quint64(mat.cols) * quint64(mat.rows)
                                  * static_cast<quint64>(mat.elemSize());
            if (profile) {
                QElapsedTimer timer;
                timer.start();
                GenImage1(&img, halType, mat.cols, mat.rows,
                          reinterpret_cast<Hlong>(mat.data));
                recordCopyStage(QStringLiteral("mat_to_himage_gen"),
                                timer.nsecsElapsed() / 1000, 1, bytes);
            } else {
                GenImage1(&img, halType, mat.cols, mat.rows,
                          reinterpret_cast<Hlong>(mat.data));
            }
            return img;
        }
        if (mat.channels() == 3) {
            // BGR 交织 → HALCON RGB 平面：cv::split（SIMD，全深度通用）。
            // split 输出通道序为 B/G/R，HALCON 需要 R/G/B。
            const quint64 bytes = quint64(mat.cols) * quint64(mat.rows)
                                  * static_cast<quint64>(mat.elemSize());
            // OP-071：GenImage3 会整图再拷贝一次（5MP 实测 3.3ms，占 matToHimage 近一半）。
            // GenImage3Extern 借用三平面内存，HALCON 释放图像时经 ClearProc 逐平面 free
            // （实测调用 3 次、参数正是三个平面指针）。分配失败时回退整图拷贝路径。
            const size_t planeBytes =
                size_t(mat.cols) * size_t(mat.rows) * size_t(mat.elemSize1());
            uchar *buffers[3] = {static_cast<uchar *>(std::malloc(planeBytes)),
                                static_cast<uchar *>(std::malloc(planeBytes)),
                                static_cast<uchar *>(std::malloc(planeBytes))};
            if (buffers[0] && buffers[1] && buffers[2]) {
                const int planeType = CV_MAKETYPE(depth, 1);
                std::vector<cv::Mat> dst = {
                    cv::Mat(mat.rows, mat.cols, planeType, buffers[0]),
                    cv::Mat(mat.rows, mat.cols, planeType, buffers[1]),
                    cv::Mat(mat.rows, mat.cols, planeType, buffers[2])};
                if (profile) {
                    QElapsedTimer timer;
                    timer.start();
                    cv::split(mat, dst);
                    recordCopyStage(QStringLiteral("mat_to_himage_split"),
                                    timer.nsecsElapsed() / 1000, 3, bytes);
                } else {
                    cv::split(mat, dst);
                }
                HImage img;
                if (profile) {
                    QElapsedTimer timer;
                    timer.start();
                    img.GenImage3Extern(halType, mat.cols, mat.rows,
                                        buffers[2], buffers[1], buffers[0],
                                        reinterpret_cast<void *>(&freeExternPlane));
                    recordCopyStage(QStringLiteral("mat_to_himage_gen"),
                                    timer.nsecsElapsed() / 1000, 0, 0);
                } else {
                    img.GenImage3Extern(halType, mat.cols, mat.rows,
                                        buffers[2], buffers[1], buffers[0],
                                        reinterpret_cast<void *>(&freeExternPlane));
                }
                return img;
            }
            for (int i = 0; i < 3; ++i)
                std::free(buffers[i]);   // free(nullptr) 安全
            cv::Mat planes[3];
            cv::split(mat, planes);
            HImage img;
            GenImage3(&img, halType, mat.cols, mat.rows,
                      reinterpret_cast<Hlong>(planes[2].data),
                      reinterpret_cast<Hlong>(planes[1].data),
                      reinterpret_cast<Hlong>(planes[0].data));
            return img;
        }
        return HImage();
    } catch (const HException &) {
        return HImage();
    }
}

bool isImageValid(const HImage &img)
{
    try {
        if (!img.IsInitialized()) return false;
        HTuple w, h;
        GetImageSize(img, &w, &h);
        if (w.I() <= 0 || h.I() <= 0) return false;
        HTuple channels;
        CountChannels(img, &channels);
        // GetImagePointer1 只接受单通道对象：三通道图此前会抛异常并被 catch 成“无效”，
        // 把合法彩色图误报为桥接失败。按通道数选对应的指针接口。
        if (channels.I() == 3) {
            HTuple ptrR, ptrG, ptrB, type;
            GetImagePointer3(img, &ptrR, &ptrG, &ptrB, &type, &w, &h);
            return ptrR.L() != 0 && ptrG.L() != 0 && ptrB.L() != 0;
        }
        HImage first = channels.I() == 1 ? img : img.AccessChannel(1);
        HTuple pointer, type;
        GetImagePointer1(first, &pointer, &type, &w, &h);
        return pointer.L() != 0;
    } catch (const HException &) {
        return false;
    }
}

bool requireGray8(const cv::Mat &mat, QString *why)
{
    if (mat.empty()) {
        if (why) *why = QStringLiteral("输入图像为空");
        return false;
    }
    if (mat.depth() == CV_8U) {
        // 头文件契约：只放行单/三通道。多通道 8 位图 downstream 会按单通道 at<uchar>
        // 或 cvtColor 误读，必须在入口拒绝（2 通道 HImage 经桥接可能到达这里）。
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


// OP-070：HImage↔Mat 转换画像（默认关闭）。开启时才计时与收集样本。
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

cv::Mat himageToMat(const HImage &img)
{
    if (!conversionProfilingEnabled())
        return himageToMatImpl(img, false);
    QElapsedTimer timer;
    timer.start();
    cv::Mat out = himageToMatImpl(img, true);
    recordConversion(QStringLiteral("himage_to_mat"), timer.nsecsElapsed() / 1000);
    return out;
}

HImage matToHimage(const cv::Mat &mat)
{
    if (!conversionProfilingEnabled())
        return matToHimageImpl(mat, false);
    QElapsedTimer timer;
    timer.start();
    HImage out = matToHimageImpl(mat, true);
    recordConversion(QStringLiteral("mat_to_himage"), timer.nsecsElapsed() / 1000);
    return out;
}

} // namespace OpencvUtil
