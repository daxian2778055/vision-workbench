// OpenCV 桥接的深度保真（2026-10-25 复核 P1-1 / P2-1）。
//
// P1-1：himageToMat 取了 HALCON 的 type 却直接按 CV_8UC1 包像素——uint2（MVS 的
// Mono10/12/16、16 位图像文件）被拆成字节对，45 个调用方全部在错图上跑且判绿。
// P2-1：matToHimage 把一切非 8UC1/3 都 convertTo(CV_8U, 1.0)——ConvertImageNode 的六个
// 目标类型全部输出 byte，0/1000/60000 → 0/255/255（饱和截断，注释写"归一化"是错的）。
//
// 本用例用真 HALCON 图像做往返，不依赖相机/文件。
#include "ModelCache.h"
#include <opencv2/imgcodecs.hpp>
#include <QDateTime>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QTemporaryDir>
#include "OpencvUtil.h"
#include "ConvertImageNode.h"
#include "NodeBase.h"

#include <halconcpp/HalconCpp.h>
#include <opencv2/core.hpp>
#include <QtTest/QtTest>
#include <QImage>
#include <vector>
#include <atomic>
#include <cstdlib>
#include <cstring>

class OpencvBridgeTest : public QObject
{
    Q_OBJECT
private slots:
    void byteSingleChannelRoundTrip();      // 回归：8 位单通道
    void byteThreeChannelRoundTrip();       // 回归：8 位三通道
    void uint2RoundTripPreservesValues();   // P1：16 位单通道
    void uint2ThreeChannelRoundTrip();      // P1：16 位三通道
    void colorConversionLargeImageRoundTrip(); // OP-070：大图三通道往返正确性与吞吐读数
    void convertImage16uIsNotSaturated();   // P2-1：ConvertImageNode 的 16U 目标
    void realRoundTripPreservesValues();    // real（float）往返
    void conversionProfileOnlyRecordsWhenEnabled();  // OP-070：可选画像
    void conversionCopyAccountingCoversGrayAndThreeChannel(); // OP-070：分配/复制细项
    void colorConversion5mpCopyAccounting(); // OP-070：5MP 三通道分配/复制基准
    // r19 P1-7：每轮 imread/imdecode/重算关键点太贵，按 (键, mtime, 参数) 缓存
    void modelCacheCachesByMtime();
    void modelCacheReloadsOnSameMtimeReplacement();
    void modelCacheCapacityAndLruEviction();
    void maskAndRoiHelpersTruth();           // OP-051：掩膜/ROI 共用口径真值
    void warpAffineVmTruth();                // OP-051：几何仿射共用核真值
    void requireGray8ChannelsContract();    // OP-051：8 位输入策略只放行单/三通道
    void conversionStageBreakdown5mp();     // OP-070/071：5MP 转换分阶段耗时构成
    void genImage3ExternLifetimeProbe();    // OP-071：GenImage3Extern 的 ClearProc 语义与耗时

};

using namespace HalconCpp;

namespace {

HImage makeImage1(const char *type, int w, int h, const void *data)
{
    HImage img;
    GenImage1(&img, type, w, h, reinterpret_cast<Hlong>(const_cast<void *>(data)));
    return img;
}

} // namespace

void OpencvBridgeTest::byteSingleChannelRoundTrip()
{
    std::vector<uchar> px = { 1, 2, 3, 4, 5, 6 };
    HImage img = makeImage1("byte", 3, 2, px.data());
    cv::Mat m = OpencvUtil::himageToMat(img);
    QCOMPARE(m.type(), CV_8UC1);
    QCOMPARE(m.rows, 2);
    QCOMPARE(m.cols, 3);
    QCOMPARE(int(m.at<uchar>(0, 0)), 1);
    QCOMPARE(int(m.at<uchar>(1, 2)), 6);

    HImage back = OpencvUtil::matToHimage(m);
    HTuple t, p, w, h;
    GetImagePointer1(back, &p, &t, &w, &h);
    QCOMPARE(QByteArray(t.S()), QByteArray("byte"));
    const uchar *q = reinterpret_cast<const uchar *>(p.L());
    QCOMPARE(int(q[0]), 1);
    QCOMPARE(int(q[5]), 6);
}

void OpencvBridgeTest::byteThreeChannelRoundTrip()
{
    // HALCON RGB 平面；Mat 侧应是 BGR 交织
    std::vector<uchar> r = { 10, 11 }, g = { 20, 21 }, b = { 30, 31 };
    HImage img;
    GenImage3(&img, "byte", 2, 1,
              reinterpret_cast<Hlong>(r.data()),
              reinterpret_cast<Hlong>(g.data()),
              reinterpret_cast<Hlong>(b.data()));
    cv::Mat m = OpencvUtil::himageToMat(img);
    QCOMPARE(m.type(), CV_8UC3);
    QCOMPARE(int(m.at<cv::Vec3b>(0, 0)[0]), 30);   // B
    QCOMPARE(int(m.at<cv::Vec3b>(0, 0)[1]), 20);   // G
    QCOMPARE(int(m.at<cv::Vec3b>(0, 0)[2]), 10);   // R

    HImage back = OpencvUtil::matToHimage(m);
    HTuple t, pR, pG, pB, w, h;
    GetImagePointer3(back, &pR, &pG, &pB, &t, &w, &h);
    QCOMPARE(QByteArray(t.S()), QByteArray("byte"));
    const uchar *qr = reinterpret_cast<const uchar *>(pR.L());
    const uchar *qb = reinterpret_cast<const uchar *>(pB.L());
    QCOMPARE(int(qr[0]), 10);
    QCOMPARE(int(qb[1]), 31);
}

void OpencvBridgeTest::uint2RoundTripPreservesValues()
{
    // 2×2，取值带字节序特征（0x1112 小端字节是 12 11——旧实现会把它读成两个像素）
    std::vector<quint16> px = { 0x1112, 0x1314, 0x1516, 0x1718 };
    HImage img = makeImage1("uint2", 2, 2, px.data());
    cv::Mat m = OpencvUtil::himageToMat(img);
    QCOMPARE(m.type(), CV_16UC1);          // 旧实现这里是 CV_8UC1 且数据被拆成字节对
    QCOMPARE(m.rows, 2);
    QCOMPARE(m.cols, 2);
    QCOMPARE(int(m.at<quint16>(0, 0)), 0x1112);
    QCOMPARE(int(m.at<quint16>(0, 1)), 0x1314);
    QCOMPARE(int(m.at<quint16>(1, 0)), 0x1516);
    QCOMPARE(int(m.at<quint16>(1, 1)), 0x1718);

    HImage back = OpencvUtil::matToHimage(m);
    HTuple t, p, w, h;
    GetImagePointer1(back, &p, &t, &w, &h);
    QCOMPARE(QByteArray(t.S()), QByteArray("uint2"));
    const quint16 *q = reinterpret_cast<const quint16 *>(p.L());
    QCOMPARE(int(q[0]), 0x1112);
    QCOMPARE(int(q[3]), 0x1718);
}

void OpencvBridgeTest::uint2ThreeChannelRoundTrip()
{
    std::vector<quint16> r = { 0x0102, 0x0304 }, g = { 0x0506, 0x0708 },
                         b = { 0x090A, 0x0B0C };
    HImage img;
    GenImage3(&img, "uint2", 2, 1,
              reinterpret_cast<Hlong>(r.data()),
              reinterpret_cast<Hlong>(g.data()),
              reinterpret_cast<Hlong>(b.data()));
    cv::Mat m = OpencvUtil::himageToMat(img);
    QCOMPARE(m.type(), CV_16UC3);
    QCOMPARE(int(m.at<cv::Vec3w>(0, 0)[2]), 0x0102);   // R
    QCOMPARE(int(m.at<cv::Vec3w>(0, 1)[0]), 0x0B0C);   // B

    HImage back = OpencvUtil::matToHimage(m);
    HTuple t, pR, pG, pB, w, h;
    GetImagePointer3(back, &pR, &pG, &pB, &t, &w, &h);
    QCOMPARE(QByteArray(t.S()), QByteArray("uint2"));
    const quint16 *qr = reinterpret_cast<const quint16 *>(pR.L());
    const quint16 *qb = reinterpret_cast<const quint16 *>(pB.L());
    QCOMPARE(int(qr[0]), 0x0102);
    QCOMPARE(int(qb[1]), 0x0B0C);
}

void OpencvBridgeTest::colorConversionLargeImageRoundTrip()
{
    // OP-070：三通道大图往返必须逐像素无损；同时输出转换耗时读数供优化前后对比（不做硬阈值断言）。
    const int width = 1280;
    const int height = 720;
    const int iterations = 30;
    cv::Mat color(height, width, CV_8UC3);
    cv::RNG rng(0x5A17);
    rng.fill(color, cv::RNG::UNIFORM, 0, 256);

    HImage lastImage;
    QElapsedTimer toHalconTimer;
    toHalconTimer.start();
    for (int i = 0; i < iterations; ++i) {
        lastImage = OpencvUtil::matToHimage(color);
        QVERIFY2(lastImage.IsInitialized(), "matToHimage 三通道返回空图像");
    }
    const qint64 toHalconUs = toHalconTimer.nsecsElapsed() / 1000;

    QElapsedTimer toMatTimer;
    toMatTimer.start();
    cv::Mat lastBack;
    for (int i = 0; i < iterations; ++i) {
        lastBack = OpencvUtil::himageToMat(lastImage);
        QVERIFY2(!lastBack.empty(), "himageToMat 三通道返回空矩阵");
    }
    const qint64 toMatUs = toMatTimer.nsecsElapsed() / 1000;

    QCOMPARE(lastBack.type(), CV_8UC3);
    QCOMPARE(lastBack.cols, width);
    QCOMPARE(lastBack.rows, height);
    QCOMPARE(cv::norm(lastBack, color, cv::NORM_INF), 0.0);
    qInfo("COLOR_CONVERT_BENCH %dx%d iters=%d matToHimage_us=%.1f himageToMat_us=%.1f",
          width, height, iterations,
          static_cast<double>(toHalconUs) / iterations,
          static_cast<double>(toMatUs) / iterations);
}

void OpencvBridgeTest::convertImage16uIsNotSaturated()
{
    // P2-1：ConvertImageNode 的 16U 目标必须真出 16 位、值不被饱和截断
    std::vector<quint16> px = { 0, 1000, 60000, 4095 };
    HImage img = makeImage1("uint2", 2, 2, px.data());

    ConvertImageNode node;
    node.init();
    node.setInputImage(img);
    node.setParam(QStringLiteral("targetType"), 3);   // CV_16U
    node.run(false);

    HImage out = node.getOutputImage();
    QVERIFY(out.IsInitialized());
    HTuple t, p, w, h;
    GetImagePointer1(out, &p, &t, &w, &h);
    // 旧实现：type=byte 且 0/1000/60000 → 0/255/255
    QCOMPARE(QByteArray(t.S()), QByteArray("uint2"));
    const quint16 *q = reinterpret_cast<const quint16 *>(p.L());
    QCOMPARE(int(q[0]), 0);
    QCOMPARE(int(q[1]), 1000);
    QCOMPARE(int(q[2]), 60000);
    QCOMPARE(int(q[3]), 4095);
}

void OpencvBridgeTest::realRoundTripPreservesValues()
{
    std::vector<float> px = { 0.5f, -1.25f, 100.0f, 0.0f };
    HImage img = makeImage1("real", 2, 2, px.data());
    cv::Mat m = OpencvUtil::himageToMat(img);
    QCOMPARE(m.type(), CV_32FC1);
    QCOMPARE(m.at<float>(0, 0), 0.5f);
    QCOMPARE(m.at<float>(1, 1), 0.0f);

    HImage back = OpencvUtil::matToHimage(m);
    HTuple t, p, w, h;
    GetImagePointer1(back, &p, &t, &w, &h);
    QCOMPARE(QByteArray(t.S()), QByteArray("real"));
    const float *q = reinterpret_cast<const float *>(p.L());
    QCOMPARE(q[1], -1.25f);
    QCOMPARE(q[2], 100.0f);
}

void OpencvBridgeTest::modelCacheCachesByMtime()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/t.png");
    {
        QImage img(32, 24, QImage::Format_Grayscale8);
        img.fill(10);
        QVERIFY(img.save(path));
    }

    ModelCache::clear();
    cv::Mat a = ModelCache::imageFor(path, cv::IMREAD_GRAYSCALE);
    QVERIFY2(!a.empty(), "首次解码为空");
    cv::Mat b = ModelCache::imageFor(path, cv::IMREAD_GRAYSCALE);
    QCOMPARE(a.data, b.data);   // 同一份缓存（共享数据，不再重复解码）

    // 换文件（mtime 变）→ 必须重新加载
    {
        QImage img(32, 24, QImage::Format_Grayscale8);
        img.fill(200);
        QVERIFY(img.save(path));
    }
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime);
    }
    cv::Mat c = ModelCache::imageFor(path, cv::IMREAD_GRAYSCALE);
    QVERIFY(!c.empty());
    QVERIFY2(c.data != a.data, "mtime 变了仍命中旧缓存（换型不生效）");

    // 关键点：同键同参数两次必须命中同一份
    std::vector<cv::KeyPoint> k1, k2;
    cv::Mat d1, d2;
    ModelCache::keypointsFor(QStringLiteral("k"), 0, 200, c, &k1, &d1);
    ModelCache::keypointsFor(QStringLiteral("k"), 0, 200, c, &k2, &d2);
    QCOMPARE(int(k1.size()), int(k2.size()));
    QCOMPARE(d1.data, d2.data);

    ModelCache::clear();
    QCOMPARE(ModelCache::size(), 0);
}

void OpencvBridgeTest::modelCacheReloadsOnSameMtimeReplacement()
{
    // OP-072：换型时现场常用保留时间戳的拷贝（Copy-Item/解压保留 mtime）替换模板文件。
    // 缓存键若只看路径+mtime，会继续返回旧解码图（拿旧模板继续判，换型静默失效）。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("template.png"));

    QImage oldImg(8, 8, QImage::Format_Grayscale8);
    oldImg.fill(20);
    QVERIFY(oldImg.save(path));
    const QDateTime originalTime = QFileInfo(path).lastModified();
    QVERIFY(originalTime.isValid());

    ModelCache::clear();
    const cv::Mat first = ModelCache::imageFor(path, cv::IMREAD_GRAYSCALE);
    QVERIFY(!first.empty());
    QCOMPARE(int(first.at<uchar>(0, 0)), 20);

    // 换成不同尺寸/内容的新模板，并把 mtime 精确恢复为旧值（模拟保留时间戳替换）。
    QImage newImg(16, 16, QImage::Format_Grayscale8);
    newImg.fill(230);
    QVERIFY(newImg.save(path));
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(originalTime, QFileDevice::FileModificationTime));
    }
    QCOMPARE(QFileInfo(path).lastModified().toMSecsSinceEpoch(),
             originalTime.toMSecsSinceEpoch());

    const cv::Mat second = ModelCache::imageFor(path, cv::IMREAD_GRAYSCALE);
    QVERIFY2(!second.empty(), "同 mtime 换文件后缓存返回空");
    QVERIFY2(second.data != first.data, "同 mtime 换文件仍命中旧缓存（换型不生效）");
    QCOMPARE(second.cols, 16);
    QCOMPARE(second.rows, 16);
    QVERIFY2(int(second.at<uchar>(0, 0)) != int(first.at<uchar>(0, 0)),
             "同 mtime 换文件后像素仍是旧模板");
    ModelCache::clear();
    QCOMPARE(ModelCache::size(), 0);
}

void OpencvBridgeTest::modelCacheCapacityAndLruEviction()
{
    // OP-072：ModelCache 资源上限与 LRU 淘汰。图像与关键点缓存各自最多 32 条；
    // 命中刷新最近使用顺序，换文件（mtime 变化）后旧条目必须摘除，容量不得随换型累积。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    constexpr int kCapacity = 32;
    constexpr int kCount = kCapacity + 1;
    QVector<QString> paths;
    paths.reserve(kCount);
    for (int i = 0; i < kCount; ++i) {
        const QString path = tmp.filePath(
            QStringLiteral("img_%1.png").arg(i, 3, 10, QLatin1Char('0')));
        QImage img(8, 8, QImage::Format_Grayscale8);
        img.fill(i + 1);
        QVERIFY2(img.save(path), qPrintable(path));
        paths.append(path);
    }

    ModelCache::clear();
    const cv::Mat first = ModelCache::imageFor(paths.at(0), cv::IMREAD_GRAYSCALE);
    const cv::Mat second = ModelCache::imageFor(paths.at(1), cv::IMREAD_GRAYSCALE);
    QVERIFY(!first.empty() && !second.empty());
    for (int i = 2; i < kCapacity; ++i)
        QVERIFY(!ModelCache::imageFor(paths.at(i), cv::IMREAD_GRAYSCALE).empty());
    QCOMPARE(ModelCache::size(), kCapacity);

    // 命中第 0 张刷新为最近使用；再插入第 33 张应淘汰最久未使用的第 1 张，而非第 0 张。
    QCOMPARE(ModelCache::imageFor(paths.at(0), cv::IMREAD_GRAYSCALE).data, first.data);
    QVERIFY(!ModelCache::imageFor(paths.at(kCapacity), cv::IMREAD_GRAYSCALE).empty());
    QCOMPARE(ModelCache::size(), kCapacity);
    QCOMPARE(ModelCache::imageFor(paths.at(0), cv::IMREAD_GRAYSCALE).data, first.data);
    const cv::Mat reloaded = ModelCache::imageFor(paths.at(1), cv::IMREAD_GRAYSCALE);
    QVERIFY(!reloaded.empty());
    QVERIFY2(reloaded.data != second.data, "最久未使用的第 1 张应已被淘汰并重新解码");
    QCOMPARE(ModelCache::size(), kCapacity);

    // 同路径换文件（mtime 变）：旧 mtime 条目必须摘除，容量不增长。
    {
        QImage img(8, 8, QImage::Format_Grayscale8);
        img.fill(222);
        QVERIFY(img.save(paths.at(0)));
        QFile f(paths.at(0));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime);
    }
    QVERIFY(!ModelCache::imageFor(paths.at(0), cv::IMREAD_GRAYSCALE).empty());
    QCOMPARE(ModelCache::size(), kCapacity);

    // 关键点缓存同样受 32 条上限约束：溢出淘汰最旧键，重取时必须重新计算。
    ModelCache::clear();
    cv::Mat tpl(256, 256, CV_8UC1);
    cv::RNG rng(20261220);
    rng.fill(tpl, cv::RNG::UNIFORM, 0, 256);
    std::vector<cv::KeyPoint> kp;
    cv::Mat desc;
    cv::Mat firstDesc;
    for (int i = 0; i < kCount; ++i) {
        ModelCache::keypointsFor(QStringLiteral("kp-key-%1").arg(i), 0, 200, tpl, &kp, &desc);
        QVERIFY2(!desc.empty(), "模板关键点描述子不应为空");
        if (i == 0)
            firstDesc = desc;
    }
    QCOMPARE(ModelCache::size(), kCapacity);
    ModelCache::keypointsFor(QStringLiteral("kp-key-0"), 0, 200, tpl, &kp, &desc);
    QCOMPARE(ModelCache::size(), kCapacity);
    QVERIFY2(desc.data != firstDesc.data,
             "超过上限后最旧的关键点条目应被淘汰并重新计算");
    ModelCache::clear();
}

void OpencvBridgeTest::conversionProfileOnlyRecordsWhenEnabled()
{
    // OP-070：转换画像默认关闭；关闭时即使发生转换也不记录，开启后记录并可按调用次数核对。
    QVERIFY(!OpencvUtil::conversionProfilingEnabled());
    OpencvUtil::resetConversionPhaseProfile();
    QVERIFY(OpencvUtil::conversionCopyProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyAccounting().isEmpty());
    cv::Mat gray(8, 8, CV_8UC1, cv::Scalar(42));
    const HImage image = OpencvUtil::matToHimage(gray);
    const cv::Mat back = OpencvUtil::himageToMat(image);
    QCOMPARE(int(back.at<uchar>(0, 0)), 42);
    QCOMPARE(OpencvUtil::conversionPhaseProfile().calls, quint64(0));   // 关闭：不记录
    QVERIFY(OpencvUtil::conversionDirectionProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyAccounting().isEmpty());

    OpencvUtil::setConversionProfilingEnabled(true);
    const HImage image2 = OpencvUtil::matToHimage(gray);
    const cv::Mat back2 = OpencvUtil::himageToMat(image2);
    QCOMPARE(int(back2.at<uchar>(0, 0)), 42);
    const PhaseProfile profile = OpencvUtil::conversionPhaseProfile();
    QCOMPARE(profile.calls, quint64(2));    // 一去一回各一次
    QVERIFY(profile.totalUs >= 0);
    // OP-070 细分：按方向记录并保持合计口径一致
    const QHash<QString, PhaseProfile> directions = OpencvUtil::conversionDirectionProfiles();
    QCOMPARE(directions.size(), 2);
    QVERIFY(directions.contains(QStringLiteral("mat_to_himage")));
    QVERIFY(directions.contains(QStringLiteral("himage_to_mat")));
    const PhaseProfile matToH = directions.value(QStringLiteral("mat_to_himage"));
    const PhaseProfile hToMat = directions.value(QStringLiteral("himage_to_mat"));
    QCOMPARE(matToH.calls, quint64(1));
    QCOMPARE(hToMat.calls, quint64(1));
    QCOMPARE(matToH.phase, QStringLiteral("mat_to_himage"));
    QCOMPARE(hToMat.phase, QStringLiteral("himage_to_mat"));
    QCOMPARE(matToH.totalUs + hToMat.totalUs, profile.totalUs);
    QCOMPARE(matToH.maxUs + hToMat.maxUs >= profile.maxUs, true);
    OpencvUtil::setConversionProfilingEnabled(false);

    const QHash<QString, PhaseProfile> copyProfilesBefore = OpencvUtil::conversionCopyProfiles();
    const QHash<QString, OpencvUtil::ConversionCopyAccounting> copyAccountingBefore =
        OpencvUtil::conversionCopyAccounting();
    const HImage image3 = OpencvUtil::matToHimage(gray);
    Q_UNUSED(image3);
    QCOMPARE(OpencvUtil::conversionPhaseProfile().calls, quint64(2));   // 关闭后不再增长
    const QHash<QString, PhaseProfile> copyProfilesAfter = OpencvUtil::conversionCopyProfiles();
    QCOMPARE(copyProfilesAfter.size(), copyProfilesBefore.size());
    for (auto it = copyProfilesBefore.cbegin(); it != copyProfilesBefore.cend(); ++it) {
        const PhaseProfile after = copyProfilesAfter.value(it.key());
        QCOMPARE(after.calls, it.value().calls);
        QCOMPARE(after.totalUs, it.value().totalUs);
    }
    const QHash<QString, OpencvUtil::ConversionCopyAccounting> copyAccountingAfter =
        OpencvUtil::conversionCopyAccounting();
    QCOMPARE(copyAccountingAfter.size(), copyAccountingBefore.size());
    for (auto it = copyAccountingBefore.cbegin(); it != copyAccountingBefore.cend(); ++it) {
        const OpencvUtil::ConversionCopyAccounting after = copyAccountingAfter.value(it.key());
        QCOMPARE(after.allocations, it.value().allocations);
        QCOMPARE(after.allocatedBytes, it.value().allocatedBytes);
        QCOMPARE(after.copiedBytes, it.value().copiedBytes);
    }
    OpencvUtil::resetConversionPhaseProfile();
    QCOMPARE(OpencvUtil::conversionPhaseProfile().calls, quint64(0));
    QVERIFY(OpencvUtil::conversionDirectionProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyAccounting().isEmpty());
}

void OpencvBridgeTest::conversionCopyAccountingCoversGrayAndThreeChannel()
{
    // OP-070 分配/复制细项：灰度与三通道往返的拷贝阶段画像、逻辑分配次数与搬运字节核算。
    OpencvUtil::resetConversionPhaseProfile();
    OpencvUtil::setConversionProfilingEnabled(true);

    const cv::Mat gray(4, 4, CV_8UC1, cv::Scalar(7));
    const HImage grayImg = OpencvUtil::matToHimage(gray);
    const cv::Mat grayBack = OpencvUtil::himageToMat(grayImg);
    QCOMPARE(grayBack.rows, 4);
    QCOMPARE(grayBack.cols, 4);

    const cv::Mat bgr(2, 3, CV_8UC3, cv::Scalar(1, 2, 3));
    const HImage colorImg = OpencvUtil::matToHimage(bgr);
    const cv::Mat colorBack = OpencvUtil::himageToMat(colorImg);
    QCOMPARE(colorBack.rows, 2);
    QCOMPARE(colorBack.cols, 3);

    const QHash<QString, PhaseProfile> profiles = OpencvUtil::conversionCopyProfiles();
    QCOMPARE(profiles.size(), 3);
    const PhaseProfile copyProfile = profiles.value(QStringLiteral("himage_to_mat_copy"));
    const PhaseProfile splitProfile = profiles.value(QStringLiteral("mat_to_himage_split"));
    const PhaseProfile genProfile = profiles.value(QStringLiteral("mat_to_himage_gen"));
    QCOMPARE(copyProfile.phase, QStringLiteral("himage_to_mat_copy"));
    QCOMPARE(copyProfile.calls, quint64(2));   // 灰度 clone + 三通道 merge
    QCOMPARE(splitProfile.phase, QStringLiteral("mat_to_himage_split"));
    QCOMPARE(splitProfile.calls, quint64(1));  // 仅三通道 cv::split
    QCOMPARE(genProfile.phase, QStringLiteral("mat_to_himage_gen"));
    QCOMPARE(genProfile.calls, quint64(2));    // 灰度 GenImage1 + 三通道 GenImage3
    QVERIFY(copyProfile.totalUs >= 0 && splitProfile.totalUs >= 0 && genProfile.totalUs >= 0);

    const QHash<QString, OpencvUtil::ConversionCopyAccounting> accounting =
        OpencvUtil::conversionCopyAccounting();
    QCOMPARE(accounting.size(), 3);
    const OpencvUtil::ConversionCopyAccounting copyAcc =
        accounting.value(QStringLiteral("himage_to_mat_copy"));
    const OpencvUtil::ConversionCopyAccounting splitAcc =
        accounting.value(QStringLiteral("mat_to_himage_split"));
    const OpencvUtil::ConversionCopyAccounting genAcc =
        accounting.value(QStringLiteral("mat_to_himage_gen"));
    // 灰度 4×4=16 字节，三通道 2×3×3=18 字节，合计 34 字节
    QCOMPARE(copyAcc.allocations, quint64(2));
    QCOMPARE(copyAcc.allocatedBytes, quint64(34));
    QCOMPARE(copyAcc.copiedBytes, quint64(34));
    QCOMPARE(splitAcc.allocations, quint64(3));    // split 输出 3 个平面缓冲
    QCOMPARE(splitAcc.allocatedBytes, quint64(18));
    QCOMPARE(splitAcc.copiedBytes, quint64(18));
    // 灰度 4×4 走 GenImage1（1 次 16 字节）；三通道改用 GenImage3Extern 借用平面，不再分配/拷贝
    QCOMPARE(genAcc.allocations, quint64(1));
    QCOMPARE(genAcc.allocatedBytes, quint64(16));
    QCOMPARE(genAcc.copiedBytes, quint64(16));

    // 方向合计口径不受拷贝细项影响
    const QHash<QString, PhaseProfile> directions = OpencvUtil::conversionDirectionProfiles();
    QCOMPARE(directions.size(), 2);
    QCOMPARE(directions.value(QStringLiteral("mat_to_himage")).calls, quint64(2));
    QCOMPARE(directions.value(QStringLiteral("himage_to_mat")).calls, quint64(2));

    OpencvUtil::setConversionProfilingEnabled(false);
    OpencvUtil::resetConversionPhaseProfile();
    QVERIFY(OpencvUtil::conversionCopyProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyAccounting().isEmpty());
}

void OpencvBridgeTest::colorConversion5mpCopyAccounting()
{
    // OP-070：5MP 三通道真实尺寸往返的分配/复制基准。只锁逻辑分配/拷贝字节口径，
    // 耗时读数输出供与灰度链对比；不做硬阈值断言，避免机器负载抖动误判。
    const int width = 2448;
    const int height = 2048;
    const int iterations = 3;
    const quint64 pixels = quint64(width) * quint64(height);
    const quint64 colorBytes = pixels * 3;   // CV_8UC3 每通道 1 字节
    cv::Mat color(height, width, CV_8UC3);
    cv::RNG rng(0x5A17);
    rng.fill(color, cv::RNG::UNIFORM, 0, 256);

    OpencvUtil::resetConversionPhaseProfile();
    OpencvUtil::setConversionProfilingEnabled(true);
    const auto restore = qScopeGuard([] {
        OpencvUtil::setConversionProfilingEnabled(false);
        OpencvUtil::resetConversionPhaseProfile();
    });

    qint64 toHalconNs = 0;
    qint64 toMatNs = 0;
    for (int i = 0; i < iterations; ++i) {
        QElapsedTimer toHalconTimer;
        toHalconTimer.start();
        const HImage image = OpencvUtil::matToHimage(color);
        toHalconNs += toHalconTimer.nsecsElapsed();
        QVERIFY2(image.IsInitialized(), "5MP 三通道 matToHimage 返回空图像");
        QElapsedTimer toMatTimer;
        toMatTimer.start();
        const cv::Mat back = OpencvUtil::himageToMat(image);
        toMatNs += toMatTimer.nsecsElapsed();
        QCOMPARE(back.rows, height);
        QCOMPARE(back.cols, width);
        QCOMPARE(back.type(), CV_8UC3);
        QCOMPARE(cv::norm(back, color, cv::NORM_INF), 0.0);
    }

    const QHash<QString, PhaseProfile> profiles = OpencvUtil::conversionCopyProfiles();
    QCOMPARE(profiles.size(), 3);
    const PhaseProfile copyProfile = profiles.value(QStringLiteral("himage_to_mat_copy"));
    const PhaseProfile splitProfile = profiles.value(QStringLiteral("mat_to_himage_split"));
    const PhaseProfile genProfile = profiles.value(QStringLiteral("mat_to_himage_gen"));
    QCOMPARE(copyProfile.calls, quint64(iterations));
    QCOMPARE(splitProfile.calls, quint64(iterations));
    QCOMPARE(genProfile.calls, quint64(iterations));

    const QHash<QString, OpencvUtil::ConversionCopyAccounting> accounting =
        OpencvUtil::conversionCopyAccounting();
    QCOMPARE(accounting.size(), 3);
    const OpencvUtil::ConversionCopyAccounting copyAcc =
        accounting.value(QStringLiteral("himage_to_mat_copy"));
    const OpencvUtil::ConversionCopyAccounting splitAcc =
        accounting.value(QStringLiteral("mat_to_himage_split"));
    const OpencvUtil::ConversionCopyAccounting genAcc =
        accounting.value(QStringLiteral("mat_to_himage_gen"));
    const quint64 totalColorBytes = quint64(iterations) * colorBytes;
    // himageToMat：cv::merge 生成 1 个交织输出缓冲；matToHimage：cv::split 3 个平面
    // + GenImage3 1 次生成。每轮三通道 3P 字节，3 轮共 9P。
    QCOMPARE(copyAcc.allocations, quint64(iterations));
    QCOMPARE(copyAcc.allocatedBytes, totalColorBytes);
    QCOMPARE(copyAcc.copiedBytes, totalColorBytes);
    QCOMPARE(splitAcc.allocations, quint64(iterations) * 3);
    QCOMPARE(splitAcc.allocatedBytes, totalColorBytes);
    QCOMPARE(splitAcc.copiedBytes, totalColorBytes);
    QCOMPARE(genAcc.allocations, quint64(0));
    QCOMPARE(genAcc.allocatedBytes, quint64(0));
    QCOMPARE(genAcc.copiedBytes, quint64(0));   // OP-071：GenImage3Extern 借用平面，不再整图拷贝

    const QHash<QString, PhaseProfile> directions = OpencvUtil::conversionDirectionProfiles();
    QCOMPARE(directions.value(QStringLiteral("mat_to_himage")).calls, quint64(iterations));
    QCOMPARE(directions.value(QStringLiteral("himage_to_mat")).calls, quint64(iterations));

    qInfo().noquote()
        << QStringLiteral("COLOR_COPY_BENCH width=%1 height=%2 channels=3 bytes=%3 iters=%4 "
                          "matToHimage_us=%5 himageToMat_us=%6 "
                          "copy_us=%7 split_us=%8 gen_us=%9 "
                          "copy_alloc=%10 split_alloc=%11 gen_alloc=%12 copied_bytes=%13")
               .arg(width).arg(height).arg(colorBytes).arg(iterations)
               .arg(double(toHalconNs) / double(iterations) / 1000.0, 0, 'f', 1)
               .arg(double(toMatNs) / double(iterations) / 1000.0, 0, 'f', 1)
               .arg(copyProfile.totalUs).arg(splitProfile.totalUs).arg(genProfile.totalUs)
               .arg(copyAcc.allocations + splitAcc.allocations + genAcc.allocations)
               .arg(splitAcc.allocations)
               .arg(genAcc.allocations)
               .arg(copyAcc.copiedBytes + splitAcc.copiedBytes + genAcc.copiedBytes);
}

// OP-051 掩膜/ROI 契约：allowedMask/applyGrayMask/keepOriginalOutside 是十余个算子共用的
// 掩膜口径（白=保留、黑=忽略、ROI 矩形 ∩ 掩膜、尺寸不符按最近邻缩放、位深不符按 256 换算），
// 此前只有零散的节点级使用、没有直接真值回归。
void OpencvBridgeTest::maskAndRoiHelpersTruth()
{
    // ① 无 ROI、无掩膜：全图允许
    {
        const cv::Mat allowed = OpencvUtil::allowedMask(cv::Size(6, 4), cv::Rect(), QImage());
        QCOMPARE(allowed.type(), CV_8UC1);
        QCOMPARE(allowed.size(), cv::Size(6, 4));
        QCOMPARE(cv::countNonZero(allowed), 24);
    }
    // ② ROI 矩形：只在矩形内允许（OpenCV 半开区间），矩形外一律 0
    {
        const cv::Mat allowed = OpencvUtil::allowedMask(cv::Size(10, 8), cv::Rect(2, 3, 4, 5), QImage());
        QCOMPARE(cv::countNonZero(allowed), 20);
        QCOMPARE(int(allowed.at<uchar>(3, 2)), 255);   // 左上角在内
        QCOMPARE(int(allowed.at<uchar>(2, 2)), 0);     // 上一行在外
        QCOMPARE(int(allowed.at<uchar>(7, 5)), 255);   // 最后一行/列在内
        QCOMPARE(int(allowed.at<uchar>(7, 6)), 0);     // 右侧一列在外
    }
    // ②b ROI 越界：只保留与图像的交集（右/下越界与负原点都要裁剪）
    {
        const cv::Mat partly = OpencvUtil::allowedMask(cv::Size(10, 8), cv::Rect(8, 6, 6, 6), QImage());
        QCOMPARE(cv::countNonZero(partly), 4);          // x 8..9、y 6..7
        const cv::Mat negative =
            OpencvUtil::allowedMask(cv::Size(10, 8), cv::Rect(-3, -2, 5, 4), QImage());
        QCOMPARE(cv::countNonZero(negative), 4);        // x 0..1、y 0..1
    }
    // ③ ROI 与掩膜取交：白=保留、黑=忽略，掩膜的灰度值原样保留（128 不拉成 255）
    {
        QImage mask(10, 8, QImage::Format_Grayscale8);
        mask.fill(0);
        for (int y = 3; y < 8; ++y)
            for (int x = 2; x < 6; ++x)
                mask.scanLine(y)[x] = 128;
        const cv::Mat allowed = OpencvUtil::allowedMask(cv::Size(10, 8), cv::Rect(2, 3, 4, 5), mask);
        QCOMPARE(cv::countNonZero(allowed), 20);
        QCOMPARE(int(allowed.at<uchar>(3, 2)), 128);
        QCOMPARE(int(allowed.at<uchar>(7, 5)), 128);
        QCOMPARE(int(allowed.at<uchar>(0, 0)), 0);
    }
    // ④ 掩膜尺寸与图不同：最近邻缩放（2×2 → 4×4，四象限各自整块，不插值出中间灰度）
    {
        QImage mask(2, 2, QImage::Format_Grayscale8);
        mask.scanLine(0)[0] = 0;
        mask.scanLine(0)[1] = 255;
        mask.scanLine(1)[0] = 255;
        mask.scanLine(1)[1] = 0;
        cv::Mat bin(4, 4, CV_8UC1, cv::Scalar(200));
        OpencvUtil::applyGrayMask(bin, mask);
        QCOMPARE(int(bin.at<uchar>(0, 0)), 0);
        QCOMPARE(int(bin.at<uchar>(0, 1)), 0);      // 最近邻：仍是左半块 0（线性会插出 ~128）
        QCOMPARE(int(bin.at<uchar>(1, 0)), 0);      // 最近邻：仍是上半块 0
        QCOMPARE(int(bin.at<uchar>(0, 3)), 200);
        QCOMPARE(int(bin.at<uchar>(3, 0)), 200);
        QCOMPARE(int(bin.at<uchar>(3, 3)), 0);
    }
    // ⑤ 奇数宽度掩膜：QImage 行有 4 字节对齐填充，必须按 bytesPerLine 取行（按宽度取会错行）
    {
        QImage mask(3, 2, QImage::Format_Grayscale8);
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 3; ++x)
                mask.scanLine(y)[x] = uchar(10 + y * 30 + x * 10);
        cv::Mat bin(2, 3, CV_8UC1, cv::Scalar(255));
        OpencvUtil::applyGrayMask(bin, mask);
        QCOMPARE(int(bin.at<uchar>(0, 0)), 10);
        QCOMPARE(int(bin.at<uchar>(0, 2)), 30);
        QCOMPARE(int(bin.at<uchar>(1, 0)), 40);
        QCOMPARE(int(bin.at<uchar>(1, 2)), 60);
    }
    // ⑥ 空掩膜/空图：no-op，不得改数据也不得崩
    {
        cv::Mat bin(2, 2, CV_8UC1, cv::Scalar(77));
        OpencvUtil::applyGrayMask(bin, QImage());
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                QCOMPARE(int(bin.at<uchar>(y, x)), 77);
        cv::Mat empty;
        OpencvUtil::applyGrayMask(empty, QImage(2, 2, QImage::Format_Grayscale8));
        QVERIFY(empty.empty());
    }
    // ⑦ 彩色掩膜先转灰度：纯黑仍 0、纯白仍 255
    {
        QImage mask(2, 1, QImage::Format_RGB32);
        mask.setPixel(0, 0, qRgb(0, 0, 0));
        mask.setPixel(1, 0, qRgb(255, 255, 255));
        cv::Mat bin(1, 2, CV_8UC1, cv::Scalar(90));
        OpencvUtil::applyGrayMask(bin, mask);
        QCOMPARE(int(bin.at<uchar>(0, 0)), 0);
        QCOMPARE(int(bin.at<uchar>(0, 1)), 90);
    }
    // ⑧ keepOriginalOutside：允许区用处理结果、其余保留原图
    {
        cv::Mat src(2, 4, CV_8UC1, cv::Scalar(10));
        cv::Mat processed(2, 4, CV_8UC1, cv::Scalar(99));
        cv::Mat allowed(2, 4, CV_8UC1, cv::Scalar(0));
        allowed.colRange(0, 2).setTo(255);
        OpencvUtil::keepOriginalOutside(processed, src, allowed);
        QCOMPARE(int(processed.at<uchar>(0, 0)), 99);
        QCOMPARE(int(processed.at<uchar>(0, 1)), 99);
        QCOMPARE(int(processed.at<uchar>(0, 2)), 10);
        QCOMPARE(int(processed.at<uchar>(0, 3)), 10);
    }
    // ⑨ 位深不一致：16U 原图按 /256 写回 8U 结果（不是把 16 位当 8 位截断，也不是留未初始化内存）
    {
        cv::Mat src16(1, 2, CV_16UC1);
        src16.at<quint16>(0, 0) = 0x1234;   // 4660 → 4660/256 ≈ 18
        src16.at<quint16>(0, 1) = 0x0100;   // 256 → 1
        cv::Mat processed(1, 2, CV_8UC1, cv::Scalar(99));
        cv::Mat allowed(1, 2, CV_8UC1, cv::Scalar(0));   // 全部视为"允许区外"
        OpencvUtil::keepOriginalOutside(processed, src16, allowed);
        QCOMPARE(int(processed.at<uchar>(0, 0)), 18);
        QCOMPARE(int(processed.at<uchar>(0, 1)), 1);
    }
    // ⑩ 尺寸不符：整体不动（宁可保留处理结果，也不按错尺寸拷贝）
    {
        cv::Mat src(2, 4, CV_8UC1, cv::Scalar(10));
        cv::Mat processed(2, 4, CV_8UC1, cv::Scalar(99));
        cv::Mat wrong(3, 4, CV_8UC1, cv::Scalar(255));
        OpencvUtil::keepOriginalOutside(processed, src, wrong);
        for (int x = 0; x < 4; ++x)
            QCOMPARE(int(processed.at<uchar>(0, x)), 99);
    }
    // ⑪ 通道不一致：3→1 走 BGR2GRAY、1→3 复制成三通道；4 通道无法安全转换时不猜（保持处理结果）
    {
        const cv::Mat allowed(1, 1, CV_8UC1, cv::Scalar(0));   // 全部属“允许区外” ⇒ 回填原图
        cv::Mat src3(1, 1, CV_8UC3, cv::Scalar(10, 20, 30));   // B,G,R
        cv::Mat gray(1, 1, CV_8UC1, cv::Scalar(0));
        OpencvUtil::keepOriginalOutside(gray, src3, allowed);
        // 灰度真值：0.114*10 + 0.587*20 + 0.299*30 = 21.85 → 22
        QCOMPARE(int(gray.at<uchar>(0, 0)), 22);

        cv::Mat src1(1, 1, CV_8UC1, cv::Scalar(42));
        cv::Mat rgb(1, 1, CV_8UC3, cv::Scalar(0, 0, 0));
        OpencvUtil::keepOriginalOutside(rgb, src1, allowed);
        QCOMPARE(int(rgb.at<cv::Vec3b>(0, 0)[0]), 42);
        QCOMPARE(int(rgb.at<cv::Vec3b>(0, 0)[1]), 42);
        QCOMPARE(int(rgb.at<cv::Vec3b>(0, 0)[2]), 42);

        cv::Mat src4(1, 1, CV_8UC4, cv::Scalar(1, 2, 3, 4));
        cv::Mat single(1, 1, CV_8UC1, cv::Scalar(99));
        OpencvUtil::keepOriginalOutside(single, src4, allowed);
        QCOMPARE(int(single.at<uchar>(0, 0)), 99);   // 4→1 无安全口径：保持处理结果
    }
    // ⑫ roiOverlapsImage：未指定=全图；部分重叠（含负原点）=可处理；完全越界=拒绝并点名两边
    {
        QString why;
        QVERIFY(OpencvUtil::roiOverlapsImage(cv::Size(10, 8), cv::Rect(), &why));
        QVERIFY(OpencvUtil::roiOverlapsImage(cv::Size(10, 8), cv::Rect(8, 6, 6, 6), &why));
        QVERIFY(OpencvUtil::roiOverlapsImage(cv::Size(10, 8), cv::Rect(-3, -2, 5, 4), &why));
        QVERIFY(!OpencvUtil::roiOverlapsImage(cv::Size(10, 8), cv::Rect(20, 20, 4, 4), &why));
        QVERIFY2(why.contains(QStringLiteral("检测区域")), qPrintable(why));
        QVERIFY2(why.contains(QStringLiteral("10×8")), qPrintable(why));
        QVERIFY(OpencvUtil::roiOverlapsImage(cv::Size(10, 8), cv::Rect(0, 0, 0, 0), &why));
    }
}

// OP-051：warpAffineVm 是「图像旋转 / 图像平移」两个算子的共用几何核，此前没有直接
// 真值回归。钉住：锁定尺寸平移、扩展画布（原画布 ∪ 变换后画布）、负向平移的坐标回正、
// 常量填充与邻近复制、空输入。
void OpencvBridgeTest::warpAffineVmTruth()
{
    cv::Mat tiny(3, 3, CV_8UC1, cv::Scalar(0));
    tiny.at<uchar>(0, 0) = 255;

    // ① 锁定尺寸：平移 (+2,+1)，最近邻 ⇒ 白点 (0,0)→(1,2)，尺寸不变
    {
        const cv::Mat m = (cv::Mat_<double>(2, 3) << 1, 0, 2, 0, 1, 1);
        const cv::Mat out = OpencvUtil::warpAffineVm(tiny, m, true, 0, 0, 0);
        QCOMPARE(out.size(), tiny.size());
        QCOMPARE(int(out.at<uchar>(1, 2)), 255);
        QCOMPARE(cv::countNonZero(out), 1);
    }
    // ② 扩展画布：原画布 ∪ 变换后画布 = 5×4（x 0..4、y 0..3），白点仍在 (1,2)
    {
        const cv::Mat m = (cv::Mat_<double>(2, 3) << 1, 0, 2, 0, 1, 1);
        const cv::Mat out = OpencvUtil::warpAffineVm(tiny, m, false, 0, 0, 0);
        QCOMPARE(out.size(), cv::Size(5, 4));
        QCOMPARE(int(out.at<uchar>(1, 2)), 255);
        QCOMPARE(cv::countNonZero(out), 1);
    }
    // ③ 负向平移：整体坐标回正（min=-1 平移 +1），画布 4×4，白点仍在 (0,0)
    {
        const cv::Mat m = (cv::Mat_<double>(2, 3) << 1, 0, -1, 0, 1, -1);
        const cv::Mat out = OpencvUtil::warpAffineVm(tiny, m, false, 0, 0, 0);
        QCOMPARE(out.size(), cv::Size(4, 4));
        QCOMPARE(int(out.at<uchar>(0, 0)), 255);
        QCOMPARE(cv::countNonZero(out), 1);
    }
    // ④ 填充方式：常量填 0 vs 邻近复制
    {
        cv::Mat grad(2, 2, CV_8UC1);
        grad.at<uchar>(0, 0) = 10;
        grad.at<uchar>(0, 1) = 20;
        grad.at<uchar>(1, 0) = 30;
        grad.at<uchar>(1, 1) = 40;
        const cv::Mat m = (cv::Mat_<double>(2, 3) << 1, 0, 1, 0, 1, 0);
        const cv::Mat constant = OpencvUtil::warpAffineVm(grad, m, true, 0, 0, 0);
        QCOMPARE(int(constant.at<uchar>(0, 0)), 0);    // 左边界：常量填充
        QCOMPARE(int(constant.at<uchar>(0, 1)), 10);
        QCOMPARE(int(constant.at<uchar>(1, 1)), 30);
        const cv::Mat replicate = OpencvUtil::warpAffineVm(grad, m, true, 0, 1, 0);
        QCOMPARE(int(replicate.at<uchar>(0, 0)), 10);  // 左边界：复制源列 0
    }
    // ⑤ 空输入：返回空矩阵，不崩
    {
        const cv::Mat m = (cv::Mat_<double>(2, 3) << 1, 0, 0, 0, 1, 0);
        QVERIFY(OpencvUtil::warpAffineVm(cv::Mat(), m, true, 0, 0, 0).empty());
    }
}

// OP-051：requireGray8 的文档契约是“只放行 8 位单/三通道”，不能只查位深。
void OpencvBridgeTest::requireGray8ChannelsContract()
{
    QString why;
    QVERIFY(OpencvUtil::requireGray8(cv::Mat(4, 4, CV_8UC1, cv::Scalar(1)), &why));
    QVERIFY(why.isEmpty());
    QVERIFY(OpencvUtil::requireGray8(cv::Mat(4, 4, CV_8UC3, cv::Scalar(1, 2, 3)), &why));
    QVERIFY(why.isEmpty());
    QVERIFY2(!OpencvUtil::requireGray8(cv::Mat(4, 4, CV_8UC2, cv::Scalar(1)), &why),
             "2 通道 8 位图不得放行");
    QVERIFY2(why.contains(QStringLiteral("2 通道")), qPrintable(why));
    why.clear();
    QVERIFY2(!OpencvUtil::requireGray8(cv::Mat(4, 4, CV_8UC4, cv::Scalar(1)), &why),
             "4 通道 8 位图不得放行");
    QVERIFY2(why.contains(QStringLiteral("4 通道")), qPrintable(why));
    why.clear();
    QVERIFY2(!OpencvUtil::requireGray8(cv::Mat(4, 4, CV_16UC1, cv::Scalar(1)), &why),
             "16 位不得放行");
    QVERIFY2(why.contains(QStringLiteral("16 位")), qPrintable(why));
    why.clear();
    QVERIFY2(!OpencvUtil::requireGray8(cv::Mat(), &why), "空图不得放行");
    QVERIFY(!why.isEmpty());
}

// OP-070/071：5MP 三通道转换各阶段耗时构成（只打印读数，不做硬阈值，避免负载抖动误判）。
void OpencvBridgeTest::conversionStageBreakdown5mp()
{
    const int width = 2448;
    const int height = 2048;
    const int iterations = 5;
    cv::Mat color(height, width, CV_8UC3);
    cv::RNG rng(0x5A17);
    rng.fill(color, cv::RNG::UNIFORM, 0, 256);

    qint64 tFullToHalcon = 0, tSplit = 0, tGen3 = 0, tFullToMat = 0, tMerge = 0;
    for (int i = 0; i <= iterations; ++i) {
        QElapsedTimer timer;
        timer.start();
        const HImage image = OpencvUtil::matToHimage(color);
        const qint64 toHalcon = timer.nsecsElapsed();

        std::vector<cv::Mat> planes;
        timer.restart();
        cv::split(color, planes);
        const qint64 split = timer.nsecsElapsed();

        HImage gen;
        timer.restart();
        GenImage3(&gen, "byte", width, height,
                  reinterpret_cast<Hlong>(planes[2].data),
                  reinterpret_cast<Hlong>(planes[1].data),
                  reinterpret_cast<Hlong>(planes[0].data));
        const qint64 gen3 = timer.nsecsElapsed();

        timer.restart();
        const cv::Mat back = OpencvUtil::himageToMat(image);
        const qint64 toMat = timer.nsecsElapsed();
        QVERIFY(!back.empty());

        cv::Mat merged;
        timer.restart();
        cv::merge(planes, merged);
        const qint64 merge = timer.nsecsElapsed();

        if (i == 0)
            continue;   // 预热轮不计数
        tFullToHalcon += toHalcon;
        tSplit += split;
        tGen3 += gen3;
        tFullToMat += toMat;
        tMerge += merge;
    }
    auto perIterMs = [iterations](qint64 ns) { return double(ns) / 1e6 / iterations; };
    qInfo("5MP-3CH MS matToHimage=%.2f split=%.2f gen3=%.2f himageToMat=%.2f merge=%.2f",
          perIterMs(tFullToHalcon), perIterMs(tSplit), perIterMs(tGen3),
          perIterMs(tFullToMat), perIterMs(tMerge));

    // OP-072/071：大文件存图的 PNG 编码在调用线程上，量化各压缩级别的耗时/体积取舍。
    for (const int level : {0, 1, 3, 9}) {
        std::vector<uchar> encoded;
        const std::vector<int> encodeParams{cv::IMWRITE_PNG_COMPRESSION, level};
        QElapsedTimer encodeTimer;
        encodeTimer.start();
        QVERIFY(cv::imencode(".png", color, encoded, encodeParams));
        const double encodeMs = double(encodeTimer.nsecsElapsed()) / 1.0e6;
        qInfo("PNG-5MP level=%d ms=%.2f KB=%d", level, encodeMs, int(encoded.size() / 1024));
    }
}

namespace {
struct Gen3ExternProbe
{
    static std::atomic<int> calls;
    static void *seen[4];
    static void clear(void *p)
    {
        const int i = calls.fetch_add(1);
        if (i < 4)
            seen[i] = p;
    }
};
std::atomic<int> Gen3ExternProbe::calls{0};
void *Gen3ExternProbe::seen[4] = {nullptr, nullptr, nullptr, nullptr};
}   // namespace

// OP-071：量化 GenImage3Extern 是否能免掉 GenImage3 的整图拷贝，以及 ClearProc 被调用的形态。
void OpencvBridgeTest::genImage3ExternLifetimeProbe()
{
    {
        const int w = 64, h = 48;
        const size_t bytes = size_t(w) * h;
        uchar *bufs[3] = {static_cast<uchar *>(malloc(bytes)),
                         static_cast<uchar *>(malloc(bytes)),
                         static_cast<uchar *>(malloc(bytes))};
        for (int i = 0; i < 3; ++i)
            memset(bufs[i], 10 + i, bytes);
        {
            HImage img;
            img.GenImage3Extern("byte", w, h, bufs[0], bufs[1], bufs[2],
                                reinterpret_cast<void *>(&Gen3ExternProbe::clear));
            QVERIFY(img.IsInitialized());
            HTuple ww, hh, ch;
            GetImageSize(img, &ww, &hh);
            CountChannels(img, &ch);
            QCOMPARE(ww.I(), w);
            QCOMPARE(hh.I(), h);
            QCOMPARE(ch.I(), 3);
        }
        qInfo("GEN3EXTERN calls=%d seen0=%p seen1=%p seen2=%p base=%p,%p,%p",
              Gen3ExternProbe::calls.load(), Gen3ExternProbe::seen[0], Gen3ExternProbe::seen[1],
              Gen3ExternProbe::seen[2], bufs[0], bufs[1], bufs[2]);
        // 探针的 ClearProc 只记录不释放：内存所有权仍在本测试，统一释放。
        for (int i = 0; i < 3; ++i)
            free(bufs[i]);
    }

    // 5MP：split 后 GenImage3 vs GenImage3Extern 的耗时对比（Extern 的内存由探针回收）。
    const int width = 2448, height = 2048, iterations = 5;
    cv::Mat color(height, width, CV_8UC3);
    cv::RNG rng(0x5A17);
    rng.fill(color, cv::RNG::UNIFORM, 0, 256);
    std::vector<cv::Mat> planes;
    cv::split(color, planes);
    qint64 tGen = 0, tExtern = 0;
    for (int i = 0; i <= iterations; ++i) {
        QElapsedTimer timer;
        timer.start();
        HImage gen;
        GenImage3(&gen, "byte", width, height,
                  reinterpret_cast<Hlong>(planes[2].data),
                  reinterpret_cast<Hlong>(planes[1].data),
                  reinterpret_cast<Hlong>(planes[0].data));
        const qint64 genNs = timer.nsecsElapsed();

        // Extern 路径：单独分配三平面并拷入，再交给 HALCON 借用。
        const size_t bytes = size_t(width) * height;
        uchar *bufs[3] = {static_cast<uchar *>(malloc(bytes)),
                         static_cast<uchar *>(malloc(bytes)),
                         static_cast<uchar *>(malloc(bytes))};
        memcpy(bufs[0], planes[2].data, bytes);
        memcpy(bufs[1], planes[1].data, bytes);
        memcpy(bufs[2], planes[0].data, bytes);
        timer.restart();
        HImage ext;
        ext.GenImage3Extern("byte", width, height, bufs[0], bufs[1], bufs[2],
                            reinterpret_cast<void *>(&Gen3ExternProbe::clear));
        const qint64 externNs = timer.nsecsElapsed();
        // ext 离开作用域后 HALCON 不再引用；探针不释放，这里统一回收三平面。
        ext = HImage();
        for (int k = 0; k < 3; ++k)
            free(bufs[k]);
        if (i == 0)
            continue;
        tGen += genNs;
        tExtern += externNs;
    }
    qInfo("5MP-3CH GEN ms GenImage3=%.2f GenImage3Extern(不含三平面拷贝)=%.2f",
          double(tGen) / 1e6 / iterations, double(tExtern) / 1e6 / iterations);
}

QTEST_MAIN(OpencvBridgeTest)
#include "opencv_bridge_test.moc"
