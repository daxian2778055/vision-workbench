// 方案依赖打包（2026-10-28）：把方案目录之外的模型/类别表收进 <方案>/assets 并改写为相对路径。
// 这条链路的目标是"拷走方案就能在另一台机器跑"，所以三条都必须成立：
//   ① 外部文件被复制进 assets、参数改成相对路径；
//   ② 已在方案内的文件不重复复制；
//   ③ 同名不同源自动加后缀，不互相覆盖。
#include "ProjectPackager.h"
#include "ProjectPaths.h"
#include "FlowScene.h"
#include "ObjectCountingNode.h"
#include "SessionManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif
#include <QtTest/QtTest>

class ProjectPackagerTest : public QObject
{
    Q_OBJECT
private slots:
    void copiesExternalModelAndRewritesPath();
    void alreadyInsideIsNotCopiedAgain();
    void sameNameFromDifferentSourceGetsSuffix();
    void sameSourceIsCopiedOnce();
    void usesGivenSchemePathAsAnchor();
    void copyFailureRollsBackAssetsAndKeepsParams();
    void writesBlockedAndOperatorRefusePack();

private:
    static void writeFile(const QString &path, const QByteArray &body);
    static QByteArray readFile(const QString &path);
};

void ProjectPackagerTest::writeFile(const QString &path, const QByteArray &body)
{
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(body);
}

QByteArray ProjectPackagerTest::readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return f.readAll();
}

void ProjectPackagerTest::copiesExternalModelAndRewritesPath()
{
    QTemporaryDir schemeDir;
    QTemporaryDir extDir;
    QVERIFY(schemeDir.isValid() && extDir.isValid());

    const QString model = extDir.path() + QStringLiteral("/best.onnx");
    writeFile(model, QByteArray("dummy-onnx"));

    FlowScene scene;
    auto *counting = new ObjectCountingNode;
    counting->init();
    scene.adoptNode(counting, QPointF(10, 10));
    counting->setParam(QStringLiteral("modelPath"), model);

    const ProjectPackager::Result r =
        ProjectPackager::pack(&scene, schemeDir.path() + QStringLiteral("/scheme.vfp"));
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY2(!r.copied.isEmpty(), "外部模型没有被打包");

    const QString packed = schemeDir.path() + QStringLiteral("/assets/best.onnx");
    QVERIFY2(QFile::exists(packed), "assets 下没有模型文件");
    QCOMPARE(readFile(packed), QByteArray("dummy-onnx"));
    QCOMPARE(counting->getParam(QStringLiteral("modelPath")).toString(),
             QStringLiteral("assets/best.onnx"));
}

void ProjectPackagerTest::alreadyInsideIsNotCopiedAgain()
{
    QTemporaryDir schemeDir;
    QVERIFY(schemeDir.isValid());
    QVERIFY(QDir().mkpath(schemeDir.path() + QStringLiteral("/assets")));
    const QString inside = schemeDir.path() + QStringLiteral("/assets/own.onnx");
    writeFile(inside, QByteArray("x"));

    FlowScene scene;
    auto *counting = new ObjectCountingNode;
    counting->init();
    scene.adoptNode(counting, QPointF(10, 10));
    // 用绝对路径指向方案内文件：应只是改写成相对路径，不复制
    counting->setParam(QStringLiteral("modelPath"), inside);

    const ProjectPackager::Result r =
        ProjectPackager::pack(&scene, schemeDir.path() + QStringLiteral("/scheme.vfp"));
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY2(r.copied.isEmpty(), "方案内文件被重复复制");
    QCOMPARE(counting->getParam(QStringLiteral("modelPath")).toString(),
             QStringLiteral("assets/own.onnx"));
}

void ProjectPackagerTest::sameNameFromDifferentSourceGetsSuffix()
{
    QTemporaryDir schemeDir;
    QTemporaryDir extA;
    QTemporaryDir extB;
    QVERIFY(schemeDir.isValid() && extA.isValid() && extB.isValid());
    writeFile(extA.path() + QStringLiteral("/best.onnx"), QByteArray("A"));
    writeFile(extB.path() + QStringLiteral("/best.onnx"), QByteArray("B"));

    FlowScene scene;
    for (const QString &src : {extA.path(), extB.path()}) {
        auto *n = new ObjectCountingNode;
        n->init();
        scene.adoptNode(n, QPointF(10, 10));
        n->setParam(QStringLiteral("modelPath"), src + QStringLiteral("/best.onnx"));
    }

    const ProjectPackager::Result r =
        ProjectPackager::pack(&scene, schemeDir.path() + QStringLiteral("/scheme.vfp"));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.copied.size(), 2);
    // 2026-10-29 P2-2：不钉"谁拿基础名"（那取决于遍历顺序，实测 20% 抖动）；
    // 只钉"每个节点最终指向的文件内容 = 它自己的源"，并且两个源内容都没被覆盖。
    int seenA = 0, seenB = 0;
    for (NodeBase *n : scene.nodes()) {
        const QString rel = n->getParam(QStringLiteral("modelPath")).toString();
        const QByteArray body = readFile(schemeDir.path() + QLatin1Char('/') + rel);
        if (body == QByteArray("A")) ++seenA;
        if (body == QByteArray("B")) ++seenB;
    }
    QCOMPARE(seenA, 1);
    QCOMPARE(seenB, 1);
    // assets 里应当恰好两个文件、内容不同（不被互相覆盖）
    const auto files = QDir(schemeDir.path() + QStringLiteral("/assets"))
                           .entryList(QDir::Files);
    QCOMPARE(files.size(), 2);
}

void ProjectPackagerTest::sameSourceIsCopiedOnce()
{
    // 2026-10-28 复核 P3：两个节点引用同一个外部模型 → 只应复制一份
    QTemporaryDir schemeDir;
    QTemporaryDir ext;
    QVERIFY(schemeDir.isValid() && ext.isValid());
    writeFile(ext.path() + QStringLiteral("/best.onnx"), QByteArray("SAME"));

    FlowScene scene;
    for (int i = 0; i < 2; ++i) {
        auto *n = new ObjectCountingNode;
        n->init();
        scene.adoptNode(n, QPointF(10, 10));
        n->setParam(QStringLiteral("modelPath"), ext.path() + QStringLiteral("/best.onnx"));
    }
    const ProjectPackager::Result r =
        ProjectPackager::pack(&scene, schemeDir.path() + QStringLiteral("/scheme.vfp"));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.copied.size(), 1);   // 只复制一份
    QVERIFY2(!QFile::exists(schemeDir.path() + QStringLiteral("/assets/best_2.onnx")),
             "同源被复制成了两份（best_2.onnx 不应存在）");
}

void ProjectPackagerTest::usesGivenSchemePathAsAnchor()
{
    // 全局执行锚点与 pack() 入参目录不同：资源必须落到入参目录，参数也必须相对它。
    QTemporaryDir outer;
    QVERIFY(outer.isValid());
    const QString schemeDir = outer.path() + QStringLiteral("/a/scheme");
    const QString otherDir = outer.path() + QStringLiteral("/b/other/deep");
    QVERIFY(QDir().mkpath(schemeDir) && QDir().mkpath(otherDir));
    const QString model = outer.path() + QStringLiteral("/anchor.onnx");
    writeFile(model, QByteArray("dummy"));

    const QString prevAnchor = ProjectPaths::currentSchemeFilePath();
    ProjectPaths::setCurrentSchemeFilePath(otherDir + QStringLiteral("/other.vfp"));

    FlowScene scene;
    auto *counting = new ObjectCountingNode;
    counting->init();
    scene.adoptNode(counting, QPointF(10, 10));
    // 嵌套目录使两个锚点下的同一相对串指向不同文件（红臂靶点）
    counting->setParam(QStringLiteral("modelPath"), QDir(schemeDir).relativeFilePath(model));

    const ProjectPackager::Result r =
        ProjectPackager::pack({ &scene }, schemeDir + QStringLiteral("/scheme.vfp"));
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(QFile::exists(schemeDir + QStringLiteral("/assets/anchor.onnx")));
    QVERIFY2(counting->getParam(QStringLiteral("modelPath")).toString()
                 .startsWith(QStringLiteral("assets/")), "参数须相对 pack 入参目录");

    ProjectPaths::setCurrentSchemeFilePath(prevAnchor);
}

void ProjectPackagerTest::copyFailureRollsBackAssetsAndKeepsParams()
{
    // OP-081：打包中途复制失败时不得留下“一半资产已复制、一半参数已改写”的半套状态；
    // 已复制的文件必须回滚删除，节点参数保持原值，失败原因可见。
    QTemporaryDir schemeDir;
    QTemporaryDir extA;
    QTemporaryDir extB;
    QVERIFY(schemeDir.isValid() && extA.isValid() && extB.isValid());
    const QString firstModel = extA.path() + QStringLiteral("/first.onnx");
    const QString secondModel = extB.path() + QStringLiteral("/second.onnx");
    writeFile(firstModel, QByteArray("FIRST"));
    writeFile(secondModel, QByteArray("SECOND"));

    FlowScene scene;
    auto *first = new ObjectCountingNode;
    first->init();
    first->setModuleId(1);
    scene.adoptNode(first, QPointF(10, 10));
    first->setParam(QStringLiteral("modelPath"), firstModel);
    auto *second = new ObjectCountingNode;
    second->init();
    second->setModuleId(2);
    scene.adoptNode(second, QPointF(20, 10));
    second->setParam(QStringLiteral("modelPath"), secondModel);

#ifdef Q_OS_WIN
    // 独占锁住第二个源文件，让复制阶段真实失败（不依赖只读目录等环境差异）。
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(secondModel).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法锁定第二个模型以注入复制失败");
    const ProjectPackager::Result failed =
        ProjectPackager::pack(&scene, schemeDir.path() + QStringLiteral("/scheme.vfp"));
    CloseHandle(lock);

    QVERIFY2(!failed.ok, "复制失败时打包必须返回失败，不能假成功");
    QVERIFY2(failed.error.contains(QStringLiteral("复制失败")), qPrintable(failed.error));
    const QString assetsDir = schemeDir.path() + QStringLiteral("/assets");
    const QStringList leftovers = QDir(assetsDir).entryList(QDir::Files);
    QVERIFY2(leftovers.isEmpty(),
             qPrintable(QStringLiteral("失败打包残留文件：%1").arg(leftovers.join(QStringLiteral(", ")))));
    // 参数不得半套改写：两个节点都保持原路径。
    QCOMPARE(first->getParam(QStringLiteral("modelPath")).toString(), firstModel);
    QCOMPARE(second->getParam(QStringLiteral("modelPath")).toString(), secondModel);

    // 解除占用后重试：应成功复制两份并改写参数，且不带 _2 后缀残留。
    const ProjectPackager::Result retried =
        ProjectPackager::pack(&scene, schemeDir.path() + QStringLiteral("/scheme.vfp"));
    QVERIFY2(retried.ok, qPrintable(retried.error));
    QCOMPARE(retried.copied.size(), 2);
    QVERIFY(first->getParam(QStringLiteral("modelPath")).toString().startsWith(QStringLiteral("assets/")));
    QVERIFY(second->getParam(QStringLiteral("modelPath")).toString().startsWith(QStringLiteral("assets/")));
    QCOMPARE(QDir(assetsDir).entryList(QDir::Files).size(), 2);
#else
    Q_UNUSED(firstModel);
    Q_UNUSED(secondModel);
#endif
}

void ProjectPackagerTest::writesBlockedAndOperatorRefusePack()
{
    // OP-083：打包会写 assets/ 并改写节点参数，必须在创建目录之前过写闸与角色判据；
    // 拒绝时不留空 assets、不改参数，解除后恢复可用。
    QTemporaryDir schemeDir;
    QTemporaryDir extDir;
    QVERIFY(schemeDir.isValid() && extDir.isValid());
    const QString model = extDir.path() + QStringLiteral("/best.onnx");
    writeFile(model, QByteArray("dummy-onnx"));

    FlowScene scene;
    auto *counting = new ObjectCountingNode;
    counting->init();
    scene.adoptNode(counting, QPointF(10, 10));
    counting->setParam(QStringLiteral("modelPath"), model);
    const QString schemePath = schemeDir.path() + QStringLiteral("/scheme.vfp");
    const QString assetsDir = schemeDir.path() + QStringLiteral("/assets");

    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);

    session->setWritesBlocked(true);
    const ProjectPackager::Result refused = ProjectPackager::pack(&scene, schemePath);
    session->setWritesBlocked(false);
    QVERIFY2(!refused.ok, "写闸下仍能打包方案");
    QVERIFY(!refused.error.isEmpty());
    QVERIFY2(!QDir(assetsDir).exists(), "写闸拒绝前不应创建 assets 目录");
    QCOMPARE(counting->getParam(QStringLiteral("modelPath")).toString(), model);

    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const ProjectPackager::Result refusedRole = ProjectPackager::pack(&scene, schemePath);
    session->logout();
    QVERIFY2(!refusedRole.ok, "Operator 角色仍能打包方案（漏过角色判据）");
    QVERIFY(!refusedRole.error.isEmpty());
    QVERIFY2(!QDir(assetsDir).exists(), "角色拒绝前不应创建 assets 目录");
    QCOMPARE(counting->getParam(QStringLiteral("modelPath")).toString(), model);

    const ProjectPackager::Result allowed = ProjectPackager::pack(&scene, schemePath);
    QVERIFY2(allowed.ok, qPrintable(allowed.error));
    QVERIFY(QDir(assetsDir).exists());
}

QTEST_MAIN(ProjectPackagerTest)
#include "project_packager_test.moc"
