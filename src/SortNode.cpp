#include "SortNode.h"
#include "DataObject.h"
#include "Port.h"
#include "PortDataType.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <algorithm>
#include <cmath>

SortNode::SortNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u6570\u636E\u6392\u5E8F"));
    m_type = LOGIC;
}

void SortNode::init()
{
    addInputPort(QStringLiteral("\u6570\u7EC4\u8F93\u5165"), PortDataType::Array);
    addOutputPort(QStringLiteral("\u6392\u5E8F\u7ED3\u679C"), PortDataType::Array);

    m_params[QStringLiteral("order")] = QStringLiteral("asc");   // asc / desc
    registerParams({makeEnumDataParam(
        QStringLiteral("order"), QStringLiteral("asc"),
        {QStringLiteral("升序"), QStringLiteral("降序")},
        {QStringLiteral("asc"), QStringLiteral("desc")},
        QStringLiteral("排序方式"))});
    setParamTooltip(QStringLiteral("order"),
                    QStringLiteral("升序从小到大，降序从大到小"));
}

bool SortNode::process()
{
    // W-2：空载不得绿灯——结果必须由「数组输入」端口算出，统一走基类数据端口契约
    return processDataOutputs();
}

void SortNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不经过 process() 的每轮清场：先作废上一轮原因。
    invalidateRoundReasonFields();
    QVector<double> values;
    auto data = getInputData(0);
    bool parsed = false;
    if (data) {
        QVariant var = data->getData();
        if (var.canConvert<QVector<double>>()) {
            values = var.value<QVector<double>>();
            parsed = true;
        } else if (var.canConvert<QList<double>>()) {
            QList<double> list = var.value<QList<double>>();
            values = list.toVector();
            parsed = true;
        } else if (var.canConvert<QStringList>()) {
            const QStringList list = var.toStringList();
            for (const QString &s : list) {
                bool ok = false;
                const double v = s.trimmed().toDouble(&ok);
                // OP-054：非法项必须整轮失败；静默丢弃会让下游按残缺数组排序/判读。
                if (!ok || !std::isfinite(v)) {
                    m_params[QStringLiteral("lastError")] =
                        QStringLiteral("数组输入包含非数值项：%1").arg(s);
                    m_params[QStringLiteral("moduleStatus")] = false;
                    // 直接 run() 失败轮也不得残留上一轮排序输出
                    setOutputData(0, QSharedPointer<DataObject>());
                    return;
                }
                values.append(v);
            }
            parsed = true;
        }
    }
    if (!parsed) {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("数组输入无法解析为数值数组");
        m_params[QStringLiteral("moduleStatus")] = false;
        setOutputData(0, QSharedPointer<DataObject>());
        return;
    }

    // 参数唯一来源：本轮取一次（局部快照）
    const QString order = getParam(QStringLiteral("order")).toString();

    std::sort(values.begin(), values.end());
    if (order == QStringLiteral("desc")) {
        std::reverse(values.begin(), values.end());
    }

    auto obj = QSharedPointer<DataObject>::create(DataObject::DataType::Array, QVariant::fromValue(values));
    setOutputData(0, obj);
    m_params[QStringLiteral("moduleStatus")] = true;
}

void SortNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类加锁 + 校验），不再维护无锁成员镜像
    HalconNode::setParam(name, value);
}

QVariant SortNode::getParam(const QString &name) const
{
    return HalconNode::getParam(name);
}

QWidget *SortNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u6570\u636E\u6392\u5E8F</b>")));
    layout->addWidget(new QLabel(QStringLiteral("\u5C06\u8F93\u5165\u6570\u7EC4\u6392\u5E8F\u540E\u8F93\u51FA\u3002")));

    layout->addWidget(new QLabel(QStringLiteral("\u6392\u5E8F\u65B9\u5F0F:")));
    m_orderCombo = new QComboBox();
    m_orderCombo->setObjectName(QStringLiteral("order"));
    m_orderCombo->addItem(QStringLiteral("\u5347\u5E8F"), QStringLiteral("asc"));
    m_orderCombo->addItem(QStringLiteral("\u964D\u5E8F"), QStringLiteral("desc"));
    const ParamSpec *orderSpec = nullptr;
    for (const ParamSpec &spec : paramSpecs()) {
        if (spec.name == QStringLiteral("order")) {
            orderSpec = &spec;
            break;
        }
    }
    m_orderCombo->setCurrentIndex(qBound(
        0, orderSpec ? enumDisplayIndexForValue(*orderSpec, getParam(QStringLiteral("order"))) : 0,
        m_orderCombo->count() - 1));
    layout->addWidget(m_orderCombo);

    connect(m_orderCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
        setParam(QStringLiteral("order"), m_orderCombo->itemData(i).toString());
    });

    layout->addStretch();
    return panel;
}

void SortNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *c = panel->findChild<QComboBox *>(QStringLiteral("order"))) {
        QSignalBlocker b(c);
        const ParamSpec *orderSpec = nullptr;
        for (const ParamSpec &spec : paramSpecs()) {
            if (spec.name == QStringLiteral("order")) {
                orderSpec = &spec;
                break;
            }
        }
        c->setCurrentIndex(orderSpec
            ? qBound(0, enumIndexForValue(*orderSpec, getParam(QStringLiteral("order"))),
                     c->count() - 1)
            : 0);
    }
}

QJsonObject SortNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    obj[QStringLiteral("order")] = QJsonValue::fromVariant(getParam(QStringLiteral("order")));
    return obj;
}

void SortNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // order 由基类从 params 恢复（唯一来源）
    // 兼容更早方案：该键曾只存在顶层（无 params 段）
    if (!json.contains(QStringLiteral("params")) && json.contains(QStringLiteral("order")))
        setParam(QStringLiteral("order"), json.value(QStringLiteral("order")).toVariant());
}
