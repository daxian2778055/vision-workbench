// WS-17：输出图像渲染图保存与存图间隔（渲染内容与界面一致；写盘走 WS-19 队列）。
#include <QtTest>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

#include <opencv2/imgcodecs.hpp>

#include "DataObject.h"
#include "FlowScene.h"
#include "HalconNode.h"
#include "ImageSaveQueue.h"
#include "NodeOverlayCollector.h"
#include "OpencvUtil.h"
#include "OutputImageNode.h"
#include "OverlayRenderer.h"

namespace {

/// 测试用上游节点：输出一张图 + 一条「line」测量结果（界面会在图上画绿色叠加线）。
class OverlaySourceNode final : public HalconNode
{
public:
    void init() override
    {
        HalconNode::init();
        addOutputPort(QStringLiteral("测量结果"), PortDataType::Measure);
        registerParams({ makeBoolParam(QStringLiteral("resShowImage"), true,
                                       QStringLiteral("显示结果图像")) });
    }
    bool requiresInputImage() const override { return false; }
    void run(bool = true) override
    {
        m_outputImage = OpencvUtil::matToImage(currentMat);
        MeasureResult res;
        res.type = QStringLiteral("line");
        res.valid = true;
        res.point1 = QPointF(4, 10);
        res.point2 = QPointF(40, 10);
        auto resObj = QSharedPointer<DataObject>::create();
        resObj->setMeasureResult(res);
        setOutputData(1, resObj);
    }
    cv::Mat currentMat;
};

QSharedPointer<DataObject> makeImageObject(const cv::Mat &mat)
{
    auto obj = QSharedPointer<DataObject>::create();
    obj->setImage(OpencvUtil::matToImage(mat));
    return obj;
}

bool hasGreenOverlay(const cv::Mat &bgr)
{
    for (int y = 6; y <= 14 && y < bgr.rows; ++y) {
        for (int x = 6; x <= 38 && x < bgr.cols; ++x) {
            const cv::Vec3b px = bgr.at<cv::Vec3b>(y, x);
            if (px[1] > 180 && px[0] < 90 && px[2] < 90)
                return true;
        }
    }
    return false;
}

} // namespace

class OutputImageRenderTest : public QObject
{
    Q_OBJECT

private slots:
    void renderedSaveDrawsOverlayLikeUi();
    void renderedSaveOffSavesRawImage();
    void saveIntervalCachesFramesAndSavesOnTrigger();
    void saveIntervalClampedAndIgnoredWithoutTrigger();
    void saveIntervalCachesRenderedFrames();
    void asyncQueueSavesCachedFrames();
    void fromJsonClearsCachedFrames();
};

void OutputImageRenderTest::renderedSaveDrawsOverlayLikeUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    FlowScene scene;
    auto *source = new OverlaySourceNode;
    source->setModuleId(1);
    source->setName(QStringLiteral("图像源"));
    source->init();
    scene.adoptNode(source, QPointF(0, 0));

    auto *output = new OutputImageNode;
    output->setModuleId(2);
    output->setName(QStringLiteral("输出图像"));
    output->init();
    output->setParam(QStringLiteral("saveDir"), tmp.path());
    output->setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    output->setParam(QStringLiteral("format"), 0);
    output->setParam(QStringLiteral("overwrite"), false);
    output->setParam(QStringLiteral("syncSave"), true);
    output->setParam(QStringLiteral("saveRendered"), true);
    scene.adoptNode(output, QPointF(200, 0));
    QVERIFY2(scene.createConnection(source->outputPorts().first(), output->inputPorts().first(), true),
             "无法连接图像源与输出图像节点");

    source->currentMat = cv::Mat(40, 60, CV_8UC3, cv::Scalar(20, 30, 40));
    QVERIFY2(source->execute(), qPrintable(source->getParam(QStringLiteral("lastError")).toString()));
    const ConstDataObjectPtr sourceOut = source->getOutputData(0);
    QVERIFY(sourceOut);
    QVERIFY(!sourceOut->measureResults().isEmpty());

    output->setInputData(0, sourceOut);
    QVERIFY2(output->execute(), qPrintable(output->getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(output->getParam(QStringLiteral("moduleStatus")).toBool());
    const QString saved = output->getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(QFileInfo::exists(saved), qPrintable(saved));

    const cv::Mat back = cv::imread(saved.toStdString(), cv::IMREAD_COLOR);
    QVERIFY2(!back.empty(), "写出的渲染图读不回来");
    QCOMPARE(back.size(), cv::Size(60, 40));
    QCOMPARE(back.channels(), 3);

    // 渲染图 = 原图 + 上游节点结果图元（与界面同一份收集 + 同一份绘制）
    const QVector<OverlayShape> shapes =
        collectNodeOverlay(source, source->commonResultFields(source->lastElapsedMs()));
    QVERIFY(!shapes.isEmpty());
    const ImageFrame expected = OverlayRenderer::renderFrame(sourceOut->getImage(), shapes);
    QVERIFY(expected.IsInitialized());
    QCOMPARE(cv::norm(back, expected.mat(), cv::NORM_INF), 0.0);
    // 叠加图元真的画上去了：与原图不同，且线上有绿色像素
    QVERIFY(cv::norm(back, source->currentMat, cv::NORM_INF) > 0.0);
    QVERIFY2(hasGreenOverlay(back), "渲染图上没有找到结果叠加线");

    // 输出给下游的仍是原图（渲染只作用于存盘）
    const ConstDataObjectPtr outData = output->getOutputData(0);
    QVERIFY(outData);
    QCOMPARE(cv::norm(outData->getImage().mat(), source->currentMat, cv::NORM_INF), 0.0);
}

void OutputImageRenderTest::renderedSaveOffSavesRawImage()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    FlowScene scene;
    auto *source = new OverlaySourceNode;
    source->setModuleId(1);
    source->setName(QStringLiteral("图像源"));
    source->init();
    scene.adoptNode(source, QPointF(0, 0));

    auto *output = new OutputImageNode;
    output->setModuleId(2);
    output->setName(QStringLiteral("输出图像"));
    output->init();
    output->setParam(QStringLiteral("saveDir"), tmp.path());
    output->setParam(QStringLiteral("namePattern"), QStringLiteral("raw"));
    output->setParam(QStringLiteral("format"), 0);
    output->setParam(QStringLiteral("syncSave"), true);
    scene.adoptNode(output, QPointF(200, 0));
    QVERIFY(scene.createConnection(source->outputPorts().first(), output->inputPorts().first(), true));

    source->currentMat = cv::Mat(40, 60, CV_8UC3, cv::Scalar(20, 30, 40));
    QVERIFY(source->execute());
    output->setInputData(0, source->getOutputData(0));
    QVERIFY2(output->execute(), qPrintable(output->getParam(QStringLiteral("lastError")).toString()));
    const QString saved = output->getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(QFileInfo::exists(saved), qPrintable(saved));
    const cv::Mat back = cv::imread(saved.toStdString(), cv::IMREAD_COLOR);
    QVERIFY(!back.empty());
    QCOMPARE(cv::norm(back, source->currentMat, cv::NORM_INF), 0.0);
    QVERIFY(!hasGreenOverlay(back));
}

void OutputImageRenderTest::saveIntervalCachesFramesAndSavesOnTrigger()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("burst"));
    node.setParam(QStringLiteral("format"), 0);
    node.setParam(QStringLiteral("overwrite"), false);
    node.setParam(QStringLiteral("syncSave"), true);
    node.setParam(QStringLiteral("triggerSave"), true);
    node.setParam(QStringLiteral("saveCondition"), 1);   // OK时保存
    node.setParam(QStringLiteral("saveInterval"), 3);

    const auto feed = [&node](int value, const QString &verdict) {
        node.setParam(QStringLiteral("triggerVar"), verdict);
        node.setInputData(0, makeImageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(value, 0, 0))));
        return node.execute();
    };
    const auto files = [&tmp]() {
        return QDir(QDir(tmp.path()).filePath(QStringLiteral("OK")))
            .entryList(QDir::Files, QDir::Name);
    };

    // 前 3 帧 NG：只缓存不存盘
    for (int i = 1; i <= 3; ++i) {
        QVERIFY2(feed(i * 10, QStringLiteral("NG")),
                 qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QVERIFY(node.getParam(QStringLiteral("moduleStatus")).toBool());
        QVERIFY(files().isEmpty());
    }
    QVERIFY2(node.getParam(QStringLiteral("saveNote")).toString().contains(QStringLiteral("3")),
             qPrintable(node.getParam(QStringLiteral("saveNote")).toString()));

    // 第 4 帧 OK：缓存里最近 3 帧（2、3、4）一起存盘并清空缓存
    QVERIFY2(feed(40, QStringLiteral("OK")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QCOMPARE(files(), QStringList({ QStringLiteral("burst_OK_001.png"), QStringLiteral("burst_OK_002.png"),
                                    QStringLiteral("burst_OK_003.png") }));
    QCOMPARE(QFileInfo(node.getParam(QStringLiteral("lastSavedPath")).toString()).fileName(),
             QStringLiteral("burst_OK_003.png"));
    const int expectedValues[] = { 20, 30, 40 };
    for (int i = 0; i < 3; ++i) {
        const cv::Mat back = cv::imread(QDir(QDir(tmp.path()).filePath(QStringLiteral("OK")))
                                            .filePath(files().at(i)).toStdString(),
                                        cv::IMREAD_COLOR);
        QVERIFY(!back.empty());
        QCOMPARE(int(back.at<cv::Vec3b>(0, 0)[0]), expectedValues[i]);
    }

    // 缓存已清空：第 5 帧 OK 只存当前帧
    QVERIFY2(feed(50, QStringLiteral("OK")),
             qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QCOMPARE(files().size(), 4);
    const cv::Mat fifth = cv::imread(QDir(QDir(tmp.path()).filePath(QStringLiteral("OK")))
                                         .filePath(QStringLiteral("burst_OK_004.png")).toStdString(),
                                     cv::IMREAD_COLOR);
    QVERIFY(!fifth.empty());
    QCOMPARE(int(fifth.at<cv::Vec3b>(0, 0)[0]), 50);
}

void OutputImageRenderTest::saveIntervalClampedAndIgnoredWithoutTrigger()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveInterval"), 99);
    QCOMPARE(node.getParam(QStringLiteral("saveInterval")).toInt(), 10);
    node.setParam(QStringLiteral("saveInterval"), 0);
    QCOMPARE(node.getParam(QStringLiteral("saveInterval")).toInt(), 1);

    // 触发保存关闭：存图间隔不生效，每帧立即存盘
    node.setParam(QStringLiteral("saveInterval"), 3);
    node.setParam(QStringLiteral("triggerSave"), false);
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("every"));
    node.setParam(QStringLiteral("format"), 0);
    node.setParam(QStringLiteral("syncSave"), true);
    for (int i = 1; i <= 2; ++i) {
        node.setInputData(0, makeImageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(i * 10, 0, 0))));
        QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
        QCOMPARE(QDir(tmp.path()).entryList(QDir::Files).size(), i);
    }
}

void OutputImageRenderTest::saveIntervalCachesRenderedFrames()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    FlowScene scene;
    auto *source = new OverlaySourceNode;
    source->setModuleId(1);
    source->setName(QStringLiteral("图像源"));
    source->init();
    scene.adoptNode(source, QPointF(0, 0));

    auto *output = new OutputImageNode;
    output->setModuleId(2);
    output->setName(QStringLiteral("输出图像"));
    output->init();
    output->setParam(QStringLiteral("saveDir"), tmp.path());
    output->setParam(QStringLiteral("namePattern"), QStringLiteral("rendered"));
    output->setParam(QStringLiteral("format"), 0);
    output->setParam(QStringLiteral("syncSave"), true);
    output->setParam(QStringLiteral("saveRendered"), true);
    output->setParam(QStringLiteral("triggerSave"), true);
    output->setParam(QStringLiteral("saveCondition"), 1);   // OK时保存
    output->setParam(QStringLiteral("saveInterval"), 2);
    scene.adoptNode(output, QPointF(200, 0));
    QVERIFY(scene.createConnection(source->outputPorts().first(), output->inputPorts().first(), true));

    source->currentMat = cv::Mat(40, 60, CV_8UC3, cv::Scalar(20, 30, 40));
    QVERIFY(source->execute());
    const ConstDataObjectPtr sourceOut = source->getOutputData(0);
    QVERIFY(sourceOut);

    output->setInputData(0, sourceOut);
    output->setParam(QStringLiteral("triggerVar"), QStringLiteral("NG"));
    QVERIFY2(output->execute(), qPrintable(output->getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(QDir(tmp.path()).entryList(QDir::Files).isEmpty());

    output->setInputData(0, sourceOut);
    output->setParam(QStringLiteral("triggerVar"), QStringLiteral("OK"));
    QVERIFY2(output->execute(), qPrintable(output->getParam(QStringLiteral("lastError")).toString()));
    const QDir okDir(QDir(tmp.path()).filePath(QStringLiteral("OK")));
    const QStringList files = okDir.entryList(QDir::Files, QDir::Name);
    QCOMPARE(files, QStringList({ QStringLiteral("rendered_OK_001.png"), QStringLiteral("rendered_OK_002.png") }));
    for (const QString &name : files) {
        const cv::Mat back = cv::imread(okDir.filePath(name).toStdString(), cv::IMREAD_COLOR);
        QVERIFY(!back.empty());
        QVERIFY2(hasGreenOverlay(back), qPrintable(name));
    }
}

void OutputImageRenderTest::asyncQueueSavesCachedFrames()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("queued"));
    node.setParam(QStringLiteral("format"), 0);
    node.setParam(QStringLiteral("syncSave"), false);
    node.setParam(QStringLiteral("triggerSave"), true);
    node.setParam(QStringLiteral("saveCondition"), 1);   // OK时保存
    node.setParam(QStringLiteral("saveInterval"), 2);

    node.setParam(QStringLiteral("triggerVar"), QStringLiteral("NG"));
    node.setInputData(0, makeImageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(10, 0, 0))));
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(QDir(tmp.path()).entryList(QDir::Files).isEmpty());

    node.setParam(QStringLiteral("triggerVar"), QStringLiteral("OK"));
    node.setInputData(0, makeImageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(20, 0, 0))));
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY2(node.getParam(QStringLiteral("saveNote")).toString().contains(QStringLiteral("队列")),
             qPrintable(node.getParam(QStringLiteral("saveNote")).toString()));
    QCOMPARE(ImageSaveQueue::instance()->flush(5000), 0);
    QCOMPARE(QDir(QDir(tmp.path()).filePath(QStringLiteral("OK"))).entryList(QDir::Files, QDir::Name),
             QStringList({ QStringLiteral("queued_OK_001.png"), QStringLiteral("queued_OK_002.png") }));
}

void OutputImageRenderTest::fromJsonClearsCachedFrames()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("reset"));
    node.setParam(QStringLiteral("format"), 0);
    node.setParam(QStringLiteral("syncSave"), true);
    node.setParam(QStringLiteral("triggerSave"), true);
    node.setParam(QStringLiteral("saveCondition"), 1);   // OK时保存
    node.setParam(QStringLiteral("saveInterval"), 3);

    for (int i = 1; i <= 2; ++i) {
        node.setParam(QStringLiteral("triggerVar"), QStringLiteral("NG"));
        node.setInputData(0, makeImageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(i * 10, 0, 0))));
        QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    }
    QVERIFY(QDir(tmp.path()).entryList(QDir::Files).isEmpty());

    // 重新载入方案（fromJson）后缓存清空：下一次触发只存当前帧
    node.fromJson(node.toJson());
    node.setParam(QStringLiteral("triggerVar"), QStringLiteral("OK"));
    node.setInputData(0, makeImageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(30, 0, 0))));
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QCOMPARE(QDir(QDir(tmp.path()).filePath(QStringLiteral("OK"))).entryList(QDir::Files, QDir::Name),
             QStringList({ QStringLiteral("reset_OK_001.png") }));
}

QTEST_MAIN(OutputImageRenderTest)
#include "output_image_render_test.moc"
