// ImageFrame/OpenCV 图像总线与转换契约（ADR-20261223 后零 HALCON）。
// 保留原桥接测试里与 HALCON 无关的模型缓存/掩膜/几何/策略回归，并钉住：
//  - ImageFrame→Mat 深拷贝隔离、Mat→ImageFrame 引用计数零拷贝与生命周期；
//  - 各深度/通道往返不再饱和截断（ConvertImageNode 16U 真值）；
//  - 转换画像仅开启时记录、方向/分配核算口径一致；
//  - ImageFrame→QImage 的 BGR→RGB、灰度与 16U 显示契约。
#include "ModelCache.h"
#include <opencv2/imgcodecs.hpp>
#include <QDateTime>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QTemporaryDir>
#include "OpencvUtil.h"
#include "ImageFrame.h"
#include "ConvertImageNode.h"
#include "NodeBase.h"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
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
    void imageFrameConversionIsolationAndLifetime();
    void convertImage16uIsNotSaturated();
    void conversionProfileOnlyRecordsWhenEnabled();
    void imageFrameToQImageContract();
    void modelCacheCachesByMtime();
    void modelCacheReloadsOnSameMtimeReplacement();
    void modelCacheCapacityAndLruEviction();
    void maskAndRoiHelpersTruth();
    void warpAffineVmTruth();
    void requireGray8ChannelsContract();
    void imageToMatViewIsZeroCopyAndReadOnly();
    void imageToQImageUsesValidBits();
};

void OpencvBridgeTest::imageFrameConversionIsolationAndLifetime()
{
    // 空帧语义
    const ImageFrame empty;
    QVERIFY(!empty.IsInitialized());
    QVERIFY(OpencvUtil::imageToMat(empty).empty());
    QVERIFY(!OpencvUtil::isImageValid(empty));
    QVERIFY(!OpencvUtil::matToImage(cv::Mat()).IsInitialized());
    QVERIFY(OpencvUtil::imageToQImage(empty).isNull());

    // 单通道 8U：imageToMat 深拷贝，下游就地修改不污染输入帧
    cv::Mat gray = cv::Mat::zeros(3, 4, CV_8UC1);
    gray.at<uchar>(0, 0) = 42;
    const ImageFrame frame(gray);
    QVERIFY(frame.IsInitialized());
    QVERIFY(OpencvUtil::isImageValid(frame));
    QCOMPARE(frame.Width(), 4);
    QCOMPARE(frame.Height(), 3);
    QCOMPARE(frame.CountChannels(), 1);
    cv::Mat work = OpencvUtil::imageToMat(frame);
    work.at<uchar>(0, 0) = 7;
    QCOMPARE(int(frame.mat().at<uchar>(0, 0)), 42);
    work.at<uchar>(0, 0) = 42;
    cv::Mat clone = frame.cloneMat();
    clone.at<uchar>(0, 0) = 9;
    QCOMPARE(int(frame.mat().at<uchar>(0, 0)), 42);

    // Mat→ImageFrame：零拷贝共享像素，且局部 Mat 销毁后帧仍持有数据（引用计数保活）
    ImageFrame alive;
    {
        cv::Mat local = cv::Mat::zeros(2, 3, CV_16UC1);
        local.at<quint16>(0, 0) = 60000;
        alive = OpencvUtil::matToImage(local);
        QCOMPARE(alive.mat().data, local.data);
        QCOMPARE(alive.mat().type(), CV_16UC1);
    }
    QVERIFY(alive.IsInitialized());
    QCOMPARE(alive.mat().rows, 2);
    QCOMPARE(alive.mat().cols, 3);
    QCOMPARE(int(alive.mat().at<quint16>(0, 0)), 60000);

    // 多深度/单三通道透传（8U/16U/32F × 1/3 通道）不被截断或降通道
    struct Case { int type; double v0; };
    const Case cases[] = {
        {CV_8UC1, 200.0}, {CV_8UC3, 123.0},
        {CV_16UC1, 60000.0}, {CV_16UC3, 4095.0},
        {CV_32FC1, -1.25}, {CV_32FC3, 3.5},
    };
    for (const Case &c : cases) {
        cv::Mat src(2, 2, c.type, cv::Scalar::all(c.v0));
        const ImageFrame img(src);
        const cv::Mat back = OpencvUtil::imageToMat(img);
        QCOMPARE(back.type(), c.type);
        QCOMPARE(back.size(), src.size());
        QCOMPARE(QByteArray(reinterpret_cast<const char *>(back.data), back.elemSize()),
                 QByteArray(reinterpret_cast<const char *>(src.data), src.elemSize()));
    }

    // 2/4 通道：节点转换边界必须返回空矩阵（由节点显式判红，不静默丢通道）；
    // ImageFrame 本身与零拷贝 mat() 访问仍可承载任意通道（通道拆分/合并节点依赖）。
    for (int badType : {CV_8UC2, CV_8UC4, CV_16UC4}) {
        cv::Mat src(2, 2, badType, cv::Scalar::all(7));
        const ImageFrame img(src);
        QVERIFY(img.IsInitialized());
        QCOMPARE(img.mat().type(), badType);
        QVERIFY(OpencvUtil::imageToMat(img).empty());
    }
}

void OpencvBridgeTest::imageToMatViewIsZeroCopyAndReadOnly()
{
    // WS-20：只读视图零拷贝（与输入帧共享像素），深拷贝仍独立；通道口径与 imageToMat 一致。
    cv::Mat gray = cv::Mat::zeros(3, 4, CV_8UC1);
    gray.at<uchar>(1, 2) = 77;
    const ImageFrame grayFrame(gray);
    const cv::Mat &grayView = OpencvUtil::imageToMatView(grayFrame);
    QCOMPARE(grayView.data, gray.data);
    QCOMPARE(grayView.type(), CV_8UC1);
    QCOMPARE(int(grayView.at<uchar>(1, 2)), 77);
    QVERIFY(OpencvUtil::imageToMat(grayFrame).data != gray.data);   // 深拷贝仍是独立缓冲

    cv::Mat color = cv::Mat::zeros(2, 3, CV_8UC3);
    color.at<cv::Vec3b>(0, 1) = cv::Vec3b(1, 2, 3);
    const ImageFrame colorFrame(color);
    const cv::Mat &colorView = OpencvUtil::imageToMatView(colorFrame);
    QCOMPARE(colorView.data, color.data);
    QCOMPARE(colorView.type(), CV_8UC3);
    QCOMPARE(int(colorView.at<cv::Vec3b>(0, 1)[2]), 3);

    // 空帧与 2/4 通道：与 imageToMat 同口径返回空矩阵（调用方判红写原因）。
    QVERIFY(OpencvUtil::imageToMatView(ImageFrame()).empty());
    for (int badType : {CV_8UC2, CV_8UC4, CV_16UC4}) {
        cv::Mat bad(2, 2, badType, cv::Scalar::all(7));
        QVERIFY(OpencvUtil::imageToMatView(ImageFrame(bad)).empty());
    }

    // 画像：视图只累计调用次数（allocations/bytes 恒 0），深拷贝才计分配。
    OpencvUtil::setConversionProfilingEnabled(true);
    OpencvUtil::resetConversionPhaseProfile();
    for (int i = 0; i < 3; ++i)
        QVERIFY(!OpencvUtil::imageToMatView(colorFrame).empty());
    const auto viewAcc = OpencvUtil::conversionCopyAccounting().value(QStringLiteral("image_to_mat_view"));
    QCOMPARE(viewAcc.calls, quint64(3));
    QCOMPARE(viewAcc.allocations, quint64(0));
    QCOMPARE(viewAcc.copiedBytes, quint64(0));
    QVERIFY(OpencvUtil::conversionCopyAccounting().value(QStringLiteral("image_to_mat_copy")).calls == 0);
    QVERIFY(!OpencvUtil::imageToMat(colorFrame).empty());
    const auto copyAcc = OpencvUtil::conversionCopyAccounting().value(QStringLiteral("image_to_mat_copy"));
    QCOMPARE(copyAcc.calls, quint64(1));
    QCOMPARE(copyAcc.allocations, quint64(1));
    OpencvUtil::setConversionProfilingEnabled(false);
    OpencvUtil::resetConversionPhaseProfile();
}

void OpencvBridgeTest::convertImage16uIsNotSaturated()
{
    // P2-1：ConvertImageNode 的 16U 目标必须真出 16 位、值不被饱和截断。
    cv::Mat src(2, 2, CV_16UC1);
    src.at<quint16>(0, 0) = 0;
    src.at<quint16>(0, 1) = 1000;
    src.at<quint16>(1, 0) = 60000;
    src.at<quint16>(1, 1) = 4095;

    ConvertImageNode node;
    node.init();
    node.setInputImage(ImageFrame(src));
    node.setParam(QStringLiteral("targetType"), 3);   // CV_16U
    node.run(false);

    const ImageFrame out = node.getOutputImage();
    QVERIFY(out.IsInitialized());
    QCOMPARE(out.mat().type(), CV_16UC1);
    QCOMPARE(int(out.mat().at<quint16>(0, 0)), 0);
    QCOMPARE(int(out.mat().at<quint16>(0, 1)), 1000);
    QCOMPARE(int(out.mat().at<quint16>(1, 0)), 60000);
    QCOMPARE(int(out.mat().at<quint16>(1, 1)), 4095);
}

void OpencvBridgeTest::conversionProfileOnlyRecordsWhenEnabled()
{
    // 画像默认关闭：发生转换也不记录；开启后累计合计/方向/拷贝核算，关闭后不再增长。
    QVERIFY(!OpencvUtil::conversionProfilingEnabled());
    OpencvUtil::resetConversionPhaseProfile();
    QVERIFY(OpencvUtil::conversionCopyProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyAccounting().isEmpty());

    cv::Mat gray(8, 8, CV_8UC1, cv::Scalar(42));
    const ImageFrame frame = OpencvUtil::matToImage(gray);
    const cv::Mat back = OpencvUtil::imageToMat(frame);
    QCOMPARE(int(back.at<uchar>(0, 0)), 42);
    QCOMPARE(OpencvUtil::conversionPhaseProfile().calls, quint64(0));
    QVERIFY(OpencvUtil::conversionDirectionProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyAccounting().isEmpty());

    OpencvUtil::setConversionProfilingEnabled(true);
    const ImageFrame frame2 = OpencvUtil::matToImage(gray);
    const cv::Mat back2 = OpencvUtil::imageToMat(frame2);
    QCOMPARE(int(back2.at<uchar>(0, 0)), 42);
    const PhaseProfile profile = OpencvUtil::conversionPhaseProfile();
    QCOMPARE(profile.calls, quint64(2));   // mat_to_image + image_to_mat 各一次
    QVERIFY(profile.totalUs >= 0);

    const QHash<QString, PhaseProfile> directions = OpencvUtil::conversionDirectionProfiles();
    QCOMPARE(directions.size(), 2);
    QVERIFY(directions.contains(QStringLiteral("mat_to_image")));
    QVERIFY(directions.contains(QStringLiteral("image_to_mat")));
    const PhaseProfile wrapProfile = directions.value(QStringLiteral("mat_to_image"));
    const PhaseProfile matProfile = directions.value(QStringLiteral("image_to_mat"));
    QCOMPARE(wrapProfile.calls, quint64(1));
    QCOMPARE(matProfile.calls, quint64(1));
    QCOMPARE(wrapProfile.phase, QStringLiteral("mat_to_image"));
    QCOMPARE(matProfile.phase, QStringLiteral("image_to_mat"));
    QCOMPARE(wrapProfile.totalUs + matProfile.totalUs, profile.totalUs);
    QVERIFY(wrapProfile.maxUs + matProfile.maxUs >= profile.maxUs);

    // imageToMat 深拷贝阶段：8×8=64 字节，仅单次分配；matToImage 零拷贝不产生分配。
    const QHash<QString, PhaseProfile> copyProfiles = OpencvUtil::conversionCopyProfiles();
    QCOMPARE(copyProfiles.size(), 1);
    const PhaseProfile copyProfile = copyProfiles.value(QStringLiteral("image_to_mat_copy"));
    QCOMPARE(copyProfile.phase, QStringLiteral("image_to_mat_copy"));
    QCOMPARE(copyProfile.calls, quint64(1));
    const QHash<QString, OpencvUtil::ConversionCopyAccounting> accounting =
        OpencvUtil::conversionCopyAccounting();
    QCOMPARE(accounting.size(), 1);
    const OpencvUtil::ConversionCopyAccounting acc =
        accounting.value(QStringLiteral("image_to_mat_copy"));
    QCOMPARE(acc.allocations, quint64(1));
    QCOMPARE(acc.allocatedBytes, quint64(64));
    QCOMPARE(acc.copiedBytes, quint64(64));

    OpencvUtil::setConversionProfilingEnabled(false);
    const quint64 callsBefore = OpencvUtil::conversionPhaseProfile().calls;
    const ImageFrame frame3 = OpencvUtil::matToImage(gray);
    const cv::Mat back3 = OpencvUtil::imageToMat(frame3);
    QCOMPARE(int(back3.at<uchar>(0, 0)), 42);
    QCOMPARE(OpencvUtil::conversionPhaseProfile().calls, callsBefore);   // 关闭后不再增长

    OpencvUtil::resetConversionPhaseProfile();
    QCOMPARE(OpencvUtil::conversionPhaseProfile().calls, quint64(0));
    QVERIFY(OpencvUtil::conversionDirectionProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyProfiles().isEmpty());
    QVERIFY(OpencvUtil::conversionCopyAccounting().isEmpty());
}

void OpencvBridgeTest::imageFrameToQImageContract()
{
    // 灰度 8U
    cv::Mat gray(3, 5, CV_8UC1, cv::Scalar(123));
    const QImage g = OpencvUtil::imageToQImage(ImageFrame(gray));
    QCOMPARE(g.width(), 5);
    QCOMPARE(g.height(), 3);
    QCOMPARE(g.pixelColor(2, 1).red(), 123);

    // BGR 8U → RGB 预览（内部 BGR 不能被当成 RGB 显示）
    cv::Mat bgr(2, 2, CV_8UC3, cv::Scalar(10, 20, 200));   // B=10,G=20,R=200
    const QImage c = OpencvUtil::imageToQImage(ImageFrame(bgr));
    QCOMPARE(c.pixelColor(0, 0).red(), 200);
    QCOMPARE(c.pixelColor(0, 0).green(), 20);
    QCOMPARE(c.pixelColor(0, 0).blue(), 10);

    // 16U 按高 8 位显示
    cv::Mat u16(1, 1, CV_16UC1);
    u16.at<quint16>(0, 0) = 0x8000;
    const QImage q16 = OpencvUtil::imageToQImage(ImageFrame(u16));
    QCOMPARE(q16.pixelColor(0, 0).red(), 128);

    // 不支持的深度返回空图而不崩溃
    const cv::Mat f32(2, 2, CV_32FC1, cv::Scalar(1.0f));
    QVERIFY(OpencvUtil::imageToQImage(ImageFrame(f32)).isNull());
}

void OpencvBridgeTest::imageToQImageUsesValidBits()
{
    // WS-21：10/12 位相机图装在 16 位容器里（值域 0..1023 / 0..4095），按有效位深换算到 0..255；
    // 未标有效位深时保持 16 位全量程 1/256 口径，不假装成 10 位。
    cv::Mat tenBit(2, 2, CV_16UC1, cv::Scalar(1023));
    ImageFrame tenFrame(tenBit);
    tenFrame.setValidBits(10);
    const QImage tenQ = OpencvUtil::imageToQImage(tenFrame);
    QCOMPARE(tenQ.format(), QImage::Format_Grayscale8);
    QCOMPARE(qGray(tenQ.pixel(1, 1)), 255);

    cv::Mat half(2, 2, CV_16UC1, cv::Scalar(512));
    ImageFrame halfFrame(half);
    halfFrame.setValidBits(10);
    const int halfGray = qGray(OpencvUtil::imageToQImage(halfFrame).pixel(0, 0));
    QVERIFY2(halfGray >= 126 && halfGray <= 130, qPrintable(QString::number(halfGray)));

    cv::Mat twelveBit(2, 2, CV_16UC1, cv::Scalar(4095));
    ImageFrame twelveFrame(twelveBit);
    twelveFrame.setValidBits(12);
    QCOMPARE(qGray(OpencvUtil::imageToQImage(twelveFrame).pixel(0, 0)), 255);

    cv::Mat twelveMid(2, 2, CV_16UC1, cv::Scalar(2048));
    ImageFrame twelveMidFrame(twelveMid);
    twelveMidFrame.setValidBits(12);
    const int twelveMidGray = qGray(OpencvUtil::imageToQImage(twelveMidFrame).pixel(0, 0));
    QVERIFY2(twelveMidGray >= 126 && twelveMidGray <= 130, qPrintable(QString::number(twelveMidGray)));

    // 未标有效位深：1023 / 256 ≈ 4（旧口径四舍五入），不按 10 位放大成 255。
    ImageFrame plain(tenBit);
    QCOMPARE(qGray(OpencvUtil::imageToQImage(plain).pixel(0, 0)), 4);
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

QTEST_MAIN(OpencvBridgeTest)
#include "opencv_bridge_test.moc"
