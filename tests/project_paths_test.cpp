// ProjectPathsTest（179 行）：方案内文件路径面的纯行为座。
// 不碰文件内容与网络，只判形态：空参 / 相对形态 / 方案目录内绝对 / 目录外绝对、
// 相对解析锚定方案目录（未落盘方案回落 cwd）、拾取换相对形态、载入期审查计数。
// 红臂破坏位 = 目录内判定取反（InSchemeDir↔OutsideSchemeDir 换位）——分类腿与
// 审查计数腿当场红。
//
// U-201 增三腿（载入门禁：目录外绝对路径须显式确认）：未确认即拒载（场景清单清空、
// 留痕一句、当前方案保持不变）；确认后放行并留痕；无目录外路径时确认器不得被叫起。
// 红臂破坏位 = 绕过确认器（确认结果一律当放行）——拒载腿当场红，放行腿与负对照腿原样绿。
#include <QtTest/QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QCoreApplication>
#include "SessionManager.h"
#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include "FlowScene.h"
#include "HalconNode.h"
#include "NodeBase.h"
#include "ParamSpec.h"
#include "ProjectManager.h"
#include "CalibrationManager.h"
#include "GlobalCameraManager.h"
#include "GlobalVariableManager.h"
#include "ProjectPaths.h"
#include "RuntimeInterface.h"
#include "SchemePackage.h"
#include "CommunicationManager.h"
#include "MvsImageSourceNode.h"

class ProjectPathsTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testClassifyShapes();
    void testResolveShapes();
    void testMakeRelativeIfInside();
    void testSchemeBaseFunnel();
    void testReviewScenesCounting();
    void testPathReviewSummaryText();
    // U-201 载入门禁三腿
    void testOutsideSchemePathNeedsConfirmation();        // 未确认即拒载（清单清空 + 留痕）
    void testOutsideSchemePathAllowedAfterConfirm();       // 确认后放行（并留痕）
    void testSchemeWithoutOutsidePathSkipsConfirmation();  // 负对照：无目录外路径不叫确认器
    void testInSchemeJunctionEscapeNeedsConfirmation();
    // U-214 失败回滚腿
    void testFailedLoadRestoresSnapshotAndReadonly();      // r11 P2-9：失败支回滚三件套（成功才提交）
    void testCopiedProjectRelativePathUsesNewAnchor();     // 明文载入与信封一致：建场景前切新锚
    // U-215 相对逃逸腿
    void testEscapedRelativeClassifiedAndGated();          // r11 P1-1②：相对 `..` 解析后分类并入确认闸
    // U-218 写侧同族腿
    void testFailedSaveRestoresAnchorAndReadonly();        // r12 P2-10：保存失败不带走锚与只读守卫；导出全链不动锚
    void testLockedSavePreservesOriginalProject();         // OP-081：目标被占用时保存失败不得截断既有方案
    void testLockedExportPreservesExistingEnvelope();      // OP-081：目标被占用时导出失败不得损坏既有信封
    void testOperatorRoleRefusesSaveAndExport();           // OP-083：已登录 Operator 无方案编辑权
    void testFlowExportGateAndLockedTarget();              // OP-081/OP-083：流程导出写闸/角色/占用保护
    // U-219 钉位缺口②（U-216 拍板维持：内存入口不闸）
    void testApplyProjectJsonStaysUngated();               // 边界钉形：内存应用入口不叫确认器、也无锚
    void testGlobalSnapshotRollback();                     // P9：失败事务后全局配置整组复原
    void testApplyProjectJsonRejectsUnknownCommDevice();   // 通信设备建不出来 ⇒ 整份方案拒收 + 旧配置回滚
    void testCommitGlobalsFailureRollsBack();
    void loadProjectRejectsNonObjectGlobalSections();               // 全局提交失败时真实入口整组回滚
    void testRuntimeLayoutFailuresAbortCommit();            // 布局快照/写入失败不得半提交
    void testGlobalsAppliedOnlyAfterExplicitCommit();       // P1-3：全局配置须在 commit 后才生效
    void testApplyWithoutCalibrationsClearsStale();          // X1：旧方案标定不得带入新方案

private:
    /// 造一份带指定 filePath 的方案文件（走真写侧序列化 buildProjectJson），返回是否落盘。
    bool writeSchemeWithFilePath(const QString &filePathValue);

    QTemporaryDir m_tmp;           // 方案目录：plan.vfp 落此
    QString m_scheme;              // 方案文件绝对路径
    QString m_savedCwd;            // 测试期 cwd 回恢复位
};

void ProjectPathsTest::initTestCase()
{
    QVERIFY2(m_tmp.isValid(), "临时目录取不到，本座失去前提");
    m_scheme = m_tmp.filePath(QStringLiteral("plan.vfp"));
    m_savedCwd = QDir::currentPath();
    QDir::setCurrent(m_tmp.path());   // 未落盘方案回落 cwd 的腿需要确定锚点
}

void ProjectPathsTest::cleanupTestCase()
{
    QDir::setCurrent(m_savedCwd);
    ProjectPaths::setCurrentSchemeFilePath(QString());
}

void ProjectPathsTest::testClassifyShapes()
{
    using ProjectPaths::classifySchemePath;
    using ProjectPaths::PathScope;
    QCOMPARE(int(classifySchemePath(QString(), m_scheme)), int(PathScope::Empty));
    QCOMPARE(int(classifySchemePath(QStringLiteral("   "), m_scheme)), int(PathScope::Empty));
    QCOMPARE(int(classifySchemePath(QStringLiteral("images/a.png"), m_scheme)),
             int(PathScope::RelativeRaw));
    QCOMPARE(int(classifySchemePath(QStringLiteral("./images/a.png"), m_scheme)),
             int(PathScope::RelativeRaw));
    const QString inside = m_tmp.filePath(QStringLiteral("template/t1.png"));
    QCOMPARE(int(classifySchemePath(inside, m_scheme)), int(PathScope::InSchemeDir));
    const QString outside = QDir(QDir::tempPath()).filePath(QStringLiteral("vfp163_outside/x.png"));
    QCOMPARE(int(classifySchemePath(outside, m_scheme)), int(PathScope::OutsideSchemeDir));
    // 未落盘方案：基目录回落 cwd——cwd 已由 initTestCase 钉在 m_tmp
    const QString cwdInside = m_tmp.filePath(QStringLiteral("cwd_inside.png"));
    QCOMPARE(int(classifySchemePath(cwdInside, QString())), int(PathScope::InSchemeDir));
    // 兄弟目录不得沾边（前缀判断红线：基目录名的纯字符串拼接非同界）
    const QString sibling = m_tmp.path() + QStringLiteral("_other/x.png");
    QCOMPARE(int(classifySchemePath(sibling, m_scheme)), int(PathScope::OutsideSchemeDir));
}

void ProjectPathsTest::testResolveShapes()
{
    using ProjectPaths::resolveSchemePath;
    const QString resolved = resolveSchemePath(QStringLiteral("assets/t.png"), m_scheme);
    const QString want = m_tmp.filePath(QStringLiteral("assets/t.png"));
    QVERIFY2(QFileInfo(resolved).absoluteFilePath()
                 .compare(QFileInfo(want).absoluteFilePath(), Qt::CaseInsensitive) == 0,
             qPrintable(QStringLiteral("相对解析错位：%1 ≠ %2").arg(resolved, want)));
    // 绝对形态原样透传（cleanPath 统一斜杠方向；存量方案行为不变）
    const QString back = QDir::fromNativeSeparators(want).replace(QLatin1Char('/'), QLatin1Char('\\'));
    QCOMPARE(resolveSchemePath(back, m_scheme), QDir::cleanPath(want));
    QVERIFY(resolveSchemePath(QString(), m_scheme).isEmpty());
    // 未落盘方案（空串路径）→ 锚 cwd（initTestCase 已钉）
    QCOMPARE(resolveSchemePath(QStringLiteral("rel/x.txt"), QString()),
             QDir::cleanPath(m_tmp.filePath(QStringLiteral("rel/x.txt"))));
    // 空参仅判定 Empty，解析仍给真实锚定值（读数不虚造）
    QVERIFY(!resolveSchemePath(QStringLiteral("images/a.png"), m_scheme).isEmpty());
}

void ProjectPathsTest::testMakeRelativeIfInside()
{
    using ProjectPaths::makeSchemeRelativeIfInside;
    using ProjectPaths::resolveSchemePath;
    const QString inside = m_tmp.filePath(QStringLiteral("inside/m.png"));
    const QString rel = makeSchemeRelativeIfInside(m_scheme, inside);
    QCOMPARE(rel, QStringLiteral("inside/m.png"));
    // 往返闭合：换相对后再解析，回到同一绝对（本拍板自洽性的主钉）
    QVERIFY2(QFileInfo(resolveSchemePath(rel, m_scheme)).absoluteFilePath()
                 .compare(QFileInfo(inside).absoluteFilePath(), Qt::CaseInsensitive) == 0,
             qPrintable(QStringLiteral("相对往返不闭合：%1 → %2").arg(rel,
                 resolveSchemePath(rel, m_scheme))));
    // 目录外拾取原样保留（现场绝对路径方案不被动）
    const QString outside = QDir(QDir::tempPath()).filePath(QStringLiteral("vfp163_outside/y.png"));
    QCOMPARE(makeSchemeRelativeIfInside(m_scheme, outside), outside);
    // 未落盘方案（无锚）不做转换——保持旧行为
    QCOMPARE(makeSchemeRelativeIfInside(QString(), inside), inside);
    // 已经是相对形态的入参原样保留（拾取入口只会到绝对拾取）
    QCOMPARE(makeSchemeRelativeIfInside(m_scheme, QStringLiteral("already/rel.png")),
             QStringLiteral("already/rel.png"));
}

void ProjectPathsTest::testSchemeBaseFunnel()
{
    // 记录点唯一漏斗：ProjectManager::setLastFilePath 同步喂数进程级快照位，
    // 节点执行线程不接触 ProjectManager 成员本身
    ProjectManager pm;
    pm.setLastFilePath(m_scheme);
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), m_scheme);
    pm.setLastFilePath(QString());
    QVERIFY2(ProjectPaths::currentSchemeFilePath().isEmpty(),
             "漏斗复位后快照位应当清空——否则下一次载入前的执行还会读上一份基目录");
    // 便捷位往返：resolveExecutionPath 走快照位
    pm.setLastFilePath(m_scheme);
    QVERIFY2(ProjectPaths::resolveExecutionPath(QStringLiteral("funnel/t.png"))
                 .endsWith(QStringLiteral("funnel/t.png")),
             "便捷位解析应落到方案目录锚定值");
    pm.setLastFilePath(QString());
}

void ProjectPathsTest::testReviewScenesCounting()
{
    FlowScene scene;
    const QList<FlowScene *> scenes{ &scene };

    // ① 遗传键目录外绝对（ImageReadNode 工厂槽位）
    NodeBase *reader = scene.createNode(NodeBase::IMAGE_ACQUISITION,
                                        QPointF(100, 200), QStringLiteral("读旧外"));
    QVERIFY2(reader != nullptr, "工厂没给读取节点，本腿失去前提");
    reader->setParam(QStringLiteral("filePath"),
                     QDir(QDir::tempPath()).filePath(QStringLiteral("vfp163_outside/r1.png")));

    // ② 遗传键相对形态（手写相对 Param 不经拾取也可能存在）
    NodeBase *reader2 = scene.createNode(NodeBase::IMAGE_ACQUISITION,
                                         QPointF(100, 400), QStringLiteral("读旧相"));
    reader2->setParam(QStringLiteral("filePath"), QStringLiteral("images/rel.png"));

    // ③ 规格键目录外绝对：给共用基节点补一枚 FilePath 规格（模板识别族真形态）
    NodeBase *tpl = scene.createNode(NodeBase::OUTPUT, QPointF(300, 200), QStringLiteral("模板探"));

    // ④ 空参数不计数
    NodeBase *plain = scene.createNode(NodeBase::OUTPUT, QPointF(300, 400), QStringLiteral("空参"));
    plain->setParam(QStringLiteral("filePath"), QString());

    auto *tplHn = qobject_cast<HalconNode *>(tpl);
    QVERIFY2(tplHn != nullptr, "输出工厂槽位不是 HalconNode，本腿失去前提");
    tplHn->registerParams({makeFilePathParam(QStringLiteral("templatePath"), QString(),
                                             QStringLiteral("模板"))});
    tplHn->setParam(QStringLiteral("templatePath"),
                    QDir(QDir::tempPath()).filePath(QStringLiteral("vfp163_outside/tpl.onnx")));

    const ProjectPaths::PathReview review =
        ProjectPaths::reviewScenes(scenes, m_scheme);
    QCOMPARE(review.outsideCount, 2);
    QCOMPARE(review.relativeCount, 1);
    QCOMPARE(review.outsideHits.size(), 2);
    QVERIFY2(review.outsideHits.at(0).paramName == QStringLiteral("filePath")
                 || review.outsideHits.at(1).paramName == QStringLiteral("filePath"),
             "命中条目应携带参数名");
    QVERIFY2(review.outsideHits.at(0).rawPath.contains(QStringLiteral("vfp163_outside")),
             "命中载荷应携带原路径");
}

void ProjectPathsTest::testPathReviewSummaryText()
{
    ProjectPaths::PathReview empty;
    QVERIFY(ProjectPaths::pathReviewSummary(empty).isEmpty());

    ProjectPaths::PathReview some;
    some.outsideCount = 2;
    some.relativeCount = 1;
    ProjectPaths::PathReviewHit hit;
    hit.nodeName = QStringLiteral("n");
    hit.paramName = QStringLiteral("filePath");
    hit.rawPath = QStringLiteral("C:/somewhere/x.png");
    hit.scope = ProjectPaths::PathScope::OutsideSchemeDir;
    some.outsideHits.append(hit);
    const QString text = ProjectPaths::pathReviewSummary(some);
    QVERIFY2(text.contains(QStringLiteral("2 处")), qPrintable(QStringLiteral("总纲句应携带处数：%1").arg(text)));
    QVERIFY2(text.contains(QStringLiteral("相对路径")), "总纲句应把相对形态点名");
}

bool ProjectPathsTest::writeSchemeWithFilePath(const QString &filePathValue)
{
    // 走真写侧的序列化（buildProjectJson）：座里不另写一套拼装，免得与产线形状分叉。
    FlowScene scene;
    NodeBase *reader = scene.createNode(NodeBase::IMAGE_ACQUISITION, QPointF(100, 200),
                                        QStringLiteral("读旧外"));
    if (!reader)
        return false;
    reader->setParam(QStringLiteral("filePath"), filePathValue);
    ProjectManager pm;
    QJsonObject root = pm.buildProjectJson(QList<FlowScene *>{ &scene });
    root.remove(QStringLiteral("runtimeLayout"));   // 座内不碰运行界面布局文件（免得写应用目录）
    QFile file(m_scheme);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray payload = QJsonDocument(root).toJson();
    return file.write(payload) == payload.size();
}

void ProjectPathsTest::testOutsideSchemePathNeedsConfirmation()
{
    // U-201：含方案目录外绝对路径的方案，载入前必须取得一次显式确认；未确认即拒载。
    const QString outside =
        QDir(QDir::tempPath()).filePath(QStringLiteral("vfp201_outside/r1.png"));
    QVERIFY2(writeSchemeWithFilePath(outside), "方案素材落盘失败");

    ProjectManager loader;
    int asked = 0;
    loader.setOutsidePathConfirmer([&asked](const ProjectPaths::PathReview &) {
        ++asked;
        return false;   // 操作员不确认
    });
    QStringList notes;
    QObject::connect(&loader, &ProjectManager::loadNote,
                     [&notes](const QString &note) { notes.append(note); });

    QList<FlowScene *> reopened;
    const bool ok = loader.loadProject(m_scheme, reopened);
    QVERIFY2(!ok, "未确认的目录外绝对路径方案不得载入");
    QCOMPARE(asked, 1);                          // 确认器必须被咨询（不得静默放行）
    QVERIFY2(reopened.isEmpty(), "拒载后不得留半装载的场景清单");
    QVERIFY2(notes.join(QStringLiteral("|")).contains(QStringLiteral("未获确认")),
             qPrintable(QStringLiteral("拒载须留痕：%1").arg(notes.join(QStringLiteral("|")))));
    QVERIFY(loader.lastLoadRefusedForOutsidePaths());
    qDeleteAll(reopened);
}

void ProjectPathsTest::testOutsideSchemePathAllowedAfterConfirm()
{
    // U-201：操作员确认后放行——载入成功，且留痕写明已确认放行。
    const QString outside =
        QDir(QDir::tempPath()).filePath(QStringLiteral("vfp201_outside/r1.png"));
    QVERIFY(writeSchemeWithFilePath(outside));

    ProjectManager loader;
    int asked = 0;
    loader.setOutsidePathConfirmer([&asked](const ProjectPaths::PathReview &review) {
        ++asked;
        return review.outsideCount > 0;   // 操作员看过清单后放行
    });
    QStringList notes;
    QObject::connect(&loader, &ProjectManager::loadNote,
                     [&notes](const QString &note) { notes.append(note); });

    QList<FlowScene *> reopened;
    const bool ok = loader.loadProject(m_scheme, reopened);
    QVERIFY2(ok, "确认后应当放行载入");
    QCOMPARE(asked, 1);
    QVERIFY(!reopened.isEmpty());
    QVERIFY2(notes.join(QStringLiteral("|")).contains(QStringLiteral("已确认放行")),
             qPrintable(QStringLiteral("放行须留痕：%1").arg(notes.join(QStringLiteral("|")))));
    qDeleteAll(reopened);
}

void ProjectPathsTest::testSchemeWithoutOutsidePathSkipsConfirmation()
{
    // 负对照：方案内只有相对形态路径时不得打扰操作员（确认器一次都不能被叫起）。
    QVERIFY(writeSchemeWithFilePath(QStringLiteral("images/rel.png")));

    ProjectManager loader;
    int asked = 0;
    loader.setOutsidePathConfirmer([&asked](const ProjectPaths::PathReview &) {
        ++asked;
        return false;   // 即便这个确认器会拒，也轮不到它说话
    });
    QList<FlowScene *> reopened;
    const bool ok = loader.loadProject(m_scheme, reopened);
    QVERIFY2(ok, "无目录外绝对路径的方案不得被门禁拦下");
    QCOMPARE(asked, 0);
    QVERIFY(!reopened.isEmpty());
    qDeleteAll(reopened);
}

void ProjectPathsTest::testInSchemeJunctionEscapeNeedsConfirmation()
{
    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString outsideFile = outside.filePath(QStringLiteral("payload.bin"));
    QFile payload(outsideFile);
    QVERIFY(payload.open(QIODevice::WriteOnly));
    QCOMPARE(payload.write("payload"), qint64(7));
    payload.close();

    const QString link = m_tmp.filePath(QStringLiteral("linked_assets"));
#ifdef Q_OS_WIN
    const int rc = QProcess::execute(
        QStringLiteral("cmd"),
        {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
         QDir::toNativeSeparators(link), QDir::toNativeSeparators(outside.path())});
    QVERIFY2(rc == 0, "无法创建 junction，路径审查回归用例前提不成立");
    const QString rawPath = QStringLiteral("linked_assets/payload.bin");
#else
    if (!QFile::link(outsideFile, link))
        QSKIP("本机无法创建符号链接，跳过目录内链接路径审查");
    const QString rawPath = QStringLiteral("linked_assets");
#endif

    QCOMPARE(int(ProjectPaths::classifySchemePath(rawPath, m_scheme)),
             int(ProjectPaths::PathScope::EscapedRelative));
    QVERIFY(writeSchemeWithFilePath(rawPath));

    ProjectManager loader;
    QList<FlowScene *> reopened;
    QVERIFY(!loader.loadProject(m_scheme, reopened));
    QVERIFY(loader.lastLoadRefusedForOutsidePaths());
    QVERIFY(reopened.isEmpty());

#ifdef Q_OS_WIN
    QDir().rmdir(link);
#else
    QFile::remove(link);
#endif
}

void ProjectPathsTest::testFailedLoadRestoresSnapshotAndReadonly()
{
    // U-214（r11 第三方复核 P2-9）：快照提交纪律的运行期钉——**成功才提交，失败支回滚**。
    // 场景按复核原述：先成功载入一份带相对路径的方案（快照＝方案目录、明文可编辑），
    // 再依次打开别处的四条失败形状（v1 旧明文打包、口令错误的只读信封、确认拒载、JSON 语法
    // 坏件），每一条退回后断言「基目录快照、只读旗、载入附注」三件都回到原值——
    // 旧行为只收回确认拒载的路径、其余失败支干脆不收回，且确认组两支漏只读旗。
    ProjectPaths::setCurrentSchemeFilePath(QString());   // 座给腿净态（快照位不接上一腿）
    ProjectManager loader;
    loader.setOutsidePathConfirmer([](const ProjectPaths::PathReview &) {
        return false;   // 拒认器：供确认拒载形状用（相对路径方案不会叫起它）
    });
    QList<FlowScene *> opened;

    // 先成功载入一次（带相对路径的明文方案）：给三件立住原值
    QVERIFY2(writeSchemeWithFilePath(QStringLiteral("images/rel.png")), "方案素材落盘失败");
    QVERIFY2(loader.loadProject(m_scheme, opened), "先成功载入一次，为三件立住原值");
    QCOMPARE(opened.size(), 1);
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), m_scheme);
    QVERIFY2(!loader.isReadonlyLoaded(), "明文方案为可编辑：只读旗应清除");
    QVERIFY2(loader.lastIntegrityNote().contains(QStringLiteral("旧明文")),
             "明文载入后附注应写明旧明文");
    qDeleteAll(opened);
    opened.clear();

    // 信封载荷（真写侧序列化；无文件参数 ⇒ 全程不叫确认器）
    FlowScene payloadScene;
    QVERIFY2(payloadScene.createNode(NodeBase::OUTPUT, QPointF(100, 100), QStringLiteral("空载荷")),
             "工厂没给输出节点，本腿失去前提");
    ProjectManager writer;
    QJsonObject envRoot = writer.buildProjectJson(QList<FlowScene *>{ &payloadScene });
    envRoot.remove(QStringLiteral("runtimeLayout"));
    const QByteArray envJson = QJsonDocument(envRoot).toJson();

    // 失败形状①：v1 旧明文打包（integrityMissing 拒收支）
    QByteArray v1;
    v1.append(SchemePackage::kMagic, 4);
    v1.append(static_cast<char>(SchemePackage::kFormatVersion));
    v1.append(static_cast<char>(0x00));
    v1.append(qCompress(envJson));
    const QString legacyPath = m_tmp.filePath(QStringLiteral("legacy-v1.vfp"));
    {
        QFile f(legacyPath);
        QVERIFY2(f.open(QIODevice::WriteOnly), "旧格式方案落盘失败");
        f.write(v1);
        f.close();
    }
    QVERIFY2(!loader.loadProject(legacyPath, opened), "v1 旧明文打包必须被拒收");
    QVERIFY(loader.lastLoadRefusedForIntegrity());
    QVERIFY2(opened.isEmpty(), "拒载后不得留半装载的场景清单");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), m_scheme);   // 锚不得留在被拒文件上
    QVERIFY2(!loader.isReadonlyLoaded(), "只读旗不得被失败的载入改写");
    QVERIFY2(loader.lastIntegrityNote().contains(QStringLiteral("旧明文")),
             "附注描述的是当值方案，失败载入不得清掉它");
    qDeleteAll(opened);
    opened.clear();

    // 成功形状：只读 v2 信封（成功才提交 ⇒ 锚换到信封所在、只读旗立真）
    const QString roEnvelope = m_tmp.filePath(QStringLiteral("readonly.vfp"));
    {
        QFile f(roEnvelope);
        QVERIFY2(f.open(QIODevice::WriteOnly), "只读信封落盘失败");
        f.write(SchemePackage::exportScheme(envJson, QStringLiteral("pw"), true));
        f.close();
    }
    QVERIFY2(loader.loadProject(roEnvelope, opened, QStringLiteral("pw")),
             "带完整性位且口令正确的信封须照常载入");
    QCOMPARE(opened.size(), 1);
    QVERIFY2(loader.isReadonlyLoaded(), "只读打包方案的旗应立真");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), roEnvelope);
    QVERIFY2(loader.lastIntegrityNote().isEmpty(),
             "信封方案的附注应为空（附注描述当值方案的格式，信封不是旧明文）");
    qDeleteAll(opened);
    opened.clear();

    // 失败形状②：口令错误（信封 !ok 分支）
    QVERIFY2(!loader.loadProject(roEnvelope, opened, QStringLiteral("wrong")), "错口令必须被拒");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), roEnvelope);   // 锚回到信封
    QVERIFY2(loader.isReadonlyLoaded(), "只读旗不得被失败的载入清掉");
    QVERIFY2(loader.lastIntegrityNote().isEmpty(),
             "附注回滚到信封原值（空）；失败载入不得注入新附注");
    qDeleteAll(opened);
    opened.clear();

    // 失败形状③：确认拒载（只读旗原值＝真——旧行为两支确认拒载只收路径、漏只读旗）
    const QString outside =
        QDir(QDir::tempPath()).filePath(QStringLiteral("vfp214_outside/x.png"));
    QVERIFY2(writeSchemeWithFilePath(outside), "目录外路径方案落盘失败");
    QVERIFY2(!loader.loadProject(m_scheme, opened), "未确认的目录外绝对路径必须拒");
    QVERIFY(loader.lastLoadRefusedForOutsidePaths());
    QVERIFY2(opened.isEmpty(), "拒载后不得留半装载的场景清单");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), roEnvelope);   // 锚回到信封
    QVERIFY2(loader.isReadonlyLoaded(), "只读旗在确认拒载后也必须回到原值");
    qDeleteAll(opened);
    opened.clear();

    // 失败形状④：JSON 语法坏件（解析失败支）
    const QString junk = m_tmp.filePath(QStringLiteral("junk.vfp"));
    {
        QFile f(junk);
        QVERIFY2(f.open(QIODevice::WriteOnly), "语法坏件落盘失败");
        f.write("{ not json");
        f.close();
    }
    QVERIFY2(!loader.loadProject(junk, opened), "语法坏件必须被拒");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), roEnvelope);
    QVERIFY2(loader.isReadonlyLoaded(), "只读旗不得被解析失败支清掉");
    QVERIFY2(loader.lastIntegrityNote().isEmpty(),
             "附注在三件回滚之列（红臂破坏位落在第一条失败支：integrity 支）");
    qDeleteAll(opened);
    opened.clear();

    ProjectPaths::setCurrentSchemeFilePath(QString());   // 腿尾净态（cleanupTestCase 兜底再清一次）
}

void ProjectPathsTest::testCopiedProjectRelativePathUsesNewAnchor()
{
    // 复现 OP-023 saveReload：旧锚指向 m_tmp，工程复制到子目录且图片随迁。
    // 若明文分支建场景前不切锚，MVS fromJson 会把相对路径解析成 m_tmp 下的绝对路径，
    // 随后按新目录审查即被判为“目录外绝对路径”，无确认器时直接拒载。
    QVERIFY2(writeSchemeWithFilePath(QStringLiteral("images/rel.png")), "源工程写入失败");
    const QString copiedDir = m_tmp.filePath(QStringLiteral("copied"));
    QVERIFY(QDir().mkpath(copiedDir));
    const QString copied = QDir(copiedDir).filePath(QStringLiteral("copied.vfp"));
    QVERIFY(QFile::copy(m_scheme, copied));
    QVERIFY(QDir().mkpath(QDir(copiedDir).filePath(QStringLiteral("images"))));
    QFile image(QDir(copiedDir).filePath(QStringLiteral("images/rel.png")));
    QVERIFY(image.open(QIODevice::WriteOnly));
    const QByteArray png1x1 = QByteArray::fromBase64(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=");
    QCOMPARE(image.write(png1x1), png1x1.size());
    image.close();

    // 模拟“当前仍打开源工程”；用例结束恢复，避免依赖下一条腿的兜底清理。
    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restoreAnchor = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });
    ProjectPaths::setCurrentSchemeFilePath(m_scheme);
    ProjectManager loader;
    int confirmations = 0;
    loader.setOutsidePathConfirmer([&confirmations](const ProjectPaths::PathReview &) {
        ++confirmations;
        return false;   // 本用例期望根本不需要外部路径确认
    });
    QList<FlowScene *> opened;
    QVERIFY2(loader.loadProject(copied, opened), qPrintable(loader.lastIntegrityNote()));
    QCOMPARE(confirmations, 0);
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), copied);
    QCOMPARE(opened.size(), 1);
    auto *mvs = dynamic_cast<MvsImageSourceNode *>(opened.first()->nodes().first());
    QVERIFY(mvs);
    QCOMPARE(mvs->localImageFiles().size(), 1);
    QCOMPARE(mvs->localImageFiles().first(),
             QDir(copiedDir).filePath(QStringLiteral("images/rel.png")));
    qDeleteAll(opened);
}

void ProjectPathsTest::testEscapedRelativeClassifiedAndGated()
{
    // U-215（r11 复核 P1-1② 补形）：相对形态不再一律 RelativeRaw——先按方案目录锚定解析，
    // 解析后仍在方案目录内的照旧 RelativeRaw；逃出去的相对 `..` 形态给 EscapedRelative，
    // 与目录外绝对路径同进确认闸（未确认即拒载，确认后放行）——既有拍板口径在相对形态上同权。
    // 红臂破坏位＝classify 的相对分支撤回（一律 RelativeRaw）——本腿当场红，其余腿不受影响。
    ProjectPaths::setCurrentSchemeFilePath(QString());   // 腿自含净态（快照位不接上一腿）

    // ① 分类断言：目录内相对照旧；`..` 逃逸新类（两条都在腿内，红臂判据自含）
    QCOMPARE(int(ProjectPaths::classifySchemePath(QStringLiteral("images/a.png"), m_scheme)),
             int(ProjectPaths::PathScope::RelativeRaw));
    QCOMPARE(int(ProjectPaths::classifySchemePath(QStringLiteral("../rel_out/x.png"), m_scheme)),
             int(ProjectPaths::PathScope::EscapedRelative));

    // ② 计数与解析落点：逃逸单独计数进 escapedRelativeHits；解析落点在方案目录外
    FlowScene scene;
    NodeBase *reader = scene.createNode(NodeBase::IMAGE_ACQUISITION,
                                        QPointF(100, 100), QStringLiteral("读逃逸"));
    QVERIFY2(reader != nullptr, "工厂没给读取节点，本腿失去前提");
    reader->setParam(QStringLiteral("filePath"), QStringLiteral("../rel_out/x.png"));
    const ProjectPaths::PathReview review =
        ProjectPaths::reviewScenes(QList<FlowScene *>{ &scene }, m_scheme);
    QCOMPARE(review.escapedRelativeCount, 1);
    QCOMPARE(review.outsideCount, 0);
    QCOMPARE(review.relativeCount, 0);
    QVERIFY2(!review.escapedRelativeHits.isEmpty(), "逃逸形态须逐条在案（与目录外绝对同载荷）");
    QCOMPARE(review.escapedRelativeHits.at(0).rawPath, QStringLiteral("../rel_out/x.png"));
    const QString resolved =
        ProjectPaths::resolveSchemePath(QStringLiteral("../rel_out/x.png"), m_scheme);
    const QString expectedDir = QDir::cleanPath(m_tmp.path() + QStringLiteral("/../rel_out"));
    QCOMPARE(QFileInfo(resolved).absolutePath(), expectedDir);   // 解析落点在方案目录之外（逃逸）

    // ③ 载入闸（拒面）：未确认即拒载——清单清空、拒载留痕、拒载原因位立真
    QVERIFY2(writeSchemeWithFilePath(QStringLiteral("../rel_out/x.png")), "方案素材落盘失败");
    ProjectManager loader;
    int asked = 0;
    loader.setOutsidePathConfirmer([&asked](const ProjectPaths::PathReview &) {
        ++asked;
        return false;   // 操作员不确认
    });
    QStringList notes;
    QObject::connect(&loader, &ProjectManager::loadNote,
                     [&notes](const QString &note) { notes.append(note); });
    QList<FlowScene *> opened;
    QVERIFY2(!loader.loadProject(m_scheme, opened), "相对逃逸未确认必须拒载（既有口径同权）");
    QCOMPARE(asked, 1);                          // 确认器必须被咨询（不得静默放行）
    QVERIFY2(opened.isEmpty(), "拒载后不得留半装载的场景清单");
    QVERIFY2(notes.join(QStringLiteral("|")).contains(QStringLiteral("未获确认")),
             qPrintable(QStringLiteral("拒载须留痕：%1").arg(notes.join(QStringLiteral("|")))));
    QVERIFY(loader.lastLoadRefusedForOutsidePaths());
    qDeleteAll(opened);
    opened.clear();

    // ④ 载入闸（放行面）：确认后放行——留痕写明已确认放行
    loader.setOutsidePathConfirmer([](const ProjectPaths::PathReview &) { return true; });
    QVERIFY2(loader.loadProject(m_scheme, opened), "确认后相对逃逸照常放行");
    QVERIFY2(opened.size() == 1, "放行后应接管场景清单");
    QVERIFY2(notes.join(QStringLiteral("|")).contains(QStringLiteral("已确认放行")),
             qPrintable(QStringLiteral("放行须留痕：%1").arg(notes.join(QStringLiteral("|")))));
    qDeleteAll(opened);
    opened.clear();
    ProjectPaths::setCurrentSchemeFilePath(QString());   // 腿尾净态（cleanupTestCase 兜底再清一次）
}

void ProjectPathsTest::testFailedSaveRestoresAnchorAndReadonly()
{
    // U-218（r12 第三方复核 P2-10，写侧同族）：三件套提交纪律的写面运行期钉——
    // 保存的锚与只读旗 commit 成功才提交，失败支（open/短写/commit）零已改状态：
    // 旧行为在写之前就改锚清旗——写失败后相对路径解析指向没写成的目标目录（在跑
    // 流程吃错基目录，P0-1 契约），失败的「另存为」还丢掉 saveProjectInteractive
    // 的只读覆盖守卫。同轮拍板面：导出是分发复制不是另存为——成功导出也不改锚
    // （明示行为变更：旧行为把锚打到导出目录）。
    // 红臂破坏位＝两点合一：saveProject 的早动双行挪回写前＋exportEncryptedProject
    // 恢复读前落锚——两半任一在位，本腿对应断言当场红。
    ProjectPaths::setCurrentSchemeFilePath(QString());   // 座给腿净态（快照位不接上一腿）
    ProjectManager writer;
    FlowScene scene;
    QVERIFY2(scene.createNode(NodeBase::OUTPUT, QPointF(100, 100), QStringLiteral("写面载荷")),
             "工厂没给输出节点，本腿失去前提");
    const QList<FlowScene *> scenes{ &scene };

    // 先成功保存一次：给两件立住原值（锚＝落盘位、明文可编辑——成功尾提交）
    const QString first = m_tmp.filePath(QStringLiteral("write-first.vfp"));
    QVERIFY2(writer.saveProject(first, scenes), "首存必须成功（为两件立原值）");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), first);
    QVERIFY2(!writer.isReadonlyLoaded(), "明文保存的只读旗应清除");

    // 失败形状①（open 支）：目标目录根本不存在——两件不得被失败的保存带走
    const QString missingDir = m_tmp.filePath(QStringLiteral("missing-dir/x.vfp"));
    QVERIFY2(!writer.saveProject(missingDir, scenes), "不存在的目录必须写失败");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), first);
    QVERIFY2(!writer.isReadonlyLoaded(), "open 支失败不得带走锚与旗");

    // 失败形状②（commit 支）：目标位是一个已有目录——临时件可写、终改名失败
    // （文件名压到目录名上在两个平台都改名不了；open 支或 commit 支失败平台而定，
    // 断言只吃「失败＋两件零动」）。
    const QString dirTarget = m_tmp.filePath(QStringLiteral("occupied-dir"));
    QVERIFY2(QDir(dirTarget).mkpath(QStringLiteral(".")), "占位目录造不出，commit 支失去前提");
    QVERIFY2(!writer.saveProject(dirTarget, scenes), "目标位是目录必须写失败");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), first);
    QVERIFY2(!writer.isReadonlyLoaded(), "commit 支失败也不得带走两件");

    // 导出成功（分发复制）：只读信封落盘，锚不动（明示行为变更点——旧行为在此把锚拽到导出件）
    const QString roEnvelope = m_tmp.filePath(QStringLiteral("write-envelope.vfp"));
    QVERIFY2(writer.exportEncryptedProject(roEnvelope, scenes, QStringLiteral("pw"), true),
             "导出必须成功（导出失败支在下一形状）");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), first);
    QVERIFY2(ProjectManager::fileNeedsPassphrase(roEnvelope), "导出件应为加密信封");

    // 失败形状③（导出 open 支）：锚与旗同样零动
    QVERIFY2(!writer.exportEncryptedProject(missingDir, scenes, QStringLiteral("pw"), true),
             "不存在的目录导出必须失败");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), first);
    QVERIFY2(!writer.isReadonlyLoaded(), "失败导出不得改写两件");

    // 复核主述形状：只读方案在役——失败的另存为不得丢掉只读覆盖守卫
    ProjectManager loader;
    QList<FlowScene *> opened;
    QVERIFY2(loader.loadProject(roEnvelope, opened, QStringLiteral("pw")), "只读信封应载入");
    QCOMPARE(opened.size(), 1);
    QVERIFY2(loader.isReadonlyLoaded(), "只读旗应立真");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), roEnvelope);
    qDeleteAll(opened);
    opened.clear();
    QVERIFY2(!loader.saveProject(missingDir, scenes), "失败另存为必须失败");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), roEnvelope);
    QVERIFY2(loader.isReadonlyLoaded(), "失败另存为不得丢掉只读覆盖守卫（旧行为在此清旗）");

    // 成功的另存为（另选路径）：锚换位、旗解除（只读另存语义在册，G-P1-10 的写后解除半）
    const QString second = m_tmp.filePath(QStringLiteral("write-second.vfp"));
    QVERIFY2(loader.saveProject(second, scenes), "另存新路径必须成功");
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), second);
    QVERIFY2(!loader.isReadonlyLoaded(), "另存新路径后旗解除");

    ProjectPaths::setCurrentSchemeFilePath(QString());   // 腿尾净态（cleanupTestCase 兜底再清一次）
}

void ProjectPathsTest::testLockedSavePreservesOriginalProject()
{
    // OP-081：既有方案被其它进程占用（备份/同步/只读查毒）时，再次保存必须失败且
    // 原方案字节原封不动、锚与只读旗不变；解除占用后同一路径保存恢复可用。
#ifdef Q_OS_WIN
    ProjectPaths::setCurrentSchemeFilePath(QString());
    ProjectManager writer;
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(100, 100),
                                      QStringLiteral("锁定保存载荷"));
    QVERIFY2(node != nullptr, "工厂没给输出节点，本腿失去前提");
    const QList<FlowScene *> scenes{ &scene };
    const QString path = m_tmp.filePath(QStringLiteral("locked-save.vfp"));
    QVERIFY2(writer.saveProject(path, scenes), "首存必须成功");
    const QByteArray originalBytes = [&path]() {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }();
    QVERIFY(!originalBytes.isEmpty());

    // 改参数让下一次载荷与首存不同，便于验证失败保存没有把新内容写进旧文件。
    node->setParam(QStringLiteral("sendText"), QStringLiteral("LOCKED-NEW-VALUE"));
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法独占打开既有方案以注入保存失败");
    const bool savedWhileLocked = writer.saveProject(path, scenes);
    CloseHandle(lock);

    QVERIFY2(!savedWhileLocked, "既有方案被占用时保存必须失败，不能假成功");
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), originalBytes);   // 失败保存不得截断/改写既有方案
    }
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), path);
    QVERIFY2(!writer.isReadonlyLoaded(), "失败保存不得改动只读旗");

    // 解除占用后重试：保存成功且内容已更新为包含新参数值的合法方案。
    QVERIFY2(writer.saveProject(path, scenes), "解除占用后保存仍失败");
    QFile after(path);
    QVERIFY(after.open(QIODevice::ReadOnly));
    const QByteArray updatedBytes = after.readAll();
    QVERIFY(updatedBytes != originalBytes);
    QVERIFY(updatedBytes.contains("LOCKED-NEW-VALUE"));
    QJsonDocument updatedDoc = QJsonDocument::fromJson(updatedBytes);
    QVERIFY2(updatedDoc.isObject(), "重存后的方案不是合法 JSON");
    ProjectPaths::setCurrentSchemeFilePath(QString());
#else
    QSKIP("独占文件占用故障注入仅在 Windows 运行");
#endif
}

void ProjectPathsTest::testLockedExportPreservesExistingEnvelope()
{
    // OP-081：既有加密/只读方案包被占用时，再次导出必须失败且原信封字节不变、
    // 导出动作不改锚；解除占用后同路径导出恢复可用。
#ifdef Q_OS_WIN
    ProjectPaths::setCurrentSchemeFilePath(QString());
    ProjectManager writer;
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(100, 100),
                                      QStringLiteral("锁定导出载荷"));
    QVERIFY2(node != nullptr, "工厂没给输出节点，本腿失去前提");
    const QList<FlowScene *> scenes{ &scene };
    const QString path = m_tmp.filePath(QStringLiteral("locked-export.vfp"));
    QVERIFY2(writer.exportEncryptedProject(path, scenes, QStringLiteral("pw"), true),
             "首次导出必须成功");
    QVERIFY2(ProjectManager::fileNeedsPassphrase(path), "导出件应为加密信封");
    const QByteArray originalBytes = [&path]() {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }();
    QVERIFY(!originalBytes.isEmpty());

    node->setParam(QStringLiteral("sendText"), QStringLiteral("EXPORT-NEW-VALUE"));
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法独占打开既有信封以注入导出失败");
    const bool exportedWhileLocked =
        writer.exportEncryptedProject(path, scenes, QStringLiteral("pw2"), true);
    CloseHandle(lock);

    QVERIFY2(!exportedWhileLocked, "既有信封被占用时导出必须失败，不能假成功");
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), originalBytes);   // 失败导出不得截断/改写既有信封
    }
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), QString());

    QVERIFY2(writer.exportEncryptedProject(path, scenes, QStringLiteral("pw2"), true),
             "解除占用后导出仍失败");
    QFile after(path);
    QVERIFY(after.open(QIODevice::ReadOnly));
    const QByteArray updatedBytes = after.readAll();
    QVERIFY(updatedBytes != originalBytes);
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), QString());
    ProjectManager loader;
    QList<FlowScene *> opened;
    QVERIFY2(loader.loadProject(path, opened, QStringLiteral("pw2")), "重导出的信封应可用新口令载入");
    qDeleteAll(opened);
    ProjectPaths::setCurrentSchemeFilePath(QString());
#else
    QSKIP("独占文件占用故障注入仅在 Windows 运行");
#endif
}

void ProjectPathsTest::testOperatorRoleRefusesSaveAndExport()
{
    // OP-083：已登录 Operator 无方案编辑权，直接调用保存/导出入口也须拒绝且不落盘；
    // 此前只查写闸，Operator 登录且闸未开时仍可保存/导出方案。
    ProjectPaths::setCurrentSchemeFilePath(QString());
    ProjectManager writer;
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(100, 100),
                                      QStringLiteral("角色闸门算子"));
    QVERIFY2(node != nullptr, "工厂没给输出节点，本腿失去前提");
    const QList<FlowScene *> scenes{ &scene };
    const QString savePath = m_tmp.filePath(QStringLiteral("operator-save.vfp"));
    const QString exportPath = m_tmp.filePath(QStringLiteral("operator-export.vfp"));
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    session->login(QStringLiteral("op"), QStringLiteral("Operator"));

    QVERIFY2(!writer.saveProject(savePath, scenes), "Operator 角色仍能保存方案");
    QVERIFY2(!writer.exportEncryptedProject(exportPath, scenes, QStringLiteral("pw"), true),
             "Operator 角色仍能导出方案");
    session->logout();

    QVERIFY(!QFile::exists(savePath));
    QVERIFY(!QFile::exists(exportPath));
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), QString());

    // 解除角色限制（登出回到未登录夹具态）后同一入口恢复可用。
    QVERIFY2(writer.saveProject(savePath, scenes), "登出后保存仍失败");
    QVERIFY2(writer.exportEncryptedProject(exportPath, scenes, QStringLiteral("pw"), true),
             "登出后导出仍失败");
    QVERIFY(QFile::exists(savePath));
    QVERIFY(QFile::exists(exportPath));
    ProjectPaths::setCurrentSchemeFilePath(QString());
}

void ProjectPathsTest::testFlowExportGateAndLockedTarget()
{
    // OP-081/OP-083：流程导出必须过写闸与角色闸；既有 .prc 被占用时原子写失败且原文件不变；
    // 导出不改方案锚。此前 MainWindow 直接 QFile 写入并忽略 write 返回值，失败仍记“已导出”。
    ProjectPaths::setCurrentSchemeFilePath(QString());
    ProjectManager writer;
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::OUTPUT, QPointF(100, 100),
                                      QStringLiteral("流程导出算子"));
    QVERIFY2(node != nullptr, "工厂没给输出节点，本腿失去前提");
    auto *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    QScopeGuard sessionReset([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    const QString path = m_tmp.filePath(QStringLiteral("flow-export.prc"));
    QString error;
    QVERIFY2(writer.exportFlowToFile(path, &scene, &error), qPrintable(error));
    QByteArray originalBytes;
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        originalBytes = f.readAll();
    }
    QVERIFY(!originalBytes.isEmpty());
    QVERIFY2(QJsonDocument::fromJson(originalBytes).isObject(), "导出的流程文件不是合法 JSON");

    // 写闸开启：拒绝且不新建目标文件
    const QString blockedPath = m_tmp.filePath(QStringLiteral("flow-export-blocked.prc"));
    session->setWritesBlocked(true);
    error.clear();
    QVERIFY2(!writer.exportFlowToFile(blockedPath, &scene, &error), "写闸下仍能导出流程");
    QVERIFY(!error.isEmpty());
    QVERIFY(!QFile::exists(blockedPath));
    session->setWritesBlocked(false);

    // Operator 登录：拒绝覆盖既有流程文件
    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    error.clear();
    QVERIFY2(!writer.exportFlowToFile(path, &scene, &error), "Operator 角色仍能导出流程");
    QVERIFY(!error.isEmpty());
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), originalBytes);
    }
    session->logout();

    // 空场景拒绝并给出原因
    error.clear();
    QVERIFY2(!writer.exportFlowToFile(path, nullptr, &error), "空场景仍能导出流程");
    QVERIFY(!error.isEmpty());

#ifdef Q_OS_WIN
    HANDLE lock = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
        GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(lock != INVALID_HANDLE_VALUE, "无法独占打开既有流程文件注入导出失败");
    error.clear();
    const bool exportedWhileLocked = writer.exportFlowToFile(path, &scene, &error);
    CloseHandle(lock);
    QVERIFY2(!exportedWhileLocked, "既有流程文件被占用时导出必须失败，不能假成功");
    QVERIFY(!error.isEmpty());
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), originalBytes);
    }
#endif

    QVERIFY2(writer.exportFlowToFile(path, &scene, &error), qPrintable(error));
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), QString());
}

void ProjectPathsTest::testApplyProjectJsonStaysUngated()
{
    // U-219 钉位缺口②（U-216 拍板留档的钉族收口）：内存应用入口 applyProjectJson 维持不进
    // U-201 确认闸——行 216 边界如实登记在先（门禁只装文件载入口：手动打开与崩溃恢复同走
    // loadProjectFile；内存入口不触盘、无方案目录锚，也无生产调用方，测试面在用）。
    // 本腿把该边界钉成行为：目录外绝对路径载荷经内存入口必须放行、确认器不得被叫起、
    // 锚保持原值——三件任何一件变化都是门禁边界的悄悄改写。
    ProjectPaths::setCurrentSchemeFilePath(QString());   // 座给腿净态（快照位不接上一腿）
    ProjectManager loader;
    int confirmCalls = 0;
    loader.setOutsidePathConfirmer([&confirmCalls](const ProjectPaths::PathReview &) {
        ++confirmCalls;
        return false;   // 拒认器：内存入口若被改道进闸且未确认，应用当场失败
    });

    // 内存载荷：目录外绝对路径（真写侧序列化，座内不另拼装免与产线形状分叉）
    FlowScene scene;
    NodeBase *reader = scene.createNode(NodeBase::IMAGE_ACQUISITION, QPointF(100, 200),
                                        QStringLiteral("内存外"));
    QVERIFY2(reader != nullptr, "工厂没给读取节点，本腿失去前提");
    reader->setParam(QStringLiteral("filePath"),
                     QDir(QDir::tempPath()).filePath(QStringLiteral("u219_ungated/abs.png")));
    ProjectManager writer;
    QJsonObject root = writer.buildProjectJson(QList<FlowScene *>{ &scene });
    root.remove(QStringLiteral("runtimeLayout"));   // 座内不碰运行界面布局文件（免得写应用目录）

    QList<FlowScene *> opened;
    QVERIFY2(loader.applyProjectJson(root, opened),
             "内存应用入口应放行（不进 U-201 确认闸——行 216 边界的钉形）");
    QCOMPARE(confirmCalls, 0);
    QCOMPARE(opened.size(), 1);
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), QString());   // 不触盘也无锚
    qDeleteAll(opened);
    opened.clear();
    ProjectPaths::setCurrentSchemeFilePath(QString());   // 腿尾净态（cleanupTestCase 兜底再清一次）
}

// 通信设备建不出来时方案必须整份拒收，且载入前的设备表必须回滚（否则下次保存抹掉条目）。
void ProjectPathsTest::testApplyProjectJsonRejectsUnknownCommDevice()
{
    auto *cm = CommunicationManager::instance();
    auto *gvm = GlobalVariableManager::instance();
    const QString probeName = QStringLiteral("OP012_GLOBAL_ROLLBACK");
    gvm->removeVariable(probeName);
    QVERIFY(gvm->addVariable(probeName, GlobalVariableManager::IntType, 7));
    QVERIFY(gvm->setVariable(probeName, 99));
    const QJsonObject candidateVariables = gvm->toJson();
    QVERIFY(gvm->setVariable(probeName, 7));

    QJsonObject existing;
    existing[QStringLiteral("mode")] = QStringLiteral("Client");
    existing[QStringLiteral("serverIp")] = QStringLiteral("127.0.0.1");
    existing[QStringLiteral("port")] = 1;
    QVERIFY(cm->addDevice(QStringLiteral("O_PROBE"), QStringLiteral("TCP"), existing));
    const QJsonObject before = cm->toJson();

    QJsonArray devices;
    QJsonObject bad;
    bad[QStringLiteral("name")] = QStringLiteral("BAD_DEV");
    bad[QStringLiteral("type")] = QStringLiteral("NO_SUCH_TYPE");
    devices.append(bad);
    QJsonObject comm;
    comm[QStringLiteral("devices")] = devices;
    comm[QStringLiteral("receiveEvents")] = QJsonArray{};
    comm[QStringLiteral("sendEvents")] = QJsonArray{};
    QJsonArray scenes;
    scenes.append(QJsonObject());
    QJsonObject root;
    root[QStringLiteral("scenes")] = scenes;
    root[QStringLiteral("globalVariables")] = candidateVariables;
    root[QStringLiteral("communication")] = comm;

    ProjectManager pm;
    QJsonObject globalsBefore;
    QVERIFY(pm.snapshotGlobals(globalsBefore));
    QList<FlowScene *> loaded;
    QVERIFY2(!pm.applyProjectJson(root, loaded), "通信设备建不出来必须拒收整份方案");
    QVERIFY(loaded.isEmpty());              // 失败时候选场景不得交给调用方
    QCOMPARE(gvm->getVariable(probeName).toInt(), 7); // 前序全局字段必须整组回滚
    QCOMPARE(cm->toJson(), before);   // fromJson 先清空现场设备，失败须整组回滚
    QJsonObject globalsAfter;
    QVERIFY(pm.snapshotGlobals(globalsAfter));
    QCOMPARE(globalsAfter, globalsBefore);
    gvm->removeVariable(probeName);
    cm->removeDevice(QStringLiteral("O_PROBE"));
}

void ProjectPathsTest::testGlobalSnapshotRollback()
{
    // 全局配置只在旧执行器停稳后提交；提交失败时仍须整组复原。
    auto *gvm = GlobalVariableManager::instance();
    gvm->removeVariable(QStringLiteral("U220_ROLLBACK_PROBE"));
    QVERIFY(gvm->addVariable(QStringLiteral("U220_ROLLBACK_PROBE"),
                             GlobalVariableManager::IntType, 7));
    ProjectManager pm;
    QJsonObject before;
    QVERIFY(pm.snapshotGlobals(before));
    QVERIFY2(before.contains(QStringLiteral("globalVariables")), "快照应含全局变量表");

    // 模拟新方案已把该变量改成别的值
    QVERIFY(gvm->setVariable(QStringLiteral("U220_ROLLBACK_PROBE"), 99));
    QCOMPARE(gvm->getVariable(QStringLiteral("U220_ROLLBACK_PROBE")).toInt(), 99);

    QVERIFY2(pm.restoreGlobals(before), "回滚应成功");
    QCOMPARE(gvm->getVariable(QStringLiteral("U220_ROLLBACK_PROBE")).toInt(), 7);
    gvm->removeVariable(QStringLiteral("U220_ROLLBACK_PROBE"));
}

void ProjectPathsTest::testCommitGlobalsFailureRollsBack()
{
    auto *gvm = GlobalVariableManager::instance();
    const QString probeName = QStringLiteral("OP012_COMMIT_ROLLBACK");
    gvm->removeVariable(probeName);
    QVERIFY(gvm->addVariable(probeName, GlobalVariableManager::IntType, 7));

    QVERIFY(gvm->setVariable(probeName, 99));
    const QJsonObject candidateVariables = gvm->toJson();
    QVERIFY(gvm->setVariable(probeName, 7));

    QJsonArray devices;
    devices.append(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("OP012_BAD_DEVICE")},
        {QStringLiteral("type"), QStringLiteral("NO_SUCH_TYPE")}
    });
    const QJsonObject communication{{QStringLiteral("devices"), devices},
                                    {QStringLiteral("receiveEvents"), QJsonArray{}},
                                    {QStringLiteral("sendEvents"), QJsonArray{}}};
    const QJsonArray scenes{QJsonObject{}};
    const QJsonObject root{
        {QStringLiteral("schemaVersion"), 2},
        {QStringLiteral("scenes"), scenes},
        {QStringLiteral("globalVariables"), candidateVariables},
        {QStringLiteral("communication"), communication}
    };

    const QString path = m_tmp.filePath(QStringLiteral("commit_failure.vfp"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray payload = QJsonDocument(root).toJson();
    QCOMPARE(file.write(payload), qint64(payload.size()));
    file.close();

    ProjectManager loader;
    QJsonObject globalsBefore;
    QVERIFY(loader.snapshotGlobals(globalsBefore));
    QList<FlowScene *> loaded;
    QVERIFY(loader.loadProject(path, loaded));
    QCOMPARE(loaded.size(), 1);
    QVERIFY(loader.commitLoadedGlobals() == false);

    QJsonObject globalsAfter;
    QVERIFY(loader.snapshotGlobals(globalsAfter));
    QCOMPARE(globalsAfter, globalsBefore);
    QCOMPARE(gvm->getVariable(probeName).toInt(), 7);

    qDeleteAll(loaded);
    gvm->removeVariable(probeName);
}

void ProjectPathsTest::loadProjectRejectsNonObjectGlobalSections()
{
    // OP-081：方案文件里显式存在但类型不是对象的全局段（如 "globalVariables":"bad"）
    // 此前经 toObject() 变空对象后清空变量表/通信/标定等还报成功；现在必须拒绝提交并保留现场配置。
    auto *gvm = GlobalVariableManager::instance();
    const QString probeName = QStringLiteral("OP124_KEEP_VAR");
    gvm->removeVariable(probeName);
    const auto cleanup = qScopeGuard([gvm, probeName] {
        gvm->removeVariable(probeName);
    });
    QVERIFY(gvm->addVariable(probeName, GlobalVariableManager::IntType, 7));

    const QStringList badSections = {
        QStringLiteral("globalVariables"), QStringLiteral("communication"),
        QStringLiteral("globalTriggers"), QStringLiteral("heartbeat"),
        QStringLiteral("calibrations"), QStringLiteral("cameras")};
    const QString path = m_tmp.filePath(QStringLiteral("non_object_globals.vfp"));
    for (const QString &section : badSections) {
        const QJsonObject root{
            {QStringLiteral("schemaVersion"), 2},
            {QStringLiteral("scenes"), QJsonArray{QJsonObject{}}},
            {section, QStringLiteral("not-an-object")}
        };
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray payload = QJsonDocument(root).toJson();
        QCOMPARE(file.write(payload), qint64(payload.size()));
        file.close();

        ProjectManager loader;
        QList<FlowScene *> loaded;
        QVERIFY2(loader.loadProject(path, loaded), qPrintable(section));
        QVERIFY2(!loader.commitLoadedGlobals(), qPrintable(section));
        QVERIFY2(gvm->variableExists(probeName), qPrintable(section));
        QCOMPARE(gvm->getVariable(probeName).toInt(), 7);
        qDeleteAll(loaded);
    }

    // 项目未上线：不做旧格式兼容。段存在时内层数组键缺失或类型错误都必须拒绝并保留现场。
    QVector<QPair<QString, QJsonObject>> badInnerSections = {
        {QStringLiteral("globalVariables"), QJsonObject{}},
        {QStringLiteral("globalVariables"),
         QJsonObject{{QStringLiteral("variables"), QStringLiteral("bad")}}},
        {QStringLiteral("communication"), QJsonObject{}},
        {QStringLiteral("communication"),
         QJsonObject{{QStringLiteral("devices"), 1}}},
        {QStringLiteral("cameras"), QJsonObject{}},
        {QStringLiteral("cameras"),
         QJsonObject{{QStringLiteral("cameras"), QStringLiteral("bad")}}},
        // 心跳/触发段缺内层数组或类型错误：fromJson 先清空容器再读空数组，不得静默成功
        {QStringLiteral("heartbeat"), QJsonObject{}},
        {QStringLiteral("heartbeat"),
         QJsonObject{{QStringLiteral("heartbeats"), QStringLiteral("bad")}}},
        {QStringLiteral("globalTriggers"), QJsonObject{}},
        {QStringLiteral("globalTriggers"),
         QJsonObject{{QStringLiteral("triggers"), 1}}},
        // 通信事件数组缺失或类型错误：fromJson 会清空既有收发事件且不触发回滚
        {QStringLiteral("communication"),
         QJsonObject{{QStringLiteral("devices"), QJsonArray{}}}},
        {QStringLiteral("communication"),
         QJsonObject{{QStringLiteral("devices"), QJsonArray{}},
                     {QStringLiteral("receiveEvents"), QStringLiteral("bad")},
                     {QStringLiteral("sendEvents"), QJsonArray{}}}},
        {QStringLiteral("communication"),
         QJsonObject{{QStringLiteral("devices"), QJsonArray{}},
                     {QStringLiteral("receiveEvents"), QJsonArray{}},
                     {QStringLiteral("sendEvents"), 2}}},
        // 数组元素不是对象：不得被各管理器静默跳过/当成空条目
        {QStringLiteral("globalVariables"),
         QJsonObject{{QStringLiteral("variables"), QJsonArray{42}}}},
        {QStringLiteral("communication"),
         QJsonObject{{QStringLiteral("devices"), QJsonArray{QStringLiteral("x")}},
                     {QStringLiteral("receiveEvents"), QJsonArray{}},
                     {QStringLiteral("sendEvents"), QJsonArray{}}}},
        {QStringLiteral("cameras"),
         QJsonObject{{QStringLiteral("cameras"), QJsonArray{1}}}},
        // 变量条目缺 name：会被插成空名变量并覆盖同名键
        {QStringLiteral("globalVariables"),
         QJsonObject{{QStringLiteral("variables"),
                      QJsonArray{QJsonObject{{QStringLiteral("type"), 1},
                                             {QStringLiteral("value"), 5}}}}}},
        // 变量条目 type 越界：非法枚举不得流进 UI/执行侧
        {QStringLiteral("globalVariables"),
         QJsonObject{{QStringLiteral("variables"),
                      QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("x")},
                                             {QStringLiteral("type"), 99}}}}}},
        // 相机条目 params 类型错误：fromJson 会把曝光/增益/分辨率等静默清零
        {QStringLiteral("cameras"),
         QJsonObject{{QStringLiteral("cameras"),
                      QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("Camera1")},
                                             {QStringLiteral("deviceName"), QString()},
                                             {QStringLiteral("params"), QStringLiteral("bad")}}}}}},
        // 通信设备条目 config 类型错误：addDevice 会拿到空配置并静默丢参数
        {QStringLiteral("communication"),
         QJsonObject{{QStringLiteral("devices"),
                      QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("d")},
                                             {QStringLiteral("type"), QStringLiteral("TCP")},
                                             {QStringLiteral("config"), QStringLiteral("bad")}}}},
                     {QStringLiteral("receiveEvents"), QJsonArray{}},
                     {QStringLiteral("sendEvents"), QJsonArray{}}}},
        // 变量重名：后者会覆盖前者
        {QStringLiteral("globalVariables"),
         QJsonObject{{QStringLiteral("variables"),
                      QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("x")},
                                             {QStringLiteral("type"), 0}},
                                 QJsonObject{{QStringLiteral("name"), QStringLiteral("x")},
                                             {QStringLiteral("type"), 1}}}}}},
    };
    // 相机 params 用例：字段类型错误 / 负曝光 / 宽度超 int 范围
    {
        QJsonObject base;
        base[QStringLiteral("exposureTime")] = 100.0;
        base[QStringLiteral("gain")] = 0.0;
        base[QStringLiteral("frameRate")] = 30.0;
        base[QStringLiteral("width")] = 1280;
        base[QStringLiteral("height")] = 1024;
        base[QStringLiteral("pixelFormat")] = QStringLiteral("Mono8");
        base[QStringLiteral("triggerMode")] = QStringLiteral("Off");
        base[QStringLiteral("triggerSource")] = QString();
        auto appendCameraCase = [&badInnerSections](const QJsonObject &paramsObj) {
            QJsonObject cameraObj;
            cameraObj[QStringLiteral("name")] = QStringLiteral("Camera1");
            cameraObj[QStringLiteral("deviceName")] = QString();
            cameraObj[QStringLiteral("params")] = paramsObj;
            badInnerSections.append(
                {QStringLiteral("cameras"),
                 QJsonObject{{QStringLiteral("cameras"), QJsonArray{cameraObj}}}});
        };
        QJsonObject wrongType = base;
        wrongType[QStringLiteral("exposureTime")] = QStringLiteral("100");
        appendCameraCase(wrongType);
        QJsonObject negativeExposure = base;
        negativeExposure[QStringLiteral("exposureTime")] = -1.0;
        appendCameraCase(negativeExposure);
        QJsonObject hugeWidth = base;
        hugeWidth[QStringLiteral("width")] = 1e300;
        appendCameraCase(hugeWidth);
        QJsonObject fractionalWidth = base;
        fractionalWidth[QStringLiteral("width")] = 12.5;
        appendCameraCase(fractionalWidth);
        // 相机重名会被后一条覆盖；未注册名称会被 fromJson 静默跳过
        auto makeCamera = [&base](const QString &name) {
            QJsonObject cameraObj;
            cameraObj[QStringLiteral("name")] = name;
            cameraObj[QStringLiteral("deviceName")] = QString();
            cameraObj[QStringLiteral("params")] = base;
            return cameraObj;
        };
        badInnerSections.append(
            {QStringLiteral("cameras"),
             QJsonObject{{QStringLiteral("cameras"),
                          QJsonArray{makeCamera(QStringLiteral("Camera1")),
                                     makeCamera(QStringLiteral("Camera1"))}}}});
        badInnerSections.append(
            {QStringLiteral("cameras"),
             QJsonObject{{QStringLiteral("cameras"),
                          QJsonArray{makeCamera(QStringLiteral("Camera99"))}}}});
    }
    badInnerSections.append(
        {QStringLiteral("communication"),
         QJsonObject{{QStringLiteral("devices"), QJsonArray{}},
                     {QStringLiteral("receiveEvents"), QJsonArray{}},
                     {QStringLiteral("sendEvents"), QJsonArray{}},
                     {QStringLiteral("responseConfig"), QStringLiteral("bad")}}});
    {
        // config 值为嵌套数组：设备侧 toInt() 会静默读成 0
        QJsonObject devConfig;
        devConfig[QStringLiteral("port")] = QJsonArray{1234};
        QJsonObject devEntry;
        devEntry[QStringLiteral("name")] = QStringLiteral("d");
        devEntry[QStringLiteral("type")] = QStringLiteral("TCP");
        devEntry[QStringLiteral("config")] = devConfig;
        badInnerSections.append(
            {QStringLiteral("communication"),
             QJsonObject{{QStringLiteral("devices"), QJsonArray{devEntry}},
                         {QStringLiteral("receiveEvents"), QJsonArray{}},
                         {QStringLiteral("sendEvents"), QJsonArray{}}}});
    }
    {
        // 接收事件缺 id：会以空名键进事件表
        QJsonObject recvEntry;
        recvEntry[QStringLiteral("deviceName")] = QStringLiteral("d");
        QJsonObject commWithBadRecv;
        commWithBadRecv[QStringLiteral("devices")] = QJsonArray{};
        commWithBadRecv[QStringLiteral("receiveEvents")] = QJsonArray{recvEntry};
        commWithBadRecv[QStringLiteral("sendEvents")] = QJsonArray{};
        badInnerSections.append({QStringLiteral("communication"), commWithBadRecv});

        // 心跳条目为空对象：会建出空 deviceName 条目
        QJsonObject heartbeatSection;
        heartbeatSection[QStringLiteral("heartbeats")] = QJsonArray{QJsonObject{}};
        badInnerSections.append({QStringLiteral("heartbeat"), heartbeatSection});

        // 触发条目不是对象：会被自动编号成幽灵触发
        QJsonObject triggerSection;
        triggerSection[QStringLiteral("triggers")] = QJsonArray{42};
        badInnerSections.append({QStringLiteral("globalTriggers"), triggerSection});

        // 触发 type 越界：会被静默归入事件触发
        QJsonObject triggerBadType;
        triggerBadType[QStringLiteral("triggers")] =
            QJsonArray{QJsonObject{{QStringLiteral("type"), 9}}};
        badInnerSections.append({QStringLiteral("globalTriggers"), triggerBadType});

        // 触发 enabled 类型错误：会被 toBool() 静默读成默认值
        QJsonObject triggerBadEnabled;
        triggerBadEnabled[QStringLiteral("triggers")] =
            QJsonArray{QJsonObject{{QStringLiteral("type"), 0},
                                   {QStringLiteral("enabled"), QStringLiteral("yes")}}};
        badInnerSections.append({QStringLiteral("globalTriggers"), triggerBadEnabled});

        // 接收事件 type 越界（设备已声明，确保走到 type 判据）
        QJsonObject badEvent;
        badEvent[QStringLiteral("id")] = QStringLiteral("e1");
        badEvent[QStringLiteral("deviceName")] = QStringLiteral("d");
        badEvent[QStringLiteral("type")] = 9;
        QJsonObject commBadEvent;
        commBadEvent[QStringLiteral("devices")] =
            QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("d")},
                                   {QStringLiteral("type"), QStringLiteral("TCP")},
                                   {QStringLiteral("config"),
                                    QJsonObject{{QStringLiteral("serverIp"), QStringLiteral("127.0.0.1")},
                                                {QStringLiteral("port"), 0}}}}};
        commBadEvent[QStringLiteral("receiveEvents")] = QJsonArray{badEvent};
        commBadEvent[QStringLiteral("sendEvents")] = QJsonArray{};
        badInnerSections.append({QStringLiteral("communication"), commBadEvent});

        // 事件 enabled 类型错误：会被 toBool() 静默读成默认值
        QJsonObject badEnabledEvent;
        badEnabledEvent[QStringLiteral("id")] = QStringLiteral("e2");
        badEnabledEvent[QStringLiteral("deviceName")] = QStringLiteral("d");
        badEnabledEvent[QStringLiteral("type")] = 0;
        badEnabledEvent[QStringLiteral("enabled")] = QStringLiteral("yes");
        QJsonObject commBadEnabled;
        commBadEnabled[QStringLiteral("devices")] =
            QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("d")},
                                   {QStringLiteral("type"), QStringLiteral("TCP")},
                                   {QStringLiteral("config"), QJsonObject{}}}};
        commBadEnabled[QStringLiteral("receiveEvents")] = QJsonArray{badEnabledEvent};
        commBadEnabled[QStringLiteral("sendEvents")] = QJsonArray{};
        badInnerSections.append({QStringLiteral("communication"), commBadEnabled});

        // responseConfig 内部：段不是对象 / 字段类型错误
        QJsonObject respBadSection;
        respBadSection[QStringLiteral("devices")] = QJsonArray{};
        respBadSection[QStringLiteral("receiveEvents")] = QJsonArray{};
        respBadSection[QStringLiteral("sendEvents")] = QJsonArray{};
        respBadSection[QStringLiteral("responseConfig")] =
            QJsonObject{{QStringLiteral("schemeLoad"), 1}};
        badInnerSections.append({QStringLiteral("communication"), respBadSection});
        QJsonObject respBadField;
        respBadField[QStringLiteral("devices")] = QJsonArray{};
        respBadField[QStringLiteral("receiveEvents")] = QJsonArray{};
        respBadField[QStringLiteral("sendEvents")] = QJsonArray{};
        respBadField[QStringLiteral("responseConfig")] = QJsonObject{
            {QStringLiteral("flowControl"),
             QJsonObject{{QStringLiteral("enabled"), QStringLiteral("yes")}}}};
        badInnerSections.append({QStringLiteral("communication"), respBadField});
        // responseConfig 语义：启用段指向未声明设备 / delaySec 越界（负数或过大）
        QJsonObject respGhostDevice;
        respGhostDevice[QStringLiteral("devices")] =
            QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("d")},
                                   {QStringLiteral("type"), QStringLiteral("TCP")},
                                   {QStringLiteral("config"), QJsonObject{}}}};
        respGhostDevice[QStringLiteral("receiveEvents")] = QJsonArray{};
        respGhostDevice[QStringLiteral("sendEvents")] = QJsonArray{};
        respGhostDevice[QStringLiteral("responseConfig")] = QJsonObject{
            {QStringLiteral("schemeLoad"),
             QJsonObject{{QStringLiteral("enabled"), true},
                         {QStringLiteral("device"), QStringLiteral("GHOST_DEVICE")}}}};
        badInnerSections.append({QStringLiteral("communication"), respGhostDevice});
        QJsonObject respBadDelay;
        respBadDelay[QStringLiteral("devices")] =
            QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("d")},
                                   {QStringLiteral("type"), QStringLiteral("TCP")},
                                   {QStringLiteral("config"), QJsonObject{}}}};
        respBadDelay[QStringLiteral("receiveEvents")] = QJsonArray{};
        respBadDelay[QStringLiteral("sendEvents")] = QJsonArray{};
        respBadDelay[QStringLiteral("responseConfig")] = QJsonObject{
            {QStringLiteral("schemeLoad"),
             QJsonObject{{QStringLiteral("enabled"), false},
                         {QStringLiteral("delaySec"), 9999}}}};
        badInnerSections.append({QStringLiteral("communication"), respBadDelay});

        // 心跳/接收事件指向未声明设备：永远发不出去/收不到
        QJsonObject hbGhost;
        hbGhost[QStringLiteral("deviceName")] = QStringLiteral("ghost");
        QJsonObject heartbeatGhost;
        heartbeatGhost[QStringLiteral("heartbeats")] = QJsonArray{hbGhost};
        badInnerSections.append({QStringLiteral("heartbeat"), heartbeatGhost});

        QJsonObject recvGhost;
        recvGhost[QStringLiteral("id")] = QStringLiteral("e1");
        recvGhost[QStringLiteral("deviceName")] = QStringLiteral("ghost");
        QJsonObject commGhost;
        commGhost[QStringLiteral("devices")] = QJsonArray{};
        commGhost[QStringLiteral("receiveEvents")] = QJsonArray{recvGhost};
        commGhost[QStringLiteral("sendEvents")] = QJsonArray{};
        badInnerSections.append({QStringLiteral("communication"), commGhost});
    }
    QStringList innerProblems;
    for (const auto &item : badInnerSections) {
        const QJsonObject root{
            {QStringLiteral("schemaVersion"), 2},
            {QStringLiteral("scenes"), QJsonArray{QJsonObject{}}},
            {item.first, item.second}
        };
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray payload = QJsonDocument(root).toJson();
        QCOMPARE(file.write(payload), qint64(payload.size()));
        file.close();

        ProjectManager loader;
        QList<FlowScene *> loaded;
        if (!loader.loadProject(path, loaded)) {
            innerProblems << item.first + QStringLiteral(": loadProject");
            qDeleteAll(loaded);
            continue;
        }
        if (loader.commitLoadedGlobals())
            innerProblems << item.first + QStringLiteral(": commit 未被拒绝");
        if (!gvm->variableExists(probeName) || gvm->getVariable(probeName).toInt() != 7)
            innerProblems << item.first + QStringLiteral(": 现场变量被清/改");
        qDeleteAll(loaded);
    }
    QVERIFY2(innerProblems.isEmpty(), qPrintable(innerProblems.join(QStringLiteral("; "))));
    ProjectPaths::setCurrentSchemeFilePath(QString());
}

void ProjectPathsTest::testRuntimeLayoutFailuresAbortCommit()
{
    auto *gvm = GlobalVariableManager::instance();
    auto *cameraManager = GlobalCameraManager::instance();
    const QString probeName = QStringLiteral("OP012_LAYOUT_ROLLBACK");
    gvm->removeVariable(probeName);
    auto cleanupProbe = qScopeGuard([gvm, probeName] {
        gvm->removeVariable(probeName);
    });
    QVERIFY(gvm->addVariable(probeName, GlobalVariableManager::IntType, 7));
    QVERIFY(gvm->setVariable(probeName, 99));
    const QJsonObject candidateVariables = gvm->toJson();
    QVERIFY(gvm->setVariable(probeName, 7));
    QVERIFY(!cameraManager->getCameraHandle(QStringLiteral("Camera1")));
    const QJsonObject camerasBefore = cameraManager->toJson();
    QJsonArray candidateCameraEntries = camerasBefore.value(QStringLiteral("cameras")).toArray();
    bool foundCamera = false;
    for (qsizetype index = 0; index < candidateCameraEntries.size(); ++index) {
        QJsonObject camera = candidateCameraEntries.at(index).toObject();
        if (camera.value(QStringLiteral("name")).toString() != QStringLiteral("Camera1"))
            continue;
        camera.insert(QStringLiteral("deviceName"), QStringLiteral("OP012_FAKE_CAMERA"));
        candidateCameraEntries.replace(index, camera);
        foundCamera = true;
        break;
    }
    QVERIFY(foundCamera);
    const QJsonObject candidateCameras{{QStringLiteral("cameras"), candidateCameraEntries}};

    const QString layoutPath = QDir(QCoreApplication::applicationDirPath())
                                   .filePath(QStringLiteral("runtime_interface.json"));
    const QString layoutBackup = m_tmp.filePath(QStringLiteral("runtime_interface.backup"));
    const QFileInfo originalInfo(layoutPath);
    QVERIFY2(!originalInfo.exists() || originalInfo.isFile(),
             "layout fault injection requires an absent file or an existing regular file");
    bool movedOriginal = false;
    bool injectedDirectory = false;
    auto cleanupLayout = qScopeGuard([&] {
        if (injectedDirectory)
            QDir().rmdir(layoutPath);
        if (movedOriginal)
            QFile::rename(layoutBackup, layoutPath);
    });
    if (originalInfo.exists()) {
        QVERIFY(QFile::rename(layoutPath, layoutBackup));
        movedOriginal = true;
    }

    RuntimeInterface layout;
    QJsonObject badStringTrigger{
        {QStringLiteral("id"), QStringLiteral("trg_op012_invalid")},
        {QStringLiteral("type"), 0},
        {QStringLiteral("triggerSource"), QString()},
        {QStringLiteral("flowName"), QStringLiteral("FixtureFlow")}
    };
    const QJsonObject root{
        {QStringLiteral("schemaVersion"), 2},
        {QStringLiteral("scenes"), QJsonArray{QJsonObject{}}},
        {QStringLiteral("globalVariables"), candidateVariables},
        {QStringLiteral("cameras"), candidateCameras},
        {QStringLiteral("globalTriggers"),
         QJsonObject{{QStringLiteral("triggers"), QJsonArray{badStringTrigger}}}},
        {QStringLiteral("runtimeLayout"),
         QString::fromUtf8(QJsonDocument(layout.toJson()).toJson(QJsonDocument::Compact))}
    };

    const QString projectPath = m_tmp.filePath(QStringLiteral("layout_failure.vfp"));
    QFile projectFile(projectPath);
    QVERIFY(projectFile.open(QIODevice::WriteOnly));
    const QByteArray payload = QJsonDocument(root).toJson();
    QCOMPARE(projectFile.write(payload), qint64(payload.size()));
    projectFile.close();

    ProjectManager loader;
    QJsonObject globalsBefore;
    QVERIFY(loader.snapshotGlobals(globalsBefore));
    QList<FlowScene *> loaded;
    QVERIFY(loader.loadProject(projectPath, loaded));
    QCOMPARE(loaded.size(), 1);

    QVERIFY(QDir().mkdir(layoutPath));
    injectedDirectory = true;
    QVERIFY(!loader.commitLoadedGlobals());
    QCOMPARE(gvm->getVariable(probeName).toInt(), 7);
    QVERIFY(QDir().rmdir(layoutPath));
    injectedDirectory = false;

    bool cameraUnchangedAtWriteFailure = false;
    const auto connection = connect(
        &loader, &ProjectManager::loadNote, &loader,
        [&](const QString &note) {
            if (note.contains(QStringLiteral("触发条目未装进表"))) {
                injectedDirectory = QDir().mkdir(layoutPath);
            } else if (note.contains(QStringLiteral("运行界面布局文件未能完整写入")) ||
                       note.contains(QStringLiteral("无法打开运行界面布局文件"))) {
                cameraUnchangedAtWriteFailure = cameraManager->toJson() == camerasBefore;
                if (injectedDirectory) {
                    QDir().rmdir(layoutPath);
                    injectedDirectory = false;
                }
            }
        });
    QVERIFY(!loader.commitLoadedGlobals());
    disconnect(connection);
    QVERIFY(cameraUnchangedAtWriteFailure);
    QVERIFY(!injectedDirectory);
    QVERIFY(!QFileInfo::exists(layoutPath));
    QCOMPARE(gvm->getVariable(probeName).toInt(), 7);

    QJsonObject globalsAfter;
    QVERIFY(loader.snapshotGlobals(globalsAfter));
    QCOMPARE(globalsAfter, globalsBefore);
    qDeleteAll(loaded);
}

void ProjectPathsTest::testGlobalsAppliedOnlyAfterExplicitCommit()
{
    // P1-3：loadProject 只读解析，不能立刻改全局变量（更不能强关相机）；
    // 调用方确认旧执行器停稳后 commitLoadedGlobals() 才提交。
    auto *gvm = GlobalVariableManager::instance();
    gvm->removeVariable(QStringLiteral("Q_COMMIT_PROBE"));
    QVERIFY(gvm->addVariable(QStringLiteral("Q_COMMIT_PROBE"),
                             GlobalVariableManager::IntType, 99));
    FlowScene scene;
    QList<FlowScene *> one{ &scene };
    ProjectManager writer;
    const QString path = m_tmp.filePath(QStringLiteral("q_commit.vfp"));
    QVERIFY2(writer.saveProject(path, one), "写方案失败");
    QVERIFY(gvm->setVariable(QStringLiteral("Q_COMMIT_PROBE"), 7));   // 内存里是旧方案的值

    ProjectManager loader;
    QList<FlowScene *> loaded;
    QVERIFY2(loader.loadProject(path, loaded), "加载方案失败");
    QCOMPARE(gvm->getVariable(QStringLiteral("Q_COMMIT_PROBE")).toInt(), 7);
    QVERIFY2(loader.commitLoadedGlobals(), "提交全局配置失败");
    QCOMPARE(gvm->getVariable(QStringLiteral("Q_COMMIT_PROBE")).toInt(), 99);

    gvm->removeVariable(QStringLiteral("Q_COMMIT_PROBE"));
    qDeleteAll(loaded);
}

void ProjectPathsTest::testApplyWithoutCalibrationsClearsStale()
{
    auto *calib = CalibrationManager::instance();
    QVERIFY(calib->setHomography(QStringLiteral("STALE_X1"), QVector<double>(9, 1.0)));
    QVERIFY(calib->hasHomography(QStringLiteral("STALE_X1")));

    QJsonArray scenes;
    scenes.append(QJsonObject());   // buildScenesFromJson 要求至少一条场景
    QJsonObject root;
    root[QStringLiteral("scenes")] = scenes;   // 无 calibrations 字段（旧项目文件）
    QList<FlowScene *> loaded;
    ProjectManager pm;
    QVERIFY(pm.applyProjectJson(root, loaded));
    QVERIFY2(!calib->hasHomography(QStringLiteral("STALE_X1")),
             "载入不含标定的方案必须先清空单例，不能把旧标定写进新方案");
}

QTEST_MAIN(ProjectPathsTest)
#include "project_paths_test.moc"
