#include "OpencvFitCircleNode.h"
#include "FitPointSource.h"
#include "NodeResultFields.h"
#include "OpencvUtil.h"
#include "DataObject.h"
#include "AppLog.h"
#include <opencv2/imgproc.hpp>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <utility>
#include <vector>

namespace {

/// 一组点的最小外接圆拟合结果（含可选的离群点剔除与径向残差）
struct CircleChoice
{
    bool valid = false;
    double col = 0.0;
    double row = 0.0;
    double radius = 0.0;
    double residual = 0.0;   ///< 径向残差 RMS（px，剔除前全集，给 fitResidual 输出）
    /// P1 复核：选组用保留点 RMS——residual 含剔除点会让"剔除成功"的组被系统性 penalize
    double selectionScore = 0.0;
    int usedPoints = 0;
    int rejectedPoints = 0;
    /// 与**本组输入点**一一对应的匹配掩码（未剔除的点为 true）
    QVector<bool> usedMask;
    /// 不可拟合的原因（选点找不到一致圆时给出，供 chooseCircle 上报）
    QString failureReason;
};

/// 代数最小二乘圆（Kasa）：只用于判断"被剔的圆外点是否自身成圆"。
/// 返回 false 表示退化（点数不足 / 共线 / 拟合半径远大于点集尺度——直线不是圆）。
bool fitCircleLeastSquares(const std::vector<cv::Point2f> &pts,
                           double *rms, double *radiusOut = nullptr)
{
    if (pts.size() < 3)
        return false;
    double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0, sxz = 0, syz = 0, sz = 0;
    for (const cv::Point2f &p : pts) {
        const double x = p.x, y = p.y;
        const double z = x * x + y * y;
        sx += x; sy += y; sxx += x * x; syy += y * y; sxy += x * y;
        sxz += x * z; syz += y * z; sz += z;
    }
    const double n = double(pts.size());
    const double m[3][3] = {{sxx, sxy, sx}, {sxy, syy, sy}, {sx, sy, n}};
    const double v[3] = {sxz, syz, sz};
    auto det3 = [](const double a[3][3]) {
        return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
             - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
             + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double d = det3(m);
    const double scale = std::max({sxx, syy, n, 1.0});
    if (std::fabs(d) < 1e-12 * scale * scale * scale)
        return false;   // 共线/近共线：定不出圆
    double mx[3][3], my[3][3], mc[3][3];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            mx[r][c] = (c == 0) ? v[r] : m[r][c];
            my[r][c] = (c == 1) ? v[r] : m[r][c];
            mc[r][c] = (c == 2) ? v[r] : m[r][c];
        }
    }
    const double A = det3(mx) / d;
    const double B = det3(my) / d;
    const double C = det3(mc) / d;
    const double ux = A * 0.5, uy = B * 0.5;
    const double r2 = C + ux * ux + uy * uy;
    if (!(r2 > 0.0) || !std::isfinite(ux) || !std::isfinite(uy))
        return false;
    const double rr = std::sqrt(r2);
    // 直线不是圆：拟合半径远大于点集自身尺度时判退化（共线/近共线的 Kasa 解半径会爆大）。
    double spread = 0.0;
    for (const cv::Point2f &p : pts)
        spread = std::max(spread, std::hypot(double(p.x) - ux, double(p.y) - uy));
    if (!(spread > 0.0) || rr > 4.0 * spread)
        return false;
    double sum = 0.0;
    for (const cv::Point2f &p : pts) {
        const double e = std::hypot(double(p.x) - ux, double(p.y) - uy) - rr;
        sum += e * e;
    }
    *rms = std::sqrt(sum / n);
    if (radiusOut)
        *radiusOut = rr;
    return true;
}

/// 用一组点拟合最小外接圆（口径见 §15.5：圆保持 minEnclosingCircle，不换最小二乘）。
///
/// 剔除基准（2026-12-24 修 D1）：远端离群点会把最小外接圆整体撑大，旧的"移除该点后
/// 外接圆半径缩小多少"留一法无法区分内点与离群点（实测 3 个远端点只剔 1 个、圆心偏
/// 15 px 仍报成功）。现改为**三点定圆 + 圆周内点计数**的一致性选点：圆周内点须严格
/// 过半且不少于 minPoints，否则显式失败；只剔除圆周**外侧**超过 rejectDistance 的点；
/// 被剔的圆外点自身成圆时判为多轮廓并显式失败（不替用户选内圈）；
/// 圆内点不影响最小外接圆、按口径保留；需剔点数超过「剔除点数」上限也显式失败。
/// 执行清单 EXEC-183 D1 / EXEC-184 / EXEC-185。
///
/// 保留的既有口径：
/// ② 剔除下限：剔除后仍必须满足 minPoints（不能剔到剩 3 点报「完美拟合」假成功）。
/// ③ 残差统计：覆盖剔除前的全部有效输入点，不允许靠剔点刷小 fitResidual。
///
/// 默认 0/0 = 不剔除。
CircleChoice fitCircleGroup(const QVector<QPointF> &points, int needPoints,
                            int rejectPoints, double rejectDistance)
{
    CircleChoice choice;
    // 非有限点（NaN/Inf）必须在进入 OpenCV 之前滤掉；usedMask 仍按输入下标对应，
    // 被滤掉的点保持 false，下游可看出未参与拟合。
    std::vector<cv::Point2f> usable;
    QVector<int> usableIndex;   // usable 里每个点在本组输入点中的下标
    usable.reserve(points.size());
    usableIndex.reserve(points.size());
    for (int i = 0; i < points.size(); ++i) {
        const QPointF &p = points.at(i);
        if (!std::isfinite(p.x()) || !std::isfinite(p.y()))
            continue;
        usable.emplace_back(static_cast<float>(p.x()), static_cast<float>(p.y()));
        usableIndex.append(i);
    }
    // 按**有效点数**判退化，而不是原始点数
    if (usable.size() < needPoints || usable.size() < 3)
        return choice;

    // 残差对剔除前的全部有效点计算（③）
    const std::vector<cv::Point2f> evalPoints = usable;
    // 剔除后必须仍满足 minPoints（②）；参数下限是 5，故不会退化到 3 点
    const size_t minKept = static_cast<size_t>(needPoints);

    if (rejectPoints > 0 && rejectDistance > 0.0 && usable.size() > minKept) {
        // 一致性选点（三点定圆 + 圆周内点计数）：远端离群点会把最小外接圆整体撑大，
        // 旧实现按"移除某点后外接圆缩小多少"找离群点——内点与离群点都能让圆缩小，
        // 实测 3 个远端点只剔掉 1 个、圆心偏 15 px（执行清单 EXEC-183 D1）。
        // 采样用固定种子的线性同余：同一输入必得同一结果，门禁可复现。
        std::uint32_t lcg = 20261224u;
        auto nextIndex = [&lcg](std::size_t mod) {
            lcg = lcg * 1664525u + 1013904223u;
            return static_cast<std::size_t>(lcg % static_cast<std::uint32_t>(mod));
        };
        // 三点共线判据用相对面积阈值：绝对阈值在归一化/亚毫米小坐标下会全判共线，
        // 在 1e6 量级大坐标下又会放过不稳定的近共线假设。
        double coordScale = 1.0;
        for (const cv::Point2f &p : usable)
            coordScale = std::max(coordScale, std::max(std::fabs(double(p.x)), std::fabs(double(p.y))));
        const double collinearEps = 1e-14 * coordScale * coordScale;

        constexpr int kIterations = 256;
        cv::Point2f bestCenter;
        double bestRadius = 0.0;
        std::size_t bestInliers = 0;
        double bestRms = 1e18;
        for (int it = 0; it < kIterations; ++it) {
            const std::size_t i1 = nextIndex(usable.size());
            const std::size_t i2 = nextIndex(usable.size());
            const std::size_t i3 = nextIndex(usable.size());
            if (i1 == i2 || i2 == i3 || i1 == i3)
                continue;
            const cv::Point2f &pa = usable[i1];
            const cv::Point2f &pb = usable[i2];
            const cv::Point2f &pc = usable[i3];
            const double ax = pa.x, ay = pa.y;
            const double bx = pb.x, by = pb.y;
            const double cx = pc.x, cy = pc.y;
            const double d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
            if (std::fabs(d) <= collinearEps)
                continue;   // 三点共线/近共线定不出稳定圆
            const double a2 = ax * ax + ay * ay;
            const double b2 = bx * bx + by * by;
            const double c2 = cx * cx + cy * cy;
            const double ux = (a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d;
            const double uy = (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d;
            if (!std::isfinite(ux) || !std::isfinite(uy))
                continue;
            const double r = std::hypot(ax - ux, ay - uy);
            if (!(r > 0.0) || !std::isfinite(r))
                continue;

            std::size_t inliers = 0;
            double squares = 0.0;
            for (std::size_t k = 0; k < usable.size(); ++k) {
                const double dist = std::hypot(double(usable[k].x) - ux,
                                               double(usable[k].y) - uy) - r;
                // 圆周两侧容差都算内点：内圈点不能靠"更小的圆"压倒真正的外接轮廓。
                if (std::fabs(dist) <= rejectDistance) {
                    ++inliers;
                    squares += dist * dist;
                }
            }
            if (inliers < bestInliers)
                continue;
            const double rms = inliers ? std::sqrt(squares / double(inliers)) : 1e18;
            if (inliers == bestInliers && rms >= bestRms)
                continue;
            bestInliers = inliers;
            bestRms = rms;
            bestCenter = cv::Point2f(static_cast<float>(ux), static_cast<float>(uy));
            bestRadius = r;
        }

        // 内点必须**严格过半**且不少于 minPoints：恰好一半时不能替用户拍板选哪一半。
        // 与其报一个被离群点撑大的圆，不如明确失败（本项目禁止静默错结果）。
        if (bestInliers < minKept || bestInliers * 2 <= usable.size()) {
            choice.failureReason =
                QStringLiteral("圆拟合失败：过半的点不在同一个圆上（内点 %1 / %2，容差 %3 px）")
                    .arg(static_cast<int>(bestInliers))
                    .arg(static_cast<int>(usable.size()))
                    .arg(rejectDistance);
            return choice;
        }

        // 只剔除圆周**外侧**超过容差的点：圆内点不影响最小外接圆，按旧口径保留
        // （既有用例 testCircleRejectionKeepsInnerPointsAndHonestResidual 依赖这一点）。
        std::vector<cv::Point2f> kept;
        QVector<int> keptIndex;
        kept.reserve(usable.size());
        keptIndex.reserve(static_cast<int>(usable.size()));
        int rejectedOutside = 0;
        std::vector<cv::Point2f> rejectedOutsidePoints;
        for (std::size_t k = 0; k < usable.size(); ++k) {
            const double dist = std::hypot(double(usable[k].x) - bestCenter.x,
                                           double(usable[k].y) - bestCenter.y) - bestRadius;
            if (dist > rejectDistance) {
                ++rejectedOutside;
                rejectedOutsidePoints.push_back(usable[k]);
                continue;
            }
            kept.push_back(usable[k]);
            keptIndex.append(usableIndex.at(static_cast<int>(k)));
        }
        // 剔除点数受参数约束：需要剔的比用户允许的多，就明说，不擅自多剔。
        if (static_cast<std::size_t>(rejectedOutside) > static_cast<std::size_t>(rejectPoints)) {
            choice.failureReason =
                QStringLiteral("圆拟合失败：需要剔除 %1 点，超过「剔除点数」上限 %2")
                    .arg(rejectedOutside).arg(rejectPoints);
            return choice;
        }
        // 多轮廓（垫圈/孔/相邻目标）：对称计数下内圈点更多时内圈会赢，外圈整圈被当成
        // "圆外离群点"剔掉——旧实现（全体点最小外接圆）返回的是外圈。这里不能替用户
        // 拍板选内圈：被剔的圆外点自身成圆（按同一容差判）就显式判红并给可操作原因。
        // 不用"被剔占比"做判据：既有用例 testCircleRejectionCannotBypassMinPoints 是
        // 12 个圆点 + 8 个共线离群点（40%），那是合法的离群点场景，必须继续成功。
        // 执行清单 EXEC-186。
        if (rejectedOutside >= static_cast<int>(minKept)) {
            double rejectedRms = 0.0;
            double rejectedRadius = 0.0;
            // 容差取 max(rejectDistance, 2% 半径)：外圈点噪声大于用户设的容差时，
            // 只要它自身"够圆"（残差 ≤ 2% 半径）仍判为多轮廓，避免漏判（EXEC-187）。
            // 散乱离群点的 Kasa 残差通常是半径的 20%~30%，不会被误判成圆。
            if (fitCircleLeastSquares(rejectedOutsidePoints, &rejectedRms, &rejectedRadius)
                && rejectedRms <= std::max(rejectDistance, 0.02 * rejectedRadius)) {
                choice.failureReason =
                    QStringLiteral("圆拟合失败：检测到多个轮廓（当前圆 %1 点，圆外另有 %2 点成圆），"
                                   "请用「局部最优」或按轮廓分组")
                        .arg(static_cast<int>(bestInliers)).arg(rejectedOutside);
                return choice;
            }
        }
        usable.swap(kept);
        usableIndex = keptIndex;
        choice.rejectedPoints = rejectedOutside;
    }

    // 剔除后重新检查：不能因为剔除而绕过 minPoints 约束
    if (usable.size() < minKept)
        return choice;

    cv::Point2f center;
    float radius = 0.0f;
    cv::minEnclosingCircle(usable, center, radius);
    if (!(radius > 0.0f))
        return choice;

    double sumSquares = 0.0;
    double keptSquares = 0.0;
    for (const cv::Point2f &point : evalPoints) {
        const double distance = std::hypot(point.x - center.x, point.y - center.y);
        const double residual = distance - radius;
        sumSquares += residual * residual;
    }
    for (int index : usableIndex) {
        const QPointF &point = points.at(index);
        const double residual =
            std::hypot(point.x() - center.x, point.y() - center.y) - radius;
        keptSquares += residual * residual;
    }

    choice.valid = true;
    choice.col = center.x;
    choice.row = center.y;
    choice.radius = radius;
    choice.residual = evalPoints.empty() ? 0.0
                        : std::sqrt(sumSquares / evalPoints.size());
    choice.selectionScore = usable.empty() ? 0.0
                            : std::sqrt(keptSquares / usable.size());
    choice.usedPoints = static_cast<int>(usable.size());
    choice.usedMask = QVector<bool>(points.size(), false);
    for (int index : usableIndex)
        choice.usedMask[index] = true;
    return choice;
}

/// 按初始化类型选点：
///   全局法  = 全部候选组合并成一个点集拟合一个圆；
///   局部最优 = 每个候选组单独拟合，取径向残差最小的圆（默认，兼容旧版"单轮廓"行为）。
CircleChoice chooseCircle(const QVector<QVector<QPointF>> &groups,
                          const QVector<QPointF> &allPoints, int initType, int minPoints,
                          int rejectPoints, double rejectDistance, QString *failureReason)
{
    CircleChoice best;
    if (initType == 0) {
        if (allPoints.size() < minPoints) {
            if (failureReason) {
                *failureReason = QStringLiteral("圆拟合失败（有效边缘点不足，本轮 %1 点）")
                                     .arg(allPoints.size());
            }
            return best;
        }
        best = fitCircleGroup(allPoints, minPoints, rejectPoints, rejectDistance);
        if (!best.valid && failureReason) {
            *failureReason = best.failureReason.isEmpty()
                                 ? QStringLiteral("圆拟合失败（有效边缘点不足，本轮 %1 点）")
                                       .arg(allPoints.size())
                                 : best.failureReason;
        }
        return best;
    }

    int largestGroup = 0;
    int offset = 0;
    for (const QVector<QPointF> &group : groups) {
        const int groupOffset = offset;
        offset += group.size();
        largestGroup = std::max(largestGroup, static_cast<int>(group.size()));
        if (group.size() < minPoints)
            continue;
        CircleChoice candidate = fitCircleGroup(group, minPoints, rejectPoints,
                                                rejectDistance);
        if (!candidate.valid) {
            if (failureReason && failureReason->isEmpty() && !candidate.failureReason.isEmpty())
                *failureReason = candidate.failureReason;
            continue;
        }
        // P1 复核：用保留点 RMS 排序——含剔除点的 residual 会惩罚剔除成功的组
        if (!best.valid || candidate.selectionScore < best.selectionScore) {
            // 候选掩码是本组相对下标：选中最优组后映射到全部候选点上
            QVector<bool> globalMask(allPoints.size(), false);
            for (int i = 0; i < group.size(); ++i)
                globalMask[groupOffset + i] = candidate.usedMask.value(i, false);
            candidate.usedMask = globalMask;
            best = candidate;
        }
    }
    // 只在候选都没给出具体原因时才回退到通用文案：局部最优多组时，第一组的
    // "过半的点不在同一个圆上/超过剔除上限"不能被后面的通用文案冲掉。
    if (!best.valid && failureReason && failureReason->isEmpty()) {
        *failureReason = QStringLiteral("圆拟合失败（有效边缘点不足，本轮 %1 点）")
                             .arg(largestGroup);
    }
    return best;
}

/// 参与拟合点的圆周覆盖：起始角 + 角度范围（官方「圆起始角度 / 圆角度范围」口径）。
/// 坐标系为整图图像坐标（x=列、y=行），角度 atan2(y-cy, x-cx) 归一化到 [0,360)。
/// 用"最大空隙"法：起始角 = 最大空隙之后的角度，范围 = 360 - 最大空隙；
/// 单点范围 0，点覆盖整圈时范围接近 360。
void circleAngularCoverage(const QVector<QPointF> &points, double cx, double cy,
                           double *startDeg, double *rangeDeg)
{
    *startDeg = 0.0;
    *rangeDeg = 0.0;
    if (points.isEmpty())
        return;

    constexpr double kPi = 3.14159265358979323846;
    QVector<double> angles;
    angles.reserve(points.size());
    for (const QPointF &point : points) {
        double angle = std::atan2(point.y() - cy, point.x() - cx) * 180.0 / kPi;
        if (angle < 0.0)
            angle += 360.0;
        angles.append(angle);
    }
    std::sort(angles.begin(), angles.end());
    if (angles.size() == 1) {
        *startDeg = angles.first();
        return;
    }

    double maxGap = -1.0;
    int gapEnd = 0;
    for (int i = 0; i < angles.size(); ++i) {
        const int next = (i + 1) % angles.size();
        double gap = angles.at(next) - angles.at(i);
        if (gap < 0.0)
            gap += 360.0;
        if (gap > maxGap) {
            maxGap = gap;
            gapEnd = next;
        }
    }
    *startDeg = angles.at(gapEnd);
    *rangeDeg = std::max(0.0, 360.0 - maxGap);
}

} // namespace

OpencvFitCircleNode::OpencvFitCircleNode(QObject *parent) : HalconNode(parent)
{
    setName(QStringLiteral("圆拟合"));
    m_type = SHAPE_ANALYSIS;
}

void OpencvFitCircleNode::init()
{
    HalconNode::init();
    // VM「图形生成 → 圆」的输入点集：走逻辑槽（订阅），不在画布上多长一个输入点。
    // 「输入方式」= 按坐标时用点集X / 点集Y 两个数值序列。
    addInputSlot(FitPointSource::slotName(), PortDataType::Any);
    addInputSlot(FitPointSource::pointXSlotName(), PortDataType::Any);
    addInputSlot(FitPointSource::pointYSlotName(), PortDataType::Any);
    addOutputPort(QStringLiteral("拟合结果"), PortDataType::Measure);
    registerParams({
        makeIntParam(QStringLiteral("minPoints"), 10, 5, 100000,
                     QStringLiteral("参与拟合的最小点数")),
        makeIntParam(QStringLiteral("maxContours"), 3, 1, 1000,
                     QStringLiteral("参与拟合的最大轮廓数")),
        // 输入方式（VM「图形生成 → 圆」）：点集订阅按点还是按坐标
        makeEnumParam(QStringLiteral("inputMode"), 0,
                      {QStringLiteral("按点"), QStringLiteral("按坐标")},
                      QStringLiteral("输入方式")),
        // 初始化类型（VM「图形生成 → 圆」）：默认局部最优，保持旧版"单轮廓拟合"的语义
        makeEnumParam(QStringLiteral("initType"), 1,
                      {QStringLiteral("全局法"), QStringLiteral("局部最优")},
                      QStringLiteral("初始化类型")),
        // 搜索区域（ROI）：模块编辑器里在图上拖矩形即可写回；宽或高为 0 表示全图（原行为）
        makeIntParam(QStringLiteral("roiRow"), 0, 0, 100000, QStringLiteral("ROI 起始行")),
        makeIntParam(QStringLiteral("roiCol"), 0, 0, 100000, QStringLiteral("ROI 起始列")),
        makeIntParam(QStringLiteral("roiWidth"), 0, 0, 100000,
                     QStringLiteral("ROI 宽度（0=全图）")),
        makeIntParam(QStringLiteral("roiHeight"), 0, 0, 100000,
                     QStringLiteral("ROI 高度（0=全图）")),
        // VM「图形生成 → 圆」的剔除参数：先按初拟合圆剔离群轮廓点，再重拟合（默认关闭）
        makeIntParam(QStringLiteral("rejectPoints"), 0, 0, 100000,
                     QStringLiteral("剔除点数")),
        makeDoubleParam(QStringLiteral("rejectDistance"), 0.0, 0.0, 100000.0,
                        QStringLiteral("剔除距离"), QStringLiteral("px")),
    });
    setParamTooltip(QStringLiteral("minPoints"),
                    QStringLiteral("参与圆拟合所需的最小点数"));
    setParamTooltip(QStringLiteral("maxContours"),
                    QStringLiteral("一次拟合最多使用多少个轮廓"));
    setParamTooltip(QStringLiteral("roiRow"),
                    QStringLiteral("圆拟合搜索区域的起始行坐标（像素）"));
    setParamTooltip(QStringLiteral("roiCol"),
                    QStringLiteral("圆拟合搜索区域的起始列坐标（像素）"));
    setParamTooltip(QStringLiteral("roiWidth"),
                    QStringLiteral("圆拟合搜索区域宽度（像素；0=整幅图）"));
    setParamTooltip(QStringLiteral("roiHeight"),
                    QStringLiteral("圆拟合搜索区域高度（像素；0=整幅图）"));
    setParamTooltip(QStringLiteral("inputMode"),
                    QStringLiteral("按点：订阅一个点集；按坐标：分别订阅点集X与点集Y的数值序列，"
                                   "数量必须一致，按序配对成圆的输入点"));
    setParamTooltip(QStringLiteral("initType"),
                    QStringLiteral("全局法把全部候选点合并成一个圆；局部最优逐轮廓拟合，"
                                   "取径向残差最小的圆（多轮廓时不再按点数多少先到先得）"));
    // X2：实际判据是"三点定圆一致性选点，只剔除圆周外侧超过容差的点"；对外说明必须与
    // 实现同口径，否则按帮助文本设阈值会得到完全不同的剔除结果。
    setParamTooltip(QStringLiteral("rejectPoints"),
                    QStringLiteral("剔除最多该数量的圆外离群点（三点定圆一致性选点；0=不剔除）"));
    setParamTooltip(QStringLiteral("rejectDistance"),
                    QStringLiteral("到拟合圆周的距离超过该值视为圆外离群点（px；圆内点保留）"));
    m_params[QStringLiteral("fitRow")] = 0.0;
    m_params[QStringLiteral("fitCol")] = 0.0;
    m_params[QStringLiteral("fitRadius")] = 0.0;
    m_params[QStringLiteral("fitPointCount")] = 0;
    m_params[QStringLiteral("fitRejectedCount")] = 0;
    m_params[QStringLiteral("fitResidual")] = 0.0;
    // VM「模块结果」逐点/状态字段（官方口径）：拟合状态 1/0、拟合点数（输入）、匹配点数、
    // 圆起始角度/角度范围、逐点结果
    m_params[QStringLiteral("fitStatus")] = 0;
    m_params[QStringLiteral("fitInputCount")] = 0;
    m_params[QStringLiteral("fitMatchedCount")] = 0;
    m_params[QStringLiteral("fitStartAngle")] = 0.0;
    m_params[QStringLiteral("fitAngleRange")] = 0.0;
    m_params[QStringLiteral("fitInputPoints")] = QString();
    m_params[QStringLiteral("fitPointDistances")] = QString();
    m_params[QStringLiteral("fitPointMask")] = QString();
    m_params[QStringLiteral("fitPointHint")] = QString();
}

bool OpencvFitCircleNode::requiresInputImage() const
{
    // 订阅是权威输入：任一点集/坐标槽有绑定就不再要求图像，订阅无效时由 run() 明确判失败，
    // 不能悄悄回退到阈值图（VM 的输入点集与图像是两种互斥输入）。
    return !hasInputBinding(kPointSlot) && !hasInputBinding(kPointXSlot)
           && !hasInputBinding(kPointYSlot);
}

bool OpencvFitCircleNode::process()
{
    // 缺图时基类会在 run() 之前返回，读数必须先作废。
    clearReadings();
    return HalconNode::process();
}

void OpencvFitCircleNode::clearReadings()
{
    // 直接 run() 路径也复位原因/输出与上一轮拟合读数；否则失败→成功会残留旧 lastError，
    // 缺图等失败轮也会留下上一轮的拟合结果字段。
    m_params[QStringLiteral("lastError")] = QString();
    m_params[QStringLiteral("fitRow")] = 0.0;
    m_params[QStringLiteral("fitCol")] = 0.0;
    m_params[QStringLiteral("fitRadius")] = 0.0;
    m_params[QStringLiteral("fitPointCount")] = 0;
    m_params[QStringLiteral("fitRejectedCount")] = 0;
    m_params[QStringLiteral("fitResidual")] = 0.0;
    // VM「模块结果」逐点/状态字段（官方口径）：拟合状态 1/0、拟合点数（输入）、匹配点数、
    // 圆起始角度/角度范围、逐点结果
    m_params[QStringLiteral("fitStatus")] = 0;
    m_params[QStringLiteral("fitInputCount")] = 0;
    m_params[QStringLiteral("fitMatchedCount")] = 0;
    m_params[QStringLiteral("fitStartAngle")] = 0.0;
    m_params[QStringLiteral("fitAngleRange")] = 0.0;
    m_params[QStringLiteral("fitInputPoints")] = QString();
    m_params[QStringLiteral("fitPointDistances")] = QString();
    m_params[QStringLiteral("fitPointMask")] = QString();
    m_params[QStringLiteral("fitPointHint")] = QString();
    setOutputData(1, QSharedPointer<DataObject>());
    m_outputImage.Clear();
}

void OpencvFitCircleNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    // 直接 run()（参数坞/测试探针）同样先作废上一轮读数与输出。
    clearReadings();
    try {
        const int minPoints =
            std::max(3, m_params.value(QStringLiteral("minPoints"), 10).toInt());
        const int maxContours =
            std::max(1, m_params.value(QStringLiteral("maxContours"), 3).toInt());
        const int initType =
            qBound(0, m_params.value(QStringLiteral("initType"), 1).toInt(), 1);
        const int inputMode =
            qBound(0, m_params.value(QStringLiteral("inputMode"), 0).toInt(), 1);
        const int rejectPoints =
            std::max(0, m_params.value(QStringLiteral("rejectPoints"), 0).toInt());
        const double rejectDistance =
            std::max(0.0, m_params.value(QStringLiteral("rejectDistance"), 0.0).toDouble());

        // 候选点按"组"组织：一条轮廓/一段点集一组。全局法合并，局部最优逐组比较。
        QVector<QVector<QPointF>> groups;
        int roiOffsetX = 0;
        int roiOffsetY = 0;
        FitPointSource::SubscriptionInputs subscription;
        subscription.pointBound = hasInputBinding(kPointSlot);
        subscription.xBound = hasInputBinding(kPointXSlot);
        subscription.yBound = hasInputBinding(kPointYSlot);
        const bool subscribed = subscription.pointBound || subscription.xBound
                                || subscription.yBound;

        if (subscribed) {
            // 订阅优先：点集来自前序模块，不使用图像与 ROI。
            if (subscription.pointBound)
                subscription.point = getInputData(kPointSlot);
            if (subscription.xBound)
                subscription.x = getInputData(kPointXSlot);
            if (subscription.yBound)
                subscription.y = getInputData(kPointYSlot);

            QString reason;
            if (!FitPointSource::collectSubscribedGroups(subscription, inputMode, &groups,
                                                         &reason)) {
                m_params[QStringLiteral("lastError")] =
                    reason.isEmpty() ? QStringLiteral("订阅点集不可用") : reason;
                m_params[QStringLiteral("moduleStatus")] = false;
                setOutputData(1, QSharedPointer<DataObject>());
                m_outputImage.Clear();
                return;
            }
            FitPointSource::limitGroups(&groups, maxContours);
        } else {
            ImageFrame input(m_inputImage);
            if (!input.IsInitialized()) {
                // 正常流程不会到这里（requiresInputImage 已判失败），保留兜底原因
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("圆拟合：未订阅点集且缺少输入图像");
                m_params[QStringLiteral("moduleStatus")] = false;
                setOutputData(1, QSharedPointer<DataObject>());
                m_outputImage.Clear();
                return;
            }
            cv::Mat mat = OpencvUtil::imageToMatView(input);
            if (mat.empty()) {
                m_params[QStringLiteral("lastError")] =
                    QStringLiteral("圆拟合：输入图像无法转换为 OpenCV 矩阵");
                m_params["moduleStatus"] = false;
                return;
            }
            // 非 8 位输入的显式拒绝（与卡尺同口径）：阈值 1..255 与 findContours 都按 8 位写死，
            // 16 位图直接进 findContours 会抛异常、报错是 OpenCV 原文而非可读原因。
            {
                QString depthWhy;
                if (!OpencvUtil::requireGray8(mat, &depthWhy)) {
                    m_params[QStringLiteral("lastError")] =
                        QStringLiteral("圆拟合：") + depthWhy;
                    m_params[QStringLiteral("moduleStatus")] = false;
                    return;
                }
            }
            if (mat.channels() == 3) {
                cv::cvtColor(mat, mat, cv::COLOR_BGR2GRAY);
            }

            // ROI：只在用户拖出的矩形内找轮廓（宽或高为 0 = 全图，与原行为一致）。
            // 关键是拟合结果要**加回偏移**（见下面 bestCol/bestRow），否则输出会变成 ROI 局部
            // 坐标——对下游标定/定位是错的，而且这种错很难从数值上看出来。
            {
                const int roiRow = m_params.value(QStringLiteral("roiRow"), 0).toInt();
                const int roiCol = m_params.value(QStringLiteral("roiCol"), 0).toInt();
                const int roiW = m_params.value(QStringLiteral("roiWidth"), 0).toInt();
                const int roiH = m_params.value(QStringLiteral("roiHeight"), 0).toInt();
                if (roiW > 0 && roiH > 0) {
                    const cv::Rect box = cv::Rect(roiCol, roiRow, roiW, roiH)
                                         & cv::Rect(0, 0, mat.cols, mat.rows);
                    if (box.empty()) {
                        m_params[QStringLiteral("lastError")] =
                            QStringLiteral("圆拟合：ROI 与输入图像无交集");
                        m_params[QStringLiteral("moduleStatus")] = false;
                        return;
                    }
                    mat = mat(box).clone();
                    roiOffsetX = box.x;
                    roiOffsetY = box.y;
                }
            }

            // OP-051：图像模式用 Otsu 自动阈值——0/255 二值图与旧 threshold(...,1) 等价，
            // 而非零背景灰度图不再整图成前景（否则整图外框会被当成一个假圆拟合）；
            // 均匀灰图下 Otsu 阈值退化为 0、整图反成前景，须先显式判红。
            {
                double minVal = 0.0, maxVal = 0.0;
                cv::minMaxLoc(mat, &minVal, &maxVal);
                if (minVal == maxVal) {
                    m_params[QStringLiteral("lastError")] =
                        QStringLiteral("圆拟合：输入图像灰度均一，无可拟合前景");
                    m_params["moduleStatus"] = false;
                    return;
                }
            }
            cv::Mat bin;
            cv::threshold(mat, bin, 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);

            std::vector<std::vector<cv::Point>> contours;
            cv::findContours(bin, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);

            // 按点数从大到小取前 maxContours 条轮廓，每条轮廓一组候选点
            std::sort(contours.begin(), contours.end(),
                      [](const auto &a, const auto &b) { return a.size() > b.size(); });
            for (size_t i = 0; i < contours.size() && i < static_cast<size_t>(maxContours); ++i) {
                QVector<QPointF> group;
                group.reserve(static_cast<int>(contours[i].size()));
                for (const cv::Point &p : contours[i])
                    group.append(QPointF(p.x, p.y));
                if (!group.isEmpty())
                    groups.append(group);
            }
        }

        // 全部候选点（合并顺序与掩码/逐点距离一一对应）
        const QVector<QPointF> allPoints = FitPointSource::mergeGroups(groups);

        QString failureReason;
        const CircleChoice choice = chooseCircle(groups, allPoints, initType, minPoints,
                                                 rejectPoints, rejectDistance,
                                                 &failureReason);
        if (!choice.valid) {
            m_params[QStringLiteral("lastError")] = failureReason;
            m_params[QStringLiteral("moduleStatus")] = false;
            setOutputData(1, QSharedPointer<DataObject>());
            m_outputImage = m_inputImage;   // 订阅模式下为空图，不影响 Measure 主输出
            return;
        }

        // 加回 ROI 偏移：对外始终是整图坐标
        const double bestCol = choice.col + roiOffsetX;
        const double bestRow = choice.row + roiOffsetY;
        m_params[QStringLiteral("fitRow")] = bestRow;
        m_params[QStringLiteral("fitCol")] = bestCol;
        m_params[QStringLiteral("fitRadius")] = choice.radius;
        m_params[QStringLiteral("fitPointCount")] = choice.usedPoints;
        m_params[QStringLiteral("fitRejectedCount")] = choice.rejectedPoints;
        m_params[QStringLiteral("fitResidual")] = choice.residual;
        m_params[QStringLiteral("fitStatus")] = 1;
        m_params[QStringLiteral("fitInputCount")] = allPoints.size();
        m_params[QStringLiteral("fitMatchedCount")] = choice.usedPoints;

        // 逐点字段（官方「输出拟合点 / 拟合距离 / 匹配点」）：径向距离对**全部输入点**计算，
        // 掩码标记哪些点参与最终拟合；拟合点只输出参与拟合的那些点（整图坐标）。
        QVector<double> pointDistances;
        pointDistances.reserve(allPoints.size());
        QVector<QPointF> matchedPoints;
        matchedPoints.reserve(choice.usedPoints);
        for (int i = 0; i < allPoints.size(); ++i) {
            const QPointF &point = allPoints.at(i);
            const double distance =
                std::fabs(std::hypot(point.x() - choice.col, point.y() - choice.row)
                          - choice.radius);
            pointDistances.append(distance);
            if (choice.usedMask.value(i, false)) {
                matchedPoints.append(QPointF(point.x() + roiOffsetX, point.y() + roiOffsetY));
            }
        }
        m_params[QStringLiteral("fitInputPoints")] =
            FitPointSource::joinPoints(matchedPoints, 2);
        m_params[QStringLiteral("fitPointDistances")] =
            FitPointSource::joinNumbers(pointDistances, 2);
        m_params[QStringLiteral("fitPointMask")] = FitPointSource::joinMask(choice.usedMask);
        m_params[QStringLiteral("fitPointHint")] =
            FitPointSource::pointRowsHint(allPoints.size());

        // 圆起始角度/角度范围：按参与拟合点的圆周覆盖计算（整图坐标）
        double startAngle = 0.0;
        double angleRange = 0.0;
        circleAngularCoverage(matchedPoints, bestCol, bestRow, &startAngle, &angleRange);
        m_params[QStringLiteral("fitStartAngle")] = startAngle;
        m_params[QStringLiteral("fitAngleRange")] = angleRange;

        m_params["moduleStatus"] = true;
        m_outputImage = m_inputImage;

        MeasureResult res;
        res.type = QStringLiteral("circle");
        res.valueName = QStringLiteral("圆心/半径");
        res.valid = true;
        res.value = choice.radius;
        res.point1 = QPointF(bestCol, bestRow);
        res.extraValues = QVector<double>({bestRow, bestCol, choice.radius,
                                           double(choice.usedPoints)});
        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);
    } catch (const std::exception &e) {
        m_params[QStringLiteral("lastError")] =
            QString::fromUtf8(e.what());   // 原因到面板（2026-10-26）
        VFP_DEBUG << "OpencvFitCircleNode error:" << e.what();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    } catch (...) {
        m_params[QStringLiteral("lastError")] = unknownExceptionReason();
        m_params["moduleStatus"] = false;
        m_outputImage.Clear();
    }
}

QWidget *OpencvFitCircleNode::createParamPanel()
{
    return createAutoParamPanel();
}

void OpencvFitCircleNode::updateParamPanel(QWidget *panel)
{
    updateAutoParamPanel(panel);
}

QVector<NodeResultField> OpencvFitCircleNode::resultDisplayFields() const
{
    // VM「模块结果」口径：模块级 耗时/模块状态 + 检测区域（矩形 ROI）+ 圆环结果 +
    // 拟合状态/拟合点数/匹配点数/拟合误差；逐点字段（拟合点/拟合距离/匹配点）按输入规模显示。
    QVector<NodeResultField> fields = HalconNode::resultDisplayFields();
    fields << resultValue(QStringLiteral("fitCol"), QStringLiteral("圆心X"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("fitRow"), QStringLiteral("圆心Y"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("fitRadius"), QStringLiteral("圆半径"),
                          QStringLiteral("px"), 2)
           << resultValue(QStringLiteral("fitStartAngle"), QStringLiteral("圆起始角度"),
                          QStringLiteral("°"), 2)
           << resultValue(QStringLiteral("fitAngleRange"), QStringLiteral("圆角度范围"),
                          QStringLiteral("°"), 2)
           << resultValue(QStringLiteral("fitStatus"), QStringLiteral("拟合状态"),
                          QString(), 0)
           << resultValue(QStringLiteral("fitInputCount"), QStringLiteral("拟合点数"),
                          QString(), 0)
           << resultValue(QStringLiteral("fitMatchedCount"), QStringLiteral("匹配点数"),
                          QString(), 0)
           << resultValue(QStringLiteral("fitResidual"), QStringLiteral("圆拟合误差(本仓RMS)"),
                          QStringLiteral("px"), 3);

    const int inputCount = m_params.value(QStringLiteral("fitInputCount"), 0).toInt();
    if (inputCount > 0 && inputCount <= FitPointSource::maxTablePointRows()) {
        fields << resultPoint(QStringLiteral("fitInputPoints"), QStringLiteral("拟合点%1"),
                              QStringLiteral("坐标"), 2)
               << resultList(QStringLiteral("fitPointDistances"), QStringLiteral("拟合距离%1"),
                             QStringLiteral("距离"), QStringLiteral("px"), 2)
               << resultList(QStringLiteral("fitPointMask"), QStringLiteral("匹配点%1"),
                             QStringLiteral("状态"), QString(), 0);
    } else if (inputCount > FitPointSource::maxTablePointRows()) {
        fields << resultValue(QStringLiteral("fitPointHint"), QStringLiteral("逐点结果"));
    }
    return fields;
}

RoiShape OpencvFitCircleNode::geometryRoi() const
{
    RoiShape s;
    const int w = m_params.value(QStringLiteral("roiWidth"), 0).toInt();
    const int h = m_params.value(QStringLiteral("roiHeight"), 0).toInt();
    if (w <= 0 || h <= 0) {
        return s;   // 未设置 ROI：不显示框（type 保持默认 None）
    }
    s.type = RoiType::Rect;
    s.p1 = QPointF(m_params.value(QStringLiteral("roiCol"), 0).toInt(),
                   m_params.value(QStringLiteral("roiRow"), 0).toInt());
    s.p2 = QPointF(s.p1.x() + w, s.p1.y() + h);
    return s;
}

void OpencvFitCircleNode::applyGeometryRoi(const RoiShape &shape)
{
    // 「清除几何」传进来的是默认构造的 RoiShape（type=None）→ 回到全图
    if (shape.type == RoiType::None) {
        setParam(QStringLiteral("roiRow"), 0);
        setParam(QStringLiteral("roiCol"), 0);
        setParam(QStringLiteral("roiWidth"), 0);
        setParam(QStringLiteral("roiHeight"), 0);
        return;
    }
    if (shape.type != RoiType::Rect) {
        return;
    }
    const QRectF r = QRectF(shape.p1, shape.p2).normalized();
    setParam(QStringLiteral("roiCol"), qRound(r.left()));
    setParam(QStringLiteral("roiRow"), qRound(r.top()));
    setParam(QStringLiteral("roiWidth"), qRound(r.width()));
    setParam(QStringLiteral("roiHeight"), qRound(r.height()));
}
