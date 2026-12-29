#include "FilterNode.h"
#include "DataObject.h"
#include "Port.h"
#include "PortDataType.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QSignalBlocker>

FilterNode::FilterNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u6570\u636E\u7B5B\u9009"));
    m_type = LOGIC;
}

void FilterNode::init()
{
    addInputPort(QStringLiteral("\u6570\u503C\u8F93\u5165"), PortDataType::Number);
    addOutputPort(QStringLiteral("\u7B5B\u9009\u7ED3\u679C"), PortDataType::Bool);

    m_params[QStringLiteral("operator")] = QStringLiteral(">=");   // >= <= == != > <
    m_params[QStringLiteral("threshold")] = 0.0;
    registerParams({
        makeEnumDataParam(QStringLiteral("operator"), QStringLiteral(">="),
                          {QStringLiteral(">="), QStringLiteral("<="), QStringLiteral("=="),
                           QStringLiteral("!="), QStringLiteral(">"), QStringLiteral("<")},
                          {QStringLiteral(">="), QStringLiteral("<="), QStringLiteral("=="),
                           QStringLiteral("!="), QStringLiteral(">"), QStringLiteral("<")},
                          QStringLiteral("比较符")),
        makeDoubleParam(QStringLiteral("threshold"), 0.0, -1e12, 1e12,
                        QStringLiteral("阈值"))});
    setParamTooltip(QStringLiteral("operator"),
                    QStringLiteral("数值输入与阈值比较时使用的比较符"));
    setParamTooltip(QStringLiteral("threshold"),
                    QStringLiteral("参与比较的阈值"));
}

bool FilterNode::process()
{
    // W-2：空载不得绿灯——结果必须由「数值输入」端口算出，统一走基类数据端口契约
    return processDataOutputs();
}

void FilterNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不经过 process() 的每轮清场：先作废上一轮原因。
    invalidateRoundReasonFields();
    bool ok = false;
    double v = 0.0;
    auto data = getInputData(0);
    if (data) {
        v = data->primaryNumber(&ok);   // B1：测量结果/数值主值统一取数
    }

    // OP-054：非数值输入不是"条件不满足"，不能静默输出 false 并判成功；
    // 显式置失败与原因，由 processDataOutputs 清空本轮输出，避免残留上一轮。
    if (!ok) {
        m_params[QStringLiteral("lastError")] = QStringLiteral("数值输入无效：缺少可解析的数值");
        m_params[QStringLiteral("moduleStatus")] = false;
        // 直接 run() 失败轮也不得残留上一轮筛选输出
        setOutputData(0, QSharedPointer<DataObject>());
        return;
    }

    // 参数唯一来源：本轮开始各取一次（局部快照）——既避免逐次加锁，也保证同一轮内判据一致
    const QString op = getParam(QStringLiteral("operator")).toString();
    const double threshold = getParam(QStringLiteral("threshold")).toDouble();

    bool passed = false;
    if (op == QStringLiteral(">="))      passed = v >= threshold;
    else if (op == QStringLiteral("<=")) passed = v <= threshold;
    else if (op == QStringLiteral("==")) passed = qFuzzyCompare(v, threshold);
    else if (op == QStringLiteral("!=")) passed = !qFuzzyCompare(v, threshold);
    else if (op == QStringLiteral(">"))  passed = v > threshold;
    else if (op == QStringLiteral("<"))  passed = v < threshold;
    else {
        m_params[QStringLiteral("lastError")] =
            QStringLiteral("比较符配置错误：%1").arg(op);
        m_params[QStringLiteral("moduleStatus")] = false;
        setOutputData(0, QSharedPointer<DataObject>());
        return;
    }

    auto obj = QSharedPointer<DataObject>::create(DataObject::DataType::Bool, QVariant(passed));
    setOutputData(0, obj);
    m_params[QStringLiteral("moduleStatus")] = true;
}

void FilterNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类负责加锁 + 校验），不再维护成员镜像
    HalconNode::setParam(name, value);
}

QVariant FilterNode::getParam(const QString &name) const
{
    return HalconNode::getParam(name);
}

QWidget *FilterNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u6570\u636E\u7B5B\u9009</b>")));
    layout->addWidget(new QLabel(QStringLiteral("\u8F93\u5165\u6570\u503C\u4E0E\u9608\u503C\u6BD4\u8F83\uFF0C\u6EE1\u8DB3\u6761\u4EF6\u8F93\u51FA true\u3002")));

    layout->addWidget(new QLabel(QStringLiteral("\u6BD4\u8F83\u7B26:")));
    m_opCombo = new QComboBox();
    m_opCombo->setObjectName(QStringLiteral("operator"));
    m_opCombo->addItems({QStringLiteral(">="), QStringLiteral("<="), QStringLiteral("=="),
                         QStringLiteral("!="), QStringLiteral(">"), QStringLiteral("<")});
    const ParamSpec *operatorSpec = nullptr;
    for (const ParamSpec &spec : paramSpecs()) {
        if (spec.name == QStringLiteral("operator")) {
            operatorSpec = &spec;
            break;
        }
    }
    m_opCombo->setCurrentIndex(qBound(
        0, operatorSpec ? enumDisplayIndexForValue(*operatorSpec, getParam(QStringLiteral("operator"))) : 0,
        m_opCombo->count() - 1));
    layout->addWidget(m_opCombo);

    layout->addWidget(new QLabel(QStringLiteral("\u9608\u503C:")));
    m_thresholdSpin = new QDoubleSpinBox();
    m_thresholdSpin->setObjectName(QStringLiteral("threshold"));
    m_thresholdSpin->setRange(-1e12, 1e12);
    m_thresholdSpin->setDecimals(6);
    m_thresholdSpin->setValue(getParam(QStringLiteral("threshold")).toDouble());
    layout->addWidget(m_thresholdSpin);

    connect(m_opCombo, &QComboBox::currentTextChanged, this, [this](const QString &t) {
        setParam(QStringLiteral("operator"), t);
    });
    // 比较符候选就是实际存储值；显式 enumData 同时接受旧 int 索引。
    connect(m_thresholdSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        setParam(QStringLiteral("threshold"), v);
    });

    layout->addStretch();
    return panel;
}

void FilterNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *c = panel->findChild<QComboBox *>(QStringLiteral("operator"))) {
        QSignalBlocker b(c);
        const ParamSpec *operatorSpec = nullptr;
        for (const ParamSpec &spec : paramSpecs()) {
            if (spec.name == QStringLiteral("operator")) {
                operatorSpec = &spec;
                break;
            }
        }
        c->setCurrentIndex(qBound(
            0, operatorSpec ? enumDisplayIndexForValue(*operatorSpec, getParam(QStringLiteral("operator"))) : 0,
            c->count() - 1));
    }
    if (auto *s = panel->findChild<QDoubleSpinBox *>(QStringLiteral("threshold"))) {
        QSignalBlocker b(s);
        s->setValue(getParam(QStringLiteral("threshold")).toDouble());
    }
}

QJsonObject FilterNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    // 顶层键保留（老读取方兼容），值一律取自参数表（唯一来源）
    obj[QStringLiteral("operator")] = QJsonValue::fromVariant(getParam(QStringLiteral("operator")));
    obj[QStringLiteral("threshold")] = QJsonValue::fromVariant(getParam(QStringLiteral("threshold")));
    return obj;
}

void FilterNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // operator/threshold 由基类从 params 恢复（唯一来源）
    // 兼容更早的方案格式：这两个键曾只存在顶层（无 params 段）
    if (!json.contains(QStringLiteral("params"))) {
        if (json.contains(QStringLiteral("operator")))
            setParam(QStringLiteral("operator"),
                     json.value(QStringLiteral("operator")).toVariant());
        if (json.contains(QStringLiteral("threshold")))
            setParam(QStringLiteral("threshold"),
                     json.value(QStringLiteral("threshold")).toVariant());
    }
}
