#pragma once

#include "ProjectPaths.h"
#include <QObject>
#include <QString>
#include <QJsonObject>
#include <QList>

#include <functional>
#include <utility>

class FlowScene;
class QWidget;

class ProjectManager : public QObject
{
    Q_OBJECT

public:
    struct LoadStateSnapshot {
        QString lastFilePath;
        QString schemeAnchorPath;
        bool readonlyLoaded = false;
        QString integrityNote;
        QJsonObject loadedRoot;
        bool refusedForOutsidePaths = false;
        bool refusedForIntegrity = false;
    };

    ProjectManager(QObject *parent = nullptr);
    ~ProjectManager();

    bool saveProject(const QString &filePath, const QList<FlowScene *> &scenes);
    bool loadProject(const QString &filePath, QList<FlowScene *> &scenes,
                     const QString &passphrase = QString(),
                     /// 路径门禁/相对路径解析的原方案锚点；崩溃恢复传原路径而非临时导出路径
                     const QString &schemeAnchorPath = QString());
    LoadStateSnapshot snapshotLoadState() const;
    void restoreLoadState(const LoadStateSnapshot &snapshot);

    /// 导出加密 / 只读方案（G-P1-10）。
    /// passphrase 非空时加密（AES-256-CTR + PBKDF2-HMAC-SHA256）；readonly 置只读标志。
    /// 返回是否成功落盘；成功时同步记录 m_lastFilePath 与只读状态。
    bool exportEncryptedProject(const QString &filePath, const QList<FlowScene *> &scenes,
                                const QString &passphrase, bool readonly);

    /// 导出单个流程为明文 JSON（.prc）。过写闸/角色闸（与方案保存导出口径一致），
    /// QSaveFile 原子写并校验短写，不改动方案锚与只读旗；失败时 error 给出原因。
    bool exportFlowToFile(const QString &filePath, FlowScene *scene, QString *error = nullptr);

    /// 最近一次 loadProject 是否以只读形态加载（加密只读包 / 非加密只读包）。
    bool isReadonlyLoaded() const { return m_loadedReadonly; }
    void resetReadonlyFlag() { m_loadedReadonly = false; }
    /// P9：中止载入（执行器超时）时回滚到载入前的只读状态
    void setReadonlyLoaded(bool v) { m_loadedReadonly = v; }

    /// 为 commitLoadedGlobals 失败后的整组回滚提供快照；loadProject 只解析候选场景和元数据，
    /// 主窗口确认旧执行器停稳后才提交全局配置，停止超时路径不触碰这组全局状态。
    bool snapshotGlobals(QJsonObject &snapshot) const;
    bool restoreGlobals(const QJsonObject &snapshot);

    /// 最近一次 loadProject 成功载入文件的旧格式注记（176 行）：
    /// v1 明文打包无完整性校验位 / 裸 JSON 无信封——非空时 UI 载入侧加注一句；
    /// 加密信封与 v2 明文打包（带 HMAC 位）载入后为空。
    QString lastIntegrityNote() const { return m_lastIntegrityNote; }
    /// 中止切换时回滚 loadProject 提前提交的注记（与 lastFilePath/readonly 同组）
    void setLastIntegrityNote(const QString &note) { m_lastIntegrityNote = note; }

    /// 最近一次 loadProject 是否因「方案目录外绝对路径未获确认」而拒载（U-201）。
    /// 窗口侧据此给一句准确的话（而不是笼统的「文件不存在或格式损坏」）。
    bool lastLoadRefusedForOutsidePaths() const { return m_lastLoadRefusedForOutsidePaths; }

    /// 最近一次 loadProject 是否因「旧明文打包（无完整性位）」而拒载（U-204）。
    /// 与上一条同类：拒载有具体原因，窗口侧据此给准确的话。
    bool lastLoadRefusedForIntegrity() const { return m_lastLoadRefusedForIntegrity; }

    /// 文件是否为需口令的加密信封（供 UI 在打开前决定是否弹入口令框）。
    static bool fileNeedsPassphrase(const QString &filePath);

    /// 组装整个方案（场景 + 全局配置 + 运行界面布局）为 JSON 根对象。
    /// 手动保存与自动保存**必须共用它**：两套序列化会分叉，而分叉的表现是"崩溃恢复出来的
    /// 方案缺东西 / 与手动保存的内容不一致"——现场极难发现，故此处不留第二份实现。
    QJsonObject buildProjectJson(const QList<FlowScene *> &scenes) const;
    /// 把方案 JSON 应用到场景列表与各全局管理器（loadProject 与崩溃恢复共用）。
    /// 非 const：内部要调用非 const 的 sceneFromJson，且会改写全局管理器单例。
    bool applyProjectJson(const QJsonObject &root, QList<FlowScene *> &scenes);

    /// 方案目录外路径的确认器（U-201 载入门禁；U-215 起相对逃逸与目录外绝对同权）：
    /// 入参是本次载入的路径审查结果，
    /// 返回 true = 放行载入；false = 拒载（当前方案保持不变）。
    /// 未装确认器 = 拒载（fail-closed：没有操作员就没有确认，CI 与无界面调用同样不得默认放行）。
    using OutsidePathConfirmer = std::function<bool(const ProjectPaths::PathReview &)>;
    void setOutsidePathConfirmer(OutsidePathConfirmer confirmer)
    {
        m_outsidePathConfirmer = std::move(confirmer);
    }

    /// 交互式保存：弹文件对话框（.vfp 补全）+ 保存 + 成功/失败提示框。
    /// 返回是否保存成功；savedPath 在用户选定路径后即被赋值（取消则为空串）。
    bool saveProjectInteractive(QWidget *parent, const QList<FlowScene *> &scenes,
                                QString *savedPath = nullptr);
    /// 交互式选择要打开的方案文件（.vfp）；取消返回空串
    static QString askOpenProjectPath(QWidget *parent);

    /// 单场景序列化（供撤销/重做快照复用）
    QJsonObject sceneToJson(FlowScene *scene) const;
    /// 从 JSON 恢复单场景（清空并重建节点/连线）
    void sceneFromJson(const QJsonObject &json, FlowScene *scene);

    /// 最近一次 loadProject/saveProject/reset 手动打开赋予的方案文件路径。
    /// 同时喂数 ProjectPaths 进程级基目录快照位（179 行）：节点执行线程经它解析相对路径，
    /// 故走有界互斥而非裸成员读写。
    void setLastFilePath(const QString &path);
    QString lastFilePath() const;
    QString annotationDir() const;

    /// loadProject 成功解析出的 root；全局配置的提交由调用方在旧执行器停稳后显式调用
    /// commitLoadedGlobals() 完成——避免"场景没换、相机却被强关"的半切换态。
    QJsonObject lastLoadedRoot() const { return m_lastLoadedRoot; }
    bool commitLoadedGlobals();

signals:
    /// U-34（推进计划 §3.32 登记未修第 2 条那一格的可见面）：载入期每发生一条
    /// 「降级／被拒／按现状加载」留痕就发一句人话。产线侧唯一的接线在 ProjectLoadNotes.h，
    /// 由 MainWindow 把每一句写进气窗日志面板；本类同时保留 VFP_DEBUG 那一份（崩溃日志文件），
    /// 两条面共用同一份文案，不各写一遍。
    void loadNote(const QString &note);
private:
    /// 一句载入期留痕走两条面：崩溃日志文件（VFP_DEBUG，改前唯一那条）与可见面信号 loadNote。
    /// 文案在这里拼一遍，载入期八个站点都调它。
    void reportLoadNote(const QString &text);

    /// 建场景（只建场景，不碰全局配置）：U-201 起载入面拆成「建场景 → 路径审查与确认 →
    /// 应用全局配置」——拒载时全局配置（相机／触发／通讯／标定／运行界面布局）不得被这次
    /// 载入改动，否则会出现「场景没接管、全局配置已换」的半装载现场。
    bool buildScenesFromJson(const QJsonObject &root, QList<FlowScene *> &scenes);
    /// 应用全局配置与运行界面布局（U-201：从 applyProjectJson 里拆出，与建场景分开）。
    /// 返回 false = 全局配置未能完整装入（通信设备有条目建不出来），调用方须回滚并拒收方案
    bool applyGlobalsFromJson(const QJsonObject &root);
    /// 路径审查 ＋ 显式确认（U-201）：本次载入含方案目录外绝对路径时必须取得一次确认；
    /// 未确认（含未装确认器）即拒载——清空场景清单（不留半装载）并留痕，返回 false。
    bool confirmOutsideSchemePaths(QList<FlowScene *> &scenes, const QString &schemeFilePath);

    /// 目录外路径的确认器（未装 = 拒载，见 setOutsidePathConfirmer）。
    OutsidePathConfirmer m_outsidePathConfirmer;

    QString m_lastFilePath;
    QString m_lastIntegrityNote;
    /// 最近一次成功 loadProject 解析出的 root（全局配置延迟到执行器停稳后提交）
    QJsonObject m_lastLoadedRoot;
    bool m_loadedReadonly = false;
    /// U-201：最近一次载入是否被「目录外绝对路径未获确认」拒载（每次载入复位）。
    bool m_lastLoadRefusedForOutsidePaths = false;
    /// U-204：最近一次载入是否被「旧明文打包（无完整性位）」拒载（每次载入复位）。
    bool m_lastLoadRefusedForIntegrity = false;
    /// U-36：本次载入有多少条「原始载荷没进内存表」——按两条通道数（标定整条被拒／夹具侧降级），
    /// 其中夹具那条通道装着两类不同后果：矩阵或位姿作废（键名保留、载荷写成空）与键名为空整条跳过
    /// （不进表、无键名可保留 ⇒ 保存后整条不再写回），合起来是三种落盘损失（U-37 复核意见 S-1）。
    /// 只有这三种的载荷会在下一次保存时从方案文件里消失或变空（其余留痕不改写落盘内容）。
    /// ↑这半句由 U-38 实测证否，原文保留不删：算子侧还有下面两个计数器覆盖的一族，它们同样改写落盘
    /// 内容（取证读数 build/u38_probe/u38_gate_before.raw.txt）。
    int m_loadRawLossCount = 0;
    /// U-38：算子侧的落盘损失另数，不与上面那个合并——上面那个管「标定／夹具的载荷没进表」，
    /// 这两个管「方案里的算子与连线在下一次保存时被改写或整条不再写回」。分两条通道各自成句，
    /// 现场才能看出损失出在哪一侧（合成一句就只能知道"共几项"而不知道丢了什么）。
    /// 类型号一类：文件里带的类型号被整键去掉（算子已下线 ⇒ 降级成通用算子，它不再带 vfpNodeTypeId），
    /// 或被换成当前实现的类型号（显示名被另一实现复用）——两种都让下一次保存写出的不再是文件里那一个。
    int m_loadNodeTypeLossCount = 0;
    /// 连线一类：文件里的一条连线没能接回（端口下标越界或端点算子缺失）⇒ 下一次保存整条不再写回。
    /// 降级算子的出端口清单被改写成通用算子的那一份是同一次降级的另一半后果，不单列成一项
    /// （那会把一次损失数两遍），但要在合计句里点名。
    int m_loadEdgeLossCount = 0;
};
