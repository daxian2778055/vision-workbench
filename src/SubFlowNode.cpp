#include "SubFlowNode.h"
#include "FlowExecutor.h"
#include "DataObject.h"
#include "Port.h"
#include "PortDataType.h"
#include <QLineEdit>
#include <QVBoxLayout>
#include <QLabel>
#include <QSignalBlocker>

SubFlowNode::SubFlowNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u5B50\u6D41\u7A0B"));   // 子流程
    m_type = LOGIC;
}

void SubFlowNode::init()
{
    addInputPort(QStringLiteral("\u6570\u636E\u8F93\u5165"), PortDataType::Any);
    addOutputPort(QStringLiteral("\u6570\u636E\u8F93\u51FA"), PortDataType::Any);

    m_params[QStringLiteral("subFlowName")] = QString();
    registerParam(makeStringParam(QStringLiteral("subFlowName"), QString(),
                                  QStringLiteral("子流程名称")));
    setParamTooltip(QStringLiteral("subFlowName"),
                    QStringLiteral("要调用的子流程名称"));
}

bool SubFlowNode::invoke()
{
    auto ctx = ownerContext();
    FlowExecutor *exec = ownerExecutor();   // 残余面：执行子流程这一处是方法调用（见 NodeBase 注释）
    if (!ctx || !exec) {
        // 设计期 / 节点自检（runNodeSelfTest 只调 run 且无执行器上下文）：
        // 空转成功并清输出，不留上一轮残留（P1）。
        // P3c：无令牌的本体（栈上/测试用）同样借不到执行器 ⇒ 与"无上下文"同口径空转，
        // 不把空指针送进 executeSubFlow。生产路径上令牌由界面侧强持 ⇒ 走到这里必不为空。
        setOutputData(0, QSharedPointer<DataObject>());
        return true;
    }
    // 失败语义在 executeSubFlow 内收口：具体哪个子节点失败、递归/未定义原因都带在错误里
    return exec->executeSubFlow(this);
}

bool SubFlowNode::process()
{
    // 自定义 process() 不经过基类数据/图像清场：轮首作废上一轮原因，按本轮调用结果写状态。
    invalidateRoundReasonFields();
    const bool ok = invoke();
    if (ok) {
        m_params[QStringLiteral("moduleStatus")] = true;
        m_params.remove(QStringLiteral("lastError"));
    } else {
        m_params[QStringLiteral("moduleStatus")] = false;
        if (m_params.value(QStringLiteral("lastError")).toString().trimmed().isEmpty()) {
            m_params[QStringLiteral("lastError")] =
                QStringLiteral("子流程执行失败（详见执行错误日志）");
        }
        // 失败轮不得残留上一轮/半成品输出。
        setOutputData(0, QSharedPointer<DataObject>());
    }
    return ok;
}

void SubFlowNode::run(bool /*autoSwitch*/)
{
    // 生产执行走 execute() → process()（有布尔返回值）；
    // run() 仅服务节点自检/调试，复用 process() 保证状态与原因口径一致。
    process();
}

QWidget *SubFlowNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u5B50\u6D41\u7A0B</b>")));
    layout->addWidget(new QLabel(QStringLiteral("\u5B50\u6D41\u7A0B\u540D\u79F0\uFF08\u9700\u4E0E\u300C\u5B9A\u4E49\u4E3A\u5B50\u6D41\u7A0B\u300D\u65F6\u7684\u540D\u5B57\u4E00\u81F4\uFF09:")));

    m_nameEdit = new QLineEdit();
    m_nameEdit->setObjectName(QStringLiteral("subFlowName"));
    m_nameEdit->setText(getParam(QStringLiteral("subFlowName")).toString());
    layout->addWidget(m_nameEdit);

    layout->addWidget(new QLabel(QStringLiteral(
        "\u63D0\u793A\uFF1A\u5148\u9009\u4E2D\u4E00\u6BB5\u6D41\u7A0B\uFF08\u22652 \u4E2A\u7B97\u5B50\uFF0C\u5355\u8FDB\u5355\u51FA\u3001"
        "\u4E0D\u4E0E\u6210\u5458\u5916\u8FDE\u7EBF\uFF09\uFF0C\u518D\u7528\u300C\u7F16\u8F91 \u2192 \u5B9A\u4E49\u4E3A\u5B50\u6D41\u7A0B\u300D"
        "\u8D77\u540D\uFF1B\u540D\u5B57\u5199\u9519\u6267\u884C\u65F6\u4F1A\u62A5\u300C\u672A\u5B9A\u4E49\u300D\u3002")));

    connect(m_nameEdit, &QLineEdit::textEdited, this, [this](const QString &text) {
        setParam(QStringLiteral("subFlowName"), text);
    });

    layout->addStretch();
    return panel;
}

void SubFlowNode::updateParamPanel(QWidget *panel)
{
    if (!panel)
        return;
    if (auto *edit = panel->findChild<QLineEdit *>(QStringLiteral("subFlowName"))) {
        QSignalBlocker b(edit);
        edit->setText(getParam(QStringLiteral("subFlowName")).toString());
    }
}

QJsonObject SubFlowNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    // 顶层键保留（老读取方兼容），值取自参数表（唯一来源）
    obj[QStringLiteral("subFlowName")] = getParam(QStringLiteral("subFlowName")).toString();
    return obj;
}

void SubFlowNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // subFlowName 由基类从 params 恢复（唯一来源）
    if (!json.contains(QStringLiteral("params")) && json.contains(QStringLiteral("subFlowName"))) {
        setParam(QStringLiteral("subFlowName"), json.value(QStringLiteral("subFlowName")).toVariant());
    }
}
