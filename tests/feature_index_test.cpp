#define NOMINMAX
#include <algorithm>
// 特征检索（2026-10-27）：图库持久化与"以图查图"的正确性腿。
//   ① 入库→检索，自己必排第一（排序正确性）；
//   ② 序列化往返：存进去的描述子取出来逐字节一致（持久化不失真）；
//   ③ 不同图的相似度必须低于自己（区分度）；
//   ④ 空库/无命中给出可读错误（与"识别不到内容判红"同口径）。
#include "FeatureIndex.h"
#include "AppDatabase.h"
#include "SessionManager.h"
#include "OpencvFeatureMatchNode.h"
#include "OpencvUtil.h"

#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <QTemporaryDir>
#include <QtTest/QtTest>

class FeatureIndexTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanupTestCase();
    void persistenceRoundTrip();
    void searchRanksSelfFirst();
    void emptyLibraryReportsError();
    void deleteAndClearWork();
    void thumbnailRoundTrip();
    void searchAnnotatesTop1();
    void featureMatchCanUseLibrarySample();
    void truncatedSampleIsRejected();
    void featureSampleWritesRequireEditRole();

private:
    static cv::Mat pattern(int seed, int w = 320, int h = 240);
};


cv::Mat FeatureIndexTest::pattern(int seed, int w, int h)
{
    // 用可复现的伪随机纹理：不同 seed → 不同图，同 seed → 完全相同
    cv::Mat img(h, w, CV_8UC1);
    unsigned s = unsigned(seed) * 2654435761u + 12345u;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            s = s * 1664525u + 1013904223u;
            img.at<uchar>(y, x) = uchar((s >> 16) & 0xFF);
        }
    // 再画几个几何块，保证有稳定的角点
    cv::rectangle(img, cv::Rect(30 + seed * 5, 40, 90, 60), cv::Scalar(255), 2);
    cv::circle(img, cv::Point(200, 120 + seed * 3), 45, cv::Scalar(255), 3);
    cv::line(img, cv::Point(10, 10), cv::Point(300, 200), cv::Scalar(128), 2);
    return img;
}

void FeatureIndexTest::initTestCase()
{
    static QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY2(AppDatabase::instance()->initialize(dir.filePath(QStringLiteral("test.db"))),
             "测试库初始化失败");
}

void FeatureIndexTest::cleanupTestCase()
{
    AppDatabase::instance()->initialize(QString());
}

void FeatureIndexTest::persistenceRoundTrip()
{
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), pattern(1), kps, desc));
    QVERIFY(!desc.empty());

    FeatureSample s;
    s.setFrom(QStringLiteral("alpha"), QStringLiteral("ORB"), kps, desc, QByteArray());
    QVERIFY(s.isValid());
    QVERIFY2(AppDatabase::instance()->saveFeatureSample(s), "入库失败");

    const auto lib = AppDatabase::instance()->loadFeatureSamples(QStringLiteral("ORB"));
    QVERIFY2(!lib.isEmpty(), "库里取不到样本");
    const FeatureSample &back = lib.last();
    QCOMPARE(back.name, QStringLiteral("alpha"));
    QCOMPARE(back.descRows, s.descRows);
    QCOMPARE(back.descCols, s.descCols);
    QCOMPARE(back.descType, s.descType);
    QVERIFY2(back.descriptors == s.descriptors, "描述子往返不一致");
    const QVector<cv::KeyPoint> bk = back.keyPoints();
    QCOMPARE(bk.size(), int(kps.size()));
    if (!kps.empty()) {
        QVERIFY(qAbs(bk.first().pt.x - kps[0].pt.x) < 1e-3);
        QVERIFY(qAbs(bk.first().pt.y - kps[0].pt.y) < 1e-3);
    }
}

void FeatureIndexTest::searchRanksSelfFirst()
{
    // 三张互不相同的图入库
    for (int seed = 1; seed <= 3; ++seed) {
        std::vector<cv::KeyPoint> kps;
        cv::Mat desc;
        QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), pattern(seed), kps, desc));
        FeatureSample s;
        s.setFrom(QStringLiteral("img%1").arg(seed), QStringLiteral("ORB"), kps, desc, QByteArray());
        QVERIFY(AppDatabase::instance()->saveFeatureSample(s));
    }

    QStringList errs;
    const auto hits = FeatureIndex::search(QStringLiteral("ORB"), pattern(2), 3, 0.75, &errs);
    QVERIFY2(!hits.isEmpty(), qPrintable(errs.join(QStringLiteral("；"))));
    QCOMPARE(hits.first().name, QStringLiteral("img2"));   // 自己必须第一
    QVERIFY(hits.first().score >= hits.last().score);      // 降序

    // 不同图的相似度应低于自己（区分度）
    double selfScore = 0, otherScore = 0;
    for (const auto &h : hits) {
        if (h.name == QStringLiteral("img2")) selfScore = h.score;
        if (h.name == QStringLiteral("img3")) otherScore = h.score;
    }
    QVERIFY2(selfScore > otherScore,
             qPrintable(QStringLiteral("区分度不足：自己 %1 不高于他者 %2").arg(selfScore).arg(otherScore)));
}

void FeatureIndexTest::emptyLibraryReportsError()
{
    QVERIFY(AppDatabase::instance()->clearFeatureSamples());
    QStringList errs;
    const auto hits = FeatureIndex::search(QStringLiteral("ORB"), pattern(7), 5, 0.75, &errs);
    QVERIFY2(hits.isEmpty(), "空库却有命中");
    QVERIFY2(!errs.isEmpty(), "空库必须给出可读错误");
}

void FeatureIndexTest::deleteAndClearWork()
{
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), pattern(5), kps, desc));
    FeatureSample s;
    s.setFrom(QStringLiteral("toDelete"), QStringLiteral("ORB"), kps, desc, QByteArray());
    QVERIFY(AppDatabase::instance()->saveFeatureSample(s));
    QCOMPARE(AppDatabase::instance()->loadFeatureSamples(QStringLiteral("ORB")).size(), 1);

    QVERIFY(AppDatabase::instance()->deleteFeatureSample(AppDatabase::instance()
                                                            ->loadFeatureSamples(QStringLiteral("ORB"))
                                                            .first().id));
    QVERIFY(AppDatabase::instance()->loadFeatureSamples(QStringLiteral("ORB")).isEmpty());
}

void FeatureIndexTest::thumbnailRoundTrip()
{
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), pattern(9), kps, desc));
    const QByteArray png = QByteArray::fromHex("89504e470d0a1a0a");   // PNG 头即可（不校验图像）
    FeatureSample s;
    s.setFrom(QStringLiteral("withThumb"), QStringLiteral("ORB"), kps, desc, png);
    QVERIFY(AppDatabase::instance()->saveFeatureSample(s));
    const auto lib = AppDatabase::instance()->loadFeatureSamples(QStringLiteral("ORB"));
    QVERIFY(!lib.isEmpty());
    QVERIFY2(lib.last().imagePng == png, "缩略图往返不一致");
    QVERIFY(AppDatabase::instance()->clearFeatureSamples());
}

void FeatureIndexTest::searchAnnotatesTop1()
{
    for (int seed = 11; seed <= 12; ++seed) {
        std::vector<cv::KeyPoint> kps;
        cv::Mat desc;
        QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), pattern(seed), kps, desc));
        FeatureSample s;
        s.setFrom(QStringLiteral("viz%1").arg(seed), QStringLiteral("ORB"), kps, desc, QByteArray());
        QVERIFY(AppDatabase::instance()->saveFeatureSample(s));
    }
    const cv::Mat q = pattern(11);
    cv::Mat annotated;
    QStringList errs;
    const auto hits = FeatureIndex::search(QStringLiteral("ORB"), q, 2, 0.75, &errs, &annotated);
    QVERIFY2(!hits.isEmpty(), qPrintable(errs.join(QStringLiteral("；"))));
    QVERIFY2(!annotated.empty(), "命中却没有可视化输出");
    QCOMPARE(annotated.rows, q.rows);
    QCOMPARE(annotated.cols, q.cols);
    QVERIFY(AppDatabase::instance()->clearFeatureSamples());
}

void FeatureIndexTest::featureMatchCanUseLibrarySample()
{
    // 少样本接线（2026-10-27）：特征匹配可用图库样本当参照，换型按名字切
    const cv::Mat img = pattern(21);
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), img, kps, desc));

    std::vector<uchar> png;
    QVERIFY(cv::imencode(".png", img, png));
    FeatureSample s;
    s.setFrom(QStringLiteral("variant_A"), QStringLiteral("ORB"), kps, desc,
              QByteArray(reinterpret_cast<const char *>(png.data()), int(png.size())));
    QVERIFY(AppDatabase::instance()->saveFeatureSample(s));

    OpencvFeatureMatchNode node;
    node.init();
    node.setParam(QStringLiteral("templateSource"), 1);          // 特征库样本
    node.setParam(QStringLiteral("librarySampleName"), QStringLiteral("variant_A"));
    node.setInputImage(OpencvUtil::matToImage(img));
    node.run(false);

    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             qPrintable(node.getParam(QStringLiteral("matchNote")).toString()));
    QVERIFY(node.getParam(QStringLiteral("matchNote")).toString().contains(QStringLiteral("variant_A"))
            || node.getParam(QStringLiteral("trainStatus")).toString().contains(QStringLiteral("variant_A")));

    // 名字对不上必须给可读原因
    node.setParam(QStringLiteral("librarySampleName"), QStringLiteral("no_such_sample"));
    node.run(false);
    QVERIFY2(!node.getParam(QStringLiteral("moduleStatus")).toBool(), "不存在的样本名却判了绿");
    QVERIFY2(!node.getParam(QStringLiteral("lastError")).toString().isEmpty(),
             "不存在的样本名没有给出可读原因");

    QVERIFY(AppDatabase::instance()->clearFeatureSamples());
}

void FeatureIndexTest::truncatedSampleIsRejected()
{
    // 形状校验（2026-10-27 P2-4）：半写/损坏行不得进 BFMatcher（容量不足 → 越界读）
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), pattern(31), kps, desc));
    FeatureSample s;
    s.setFrom(QStringLiteral("broken"), QStringLiteral("ORB"), kps, desc, QByteArray());
    QVERIFY(s.isValid());

    // 砍掉一半描述子：必须判无效
    FeatureSample bad = s;
    bad.descriptors = bad.descriptors.left(bad.descriptors.size() / 2);
    QVERIFY2(!bad.isValid(), "截断的描述子被判为有效");

    // 关键点数与行数不一致：必须判无效
    FeatureSample bad2 = s;
    bad2.keypoints = bad2.keypoints.left(bad2.keypoints.size() - 16);
    QVERIFY2(!bad2.isValid(), "关键点数与描述子行数不一致却判为有效");

    // 入库后 loadFeatureSamples 必须跳过坏行
    QVERIFY(AppDatabase::instance()->saveFeatureSample(s));
    QVERIFY(AppDatabase::instance()->saveFeatureSample(bad));
    const auto lib = AppDatabase::instance()->loadFeatureSamples(QStringLiteral("ORB"));
    QCOMPARE(lib.size(), 1);   // 只有好的那行
    QVERIFY(AppDatabase::instance()->clearFeatureSamples());
}

void FeatureIndexTest::featureSampleWritesRequireEditRole()
{
    // OP-083 同族：特征库落库/删除/清空是配置产物写入，已登录 Operator 必须被拒（不落库），
    // Engineer 放行；无会话（单测夹具）放行。
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    QVERIFY(FeatureIndex::extract(QStringLiteral("ORB"), pattern(9), kps, desc));
    FeatureSample s;
    s.setFrom(QStringLiteral("role-gate"), QStringLiteral("ORB"), kps, desc, QByteArray());
    QVERIFY(s.isValid());

    SessionManager *sm = SessionManager::instance();
    sm->logout();
    sm->setWritesBlocked(false);
    QVERIFY(AppDatabase::featureSampleWriteRefusalReason().isEmpty());

    sm->setWritesBlocked(true);
    QVERIFY2(!AppDatabase::featureSampleWriteRefusalReason().isEmpty(), "写闸下缺少拒绝理由");
    QVERIFY2(!AppDatabase::instance()->saveFeatureSample(s), "写闸下仍能写入特征库");
    QVERIFY2(!AppDatabase::instance()->deleteFeatureSample(1), "写闸下仍能删除特征样本");
    QVERIFY2(!AppDatabase::instance()->clearFeatureSamples(), "写闸下仍能清空特征库");
    sm->setWritesBlocked(false);

    sm->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const QString roleReason = AppDatabase::featureSampleWriteRefusalReason();
    QVERIFY2(roleReason.contains(QStringLiteral("当前角色无权修改特征库")), qPrintable(roleReason));
    QVERIFY2(!AppDatabase::instance()->saveFeatureSample(s), "Operator 不得写入特征库");
    QVERIFY2(!AppDatabase::instance()->deleteFeatureSample(1), "Operator 不得删除特征样本");
    QVERIFY2(!AppDatabase::instance()->clearFeatureSamples(), "Operator 不得清空特征库");

    sm->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(AppDatabase::featureSampleWriteRefusalReason().isEmpty());
    QVERIFY2(AppDatabase::instance()->saveFeatureSample(s), "Engineer 应可写入特征库");
    QVERIFY2(AppDatabase::instance()->clearFeatureSamples(), "Engineer 应可清空特征库");
    sm->logout();
}
QTEST_MAIN(FeatureIndexTest)
#include "feature_index_test.moc"
