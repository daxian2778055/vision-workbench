// 采集策略·大文件存图（VM 4.4 手册 11.5）：批量写盘 / 读取 / 解包
#include <QtTest/QtTest>
#include <QTemporaryDir>
#include <QDateTime>
#include <QDataStream>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QThread>
#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QMessageBox>
#include <QDialog>
#include <atomic>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

#include "LargeFileImageStore.h"
#include "LargeFileStoreDialog.h"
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
    void legacyV1BatchReadsAndExtracts();    // 审查 P1：兼容 VFPIMG01 PNG 条目
    void rawBatchValidationAndCorruption();  // 审查 P2：V2 读取类型严格校验、V3 CRC 损坏检测
    void appendRejectsOversizedEntry();      // P10：写侧单张超上限必须拒写，与读侧同限
    void settingsDisableFlushesPending();    // OP-081：关闭开关前先落盘未满批次
    void extractFailurePreservesExistingFile(); // OP-081：解包写出占用失败不改写原有 PNG
    void failedBatchBoundsPendingUntilRecovered(); // OP-072：持续落盘失败时待写批次内存有界
    void batchFileSkipsExistingNameCollision();    // OP-072：同秒同名批次已存在时跳过占用序号
    void batchFileRetriesWhenTargetAppearsBeforeRename(); // OP-072：改名瞬间被并发占名时换序号重试
    void settingsRefusedWhenWritesBlocked();      // OP-083：写闸下不得改采集落盘配置
    void dialogReadOnlyStateTracksSession();      // OP-083：采集策略对话框只读态与实时刷新
    void append5mpDoesNotCompressOnCallerThread(); // OP-071/072：采集侧只写原始像素
    void appendDoesNotBlockOnBackgroundWrite();   // P1：append 不等待后台磁盘写
    void multipleQueuedBatchesPreserveOrder();   // 后台 FIFO 顺序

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
    QVERIFY2(batch.isEmpty(), "后台落盘不阻塞调用线程，append 不返回批次路径");
    // flush 是同步屏障：等待后台写完已排队批次
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QVERIFY(error.isEmpty());
    QCOMPARE(store->pendingCount(), 0);
    QVERIFY2(QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files).size() == 1,
             "攒满 batchSize 应交给后台落盘");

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
    QVERIFY2(batch.isEmpty(), "后台落盘不返回即时就绪路径");
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    const QStringList dats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files);
    QCOMPARE(dats.size(), 1);
    batch = QDir(dir.path()).filePath(dats.first());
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

    // 失败批次保留待重试；恢复目录可写后 flush 重试成功，避免污染后续用例
    QVERIFY(QFile::remove(blocker));
    QVERIFY(QDir().mkpath(bad.directory));
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QVERIFY(error.isEmpty());

    QVERIFY2(store->setSettings(m_original, &error), qPrintable(error));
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

void LargeFileStoreTest::legacyV1BatchReadsAndExtracts()
{
    // 审查 P1：VFPIMG02/V3 升级后必须仍能读取/解包旧版 VFPIMG01（PNG 条目）归档
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    cv::Mat color(5, 6, CV_8UC3);
    cv::randu(color, cv::Scalar::all(0), cv::Scalar::all(256));
    std::vector<uchar> png;
    QVERIFY(cv::imencode(".png", color, png));
    const QString v1path = dir.filePath(QStringLiteral("legacy_v1.dat"));
    {
        QFile f(v1path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QDataStream out(&f);
        out.setByteOrder(QDataStream::LittleEndian);
        const char magic[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '1'};
        out.writeRawData(magic, 8);
        out << quint32(1);
        out << QByteArray("legacy");
        out << QByteArray(reinterpret_cast<const char *>(png.data()), int(png.size()));
    }
    QString error;
    QStringList names;
    QVERIFY2(LargeFileImageStore::readBatchNames(v1path, &names, &error), qPrintable(error));
    QCOMPARE(names, QStringList{QStringLiteral("legacy")});

    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(v1path, &entries, &error), qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].name, QStringLiteral("legacy"));
    QCOMPARE(entries[0].image.type(), color.type());
    QCOMPARE(cv::norm(entries[0].image, color, cv::NORM_INF), 0.0);

    const QString outDir = dir.filePath(QStringLiteral("v1_out"));
    int progressCalls = 0;
    QCOMPARE(LargeFileImageStore::extractBatch(
                 v1path, outDir, &error,
                 [&progressCalls](int, int) {
                     ++progressCalls;
                     return true;
                 }),
             1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(progressCalls, 1);
    QVERIFY(QFileInfo::exists(QDir(outDir).filePath(QStringLiteral("0001_legacy.png"))));
}

void LargeFileStoreTest::rawBatchValidationAndCorruption()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString error;

    // V2 合法旧格式仍可读取
    const QString v2path = dir.filePath(QStringLiteral("v2.dat"));
    {
        QFile f(v2path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QDataStream out(&f);
        out.setByteOrder(QDataStream::LittleEndian);
        const char magic[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '2'};
        out.writeRawData(magic, 8);
        out << quint32(1);
        out << QByteArray("v2");
        out << qint32(2) << qint32(2) << qint32(CV_8UC1);
        const uchar pixels[4] = {1, 2, 3, 4};
        out.writeRawData(reinterpret_cast<const char *>(pixels), 4);
    }
    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(v2path, &entries, &error), qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].name, QStringLiteral("v2"));
    QCOMPARE(int(entries[0].image.at<uchar>(1, 1)), 4);

    // V2 非法类型：2 通道、带高位标志 type 必须拒绝（写侧只产 1/3/4 通道标准 8U）
    const auto writeBadType = [&](const QString &name, qint32 type) {
        QFile f(dir.filePath(name));
        QVERIFY(f.open(QIODevice::WriteOnly));
        QDataStream out(&f);
        out.setByteOrder(QDataStream::LittleEndian);
        const char magic[8] = {'V', 'F', 'P', 'I', 'M', 'G', '0', '2'};
        out.writeRawData(magic, 8);
        out << quint32(1);
        out << QByteArray("bad");
        out << qint32(2) << qint32(2) << type;
        const uchar pixels[8] = {0};
        out.writeRawData(reinterpret_cast<const char *>(pixels), 8);
    };
    writeBadType(QStringLiteral("two_channel.dat"), CV_MAKETYPE(CV_8U, 2));
    writeBadType(QStringLiteral("high_bits.dat"), CV_MAKETYPE(CV_8U, 1) | 0x10000);
    for (const QString &name : {QStringLiteral("two_channel.dat"),
                                QStringLiteral("high_bits.dat")}) {
        error.clear();
        entries.clear();
        QVERIFY2(!LargeFileImageStore::readBatch(dir.filePath(name), &entries, &error),
                 "非法 type 必须拒绝");
        QVERIFY2(error.contains(QStringLiteral("类型")), qPrintable(error));
        QVERIFY(entries.isEmpty());
    }

    // 当前写出版本为 VFPIMG03（原始像素 + 整批 CRC32）；位翻转/截断必须被拒绝，且解包不得写出 PNG
    auto *store = LargeFileImageStore::instance();
    store->flush();
    LargeFileImageStore::Settings s;
    s.enabled = true;
    s.directory = dir.filePath(QStringLiteral("batches"));
    s.batchSize = 1;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
    cv::Mat color(32, 32, CV_8UC3);
    cv::randu(color, cv::Scalar::all(0), cv::Scalar::all(256));
    QString batch;
    QVERIFY2(store->append(color, QStringLiteral("crc"), &batch, &error), qPrintable(error));
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    const QStringList dats = QDir(s.directory).entryList({QStringLiteral("*.dat")}, QDir::Files);
    QCOMPARE(dats.size(), 1);
    const QString datPath = QDir(s.directory).filePath(dats.first());
    {
        QFile f(datPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.read(8), QByteArray("VFPIMG03", 8));
    }
    QStringList names;
    QVERIFY2(LargeFileImageStore::readBatchNames(datPath, &names, &error), qPrintable(error));
    QCOMPARE(names, QStringList{QStringLiteral("crc")});

    QFile source(datPath);
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray bytes = source.readAll();
    source.close();
    QVERIFY(bytes.size() > 20);
    QByteArray flipped = bytes;
    flipped[flipped.size() - 6] = char(flipped[flipped.size() - 6] ^ 0x01);   // 最后一个像素字节
    const QString badPath = dir.filePath(QStringLiteral("flipped.dat"));
    {
        QFile f(badPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(flipped), flipped.size());
    }
    error.clear();
    entries.clear();
    QVERIFY2(!LargeFileImageStore::readBatch(badPath, &entries, &error),
             "像素位翻转必须被 CRC 检出");
    QVERIFY2(error.contains(QStringLiteral("校验")), qPrintable(error));
    const QString corruptOut = dir.filePath(QStringLiteral("corrupt_out"));
    error.clear();
    QCOMPARE(LargeFileImageStore::extractBatch(badPath, corruptOut, &error), 0);
    QVERIFY2(error.contains(QStringLiteral("校验")), qPrintable(error));
    QVERIFY(QDir(corruptOut).entryList({QStringLiteral("*.png")}, QDir::Files).isEmpty());

    const QByteArray truncated = bytes.left(bytes.size() - 4);
    const QString truncPath = dir.filePath(QStringLiteral("truncated.dat"));
    {
        QFile f(truncPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(truncated), truncated.size());
    }
    error.clear();
    QVERIFY2(!LargeFileImageStore::readBatch(truncPath, &entries, &error),
             "缺少 CRC 尾部的截断批次必须拒绝");
    error.clear();
    QCOMPARE(LargeFileImageStore::extractBatch(truncPath, corruptOut, &error), 0);
    QVERIFY2(!error.isEmpty(), "截断批次解包必须报因");

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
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

    // 读写侧名称长度同限（4096 UTF-8 字节）：超长名称写侧就拒绝，避免写出后读不回
    cv::Mat small(8, 8, CV_8UC1, cv::Scalar(1));
    why.clear();
    QVERIFY2(!store->append(small, QString(5000, QLatin1Char('n')), nullptr, &why),
             "超长名称必须拒写");
    QVERIFY2(why.contains(QStringLiteral("名称")), qPrintable(why));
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
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    const QStringList dats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files);
    QCOMPARE(dats.size(), 1);
    batch = QDir(dir.path()).filePath(dats.first());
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
    // OP-072：后台落盘失败后失败批次保留队首待重试；失败态期间拒绝新图（不阻塞磁盘），
    // 不能每来一张就继续堆在内存里；恢复可写后 flush 重试成功，之后再正常接收新图。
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
    QString batch;
    QVERIFY2(store->append(img2, QStringLiteral("m2"), &batch, &error), qPrintable(error));
    QVERIFY2(batch.isEmpty(), "异步排队不返回批次路径");
    // 等后台线程真正尝试写盘并失败（不依赖固定 sleep）
    QTRY_VERIFY_WITH_TIMEOUT(!store->lastWriteError().isEmpty(), 3000);
    QCOMPARE(store->pendingCount(), 2);   // 失败批次保留，不丢图

    error.clear();
    QVERIFY2(!store->append(img3, QStringLiteral("m3"), nullptr, &error),
             "后台落盘失败/待写批次尚未落盘时仍接收新图");
    QCOMPARE(store->pendingCount(), 2);   // 内存有界：不再增长到 3 张
    QVERIFY2(error.contains(QStringLiteral("未接收新图像")), qPrintable(error));

    // 恢复可写后由 flush 重试落盘旧批次（若恰有此前 append 触发的后台重试在写，失败后 flush 再试一次）
    QVERIFY(QFile::remove(blocker));
    QVERIFY(QDir().mkpath(badDir));
    error.clear();
    LargeFileImageStore::FlushResult recovered = LargeFileImageStore::FlushResult::Failed;
    for (int attempt = 0; attempt < 3 && recovered != LargeFileImageStore::FlushResult::Written;
         ++attempt) {
        recovered = store->flush(&error);
    }
    QCOMPARE(recovered, LargeFileImageStore::FlushResult::Written);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(store->pendingCount(), 0);

    const QStringList dats = QDir(badDir).entryList({QStringLiteral("*.dat")}, QDir::Files,
                                                    QDir::Name);
    QCOMPARE(dats.size(), 1);
    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(QDir(badDir).filePath(dats.first()), &entries, &error),
             qPrintable(error));
    QCOMPARE(entries.size(), 2);
    QCOMPARE(entries[0].name, QStringLiteral("m1"));
    QCOMPARE(entries[1].name, QStringLiteral("m2"));

    // 恢复后继续正常接收新图并落盘
    error.clear();
    QVERIFY2(store->append(img4, QStringLiteral("m4"), &batch, &error), qPrintable(error));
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
    QVERIFY2(batch.isEmpty(), "后台落盘不返回即时就绪路径");
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QVERIFY(error.isEmpty());
    QCOMPARE(store->pendingCount(), 0);

    // 后台落盘后从目录找出新生成的批次文件（排除预占的 occupied 文件）
    const QStringList allDats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files);
    for (const QString &name : allDats) {
        const QString candidate = dir.filePath(name);
        if (!occupiedPaths.contains(candidate))
            batch = candidate;
    }
    QVERIFY2(!batch.isEmpty() && !occupiedPaths.contains(batch),
             "批次落盘后应生成新路径且不得覆盖已存在的同秒同名批次文件");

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
    QVERIFY2(batch.isEmpty(), "后台落盘不返回即时就绪路径");
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    // 钩子在后台线程执行；flush 返回后其副作用已同步可见
    QVERIFY2(hookFired && wroteRaced && !racedPath.isEmpty(), "测试钩子未成功注入占名竞争");
    const QStringList allDats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files);
    for (const QString &name : allDats) {
        const QString candidate = dir.filePath(name);
        if (candidate != racedPath)
            batch = candidate;
    }
    QVERIFY2(!batch.isEmpty() && batch != racedPath,
             "rename 被抢占后应换用新的批次路径，不得覆盖占名文件");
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

void LargeFileStoreTest::dialogReadOnlyStateTracksSession()
{
    auto *store = LargeFileImageStore::instance();
    SessionManager *session = SessionManager::instance();
    const QString oldUser = session->currentUser();
    const QString oldRole = session->currentRole();
    const bool oldBlocked = session->writesBlocked();
    const LargeFileImageStore::Settings before = store->settings();
    const auto restore = qScopeGuard([&]() {
        if (oldUser.isEmpty())
            session->logout();
        else
            session->login(oldUser, oldRole);
        session->setWritesBlocked(oldBlocked);
        QString why;
        store->setSettings(before, &why);
    });
    session->logout();
    session->setWritesBlocked(false);

    LargeFileImageStore::Settings base = before;
    base.enabled = false;
    base.batchSize = qBound(1, base.batchSize, 10000);
    QString error;
    QVERIFY2(store->setSettings(base, &error), qPrintable(error));

    LargeFileStoreDialog dlg;
    auto *enabledCheck = dlg.findChild<QCheckBox *>(QStringLiteral("largeFileStoreEnabled"));
    auto *dirEdit = dlg.findChild<QLineEdit *>(QStringLiteral("largeFileStoreDir"));
    auto *browseBtn = dlg.findChild<QPushButton *>(QStringLiteral("largeFileStoreBrowse"));
    auto *batchSpin = dlg.findChild<QSpinBox *>(QStringLiteral("largeFileStoreBatch"));
    auto *applyBtn = dlg.findChild<QPushButton *>(QStringLiteral("largeFileStoreApply"));
    auto *hint = dlg.findChild<QLabel *>(QStringLiteral("largeFileStoreReadOnlyHint"));
    QVERIFY2(enabledCheck && dirEdit && browseBtn && batchSpin && applyBtn && hint,
             "采集策略对话框缺少只读态定位控件");

    // 无会话/未置写闸时与 setSettings 同口径放行（单测夹具路径），但开关未启用时路径控件仍禁用
    QVERIFY(LargeFileStoreDialog::writeRefusalReason().isEmpty());
    QVERIFY(enabledCheck->isEnabled() && applyBtn->isEnabled());
    QVERIFY(hint->isHidden());
    QVERIFY(!dirEdit->isEnabled() && !browseBtn->isEnabled() && !batchSpin->isEnabled());

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY(!LargeFileStoreDialog::writeRefusalReason().isEmpty());
    QVERIFY(!enabledCheck->isEnabled() && !dirEdit->isEnabled() && !browseBtn->isEnabled()
            && !batchSpin->isEnabled() && !applyBtn->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY2(hint->text().contains(QStringLiteral("只读")), qPrintable(hint->text()));
    QVERIFY2(hint->text().contains(QStringLiteral("当前角色无权修改大文件存图设置")),
             qPrintable(hint->text()));

    session->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(LargeFileStoreDialog::writeRefusalReason().isEmpty());
    QVERIFY(enabledCheck->isEnabled() && applyBtn->isEnabled());
    QVERIFY(hint->isHidden());
    QVERIFY(!dirEdit->isEnabled() && !browseBtn->isEnabled() && !batchSpin->isEnabled());
    enabledCheck->setChecked(true);
    QVERIFY(dirEdit->isEnabled() && browseBtn->isEnabled() && batchSpin->isEnabled());

    session->setWritesBlocked(true);
    QVERIFY(!enabledCheck->isEnabled() && !dirEdit->isEnabled() && !browseBtn->isEnabled()
            && !batchSpin->isEnabled() && !applyBtn->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY2(hint->text().contains(QStringLiteral("只读")), qPrintable(hint->text()));
    QVERIFY2(hint->text().contains(QStringLiteral("出厂默认口令")), qPrintable(hint->text()));

    session->setWritesBlocked(false);
    QVERIFY(LargeFileStoreDialog::writeRefusalReason().isEmpty());
    QVERIFY(enabledCheck->isEnabled() && applyBtn->isEnabled());
    QVERIFY(dirEdit->isEnabled() && browseBtn->isEnabled() && batchSpin->isEnabled());
    QVERIFY(hint->isHidden());

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY(!LargeFileStoreDialog::writeRefusalReason().isEmpty());
    QVERIFY(!enabledCheck->isEnabled() && !applyBtn->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY2(hint->text().contains(QStringLiteral("当前角色无权修改大文件存图设置")),
             qPrintable(hint->text()));

    const LargeFileImageStore::Settings snapshot = store->settings();
    batchSpin->setValue(snapshot.batchSize == 10000 ? 9999 : snapshot.batchSize + 1);
    QStringList seen;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, [&]() {
        for (QWidget *w : QApplication::topLevelWidgets()) {
            if (!w->isVisible())
                continue;
            if (auto *mb = qobject_cast<QMessageBox *>(w)) {
                seen.append(QStringLiteral("QMessageBox:") + mb->text());
                if (auto *ok = mb->button(QMessageBox::Ok))
                    ok->click();
                else
                    mb->accept();
            } else if (auto *qd = qobject_cast<QDialog *>(w)) {
                seen.append(QString::fromLatin1(w->metaObject()->className()));
                qd->reject();
            }
        }
    });
    timer.start(80);
    const bool invoked = QMetaObject::invokeMethod(&dlg, "applySettings", Qt::DirectConnection);
    timer.stop();
    QVERIFY(invoked);
    QVERIFY2(seen.size() == 1 && seen.first().contains(QStringLiteral("大文件存图设置未写回")),
             qPrintable(seen.join(QStringLiteral("|"))));
    QCOMPARE(store->settings().batchSize, snapshot.batchSize);
    QCOMPARE(batchSpin->value(), snapshot.batchSize);
    QCOMPARE(enabledCheck->isChecked(), snapshot.enabled);
    QCOMPARE(dirEdit->text(), snapshot.directory);
    enabledCheck->blockSignals(false);
    enabledCheck->setChecked(!snapshot.enabled);
    QCOMPARE(enabledCheck->isChecked(), snapshot.enabled);
    QVERIFY(!dirEdit->isEnabled() && !batchSpin->isEnabled());

    session->login(QStringLiteral("admin"), QStringLiteral("Admin"));
    QVERIFY(LargeFileStoreDialog::writeRefusalReason().isEmpty());
    QVERIFY(enabledCheck->isEnabled() && applyBtn->isEnabled());
    QVERIFY(!dirEdit->isEnabled() && !browseBtn->isEnabled() && !batchSpin->isEnabled());
    enabledCheck->setChecked(true);
    QVERIFY(dirEdit->isEnabled() && browseBtn->isEnabled() && batchSpin->isEnabled());
    QVERIFY(hint->isHidden());
}

// OP-071/072：采集侧 append 只克隆原始像素，不得在调用线程做 PNG 压缩
//（5MP 随机图实测默认级别编码约 750ms；阈值 500ms 仍可抓住回归并给高负载宿主留余量）。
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
    QVERIFY2(elapsedMs < 500,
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

// P1：append 只入批/排队，不等待后台磁盘写入；旧同步实现在 rename 前钩子里阻塞调用线程。
void LargeFileStoreTest::appendDoesNotBlockOnBackgroundWrite()
{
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

    std::atomic<bool> hookFired{false};
    store->setPreRenameHookForTest([&hookFired](const QString &) {
        hookFired.store(true);
        QThread::msleep(600);   // 在后台写盘线程模拟慢盘/改名等待
    });
    const auto hookGuard = qScopeGuard([store]() { store->setPreRenameHookForTest({}); });

    cv::Mat img(32, 32, CV_8UC3, cv::Scalar(1, 2, 3));
    QString batch;
    QElapsedTimer timer;
    timer.start();
    error.clear();
    QVERIFY2(store->append(img, QStringLiteral("async"), &batch, &error), qPrintable(error));
    const qint64 elapsedMs = timer.elapsed();
    QVERIFY2(batch.isEmpty(), "后台落盘完成前不得同步返回批次路径");
    QVERIFY2(elapsedMs < 250,
             qPrintable(QStringLiteral("append 等待了后台写盘：%1 ms").arg(elapsedMs)));
    QCOMPARE(store->pendingCount(), 1);   // 已排队/在写，尚未确认落盘

    error.clear();
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY2(hookFired.load(), "后台线程未执行预改名钩子，未真正走后台落盘路径");
    QCOMPARE(store->pendingCount(), 0);

    const QStringList dats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files);
    QCOMPARE(dats.size(), 1);
    QVector<LargeImageEntry> entries;
    QVERIFY2(LargeFileImageStore::readBatch(QDir(dir.path()).filePath(dats.first()), &entries,
                                            &error),
             qPrintable(error));
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries[0].name, QStringLiteral("async"));
    QCOMPARE(cv::norm(entries[0].image, img, cv::NORM_INF), 0.0);

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

// 后台 FIFO：连续触发多批不等待，落盘文件顺序与入队顺序一致。
void LargeFileStoreTest::multipleQueuedBatchesPreserveOrder()
{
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

    for (int i = 0; i < 3; ++i) {
        cv::Mat img(8 + i, 8 + i, CV_8UC1, cv::Scalar(i + 1));
        QString batch;
        QVERIFY2(store->append(img, QStringLiteral("item_%1").arg(i), &batch, &error),
                 qPrintable(error));
        QVERIFY2(batch.isEmpty(), "后台落盘不应同步返回路径");
    }
    QCOMPARE(store->flush(&error), LargeFileImageStore::FlushResult::Written);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(store->pendingCount(), 0);

    const QStringList dats = QDir(dir.path()).entryList({QStringLiteral("*.dat")}, QDir::Files,
                                                        QDir::Name);
    QCOMPARE(dats.size(), 3);
    for (int i = 0; i < dats.size(); ++i) {
        QVector<LargeImageEntry> entries;
        QVERIFY2(LargeFileImageStore::readBatch(QDir(dir.path()).filePath(dats[i]), &entries,
                                                &error),
                 qPrintable(error));
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries[0].name, QStringLiteral("item_%1").arg(i));
    }

    s.enabled = false;
    QVERIFY2(store->setSettings(s, &error), qPrintable(error));
}

QTEST_MAIN(LargeFileStoreTest)
#include "large_file_store_test.moc"
