#pragma once

#include "HalconNode.h"
#include "InspectionRecord.h"
#include <QLineEdit>
#include <QCheckBox>

/// 数据记录算子 — 将检测结果写入数据库（AppDatabase）
/// 对应 VM 4.4 的「数据记录」工具
class RecordNode : public HalconNode
{
    Q_OBJECT
public:
    explicit RecordNode(QObject *parent = nullptr);

    void init() override;
    void run(bool autoSwitch = true) override;
    bool process() override;
    void setParam(const QString &name, const QVariant &value) override;
    QVariant getParam(const QString &name) const override;
    QWidget *createParamPanel() override;
    void updateParamPanel(QWidget *panel) override;
    QJsonObject toJson() const override;
    void fromJson(const QJsonObject &json) override;

    /// 本次 run() 的即时落库结果。执行器据此决定是否还要纳入轮末重试/JSONL 批次：
    /// 输入守卫在 run() 之前失败时为 NotAttempted；只有 Written 才能跳过通用节点记录。
    enum class DirectWriteStatus { NotAttempted, Written, Failed };
    DirectWriteStatus directWriteStatus() const { return m_directWriteStatus; }
    /// Failed 时返回本次未能确认写入的原始记录；其它状态返回空。
    QList<InspectionRecord> failedDirectWriteRecords() const { return m_failedDirectWriteRecords; }

private:
    DirectWriteStatus m_directWriteStatus = DirectWriteStatus::NotAttempted;
    QList<InspectionRecord> m_failedDirectWriteRecords;
    // S1 残留收口（第二批）：flowName / nodeName / passed 的唯一来源是参数表（默认值在 init() 写入），
    // 不再保留无锁成员镜像——run() 在执行线程读它们，界面线程会写。
    // 注：passed 是"要记录成什么结果"的**输入型参数**（界面复选框设置），不是执行产出的结果，
    // 故与 imageWidth 那类"结果回读"不同，属本批收口范围。

    QLineEdit *m_flowNameEdit = nullptr;
    QLineEdit *m_nodeNameEdit = nullptr;
    QCheckBox *m_passedCheck = nullptr;
};
