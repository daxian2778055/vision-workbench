// ONNX 目标检测功能测试（🥈：YOLO 输出解析 / NMS / 坐标映射 + 序列化 + 缺模型降级）
// 不依赖真实模型：解析逻辑用合成张量验证；模型缺失时节点应优雅降级。
#include <QtTest/QtTest>
#include <QObject>
#include <QVector>
#include <QJsonObject>
#include <QString>
#include <QFile>
#include <QTemporaryDir>

#include "DnnDetectNode.h"
#include "DnnNetCache.h"
#include "DataObject.h"
#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>

#include <atomic>
#include <chrono>
#include <thread>

class DnnDetectTest : public QObject
{
    Q_OBJECT
private slots:
    void testParseYoloBasic();      // 2D [N,C]：重叠框 NMS 合并 + 低置信过滤
    void testParseYoloV5Layout();   // 3D [1,N,C]（v5 布局）
    void testParseYoloV8Layout();   // 3D [1,C,N]（v8 布局，需转置）
    void testParseYoloLetterbox();  // letterbox 坐标映射（原图≠输入尺寸）
    void testSerialization();
    void testMissingModel();
    void testNetCacheSingleFlightAndClear();
    void testNetCacheCapacityAndBorrowedRetention();
    void testNetCacheKeepsBothBackendsForSamePath();
    void testNetCacheReloadsWhenModelFileChanges();
    void testNetCacheDoesNotCacheFailedLoad();
    void testClassNamesCacheReloadsOnSameMtimeSizeChange();
};

// 在 2D [N,C] 矩阵中写入一个框（C = 4 + numClasses）
static void fillBox(cv::Mat &m, int row, float cx, float cy, float w, float h,
                   float s0, float s1)
{
    float *r = m.ptr<float>(row);
    r[0] = cx; r[1] = cy; r[2] = w; r[3] = h; r[4] = s0; r[5] = s1;
}

// 验证：1 个框、类别 0、置信≈0.9、左上角 (270,270)、宽高 100
static void assertSingleBox(const QVector<DetectionBox> &boxes, double conf)
{
    QCOMPARE(boxes.size(), 1);
    QCOMPARE(boxes[0].classId, 0);
    QVERIFY2(qAbs(boxes[0].confidence - conf) < 1e-3,
             qPrintable(QString("置信应为 %1，实际 %2").arg(conf).arg(boxes[0].confidence)));
    QCOMPARE(boxes[0].x, 270.0);
    QCOMPARE(boxes[0].y, 270.0);
    QCOMPARE(boxes[0].w, 100.0);
    QCOMPARE(boxes[0].h, 100.0);
}

void DnnDetectTest::testParseYoloBasic()
{
    // 3 个框：A(0.9)/B(0.85) 完全重合、C(0.1) 低置信；期望 NMS 后仅 A
    cv::Mat m(3, 6, CV_32F);
    fillBox(m, 0, 320, 320, 100, 100, 0.9f, 0.1f);
    fillBox(m, 1, 320, 320, 100, 100, 0.85f, 0.1f);
    fillBox(m, 2, 320, 320, 100, 100, 0.1f, 0.9f);
    QVector<DetectionBox> boxes;
    QVERIFY(DnnDetectNode::parseYoloOutput(m, 640, cv::Size(640, 640), 0.25, 0.45, boxes));
    assertSingleBox(boxes, 0.9);
}

void DnnDetectTest::testParseYoloV5Layout()
{
    // v5：[1, N, C]，N=100（前 3 行写入，其余行必须为 0）
    // 全表零初始化：解析会遍历全部 100 行，未初始化行落在阈值之上就会多出一个框，
    // 这条腿就会随堆内存内容飘（本仓两次门禁读数分别读到 3／2 个框）。
    int sz[] = {1, 100, 6};
    cv::Mat out = cv::Mat::zeros(3, sz, CV_32F);
    out.at<float>(0, 0, 0) = 320; out.at<float>(0, 0, 1) = 320;
    out.at<float>(0, 0, 2) = 100; out.at<float>(0, 0, 3) = 100;
    out.at<float>(0, 0, 4) = 0.9f; out.at<float>(0, 0, 5) = 0.1f;
    out.at<float>(0, 1, 0) = 320; out.at<float>(0, 1, 1) = 320;
    out.at<float>(0, 1, 2) = 100; out.at<float>(0, 1, 3) = 100;
    out.at<float>(0, 1, 4) = 0.85f; out.at<float>(0, 1, 5) = 0.1f;
    out.at<float>(0, 2, 0) = 320; out.at<float>(0, 2, 1) = 320;
    out.at<float>(0, 2, 2) = 100; out.at<float>(0, 2, 3) = 100;
    out.at<float>(0, 2, 4) = 0.1f; out.at<float>(0, 2, 5) = 0.9f;
    QVector<DetectionBox> boxes;
    QVERIFY(DnnDetectNode::parseYoloOutput(out, 640, cv::Size(640, 640), 0.25, 0.45, boxes));
    assertSingleBox(boxes, 0.9);
}

void DnnDetectTest::testParseYoloV8Layout()
{
    // v8：[1, C, N]，C=6，N=100（仅 n=0 有效），需转置还原为 [N,C]
    int sz[] = {1, 6, 100};
    cv::Mat out(3, sz, CV_32F);
    for (int c = 0; c < 6; ++c)
        for (int n = 0; n < 100; ++n)
            out.at<float>(0, c, n) = 0.f;
    // 框 A
    out.at<float>(0, 0, 0) = 320; out.at<float>(0, 1, 0) = 320;
    out.at<float>(0, 2, 0) = 100; out.at<float>(0, 3, 0) = 100;
    out.at<float>(0, 4, 0) = 0.9f; out.at<float>(0, 5, 0) = 0.1f;
    // 框 B（重叠、低一档）
    out.at<float>(0, 0, 1) = 320; out.at<float>(0, 1, 1) = 320;
    out.at<float>(0, 2, 1) = 100; out.at<float>(0, 3, 1) = 100;
    out.at<float>(0, 4, 1) = 0.85f; out.at<float>(0, 5, 1) = 0.1f;
    // 框 C（低置信）
    out.at<float>(0, 0, 2) = 320; out.at<float>(0, 1, 2) = 320;
    out.at<float>(0, 2, 2) = 100; out.at<float>(0, 3, 2) = 100;
    out.at<float>(0, 4, 2) = 0.1f; out.at<float>(0, 5, 2) = 0.9f;
    QVector<DetectionBox> boxes;
    QVERIFY(DnnDetectNode::parseYoloOutput(out, 640, cv::Size(640, 640), 0.25, 0.45, boxes));
    assertSingleBox(boxes, 0.9);
}

void DnnDetectTest::testParseYoloLetterbox()
{
    // 原图 320x240，输入 640：scale=2，padY=80；中心 (320,320) w/h=100 应映射回 (135,95,50,50)
    cv::Mat m(1, 6, CV_32F);
    fillBox(m, 0, 320, 320, 100, 100, 0.9f, 0.1f);
    QVector<DetectionBox> boxes;
    QVERIFY(DnnDetectNode::parseYoloOutput(m, 640, cv::Size(320, 240), 0.25, 0.45, boxes));
    QCOMPARE(boxes.size(), 1);
    QCOMPARE(boxes[0].x, 135.0);
    QCOMPARE(boxes[0].y, 95.0);
    QCOMPARE(boxes[0].w, 50.0);
    QCOMPARE(boxes[0].h, 50.0);
}

void DnnDetectTest::testSerialization()
{
    DnnDetectNode n1;
    n1.init();
    n1.setParam(QStringLiteral("modelPath"), QStringLiteral("/models/yolov8.onnx"));
    n1.setParam(QStringLiteral("inputSize"), 320);
    n1.setParam(QStringLiteral("confThresh"), 0.5);
    n1.setParam(QStringLiteral("nmsThresh"), 0.3);
    QJsonObject j = n1.toJson();

    DnnDetectNode n2;
    n2.init();
    n2.fromJson(j);
    QCOMPARE(n2.getParam(QStringLiteral("modelPath")).toString(),
             QStringLiteral("/models/yolov8.onnx"));
    QCOMPARE(n2.getParam(QStringLiteral("inputSize")).toInt(), 320);
    QCOMPARE(n2.getParam(QStringLiteral("confThresh")).toDouble(), 0.5);
    QCOMPARE(n2.getParam(QStringLiteral("nmsThresh")).toDouble(), 0.3);
}

void DnnDetectTest::testMissingModel()
{
    DnnDetectNode node;
    node.init();
    node.run();   // 未设模型路径、未设输入图像 -> 应优雅降级
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(),
             "缺模型时 moduleStatus 应为 false");
    QCOMPARE(node.getParam(QStringLiteral("detCount")).toInt(), 0);
}

void DnnDetectTest::testNetCacheSingleFlightAndClear()
{
    // 同一路径并发 acquire 只加载一次、返回同一条目；clear() 不影响已借出的条目。
    std::atomic<int> loads{0};
    DnnNetCache::setInjectionHook([&loads](const QString &) {
        ++loads;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        return cv::dnn::Net();
    });
    DnnNetCache::clear();
    const QString path = QStringLiteral("C:/fake/dnn-cache-test.onnx");
    QVector<std::shared_ptr<DnnNetEntry>> entries(8);
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&entries, i, path] {
            QString error;
            entries[i] = DnnNetCache::acquire(path, false, &error);
        });
    }
    for (auto &thread : threads)
        thread.join();
    QCOMPARE(loads.load(), 1);   // 加载在 map 锁内 ⇒ 单飞
    for (int i = 1; i < 8; ++i)
        QVERIFY2(entries[i].get() == entries[0].get(), "同一路径并发应返回同一条目");
    const auto borrowed = entries[0];
    DnnNetCache::clear();
    QCOMPARE(DnnNetCache::size(), 0);
    QVERIFY(borrowed);
    QCOMPARE(borrowed->absPath, path);   // 已借出的条目仍然有效
    DnnNetCache::setInjectionHook({});
}

void DnnDetectTest::testNetCacheCapacityAndBorrowedRetention()
{
    // 8 条上限只淘汰无人使用的条目；借出期间宁可变大也不摘掉正在推理的模型。
    int loads = 0;
    DnnNetCache::setInjectionHook([&loads](const QString &) {
        ++loads;
        return cv::dnn::Net();
    });
    DnnNetCache::clear();

    QVector<std::shared_ptr<DnnNetEntry>> borrowed;
    for (int i = 0; i < 9; ++i) {
        QString error;
        auto entry = DnnNetCache::acquire(QStringLiteral("C:/fake/cap-%1.onnx").arg(i), false,
                                          &error);
        QVERIFY2(entry, qPrintable(error));
        borrowed.append(entry);
    }
    QCOMPARE(loads, 9);
    QCOMPARE(DnnNetCache::size(), 9);

    // 全部借出时再取第 10 条：没有可淘汰的条目，缓存允许暂时超过上限。
    QString error;
    auto tenth = DnnNetCache::acquire(QStringLiteral("C:/fake/cap-9.onnx"), false, &error);
    QVERIFY2(tenth, qPrintable(error));
    QCOMPARE(loads, 10);
    QCOMPARE(DnnNetCache::size(), 10);

    // 借出的 9 条仍在表内：再次 acquire 必须命中同一条目，不重新加载。
    for (int i = 0; i < 9; ++i) {
        auto again = DnnNetCache::acquire(QStringLiteral("C:/fake/cap-%1.onnx").arg(i), false,
                                         &error);
        QVERIFY(again);
        QVERIFY2(again.get() == borrowed.at(i).get(), "被借用的条目不得被淘汰");
    }
    QCOMPARE(loads, 10);

    // 全部释放后再取新条目：淘汰回落到 8 条上限。
    borrowed.clear();
    tenth.reset();
    QVERIFY(DnnNetCache::acquire(QStringLiteral("C:/fake/cap-10.onnx"), false, &error));
    QCOMPARE(DnnNetCache::size(), 8);

    DnnNetCache::setInjectionHook({});
    DnnNetCache::clear();
}

// OP-072：同路径 CPU/OpenCL 两个后端应各缓存一份（键含 backend），
// 不能按路径互相摘除——否则两节点每帧重载模型。
void DnnDetectTest::testNetCacheKeepsBothBackendsForSamePath()
{
    int loads = 0;
    DnnNetCache::setInjectionHook([&loads](const QString &) {
        ++loads;
        return cv::dnn::Net();
    });
    DnnNetCache::clear();
    const QString path = QStringLiteral("C:/fake/shared-backend.onnx");
    QString error;
    auto cpu = DnnNetCache::acquire(path, false, &error);
    QVERIFY2(cpu, qPrintable(error));
    auto ocl = DnnNetCache::acquire(path, true, &error);
    QVERIFY2(ocl, qPrintable(error));
    QVERIFY2(cpu.get() != ocl.get(), "CPU/OpenCL 后端应各缓存一条");
    QCOMPARE(DnnNetCache::size(), 2);
    QCOMPARE(loads, 2);

    auto cpuAgain = DnnNetCache::acquire(path, false, &error);
    auto oclAgain = DnnNetCache::acquire(path, true, &error);
    QVERIFY2(cpuAgain.get() == cpu.get(), "同路径同后端应命中缓存，不被另一后端摘掉");
    QVERIFY2(oclAgain.get() == ocl.get(), "同路径同后端应命中缓存，不被另一后端摘掉");
    QCOMPARE(loads, 2);
    QCOMPARE(DnnNetCache::size(), 2);

    DnnNetCache::setInjectionHook({});
    DnnNetCache::clear();
}

void DnnDetectTest::testNetCacheReloadsWhenModelFileChanges()
{
    // 现场换模型：同路径文件的时间或大小变化必须重新加载，不能静默沿用旧网络。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("model.onnx"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("v1");
    const QDateTime firstTime = QDateTime::currentDateTime().addSecs(-120);
    QVERIFY(file.setFileTime(firstTime, QFileDevice::FileModificationTime));
    file.close();

    int loads = 0;
    DnnNetCache::setInjectionHook([&loads](const QString &) {
        ++loads;
        return cv::dnn::Net();
    });
    DnnNetCache::clear();
    QString error;
    auto first = DnnNetCache::acquire(path, false, &error);
    QVERIFY2(first, qPrintable(error));
    QCOMPARE(loads, 1);
    QVERIFY(DnnNetCache::acquire(path, false, &error).get() == first.get());   // 未变：命中
    QCOMPARE(loads, 1);
    // 同一文件的非规范写法必须归一化到同一条目（键用真实落点，不是原始字符串）。
    QVERIFY(DnnNetCache::acquire(dir.filePath(QStringLiteral("./model.onnx")), false, &error)
                .get() == first.get());
    QCOMPARE(loads, 1);

    // 同大小、只改 mtime：键含 mtime，必须重新加载并摘掉旧条目。
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.setFileTime(firstTime.addSecs(60), QFileDevice::FileModificationTime));
    file.close();
    auto second = DnnNetCache::acquire(path, false, &error);
    QVERIFY2(second, qPrintable(error));
    QCOMPARE(loads, 2);
    QVERIFY(second.get() != first.get());
    QCOMPARE(DnnNetCache::size(), 1);

    // 只改大小（mtime 保持）：键含大小，同样必须重新加载。
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("v2-longer");
    QVERIFY(file.setFileTime(firstTime.addSecs(60), QFileDevice::FileModificationTime));
    file.close();
    auto third = DnnNetCache::acquire(path, false, &error);
    QVERIFY2(third, qPrintable(error));
    QCOMPARE(loads, 3);
    QVERIFY(third.get() != second.get());
    QCOMPARE(DnnNetCache::size(), 1);

    DnnNetCache::setInjectionHook({});
    DnnNetCache::clear();
}

void DnnDetectTest::testNetCacheDoesNotCacheFailedLoad()
{
    // 加载失败不得留下可命中的坏条目：否则修好模型文件后仍会一直拿到空网络。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    DnnNetCache::setInjectionHook({});
    DnnNetCache::clear();
    QString error;

    // 文件不存在。
    QVERIFY(!DnnNetCache::acquire(dir.filePath(QStringLiteral("missing.onnx")), false, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(DnnNetCache::size(), 0);

    // 文件存在但不是合法 ONNX：解析失败。
    const QString badPath = dir.filePath(QStringLiteral("bad.onnx"));
    QFile bad(badPath);
    QVERIFY(bad.open(QIODevice::WriteOnly));
    bad.write("this is not an onnx model");
    bad.close();
    QVERIFY(!DnnNetCache::acquire(badPath, false, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(DnnNetCache::size(), 0);   // 失败不缓存

    // 同一个键再取一次仍会重新尝试（不是命中坏条目）；用注入钩子证明走到了加载。
    int loads = 0;
    DnnNetCache::setInjectionHook([&loads](const QString &) {
        ++loads;
        return cv::dnn::Net();
    });
    QVERIFY(DnnNetCache::acquire(badPath, false, &error));
    QCOMPARE(loads, 1);
    DnnNetCache::setInjectionHook({});
    DnnNetCache::clear();
}

void DnnDetectTest::testClassNamesCacheReloadsOnSameMtimeSizeChange()
{
    // OP-072：classes.txt 同路径覆盖且保留 mtime 时，仅靠 mtime 的缓存会把旧类别表
    // 继续用于新模型；键含文件大小后，大小变化必须重载。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString modelPath = dir.filePath(QStringLiteral("model.onnx"));
    const QString clsPath = dir.filePath(QStringLiteral("classes.txt"));
    QFile file(clsPath);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("cat\ndog\n");
    const QDateTime firstTime = QDateTime::currentDateTime().addSecs(-120);
    QVERIFY(file.setFileTime(firstTime, QFileDevice::FileModificationTime));
    file.close();

    const QStringList expectedFirst{QStringLiteral("cat"), QStringLiteral("dog")};
    QCOMPARE(DnnDetectNode::loadClassNames(modelPath, clsPath), expectedFirst);

    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("cat\ndog\nbird\n");
    QVERIFY(file.setFileTime(firstTime, QFileDevice::FileModificationTime));
    file.close();

    const QStringList expectedSecond{QStringLiteral("cat"), QStringLiteral("dog"),
                                    QStringLiteral("bird")};
    QCOMPARE(DnnDetectNode::loadClassNames(modelPath, clsPath), expectedSecond);
}

QTEST_MAIN(DnnDetectTest)
#include "dnn_detect_test.moc"
