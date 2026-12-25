#include "ProjectManager.h"
#include "SchemePackage.h"
#include "FlowScene.h"
#include "NodeBase.h"
#include "Connection.h"
#include "Port.h"
#include "NodeRegistry.h"
#include "GlobalVariableManager.h"
#include "GlobalCameraManager.h"
#include "CommunicationManager.h"
#include "BytePackLayout.h"   // OP-010：载入期字节布局诊断
#include "GlobalTriggerManager.h"
#include "HeartbeatManager.h"
#include "CalibrationManager.h"
#include "AppLog.h"
#include "SessionManager.h"
#include "RuntimeInterface.h"
#include "GraphDocument.h"
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonParseError>
#include <QSaveFile>
#include <QSet>
#include <QFileDialog>
#include <QMessageBox>
#include <QWidget>
#include <cmath>
#include <limits>

namespace {
/// 运行界面布局文件（与 RuntimeInterfaceDesigner::defaultLayoutPath 一致）
QString runtimeLayoutPath()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/runtime_interface.json");
}

/// 方案文件结构版本。1 = 早期无 typeId 的版本；2 = 写入节点注册表 typeId（可自描述）。
constexpr int kProjectSchemaVersion = 2;
const QString kTypeIdKey = QStringLiteral("typeId");

/// 写操作闸（A1-①）：出厂默认口令仍在使用时，方案落盘一律拒绝。
/// 返回非空即为拒绝理由（可直接展示给用户）；返回空串表示放行。
/// 为什么落在持久化层而不是只做菜单灰化：灰化只是"提示不能点"，快捷键、
/// 后续新增的调用点、脚本入口都能绕开它；写在真正落盘的那一处才是 fail-closed。
/// 判据与文案本身不在这儿定义（W-1）：用户表写入与菜单可用态要讲同一个理由，
/// 所以唯一出处是 SessionManager::writeGateRefusal()，这里只留一层薄封装。
QString writeGateRefusal()
{
    SessionManager *sm = SessionManager::instance();
    if (const QString refusal = sm->writeGateRefusal(); !refusal.isEmpty())
        return refusal;
    // OP-083：已登录 Operator/Viewer 无方案编辑权，方案保存/导出也必须 fail-closed；
    // 菜单禁用只是提示，直接调用保存/导出入口不能绕过角色判据。
    if (sm->isLoggedIn() && !sm->canEditScheme())
        return QStringLiteral("当前角色无方案编辑权限，禁止保存/导出方案");
    return QString();
}
}

using MyConnection = MyProject::Connection;

ProjectManager::ProjectManager(QObject *parent)
    : QObject(parent)
{
}

bool ProjectManager::saveProjectInteractive(QWidget *parent, const QList<FlowScene *> &scenes,
                                            QString *savedPath)
{
    // 写操作闸：先挡再弹框——让用户选完路径才发现写不了，等于把拒绝藏在最后一步
    if (const QString refusal = writeGateRefusal(); !refusal.isEmpty()) {
        QMessageBox::warning(parent, tr("写操作已被禁止"), refusal);
        if (savedPath)
            *savedPath = QString();
        return false;
    }

    // 方案扩展名 .vfp，与需求文档一致
    QString fileName = QFileDialog::getSaveFileName(parent, tr("保存项目"), QString(),
                                                    tr("方案文件 (*.vfp)"));
    if (fileName.isEmpty())
        return false;   // 用户取消
    if (!fileName.endsWith(QStringLiteral(".vfp"), Qt::CaseInsensitive)) {
        fileName += QStringLiteral(".vfp");
    }

    // 只读方案：禁止覆盖原分发文件（G-P1-10）。允许另选路径另存为新方案（写后自动解除只读）。
    if (m_loadedReadonly && !m_lastFilePath.isEmpty() &&
        QFileInfo(fileName).absoluteFilePath().compare(
            QFileInfo(m_lastFilePath).absoluteFilePath(), Qt::CaseInsensitive) == 0) {
        QMessageBox::warning(parent, tr("只读方案"),
            tr("当前方案为只读，禁止覆盖原文件。如需修改，请另选路径保存为新方案。"));
        if (savedPath)
            *savedPath = QString();
        return false;
    }

    if (savedPath)
        *savedPath = fileName;

    const bool success = saveProject(fileName, scenes);
    if (success) {
        // FR3.3 保存确认：仅写日志不足以让操作员确认保存结果，需显式提示
        QMessageBox::information(parent, tr("保存方案"), tr("方案已保存:\n%1").arg(fileName));
    } else {
        QMessageBox::warning(parent, tr("保存方案"),
                             tr("方案保存失败，请确认目标路径可写后重试:\n%1").arg(fileName));
    }
    return success;
}

QString ProjectManager::askOpenProjectPath(QWidget *parent)
{
    return QFileDialog::getOpenFileName(parent, tr("加载项目"), QString(),
                                        tr("方案文件 (*.vfp)"));
}

ProjectManager::~ProjectManager()
{
}

QString ProjectManager::annotationDir() const
{
    if (m_lastFilePath.isEmpty())
        return QCoreApplication::applicationDirPath() + QStringLiteral("/annotations");
    return QFileInfo(m_lastFilePath).absolutePath() + QStringLiteral("/annotations");
}

bool ProjectManager::saveProject(const QString &filePath, const QList<FlowScene *> &scenes)
{
    // 闸必须在改状态之前：否则会出现"lastFilePath 已更新、只读标志已清除，但文件根本没写"
    if (const QString refusal = writeGateRefusal(); !refusal.isEmpty()) {
        VFP_DEBUG << "方案保存被写操作闸拒绝:" << filePath << refusal;
        return false;
    }

    // U-218（r12 复核 P2-10，写侧同族）：三件套提交纪律延到保存面——锚与只读旗在
    // commit 成功后才提交。写面无早动需求（路径审查与确认流是载入面的事，保存期
    // 不读锚），故 open/短写/commit 三条失败支零已改状态——比 U-214 载入面的
    // 「早动＋失败回滚」更强：失败支本来就没有可回滚的东西，不存在丢守卫窗口。
    // 旧行为在写之前就改锚清旗：写失败后相对路径解析指向没写成的目标目录
    // （在跑流程吃错基目录，P0-1 契约），失败的「另存为」还丢掉
    // saveProjectInteractive 的只读覆盖守卫。
    // 序列化与自动保存共用同一实现（buildProjectJson）：两套实现一旦分叉，表现是
    // "崩溃恢复出来的方案缺东西 / 与手动保存不一致"——极难发现，故此处不留第二份拷贝。
    // AH6j：序列化必须按**目标**方案目录算相对形态（另存为新目录时不能沿旧锚），
    // 但锚只在成功提交时才真正换；三条失败支先把临时锚恢复，避免"没写成却改了基目录"。
    const QString prevAnchor = ProjectPaths::currentSchemeFilePath();
    ProjectPaths::setCurrentSchemeFilePath(filePath);
    const QJsonObject root = buildProjectJson(scenes);

    QJsonDocument doc(root);
    // 原子写（QSaveFile）：先写临时文件，commit 成功才改名到目标。
    // 历史实现直写目标文件——写入中途崩溃/断电会留下被截断的方案（现场"方案打不开"）；
    // 字节数校验保留，并保留写失败时不破坏旧文件的能力。
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        VFP_DEBUG << "方案保存失败：无法写入" << filePath << file.errorString();
        ProjectPaths::setCurrentSchemeFilePath(prevAnchor);
        return false;
    }

    const QByteArray payload = doc.toJson();
    const qint64 written = file.write(payload);
    if (written != payload.size()) {
        VFP_DEBUG << "方案保存不完整:" << written << "/" << payload.size()
                  << " error:" << file.errorString();
        file.cancelWriting();
        ProjectPaths::setCurrentSchemeFilePath(prevAnchor);
        return false;
    }
    if (!file.commit()) {
        VFP_DEBUG << "方案保存失败（commit）:" << filePath << file.errorString();
        ProjectPaths::setCurrentSchemeFilePath(prevAnchor);
        return false;
    }

    // U-218 成功尾：三件套提交（锚经唯一漏斗喂 ProjectPaths 进程级快照位；明文保存即为可编辑方案）
    setLastFilePath(filePath);
    m_loadedReadonly = false;
    return true;
}

QJsonObject ProjectManager::buildProjectJson(const QList<FlowScene *> &scenes) const
{
    QJsonObject root;
    QJsonArray sceneArray;
    for (FlowScene *scene : scenes) {
        if (!scene)
            continue;   // 防御：调用方列表里可能短暂含空指针（加载/恢复中途失败的残留）
        sceneArray.append(sceneToJson(scene));
    }
    root[QStringLiteral("scenes")] = sceneArray;

    // 全局配置随项目文件一起保存（保证保存/重开不丢失）
    root[QStringLiteral("globalVariables")] = GlobalVariableManager::instance()->toJson();
    root[QStringLiteral("cameras")] = GlobalCameraManager::instance()->toJson();
    root[QStringLiteral("communication")] = CommunicationManager::instance()->toJson();
    root[QStringLiteral("globalTriggers")] = GlobalTriggerManager::instance()->toJson();
    root[QStringLiteral("heartbeat")] = HeartbeatManager::instance()->toJson();
    root[QStringLiteral("calibrations")] = CalibrationManager::instance()->toJson();
    if (!m_lastFilePath.isEmpty())
        root[QStringLiteral("projectPath")] = m_lastFilePath;

    // 运行界面布局随方案保存（独立文件换机丢失/换方案串用的问题）
    {
        QFile layoutFile(runtimeLayoutPath());
        if (layoutFile.exists() && layoutFile.open(QIODevice::ReadOnly)) {
            root[QStringLiteral("runtimeLayout")] = QString::fromUtf8(layoutFile.readAll());
            layoutFile.close();
        }
    }

    root[QStringLiteral("schemaVersion")] = kProjectSchemaVersion;
    return root;
}

bool ProjectManager::loadProject(const QString &filePath, QList<FlowScene *> &scenes,
                                 const QString &passphrase,
                                 const QString &schemeAnchorPath)
{
    m_lastLoadRefusedForOutsidePaths = false;
    m_lastLoadRefusedForIntegrity = false;
    const QString gatePath = schemeAnchorPath.isEmpty() ? filePath : schemeAnchorPath;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        VFP_DEBUG << "方案加载失败：无法读取" << filePath << file.errorString();
        return false;   // U-214：先于任何状态触碰——快照/只读旗/附注原值未动，无需回滚
    }

    // AG4e：readAll 之前先限原始包大小——SchemePackage 的 64MiB 解压上限发生在数据
    // 已进内存之后，打开超大 .vfp 仍会先吃掉内存/卡死界面。
    constexpr qint64 kMaxRawProjectBytes = 64LL * 1024 * 1024;
    if (file.size() > kMaxRawProjectBytes) {
        VFP_DEBUG << "方案加载失败：文件超过 64MiB 上限" << filePath << file.size();
        return false;
    }
    const QByteArray raw = file.readAll();
    file.close();

    // U-214（r11 第三方复核 P2-9）：快照提交纪律——方案基目录快照（经 353 行漏斗喂
    // ProjectPaths 进程级快照位）、只读旗、载入附注**三件成功才提交**。进数原值先记下，
    // 每条失败支一律按原值回滚：旧行为在确认前就喂快照并清只读旗，解密/MAC 失败、
    // integrityMissing、两种 JSON 解析失败、建场景失败统统不收回（确认拒载两支也只收回
    // 路径、漏只读旗），「当前方案保持不变」在基目录快照这一层对不上号。审查与建场景
    // 不吃快照：classifySchemePath／reviewScenes 吃传入的方案文件路径，相对路径的运行期
    // 解析仍走漏斗喂的快照位——两者口径本轮均不动。
    const QString prevFilePath = m_lastFilePath;
    const bool prevReadonly = m_loadedReadonly;
    const QString prevIntegrityNote = m_lastIntegrityNote;
    const auto rollbackSnapshot = [this, &prevFilePath, &prevReadonly, &prevIntegrityNote]() {
        setLastFilePath(prevFilePath);   // 漏斗回灌：进程级快照位同步回到原值
        m_loadedReadonly = prevReadonly;
        m_lastIntegrityNote = prevIntegrityNote;
    };
    m_lastIntegrityNote.clear();
    // 信封方案（加密 / 只读打包）：解密 → 解析 JSON → 应用；老明文 .vfp 走原路径。
    if (SchemePackage::isEnvelope(raw)) {
        bool readonly = false, ok = false, integrityMissing = false;
        const QByteArray json =
            SchemePackage::importScheme(raw, passphrase, &readonly, &ok, &integrityMissing);
        if (!ok) {
            VFP_DEBUG << "方案加载失败：信封解析/解密失败（口令错误或文件损坏）" << filePath;
            rollbackSnapshot();   // U-214：失败支回滚三件套（下同）
            return false; // 不改动 scenes，调用方可以保留当前方案
        }
        if (integrityMissing) {
            // U-204：v1 旧明文打包（无完整性位）在**真加载入口拒收**。
            // 判据：分享链路上最后一种「方案不带完整性位」的形状不再能被接管——
            // 旧格式的缺位是事实（读侧判出来），不是猜测；而「加注提示后照收」
            // 等于让一份可能被改过的文件直接驱动机器（参数与路径都能被改）。
            // 死路与出路一并说清：本版本不接收该格式，请让提供方用新版本导出
            // （新格式带完整性位），或用旧版本打开后「另存为」成新格式。
            m_lastLoadRefusedForIntegrity = true;
            reportLoadNote(QStringLiteral(
                "方案包拒收：旧明文打包格式（不带完整性校验位）本版本不再接收；"
                "请用带完整性位的新格式重新获取，或由旧版本打开后另存为新格式"));
            rollbackSnapshot();
            return false;   // 不改动 scenes，调用方保留当前方案
        }
        QJsonParseError parseError{};
        QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            VFP_DEBUG << "方案加载失败：信封内 JSON 非法，偏移" << parseError.offset;
            rollbackSnapshot();
            return false;
        }
        // AH6j：节点 fromJson 会用执行锚解析相对清单，必须先把锚指向本次方案文件；
        // 失败支 rollbackSnapshot 经漏斗回灌旧锚（与 m_lastFilePath 同口径）。
        ProjectPaths::setCurrentSchemeFilePath(gatePath);
        if (!buildScenesFromJson(doc.object(), scenes)) {
            rollbackSnapshot();
            return false;
        }
        /// U-201 载入门禁：方案目录外路径（目录外绝对或相对逃逸，U-215 起同权）须显式确认；
        /// 未确认即拒载——全局配置此刻尚未应用（拒载不留半装载现场）。
        if (!confirmOutsideSchemePaths(scenes, gatePath)) {
            rollbackSnapshot();
            return false;
        }
        // U-214：成功才提交三件（只读旗在此按信封标志立位，与确认通过同刻）。
        setLastFilePath(filePath);
        m_loadedReadonly = readonly;
        m_lastLoadedRoot = doc.object();   // 全局配置延迟到执行器停稳后提交
        return true;
    }

    // 原实现未校验解析结果：文件损坏时 doc.object() 为空、循环不执行，
    // 仍返回 true 报“加载成功”，而调用方已销毁原方案 → 数据静默丢失。
    QJsonParseError parseError{};
    QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        VFP_DEBUG << "方案加载失败：文件不是合法 JSON，偏移" << parseError.offset
                  << parseError.errorString();
        rollbackSnapshot();
        return false; // 不改动 scenes，调用方可以保留当前方案
    }

    // 与信封分支一致：节点 fromJson（尤其 MVS 图像源）会立即按方案锚解析相对路径。
    // 必须先把锚切到本次待载入文件，否则“复制/另存到新目录后重开”会沿用旧锚，
    // 把本来位于新方案目录内的相对路径解析成旧目录的绝对路径，进而被路径门禁误判为外部路径。
    ProjectPaths::setCurrentSchemeFilePath(gatePath);
    if (!buildScenesFromJson(doc.object(), scenes)) {
        rollbackSnapshot();
        return false;
    }
    /// 应用方案内容（与崩溃恢复共用 applyProjectJson：场景 + 全局配置 + 运行界面布局）。
    /// U-201 载入门禁：同信封路径——目录外路径（绝对或相对逃逸）未获确认即拒载。
    if (!confirmOutsideSchemePaths(scenes, gatePath)) {
        rollbackSnapshot();
        return false;
    }
    // U-214：成功才提交（附注「旧明文 JSON 格式」从建场景前移到提交位——旧行为在建场景
    // 前就位，失败时会把陈旧附注遗留给未成功载入的文件）。
    setLastFilePath(filePath);
    m_loadedReadonly = false;   // 旧明文 JSON 即为可编辑方案（既有口径）
    m_lastIntegrityNote = QStringLiteral("旧明文 JSON 格式");
    m_lastLoadedRoot = doc.object();   // 同上：全局配置延迟提交
    return true;
}

bool ProjectManager::confirmOutsideSchemePaths(QList<FlowScene *> &scenes,
                                               const QString &schemeFilePath)
{
    const ProjectPaths::PathReview review = ProjectPaths::reviewScenes(scenes, schemeFilePath);
    if (review.outsideCount == 0 && review.escapedRelativeCount == 0) {
        // 无目录外路径（目录外绝对与相对逃逸均无）：沿用 179 行的旧留痕（相对路径计数），
        // 不打扰操作员。
        const QString summary = ProjectPaths::pathReviewSummary(review);
        if (!summary.isEmpty())
            reportLoadNote(QStringLiteral("路径审查：本方案含%1").arg(summary));
        return true;
    }
    // U-201：目录外路径须显式确认（U-215 起：目录外绝对与相对逃逸同权——相对形态按解析后
    // 落点判界）——未装确认器也算未确认（fail-closed：
    // 没有操作员就没有确认；CI 与无界面调用同样不得默认放行）。
    bool confirmed = false;
    if (m_outsidePathConfirmer)
        confirmed = m_outsidePathConfirmer(review);
    if (!confirmed) {
        // 拒载：清空场景清单（不留半装载），全局配置此刻尚未应用。
        qDeleteAll(scenes);
        scenes.clear();
        m_lastLoadRefusedForOutsidePaths = true;
        reportLoadNote(QStringLiteral(
            "路径审查：本方案含 %1 处方案目录外路径（绝对或相对逃逸），未获确认，载入已取消"
            "（当前方案保持不变）")
            .arg(review.outsideCount + review.escapedRelativeCount));
        return false;
    }
    reportLoadNote(QStringLiteral(
        "路径审查：%1 处方案目录外路径（绝对或相对逃逸）已确认放行")
        .arg(review.outsideCount + review.escapedRelativeCount));
    return true;
}

bool ProjectManager::exportEncryptedProject(const QString &filePath,
                                           const QList<FlowScene *> &scenes,
                                           const QString &passphrase, bool readonly)
{
    if (const QString refusal = writeGateRefusal(); !refusal.isEmpty()) {
        VFP_DEBUG << "方案导出被写操作闸拒绝:" << filePath << refusal;
        return false;
    }

    // U-218（r12 复核 P2-10，同轮拍板面）：导出是**分发复制**不是另存为——对话框文案
    // 是「导出」，只读旗仍描述先前加载包；旧行为在写之前把锚经唯一漏斗打到导出
    // 目录：失败导出留下指向未写成目标的锚（同保存面的 P2-10 主题），成功导出则把
    // 相对路径解析的整体依据拽到导出件上，而只读旗还停在先前加载包——两个状态
    // 错位。本轮拍板：导出全链不动锚（**明示行为变更**：先前导出成功会把锚打到
    // 导出目录）。在跑流程按当值锚解析（P0-1 契约）不受导出动作扰动。

    const QJsonObject root = buildProjectJson(scenes);
    const QByteArray json = QJsonDocument(root).toJson();
    const QByteArray envelope = SchemePackage::exportScheme(json, passphrase, readonly);

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        VFP_DEBUG << "加密方案导出失败：无法写入" << filePath << file.errorString();
        return false;
    }
    if (file.write(envelope) != envelope.size()) {
        file.cancelWriting();
        VFP_DEBUG << "加密方案导出不完整" << filePath;
        return false;
    }
    if (!file.commit()) {
        VFP_DEBUG << "加密方案导出失败（commit）" << filePath << file.errorString();
        return false;
    }
    return true;
}

bool ProjectManager::exportFlowToFile(const QString &filePath, FlowScene *scene, QString *error)
{
    const auto fail = [error](const QString &reason) {
        if (error)
            *error = reason;
        return false;
    };
    if (error)
        error->clear();
    if (const QString refusal = writeGateRefusal(); !refusal.isEmpty()) {
        VFP_DEBUG << "流程导出被写操作闸拒绝:" << filePath << refusal;
        return fail(refusal);
    }
    if (filePath.trimmed().isEmpty())
        return fail(QStringLiteral("导出路径为空"));
    if (!scene)
        return fail(QStringLiteral("没有可导出的流程"));

    const QByteArray payload = QJsonDocument(sceneToJson(scene)).toJson(QJsonDocument::Indented);
    // QSaveFile 原子写：成功后替换目标文件；失败保留既有流程文件，不写半份 JSON。
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        VFP_DEBUG << "流程导出失败：无法写入" << filePath << file.errorString();
        return fail(QStringLiteral("流程导出无法写入 %1：%2").arg(filePath, file.errorString()));
    }
    if (file.write(payload) != payload.size()) {
        const QString why = file.errorString();
        file.cancelWriting();
        VFP_DEBUG << "流程导出不完整" << filePath;
        return fail(QStringLiteral("写入不完整 %1：%2").arg(filePath, why));
    }
    if (!file.commit()) {
        const QString why = file.errorString();
        VFP_DEBUG << "流程导出失败（commit）" << filePath << why;
        return fail(QStringLiteral("提交失败 %1：%2").arg(filePath, why));
    }
    return true;
}

bool ProjectManager::fileNeedsPassphrase(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = file.read(64); // 足够容纳 magic(4)+version(1)+flags(1)
    file.close();
    return SchemePackage::isEncryptedEnvelope(head);
}

/// 179 行：文件路径基目录记录点的唯一漏斗——除保存成员外同步喂数 ProjectPaths
/// 进程级快照位（节点执行线程经它把相对路径锚到方案目录）。
void ProjectManager::setLastFilePath(const QString &path)
{
    m_lastFilePath = path;
    ProjectPaths::setCurrentSchemeFilePath(path);
}

QString ProjectManager::lastFilePath() const
{
    return m_lastFilePath;
}

ProjectManager::LoadStateSnapshot ProjectManager::snapshotLoadState() const
{
    return {m_lastFilePath,
            ProjectPaths::currentSchemeFilePath(),
            m_loadedReadonly,
            m_lastIntegrityNote,
            m_lastLoadedRoot,
            m_lastLoadRefusedForOutsidePaths,
            m_lastLoadRefusedForIntegrity};
}

void ProjectManager::restoreLoadState(const LoadStateSnapshot &snapshot)
{
    m_lastFilePath = snapshot.lastFilePath;
    ProjectPaths::setCurrentSchemeFilePath(snapshot.schemeAnchorPath);
    m_loadedReadonly = snapshot.readonlyLoaded;
    m_lastIntegrityNote = snapshot.integrityNote;
    m_lastLoadedRoot = snapshot.loadedRoot;
    m_lastLoadRefusedForOutsidePaths = snapshot.refusedForOutsidePaths;
    m_lastLoadRefusedForIntegrity = snapshot.refusedForIntegrity;
}

void ProjectManager::reportLoadNote(const QString &text)
{
    // 两条面共用这一份文案。日志文件那半不撤：crashLogHandler 对 QtDebugMsg 只写文件、
    // 连 stderr 都不转发（src/main.cpp:96），所以它单独存在时现场看不见——那正是 A9 那一格；
    // 但既有取证口径（"日志里有那一句"）也不该被本轮悄悄拿走。
    VFP_DEBUG << text;
    emit loadNote(text);
}

bool ProjectManager::applyProjectJson(const QJsonObject &root, QList<FlowScene *> &scenes)
{
    // 内存应用入口（不触盘、无方案目录锚）：U-201 起拆成「建场景」与「应用全局配置」两段，
    // 供载入面在两段之间插入路径审查与确认。本入口本身不设门禁（门禁在文件载入口 loadProject）。
    // U-219：不闸的边界钉成行为——目录外载荷经本入口放行且确认器不得被叫起（项目路径座腿）。
    // 场景和全局配置先在临时候选态构建；全局应用失败时回滚并销毁候选场景，调用方不接收半套结果。
    QList<FlowScene *> stagedScenes;
    if (!buildScenesFromJson(root, stagedScenes)) {
        qDeleteAll(stagedScenes);
        return false;
    }

    QJsonObject globalsBefore;
    if (!snapshotGlobals(globalsBefore)) {
        qDeleteAll(stagedScenes);
        reportLoadNote(QStringLiteral(
            "方案加载失败：无法完整读取载入前的全局配置快照，未应用新配置"));
        return false;
    }
    if (!applyGlobalsFromJson(root)) {
        qDeleteAll(stagedScenes);
        if (!restoreGlobals(globalsBefore)) {
            reportLoadNote(QStringLiteral(
                "方案加载失败后，全局配置回滚未能完整完成；请检查通信设备、相机配置与运行界面布局"));
        }
        return false;
    }
    scenes.append(stagedScenes);
    return true;
}

bool ProjectManager::buildScenesFromJson(const QJsonObject &root, QList<FlowScene *> &scenes)
{
    m_loadRawLossCount = 0;   // 一次载入一个数：手动打开与崩溃恢复共用本入口，不得串上一次的降级
    // U-38：算子侧那两个必须与上面这行同处复位——分两条通道是为了让现场看出损失出在哪一侧，
    // 不是为了让第二轮带着上一轮的数复读（第二轮无新损失时就该一句都不发）。
    m_loadNodeTypeLossCount = 0;
    m_loadEdgeLossCount = 0;
    const QJsonValue schemaValue = root.value(QStringLiteral("schemaVersion"));
    // 无字段的旧版工程按 v1 迁移。
    if (!schemaValue.isUndefined()) {
        const double rawVersion = schemaValue.toDouble(-1.0);
        if (!schemaValue.isDouble() || !std::isfinite(rawVersion) ||
            std::floor(rawVersion) != rawVersion || rawVersion < 1 ||
            rawVersion > kProjectSchemaVersion) {
            reportLoadNote(QStringLiteral(
                "方案加载失败：schemaVersion 无效或不受支持（本程序支持版本 1–%1），"
                "原文件未修改；请使用兼容版本转换后再打开")
                .arg(kProjectSchemaVersion));
            return false;
        }
    }

    QJsonArray sceneArray = root[QStringLiteral("scenes")].toArray();
    if (sceneArray.isEmpty()) {
        VFP_DEBUG << "方案加载失败：文件中没有任何流程";
        return false;
    }
    
    for (int i = 0; i < sceneArray.size(); ++i) {
        QJsonObject sceneJson = sceneArray[i].toObject();
        FlowScene *scene = new FlowScene();
        sceneFromJson(sceneJson, scene);   // 内部末尾已清空撤销/重做历史（P2-2）
        scenes.append(scene);
    }
    return true;
}

bool ProjectManager::applyGlobalsFromJson(const QJsonObject &root)
{
    // OP-081：缺失字段按旧项目跳过，但显式存在却不是对象的配置段属损坏载荷。
    // 若直接 toObject() 得空对象，变量表/通信/触发/心跳/标定会被静默清空后仍报成功。
    const QStringList objectSections = {
        QStringLiteral("globalVariables"), QStringLiteral("communication"),
        QStringLiteral("globalTriggers"), QStringLiteral("heartbeat"),
        QStringLiteral("calibrations"), QStringLiteral("cameras")};
    for (const QString &key : objectSections) {
        if (root.contains(key) && !root.value(key).isObject()) {
            reportLoadNote(QStringLiteral("方案载入失败：全局配置段 %1 不是对象，已拒绝应用并回滚")
                               .arg(key));
            return false;
        }
    }
    // OP-081 续：对象壳对了还不够——这几个 fromJson 会先清空内存表再读数组，
    // 内层数组键缺失/类型不对同样会静默清空：变量/设备/相机做元素级校验，
    // 心跳/触发/收发事件键只校验数组类型，条目级拒绝仍走各管理器既有留痕通道。
    struct SectionArray
    {
        const char *section;
        const char *arrayKey;
        bool validateEntries;
    };
    static const SectionArray arraySections[] = {
        {"globalVariables", "variables", true},
        {"communication", "devices", true},
        {"communication", "receiveEvents", true},
        {"communication", "sendEvents", true},
        {"globalTriggers", "triggers", true},
        {"heartbeat", "heartbeats", true},
        {"cameras", "cameras", true},
    };
    // 已声明的通信设备名：供事件/心跳跨引用校验（设备段本身在下面逐条验）。
    QSet<QString> declaredDeviceNames;
    if (root.contains(QStringLiteral("communication"))) {
        for (const QJsonValue &v :
             root.value(QStringLiteral("communication")).toObject()
                 .value(QStringLiteral("devices")).toArray()) {
            const QString name = v.toObject().value(QStringLiteral("name")).toString();
            if (!name.isEmpty())
                declaredDeviceNames.insert(name);
        }
    }
    for (const SectionArray &entry : arraySections) {
        const QString section = QString::fromLatin1(entry.section);
        if (!root.contains(section))
            continue;
        const QString arrayKey = QString::fromLatin1(entry.arrayKey);
        // 项目未上线：不保留旧格式兼容。段存在就必须带数组键，缺键与类型错误同样拒绝。
        const QJsonValue arrayValue = root.value(section).toObject().value(arrayKey);
        if (!arrayValue.isArray()) {
            reportLoadNote(
                QStringLiteral("方案载入失败：全局配置段 %1 缺少数组 %2 或类型不是数组，已拒绝应用并回滚")
                    .arg(section, arrayKey));
            return false;
        }
        if (!entry.validateEntries)
            continue;
        // 元素级：非对象元素会被各管理器静默跳过（变量表）或当成空条目（设备/相机），
        // 同样属于损坏载荷，整组拒绝。
        const QJsonArray array = arrayValue.toArray();
        QSet<QString> seenNames;   // 同段内重名条目会被后者覆盖，按损坏载荷拒绝
        for (int i = 0; i < array.size(); ++i) {
            if (!array.at(i).isObject()) {
                reportLoadNote(
                    QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个元素不是对象，已拒绝应用并回滚")
                        .arg(section)
                        .arg(i));
                return false;
            }
            // 变量条目还必须带非空 name 与合法 type：空名会覆盖同名键，越界枚举会流进 UI/执行侧。
            if (section == QStringLiteral("globalVariables")) {
                const QJsonObject varObj = array.at(i).toObject();
                const int varType = varObj.value(QStringLiteral("type")).toInt(-1);
                if (varObj.value(QStringLiteral("name")).toString().isEmpty()
                    || varType < int(GlobalVariableManager::IntType)
                    || varType > int(GlobalVariableManager::StringType)) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个元素 name/type 非法，已拒绝应用并回滚")
                            .arg(section)
                            .arg(i));
                    return false;
                }
                const QString varName = varObj.value(QStringLiteral("name")).toString();
                if (seenNames.contains(varName)) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的变量名 %2 重复，已拒绝应用并回滚")
                            .arg(section, varName));
                    return false;
                }
                seenNames.insert(varName);
            }
            // 相机条目：params 类型错误会让 fromJson 把曝光/增益/分辨率等静默清零；
            // 重名会被后一条覆盖，注册表外名称会被 fromJson 直接跳过且不报失败。
            if (section == QStringLiteral("cameras")) {
                const QJsonObject camObj = array.at(i).toObject();
                const QString camName = camObj.value(QStringLiteral("name")).toString();
                const QJsonObject paramsObj = camObj.value(QStringLiteral("params")).toObject();
                const bool paramsTyped =
                    paramsObj.value(QStringLiteral("exposureTime")).isDouble()
                    && paramsObj.value(QStringLiteral("gain")).isDouble()
                    && paramsObj.value(QStringLiteral("frameRate")).isDouble()
                    && paramsObj.value(QStringLiteral("width")).isDouble()
                    && paramsObj.value(QStringLiteral("height")).isDouble()
                    && paramsObj.value(QStringLiteral("pixelFormat")).isString()
                    && paramsObj.value(QStringLiteral("triggerMode")).isString()
                    && paramsObj.value(QStringLiteral("triggerSource")).isString();
                const bool paramsSane =
                    paramsObj.value(QStringLiteral("exposureTime")).toDouble() >= 0.0
                    && paramsObj.value(QStringLiteral("gain")).toDouble() >= 0.0
                    && paramsObj.value(QStringLiteral("frameRate")).toDouble() >= 0.0
                    && paramsObj.value(QStringLiteral("width")).toDouble() >= 0.0
                    && paramsObj.value(QStringLiteral("width")).toDouble()
                           <= double(std::numeric_limits<int>::max())
                    && paramsObj.value(QStringLiteral("width")).toDouble()
                           == std::floor(paramsObj.value(QStringLiteral("width")).toDouble())
                    && paramsObj.value(QStringLiteral("height")).toDouble() >= 0.0
                    && paramsObj.value(QStringLiteral("height")).toDouble()
                           <= double(std::numeric_limits<int>::max())
                    && paramsObj.value(QStringLiteral("height")).toDouble()
                           == std::floor(paramsObj.value(QStringLiteral("height")).toDouble());
                if (camName.isEmpty()
                    || !camObj.value(QStringLiteral("deviceName")).isString()
                    || !camObj.value(QStringLiteral("params")).isObject()
                    || !paramsTyped || !paramsSane) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个元素缺少 name/deviceName/params 或参数字段类型不符，已拒绝应用并回滚")
                            .arg(section)
                            .arg(i));
                    return false;
                }
                if (seenNames.contains(camName)) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的相机名 %2 重复，已拒绝应用并回滚")
                            .arg(section, camName));
                    return false;
                }
                if (GlobalCameraManager::instance()->getCamera(camName).name != camName) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的相机名 %2 未在注册表中，已拒绝应用并回滚")
                            .arg(section, camName));
                    return false;
                }
                seenNames.insert(camName);
            }
            // 通信设备条目：config 类型错误会让 addDevice 拿到空配置并静默丢参数。
            if (section == QStringLiteral("communication") && arrayKey == QStringLiteral("devices")) {
                const QJsonObject devObj = array.at(i).toObject();
                if (devObj.value(QStringLiteral("name")).toString().isEmpty()
                    || devObj.value(QStringLiteral("type")).toString().isEmpty()
                    || !devObj.value(QStringLiteral("config")).isObject()) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个设备缺少 name/type/config，已拒绝应用并回滚")
                            .arg(section)
                            .arg(i));
                    return false;
                }
                // config 值只能是标量：设备侧一律 toString/toInt/toBool，嵌套数组/对象/null
                // 会被静默读成 0/false/空串。
                const QJsonObject devConfig = devObj.value(QStringLiteral("config")).toObject();
                for (auto it = devConfig.constBegin(); it != devConfig.constEnd(); ++it) {
                    if (!(it.value().isString() || it.value().isDouble() || it.value().isBool())) {
                        reportLoadNote(
                            QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个设备配置项 %3 不是标量，已拒绝应用并回滚")
                                .arg(section)
                                .arg(i)
                                .arg(it.key()));
                        return false;
                    }
                }
            }
            // 收发事件条目：非对象/空 id 会变成空名事件占住映射键；
            // 指向未声明设备的事件永远收不到/发不出数据。
            if (section == QStringLiteral("communication")
                && (arrayKey == QStringLiteral("receiveEvents")
                    || arrayKey == QStringLiteral("sendEvents"))) {
                const QJsonObject evObj = array.at(i).toObject();
                if (evObj.value(QStringLiteral("id")).toString().isEmpty()) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的 %2 第 %3 个事件缺少 id，已拒绝应用并回滚")
                            .arg(section, arrayKey)
                            .arg(i));
                    return false;
                }
                const QString evDevice = evObj.value(QStringLiteral("deviceName")).toString();
                if (evDevice.isEmpty() || !declaredDeviceNames.contains(evDevice)) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的 %2 第 %3 个事件引用了未声明设备 %4，已拒绝应用并回滚")
                            .arg(section, arrayKey)
                            .arg(i)
                            .arg(evDevice));
                    return false;
                }
                // 事件类型枚举：坏值会被 fromJson 静默当成另一个具体类型。
                const int evType = evObj.value(QStringLiteral("type")).toInt(-1);
                if (!evObj.value(QStringLiteral("type")).isDouble() || evType < 0 || evType > 1) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的 %2 第 %3 个事件 type 越界，已拒绝应用并回滚")
                            .arg(section, arrayKey)
                            .arg(i));
                    return false;
                }
                if ((evObj.contains(QStringLiteral("enabled"))
                     && !evObj.value(QStringLiteral("enabled")).isBool())
                    || (evObj.contains(QStringLiteral("flowName"))
                        && !evObj.value(QStringLiteral("flowName")).isString())) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的 %2 第 %3 个事件字段类型错误，已拒绝应用并回滚")
                            .arg(section, arrayKey)
                            .arg(i));
                    return false;
                }
            }
            // 触发条目：只校验对象与 type 数值；空字符串触发源由 GlobalTriggerManager
            // 按既有 U-154 闸带留痕拒装（不要在这里提前抢掉那条路径）。
            if (section == QStringLiteral("globalTriggers")) {
                const QJsonObject trgObj = array.at(i).toObject();
                // TriggerType 只有 STRING_TRIGGER(0)/EVENT_TRIGGER(1)：越界值会被静默归入事件触发。
                const QJsonValue typeValue = trgObj.value(QStringLiteral("type"));
                if (!typeValue.isDouble() || typeValue.toInt() < 0 || typeValue.toInt() > 1) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个触发缺少数值 type 或越界，已拒绝应用并回滚")
                            .arg(section)
                            .arg(i));
                    return false;
                }
                // 其余标量字段类型错误会被 toBool()/toString()/toInt() 静默读成默认值。
                if ((trgObj.contains(QStringLiteral("enabled"))
                     && !trgObj.value(QStringLiteral("enabled")).isBool())
                    || (trgObj.contains(QStringLiteral("flowName"))
                        && !trgObj.value(QStringLiteral("flowName")).isString())
                    || (trgObj.contains(QStringLiteral("triggerSource"))
                        && !trgObj.value(QStringLiteral("triggerSource")).isString())
                    || (trgObj.contains(QStringLiteral("triggerCount"))
                        && !trgObj.value(QStringLiteral("triggerCount")).isDouble())) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个触发字段类型错误，已拒绝应用并回滚")
                            .arg(section)
                            .arg(i));
                    return false;
                }
            }
            // 心跳条目：空 deviceName 会建出空名条目，字段类型错误会被静默读成默认值。
            if (section == QStringLiteral("heartbeat")) {
                const QJsonObject hbObj = array.at(i).toObject();
                const bool intervalTyped =
                    !hbObj.contains(QStringLiteral("intervalMs"))
                    || hbObj.value(QStringLiteral("intervalMs")).isDouble();
                const bool activeTyped =
                    !hbObj.contains(QStringLiteral("active"))
                    || hbObj.value(QStringLiteral("active")).isBool();
                if (hbObj.value(QStringLiteral("deviceName")).toString().isEmpty()
                    || !declaredDeviceNames.contains(hbObj.value(QStringLiteral("deviceName")).toString())
                    || !intervalTyped || !activeTyped) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：全局配置段 %1 的第 %2 个心跳 deviceName 为空或字段类型错误，已拒绝应用并回滚")
                            .arg(section)
                            .arg(i));
                    return false;
                }
            }
        }
        // 通信段的响应配置：显式存在但不是对象时 fromJson 会静默清空。
        if (section == QStringLiteral("communication")
            && root.value(section).toObject().contains(QStringLiteral("responseConfig"))
            && !root.value(section).toObject().value(QStringLiteral("responseConfig")).isObject()) {
            reportLoadNote(
                QStringLiteral("方案载入失败：全局配置段 communication 的 responseConfig 不是对象，已拒绝应用并回滚"));
            return false;
        }
        // 响应配置三段及其字段：toObject()/toBool()/toString()/toInt() 遇到错误类型会静默取默认值。
        if (section == QStringLiteral("communication")) {
            const QJsonObject respCfg =
                root.value(section).toObject().value(QStringLiteral("responseConfig")).toObject();
            static const char *const respSections[] = {"schemeLoad", "flowControl", "cameraResponse"};
            struct RespField
            {
                const char *key;
                enum Kind { Str, Int, Bool } kind;
            };
            static const RespField respFields[] = {
                {"enabled", RespField::Bool},      {"device", RespField::Str},
                {"terminator", RespField::Str},    {"content", RespField::Str},
                {"delaySec", RespField::Int},      {"busyContent", RespField::Str},
                {"idleContent", RespField::Str},   {"separator", RespField::Str},
                {"connectedContent", RespField::Str}, {"disconnectedContent", RespField::Str}};
            for (const char *respSection : respSections) {
                const QString respKey = QString::fromLatin1(respSection);
                const QJsonValue respValue = respCfg.value(respKey);
                if (respValue.isUndefined())
                    continue;
                if (!respValue.isObject()) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：responseConfig.%1 不是对象，已拒绝应用并回滚")
                            .arg(respKey));
                    return false;
                }
                const QJsonObject respObj = respValue.toObject();
                for (const RespField &field : respFields) {
                    const QString key = QString::fromLatin1(field.key);
                    if (!respObj.contains(key))
                        continue;
                    const QJsonValue value = respObj.value(key);
                    const bool ok = field.kind == RespField::Str  ? value.isString()
                                  : field.kind == RespField::Bool ? value.isBool()
                                                                 : value.isDouble();
                    if (!ok) {
                        reportLoadNote(
                            QStringLiteral("方案载入失败：responseConfig.%1.%2 类型不符，已拒绝应用并回滚")
                                .arg(respKey, key));
                        return false;
                    }
                }
                // 语义收口（OP-081）：启用段必须指向已声明通信设备（否则 sendResponse 静默跳过）；
                // delaySec 须为 0..3600 的整数（消费端 qMax(0,...) 会把负数静默当 0，
                // delaySec*1000 过大还会溢出定时器）。
                const bool enabled = respObj.value(QStringLiteral("enabled")).toBool(false);
                const QString device = respObj.value(QStringLiteral("device")).toString();
                if (enabled && !declaredDeviceNames.contains(device)) {
                    reportLoadNote(
                        QStringLiteral("方案载入失败：responseConfig.%1 启用了未声明的通信设备「%2」，已拒绝应用并回滚")
                            .arg(respKey, device));
                    return false;
                }
                if (respObj.contains(QStringLiteral("delaySec"))) {
                    const double delaySec = respObj.value(QStringLiteral("delaySec")).toDouble(-1.0);
                    if (delaySec < 0.0 || delaySec > 3600.0 || delaySec != std::floor(delaySec)) {
                        reportLoadNote(
                            QStringLiteral("方案载入失败：responseConfig.%1.delaySec 须为 0..3600 的整数，已拒绝应用并回滚")
                                .arg(respKey));
                        return false;
                    }
                }
            }
        }
    }
    // 恢复全局配置（兼容旧项目文件：缺失字段时跳过）
    if (root.contains(QStringLiteral("globalVariables")))
        GlobalVariableManager::instance()->fromJson(root[QStringLiteral("globalVariables")].toObject());
    if (root.contains(QStringLiteral("communication"))) {
        // 通信设备建不出来时必须走与其它载入损失同一条上报通道（2026-10-25 复核 P3-12 残留）：
        // 静默丢设备 = "打开方案后设备不见了"，且下一次保存会把该条目整条抹掉。
        // 同 GTD 导入门禁：fromJson 会先清空现场设备再逐条建，失败条目只 emit——
        // 这里必须备份+计数+整组回滚，并让整次方案载入失败，不能只记一条 note 报成功。
        CommunicationManager *comm = CommunicationManager::instance();
        const QJsonObject backupComm = comm->toJson();
        const QJsonObject backupTriggers = GlobalTriggerManager::instance()->toJson();
        const QJsonObject backupHeartbeat = HeartbeatManager::instance()->toJson();
        int rejectedDevices = 0;
        const QMetaObject::Connection conn = connect(
            comm, &CommunicationManager::deviceLoadFailed, this,
            [&rejectedDevices](const QString &, const QString &, const QString &) {
                ++rejectedDevices;
            });
        // OP-010：载入期的字节布局诊断接同一条 loadNote 通道，不再静默装入坏配置。
        int layoutDiagnostics = 0;
        {
            BytePack::ScopedDiagnosticSink sink([&layoutDiagnostics](int, int) {
                ++layoutDiagnostics;
            });
            comm->fromJson(root[QStringLiteral("communication")].toObject());
        }
        disconnect(conn);
        if (layoutDiagnostics > 0) {
            reportLoadNote(QStringLiteral(
                "方案载入：发送事件字节布局有 %1 处已按历史兼容规则载入；"
                "如需新配置校验请在发送事件编辑器中逐项确认").arg(layoutDiagnostics));
        }
        if (rejectedDevices > 0) {
            comm->fromJson(backupComm);
            GlobalTriggerManager::instance()->fromJson(backupTriggers);
            HeartbeatManager::instance()->fromJson(backupHeartbeat);
            reportLoadNote(QStringLiteral(
                "方案载入失败：%1 条通信设备未能建立，已回滚到载入前配置；请先在新版本导出方案")
                               .arg(rejectedDevices));
            return false;
        }
    }
    if (root.contains(QStringLiteral("globalTriggers"))) {
        // 同上条标定的痕迹形状（U-27）：加载面与配置面同一枚前缀歧义闸（U-154）——空串源
        // 与互为前缀的字符串条目在批量输入里整条不进，留痕给现场。静默少装的读数表现是
        // “方案打开后触发表短了一截”，且下一次保存这些条目会从文件里消失。
        QStringList triggerRejected;
        GlobalTriggerManager::instance()->fromJson(root[QStringLiteral("globalTriggers")].toObject(),
                                                   &triggerRejected);
        for (const QString &r : triggerRejected)
            reportLoadNote(QStringLiteral("方案加载：触发条目未装进表 %1").arg(r));
        m_loadRawLossCount += triggerRejected.size();
    }
    if (root.contains(QStringLiteral("heartbeat")))
        HeartbeatManager::instance()->fromJson(root[QStringLiteral("heartbeat")].toObject());
    // X1：无条件先清标定单例——旧项目文件缺 calibrations 字段时，若不先清会把上一方案的
    // 内参/仿射带进新方案，下一次保存又把它写进新方案文件（持久化串台）。
    CalibrationManager::instance()->clear();
    if (root.contains(QStringLiteral("calibrations"))) {
        // 被拒条目（键名空／值不是数组／元素不是有限数值／项数不足）不进表，但必须留痕：
        // 静默丢弃的表现是"方案打开后标定结果不见了"，现场无从下手（U-27）。
        QStringList rejected;
        CalibrationManager::instance()->fromJson(root[QStringLiteral("calibrations")].toObject(),
                                                 &rejected);
        for (const QString &r : rejected)
            reportLoadNote(QStringLiteral("方案加载：标定条目未装进表 %1").arg(r));
        m_loadRawLossCount += rejected.size();   // 整条不进表 ⇒ 下一次保存这个键会从文件里消失
    }

    // 恢复运行界面布局：校验后原子写回布局文件，运行界面加载时自动生效
    if (root.contains(QStringLiteral("runtimeLayout"))) {
        const QString layout = root[QStringLiteral("runtimeLayout")].toString();
        if (!layout.isEmpty()) {
            // 校验必须是合法 JSON 对象再落盘：损坏/伪造内容不得覆盖全局布局文件
            // （历史实现不校验直写——坏数据会把运行界面变成空窗/乱版）
            const QJsonDocument layoutDoc = QJsonDocument::fromJson(layout.toUtf8());
            // 只判 isObject 不够（2026-11-10）：版本过高、引用成环、嵌套超深或
            // 结构损坏的布局会覆盖全局布局文件，下次启动运行界面直接是坏版。
            // 用 RuntimeInterface 自己的版本/结构契约做真校验，通过才落盘。
            RuntimeInterface layoutCheck;
            if (layoutDoc.isObject() && layoutCheck.fromJson(layoutDoc.object())) {
                QSaveFile layoutFile(runtimeLayoutPath());
                if (!layoutFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                    reportLoadNote(QStringLiteral(
                        "方案全局配置提交失败：无法打开运行界面布局文件（%1）")
                                       .arg(layoutFile.errorString()));
                    return false;
                }
                const QByteArray payload = layout.toUtf8();
                if (layoutFile.write(payload) != payload.size() || !layoutFile.commit()) {
                    const QString error = layoutFile.errorString();
                    layoutFile.cancelWriting();
                    reportLoadNote(QStringLiteral(
                        "方案全局配置提交失败：运行界面布局文件未能完整写入（%1）")
                                       .arg(error));
                    return false;
                }
            } else {
                const QString why = layoutCheck.lastLoadWarning().isEmpty()
                    ? QStringLiteral("不是当前版本支持的合法布局")
                    : layoutCheck.lastLoadWarning();
                reportLoadNote(
                    QStringLiteral("方案内 runtimeLayout 校验未通过（%1），已忽略（不覆盖现有布局）")
                        .arg(why));
            }
        }
    }

    // 相机重绑定可能关闭已打开的 SDK 句柄。延后到通信和布局等所有可失败步骤之后，
    // 避免后续事务失败时只能恢复配置值、却无法恢复原有实时句柄。
    if (root.contains(QStringLiteral("cameras")))
        GlobalCameraManager::instance()->fromJson(root[QStringLiteral("cameras")].toObject());

    // U-36（复核意见 S-1′）：逐条留痕只说了"这条没装进来"，没说"下一次保存会把它从文件里抹掉"。
    // 操作员看到提示后顺手按保存是常态，而那时原始载荷已经不在内存里了——事前无从预期这一步，
    // 只能在这里补一句。计数走两条通道（标定 rejected／夹具 notes），夹具那条通道里装着两类后果，
    // 所以这句必须点齐三种落盘形状：整条被拒的标定键（去掉）、被降级夹具（矩阵写成空、键名保留）、
    // 键名为空的夹具条目（不进表，连键名都没有 ⇒ 整条不再写回）。U-37 复核意见 S-1 补的就是第三种。
    if (m_loadRawLossCount > 0) {
        reportLoadNote(QStringLiteral(
            "方案加载：本次共 %1 条载荷未进入内存，下一次保存会把这些标定条目从方案文件中去掉、"
            "把被降级夹具条目的矩阵写成空（键名保留）、把键名为空的夹具条目整条不再写回；"
            "需要保留原始文件请先复制一份备份")
                           .arg(m_loadRawLossCount));
    }

    // U-38（第三轮复核意见 S-2）：算子侧那两类同样改写落盘内容，过去一句都没说——降级留痕只说
    // "这条没装进来"，连线那条更是全静默。这里补第二句，不与上面那句合并：两条通道的载荷来自方案
    // 文件的不同段（标定／夹具 vs 算子／连线），合成一句现场就只能知道"共几项"而分不清丢的是哪一侧。
    // 数字必须等于"重存出来的文件比进来的文件少几项"，这一口径由
    // tests/integration_test.cpp 的 testUnregisteredOperatorLossIsCountedAsSaveLoss 逐字钉住：
    // 以后产线再漏一类会吃载荷的损失，只要差值比这里报的数大，那条腿先红，不靠人记得同步改测试。
    const int nodeSideLossCount = m_loadNodeTypeLossCount + m_loadEdgeLossCount;
    if (nodeSideLossCount > 0) {
        reportLoadNote(QStringLiteral(
            "方案加载：本次共 %1 项算子侧载荷未进入内存（类型号 %2 处、连线 %3 条），下一次保存会把降级算子"
            "的类型号从方案文件中去掉或换成当前实现、把未接回的连线整条不再写回，降级算子的端口清单也会被"
            "改写成通用算子的那一份；需要保留原始文件请先复制一份备份")
                           .arg(nodeSideLossCount).arg(m_loadNodeTypeLossCount).arg(m_loadEdgeLossCount));
    }
    return true;
}

bool ProjectManager::commitLoadedGlobals()
{
    if (m_lastLoadedRoot.isEmpty())
        return false;   // 没有成功载入过的方案可提交
    QJsonObject globalsBefore;
    if (!snapshotGlobals(globalsBefore)) {
        reportLoadNote(QStringLiteral(
            "方案加载失败：无法完整读取载入前的全局配置快照，未应用新配置"));
        return false;
    }
    if (!applyGlobalsFromJson(m_lastLoadedRoot)) {
        if (!restoreGlobals(globalsBefore)) {
            reportLoadNote(QStringLiteral(
                "方案加载失败后，全局配置回滚未能完整完成；请检查通信设备、相机配置与运行界面布局"));
        }
        return false;
    }
    return true;
}

bool ProjectManager::snapshotGlobals(QJsonObject &s) const
{
    // 与 applyGlobalsFromJson 同源的六类全局配置 + 运行布局文件，用于候选全局提交失败时整组回滚。
    s = QJsonObject();
    s[QStringLiteral("globalVariables")] = GlobalVariableManager::instance()->toJson();
    s[QStringLiteral("cameras")] = GlobalCameraManager::instance()->toJson();
    s[QStringLiteral("communication")] = CommunicationManager::instance()->toJson();
    s[QStringLiteral("globalTriggers")] = GlobalTriggerManager::instance()->toJson();
    s[QStringLiteral("heartbeat")] = HeartbeatManager::instance()->toJson();
    s[QStringLiteral("calibrations")] = CalibrationManager::instance()->toJson();
    QFile layout(runtimeLayoutPath());
    if (!layout.open(QIODevice::ReadOnly)) {
        if (QFileInfo::exists(runtimeLayoutPath()))
            return false;
        // P3 复核：显式记"原本无文件"——否则 restore 无法区分"没快照"与"原本无文件"，
        // 被中止方案的布局会残留磁盘上，下次启动仍加载。
        s[QStringLiteral("runtimeLayoutAbsent")] = true;
    } else {
        const QByteArray contents = layout.readAll();
        if (layout.error() != QFileDevice::NoError)
            return false;
        s[QStringLiteral("runtimeLayout")] = QString::fromUtf8(contents);
    }
    return true;
}

bool ProjectManager::restoreGlobals(const QJsonObject &snapshot)
{
    // P9 修复：fromJson 各自重建内部表（不是叠加），故恢复的是快照而非新方案残留。
    if (snapshot.contains(QStringLiteral("globalVariables")))
        GlobalVariableManager::instance()->fromJson(snapshot[QStringLiteral("globalVariables")].toObject());
    if (snapshot.contains(QStringLiteral("cameras")))
        GlobalCameraManager::instance()->fromJson(snapshot[QStringLiteral("cameras")].toObject());
    if (snapshot.contains(QStringLiteral("communication")))
        CommunicationManager::instance()->fromJson(snapshot[QStringLiteral("communication")].toObject());
    if (snapshot.contains(QStringLiteral("globalTriggers")))
        GlobalTriggerManager::instance()->fromJson(snapshot[QStringLiteral("globalTriggers")].toObject());
    if (snapshot.contains(QStringLiteral("heartbeat")))
        HeartbeatManager::instance()->fromJson(snapshot[QStringLiteral("heartbeat")].toObject());
    // 回滚同样先清后装：快照里没有 calibrations 时表示载入前就是空表
    CalibrationManager::instance()->clear();
    if (snapshot.contains(QStringLiteral("calibrations")))
        CalibrationManager::instance()->fromJson(snapshot[QStringLiteral("calibrations")].toObject());

    // 载入前没有布局文件：删除中止方案新建的文件（显式标记，不是"没快照"）
    if (!snapshot.contains(QStringLiteral("runtimeLayout"))) {
        if (snapshot.value(QStringLiteral("runtimeLayoutAbsent")).toBool()
            && QFile::exists(runtimeLayoutPath()))
            return QFile::remove(runtimeLayoutPath());
        return true;
    }
    QSaveFile layoutFile(runtimeLayoutPath());
    if (!layoutFile.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    const QByteArray contents = snapshot[QStringLiteral("runtimeLayout")].toString().toUtf8();
    if (layoutFile.write(contents) != contents.size()) {
        layoutFile.cancelWriting();
        return false;
    }
    return layoutFile.commit();
}

QJsonObject ProjectManager::sceneToJson(FlowScene *scene) const
{
    QJsonObject sceneJson;
    QJsonArray nodesArray;
    QJsonArray connectionsArray;
    
    // Save nodes with unique IDs
    QMap<NodeBase *, int> nodeIds;
    QMap<NodeBase *, QString> nodeUids;
    int nodeId = 0;
    for (NodeBase *node : scene->nodes()) {
        QJsonObject nodeJson = node->toJson();
        nodeJson["id"] = nodeId;
        nodeJson["moduleId"] = node->moduleId();
        nodeJson["executionSuccess"] = node->executionSuccess();
        nodeJson["nodeType"] = node->type();
        nodeJson["nodeName"] = node->name();
        QString nodeUid = node->property("vfpNodeUid").toString();
        if (nodeUid.isEmpty()) {
            nodeUid = vfp::domain::makeNodeUid();
            node->setProperty("vfpNodeUid", nodeUid);
        }
        nodeJson["uid"] = nodeUid;

        // 写入注册表类型 ID，使方案文件自描述。
        // 仅靠 nodeName（显示名）重建节点时，显示名被改名或被另一实现复用时
        // 会静默换成别的算子（参数名不同 → 参数丢失、按默认值运行）。
        const QString typeId = node->property("vfpNodeTypeId").toString();
        if (!typeId.isEmpty())
            nodeJson[kTypeIdKey] = typeId;

        // 兜底补齐位置/大小：个别节点历史上未链接基类 toJson（如 HalconImageSourceNode），
        // 会丢失 position/size 导致重载后全部堆到 (0,0)。
        if (!nodeJson.contains(QStringLiteral("position"))) {
            nodeJson["position"] = QJsonObject({
                {"x", node->position().x()},
                {"y", node->position().y()}
            });
        }
        if (!nodeJson.contains(QStringLiteral("size"))) {
            nodeJson["size"] = QJsonObject({
                {"width", node->size().width()},
                {"height", node->size().height()}
            });
        }

        
        // 保存输入端口信息
        QJsonArray inputPortsArray;
        for (Port *port : node->inputPorts()) {
            QJsonObject portJson;
            portJson["name"] = port->name();
            portJson["isConnected"] = port->isConnected();
            inputPortsArray.append(portJson);
        }
        nodeJson["inputPorts"] = inputPortsArray;
        
        // 保存输出端口信息
        QJsonArray outputPortsArray;
        for (Port *port : node->outputPorts()) {
            QJsonObject portJson;
            portJson["name"] = port->name();
            portJson["isConnected"] = port->isConnected();
            outputPortsArray.append(portJson);
        }
        nodeJson["outputPorts"] = outputPortsArray;

        // B2 的 inputBindings 由 HalconNode::toJson() 统一写入（片段复制等路径同样带上），
        // 这里不再重复拼装。
        nodesArray.append(nodeJson);
        nodeIds[node] = nodeId;
        nodeUids[node] = nodeUid;
        nodeId++;
    }
    
    // Save connections
    for (MyConnection *conn : scene->connections()) {
        QJsonObject connJson;
        Port *sourcePort = conn->sourcePort();
        Port *targetPort = conn->targetPort();
        
        if (sourcePort && targetPort) {
            NodeBase *sourceNode = sourcePort->node();
            NodeBase *targetNode = targetPort->node();
            
            if (nodeIds.contains(sourceNode) && nodeIds.contains(targetNode)) {
                QString edgeUid = conn->property("vfpEdgeUid").toString();
                if (edgeUid.isEmpty()) {
                    edgeUid = vfp::domain::makeEdgeUid();
                    conn->setProperty("vfpEdgeUid", edgeUid);
                }
                connJson["uid"] = edgeUid;
                connJson["sourceUid"] = nodeUids.value(sourceNode);
                connJson["targetUid"] = nodeUids.value(targetNode);
                connJson["sourceNode"] = nodeIds[sourceNode];
                connJson["sourcePortIndex"] = sourceNode->outputPorts().indexOf(sourcePort);
                connJson["targetNode"] = nodeIds[targetNode];
                connJson["targetPortIndex"] = targetNode->inputPorts().indexOf(targetPort);
                connectionsArray.append(connJson);
            }
        }
    }
    
    sceneJson["nodes"] = nodesArray;
    sceneJson["connections"] = connectionsArray;
    const QJsonObject extras = scene->extrasToJson();
    for (auto it = extras.constBegin(); it != extras.constEnd(); ++it)
        sceneJson[it.key()] = it.value();
    
    return sceneJson;
}

void ProjectManager::sceneFromJson(const QJsonObject &json, FlowScene *scene)
{
    // Clear existing scene
    scene->clearScene();
    
    // Load nodes
    QJsonArray nodesArray = json["nodes"].toArray();
    QMap<int, NodeBase *> nodeMap;
    QMap<QString, NodeBase *> nodeUidMap;
    QSet<QString> usedNodeUids;
    bool duplicateNodeUids = false;
    QSet<int> usedModuleIds;   ///< 已占用的模块号（防"同一个号两个算子"的脏文件）
    
    for (int i = 0; i < nodesArray.size(); ++i) {
        QJsonObject nodeJson = nodesArray[i].toObject();
        
        // 使用保存的节点类型和名称创建节点
        NodeBase::NodeType type = static_cast<NodeBase::NodeType>(nodeJson["nodeType"].toInt());
        QString nodeName = nodeJson["nodeName"].toString();
        QPointF pos(nodeJson["position"].toObject()["x"].toDouble(),
                    nodeJson["position"].toObject()["y"].toDouble());
        const QString wantTypeId = nodeJson[kTypeIdKey].toString();
        
        // ADR-002：typeId 是序列化身份，优先按它重建；只有缺失或未注册时才回退到
        // 旧的 nodeType+显示名路径，并由下方诊断保留"算子已下线/类型不匹配"的可见性。
        NodeBase *node = nullptr;
        if (!wantTypeId.isEmpty()) {
            registerAllNodes();
            node = NodeRegistry::instance().createById(wantTypeId, scene);
            if (node) {
                // 与 FlowScene::createNode 同序：先绑定归属再 init()，节点初始化期间即可查询场景。
                node->setFlowSceneRef(scene);
                node->init();
                scene->adoptNode(node, pos);
            }
        }
        if (!node)
            node = scene->createNode(type, pos, nodeName);
        if (node && !nodeName.isEmpty() && node->name() != nodeName)
            node->setName(nodeName);   // 恢复用户改名，typeId 仍是类型身份
        if (node) {
            // 算子类型一致性校验：识别「算子已下线被降级成通用算子」与「显示名被另一实现复用」
            // 两种情况。原实现为静默降级，算法直接消失或换成另一套实现而用户毫无察觉。
            const QString gotTypeId = node->property("vfpNodeTypeId").toString();
            if (gotTypeId.isEmpty()) {
                reportLoadNote(QStringLiteral("警告：方案中的算子未注册，已降级为通用算子（算法已丢失）: %1 期望类型: %2")
                               .arg(nodeName,
                                    wantTypeId.isEmpty() ? QStringLiteral("(旧版本方案未记录)")
                                                         : wantTypeId));
                // U-38：这一句过去只到"没装进来"为止，没说它同样改写落盘内容——通用算子不带
                // vfpNodeTypeId，于是下一次保存把文件里那一键整条去掉。只数「文件里本来带着类型号」的那些：
                // wantTypeId 为空的老方案本来就不带类型号，无从"丢失"，计进去就是虚报。
                if (!wantTypeId.isEmpty())
                    ++m_loadNodeTypeLossCount;
            } else if (!wantTypeId.isEmpty() && gotTypeId != wantTypeId) {
                reportLoadNote(QStringLiteral("警告：方案算子类型不匹配，已按当前实现加载: %1 期望: %2 实际: %3（参数可能不兼容，请核对该算子配置）")
                               .arg(nodeName, wantTypeId, gotTypeId));
                // U-38：键还在、但值被换成当前实现的类型号 ⇒ 下一次保存写出的不再是文件里那一个，
                // 与整键去掉同属"类型号这一类落盘损失"，共用一个计数器（合计句里同一句都说清）。
                ++m_loadNodeTypeLossCount;
            }

            node->fromJson(nodeJson);

            // 恢复模块号（节点身份）：{模块号.参数名} 引用、结果表键、配方键都按模块号索引，
            // 若加载后按"当前发号顺序"重发，旧方案里的引用会静默指向**另一个**算子。
            // 历史实现从不恢复模块号 ⇒ 号按文件里节点的出现顺序重发，而该顺序来自
            // FlowScene::nodes()（按指针地址排序），与创建顺序不保证一致（删过节点/地址复用即错位），
            // 于是跨模块引用会整体错位——表面正常、结果错误。
            // 防御：文件里出现重复/非法模块号时保留新发的号（宁可该引用失效，也不能一号两算子）。
            const int savedModuleId = nodeJson[QStringLiteral("moduleId")].toInt(0);
            if (savedModuleId > 0 && !usedModuleIds.contains(savedModuleId)) {
                node->setModuleId(savedModuleId);
            } else if (savedModuleId > 0) {
                reportLoadNote(QStringLiteral("警告：方案中出现重复模块号，保留本算子的新号: %1 %2")
                               .arg(savedModuleId).arg(nodeName));
            }
            // 双向唯一性：上面的"跳过恢复"只保证不重复占用**文件里**的号，但这个算子当前拿到的
            // 新号本身可能已被前面某个算子**恢复**成同一个值（实测踩到：两节点都成了 32）。
            // 模块号是执行器缓存与 {模块号.参数名} 引用的索引键，"一号两算子"会互相污染，
            // 故这里必须再确认一次，撞了就重新发号（宁可该引用失效，也不能一号两算子）。
            if (usedModuleIds.contains(node->moduleId())) {
                const int fresh = NodeBase::allocateModuleId();
                reportLoadNote(QStringLiteral("警告：模块号冲突（可能来自重复号的文件），已重新发号: %1->%2 %3")
                               .arg(node->moduleId()).arg(fresh).arg(nodeName));
                node->setModuleId(fresh);
            }
            usedModuleIds.insert(node->moduleId());

            int nodeId = nodeJson["id"].toInt();
            nodeMap[nodeId] = node;

            QString nodeUid = nodeJson.value(QStringLiteral("uid")).toString();
            if (nodeUid.isEmpty())
                nodeUid = vfp::domain::makeNodeUid();
            if (usedNodeUids.contains(nodeUid)) {
                duplicateNodeUids = true;
                reportLoadNote(QStringLiteral("警告：方案中出现重复稳定节点 UID，已重新生成该节点身份: %1")
                                   .arg(nodeName));
                nodeUid = vfp::domain::makeNodeUid();
            }
            usedNodeUids.insert(nodeUid);
            node->setProperty("vfpNodeUid", nodeUid);
            nodeUidMap.insert(nodeUid, node);
            
            // 恢复模块状态
            // 注意：executionSuccess是运行时状态，不应该从文件恢复
            // 但是我们需要确保节点有正确的输入输出端口配置
        }
    }
    
    // 输入订阅绑定（inputBindings）已在 node->fromJson()（HalconNode）里恢复。
    // 连线只按当前端口表接回：旧方案里指向"第 2..N 个输出/输入"的线在当前单输入/单输出
    // 契约下没有对应端口，一律按丢线留痕（U-38 口径），不再做旧端口号迁移。

    // Load connections
    QJsonArray connectionsArray = json["connections"].toArray();
    QSet<QString> usedEdgeUids;
    for (int i = 0; i < connectionsArray.size(); ++i) {
        QJsonObject connJson = connectionsArray[i].toObject();
        int sourceNodeId = connJson["sourceNode"].toInt();
        int sourcePortIndex = connJson["sourcePortIndex"].toInt();
        int targetNodeId = connJson["targetNode"].toInt();
        int targetPortIndex = connJson["targetPortIndex"].toInt();

        NodeBase *sourceNode = nullptr;
        NodeBase *targetNode = nullptr;
        const QString sourceUid = connJson.value(QStringLiteral("sourceUid")).toString();
        const QString targetUid = connJson.value(QStringLiteral("targetUid")).toString();
        const bool hasUidEndpoints = connJson.contains(QStringLiteral("sourceUid")) ||
                                     connJson.contains(QStringLiteral("targetUid"));
        if (hasUidEndpoints && !duplicateNodeUids) {
            if (!sourceUid.isEmpty() && !targetUid.isEmpty() &&
                nodeUidMap.contains(sourceUid) && nodeUidMap.contains(targetUid)) {
                sourceNode = nodeUidMap.value(sourceUid);
                targetNode = nodeUidMap.value(targetUid);
            }
        } else if (nodeMap.contains(sourceNodeId) && nodeMap.contains(targetNodeId)) {
            sourceNode = nodeMap.value(sourceNodeId);
            targetNode = nodeMap.value(targetNodeId);
        }

        if (sourceNode && targetNode) {
            
            if (sourcePortIndex >= 0 && sourcePortIndex < sourceNode->outputPorts().size() &&
                targetPortIndex >= 0 && targetPortIndex < targetNode->inputPorts().size()) {
                Port *sourcePort = sourceNode->outputPorts()[sourcePortIndex];
                Port *targetPort = targetNode->inputPorts()[targetPortIndex];

                MyConnection *connection = scene->createConnection(sourcePort, targetPort, true);
                if (connection) {
                    QString edgeUid = connJson.value(QStringLiteral("uid")).toString();
                    if (edgeUid.isEmpty() || usedEdgeUids.contains(edgeUid))
                        edgeUid = vfp::domain::makeEdgeUid();
                    usedEdgeUids.insert(edgeUid);
                    connection->setProperty("vfpEdgeUid", edgeUid);
                }
            } else {
                // U-38：原实现这里静默跳过 ⇒ 文件里那条线在下一次保存整条不再写回，而现场读不出任何迹象。
                // 最常见的原因是源算子被降级：它的端口清单被改写成通用算子的那一份（1 出 1 入），
                // 指向第 2 个及以后出端口的线于是越界。
                reportLoadNote(QStringLiteral("警告：方案中的连线未接回: %1[%2]->%3[%4]（两端现有出/入端口数 %5/%6）")
                                   .arg(sourceNode->name()).arg(sourcePortIndex)
                                   .arg(targetNode->name()).arg(targetPortIndex)
                                   .arg(int(sourceNode->outputPorts().size()))
                                   .arg(int(targetNode->inputPorts().size())));
                ++m_loadEdgeLossCount;
            }
        } else {
            // 稳定 UID 端点缺失或端点算子整条没进表时，挂在它下面的线同样落不回文件。
            reportLoadNote(QStringLiteral("警告：方案中的连线未接回: 端点算子缺失（源 %1 目标 %2，端口 %3/%4）")
                               .arg(sourceNodeId).arg(targetNodeId)
                               .arg(sourcePortIndex).arg(targetPortIndex));
            ++m_loadEdgeLossCount;
        }
    }

    QStringList fixtureNotes;
    scene->extrasFromJson(json, &fixtureNotes);
    // U-31：夹具条目在载入侧被降级（矩阵项数／元素不合形，或位姿读不出来）时必须留痕——
    // 静默丢弃的表现是"方案打开后夹具的矩阵不见了"，而算子那边只是按既有形态判红。
    for (const QString &n : fixtureNotes)
        reportLoadNote(QStringLiteral("方案加载：夹具条目降级 %1").arg(n));
    m_loadRawLossCount += fixtureNotes.size();   // 键名留着、矩阵被写成空——同一次保存的后果

    // 载入后清空撤销/重做历史（2026-10-25 复核 P2-2）：上面的 createNode /
    // createConnection 每一步都会 recordUndo（载入路径不置 m_restoring，那个标志只在
    // restoreSnapshot 内置位）。不清的话，一个 20 节点的方案载入后撤销栈里约堆着 39 个
    // 半成品快照（上限 50），用户打开方案按一次 Ctrl+Z 就把刚载入的流程拆掉——
    // "一打开就坏"的观感。放在 sceneFromJson 末尾而不是 buildScenesFromJson：所有调用方
    // （打开方案、崩溃恢复、测试、片段）都经这里，少一处漏一个。
    scene->clearUndoHistory();
}
