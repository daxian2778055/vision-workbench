#include "RecordNode.h"
#include "DataObject.h"
#include "Port.h"
#include "PortDataType.h"
#include "AppDatabase.h"
#include "FlowExecutor.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QUuid>

RecordNode::RecordNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u6570\u636E\u8BB0\u5F55"));
    m_type = OUTPUT;
}

void RecordNode::init()
{
    addInputPort(QStringLiteral("\u68C0\u6D4B\u7ED3\u679C"), PortDataType::String);
    addOutputPort(QStringLiteral("\u901A\u8FC7\u72B6\u6001"), PortDataType::Bool);

    m_params[QStringLiteral("flowName")] = QStringLiteral("\u6D41\u7A0B 1");
    m_params[QStringLiteral("nodeName")] = QStringLiteral("\u6570\u636E\u8BB0\u5F55");
    m_params[QStringLiteral("passed")] = true;
    registerParams({
        makeStringParam(QStringLiteral("flowName"), QStringLiteral("\u6D41\u7A0B 1"),
                        QStringLiteral("流程名")),
        makeStringParam(QStringLiteral("nodeName"), QStringLiteral("\u6570\u636E\u8BB0\u5F55"),
                        QStringLiteral("节点名")),
        makeBoolParam(QStringLiteral("passed"), true, QStringLiteral("记录为通过"))});
    setParamTooltip(QStringLiteral("flowName"),
                    QStringLiteral("记录里显示的流程名"));
    setParamTooltip(QStringLiteral("nodeName"),
                    QStringLiteral("记录里显示的节点名"));
    setParamTooltip(QStringLiteral("passed"),
                    QStringLiteral("记录为通过（OK）还是不通过（NG）"));
}

bool RecordNode::process()
{
    // 每次执行先撤销上一轮的即时写库结论；若输入守卫在 run() 之前失败，
    // 执行器看到的仍是 NotAttempted，不能沿用上一轮的 Written。
    m_directWriteStatus = DirectWriteStatus::NotAttempted;
    m_failedDirectWriteRecords.clear();
    // W-2：空载不得绿灯——结果必须由「检测结果」端口算出，统一走基类数据端口契约
    return processDataOutputs();
}

void RecordNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不经过 process() 的每轮清场：先作废上一轮原因。
    invalidateRoundReasonFields();
    m_directWriteStatus = DirectWriteStatus::NotAttempted;
    m_failedDirectWriteRecords.clear();
    // 参数唯一来源：本轮各取一次（局部快照）——避免逐次加锁，并保证"写入数据库的值"与"输出端口的值"一致
    const QString flowName = getParam(QStringLiteral("flowName")).toString();
    const QString nodeName = getParam(QStringLiteral("nodeName")).toString();
    const bool passed = getParam(QStringLiteral("passed")).toBool();

    QString valueStr;
    auto data = getInputData(0);
    if (data) {
        const QVariant var = data->primaryValue();   // B1：测量结果也落库
        if (var.canConvert<QString>()) {
            valueStr = var.toString();
        }
    }

    // 写入数据库
    // P1：这条返回值原来直接丢掉，落库失败时节点照样输出「通过状态」并绿灯——
    // 检测结果就静默消失了（现场只能靠翻 crash.log 发现少了记录）。
    // 现在按本仓判红契约处理：moduleStatus=false + lastError 原因，由基类作废输出、
    // 执行器把原因推给结果面板/CSV（见 include/NodeResultFields.h 的 U-18 口径）。
    // 轮次身份由执行器在首个节点前发布；脱离执行器的预览/手工/局部执行返回空值，
    // 数据库写 NULL，不能把这些行伪造成某一轮检测。成功时不并入执行器轮末批次；
    // 失败时保留原始记录，由执行器转入轮末重试/JSONL 兜底。
    QString runId;
    quint64 roundId = 0;
    if (FlowExecutor *executor = ownerExecutor()) {
        const auto identity = executor->currentRoundIdentity();
        runId = identity.runId;
        roundId = identity.roundId;
    }
    const QString recordId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const bool saved = AppDatabase::instance()->saveInspectionResult(
        flowName, nodeName, passed, valueStr, runId, roundId, recordId);
    if (!saved) {
        m_directWriteStatus = DirectWriteStatus::Failed;
        // 保留与即时写入完全相同的业务字段和 recordId；轮末重试沿用同一 ID。
        // 若首次请求实际已提交，唯一约束会阻止重复行，失败批次再由 JSONL 幂等重放收口。
        m_failedDirectWriteRecords.append(InspectionRecord{
            0, flowName, nodeName, passed, valueStr, QDateTime(), recordId, runId, roundId});
        m_params[QStringLiteral("moduleStatus")] = false;
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("检测结果未写入数据库(%1/%2): %3")
                .arg(flowName, nodeName, AppDatabase::instance()->lastDatabaseError());
        // 直接 run() 失败轮也不得残留上一轮“通过状态”输出
        setOutputData(0, QSharedPointer<DataObject>());
        return;
    }
    m_directWriteStatus = DirectWriteStatus::Written;

    auto obj = QSharedPointer<DataObject>::create(DataObject::DataType::Bool, QVariant(passed));
    setOutputData(0, obj);
    m_params[QStringLiteral("moduleStatus")] = true;
}

void RecordNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类加锁 + 校验），不再维护无锁成员镜像
    HalconNode::setParam(name, value);
}

QVariant RecordNode::getParam(const QString &name) const
{
    return HalconNode::getParam(name);
}

QWidget *RecordNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u6570\u636E\u8BB0\u5F55</b>")));
    layout->addWidget(new QLabel(QStringLiteral("\u5C06\u8F93\u5165\u7684\u68C0\u6D4B\u7ED3\u679C\u5199\u5165\u6570\u636E\u5E93\u3002")));

    layout->addWidget(new QLabel(QStringLiteral("\u6D41\u7A0B\u540D:")));
    m_flowNameEdit = new QLineEdit();
    m_flowNameEdit->setObjectName(QStringLiteral("flowName"));
    m_flowNameEdit->setText(getParam(QStringLiteral("flowName")).toString());
    layout->addWidget(m_flowNameEdit);

    layout->addWidget(new QLabel(QStringLiteral("\u8282\u70B9\u540D:")));
    m_nodeNameEdit = new QLineEdit();
    m_nodeNameEdit->setObjectName(QStringLiteral("nodeName"));
    m_nodeNameEdit->setText(getParam(QStringLiteral("nodeName")).toString());
    layout->addWidget(m_nodeNameEdit);

    m_passedCheck = new QCheckBox(QStringLiteral("\u901A\u8FC7"));
    m_passedCheck->setObjectName(QStringLiteral("passed"));
    m_passedCheck->setChecked(getParam(QStringLiteral("passed")).toBool());
    layout->addWidget(m_passedCheck);

    connect(m_flowNameEdit, &QLineEdit::editingFinished, this, [this]() {
        setParam(QStringLiteral("flowName"), m_flowNameEdit->text());
    });
    connect(m_nodeNameEdit, &QLineEdit::editingFinished, this, [this]() {
        setParam(QStringLiteral("nodeName"), m_nodeNameEdit->text());
    });
    connect(m_passedCheck, &QCheckBox::toggled, this, [this](bool checked) {
        setParam(QStringLiteral("passed"), checked);
    });

    layout->addStretch();
    return panel;
}

void RecordNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *e = panel->findChild<QLineEdit *>(QStringLiteral("flowName"))) {
        QSignalBlocker b(e);
        e->setText(getParam(QStringLiteral("flowName")).toString());
    }
    if (auto *e = panel->findChild<QLineEdit *>(QStringLiteral("nodeName"))) {
        QSignalBlocker b(e);
        e->setText(getParam(QStringLiteral("nodeName")).toString());
    }
    if (auto *cb = panel->findChild<QCheckBox *>(QStringLiteral("passed"))) {
        QSignalBlocker b(cb);
        cb->setChecked(getParam(QStringLiteral("passed")).toBool());
    }
}

QJsonObject RecordNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    // 顶层键保留（老读取方兼容），值一律取自参数表（唯一来源）
    obj[QStringLiteral("flowName")] = QJsonValue::fromVariant(getParam(QStringLiteral("flowName")));
    obj[QStringLiteral("nodeName")] = QJsonValue::fromVariant(getParam(QStringLiteral("nodeName")));
    obj[QStringLiteral("passed")] = QJsonValue::fromVariant(getParam(QStringLiteral("passed")));
    return obj;
}

void RecordNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // 3 个参数由基类从 params 恢复（唯一来源）
    // 兼容更早方案：三个键曾只存在顶层（无 params 段）。旧实现均带默认值
    // （`.toString(m_flowName)` / `.toBool(m_passed)` = 缺键保留原值），故用 contains 守卫。
    if (!json.contains(QStringLiteral("params"))) {
        if (json.contains(QStringLiteral("flowName")))
            setParam(QStringLiteral("flowName"), json.value(QStringLiteral("flowName")).toVariant());
        if (json.contains(QStringLiteral("nodeName")))
            setParam(QStringLiteral("nodeName"), json.value(QStringLiteral("nodeName")).toVariant());
        if (json.contains(QStringLiteral("passed")))
            setParam(QStringLiteral("passed"), json.value(QStringLiteral("passed")).toVariant());
    }
}
