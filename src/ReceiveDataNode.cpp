#include <QDateTime>
#include "ReceiveDataNode.h"
#include "CommunicationManager.h"
#include "DataObject.h"
#include "Port.h"
#include "PortDataType.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QSpinBox>
#include <QCheckBox>

namespace {
constexpr int kMaxDataAgeMs = 24 * 60 * 60 * 1000; // 最长一天；更长的保留期用 0（不限时）
}

ReceiveDataNode::ReceiveDataNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u63A5\u6536\u6570\u636E"));
    m_type = OUTPUT;
}

void ReceiveDataNode::init()
{
    // 不调用 HalconNode::init() — 接收数据算子不处理图像
    addInputPort(QStringLiteral("触发"), PortDataType::Any);
    addOutputPort(QStringLiteral("数据"), PortDataType::String);

    m_params[QStringLiteral("deviceName")] = QString();
    m_params[QStringLiteral("filterPattern")] = QString();
    m_params[QStringLiteral("lastData")] = QString();
    // deviceName 候选来自运行时 CommunicationManager 设备列表（String + paramCandidates）；
    // filterPattern 是配置前缀，必须推进配置版本。lastData 是运行期报文快照，不登记。
    registerParams({
        makeStringParam(QStringLiteral("deviceName"), QString(), QStringLiteral("绑定设备")),
        makeStringParam(QStringLiteral("filterPattern"), QString(),
                        QStringLiteral("过滤前缀")),
        makeIntParam(QStringLiteral("maxDataAgeMs"), 5000, 0, kMaxDataAgeMs,
                     QStringLiteral("数据有效期"), QStringLiteral("ms")),
        makeBoolParam(QStringLiteral("requireNewData"), false, QStringLiteral("每次执行要求新数据"))
    });
    setParamTooltip(QStringLiteral("deviceName"),
                    QStringLiteral("接收所用的通信设备名，候选取自通信管理里的设备列表"));
    setParamTooltip(QStringLiteral("filterPattern"),
                    QStringLiteral("只接收以该前缀开头的报文，留空表示不过滤"));
    setParamTooltip(QStringLiteral("maxDataAgeMs"),
                    QStringLiteral("报文超过该毫秒数视为过期，不再作为本轮数据"));
    setParamTooltip(QStringLiteral("requireNewData"),
                    QStringLiteral("开启后每次执行都必须收到新报文，否则本轮判失败"));

    // 连接 CommunicationManager 的 dataReceived 信号
    if (auto *cm = CommunicationManager::instance()) {
        connect(cm, &CommunicationManager::dataReceived,
                this, &ReceiveDataNode::onDataReceived, Qt::UniqueConnection);
        connect(cm, &CommunicationManager::deviceDisconnected, this, [this](const QString &device) {
            QMutexLocker locker(&m_receiveMutex);
            if (device == getParam(QStringLiteral("deviceName")).toString().trimmed())
                invalidateReceivedDataLocked();
        });
    }
}

bool ReceiveDataNode::process()
{
    return processDataOutputs();
}

void ReceiveDataNode::run(bool /*autoSwitch*/)
{
    clearAllOutputData(); // 直接 run() 调试同样不得保留旧输出
    QMutexLocker locker(&m_receiveMutex);
    const auto params = m_params.snapshot();
    const QString dev = params.value(QStringLiteral("deviceName")).toString().trimmed();
    const bool connected = !dev.isEmpty()
        && CommunicationManager::instance()->deviceInfo(dev).isConnected;
    const qint64 ageMs = m_receivedAt.isValid() ? m_receivedAt.elapsed() : -1;
    const int maxAgeMs = params.value(QStringLiteral("maxDataAgeMs"), 5000).toInt();
    m_params[QStringLiteral("connected")] = connected;
    m_params[QStringLiteral("lastDataAgeMs")] = ageMs;

    QString note;
    if (!connected)
        note = QStringLiteral("设备未连接，本轮不输出");
    else if (ageMs < 0 || m_receivedData.isEmpty())
        note = QStringLiteral("尚未接收到有效数据");
    else if (maxAgeMs > 0 && ageMs > maxAgeMs)
        note = QStringLiteral("接收数据已过期（%1 ms > %2 ms）").arg(ageMs).arg(maxAgeMs);
    else if (params.value(QStringLiteral("requireNewData"), false).toBool()
             && m_receiveSequence == m_consumedSequence)
        note = QStringLiteral("尚未收到新数据，本轮不重复消费");
    m_params[QStringLiteral("lastDataNote")] = note;
    m_params[QStringLiteral("moduleStatus")] = note.isEmpty();
    if (!note.isEmpty())
        return;

    auto dataObj = QSharedPointer<DataObject>::create();
    dataObj->setData(QVariant(m_receivedData));
    setOutputData(0, dataObj);
    m_consumedSequence = m_receiveSequence;
}

void ReceiveDataNode::invalidateReceivedDataLocked()
{
    m_receivedData.clear();
    m_receivedAt.invalidate();
    m_params[QStringLiteral("lastData")] = QString();
    m_params[QStringLiteral("lastDataTs")] = QString();
    m_params[QStringLiteral("lastDataAgeMs")] = -1;
}

void ReceiveDataNode::setParam(const QString &name, const QVariant &value)
{
    if (name == QStringLiteral("deviceName") || name == QStringLiteral("filterPattern")) {
        QMutexLocker locker(&m_receiveMutex);
        if (getParam(name) != value)
            invalidateReceivedDataLocked();
        HalconNode::setParam(name, value);
        return;
    }
    HalconNode::setParam(name, value);
}

QVariant ReceiveDataNode::getParam(const QString &name) const
{
    return HalconNode::getParam(name);
}

QStringList ReceiveDataNode::paramCandidates(const QString &name) const
{
    if (name == QStringLiteral("deviceName"))
        return CommunicationManager::instance()->deviceNames();
    return {};
}

void ReceiveDataNode::onDataReceived(const QString &deviceName, const QByteArray &data)
{
    // 参数唯一来源：本次回调开始各取一次（局部快照）。
    // 本函数由 CommunicationManager 的 dataReceived 信号驱动（主线程），而参数可能被执行线程写
    // （如参数引用写回 setParam），原先直接读成员是无保护跨线程读；参数表自带锁。
    // 另外 filterPattern 被用于"判前缀 + 按长度剥离"两处，必须取自同一份快照，
    // 否则中途被改会出现"按新前缀判过、却按旧前缀长度剥离"的错位。
    QMutexLocker locker(&m_receiveMutex);
    const auto params = m_params.snapshot();
    const QString boundDevice = params.value(QStringLiteral("deviceName")).toString().trimmed();
    const QString filterPattern = params.value(QStringLiteral("filterPattern")).toString();

    if (deviceName != boundDevice) return;

    // 手册 5.2.1 数据上传：未启用时设备数据不上传软件——本算子属软件数据消费端，整帧忽略。
    // （接收事件不受该开关影响，其解析在 GlobalTriggerManager 的另一段路径里。）
    if (!CommunicationManager::instance()->isDataUploadEnabled(deviceName)) return;

    QString text = QString::fromUtf8(data).trimmed();
    if (text.isEmpty()) return;

    // 过滤前缀
    if (!filterPattern.isEmpty() && !text.startsWith(filterPattern)) return;

    // 如果设置了过滤前缀，剥去前缀部分
    QString outputData = text;
    if (!filterPattern.isEmpty()) {
        outputData = text.mid(filterPattern.length()).trimmed();
    }

    if (outputData.isEmpty()) return;
    m_receivedData = outputData;
    m_receivedAt.start();
    ++m_receiveSequence;
    m_params[QStringLiteral("lastData")] = outputData;
    // 收数时间（r19 P2）：run() 据此算年龄，下游能判新鲜度
    m_params[QStringLiteral("lastDataTs")] =
        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QWidget *ReceiveDataNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u63A5\u6536\u6570\u636E</b>")));

    layout->addWidget(new QLabel(QStringLiteral("\u7ED1\u5B9A\u8BBE\u5907:")));
    auto *deviceEdit = new QLineEdit();
    deviceEdit->setObjectName(QStringLiteral("deviceName"));
    deviceEdit->setPlaceholderText(QStringLiteral("\u8F93\u5165\u6216\u4ECE\u5019\u9009\u5217\u8868\u9009\u62E9\u63A5\u6536\u8BBE\u5907"));
    deviceEdit->setText(getParam(QStringLiteral("deviceName")).toString());
    attachParamCandidates(deviceEdit, QStringLiteral("deviceName"));
    layout->addWidget(deviceEdit);

    layout->addWidget(new QLabel(QStringLiteral("\u8FC7\u6EE4\u524D\u7F00(\u53EF\u7A7A):")));
    auto *filterEdit = new QLineEdit();
    filterEdit->setObjectName(QStringLiteral("filterPattern"));
    filterEdit->setPlaceholderText(QStringLiteral("\u7A7A\u5219\u63A5\u6536\u5168\u90E8\u6570\u636E"));
    filterEdit->setText(getParam(QStringLiteral("filterPattern")).toString());
    layout->addWidget(filterEdit);

    layout->addWidget(new QLabel(QStringLiteral("数据有效期(ms，0 表示不限，最长 24 小时):")));
    auto *ageSpin = new QSpinBox(panel);
    ageSpin->setObjectName(QStringLiteral("maxDataAgeMs"));
    ageSpin->setRange(0, kMaxDataAgeMs);
    ageSpin->setValue(getParam(QStringLiteral("maxDataAgeMs")).toInt());
    layout->addWidget(ageSpin);
    connect(ageSpin, &QSpinBox::valueChanged, this, [this](int value) {
        setParam(QStringLiteral("maxDataAgeMs"), value);
    });
    auto *requireNew = new QCheckBox(QStringLiteral("每次执行要求新数据"), panel);
    requireNew->setObjectName(QStringLiteral("requireNewData"));
    requireNew->setChecked(getParam(QStringLiteral("requireNewData")).toBool());
    layout->addWidget(requireNew);
    connect(requireNew, &QCheckBox::toggled, this, [this](bool value) {
        setParam(QStringLiteral("requireNewData"), value);
    });

    layout->addWidget(new QLabel(QStringLiteral("\u8BF4\u660E: \u63A5\u6536\u5230\u7ED1\u5B9A\u8BBE\u5907\u7684\u6570\u636E\u540E\uFF0C"
        "\u5728\u4E0B\u6B21\u6D41\u7A0B\u6267\u884C\u65F6\u5C06\u6570\u636E\u4F20\u9012\u5230\u8F93\u51FA\u7AEF\u53E3\u3002")));
    layout->addStretch();

    connect(deviceEdit, &QLineEdit::textChanged, this, [this](const QString &text) {
        setParam(QStringLiteral("deviceName"), text);
    });

    connect(filterEdit, &QLineEdit::textChanged, this, [this, filterEdit]() {
        setParam(QStringLiteral("filterPattern"), filterEdit->text());
    });

    return panel;
}

void ReceiveDataNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *spin = panel->findChild<QSpinBox *>(QStringLiteral("maxDataAgeMs"))) {
        QSignalBlocker blocker(spin);
        spin->setValue(getParam(QStringLiteral("maxDataAgeMs")).toInt());
    }
    if (auto *check = panel->findChild<QCheckBox *>(QStringLiteral("requireNewData"))) {
        QSignalBlocker blocker(check);
        check->setChecked(getParam(QStringLiteral("requireNewData")).toBool());
    }

    auto *deviceEdit = panel->findChild<QLineEdit *>(QStringLiteral("deviceName"));
    if (deviceEdit) {
        QSignalBlocker b(deviceEdit);
        deviceEdit->setText(getParam(QStringLiteral("deviceName")).toString());
        attachParamCandidates(deviceEdit, QStringLiteral("deviceName"));
    }

    auto *filterEdit = panel->findChild<QLineEdit *>(QStringLiteral("filterPattern"));
    if (filterEdit) {
        QSignalBlocker b(filterEdit);
        filterEdit->setText(getParam(QStringLiteral("filterPattern")).toString());
    }
}

QJsonObject ReceiveDataNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    // 运行期字段不落盘：lastData/lastDataAgeMs/lastDataTs 是本次连接的报文快照，
    // fromJson 会明确 invalidate 它们；保存只会把旧报文留在方案文件里。
    QJsonObject params = obj.value(QStringLiteral("params")).toObject();
    params.remove(QStringLiteral("lastData"));
    params.remove(QStringLiteral("lastDataAgeMs"));
    params.remove(QStringLiteral("lastDataTs"));
    obj[QStringLiteral("params")] = params;
    // 顶层键保留（老读取方兼容），值一律取自参数表（唯一来源）
    obj[QStringLiteral("deviceName")] = QJsonValue::fromVariant(getParam(QStringLiteral("deviceName")));
    obj[QStringLiteral("filterPattern")] =
        QJsonValue::fromVariant(getParam(QStringLiteral("filterPattern")));
    return obj;
}

void ReceiveDataNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // deviceName/filterPattern 由基类从 params 恢复（唯一来源）
    {
        QMutexLocker locker(&m_receiveMutex);
        invalidateReceivedDataLocked(); // 保存的 lastData 不是本次连接的有效报文
    }
    // 兼容更早方案：两个键曾只存在顶层（无 params 段）。旧实现均为**无默认值**的 toString()
    // → 键缺失/非字符串 ⇒ 空串（清掉绑定/前缀），故此处同样无条件重置（isString 保住"显式空串"语义）。
    if (!json.contains(QStringLiteral("params"))) {
        const QJsonValue dv = json.value(QStringLiteral("deviceName"));
        setParam(QStringLiteral("deviceName"), dv.isString() ? dv.toString() : QString());
        const QJsonValue fv = json.value(QStringLiteral("filterPattern"));
        setParam(QStringLiteral("filterPattern"), fv.isString() ? fv.toString() : QString());
    }
}
