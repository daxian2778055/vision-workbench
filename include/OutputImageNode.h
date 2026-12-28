#pragma once

#include "HalconNode.h"

#include <functional>

/// 输出图像节点（图像采集分组）：把当前输入图像按目录 + 命名规则保存到硬盘。
/// 与「写入文件」(WriteFileNode) 的区别：那个是固定单文件覆盖，本节点按规则逐张命名，
/// 便于产线连续存图/追溯；启用「大文件存图」策略时自动改为攒批写 .dat，不绕过策略。
/// 存图条件、日期目录、存储方式、磁盘剩余空间、最大保存天数对标 VM 4.4「输出图像」基本参数。
class OutputImageNode : public HalconNode
{
    Q_OBJECT
public:
    explicit OutputImageNode(QObject *parent = nullptr);

    void init() override;
    void run(bool autoSwitch = true) override;
    /// 本节点在 run() 里自行检查空输入并写 lastError，不用基类的无因判红
    bool requiresInputImage() const override { return false; }
    QWidget *createParamPanel() override;
    void updateParamPanel(QWidget *panel) override;

    /// 按 namePattern 展开出本次保存的完整路径（公开供测试/日志使用）。
    /// overwrite=false 时自动在末尾追加序号避开同名；返回空串表示参数非法。
    /// verdict 为本轮判定（"OK"/"NG"/空）：非空时写进文件名，并分到同名子目录。
    QString resolveSavePath(QString *error = nullptr, const QString &verdict = QString()) const;

    /// WS-06：本轮实际写入/入队的图片路径；未存图或大文件批次尚未落盘时返回空串。
    QString lastSavedImagePath() const;

private:
    /// 按「触发保存」设置决定本轮是否存图。返回 false 表示配置或触发变量无效（error 有原因）。
    bool evaluateSaveTrigger(bool *shouldSave, QString *verdict, QString *error) const;
    /// 磁盘剩余空间检查；「覆盖存储」时先清理登记过的最旧图片。空间仍不足返回 false。
    bool ensureFreeSpace(const QString &root, QString *error) const;
    /// 从上次用过的序号继续找空闲名，避免目录里图越多、每次存图探测越久。
    /// nameForSeq 给出某序号对应的完整路径；1~99999 都被占用时返回空串。
    QString nextFreePath(const QString &key, const std::function<QString(int)> &nameForSeq) const;

    mutable QString m_seqKey;   ///< 序号所属的「目录+文件名主干」
    mutable int m_seqHint = 1;  ///< 该主干下次开始探测的序号
};
