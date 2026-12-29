#include "SendDataNode.h"
#include "CommunicationManager.h"
#include "DataObject.h"
#include "Port.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QCheckBox>

SendDataNode::SendDataNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u53D1\u9001\u6570\u636E"));
    m_type = OUTPUT;
}

void SendDataNode::init()
{
    // 不调用 HalconNode::init() — 发送数据算子不处理图像
    // 添加一个 String 类型的输入端口，用于接收要发送的数据
    addInputPort(QStringLiteral("data"), PortDataType::String);

    m_params[QStringLiteral("deviceName")] = QString();
    m_params[QStringLiteral("suffix")] = QStringLiteral("\r\n");
    // deviceName 的候选来自运行时 CommunicationManager 设备列表：登记为 String（配置版本、
    // 描述、恢复默认走统一契约），候选由 paramCandidates() 动态提供，不能登记成静态 Enum。
    registerParams({
        makeStringParam(QStringLiteral("deviceName"), QString(), QStringLiteral("绑定设备")),
        makeStringParam(QStringLiteral("suffix"), QStringLiteral("\r\n"),
                        QStringLiteral("行尾后缀"))
    });
    setParamTooltip(QStringLiteral("deviceName"),
                    QStringLiteral("绑定的通信设备名，候选来自通信管理里的设备列表"));
    setParamTooltip(QStringLiteral("suffix"),
                    QStringLiteral("追加在发送内容末尾的行尾后缀，默认回车换行"));
}

bool SendDataNode::process()
{
    // 发送数据算子：不处理图像。回写是它唯一的工作，因此 process 的返回值必须反映
    // 「是否真的发出去了」——以前无条件返回 true，PLC 没收到也显示成功。
    // 自定义 process() 不经过基类轮首清场：先作废上一轮原因，再由 doSend() 写本轮状态。
    invalidateRoundReasonFields();
    run();
    return m_lastSendOk;
}

void SendDataNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：入口先清掉上一轮遗留输出端口。
    clearAllOutputData();
    m_lastSendOk = doSend();
    m_executionSuccess = m_lastSendOk;
}

bool SendDataNode::doSend()
{
    // 参数唯一来源：本轮各取一次（局部快照）——避免逐次加锁，并保证同一次发送用同一份绑定/后缀
    const QString deviceName = getParam(QStringLiteral("deviceName")).toString();
    const QString suffix = getParam(QStringLiteral("suffix")).toString();

    const auto fail = [this](const QString &why) {
        // 失败必须同时写 moduleStatus 与 lastError：直接 run()/process() 不经过基类轮首收口，
        // 只写日志会让结果表红灯无原因，或残留上一轮的成功状态。
        m_params[QStringLiteral("moduleStatus")] = false;
        m_params[QStringLiteral("lastError")] = why;
        return false;
    };

    if (deviceName.isEmpty()) {
        qWarning() << QStringLiteral("SendDataNode: 未绑定通信设备，数据未发送");
        return fail(QStringLiteral("发送数据失败：未绑定通信设备"));
    }

    // 从输入端口获取数据
    QString dataStr;
    auto inputData = getInputData(0);
    if (inputData) {
        QVariant var = inputData->getData();
        if (var.typeId() == QMetaType::QString) {
            dataStr = var.toString();
        }
    }

    if (dataStr.isEmpty()) {
        // 尝试从 params 中获取缓存的文本
        dataStr = m_params.value(QStringLiteral("sendText"), QString()).toString();
    }

    if (dataStr.isEmpty()) {
        qWarning() << QStringLiteral("SendDataNode: 无待发送数据（输入端口为空且未设置 sendText），数据未发送");
        return fail(QStringLiteral("发送数据失败：无待发送数据（输入端口为空且未设置发送文本）"));
    }

    // 追加后缀
    dataStr += suffix;

    // 通过 CommunicationManager 发送
    auto *cm = CommunicationManager::instance();
    if (!cm->hasDevice(deviceName)) {
        // 设备名写错 / 设备被删除：以前静默返回，现场表现为"流程全过、PLC 什么都没收到"
        qWarning() << QStringLiteral("SendDataNode: 设备不存在，数据未发送：") << deviceName;
        return fail(QStringLiteral("发送数据失败：设备不存在（%1）").arg(deviceName));
    }
    if (!cm->sendData(deviceName, dataStr.toUtf8(), ownerContext())) {
        // 设备存在但未连接或投递失败：以前返回值被丢弃，同样没有任何痕迹
        qWarning() << QStringLiteral("SendDataNode: 发送失败（未连接或投递失败）：") << deviceName;
        return fail(QStringLiteral("发送数据失败：设备未连接或投递失败（%1）").arg(deviceName));
    }

    // 成功轮恢复绿灯并清掉上一轮失败原因（失败→成功不得残留 red/lastError）。
    m_params[QStringLiteral("moduleStatus")] = true;
    m_params.remove(QStringLiteral("lastError"));
    return true;
}

void SendDataNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类加锁 + 校验），不再维护无锁成员镜像
    HalconNode::setParam(name, value);
}

QVariant SendDataNode::getParam(const QString &name) const
{
    return HalconNode::getParam(name);
}

QStringList SendDataNode::paramCandidates(const QString &name) const
{
    if (name == QStringLiteral("deviceName"))
        return CommunicationManager::instance()->deviceNames();
    return {};
}

QWidget *SendDataNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u53D1\u9001\u6570\u636E</b>")));

    layout->addWidget(new QLabel(QStringLiteral("\u7ED1\u5B9A\u8BBE\u5907:")));
    auto *deviceEdit = new QLineEdit();
    deviceEdit->setObjectName(QStringLiteral("deviceName"));
    deviceEdit->setPlaceholderText(QStringLiteral("\u8F93\u5165\u6216\u4ECE\u5019\u9009\u5217\u8868\u9009\u62E9\u53D1\u9001\u8BBE\u5907"));
    deviceEdit->setText(getParam(QStringLiteral("deviceName")).toString());
    attachParamCandidates(deviceEdit, QStringLiteral("deviceName"));
    layout->addWidget(deviceEdit);

    layout->addWidget(new QLabel(QStringLiteral("\u884C\u5C3E\u7F13\u51B2:")));
    auto *suffixEdit = new QLineEdit();
    suffixEdit->setObjectName(QStringLiteral("suffix"));
    suffixEdit->setText(getParam(QStringLiteral("suffix")).toString());
    suffixEdit->setToolTip(QStringLiteral("\u6BCF\u6B21\u53D1\u9001\u65F6\u81EA\u52A8\u8FFD\u52A0\u7684\u540E\u7F00\uFF0C\u9ED8\u8BA4 \r\n"));
    layout->addWidget(suffixEdit);

    layout->addWidget(new QLabel(QStringLiteral("\u8BF4\u660E: \u4ECE\u8F93\u5165\u7AEF\u53E3\u63A5\u6536\u6570\u636E\uFF0C"
        "\u901A\u8FC7\u7ED1\u5B9A\u8BBE\u5907\u53D1\u9001\u5230\u5916\u90E8\u3002")));
    layout->addStretch();

    connect(deviceEdit, &QLineEdit::textChanged, this, [this](const QString &text) {
        setParam(QStringLiteral("deviceName"), text);
    });

    connect(suffixEdit, &QLineEdit::editingFinished, this, [this, suffixEdit]() {
        setParam(QStringLiteral("suffix"), suffixEdit->text());
    });

    return panel;
}

void SendDataNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;

    auto *deviceEdit = panel->findChild<QLineEdit *>(QStringLiteral("deviceName"));
    if (deviceEdit) {
        QSignalBlocker b(deviceEdit);
        deviceEdit->setText(getParam(QStringLiteral("deviceName")).toString());
        attachParamCandidates(deviceEdit, QStringLiteral("deviceName"));
    }

    auto *suffixEdit = panel->findChild<QLineEdit *>(QStringLiteral("suffix"));
    if (suffixEdit) {
        QSignalBlocker b(suffixEdit);
        suffixEdit->setText(getParam(QStringLiteral("suffix")).toString());
    }
}

QJsonObject SendDataNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    // 顶层键保留（老读取方兼容），值一律取自参数表（唯一来源）
    obj[QStringLiteral("deviceName")] = QJsonValue::fromVariant(getParam(QStringLiteral("deviceName")));
    obj[QStringLiteral("suffix")] = QJsonValue::fromVariant(getParam(QStringLiteral("suffix")));
    return obj;
}

void SendDataNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // deviceName/suffix 由基类从 params 恢复（唯一来源）
    // 兼容更早方案：两个键曾只存在顶层（无 params 段）。与旧实现逐字对齐：
    //  · deviceName：旧代码**无默认值** `toString()` → 键缺失/非字符串 ⇒ 空串（清掉绑定）
    //  · suffix：旧代码 `.toString(QStringLiteral("\r\n"))` → 键缺失/非字符串 ⇒ "\r\n"
    if (!json.contains(QStringLiteral("params"))) {
        const QJsonValue dv = json.value(QStringLiteral("deviceName"));
        setParam(QStringLiteral("deviceName"), dv.isString() ? dv.toString() : QString());
        const QJsonValue sv = json.value(QStringLiteral("suffix"));
        setParam(QStringLiteral("suffix"),
                 sv.isString() ? sv.toString() : QStringLiteral("\r\n"));
    }
}
