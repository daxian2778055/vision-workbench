// 训练评估（2026-10-27）：evaluateFromDir 的正确性与可复现性腿。
//   ① 同 seed 两次评估结果必须一致（可复现是"训练前后对比"的前提）；
//   ② 可分小数据集上准确率应当高（证明训练+特征+评估链路通）；
//   ③ 空/单类数据集给可读错误。
#include "ClassifierTrainer.h"
#include "ImageFileIO.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <opencv2/imgcodecs.hpp>

class TrainingEvalTest : public QObject
{
    Q_OBJECT
private slots:
    void trainAndEvaluateOnSeparableData();
    void evaluateIsReproducible();
    void badDatasetReportsError();
    void augmentIsDeterministic();
    void augmentationExpandsDataset();
    void holdoutExcludesValidationFromTraining();
    void augmentationNoiseIsZeroMean();
    void evalUsesTrainedRatioNotSlider();
    void evalSplitMatchesTrainingHoldout();      // AA1
    void noHoldoutIsReportedAsInSample();        // AA1
    void metaClassNameWithSpaceRoundTrips();
    void missingMetaWarns();
    void changedDatasetWarns();
    void unchangedDatasetDoesNotWarn();
    void chinesePathErrorMessageIsUtf8();

private:
    static cv::Mat makeSample(int cls, int seed);
    static void buildDataset(const QString &root, int perClass);
    static void buildDatasetExtra(const QString &root, int extraPerClass);
};

cv::Mat TrainingEvalTest::makeSample(int cls, int seed)
{
    // 类别 0：亮背景 + 暗方块；类别 1：暗背景 + 亮圆。可分但有随机纹理。
    cv::Mat img(64, 64, CV_8UC1, cv::Scalar(cls == 0 ? 210 : 40));
    unsigned s = unsigned(seed) * 2654435761u + 7u;
    for (int y = 0; y < img.rows; ++y)
        for (int x = 0; x < img.cols; ++x) {
            s = s * 1664525u + 1013904223u;
            img.at<uchar>(y, x) = cv::saturate_cast<uchar>(
                int(img.at<uchar>(y, x)) + int((s >> 16) % 21) - 10);
        }
    if (cls == 0)
        cv::rectangle(img, cv::Rect(20, 20, 24, 24), cv::Scalar(30), -1);
    else
        cv::circle(img, cv::Point(32, 32), 16, cv::Scalar(240), -1);
    return img;
}

void TrainingEvalTest::buildDataset(const QString &root, int perClass)
{
    for (int cls = 0; cls < 2; ++cls) {
        const QString d = QDir(root).filePath(QStringLiteral("c%1").arg(cls));
        QDir().mkpath(d);
        for (int i = 0; i < perClass; ++i) {
            const cv::Mat img = makeSample(cls, i);
            cv::imwrite(QDir(d).filePath(QStringLiteral("%1.png").arg(i, 3, 10, QLatin1Char('0')))
                            .toStdString(),
                        img);
        }
    }
}

void TrainingEvalTest::trainAndEvaluateOnSeparableData()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 12);

    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    const ClsTrainer::TrainStats st = ClsTrainer::trainFromDir(
        dir.path().toStdString(), model, /*featureMode=*/0, /*hidden=*/32, /*iters=*/300);
    QVERIFY2(st.ok, qPrintable(QString::fromStdString(st.error)));

    const ClsTrainer::EvalResult ev = ClsTrainer::evaluateFromDir(
        model, dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(ev.total > 0, "验证集为空");
    // 可分数据上应当显著高于瞎猜（0.5）
    QVERIFY2(ev.accuracy >= 0.8,
             qPrintable(QStringLiteral("可分数据准确率过低：%1%").arg(ev.accuracy * 100.0, 0, 'f', 1)));
    // 混淆矩阵尺寸与类别数一致
    QCOMPARE(int(ev.confusion.size()), 2);
    QCOMPARE(int(ev.confusion[0].size()), 2);
}

void TrainingEvalTest::evaluateIsReproducible()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 10);
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    QVERIFY(ClsTrainer::trainFromDir(dir.path().toStdString(), model, 1, 16, 200).ok);

    const auto a = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 1, 0.3, 42);
    const auto b = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 1, 0.3, 42);
    QVERIFY(a.ok && b.ok);
    QCOMPARE(a.total, b.total);
    QCOMPARE(a.correct, b.correct);
    QVERIFY2(a.confusion == b.confusion, "同 seed 两次混淆矩阵不一致：评估不可复现");
}

void TrainingEvalTest::badDatasetReportsError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // 只有一个类别
    buildDataset(dir.path(), 4);
    QDir(dir.filePath(QStringLiteral("c1"))).removeRecursively();

    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    const ClsTrainer::TrainStats st = ClsTrainer::trainFromDir(dir.path().toStdString(), model, 0, 16, 100);
    QVERIFY2(!st.ok, "单类别却训练成功");
    QVERIFY2(!st.error.empty(), "单类别失败却没有可读原因");

    // 不存在的模型
    const ClsTrainer::EvalResult ev = ClsTrainer::evaluateFromDir(
        QDir(dir.path()).filePath(QStringLiteral("nope.yaml")).toStdString(),
        dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(!ev.ok, "不存在的模型却评估成功");
    QVERIFY2(!ev.error.empty(), "模型加载失败没有可读原因");
}

void TrainingEvalTest::augmentIsDeterministic()
{
    const cv::Mat src = makeSample(0, 3);
    ClsTrainer::AugmentOptions aug;
    aug.enabled = true;
    aug.factor = 3;
    aug.seed = 7;

    const cv::Mat a = ClsTrainer::augmentSample(src, 1, aug, 100);
    const cv::Mat b = ClsTrainer::augmentSample(src, 1, aug, 100);
    QVERIFY2(a.size() == b.size(), "增广尺寸不稳定");
    QVERIFY2(cv::countNonZero(a != b) == 0, "同 seed 增广结果不一致：评估可复现性会被破坏");

    const cv::Mat c = ClsTrainer::augmentSample(src, 2, aug, 100);
    // 不同变体应当有差异（否则增广没起作用）
    QVERIFY2(cv::countNonZero(a != c) > 0, "不同变体完全相同：增广没有起作用");
}

void TrainingEvalTest::augmentationExpandsDataset()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 6);   // 2 类 × 6 = 12 张

    ClsTrainer::AugmentOptions aug;
    aug.enabled = true;
    aug.factor = 3;               // 扩成 3 倍 ≈ 36
    aug.seed = 42;

    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    const ClsTrainer::TrainStats st = ClsTrainer::trainFromDir(
        dir.path().toStdString(), model, 0, 24, 250, aug);
    QVERIFY2(st.ok, qPrintable(QString::fromStdString(st.error)));
    QVERIFY2(st.samples >= 30,
             qPrintable(QStringLiteral("增广未扩样：samples=%1（应接近 36）").arg(st.samples)));

    // 增广训练后评估仍应可分
    const auto ev = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(ev.accuracy >= 0.8,
             qPrintable(QStringLiteral("增广后准确率过低：%1%").arg(ev.accuracy * 100.0, 0, 'f', 1)));
}

void TrainingEvalTest::holdoutExcludesValidationFromTraining()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 10);   // 20 张

    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    // 留出 30% → 训练只应见到 ~14 张（20 - 6）
    const ClsTrainer::TrainStats st = ClsTrainer::trainFromDir(
        dir.path().toStdString(), model, 0, 16, 150, ClsTrainer::AugmentOptions(), 0.3, 42);
    QVERIFY2(st.ok, qPrintable(QString::fromStdString(st.error)));
    QVERIFY2(st.samples <= 16,
             qPrintable(QStringLiteral("验证样本参与了训练：samples=%1（20 张留 30%% 应 ≤16）")
                            .arg(st.samples)));
}

void TrainingEvalTest::augmentationNoiseIsZeroMean()
{
    // 零均值噪声（2026-10-27 P3-1）：单边钳位会把负值压成 0，训练样本被系统性提亮
    const cv::Mat src(128, 128, CV_8UC1, cv::Scalar(128));
    ClsTrainer::AugmentOptions aug;
    aug.enabled = true;
    aug.rotateDeg = 0.0;      // 只留噪声
    aug.brightness = 0.0;
    aug.horizontalFlip = false;
    aug.noiseSigma = 10.0;
    // 多个变体取平均，抵消单次随机
    double sum = 0.0;
    const int N = 8;
    for (int k = 1; k <= N; ++k) {
        const cv::Mat a = ClsTrainer::augmentSample(src, k, aug, 1000 + k);
        sum += cv::mean(a)[0];
    }
    const double mean = sum / N;
    QVERIFY2(qAbs(mean - 128.0) < 1.5,
             qPrintable(QStringLiteral("噪声不是零均值：均值 %1（应≈128）").arg(mean, 0, 'f', 2)));
}
void TrainingEvalTest::evalUsesTrainedRatioNotSlider()
{
    // P2（2026-10-28）：评估必须用**训练时**的验证划分。用户训练用 0.3、评估前把滑块拖到 0.5，
    // 原实现会用 0.5 重新划分 → 部分训练样本被算进"留出验证集"，摘要却仍写"未参与训练"。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 10);
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();

    QVERIFY(ClsTrainer::trainFromDir(dir.path().toStdString(), model, 0, 16, 150,
                                     ClsTrainer::AugmentOptions(), 0.3, 42).ok);
    QVERIFY2(QFile::exists(QString::fromStdString(ClsTrainer::modelMetaPath(model))),
             "训练没有写出模型元数据");

    // 故意传 0.5：应被 meta 里的 0.3 覆盖
    const auto ev = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 0, 0.5, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(qAbs(ev.usedValidationRatio - 0.3) < 1e-6,
             qPrintable(QStringLiteral("评估用了外部比例 %1，应改用训练的 0.3")
                            .arg(ev.usedValidationRatio)));
}

// AA1：评估侧曾用 rng(seed+ci) 划分，训练侧用 rng(seed+ci*7919)，ci>=1 时抽中的样本不同。
// 把"训练真正留出"的那几张改成另一类的图案：正确划分应 Eval 出错，旧划分仍会拿到干净样本而判 100%。
void TrainingEvalTest::evalSplitMatchesTrainingHoldout()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 30);
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    QVERIFY(ClsTrainer::trainFromDir(dir.path().toStdString(), model, 0, 32, 300,
                                     ClsTrainer::AugmentOptions(), 0.3, 42).ok);

    const auto correct = ClsTrainer::validationSplit(30, 0.3, 42, 1);
    // 旧公式；只为构造能区分两种实现的夹具，不作为产品代码
    std::vector<size_t> order(30);
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::mt19937 oldRng(42u + 1u);
    std::shuffle(order.begin(), order.end(), oldRng);
    const std::vector<size_t> wrong(order.begin(),
                                    order.begin() + std::max<size_t>(1, size_t(30 * 0.3)));
    QVERIFY2(correct != wrong, "夹具失效：两种划分抽中同一批样本，无法区分实现");

    const QString cls1 = QDir(dir.path()).filePath(QStringLiteral("c1"));
    for (size_t idx : correct) {
        const QString f = QDir(cls1).filePath(QStringLiteral("%1.png")
                                                  .arg(int(idx), 3, 10, QLatin1Char('0')));
        cv::imwrite(f.toStdString(), makeSample(0, int(idx)));
    }

    const auto ev = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(ev.confusion[1][0] >= 7,
             qPrintable(QStringLiteral("评估没有命中训练留出的那批样本（c1 错分为 c0 仅 %1）：%2/%3")
                            .arg(ev.confusion[1][0]).arg(ev.correct).arg(ev.total)));
}

void TrainingEvalTest::noHoldoutIsReportedAsInSample()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 10);
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    // 训练节点默认 validationRatio=0（不留出）
    QVERIFY(ClsTrainer::trainFromDir(dir.path().toStdString(), model, 0, 16, 150,
                                     ClsTrainer::AugmentOptions(), 0.0, 42).ok);
    const auto ev = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(ev.inSample, "ratio=0 的训练没有留出集，评估必须标记为样本内");
    QVERIFY2(ev.warning.find("样本内") != std::string::npos,
             qPrintable(QString::fromStdString(ev.warning)));
}

void TrainingEvalTest::metaClassNameWithSpaceRoundTrips()
{
    // 类名按行读写（2026-10-28 复核）：用 >> 读会被空格截断
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    ClsTrainer::ModelMeta mt;
    mt.featureMode = 1;
    mt.validationRatio = 0.25;
    mt.seed = 7;
    mt.fileCount = 33;
    mt.classNames = {"外圈 划痕", "内圈", "class with spaces"};
    QVERIFY(ClsTrainer::saveModelMeta(model, mt));

    const ClsTrainer::ModelMeta back = ClsTrainer::loadModelMeta(model);
    QVERIFY(back.found);
    QCOMPARE(int(back.classNames.size()), 3);
    QCOMPARE(QString::fromStdString(back.classNames[0]), QStringLiteral("外圈 划痕"));
    QCOMPARE(QString::fromStdString(back.classNames[2]), QStringLiteral("class with spaces"));
    QCOMPARE(back.fileCount, 33);
}

void TrainingEvalTest::missingMetaWarns()
{
    // 旧模型没有 .meta：必须提示"比例取自界面设置"（2026-10-28 复核）
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 8);
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    QVERIFY(ClsTrainer::trainFromDir(dir.path().toStdString(), model, 0, 12, 120).ok);
    QFile::remove(QString::fromStdString(ClsTrainer::modelMetaPath(model)));   // 模拟旧模型

    const auto ev = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(!ev.warning.empty(), "缺 .meta 却没有提示");
    QVERIFY2(QString::fromStdString(ev.warning).contains(QStringLiteral("meta")),
             qPrintable(QString::fromStdString(ev.warning)));
}

void TrainingEvalTest::changedDatasetWarns()
{
    // 数据集规模变化：留出集不再等同训练时的留出集，必须说清（2026-10-28 复核）
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 8);   // 16 张
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    QVERIFY(ClsTrainer::trainFromDir(dir.path().toStdString(), model, 0, 12, 120,
                                     ClsTrainer::AugmentOptions(), 0.3, 42).ok);
    // 再补一批图（每类 +8 → 32 张）
    buildDatasetExtra(dir.path(), 8);

    const auto ev = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(!ev.warning.empty(), "数据集变化却没有提示");
    // 正向腿也要钉内容：否则"任何 warning"都能过（含误报）
    QVERIFY2(QString::fromStdString(ev.warning).contains(QStringLiteral("规模")),
             qPrintable(QString::fromStdString(ev.warning)));
}

void TrainingEvalTest::buildDatasetExtra(const QString &root, int extraPerClass)
{
    for (int cls = 0; cls < 2; ++cls) {
        const QString d = QDir(root).filePath(QStringLiteral("c%1").arg(cls));
        for (int i = 0; i < extraPerClass; ++i) {
            const cv::Mat img = makeSample(cls, 100 + i);
            cv::imwrite(QDir(d).filePath(QStringLiteral("x%1.png").arg(i, 3, 10, QLatin1Char('0')))
                            .toStdString(),
                        img);
        }
    }
}

void TrainingEvalTest::unchangedDatasetDoesNotWarn()
{
    // 负对照（2026-10-28 P2）：数据一个字没动时**不得**报"数据集规模不同"。
    // 原实现训练侧存 feats.size()（扣留出+含增广）、评估侧反推 total/ratio，口径不同，
    // 20 张/0.3 就会报"训练 14，本次约 20"——现在两边都数候选文件数。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    buildDataset(dir.path(), 10);   // 20 张
    const std::string model = QDir(dir.path()).filePath(QStringLiteral("m.yaml")).toStdString();
    QVERIFY(ClsTrainer::trainFromDir(dir.path().toStdString(), model, 0, 12, 120,
                                     ClsTrainer::AugmentOptions(), 0.3, 42).ok);

    const auto ev = ClsTrainer::evaluateFromDir(model, dir.path().toStdString(), 0, 0.3, 42);
    QVERIFY2(ev.ok, qPrintable(QString::fromStdString(ev.error)));
    QVERIFY2(ev.warning.empty(),
             qPrintable(QStringLiteral("数据集未改动却告警：%1")
                            .arg(QString::fromStdString(ev.warning))));
}

void TrainingEvalTest::chinesePathErrorMessageIsUtf8()
{
    // 错误文案里的中文路径/类名必须可读：ClsTrainer 的路径与类名是本地代码页窄字符串，
    // 拼进 UTF-8 字面量后调用方按 UTF-8 解码，混用会让中文变成替换符。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString missingDir = dir.filePath(QStringLiteral("产品甲/不存在"));
    const ClsTrainer::TrainStats st = ClsTrainer::trainFromDir(
        missingDir.toLocal8Bit().toStdString(),
        dir.filePath(QStringLiteral("模型.yaml")).toLocal8Bit().toStdString(), 0, 16, 100);
    QVERIFY(!st.ok);
    const QString trainError = QString::fromStdString(st.error);
    QVERIFY2(trainError.contains(missingDir), qPrintable(trainError));

    // 类别名不一致：模型类别与评估目录类别都要可读
    const QString datasetA = dir.filePath(QStringLiteral("数据集甲"));
    const QString datasetB = dir.filePath(QStringLiteral("数据集乙"));
    // 首类同名（ASCII 开头排在最前），第二类不同：报错应同时带出两个中文类名
    const QStringList classesA{QStringLiteral("A类"), QStringLiteral("合格")};
    const QStringList classesB{QStringLiteral("A类"), QStringLiteral("污点")};
    const auto writeDataset = [](const QString &root, const QStringList &classes) {
        for (int c = 0; c < classes.size(); ++c) {
            const QDir d(root + QLatin1Char('/') + classes.at(c));
            if (!QDir().mkpath(d.path()))
                return false;
            for (int i = 0; i < 4; ++i) {
                const QString file = d.filePath(QStringLiteral("样本%1.png").arg(i));
                if (!ImageFileIO::write(file, makeSample(c, i)))
                    return false;
            }
        }
        return true;
    };
    QVERIFY(writeDataset(datasetA, classesA));
    QVERIFY(writeDataset(datasetB, classesB));
    const QString model = dir.filePath(QStringLiteral("模型.yaml"));
    const ClsTrainer::TrainStats trained = ClsTrainer::trainFromDir(
        datasetA.toLocal8Bit().toStdString(), model.toLocal8Bit().toStdString(), 0, 16, 100);
    QVERIFY2(trained.ok, qPrintable(QString::fromStdString(trained.error)));
    const ClsTrainer::EvalResult ev = ClsTrainer::evaluateFromDir(
        model.toLocal8Bit().toStdString(), datasetB.toLocal8Bit().toStdString(), 0, 0.3, 42);
    QVERIFY(!ev.ok);
    const QString evalError = QString::fromStdString(ev.error);
    QVERIFY2(evalError.contains(QStringLiteral("合格")) && evalError.contains(QStringLiteral("污点")),
             qPrintable(evalError));
}

QTEST_MAIN(TrainingEvalTest)
#include "training_eval_test.moc"
