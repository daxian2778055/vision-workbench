// 采集策略·大文件存图（VM 4.4 手册 11.5）：批量写盘 / 读取 / 解包
#include <QtTest/QtTest>
#include <QTemporaryDir>
#include <QDateTime>
#include <QDataStream>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QScopeGuard>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

#include "LargeFileImageStore.h"
#include "SessionManager.h"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/core.hpp>

class LargeFileStoreTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanupTestCase();
    void batchWritesWhenFull();
    void disabledAppendReportsReason();
    void settingsRejectsEnabledWithoutDirectory();
    void extractProducesPngFiles();
    void settingsClampBatchSize();
    void flushReportsThreeStates();          // P10：无数据/写成功/写失败必须可区分
    void readBatchRejectsOversizedEntry();   // P10：坏文件声明超大长度不得触发巨量分配
    void appendRejectsOversizedEntry();      // P10：写侧单张超上限必须拒写，与读侧同限
    void settingsDisableFlushesPending();    // OP-081：关闭开关前先落盘未满批次
    void extractFailurePreservesExistingFile(); // OP-081：解包写出占用失败不改写原有 PNG
    void failedBatchBoundsPendingUntilRecovered(); // OP-072：持续落盘失败时待写批次内存有界
    void batchFileSkipsExistingNameCollision();    // OP-072：同秒同名批次已存在时跳过占用序号
    void batchFileRetriesWhenTargetAppearsBeforeRename(); // OP-072：改名瞬间被并发占名时换序号重试
    void settingsRefusedWhenWritesBlocked();      // OP-083：写闸下不得改采集落盘配置
    void append5mpDoesNotCompressOnCallerThread(); // OP-071/072：采集侧只写原始像素

private:
    LargeFileImageStore::Settings m_original;
};

void LargeFileStoreTest::initTestCase()
{
    m_original = LargeFileImageStore::instance()->settings();
}

void LargeFileStoreTest::cleanupTestCase()
{
    LargeFileImageStore::instance()->flush();
    QString why;
    LargeFileImageStore::instance()->setSettings(m_original, &why);
}

void LargeFileStoreTest::batchWritesWhenFull()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();

    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 2;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    QCOMPARE(store->pendingCount(), 0);

    cv::Mat img1(10, 20, CV_8UC1, cv::Scalar(10));
    cv::Mat img2(30, 40, CV_8UC1, cv::Scalar(20));
    cv::Mat img3(50, 60, CV_8UC1, cv::Scalar(30));

    QString batch;
    QVERIFY2(store->append(img1, QStringLiteral("m1"), &batch, &error), qPrintable(error));
    QVERIFY2(batch.isEmpty(), "未满一批时不应落盘");
    QCOMPARE(store->pendingCount(), 1);

    QVERIFY2(store->append(img2, QStringLiteral("m2"), &batch, &error), qPrintable(error));
    QVERIFY2(!batch.isEmpty(), "攒满 batchSize 应立即落盘");
    QVERIFY2(QFile::exists(batch), "批次文件应存在");
    QCOMPARE(store->pendingCount(), 0);

    QVERIFY2(store->append(img3, QStringLiteral("m3"), nullptr, &error), qPrintable(error));
    QCOMPARE(store->pendingCount(), 1);
    QCOMPARE(store->flush(), LargeFileImageStore::FlushResult::Written);
    QCOMPARE(store->pendingCount(), 0);

    const QStringList dats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files,
                                                         QDir::Name);
    QCOMPARE(dats.size(), 2);

    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(QDir(dir.path()).filePath(dats.first()),
                                            &entries, &error),
             qPrintable(error));
    QCOMPARE(entries.size(), 2);
    QCOMPARE(entries[0].name, QStringLiteral("m1"));
    QCOMPARE(entries[1].name, QStringLiteral("m2"));

    QCOMPARE(entries[0].image.cols, img1.cols);
    QCOMPARE(entries[0].image.rows, img1.rows);
    QCOMPARE(entries[0].image.type(), img1.type());
    QCOMPARE(cv::norm(entries[0].image, img1, cv::NORM_INF), 0.0);

    // 关闭开关，避免污染同进程后续用例
    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

void LargeFileStoreTest::disabledAppendReportsReason()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    LargeFileImageStore::Settings s;
    s.enabled = false;
    s.directory = dir.path();
    s.batchSize = 2;
    QVERIFY(store->setSettings(s));

    cv::Mat img(8, 8, CV_8UC1, cv::Scalar(7));
    QString error;
    QVERIFY2(!store->append(img, QStringLiteral("m"), nullptr, &error),
             "未启用时 append 应失败");
    QVERIFY2(!error.isEmpty(), "失败必须给出原因");
}

void LargeFileStoreTest::settingsRejectsEnabledWithoutDirectory()
{
    auto *store = LargeFileImageStore::instance();
    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = QStringLiteral("   ");
    s.batchSize = 5;
    QString error;
    QVERIFY2(!store->setSettings(s, &error), "启用但未设置路径应被拒绝");
    QVERIFY2(!error.isEmpty(), "拒绝必须给出原因");
}

void LargeFileStoreTest::extractProducesPngFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 1;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));

    cv::Mat img(12, 16, CV_8UC1, cv::Scalar(99));
    QString batch;
    QVERIFY2(store->append(img, QStringLiteral("out1"), &batch, &error), qPrintable(error));
    QVERIFY(QFile::exists(batch));

    const QString outDir = dir.filePath(QStringLiteral("extract"));
    QCOMPARE(LargeFileImageStore::extractBatch(batch, outDir, &error), 1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY2(QFile::exists(QDir(outDir).filePath(QStringLiteral("0001_out1.png"))),
             "解包文件名应为 序号_名称.png");

    s.enabled = false;
    QVERIFY(store->setSettings(s));
}

void LargeFileStoreTest::settingsClampBatchSize()
{
    auto *store = LargeFileImageStore::instance();
    LargeFileImageStore::Settings s;
    s.enabled = false;
    s.directory = QString();
    s.batchSize = 0;   // 非法值：应被夹到 1
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    QCOMPARE(store->settings().batchSize, 1);
}

void LargeFileStoreTest::flushReportsThreeStates()
{
    auto *store = LargeFileImageStore::instance();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    LargeFileImageStore::Settings s = store->settings();
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 10;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    store->flush();   // 清掉前面用例可能留下的待写

    // ① 无待写
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::NothingToFlush);
    QVERIFY(error.isEmpty());

    // ② 有数据 → 写成功
    cv::Mat img(8, 8, CV_8UC3, cv::Scalar(1, 2, 3));
    QVERIFY(store->append(img, QStringLiteral("t"), nullptr, &error));
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QVERIFY(error.isEmpty());

    // ③ 写失败：把目录改成不存在且不可创建的路径，再塞一张图
    LargeFileImageStore::Settings bad = s;
    bad.directory = dir.path() + QStringLiteral("/nonexistent_root/x");
    // setSettings 在无待写时允许设置无效目录（只在启用且为空时拒绝），flush 时 mkpath 可能成功；
    // 用"路径指向一个已存在的文件"来确保 mkpath 失败。
    const QString blocker = dir.path() + QStringLiteral("/blocker");
    QFile bf(blocker);
    QVERIFY(bf.open(QIODevice::WriteOnly));
    bf.close();
    bad.directory = blocker + QStringLiteral("/sub");
    QVERIFY2(store->setSettings(bad, &error), qPrintable(error));
    QVERIFY(store->append(img, QStringLiteral("t2"), nullptr, &error));
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Failed);
    QVERIFY2(!error.isEmpty(), "写失败必须给出原因");

    store->setSettings(m_original, &error);
}

void LargeFileStoreTest::readBatchRejectsOversizedEntry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString bad = dir.path() + QStringLiteral("/bad.dat");
    // 合法 v2 文件头 + 1 条 + 名称长度 0 + 超大 rows/cols/type，但文件里没有像素数据
    QFile f(bad);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QDataStream out(&f);
    out.setByteOrder(QDataStream::LittleEndian);
    const char magic[8] = {'V','F','P','I','M','G','0','2'};
    out.writeRawData(magic, 8);
    out << quint32(1);
    out << QByteArray();   // 名称（长度前缀 0）
    out << qint32(0x7FFFFFFF) << qint32(0x7FFFFFFF) << qint32(CV_8UC1);
    f.close();

    QVector<LargeImageEntry> entries;
    QString error;
    // P10：必须在分配前拒绝，而不是尝试分配 2GB
    QVERIFY2(!LargeFileImageStore::readBatch(bad, &entries, &error), qPrintable(error));
    QVERIFY2(!error.isEmpty(), "坏文件必须给出原因");
    QVERIFY(entries.isEmpty());
}

void LargeFileStoreTest::appendRejectsOversizedEntry()
{
    // P10 修复的行为腿：读侧单条上限 64MB，写侧此前只受 256MB 总预算——一张合法的大 PNG
    // 可写进批次却随后解不开。现两侧共用同一上限，超限即拒写并给原因。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 100;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));

    // 随机 3 通道 5000x5000 ≈ 75MB，PNG 几乎不能压缩，稳定超过 64MB 单条上限
    cv::Mat big(5000, 5000, CV_8UC3);
    cv::randu(big, cv::Scalar::all(0), cv::Scalar::all(255));
    QString why;
    QVERIFY2(!store->append(big, QStringLiteral("big"), nullptr, &why),
             "单张超上限必须拒写（否则写出的批次自己读不回）");
    QVERIFY2(why.contains(QStringLiteral("上限")), qPrintable(why));
    QCOMPARE(store->pendingCount(), 0);

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

void LargeFileStoreTest::settingsDisableFlushesPending()
{
    // OP-081：关闭大文件存图开关前必须把未满批次落盘；此前只判目录变化与批量上限，
    // 关闭开关后待写图滞留在内存，退出即丢。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    store->flush();
    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 10;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    cv::Mat img(16, 16, CV_8UC1, cv::Scalar(42));
    QVERIFY2(store->append(img, QStringLiteral("pending"), nullptr, &error), qPrintable(error));
    QCOMPARE(store->pendingCount(), 1);

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    QCOMPARE(store->pendingCount(), 0);
    const QStringList dats = QDir(dir.path()).entryList({ QStringLiteral("*.dat") }, QDir::Files);
    QCOMPARE(dats.size(), 1);
    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(QDir(dir.path()).filePath(dats.first()), &entries, &error),
             qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].name, QStringLiteral("pending"));

    cv::Mat blocked(8, 8, CV_8UC1, cv::Scalar(1));
    QVERIFY2(!store->append(blocked, QStringLiteral("x"), nullptr, &error),
             "关闭开关后仍能继续追加");
}

void LargeFileStoreTest::extractFailurePreservesExistingFile()
{
    // OP-081：解包写出改 QSaveFile 原子写；既有 PNG 被占用时写入失败不得假报成功或截断原图。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 1;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    cv::Mat img(12, 12, CV_8UC1, cv::Scalar(77));
    QString batch;
    QVERIFY2(store->append(img, QStringLiteral("out1"), &batch, &error), qPrintable(error));
    const QString outDir = dir.filePath(QStringLiteral("extract"));
    QCOMPARE(LargeFileImageStore::extractBatch(batch, outDir, &error), 1);
    const QString png = QDir(outDir).filePath(QStringLiteral("0001_out1.png"));
    QByteArray before;
    {
        QFile f(png);
        QVERIFY(f.open(QIODevice::ReadOnly));
        before = f.readAll();
        QVERIFY(!before.isEmpty());
    }

#ifdef Q_OS_WIN
    HANDLE lock = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(png).utf16()),
                              GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法锁定已解包 PNG 注入写出失败");
    error.clear();
    const int whileLocked = LargeFileImageStore::extractBatch(batch, outDir, &error);
    CloseHandle(lock);
    QVERIFY2(whileLocked == 0, "既有 PNG 被占用时解包仍报成功");
    QVERIFY(!error.isEmpty());
    {
        QFile f(png);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), before);
    }
#endif

    error.clear();
    QCOMPARE(LargeFileImageStore::extractBatch(batch, outDir, &error), 1);
    QVERIFY(error.isEmpty());
    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

void LargeFileStoreTest::failedBatchBoundsPendingUntilRecovered()
{
    // OP-072：上次落盘失败后旧批次保留重试；待写批次已满/超预算却持续写失败时，
    // 必须拒绝接收新图，不能每来一张就继续堆在内存里。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    store->flush();

    // 目录路径中间是普通文件，mkpath 必定失败，稳定注入落盘失败。
    const QString blocker = dir.filePath(QStringLiteral("blocker"));
    QFile blockerFile(blocker);
    QVERIFY(blockerFile.open(QIODevice::WriteOnly));
    blockerFile.close();
    const QString badDir = blocker + QStringLiteral("/sub");

    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = badDir;
    s.batchSize = 2;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));

    cv::Mat img1(8, 8, CV_8UC1, cv::Scalar(11));
    cv::Mat img2(8, 8, CV_8UC1, cv::Scalar(22));
    cv::Mat img3(8, 8, CV_8UC1, cv::Scalar(33));
    cv::Mat img4(8, 8, CV_8UC1, cv::Scalar(44));

    QVERIFY2(store->append(img1, QStringLiteral("m1"), nullptr, &error), qPrintable(error));
    QCOMPARE(store->pendingCount(), 1);

    error.clear();
    QVERIFY2(!store->append(img2, QStringLiteral("m2"), nullptr, &error),
             "批次落盘失败时本次追加应返回失败");
    QVERIFY2(!error.isEmpty(), "落盘失败必须给出原因");
    QCOMPARE(store->pendingCount(), 2);   // 旧批次不丢，留给后续重试

    error.clear();
    QVERIFY2(!store->append(img3, QStringLiteral("m3"), nullptr, &error),
             "待写批次已满且落盘失败时仍接收新图");
    QCOMPARE(store->pendingCount(), 2);   // 内存有界：不再增长到 3 张
    QVERIFY2(error.contains(QStringLiteral("未接收新图像")), qPrintable(error));

    // 恢复可写后，追加前先落地旧的两张批次，再正常收下新图。
    QVERIFY(QFile::remove(blocker));
    QVERIFY(QDir().mkpath(badDir));
    error.clear();
    QString batch;
    QVERIFY2(store->append(img4, QStringLiteral("m4"), &batch, &error), qPrintable(error));
    QVERIFY2(batch.isEmpty(), "旧批次落盘不包含本次新图，不应把旧批次路径报成新图已落盘");
    QCOMPARE(store->pendingCount(), 1);

    const QStringList dats = QDir(badDir).entryList({QStringLiteral("*.dat")}, QDir::Files,
                                                    QDir::Name);
    QCOMPARE(dats.size(), 1);
    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(QDir(badDir).filePath(dats.first()), &entries, &error),
             qPrintable(error));
    QCOMPARE(entries.size(), 2);
    QCOMPARE(entries[0].name, QStringLiteral("m1"));
    QCOMPARE(entries[1].name, QStringLiteral("m2"));

    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QCOMPARE(store->pendingCount(), 0);
    QCOMPARE(QDir(badDir).entryList({QStringLiteral("*.dat")}, QDir::Files).size(), 2);

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

void LargeFileStoreTest::batchFileSkipsExistingNameCollision()
{
    // OP-072：同秒同序号批次文件已存在（残留/序号回退/并发）时，
    // 旧实现直接 rename 失败且不推进序号，持续失败；现在应跳过已占用序号并完整落盘。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    store->flush();

    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 1;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    store->setBatchSeqForTest(7);

    // 预占当前秒及随后几秒的 0007 号文件名：测试只阻塞同序号，不依赖精确时钟边界。
    const QDateTime now = QDateTime::currentDateTime();
    QVector<QString> occupiedPaths;
    for (int offset = 0; offset <= 5; ++offset) {
        const QString name = QStringLiteral("vmbatch_%1_%2.dat")
                                 .arg(now.addSecs(offset).toString(
                                     QStringLiteral("yyyyMMdd_HHmmss")))
                                 .arg(7, 4, 10, QLatin1Char('0'));
        const QString path = dir.filePath(name);
        QFile f(path);
        QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable(path));
        QCOMPARE(f.write("occupied"), 8);
        f.close();
        occupiedPaths.append(path);
    }

    cv::Mat img(8, 8, CV_8UC1, cv::Scalar(5));
    QString batch;
    error.clear();
    QVERIFY2(store->append(img, QStringLiteral("collide"), &batch, &error), qPrintable(error));
    QVERIFY2(!batch.isEmpty(), "批次落盘后应返回实际批次路径");
    QVERIFY2(!occupiedPaths.contains(batch), "落盘不得覆盖已存在的同秒同名批次文件");
    QCOMPARE(store->pendingCount(), 0);

    for (const QString &path : occupiedPaths) {
        QFile f(path);
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(path));
        QCOMPARE(f.readAll(), QByteArrayLiteral("occupied"));
    }
    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(batch, &entries, &error), qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].name, QStringLiteral("collide"));

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

void LargeFileStoreTest::batchFileRetriesWhenTargetAppearsBeforeRename()
{
    // OP-072：探测到空闲序号后、rename 之前被另一实例抢占同名（或外部刚好创建）时，
    // 已写好的临时批次应换下一个空闲序号重试，不能因竞态直接丢掉本次落盘。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    store->flush();

    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 1;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    store->setBatchSeqForTest(9);

    bool hookFired = false;
    bool wroteRaced = false;
    QString racedPath;
    store->setPreRenameHookForTest([&](const QString &finalPath) {
        if (hookFired)
            return;
        hookFired = true;
        racedPath = finalPath;
        QFile f(finalPath);
        if (f.open(QIODevice::WriteOnly)) {
            wroteRaced = (f.write(QByteArrayLiteral("raced")) == 5);
            f.close();
        }
    });
    const auto hookGuard = qScopeGuard([store]() { store->setPreRenameHookForTest({}); });

    cv::Mat img(12, 9, CV_8UC1, cv::Scalar(3));
    QString batch;
    error.clear();
    QVERIFY2(store->append(img, QStringLiteral("race"), &batch, &error), qPrintable(error));
    QVERIFY2(hookFired && wroteRaced && !racedPath.isEmpty(), "测试钩子未成功注入占名竞争");
    QVERIFY2(batch != racedPath, "rename 被抢占后应换用新的批次路径，不得覆盖占名文件");
    QVERIFY2(QFileInfo::exists(batch), "重试后的批次文件不存在");

    QFile raced(racedPath);
    QVERIFY2(raced.open(QIODevice::ReadOnly), qPrintable(racedPath));
    QCOMPARE(raced.readAll(), QByteArrayLiteral("raced"));

    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(batch, &entries, &error), qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].name, QStringLiteral("race"));
    const QStringList leftovers =
        QDir(dir.path()).entryList(QStringList() << QStringLiteral("*.tmp"), QDir::Files);
    QVERIFY2(leftovers.isEmpty(), qPrintable(leftovers.join(QStringLiteral(","))));

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

// OP-083：采集落盘配置属于工程配置，写操作闸下必须拒绝且不改内存/磁盘配置。
void LargeFileStoreTest::settingsRefusedWhenWritesBlocked()
{
    auto *store = LargeFileImageStore::instance();
    SessionManager *session = SessionManager::instance();
    const bool wasBlocked = session->writesBlocked();
    const auto restoreGate = qScopeGuard([session, wasBlocked] {
        session->setWritesBlocked(wasBlocked);
    });

    const LargeFileImageStore::Settings before = store->settings();
    LargeFileImageStore::Settings changed = before;
    changed.batchSize = qBound(1, before.batchSize + 1, 10000);

    session->setWritesBlocked(true);
    QString error;
    QVERIFY2(!store->setSettings(changed, &error), "写闸下仍能修改大文件存图设置");
    QVERIFY2(!error.isEmpty(), "拒绝时必须写原因");
    QCOMPARE(store->settings().batchSize, before.batchSize);

    session->setWritesBlocked(false);
    QVERIFY2(store->setSettings(changed, &error), qPrintable(error));
    QCOMPARE(store->settings().batchSize, changed.batchSize);
}

// OP-071/072：采集侧 append 只克隆原始像素，不得在调用线程做 PNG 压缩
//（5MP 随机图实测编码约 750ms；这里阈值 200ms 留足负载余量）。
void LargeFileStoreTest::append5mpDoesNotCompressOnCallerThread()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto *store = LargeFileImageStore::instance();
    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.path();
    s.batchSize = 100;
    QString error;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));

    cv::Mat color(2048, 2448, CV_8UC3);
    cv::RNG rng(0x5A17);
    rng.fill(color, cv::RNG::UNIFORM, 0, 256);

    QString batch;
    QElapsedTimer timer;
    timer.start();
    QVERIFY2(store->append(color, QStringLiteral("big"), &batch, &error), qPrintable(error));
    const qint64 elapsedMs = timer.elapsed();
    QVERIFY2(elapsedMs < 200,
             qPrintable(QStringLiteral("5MP append 在采集线程做了压缩：%1 ms").arg(elapsedMs)));

    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    const QStringList dats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files);
    QCOMPARE(dats.size(), 1);
    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(QDir(dir.path()).filePath(dats.first()), &entries,
                                            &error),
             qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].image.type(), color.type());
    QCOMPARE(cv::norm(entries[0].image, color, cv::NORM_INF), 0.0);

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

QTEST_MAIN(LargeFileStoreTest)
#include "large_file_store_test.moc"
