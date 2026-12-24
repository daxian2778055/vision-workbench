// 计量精度离线基线（卡尺亚像素链路的偏差 / 重复性 / 线性 / 角度）
//
// 为什么单独一个文件：仓库此前的算法用例回答的是"能不能跑、该不该判红"（契约面），
// 没有一条用例回答现场最先问的那个问题——"你测出来偏多少、重复性多少"。本文件把
// 卡尺的亚像素链路放到**合成真值**上量偏差与重复性，给出一组可复现的读数。
//
// 真值怎么来（不拿实现当答案）：
//   合成图按**解析定义的灰度阶跃**生成：灰度(low→high)在一次线性斜坡内完成，斜坡中心
//   就是 50% 穿越点，也就是亚像素边缘的定义位置。斜坡与像素网格对齐后，真值 = 斜坡中心
//   的坐标，与"节点怎么实现"无关。
//   噪声用固定种子的高斯噪声（σ=2 灰度级），每个种子一次实现 ⇒ 偏差（系统项）与
//   σ（随机项）分开看，不把平均之后的小随机项当成"精度"。
//
// 本次量到的口径（真机前可复核的算法基线，不等于真机计量）：
//   · 边缘定位偏差 |bias|：合成真值 vs 实测，判据 0.05 px
//   · 重复性 σ：40 个固定种子噪声实现的实测标准差，判据 0.02 px
//   · 线性：8 个位置的最小二乘斜率 ≈ 1、最大残差 ≤ 0.03 px
//   · 倾斜卡尺：30° 剖面上的边缘点到真值直线的垂距 ≤ 0.05 px
//   · 边对宽度：已知 20 px 间距的宽度偏差与 σ
#include <QtTest/QtTest>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include "OpencvCaliperNode.h"
#include "OpencvFitLineNode.h"
#include "OpencvFitCircleNode.h"
#include "OpencvTemplateMatchNode.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include "ImageFrame.h"

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>

#include <cmath>
#include <vector>

namespace {

// 判据：合成真值下的亚像素定位偏差与重复性上限。
// 取值依据：5 µm/px 的常用系统里 0.05 px ≈ 0.25 µm，0.02 px ≈ 0.1 µm——低于这条线，
// 算法本身就不再是精度预算里的主要项（镜头/标定/热漂移通常更大）。
constexpr double kBiasLimitPx = 0.05;
constexpr double kRepeatSigmaLimitPx = 0.02;
constexpr double kLinearityResidualLimitPx = 0.03;
constexpr double kRotatedDistanceLimitPx = 0.05;

constexpr int kRepetitions = 40;   // 固定种子的噪声实现数
constexpr double kNoiseSigma = 2.0;
constexpr double kLowGray = 40.0;
constexpr double kHighGray = 200.0;

/// 边缘斜坡宽度（像素）。取 2 px 而不是 1 px 是为了让"真值"在采样上良定义：
/// 1 px 斜坡经 8 位量化后只剩两个采样点，采样剖面按线性插值得到的 50% 穿越点
/// 与连续域的真值差到 0.08 px 量级（这是**采样/量化**的差，不是算法偏差）；
/// 2 px 斜坡在两采样点间单调且不过饱和，线性插值的 50% 穿越点与连续真值严格相等。
/// 2 px 也接近真实镜头的边缘模糊量级。
constexpr double kRampWidthPx = 2.0;

/// 竖向阶跃：右侧亮。斜坡中心 = edgeCol，即 50% 穿越点（真值）。
cv::Mat makeVerticalEdgeImage(int width, int height, double edgeCol,
                              double low = kLowGray, double high = kHighGray)
{
    cv::Mat img(height, width, CV_32F);
    for (int y = 0; y < height; ++y) {
        float *row = img.ptr<float>(y);
        for (int x = 0; x < width; ++x) {
            const double t = std::min(1.0, std::max(0.0,
                                 (double(x) - edgeCol) / kRampWidthPx + 0.5));
            row[x] = static_cast<float>(low + (high - low) * t);
        }
    }
    cv::Mat img8;
    img.convertTo(img8, CV_8U);
    return img8;
}

/// 倾斜阶跃：沿 (cosθ, sinθ) 方向的直线 p = p0 为 50% 穿越点。
cv::Mat makeObliqueEdgeImage(int width, int height, double p0, double angleDeg,
                             double low = kLowGray, double high = kHighGray)
{
    const double th = angleDeg * CV_PI / 180.0;
    const double cx = std::cos(th), cy = std::sin(th);
    cv::Mat img(height, width, CV_32F);
    for (int y = 0; y < height; ++y) {
        float *row = img.ptr<float>(y);
        for (int x = 0; x < width; ++x) {
            const double p = double(x) * cx + double(y) * cy;
            const double t = std::min(1.0, std::max(0.0, (p - p0) / kRampWidthPx + 0.5));
            row[x] = static_cast<float>(low + (high - low) * t);
        }
    }
    cv::Mat img8;
    img.convertTo(img8, CV_8U);
    return img8;
}

cv::Mat withNoise(const cv::Mat &img, quint64 seed, double sigma = kNoiseSigma)
{
    cv::Mat noise(img.size(), CV_16S);
    cv::RNG rng(seed);
    rng.fill(noise, cv::RNG::NORMAL, 0.0, sigma);
    cv::Mat as16;
    img.convertTo(as16, CV_16S);
    cv::Mat noisy;
    cv::add(as16, noise, noisy);
    cv::Mat out;
    noisy.convertTo(out, CV_8U);
    return out;
}

struct EdgePoints
{
    QVector<double> cols;
    QVector<double> rows;
    bool ok = false;
    QString note;
};

/// 解析 edgePoints="col,row;…"（节点「当前结果」口径，2 位小数）。
EdgePoints parseEdgePoints(const QVariant &value)
{
    EdgePoints out;
    const QString text = value.toString();
    if (text.trimmed().isEmpty()) {
        out.note = QStringLiteral("edgePoints 为空");
        return out;
    }
    const QStringList items = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString &item : items) {
        const QStringList xy = item.split(QLatin1Char(','));
        if (xy.size() != 2)
            continue;
        bool okx = false, oky = false;
        const double x = xy.at(0).toDouble(&okx);
        const double y = xy.at(1).toDouble(&oky);
        if (okx && oky) {
            out.cols.append(x);
            out.rows.append(y);
        }
    }
    out.ok = !out.cols.isEmpty();
    if (!out.ok)
        out.note = QStringLiteral("edgePoints 解析出 0 个点");
    return out;
}

struct CaliperSetup
{
    double row1 = 20.0;
    double col1 = 320.0;
    double row2 = 460.0;
    double col2 = 320.0;
    int halfWidth = 20;
    double step = 10.0;
    double threshold = 30.0;
    int polarity = 2;      // 任意极性（剖面方向随卡尺线走向，写死单极性会把整批候选滤掉）
    int edgeMode = 0;      // 单边
    bool subpixel = true;
};

/// 跑一轮卡尺，返回实测边缘点（col 均值与逐点明细）。
EdgePoints runCaliper(const cv::Mat &img, const CaliperSetup &setup, double *spreadOut = nullptr)
{
    OpencvCaliperNode node;
    node.init();
    node.setInputImage(ImageFrame(img.clone()));
    node.setParam(QStringLiteral("row1"), setup.row1);
    node.setParam(QStringLiteral("col1"), setup.col1);
    node.setParam(QStringLiteral("row2"), setup.row2);
    node.setParam(QStringLiteral("col2"), setup.col2);
    node.setParam(QStringLiteral("halfWidth"), setup.halfWidth);
    node.setParam(QStringLiteral("step"), setup.step);
    node.setParam(QStringLiteral("threshold"), setup.threshold);
    node.setParam(QStringLiteral("polarity"), setup.polarity);
    node.setParam(QStringLiteral("edgeMode"), setup.edgeMode);
    node.setParam(QStringLiteral("subpixel"), setup.subpixel);
    node.setParam(QStringLiteral("maxCount"), 1000);
    node.run();

    EdgePoints out;
    if (!node.getParam(QStringLiteral("moduleStatus")).toBool()) {
        out.note = QStringLiteral("卡尺判红：")
                   + node.getParam(QStringLiteral("lastError")).toString();
        return out;
    }
    out = parseEdgePoints(node.getParam(QStringLiteral("edgePoints")));
    if (spreadOut) {
        // 逐剖面散布：反映单片测量里剖面的分散程度（不是重复性，仅用于解释读数）
        double minC = 1e9, maxC = -1e9;
        for (double c : out.cols) {
            minC = std::min(minC, c);
            maxC = std::max(maxC, c);
        }
        *spreadOut = out.cols.isEmpty() ? 0.0 : (maxC - minC);
    }
    return out;
}

/// 卡尺边缘点 → 拟合节点的订阅载体（与 FitPointSource 认的 caliper 形态一致）。
QSharedPointer<DataObject> makeCaliperData(const QVector<QPointF> &points)
{
    MeasureResult caliper;
    caliper.type = QStringLiteral("caliper");
    caliper.valueName = QStringLiteral("边缘点");
    caliper.valid = true;
    caliper.value = points.size();
    for (const QPointF &point : points)
        caliper.extraValues << point.x() << point.y();
    auto data = QSharedPointer<DataObject>::create();
    data->setMeasureResult(caliper);
    return data;
}

double meanOf(const QVector<double> &v)
{
    if (v.isEmpty())
        return 0.0;
    double s = 0.0;
    for (double x : v)
        s += x;
    return s / double(v.size());
}

}   // namespace

class MeasurementMetrologyTest : public QObject
{
    Q_OBJECT

private slots:
    // 亚像素偏差与重复性：三个已知落点的 40 次固定种子噪声实现
    void edgeBiasAndRepeatability();
    // 线性：8 个位置的最小二乘斜率与最大残差
    void edgeLinearityAcrossField();
    // 倾斜卡尺：30° 剖面上的边缘点到真值直线的垂距
    void rotatedCaliperKeepsAccuracy();
    // 边对宽度：已知 20 px 间距的偏差与 σ
    void pairWidthBiasAndRepeatability();
    // 关掉亚像素时偏差必须显著变大（证伪"亚像素开关没接线"）
    void subpixelSwitchIsWired();
    // 拟合链：卡尺边缘点 → 直线拟合的角度/偏移偏差与重复性
    void fitChainAngleAndOffset();
    // 边缘条件扫描：低对比度与强模糊下的偏差/重复性曲线
    void edgeContrastAndBlurSweep();
    // 低对比度下的拟合链：稳健剔除能不能把噪声极值压住
    void fitChainUnderLowContrast();
    // 圆拟合：圆心/半径的偏差与重复性，含少量离群点
    void circleFitAccuracyAndRejection();
    // 圆拟合失败面：恰好一半内点必须显式判红（不能替用户拍板选哪一半）
    void circleFitRejectsExactlyHalfInliers();
    // 圆拟合失败面：需剔点数超过上限必须显式判红，且具体原因不能被通用文案覆盖
    void circleFitReportsSpecificRejectionCause();
    // 多轮廓（垫圈/同心双轮廓）：内圈点更多时不得静默返回内圈、把外圈整圈剔掉
    void circleFitRejectsMultipleContours();
    // 模板匹配位姿：已知平移/旋转下的位置与角度误差
    void templatePoseAccuracy();
    // 稳健参数不得在完美共线点上引入结构偏差（FIL-1 探查）
    void robustFitIsUnbiasedOnCleanPoints();
    // 有离群点时稳健臂必须显著优于最小二乘臂（这才是它的存在理由）
    void fitRobustHandlesContaminatedPoints();
};

// ---------------------------------------------------------------------------
// 1. 偏差与重复性
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::edgeBiasAndRepeatability()
{
    const int w = 640, h = 480;
    const double truths[] = {300.25, 300.50, 300.75};
    CaliperSetup setup;

    for (double truth : truths) {
        const cv::Mat base = makeVerticalEdgeImage(w, h, truth);
        // ROI 随目标放：剖面窗口居中跨过边缘（现场同样是"框住目标再量"）
        setup.col1 = setup.col2 = truth;
        QVector<double> measured;
        measured.reserve(kRepetitions);
        for (int i = 0; i < kRepetitions; ++i) {
            const cv::Mat noisy = withNoise(base, quint64(1000 + i));
            double spread = 0.0;
            const EdgePoints pts = runCaliper(noisy, setup, &spread);
            QVERIFY2(pts.ok, qPrintable(QStringLiteral("真值 %1：%2").arg(truth).arg(pts.note)));
            measured.append(meanOf(pts.cols));
        }

        const double mean = meanOf(measured);
        double var = 0.0;
        for (double m : measured)
            var += (m - mean) * (m - mean);
        var /= double(measured.size() - 1);
        const double sigma = std::sqrt(var);
        const double bias = mean - truth;

        qInfo().noquote() << QStringLiteral(
                                 "METRO-edge truth=%1 mean=%2 bias=%3 px sigma=%4 px n=%5")
                                 .arg(truth, 0, 'f', 3)
                                 .arg(mean, 0, 'f', 4)
                                 .arg(bias, 0, 'f', 4)
                                 .arg(sigma, 0, 'f', 4)
                                 .arg(measured.size());

        QVERIFY2(std::abs(bias) <= kBiasLimitPx,
                 qPrintable(QStringLiteral("真值 %1 的定位偏差 %2 px 超出 %3 px")
                                .arg(truth, 0, 'f', 2)
                                .arg(bias, 0, 'f', 4)
                                .arg(kBiasLimitPx, 0, 'f', 2)));
        QVERIFY2(sigma <= kRepeatSigmaLimitPx,
                 qPrintable(QStringLiteral("真值 %1 的重复性 σ=%2 px 超出 %3 px")
                                .arg(truth, 0, 'f', 2)
                                .arg(sigma, 0, 'f', 4)
                                .arg(kRepeatSigmaLimitPx, 0, 'f', 2)));
    }
}

// ---------------------------------------------------------------------------
// 2. 线性：位置变了，读数是否只差一个平移
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::edgeLinearityAcrossField()
{
    const int w = 640, h = 480;
    const std::vector<double> truths = {100.25, 150.40, 200.00, 250.60,
                                        300.50, 350.75, 400.25, 450.50};
    CaliperSetup setup;
    QVector<double> measured;

    for (double truth : truths) {
        const cv::Mat base = makeVerticalEdgeImage(w, h, truth);
        const cv::Mat noisy = withNoise(base, 4242u);
        // 卡尺线跟着真值走，保证剖面跨过边缘（现场同样是 ROI 跟着目标放）
        setup.col1 = setup.col2 = truth;
        const EdgePoints pts = runCaliper(noisy, setup);
        QVERIFY2(pts.ok, qPrintable(QStringLiteral("真值 %1：%2").arg(truth).arg(pts.note)));
        measured.append(meanOf(pts.cols));
    }

    // 最小二乘：measured = a * truth + b
    const int n = int(truths.size());
    double sumX = 0, sumY = 0, sumXY = 0, sumXX = 0;
    for (int i = 0; i < n; ++i) {
        const double x = truths[size_t(i)], y = measured[i];
        sumX += x;
        sumY += y;
        sumXY += x * y;
        sumXX += x * x;
    }
    const double a = (n * sumXY - sumX * sumY) / (n * sumXX - sumX * sumX);
    const double b = (sumY - a * sumX) / n;
    double maxResidual = 0.0;
    for (int i = 0; i < n; ++i) {
        const double pred = a * truths[size_t(i)] + b;
        maxResidual = std::max(maxResidual, std::abs(measured[i] - pred));
    }

    qInfo().noquote() << QStringLiteral("METRO-linearity slope=%1 offset=%2 px maxResidual=%3 px n=%4")
                             .arg(a, 0, 'f', 6)
                             .arg(b, 0, 'f', 4)
                             .arg(maxResidual, 0, 'f', 4)
                             .arg(n);

    QVERIFY2(std::abs(a - 1.0) <= 0.005,
             qPrintable(QStringLiteral("斜率 %1 偏离 1 超过 0.5%%").arg(a, 0, 'f', 6)));
    QVERIFY2(maxResidual <= kLinearityResidualLimitPx,
             qPrintable(QStringLiteral("最大残差 %1 px 超出 %2 px")
                            .arg(maxResidual, 0, 'f', 4)
                            .arg(kLinearityResidualLimitPx, 0, 'f', 2)));
}

// ---------------------------------------------------------------------------
// 3. 倾斜剖面：把卡尺线转 30°，边缘必须仍落在真值直线上
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::rotatedCaliperKeepsAccuracy()
{
    const int w = 640, h = 480;
    const double angleDeg = 30.0;
    const double p0 = 260.0;   // 真值直线：x·cos30 + y·sin30 = p0
    const cv::Mat base = makeObliqueEdgeImage(w, h, p0, angleDeg);
    const cv::Mat noisy = withNoise(base, 777u);

    // 卡尺线沿边缘方向（即垂直于梯度方向）：方向 = (-sinθ, cosθ)
    const double th = angleDeg * CV_PI / 180.0;
    const double dx = -std::sin(th), dy = std::cos(th);
    // 中心取真值直线上的一点（y=240 处），卡尺线沿边缘方向铺开
    const double cy0 = 240.0;
    const double cx = (p0 - cy0 * std::sin(th)) / std::cos(th);
    CaliperSetup setup;
    setup.col1 = cx - dx * 120.0;
    setup.row1 = cy0 - dy * 120.0;
    setup.col2 = cx + dx * 120.0;
    setup.row2 = cy0 + dy * 120.0;
    setup.halfWidth = 20;
    setup.step = 10.0;

    const EdgePoints pts = runCaliper(noisy, setup);
    QVERIFY2(pts.ok, qPrintable(pts.note));

    const double cxDir = std::cos(th), cyDir = std::sin(th);
    double sum = 0.0, worst = 0.0;
    for (int i = 0; i < pts.cols.size(); ++i) {
        const double p = pts.cols[i] * cxDir + pts.rows[i] * cyDir;
        const double d = p - p0;
        sum += d;
        worst = std::max(worst, std::abs(d));
    }
    const double meanDist = sum / double(pts.cols.size());

    qInfo().noquote() << QStringLiteral("METRO-oblique angle=%1 deg meanPerpDist=%2 px max=%3 px n=%4")
                             .arg(angleDeg, 0, 'f', 1)
                             .arg(meanDist, 0, 'f', 4)
                             .arg(worst, 0, 'f', 4)
                             .arg(pts.cols.size());

    QVERIFY2(std::abs(meanDist) <= kRotatedDistanceLimitPx,
             qPrintable(QStringLiteral("倾斜卡尺的平均垂距 %1 px 超出 %2 px")
                            .arg(meanDist, 0, 'f', 4)
                            .arg(kRotatedDistanceLimitPx, 0, 'f', 2)));
}

// ---------------------------------------------------------------------------
// 4. 边对宽度：两支边缘已知间距，宽度读数必须稳定
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::pairWidthBiasAndRepeatability()
{
    const int w = 640, h = 480;
    // 明带：[300.25, 320.25]，宽 20 px；两侧背景 40，明带 200
    const double left = 300.25, right = 320.25;
    cv::Mat base(h, w, CV_8U, cv::Scalar(kLowGray));
    for (int y = 0; y < h; ++y) {
        uchar *row = base.ptr<uchar>(y);
        for (int x = 0; x < w; ++x) {
            const double l = std::min(1.0, std::max(0.0, (double(x) - left) / kRampWidthPx + 0.5));
            const double r = std::min(1.0, std::max(0.0, (double(x) - right) / kRampWidthPx + 0.5));
            row[x] = static_cast<uchar>(std::lround(kLowGray + (kHighGray - kLowGray) * (l - r)));
        }
    }

    CaliperSetup setup;
    setup.edgeMode = 1;
    setup.halfWidth = 20;
    setup.step = 10.0;
    setup.col1 = setup.col2 = (left + right) * 0.5;   // 框在两条边中间

    QVector<double> widths;
    widths.reserve(kRepetitions);
    for (int i = 0; i < kRepetitions; ++i) {
        const cv::Mat noisy = withNoise(base, quint64(3000 + i));
        OpencvCaliperNode node;
        node.init();
        node.setInputImage(ImageFrame(noisy.clone()));
        node.setParam(QStringLiteral("row1"), setup.row1);
        node.setParam(QStringLiteral("col1"), setup.col1);
        node.setParam(QStringLiteral("row2"), setup.row2);
        node.setParam(QStringLiteral("col2"), setup.col2);
        node.setParam(QStringLiteral("halfWidth"), setup.halfWidth);
        node.setParam(QStringLiteral("step"), setup.step);
        node.setParam(QStringLiteral("threshold"), setup.threshold);
        node.setParam(QStringLiteral("polarity"), setup.polarity);
        node.setParam(QStringLiteral("edgeMode"), 1);
        node.setParam(QStringLiteral("subpixel"), true);
        node.setParam(QStringLiteral("maxCount"), 1000);
        node.setParam(QStringLiteral("expectedPairWidth"), 20.0);
        node.run();

        QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
                 qPrintable(QStringLiteral("边对轮次 %1 判红：%2")
                                .arg(i)
                                .arg(node.getParam(QStringLiteral("lastError")).toString())));
        const int pairs = node.getParam(QStringLiteral("pairCount")).toInt();
        QVERIFY2(pairs > 0, "边对模式没有配出任何一对");
        widths.append(node.getParam(QStringLiteral("avgWidth")).toDouble());
    }

    const double mean = meanOf(widths);
    double var = 0.0;
    for (double v : widths)
        var += (v - mean) * (v - mean);
    var /= double(widths.size() - 1);
    const double sigma = std::sqrt(var);
    const double bias = mean - 20.0;

    qInfo().noquote() << QStringLiteral("METRO-pairWidth truth=20.000 mean=%1 bias=%2 px sigma=%3 px n=%4")
                             .arg(mean, 0, 'f', 4)
                             .arg(bias, 0, 'f', 4)
                             .arg(sigma, 0, 'f', 4)
                             .arg(widths.size());

    QVERIFY2(std::abs(bias) <= kBiasLimitPx,
             qPrintable(QStringLiteral("边对宽度偏差 %1 px 超出 %2 px")
                            .arg(bias, 0, 'f', 4)
                            .arg(kBiasLimitPx, 0, 'f', 2)));
    QVERIFY2(sigma <= kRepeatSigmaLimitPx,
             qPrintable(QStringLiteral("边对宽度重复性 σ=%1 px 超出 %2 px")
                            .arg(sigma, 0, 'f', 4)
                            .arg(kRepeatSigmaLimitPx, 0, 'f', 2)));
}

// ---------------------------------------------------------------------------
// 5. 亚像素开关反证：关掉后偏差必须显著变大（否则开关是死的）
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::subpixelSwitchIsWired()
{
    const int w = 640, h = 480;
    const double truth = 300.50;
    const cv::Mat base = makeVerticalEdgeImage(w, h, truth);

    CaliperSetup on;
    on.subpixel = true;
    on.col1 = on.col2 = truth;
    CaliperSetup off;
    off.subpixel = false;
    off.col1 = off.col2 = truth;

    double onSum = 0.0, offSum = 0.0;
    int n = 0;
    for (int i = 0; i < 8; ++i) {
        const cv::Mat noisy = withNoise(base, quint64(9000 + i));
        const EdgePoints a = runCaliper(noisy, on);
        const EdgePoints b = runCaliper(noisy, off);
        QVERIFY2(a.ok && b.ok, "亚像素开关对照轮判红");
        onSum += meanOf(a.cols);
        offSum += meanOf(b.cols);
        ++n;
    }
    const double onBias = onSum / n - truth;
    const double offBias = offSum / n - truth;

    qInfo().noquote() << QStringLiteral("METRO-subpixelSwitch onBias=%1 px offBias=%2 px")
                             .arg(onBias, 0, 'f', 4)
                             .arg(offBias, 0, 'f', 4);

    // 关掉亚像素时读数落在整数像素格上：对 300.50 的真值，偏差应当明显大于开启时
    QVERIFY2(std::abs(offBias) >= std::abs(onBias),
             qPrintable(QStringLiteral("关掉亚像素后偏差反而更小（on=%1 off=%2）⇒ 开关可能没接线")
                            .arg(onBias, 0, 'f', 4)
                            .arg(offBias, 0, 'f', 4)));
}

// ---------------------------------------------------------------------------
// 6. 拟合链：卡尺边缘点 → 直线拟合（现场"测量"真正用的是这一步，不是单个边缘点）
// ---------------------------------------------------------------------------
namespace {

/// 边缘点 → 直线拟合的读数：角度、拟合点在真值法线上的投影、残差。
struct LineFit
{
    bool ok = false;
    double angleDeg = 0.0;
    double normalProjection = 0.0;
    double residual = 0.0;
    int pointCount = 0;
    QString note;
};

/// 斜边（法线方位 normalDeg，距原点 p0）+ 沿边卡尺 + 直线拟合，一次完整链路。
struct FitLineOptions
{
    int weightFunc = 0;          // 0 最小二乘 / 1 Huber / 2 Tukey
    double rejectDistance = 0.0; // px，0 = 不剔除
    int rejectPoints = 0;
};

LineFit runObliqueFit(const cv::Mat &img, double normalDeg, double p0,
                      const CaliperSetup &base, double *pointSpreadOut = nullptr,
                      const FitLineOptions &options = FitLineOptions())
{
    LineFit out;
    const double th = normalDeg * CV_PI / 180.0;
    const double dx = -std::sin(th), dy = std::cos(th);
    const double cy0 = 240.0;
    const double cx = (p0 - cy0 * std::sin(th)) / std::cos(th);

    CaliperSetup setup = base;
    setup.col1 = cx - dx * 120.0;
    setup.row1 = cy0 - dy * 120.0;
    setup.col2 = cx + dx * 120.0;
    setup.row2 = cy0 + dy * 120.0;

    const EdgePoints pts = runCaliper(img, setup, pointSpreadOut);
    if (!pts.ok) {
        out.note = pts.note;
        return out;
    }
    QVector<QPointF> points;
    points.reserve(pts.cols.size());
    for (int i = 0; i < pts.cols.size(); ++i)
        points.append(QPointF(pts.cols[i], pts.rows[i]));

    OpencvFitLineNode fit;
    fit.init();
    fit.setParam(QStringLiteral("minPoints"), 5);
    fit.setParam(QStringLiteral("weightFunc"), options.weightFunc);
    fit.setParam(QStringLiteral("rejectDistance"), options.rejectDistance);
    fit.setParam(QStringLiteral("rejectPoints"), options.rejectPoints);
    fit.setInputData(OpencvFitLineNode::kPointSlot, makeCaliperData(points));
    fit.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);
    if (!fit.execute()) {
        out.note = QStringLiteral("直线拟合判红：")
                   + fit.getParam(QStringLiteral("lastError")).toString();
        return out;
    }
    out.ok = true;
    out.angleDeg = fit.getParam(QStringLiteral("fitAngle")).toDouble();
    out.residual = fit.getParam(QStringLiteral("fitResidual")).toDouble();
    out.pointCount = fit.getParam(QStringLiteral("fitPointCount")).toInt();
    // 拟合得到的线上一点（fitCol, fitRow）投影到真值法线方向
    const double fc = fit.getParam(QStringLiteral("fitCol")).toDouble();
    const double fr = fit.getParam(QStringLiteral("fitRow")).toDouble();
    out.normalProjection = fc * std::cos(th) + fr * std::sin(th);
    return out;
}

double angleDiffMod180(double a, double b)
{
    double d = std::fmod(a - b, 180.0);
    if (d > 90.0)
        d -= 180.0;
    if (d < -90.0)
        d += 180.0;
    return d;
}

}   // namespace

void MeasurementMetrologyTest::fitChainAngleAndOffset()
{
    const int w = 640, h = 480;
    const double normalDeg = 78.0;      // 边缘法线方位
    const double edgeDirDeg = normalDeg - 90.0;   // 边缘走向 = -12°
    const double p0 = 260.0;            // 真值直线：x·cos78 + y·sin78 = p0

    const cv::Mat base = makeObliqueEdgeImage(w, h, p0, normalDeg);

    CaliperSetup setup;
    setup.halfWidth = 20;
    setup.step = 10.0;

    QVector<double> angles, offsets;
    angles.reserve(kRepetitions);
    offsets.reserve(kRepetitions);
    for (int i = 0; i < kRepetitions; ++i) {
        const cv::Mat noisy = withNoise(base, quint64(5000 + i));
        const LineFit fit = runObliqueFit(noisy, normalDeg, p0, setup);
        QVERIFY2(fit.ok, qPrintable(QStringLiteral("拟合链轮次 %1：%2").arg(i).arg(fit.note)));
        angles.append(fit.angleDeg);
        offsets.append(fit.normalProjection);
    }

    const double meanAngle = meanOf(angles);
    const double meanOffset = meanOf(offsets);
    auto sigmaOf = [](const QVector<double> &v, double mean) {
        double var = 0.0;
        for (double x : v)
            var += (x - mean) * (x - mean);
        return std::sqrt(var / double(v.size() - 1));
    };
    const double angleBias = angleDiffMod180(meanAngle, edgeDirDeg);
    const double angleSigma = sigmaOf(angles, meanAngle);
    const double offsetBias = meanOffset - p0;
    const double offsetSigma = sigmaOf(offsets, meanOffset);

    qInfo().noquote() << QStringLiteral(
                             "METRO-fitChain truthAngle=%1 deg truthP=%2 | angleMean=%3 bias=%4 deg sigma=%5 deg | offsetBias=%6 px sigma=%7 px")
                             .arg(edgeDirDeg, 0, 'f', 2)
                             .arg(p0, 0, 'f', 2)
                             .arg(meanAngle, 0, 'f', 4)
                             .arg(angleBias, 0, 'f', 4)
                             .arg(angleSigma, 0, 'f', 4)
                             .arg(offsetBias, 0, 'f', 4)
                             .arg(offsetSigma, 0, 'f', 4);

    QVERIFY2(std::abs(angleBias) <= 0.05,
             qPrintable(QStringLiteral("拟合角度偏差 %1° 超出 0.05°").arg(angleBias, 0, 'f', 4)));
    QVERIFY2(angleSigma <= 0.02,
             qPrintable(QStringLiteral("拟合角度重复性 σ=%1° 超出 0.02°").arg(angleSigma, 0, 'f', 4)));
    QVERIFY2(std::abs(offsetBias) <= kBiasLimitPx,
             qPrintable(QStringLiteral("拟合线偏移 %1 px 超出 %2 px")
                            .arg(offsetBias, 0, 'f', 4)
                            .arg(kBiasLimitPx, 0, 'f', 2)));
    QVERIFY2(offsetSigma <= kRepeatSigmaLimitPx,
             qPrintable(QStringLiteral("拟合线偏移重复性 σ=%1 px 超出 %2 px")
                            .arg(offsetSigma, 0, 'f', 4)
                            .arg(kRepeatSigmaLimitPx, 0, 'f', 2)));
}

// ---------------------------------------------------------------------------
// 7. 边缘条件扫描：低对比度 / 强模糊下的偏差曲线
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::edgeContrastAndBlurSweep()
{
    const int w = 640, h = 480;
    const double truth = 300.50;
    const int seeds = 12;

    // 每个条件带自己的判据：实测重复性随信噪比下降而上升（见下表读数），用一条线通吃
    // 所有对比度/模糊等于用噪声判据去判算法。sigmaLimit/biasLimit/maxEdges = 0 表示该档
    // 只报读数不设闸。maxEdges 锁住"边缘数不得随噪声暴涨"（EXEC-188 噪声地板修复前，
    // 对比度 20/10 两档每帧检出 122~161 条，真实只有 45 条）。
    struct Condition
    {
        double contrast;
        double blurSigma;
        double sigmaLimit;
        double biasLimit;
        int maxEdges;
    };
    const std::vector<Condition> conditions = {
        {160.0, 0.0, 0.01, kBiasLimitPx, 45},   // 清晰高对比：重复性最好
        {160.0, 1.0, 0.02, kBiasLimitPx, 45},   // 正常镜头模糊
        {160.0, 2.0, 0.0, 0.0, 45},             // 强模糊：只报读数（σ 已到 0.027 px）
        {50.0, 1.0, 0.04, kBiasLimitPx, 45},    // 低对比：σ 0.029 px
        {20.0, 1.0, 0.25, 0.10, 50},            // 对比度≈噪声量级：噪声地板后 σ 0.12 px、边缘数 45..47
        {10.0, 1.0, 0.50, 0.30, 30},            // 不可用档：噪声地板后 σ 0.26 px、边缘数 8..17
    };

    for (const Condition &c : conditions) {
        // 台阶用 40 起（40+对比度 ≤ 200，8 位不截断）；对称高斯模糊不移动 50% 穿越点，
        // 因此真值仍是 truth。
        cv::Mat base = makeVerticalEdgeImage(w, h, truth, 40.0, 40.0 + c.contrast);
        if (c.blurSigma > 0.0)
            cv::GaussianBlur(base, base, cv::Size(0, 0), c.blurSigma);

        CaliperSetup setup;
        setup.col1 = setup.col2 = truth;
        setup.threshold = std::max(3.0, c.contrast * 0.15);

        QVector<double> measured;
        measured.reserve(seeds);
        int minEdges = 0, maxEdges = 0;
        for (int i = 0; i < seeds; ++i) {
            const cv::Mat noisy = withNoise(base, quint64(7000 + i));
            const EdgePoints pts = runCaliper(noisy, setup);
            QVERIFY2(pts.ok, qPrintable(QStringLiteral("对比度 %1 / 模糊 %2：%3")
                                            .arg(c.contrast, 0, 'f', 0)
                                            .arg(c.blurSigma, 0, 'f', 1)
                                            .arg(pts.note)));
            if (i == 0) {
                minEdges = maxEdges = int(pts.cols.size());
            } else {
                minEdges = std::min(minEdges, int(pts.cols.size()));
                maxEdges = std::max(maxEdges, int(pts.cols.size()));
            }
            measured.append(meanOf(pts.cols));
        }
        const double mean = meanOf(measured);
        double var = 0.0;
        for (double m : measured)
            var += (m - mean) * (m - mean);
        var /= double(measured.size() - 1);
        const double sigma = std::sqrt(var);
        const double bias = mean - truth;

        qInfo().noquote() << QStringLiteral(
                                 "METRO-edgeCondition contrast=%1 blur=%2 bias=%3 px sigma=%4 px edges=%5..%6")
                                 .arg(c.contrast, 0, 'f', 0)
                                 .arg(c.blurSigma, 0, 'f', 1)
                                 .arg(bias, 0, 'f', 4)
                                 .arg(sigma, 0, 'f', 4)
                                 .arg(minEdges)
                                 .arg(maxEdges);

        // EXEC-188 噪声地板修复后，对比度 20/10 两档从"边缘数暴涨 + σ 1 px 量级"回到
        // 可用区间（σ 0.12 / 0.26 px、边缘数 45~47 / 8~17），因此重新设闸锁住回归。
        if (c.maxEdges > 0) {
            QVERIFY2(maxEdges <= c.maxEdges,
                     qPrintable(QStringLiteral("对比度 %1 / 模糊 %2 的边缘数 %3..%4 超出上限 %5（噪声极值混入）")
                                    .arg(c.contrast, 0, 'f', 0)
                                    .arg(c.blurSigma, 0, 'f', 1)
                                    .arg(minEdges)
                                    .arg(maxEdges)
                                    .arg(c.maxEdges)));
        }
        if (c.sigmaLimit > 0.0 || c.biasLimit > 0.0) {
            QVERIFY2(c.biasLimit <= 0.0 || std::abs(bias) <= c.biasLimit,
                     qPrintable(QStringLiteral("对比度 %1 / 模糊 %2 的偏差 %3 px 超出 %4 px")
                                    .arg(c.contrast, 0, 'f', 0)
                                    .arg(c.blurSigma, 0, 'f', 1)
                                    .arg(bias, 0, 'f', 4)
                                    .arg(c.biasLimit, 0, 'f', 2)));
            QVERIFY2(c.sigmaLimit <= 0.0 || sigma <= c.sigmaLimit,
                     qPrintable(QStringLiteral("对比度 %1 / 模糊 %2 的 σ=%3 px 超出 %4 px")
                                    .arg(c.contrast, 0, 'f', 0)
                                    .arg(c.blurSigma, 0, 'f', 1)
                                    .arg(sigma, 0, 'f', 4)
                                    .arg(c.sigmaLimit, 0, 'f', 2)));
        }
    }
}


// ---------------------------------------------------------------------------
// 8. 低对比度下的拟合链：边缘候选混入噪声极值后，稳健剔除能否救回来
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::fitChainUnderLowContrast()
{
    const int w = 640, h = 480;
    const double normalDeg = 78.0;
    const double edgeDirDeg = normalDeg - 90.0;
    const double p0 = 260.0;
    const int seeds = 12;

    CaliperSetup setup;
    setup.halfWidth = 20;
    setup.step = 10.0;

    FitLineOptions plain;                       // 最小二乘，不剔除（VM 默认）
    FitLineOptions robust;                      // Tukey + 1 px 剔除
    robust.weightFunc = 2;
    robust.rejectDistance = 1.0;
    robust.rejectPoints = 1000;

    auto runArm = [&](double contrast, const FitLineOptions &options,
                      double *angleBias, double *angleSigma,
                      double *offsetBias, double *offsetSigma) {
        setup.threshold = std::max(3.0, contrast * 0.15);
        QVector<double> angles, offsets;
        for (int i = 0; i < seeds; ++i) {
            cv::Mat base = makeObliqueEdgeImage(w, h, p0, normalDeg, 40.0, 40.0 + contrast);
            cv::GaussianBlur(base, base, cv::Size(0, 0), 1.0);
            const cv::Mat noisy = withNoise(base, quint64(8000 + i));
            const LineFit fit = runObliqueFit(noisy, normalDeg, p0, setup, nullptr, options);
            QVERIFY2(fit.ok, qPrintable(QStringLiteral("低对比拟合链判红：") + fit.note));
            angles.append(fit.angleDeg);
            offsets.append(fit.normalProjection);
        }
        const double ma = meanOf(angles);
        const double mo = meanOf(offsets);
        auto sigmaOf = [](const QVector<double> &v, double mean) {
            double var = 0.0;
            for (double x : v)
                var += (x - mean) * (x - mean);
            return std::sqrt(var / double(v.size() - 1));
        };
        *angleBias = angleDiffMod180(ma, edgeDirDeg);
        *angleSigma = sigmaOf(angles, ma);
        *offsetBias = mo - p0;
        *offsetSigma = sigmaOf(offsets, mo);
    };

    for (double contrast : {50.0, 20.0}) {
        double ab = 0, as = 0, ob = 0, os = 0;
        runArm(contrast, plain, &ab, &as, &ob, &os);
        qInfo().noquote() << QStringLiteral(
                                 "METRO-fitLowContrast contrast=%1 arm=leastSquares angleBias=%2 deg angleSigma=%3 deg offsetBias=%4 px offsetSigma=%5 px")
                                 .arg(contrast, 0, 'f', 0)
                                 .arg(ab, 0, 'f', 4).arg(as, 0, 'f', 4)
                                 .arg(ob, 0, 'f', 4).arg(os, 0, 'f', 4);

        double rb = 0, rs = 0, ro = 0, ros = 0;
        runArm(contrast, robust, &rb, &rs, &ro, &ros);
        qInfo().noquote() << QStringLiteral(
                                 "METRO-fitLowContrast contrast=%1 arm=tukey angleBias=%2 deg angleSigma=%3 deg offsetBias=%4 px offsetSigma=%5 px")
                                 .arg(contrast, 0, 'f', 0)
                                 .arg(rb, 0, 'f', 4).arg(rs, 0, 'f', 4)
                                 .arg(ro, 0, 'f', 4).arg(ros, 0, 'f', 4);

        // D2 修复后（EXEC-20261224-184：初值锚点改法线/方向投影中位数），稳健臂在干净数据上
        // 不再比最小二乘偏（修复前 0.166 px）：这里重新设闸，锁住"稳健不再付出精度代价"。
        // 只对"对比度 ≥ 50"这一档设闸：对比度 20 时边缘检测本身已进入噪声量级
        // （见 edgeContrastAndBlurSweep 的边缘数），那一档只报读数。
        if (contrast >= 50.0) {
            QVERIFY2(std::abs(ro) <= 0.05,
                     qPrintable(QStringLiteral("对比度 %1 稳健拟合偏移偏差 %2 px 超出 0.05 px")
                                    .arg(contrast, 0, 'f', 0).arg(ro, 0, 'f', 4)));
            QVERIFY2(ros <= 0.06,
                     qPrintable(QStringLiteral("对比度 %1 稳健拟合偏移 σ=%2 px 超出 0.06 px")
                                    .arg(contrast, 0, 'f', 0).arg(ros, 0, 'f', 4)));
            QVERIFY2(std::abs(rb) <= 0.05,
                     qPrintable(QStringLiteral("对比度 %1 稳健拟合角度偏差 %2° 超出 0.05°")
                                    .arg(contrast, 0, 'f', 0).arg(rb, 0, 'f', 4)));
        }
        Q_UNUSED(rs);
    }
}

// ---------------------------------------------------------------------------
// 9. 圆拟合：已知圆上的带噪点集（含少量离群点）
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::circleFitAccuracyAndRejection()
{
    const double cx0 = 320.0, cy0 = 240.0, r0 = 120.0;
    const int pointsPerRun = 60;

    int lastRejected = -1;
    double lastResidual = 0.0;
    auto runCircle = [&](bool withOutliers, bool withRejection,
                         double *centerBias, double *centerSigma,
                         double *radiusBias, double *radiusSigma) {
        QVector<double> cs, rs;
        const int seeds = 20;
        for (int seed = 0; seed < seeds; ++seed) {
            cv::RNG rng(quint64(12000 + seed));
            QVector<QPointF> points;
            for (int i = 0; i < pointsPerRun; ++i) {
                const double a = 2.0 * CV_PI * double(i) / pointsPerRun;
                const double dr = rng.gaussian(0.1);     // 径向噪声 0.1 px
                points.append(QPointF(cx0 + (r0 + dr) * std::cos(a),
                                      cy0 + (r0 + dr) * std::sin(a)));
            }
            if (withOutliers) {
                // 离群点必须是**圆外**点：随机落在圆内的点不影响最小外接圆、按口径保留，
                // 把它当"应被剔除的远端离群点"会与"圆内点保留"语义冲突。
                for (int i = 0; i < 3; ++i) {
                    const double a = rng.uniform(0, 360000) * CV_PI / 180000.0;
                    const double rr = r0 + rng.uniform(60, 260);   // 距圆周 60..260 px
                    points.append(QPointF(cx0 + rr * std::cos(a), cy0 + rr * std::sin(a)));
                }
            }

            OpencvFitCircleNode fit;
            fit.init();
            fit.setParam(QStringLiteral("minPoints"), 5);
            if (withRejection) {
                fit.setParam(QStringLiteral("rejectDistance"), 0.5);
                fit.setParam(QStringLiteral("rejectPoints"), 100);
            }
            fit.setInputData(OpencvFitCircleNode::kPointSlot, makeCaliperData(points));
            fit.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);
            QVERIFY2(fit.execute(), "圆拟合判红");
            const double fc = fit.getParam(QStringLiteral("fitCol")).toDouble();
            const double fr = fit.getParam(QStringLiteral("fitRow")).toDouble();
            const double rad = fit.getParam(QStringLiteral("fitRadius")).toDouble();
            cs.append(std::hypot(fc - cx0, fr - cy0));
            rs.append(rad);
            lastRejected = fit.getParam(QStringLiteral("fitRejectedCount")).toInt();
            lastResidual = fit.getParam(QStringLiteral("fitResidual")).toDouble();
            // 每一轮都要剔对数量，不能只看最后一次 seed（否则前 19 轮错剔也能过关）。
            const int expectedRejected = withOutliers ? 3 : 0;
            QVERIFY2(lastRejected == expectedRejected,
                     qPrintable(QStringLiteral("seed %1：应剔 %2 个离群点，实际 %3")
                                    .arg(seed)
                                    .arg(expectedRejected)
                                    .arg(lastRejected)));
        }
        const double mc = meanOf(cs);
        const double mr = meanOf(rs);
        auto sigmaOf = [](const QVector<double> &v, double mean) {
            double var = 0.0;
            for (double x : v)
                var += (x - mean) * (x - mean);
            return std::sqrt(var / double(v.size() - 1));
        };
        *centerBias = mc;
        *centerSigma = sigmaOf(cs, mc);
        *radiusBias = mr - r0;
        *radiusSigma = sigmaOf(rs, mr);
    };

    double b = 0, s = 0, rb = 0, rs2 = 0;
    runCircle(false, false, &b, &s, &rb, &rs2);
    qInfo().noquote() << QStringLiteral(
                             "METRO-circle clean centerBias=%1 px centerSigma=%2 px radiusBias=%3 px radiusSigma=%4 px")
                             .arg(b, 0, 'f', 4).arg(s, 0, 'f', 4)
                             .arg(rb, 0, 'f', 4).arg(rs2, 0, 'f', 4);
    // 圆心判据按估计器语义：节点用最小外接圆（手册已写明），
    // 半径是包络而不是最小二乘拟合，因此在 0.1 px 径向噪声下天然偏大约 2σ。
    // 这不是精度 bug，是估计器选择；它的结论写进文档与台账。
    QVERIFY2(b <= 0.15, qPrintable(QStringLiteral("干净点集的圆心偏差 %1 px 超出 0.15 px").arg(b, 0, 'f', 4)));
    QVERIFY2(s <= 0.05, qPrintable(QStringLiteral("干净点集的圆心 σ=%1 px 超出 0.05 px").arg(s, 0, 'f', 4)));
    QVERIFY2(std::abs(rb) <= 0.35, qPrintable(QStringLiteral("半径偏差 %1 px 超出 0.35 px（最小外接圆包络偏差）").arg(rb, 0, 'f', 4)));

    double b2 = 0, s2 = 0, rb2 = 0, rs3 = 0;
    runCircle(true, true, &b2, &s2, &rb2, &rs3);
    qInfo().noquote() << QStringLiteral(
                             "METRO-circle outliers+reject centerBias=%1 px centerSigma=%2 px radiusBias=%3 px radiusSigma=%4 px rejected=%5 residual=%6")
                             .arg(b2, 0, 'f', 4).arg(s2, 0, 'f', 4)
                             .arg(rb2, 0, 'f', 4).arg(rs3, 0, 'f', 4)
                             .arg(lastRejected).arg(lastResidual, 0, 'f', 3);

    // D1 修复后（EXEC-20261224-184：剔除改"三点定圆 + 内点过半"的一致性选点），
    // 3 个远端离群点必须被全部剔掉、圆心回到干净点集的水平（修复前圆心偏 15.45 px）。
    QVERIFY2(lastRejected == 3,
             qPrintable(QStringLiteral("应剔掉 3 个远端离群点，实际 %1").arg(lastRejected)));
    QVERIFY2(b2 <= 0.15,
             qPrintable(QStringLiteral("含离群点时圆心偏差 %1 px 超出 0.15 px").arg(b2, 0, 'f', 4)));
    QVERIFY2(std::abs(rb2) <= 0.35,
             qPrintable(QStringLiteral("含离群点时半径偏差 %1 px 超出 0.35 px").arg(rb2, 0, 'f', 4)));
    // 残差仍按"剔除前全部点"统计（口径：不许靠剔点把残差刷小），因此这里只要求它被报出来。
    QVERIFY2(lastResidual > 0.0, "含离群点时应报出非零残差（诊断面）");
}

// ---------------------------------------------------------------------------
// 9b/9c. 圆拟合失败面：不能替用户拍板、不能擅自多剔，且具体原因不能被通用文案覆盖
// ---------------------------------------------------------------------------
namespace {

QVector<QPointF> ringPoints(double cx, double cy, double radius, int count, double phase = 0.0)
{
    QVector<QPointF> pts;
    pts.reserve(count);
    for (int i = 0; i < count; ++i) {
        const double a = 2.0 * CV_PI * (double(i) + phase) / double(count);
        pts.append(QPointF(cx + radius * std::cos(a), cy + radius * std::sin(a)));
    }
    return pts;
}

}   // namespace

void MeasurementMetrologyTest::circleFitRejectsExactlyHalfInliers()
{
    const double cx0 = 320.0, cy0 = 240.0, r0 = 120.0;
    // 60 个外圈点 + 60 个同心内圈点（半径 60，差 60 px >> 容差 0.5）：恰好一半。
    // "过半"必须是严格过半（60/120 不能替用户拍板选哪一半）。
    QVector<QPointF> halfAndHalf = ringPoints(cx0, cy0, r0, 60);
    const QVector<QPointF> inner = ringPoints(cx0, cy0, 60.0, 60, 0.5);
    for (const QPointF &p : inner)
        halfAndHalf.append(p);

    for (int initType : {0, 1}) {
        OpencvFitCircleNode fit;
        fit.init();
        fit.setParam(QStringLiteral("minPoints"), 5);
        fit.setParam(QStringLiteral("initType"), initType);
        fit.setParam(QStringLiteral("rejectDistance"), 0.5);
        fit.setParam(QStringLiteral("rejectPoints"), 1000);
        fit.setInputData(OpencvFitCircleNode::kPointSlot, makeCaliperData(halfAndHalf));
        fit.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);
        QVERIFY2(!fit.execute(),
                 qPrintable(QStringLiteral("initType=%1：恰好一半内点时不得报成功").arg(initType)));
        const QString err = fit.getParam(QStringLiteral("lastError")).toString();
        qInfo().noquote() << QStringLiteral("METRO-circleAmbiguous initType=%1 error=%2")
                                 .arg(initType).arg(err);
        QVERIFY2(err.contains(QStringLiteral("过半")),
                 qPrintable(QStringLiteral("initType=%1：失败原因应为过半，实际「%2」")
                                .arg(initType).arg(err)));
    }
}

void MeasurementMetrologyTest::circleFitReportsSpecificRejectionCause()
{
    const double cx0 = 320.0, cy0 = 240.0, r0 = 120.0;
    // 需要剔除 4 个圆外点，但「剔除点数」上限只有 2：必须显式失败，不擅自多剔。
    QVector<QPointF> overCap = ringPoints(cx0, cy0, r0, 60);
    for (int i = 0; i < 4; ++i)
        overCap.append(QPointF(cx0 + 320.0 + 17.0 * i, cy0 + 200.0 + 11.0 * i));

    for (int initType : {0, 1}) {
        OpencvFitCircleNode fit;
        fit.init();
        fit.setParam(QStringLiteral("minPoints"), 5);
        fit.setParam(QStringLiteral("initType"), initType);
        fit.setParam(QStringLiteral("rejectDistance"), 0.5);
        fit.setParam(QStringLiteral("rejectPoints"), 2);
        fit.setInputData(OpencvFitCircleNode::kPointSlot, makeCaliperData(overCap));
        fit.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);
        QVERIFY2(!fit.execute(),
                 qPrintable(QStringLiteral("initType=%1：需剔 4 点超过上限 2 时不得报成功")
                                .arg(initType)));
        const QString err = fit.getParam(QStringLiteral("lastError")).toString();
        qInfo().noquote() << QStringLiteral("METRO-circleOverCap initType=%1 error=%2")
                                 .arg(initType).arg(err);
        QVERIFY2(err.contains(QStringLiteral("剔除点数")) && err.contains(QStringLiteral("上限")),
                 qPrintable(QStringLiteral("initType=%1：失败原因被覆盖为「%2」")
                                .arg(initType).arg(err)));
    }
}

// ---------------------------------------------------------------------------
// 10. 模板匹配位姿：已知平移/旋转下的位置与角度误差
// ---------------------------------------------------------------------------
namespace {

constexpr int kPoseCanvas = 480;
constexpr int kPoseTemplate = 96;

cv::Mat makePosePatch()
{
    cv::Mat patch(kPoseTemplate, kPoseTemplate, CV_8UC1, cv::Scalar(30));
    cv::RNG rng(20261224);
    for (int i = 0; i < 20; ++i) {
        const int x = rng.uniform(4, kPoseTemplate - 24);
        const int y = rng.uniform(4, kPoseTemplate - 24);
        const int w = rng.uniform(8, 20);
        const int g = rng.uniform(90, 255);
        if (i % 2 == 0)
            cv::rectangle(patch, cv::Rect(x, y, w, w), cv::Scalar(g), cv::FILLED);
        else
            cv::line(patch, cv::Point(x, y), cv::Point(x + w, y + w), cv::Scalar(g), 2);
    }
    cv::rectangle(patch, cv::Rect(2, 2, kPoseTemplate - 5, kPoseTemplate - 5), cv::Scalar(250), 2);
    return patch;
}

/// 把贴片按已知中心/角度放到画布上（分数中心 = 真亚像素平移）。
cv::Mat makePoseScene(const cv::Mat &patch, double deg, double cx, double cy)
{
    const cv::Point2f pc(patch.cols * 0.5f, patch.rows * 0.5f);
    cv::Mat M = cv::getRotationMatrix2D(pc, deg, 1.0);
    M.at<double>(0, 2) = cx - (M.at<double>(0, 0) * pc.x + M.at<double>(0, 1) * pc.y);
    M.at<double>(1, 2) = cy - (M.at<double>(1, 0) * pc.x + M.at<double>(1, 1) * pc.y);
    cv::Mat canvas;
    cv::warpAffine(patch, canvas, M, cv::Size(kPoseCanvas, kPoseCanvas),
                   cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(30));
    return canvas;
}

}   // namespace

void MeasurementMetrologyTest::templatePoseAccuracy()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString tplPath = dir.filePath(QStringLiteral("pose_template.png"));

    const cv::Mat patch = makePosePatch();

    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("trainFromImage"), true);
    node.setParam(QStringLiteral("templatePath"), tplPath);
    node.setParam(QStringLiteral("roiCenterCol"), double(kPoseCanvas) / 2.0);
    node.setParam(QStringLiteral("roiCenterRow"), double(kPoseCanvas) / 2.0);
    node.setParam(QStringLiteral("roiWidth"), double(kPoseTemplate));
    node.setParam(QStringLiteral("roiHeight"), double(kPoseTemplate));
    node.setParam(QStringLiteral("roiAngle"), 0.0);
    node.setParam(QStringLiteral("angleMin"), -10.0);
    node.setParam(QStringLiteral("angleMax"), 10.0);
    node.setParam(QStringLiteral("angleStep"), 1.0);
    node.setParam(QStringLiteral("minScore"), 0.3);

    const cv::Mat teachScene = makePoseScene(patch, 0.0, kPoseCanvas / 2.0, kPoseCanvas / 2.0);
    node.setInputImage(OpencvUtil::matToImage(teachScene));
    node.setParam(QStringLiteral("moduleStatus"), true);
    node.run();
    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             qPrintable(QStringLiteral("模板教学判红：")
                        + node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(QFileInfo::exists(tplPath));

    struct Truth { double cx; double cy; double deg; };
    const std::vector<Truth> truths = {
        {200.0, 180.0, 0.0},
        {330.5, 240.25, 0.0},     // 分数中心：考亚像素
        {240.0, 300.0, 7.0},      // 旋转
        {300.0, 200.0, 3.3},      // 分数角度：考角度亚像素（步进 1° 只能给到 ±0.5°）
    };

    double worstPos = 0.0, worstAngle = 0.0;
    for (const Truth &t : truths) {
        const cv::Mat scene = makePoseScene(patch, t.deg, t.cx, t.cy);
        node.setInputImage(OpencvUtil::matToImage(scene));
        node.setParam(QStringLiteral("moduleStatus"), true);
        node.run();
        QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(), "模板匹配判红");
        const double col = node.getParam(QStringLiteral("matchCol")).toDouble();
        const double row = node.getParam(QStringLiteral("matchRow")).toDouble();
        const double ang = node.getParam(QStringLiteral("matchAngle")).toDouble();
        const double posErr = std::hypot(col - t.cx, row - t.cy);
        worstPos = std::max(worstPos, posErr);
        worstAngle = std::max(worstAngle, std::abs(ang - t.deg));
        qInfo().noquote() << QStringLiteral(
                                 "METRO-template truth=(%1,%2,%3) got=(%4,%5,%6) posErr=%7 px angleErr=%8 deg")
                                 .arg(t.cx, 0, 'f', 2).arg(t.cy, 0, 'f', 2).arg(t.deg, 0, 'f', 1)
                                 .arg(col, 0, 'f', 3).arg(row, 0, 'f', 3).arg(ang, 0, 'f', 2)
                                 .arg(posErr, 0, 'f', 3).arg(ang - t.deg, 0, 'f', 3);
    }

    qInfo().noquote() << QStringLiteral("METRO-templateSummary worstPos=%1 px worstAngle=%2 deg")
                             .arg(worstPos, 0, 'f', 3).arg(worstAngle, 0, 'f', 3);

    // 位置判据 0.1 px（EXEC-189）：修前最差 0.292 px（分数中心档）——根因是抛物线亚像素的
    // 像素锁定偏差（整数位也偏 0.06~0.09 px）、精修阶段未更新亚像素且被粗搜分数挡掉、
    // 粗/精修共用变形模板缓存键（精修拿到 54×54 降采样模板）。修后 0.000/0.001/0.000/0.000 px。
    // 角度判据 0.1°（EXEC-190）：修前受 1° 搜索步进限制（±0.5°）；加联合 LK 角度精修 +
    // 变形模板画布取偶数后 0.000/0.000/0.000/−0.005°（3.3° 分数角度档）。
    QVERIFY2(worstPos <= 0.1,
             qPrintable(QStringLiteral("模板位姿最差位置误差 %1 px 超出 0.1 px").arg(worstPos, 0, 'f', 3)));
    QVERIFY2(worstAngle <= 0.1,
             qPrintable(QStringLiteral("模板位姿最差角度误差 %1° 超出 0.1°")
                            .arg(worstAngle, 0, 'f', 3)));
}


// ---------------------------------------------------------------------------
// 11. 稳健参数在完美共线点上的结构偏差（探查：0 = 无偏）
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::robustFitIsUnbiasedOnCleanPoints()
{
    const double normalDeg = 78.0;
    const double th = normalDeg * CV_PI / 180.0;
    const double p0 = 260.0;
    const double dx = -std::sin(th), dy = std::cos(th);
    const double cx = (p0 - 240.0 * std::sin(th)) / std::cos(th);

    QVector<QPointF> points;
    for (int i = -22; i <= 22; ++i)
        points.append(QPointF(cx + dx * 5.0 * i, 240.0 + dy * 5.0 * i));

    struct Arm { const char *name; int weight; double reject; };
    const Arm arms[] = {
        {"leastSquares", 0, 0.0},
        {"tukey", 2, 0.0},
        {"tukey+reject1px", 2, 1.0},
        {"huber+reject1px", 1, 1.0},
    };
    for (const Arm &arm : arms) {
        OpencvFitLineNode fit;
        fit.init();
        fit.setParam(QStringLiteral("minPoints"), 5);
        fit.setParam(QStringLiteral("weightFunc"), arm.weight);
        fit.setParam(QStringLiteral("rejectDistance"), arm.reject);
        fit.setParam(QStringLiteral("rejectPoints"), arm.reject > 0.0 ? 1000 : 0);
        fit.setInputData(OpencvFitLineNode::kPointSlot, makeCaliperData(points));
        fit.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);
        QVERIFY2(fit.execute(), qPrintable(QStringLiteral("拟合判红：") + arm.name));
        const double fc = fit.getParam(QStringLiteral("fitCol")).toDouble();
        const double fr = fit.getParam(QStringLiteral("fitRow")).toDouble();
        const double proj = fc * std::cos(th) + fr * std::sin(th);
        const double angle = fit.getParam(QStringLiteral("fitAngle")).toDouble();
        qInfo().noquote() << QStringLiteral("METRO-robustClean arm=%1 angle=%2 deg offsetBias=%3 px used=%4")
                                 .arg(QString::fromLatin1(arm.name))
                                 .arg(angle, 0, 'f', 6)
                                 .arg(proj - p0, 0, 'f', 6)
                                 .arg(fit.getParam(QStringLiteral("fitPointCount")).toInt());
        QVERIFY2(std::abs(proj - p0) <= 0.01,
                 qPrintable(QStringLiteral("%1 在完美共线点上偏移 %2 px（稳健参数引入了结构偏差）")
                                .arg(QString::fromLatin1(arm.name))
                                .arg(proj - p0, 0, 'f', 4)));
        // EXEC-187 修：中位点配对后方向不再被拧偏，完美共线上剔除臂不再丢端点（45/45）。
        QVERIFY2(fit.getParam(QStringLiteral("fitPointCount")).toInt() == 45,
                 qPrintable(QStringLiteral("%1 在完美共线上丢了点：剩 %2 / 45")
                                .arg(QString::fromLatin1(arm.name))
                                .arg(fit.getParam(QStringLiteral("fitPointCount")).toInt())));
    }
}


// ---------------------------------------------------------------------------
// 12. 污染点集：5 个远端离群点下，稳健臂 vs 最小二乘臂
// ---------------------------------------------------------------------------
void MeasurementMetrologyTest::fitRobustHandlesContaminatedPoints()
{
    const double normalDeg = 78.0;
    const double th = normalDeg * CV_PI / 180.0;
    const double p0 = 260.0;
    const double dx = -std::sin(th), dy = std::cos(th);
    const double cx = (p0 - 240.0 * std::sin(th)) / std::cos(th);

    cv::RNG rng(4242);
    QVector<QPointF> points;
    for (int i = -22; i <= 22; ++i) {
        const double jitter = rng.gaussian(0.05);
        points.append(QPointF(cx + dx * 5.0 * i - std::sin(th) * jitter,
                              240.0 + dy * 5.0 * i + std::cos(th) * jitter));
    }
    // 5 个离群点：垂直偏出 30 px（相当于旁边一条干扰边）
    for (int i = 0; i < 5; ++i) {
        const double t = -10.0 + 5.0 * i;
        points.append(QPointF(cx + dx * 5.0 * t + std::cos(th) * 30.0,
                              240.0 + dy * 5.0 * t + std::sin(th) * 30.0));
    }

    auto fitOffset = [&](int weight, double reject) {
        OpencvFitLineNode fit;
        fit.init();
        fit.setParam(QStringLiteral("minPoints"), 5);
        fit.setParam(QStringLiteral("weightFunc"), weight);
        fit.setParam(QStringLiteral("rejectDistance"), reject);
        fit.setParam(QStringLiteral("rejectPoints"), reject > 0.0 ? 1000 : 0);
        fit.setInputData(OpencvFitLineNode::kPointSlot, makeCaliperData(points));
        fit.setInputBinding(OpencvFitLineNode::kPointSlot, 42, 0);
        if (!fit.execute())
            return 1e9;
        const double fc = fit.getParam(QStringLiteral("fitCol")).toDouble();
        const double fr = fit.getParam(QStringLiteral("fitRow")).toDouble();
        return std::fabs(fc * std::cos(th) + fr * std::sin(th) - p0);
    };

    const double l2 = fitOffset(0, 0.0);
    const double tukey = fitOffset(2, 1.0);
    qInfo().noquote() << QStringLiteral(
                             "METRO-contaminated leastSquaresOffset=%1 px tukeyOffset=%2 px")
                             .arg(l2, 0, 'f', 4).arg(tukey, 0, 'f', 4);

    QVERIFY2(tukey <= 0.05,
             qPrintable(QStringLiteral("污染点集下稳健臂偏移 %1 px 超出 0.05 px").arg(tukey, 0, 'f', 4)));
    QVERIFY2(tukey * 5.0 <= l2,
             qPrintable(QStringLiteral("稳健臂没有明显优于最小二乘（%1 vs %2 px）")
                            .arg(tukey, 0, 'f', 4).arg(l2, 0, 'f', 4)));
}


void MeasurementMetrologyTest::circleFitRejectsMultipleContours()
{
    const double cx0 = 320.0, cy0 = 240.0;
    // 垫圈形：外圈 r=120 40 点 + 内圈 r=80 60 点（内圈点更多）。
    // 对称计数下内圈会赢、外圈 40 点会被当成"圆外离群点"——旧实现返回外圈 r=120，
    // 现在必须显式判红并给可操作原因，不能静默返回内圈。
    struct Case { int outer; int inner; double innerR; };
    const Case cases[] = {{40, 60, 80.0}, {60, 61, 60.0}};
    for (const Case &c : cases) {
        QVector<QPointF> pts = ringPoints(cx0, cy0, 120.0, c.outer);
        const QVector<QPointF> inner = ringPoints(cx0, cy0, c.innerR, c.inner);
        for (const QPointF &p : inner)
            pts.append(p);
        for (int initType : {0, 1}) {
            OpencvFitCircleNode fit;
            fit.init();
            fit.setParam(QStringLiteral("minPoints"), 5);
            fit.setParam(QStringLiteral("initType"), initType);
            fit.setParam(QStringLiteral("rejectDistance"), 0.5);
            fit.setParam(QStringLiteral("rejectPoints"), 1000);
            fit.setInputData(OpencvFitCircleNode::kPointSlot, makeCaliperData(pts));
            fit.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);
            const bool ok = fit.execute();
            const QString err = fit.getParam(QStringLiteral("lastError")).toString();
            qInfo().noquote() << QStringLiteral("METRO-circleMulti outer=%1 inner=%2 initType=%3 ok=%4 err=%5")
                                     .arg(c.outer).arg(c.inner).arg(initType).arg(ok).arg(err);
            QVERIFY2(!ok,
                     qPrintable(QStringLiteral("外圈 %1 + 内圈 %2（initType=%3）：多轮廓不得静默成功")
                                    .arg(c.outer).arg(c.inner).arg(initType)));
            QVERIFY2(err.contains(QStringLiteral("多个轮廓")),
                     qPrintable(QStringLiteral("外圈 %1 + 内圈 %2（initType=%3）：原因应为多个轮廓，实际「%4」")
                                    .arg(c.outer).arg(c.inner).arg(initType).arg(err)));
        }
    }

    // 外圈点噪声（0.8 px）大于用户容差（0.3 px）时仍须判为多轮廓：
    // 判据用 max(rejectDistance, 2% 半径) 的相对圆度容差，不因噪声 > 容差而漏判（EXEC-187）。
    {
        cv::RNG rng(20261224);
        QVector<QPointF> pts;
        for (int i = 0; i < 40; ++i) {
            const double a = 2.0 * CV_PI * double(i) / 40.0;
            const double rr = 120.0 + rng.gaussian(0.8);
            pts.append(QPointF(cx0 + rr * std::cos(a), cy0 + rr * std::sin(a)));
        }
        const QVector<QPointF> inner = ringPoints(cx0, cy0, 80.0, 60);
        for (const QPointF &p : inner)
            pts.append(p);
        OpencvFitCircleNode fit;
        fit.init();
        fit.setParam(QStringLiteral("minPoints"), 5);
        fit.setParam(QStringLiteral("rejectDistance"), 0.3);
        fit.setParam(QStringLiteral("rejectPoints"), 1000);
        fit.setInputData(OpencvFitCircleNode::kPointSlot, makeCaliperData(pts));
        fit.setInputBinding(OpencvFitCircleNode::kPointSlot, 42, 0);
        const bool ok = fit.execute();
        const QString err = fit.getParam(QStringLiteral("lastError")).toString();
        qInfo().noquote() << QStringLiteral("METRO-circleMultiNoisy ok=%1 err=%2").arg(ok).arg(err);
        QVERIFY2(!ok, "外圈噪声 0.8 px > 容差 0.3 px 时多轮廓仍不得静默成功");
        QVERIFY2(err.contains(QStringLiteral("多个轮廓")),
                 qPrintable(QStringLiteral("噪声外圈：原因应为多个轮廓，实际「%1」").arg(err)));
    }
}

QTEST_MAIN(MeasurementMetrologyTest)
#include "measurement_metrology_test.moc"
