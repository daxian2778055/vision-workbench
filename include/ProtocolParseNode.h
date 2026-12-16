#pragma once

#include "HalconNode.h"
#include <QComboBox>
#include <QTableWidget>
#include <QLineEdit>
#include <QVariant>
#include <QPointer>

class QLabel;

/// 字段定义：协议解析后输出的每个字段
struct ParseFieldDef {
    QString name;     /// 字段名
    QString type;     /// "int", "float", "string"
    int index = 0;    /// 在分隔符数组中的索引；仅 indexValid=true 时可信
    bool indexValid = true;
    QVariant rawIndex; /// 面板/外部配置中的原始索引；非法值原样保留，禁止静默改成 0
};

/// 协议解析算子 — 将接收到的字符串按分隔符拆分并输出 JSON 字符串
/// 输入: String（原始数据）
/// 输出: String（JSON 格式，如 {"X":123.45,"str":"OK"}）
/// 对应 VM 4.4 的「协议解析」工具
class ProtocolParseNode : public HalconNode
{
    Q_OBJECT
public:
    explicit ProtocolParseNode(QObject *parent = nullptr);

    void init() override;
    void run(bool autoSwitch = true) override;
    bool process() override;
    QVariant getParam(const QString &name) const override;
    QWidget *createParamPanel() override;
    void updateParamPanel(QWidget *panel) override;
    QJsonObject toJson() const override;
    void fromJson(const QJsonObject &json) override;

private:
    void refreshFieldTable();
    void rebuildFieldsFromTable();
    /// 返回空串表示配置合法；否则返回可直接显示的逐字段错误汇总。
    QString validateFieldDefinitions(const QList<ParseFieldDef> &fields,
                                     bool delimiterEmpty) const;
    void showConfigError(const QString &error);

    // S1 残留收口：delimiter 与字段定义列表（fieldDefs）的唯一来源都是参数表，不再保留无锁成员镜像。
    // 此前界面线程点"应用"会 clear()/append() 这个列表，而执行线程正在迭代它 —— 属"容器迭代中被改"
    // 的崩溃面（比标量撕裂更硬）。列表在参数表里以 QVariantList<QVariantMap{name,type,index}> 存放
    // （本仓首个列表型参数；init() 已登记 ParamType::VariantList），读取侧拿到的是值拷贝，
    // 天然免疫就地修改；归一化只校验顶层形态，元素原值（含非法索引）交给执行期校验。

    QLineEdit *m_delimiterEdit = nullptr;
    QTableWidget *m_fieldTable = nullptr;
    QPointer<QLabel> m_configStatus;
    /// 最近一次从参数表重建/应用的字段配置；相同配置触发的执行后刷新
    /// 不得清空用户尚未点击“应用”的表格编辑。
    QVariantList m_panelFieldDefs;
};
