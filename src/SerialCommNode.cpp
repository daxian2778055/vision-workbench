#include "SerialCommNode.h"
#include "AppLog.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QSpinBox>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QSignalBlocker>
#include <QPointer>
#include <QSemaphore>
#include <memory>

namespace {

/// AH9j：把闭包投到端口所属 IO 线程并**有界**等待。原实现用 BlockingQueuedConnection，
/// IO 线程被驱动卡住时 GUI 永久死锁。闭包只能按值/shared_ptr 捕获，避免超时后引用栈变量。
constexpr int kIoWaitMs = 3000;
template <typename F>
bool runOnPortThread(QObject *context, F fn)
{
    if (!context)
        return false;
    if (QThread::currentThread() == context->thread()) {
        fn();
        return true;
    }
    auto done = std::make_shared<QSemaphore>();
    QMetaObject::invokeMethod(context, [fn, done]() {
        fn();
        done->release();
    }, Qt::QueuedConnection);
    return done->tryAcquire(1, kIoWaitMs);
}

}   // namespace

SerialCommNode::SerialCommNode(QObject *parent) : CommunicationNodeBase(parent)
{
    setName(QStringLiteral("\u4E32\u53E3\u901A\u4FE1"));
    m_commType = SERIAL;
    m_type = OUTPUT;
    // Port-owned IO thread (r19 P1-12): has its own event loop so readyRead/error
    // are delivered, and it never blocks on the GUI join (P1-13).
    m_ioThread = new QThread(this);
    m_ioThread->setObjectName(QStringLiteral("serial-io"));
    m_ioThread->start();
    // r19 P1-12 修正：QThread **对象**的线程亲和性是"创建它的线程"（GUI），拿它当
    // invokeMethod 的 context 等于还在 GUI 执行（复核方最小 Qt 腿实测 inside==GUI）。
    // 让端口对象自己 moveToThread 到 IO 线程，后续一律以**端口**为 context。
    m_serial = new QSerialPort();   // 无父对象，否则 moveToThread 会被 Qt 拒绝
    m_serial->moveToThread(m_ioThread);
}

QThread *SerialCommNode::probeIoThreadForTest()
{
    QSerialPort *port = m_serial;
    if (!port)
        return nullptr;
    auto seen = std::make_shared<QThread *>(nullptr);
    runOnPortThread(port, [seen]() { *seen = QThread::currentThread(); });
    return *seen;
}

QThread *SerialCommNode::serialIoThreadForTest() const
{
    return m_serial ? m_serial->thread() : nullptr;
}

SerialCommNode::~SerialCommNode()
{
    // 端口归属 IO 线程：关闭与删除都要在那边做，再收线程（r19 P1-12 修正）
    if (m_serial) {
        QSerialPort *port = m_serial;
        m_serial = nullptr;
        // AH9j：超时则故意不删端口（留给进程退出回收），绝不让 GUI 无限阻塞。
        if (!runOnPortThread(port, [port]() { port->close(); delete port; }))
            VFP_DEBUG << "串口 IO 线程未在 3s 内排空，放弃删除端口";
    }
    if (m_ioThread) {
        m_ioThread->quit();
        m_ioThread->wait(3000);
    }
}

void SerialCommNode::init()
{
    CommunicationNodeBase::init();
    m_params[QStringLiteral("portName")] = QStringLiteral("COM1");
    m_params[QStringLiteral("baudRate")] = 9600;
    m_params[QStringLiteral("dataBits")] = 8;
    m_params[QStringLiteral("stopBits")] = 1;
    m_params[QStringLiteral("parity")] = QStringLiteral("None");
    m_params[QStringLiteral("autoReconnect")] = true;
    m_params[QStringLiteral("reconnectInterval")] = 3000;
    // 帧组装（粘包/半包治理）：默认关闭
    m_params[QStringLiteral("frameTimeoutMs")] = 0;
    m_params[QStringLiteral("frameTerminator")] = QString();

    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
        // 参数唯一来源：参数表（原先读成员，与界面线程写构成无保护竞态）
        if (!m_connected && getParam(QStringLiteral("autoReconnect")).toBool() && !m_userClosed)
            openConnection();
    });
}

void SerialCommNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类加锁 + 校验）。钳制放**写侧**（interval 下限 500ms），
    // 让重连排程与面板共用同一份值（旧实现：成员=钳后、参数表=原值、面板=读成员）。
    if (name == QStringLiteral("reconnectInterval")) {
        HalconNode::setParam(name, qMax(500, value.toInt()));
        return;
    }
    HalconNode::setParam(name, value);
}

void SerialCommNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // autoReconnect / reconnectInterval 由基类从 params 恢复（唯一来源）
    // 兼容更早方案：这两个键若只存在顶层（无 params 段）则补写；
    // 旧实现对缺失键不做处理 ⇒ **缺键保留原值**，故用 contains 守卫。
    if (!json.contains(QStringLiteral("params"))) {
        if (json.contains(QStringLiteral("autoReconnect"))) {
            setParam(QStringLiteral("autoReconnect"),
                     json.value(QStringLiteral("autoReconnect")).toVariant());
        }
        if (json.contains(QStringLiteral("reconnectInterval"))) {
            setParam(QStringLiteral("reconnectInterval"),
                     json.value(QStringLiteral("reconnectInterval")).toVariant());
        }
    }
}

void SerialCommNode::scheduleReconnect()
{
    // 参数唯一来源：参数表（本轮各取一次；interval 已由写侧钳到 ≥500ms）
    const bool autoReconnect = getParam(QStringLiteral("autoReconnect")).toBool();
    if (!autoReconnect || m_userClosed) return;
    if (m_reconnectTimer && !m_reconnectTimer->isActive())
        m_reconnectTimer->start(getParam(QStringLiteral("reconnectInterval")).toInt());
}

void SerialCommNode::applyPortSettings(QSerialPort *port)
{
    if (!port) return;
    // 数据位 / 停止位 / 校验：真正使用配置（历史实现硬编码 8/1/None，用户在界面上
    // 改校验位、停止位完全不生效，通讯不上还查不出原因）
    switch (m_params.value(QStringLiteral("dataBits"), 8).toInt()) {
    case 5:  port->setDataBits(QSerialPort::Data5); break;
    case 6:  port->setDataBits(QSerialPort::Data6); break;
    case 7:  port->setDataBits(QSerialPort::Data7); break;
    default: port->setDataBits(QSerialPort::Data8); break;
    }
    switch (m_params.value(QStringLiteral("stopBits"), 1).toInt()) {
    case 2:  port->setStopBits(QSerialPort::TwoStop); break;
    case 3:  port->setStopBits(QSerialPort::OneAndHalfStop); break;   // 约定 3=1.5 位
    default: port->setStopBits(QSerialPort::OneStop); break;
    }
    const QString parity =
        m_params.value(QStringLiteral("parity"), QStringLiteral("None")).toString().trimmed().toLower();
    if (parity == QStringLiteral("even") || parity == QStringLiteral("\u5076"))
        port->setParity(QSerialPort::EvenParity);
    else if (parity == QStringLiteral("odd") || parity == QStringLiteral("\u5947"))
        port->setParity(QSerialPort::OddParity);
    else
        port->setParity(QSerialPort::NoParity);
}

bool SerialCommNode::openConnection()
{
    if (m_serial) closeConnection();
    m_userClosed = false;
    if (m_reconnectTimer) m_reconnectTimer->stop();

    const QString portName = m_params.value(QStringLiteral("portName")).toString().trimmed();
    if (portName.isEmpty()) {
        emit communicationError(QStringLiteral("no serial port configured"));
        m_connected = false;
        setParamDirect(QStringLiteral("connected"), false);
        return false;
    }
    const int baud = m_params.value(QStringLiteral("baudRate"), 9600).toInt();

    // r19 P1-12: create/configure/open the port in the dedicated IO thread. QIODevice
    // must not be touched from other threads; open() may come from the executor thread
    // while write() comes from the node thread and readyRead must arrive on the port's
    // own thread. The IO thread always has a running event loop and never waits on the
    // GUI, so no deadlock with joinForDestroy (P1-13).
    // AH9j：结果放到堆上按值共享，Queued 超时后局部变量也不会被迟到回调写坏。
    struct OpenResult { bool ok = false; bool retryable = false; QString err; };
    auto result = std::make_shared<OpenResult>();
    // AH8d：readyRead 的 context=port（IO 线程），节点析构不会断连；已投递的事件
    // 可能在节点析构过程中到达，lambda 里的裸 this 会 UAF。按值捕获 QPointer。
    QPointer<SerialCommNode> selfGuard(this);
    QSerialPort *port = nullptr;
    {
        QMutexLocker<QMutex> locker(&m_stateMutex);
        port = m_serial;   // 归属 IO 线程（见构造）
    }
    auto doOpen = [this, port, selfGuard, result, portName, baud]() {
        if (!selfGuard || !port)
            return;
        port->setPortName(portName);
        if (!port->setBaudRate(baud)) {
            result->err = QStringLiteral("baud rate %1 unsupported").arg(baud);
            return;
        }
        applyPortSettings(port);
        if (!port->open(QIODevice::ReadWrite)) {
            result->err = QStringLiteral("open failed: %1").arg(port->errorString());
            result->retryable = true;
            return;
        }
        // r19 P1-17：每次 open 都会再 connect 一层，重连 N 次后一帧数据触发 N 次。
        // UniqueConnection 对 lambda 无效（每个 lambda 是不同对象）→ 先断再接。
        disconnect(port, &QSerialPort::readyRead, nullptr, nullptr);
        disconnect(port, &QSerialPort::errorOccurred, nullptr, nullptr);
        connect(port, &QSerialPort::readyRead, port, [this, port, selfGuard]() {
            if (!selfGuard) return;
            const QByteArray data = port->readAll();
            emit dataReceived(data);
            setParamDirect(QStringLiteral("lastReceived"), QString::fromLatin1(data));
        });
        connect(port, &QSerialPort::errorOccurred, this, &SerialCommNode::onSerialError);
        result->ok = true;
    };
    const bool dispatched = runOnPortThread(port, doOpen);
    if (!dispatched) {
        result->err = QStringLiteral("串口 IO 线程未在 3s 内响应打开请求");
        result->retryable = true;
    }

    if (!result->ok) {
        emit communicationError(result->err.isEmpty() ? QStringLiteral("serial open failed")
                                                      : result->err);
        m_connected = false;
        setParamDirect(QStringLiteral("connected"), false);
        if (result->retryable)
            scheduleReconnect();
        return false;
    }
    {
        QMutexLocker<QMutex> locker(&m_stateMutex);
        m_connected = true;   // 端口对象常驻（m_serial 在构造里建好），这里只改状态
    }
    setParamDirect(QStringLiteral("connected"), true);
    emit connectionOpened();
    return true;
}

void SerialCommNode::onSerialError(QSerialPort::SerialPortError error)
{
    // USB 转串口掉线/被拔出：ResourceError（或权限错误）代表物理链路已断。
    // 历史实现不处理任何错误信号 → 界面永远"已连接"、不会自愈也不会报警。
    if (error == QSerialPort::NoError)
        return;
    if (error != QSerialPort::ResourceError && error != QSerialPort::PermissionError
        && error != QSerialPort::DeviceNotFoundError)
        return;

    // 先取出错误描述再清理：close()/deleteLater() 之后 errorString() 已无效。
    // 历史实现先置空 m_serial 再取 → 诊断信息永远丢失（只知道"断线"，不知"为什么"）。
    // r19 复核：端口活在 IO 线程，close()/errorString() 必须派过去；而且**不能删常驻端口**
    //（构造时就建好、open/close 复用的那一个）——删了 openConnection 拿到 nullptr，
    // 自动重连会永远失败。这里只 close，保留对象等下次 open()。
    QSerialPort *port = nullptr;
    {
        QMutexLocker<QMutex> locker(&m_stateMutex);
        port = m_serial;
    }
    auto errorText = std::make_shared<QString>();   // AH9j：共享持有，超时安全
    if (port) {
        runOnPortThread(port, [port, errorText]() {
            *errorText = port->errorString();
            if (port->isOpen())
                port->close();
        });
    }
    const QString errorStringValue = *errorText;

    bool wasConnected = false;
    {
        QMutexLocker<QMutex> locker(&m_stateMutex);
        wasConnected = m_connected;
        m_connected = false;
    }
    if (wasConnected) {
        setParamDirect(QStringLiteral("connected"), false);
        emit communicationError(QStringLiteral("\u4E32\u53E3\u8FDE\u63A5\u4E2D\u65AD: %1")
                                    .arg(errorStringValue.isEmpty()
                                             ? QStringLiteral("\u8bbe\u5907\u79fb\u9664")
                                             : errorStringValue));
        emit connectionClosed();
    }
    scheduleReconnect();
}

void SerialCommNode::closeConnection()
{
    m_userClosed = true;
    if (m_reconnectTimer) m_reconnectTimer->stop();
    const bool wasConnected = m_connected;
    QSerialPort *port = nullptr;
    {
        QMutexLocker<QMutex> locker(&m_stateMutex);
        port = m_serial;   // 端口常驻（归属 IO 线程），这里只清连接状态
        m_connected = false;
    }
    if (port) {
        // 关闭在 IO 线程做（r19 P1-12 修正：context 用端口，不用 QThread 对象）
        runOnPortThread(port, [port]() { port->close(); });   // AH9j：有界等待
    }
    setParamDirect(QStringLiteral("connected"), false);
    if (!wasConnected)
        return;
    emit connectionClosed();
}

bool SerialCommNode::isConnected() const
{
    return m_connected;
}

void SerialCommNode::run(bool autoSwitch)
{
    CommunicationNodeBase::run(autoSwitch);
    // In auto-switch mode, ensure connection is maintained
    if (!m_connected && autoSwitch) {
        openConnection();
    }
}

void SerialCommNode::onDataReceived()
{
    if (m_serial) {
        QByteArray data = m_serial->readAll();
        emit dataReceived(data);
        setParamDirect(QStringLiteral("lastReceived"), QString::fromLatin1(data));
    }
}

void SerialCommNode::onSendRequested(const QByteArray &data)
{
    QSerialPort *port = nullptr;
    bool connected = false;
    {
        QMutexLocker<QMutex> locker(&m_stateMutex);
        port = m_serial;
        connected = m_connected;
    }
    if (!connected || !port) {
        noteSendWriteFailure(QStringLiteral("serial send failed: not connected"));
        return;
    }
    // write() also runs in the IO thread (r19 P1-12)
    // AH9j：结果按值共享，Queued 超时后不会有迟到回调写栈变量
    struct WriteResult { qint64 written = -1; bool bufferFull = false; };
    auto result = std::make_shared<WriteResult>();
    runOnPortThread(port, [port, data, result]() {
        if (data.size() > kMaxTransportBufferBytes - port->bytesToWrite()) {
            result->bufferFull = true;
            return;
        }
        result->written = port->write(data);
        if (result->written == data.size())
            port->flush();
    });
    if (result->written != data.size()) {
        noteSendWriteFailure(result->bufferFull ? QStringLiteral("串口发送缓冲已满，拒绝继续积压")
                                               : QStringLiteral("serial send failed: %1").arg(port->errorString()));
        return;
    }
    setParamDirect(QStringLiteral("lastSent"), QString::fromLatin1(data));
}

QWidget *SerialCommNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u4E32\u53E3\u901A\u4FE1</b>")));

    // Port combo
    auto *portCombo = new QComboBox();
    portCombo->setObjectName(QStringLiteral("serialPort"));
    for (const QSerialPortInfo &info : QSerialPortInfo::availablePorts()) {
        portCombo->addItem(info.portName());
    }
    QString curPort = m_params.value(QStringLiteral("portName")).toString();
    int idx = portCombo->findText(curPort);
    if (idx >= 0) portCombo->setCurrentIndex(idx);

    connect(portCombo, &QComboBox::currentTextChanged, this, [this](const QString &port) {
        setParam(QStringLiteral("portName"), port);
    });
    layout->addWidget(new QLabel(QStringLiteral("\u7AEF\u53E3:")));
    layout->addWidget(portCombo);

    // Baud rate
    auto *baudCombo = new QComboBox();
    baudCombo->setObjectName(QStringLiteral("serialBaud"));
    for (int b : {9600, 19200, 38400, 57600, 115200, 230400})
        baudCombo->addItem(QString::number(b), b);
    baudCombo->setCurrentIndex(baudCombo->findData(m_params.value(QStringLiteral("baudRate"), 9600).toInt()));
    connect(baudCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, baudCombo](int) {
        setParam(QStringLiteral("baudRate"), baudCombo->currentData().toInt());
    });
    layout->addWidget(new QLabel(QStringLiteral("\u6CE2\u7279\u7387:")));
    layout->addWidget(baudCombo);

    // 数据位 / 停止位 / 校验（此前硬编码 8/1/None，配置不生效；这里真正接入）
    auto *dataBitsCombo = new QComboBox();
    dataBitsCombo->setObjectName(QStringLiteral("serialDataBits"));
    for (int b : {5, 6, 7, 8})
        dataBitsCombo->addItem(QString::number(b), b);
    dataBitsCombo->setCurrentIndex(
        qMax(0, dataBitsCombo->findData(m_params.value(QStringLiteral("dataBits"), 8).toInt())));
    connect(dataBitsCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, dataBitsCombo](int) {
        setParam(QStringLiteral("dataBits"), dataBitsCombo->currentData().toInt());
    });
    layout->addWidget(new QLabel(QStringLiteral("\u6570\u636E\u4F4D:")));
    layout->addWidget(dataBitsCombo);

    auto *stopBitsCombo = new QComboBox();
    stopBitsCombo->setObjectName(QStringLiteral("serialStopBits"));
    stopBitsCombo->addItem(QStringLiteral("1"), 1);
    stopBitsCombo->addItem(QStringLiteral("2"), 2);
    stopBitsCombo->addItem(QStringLiteral("1.5"), 3);
    stopBitsCombo->setCurrentIndex(
        qMax(0, stopBitsCombo->findData(m_params.value(QStringLiteral("stopBits"), 1).toInt())));
    connect(stopBitsCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, stopBitsCombo](int) {
        setParam(QStringLiteral("stopBits"), stopBitsCombo->currentData().toInt());
    });
    layout->addWidget(new QLabel(QStringLiteral("\u505C\u6B62\u4F4D:")));
    layout->addWidget(stopBitsCombo);

    auto *parityCombo = new QComboBox();
    parityCombo->setObjectName(QStringLiteral("serialParity"));
    parityCombo->addItem(QStringLiteral("\u65E0"), QStringLiteral("None"));
    parityCombo->addItem(QStringLiteral("\u5076"), QStringLiteral("Even"));
    parityCombo->addItem(QStringLiteral("\u5947"), QStringLiteral("Odd"));
    {
        const QString curP = m_params.value(QStringLiteral("parity"), QStringLiteral("None")).toString();
        const int pi = parityCombo->findData(curP);
        parityCombo->setCurrentIndex(pi >= 0 ? pi : 0);
    }
    connect(parityCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, parityCombo](int) {
        setParam(QStringLiteral("parity"), parityCombo->currentData().toString());
    });
    layout->addWidget(new QLabel(QStringLiteral("\u6821\u9A8C:")));
    layout->addWidget(parityCombo);

    // 断线自动重连（USB 转串口掉线自愈）
    auto *reconnectCheck = new QCheckBox(QStringLiteral("\u65AD\u7EBF\u81EA\u52A8\u91CD\u8FDE"));
    reconnectCheck->setObjectName(QStringLiteral("serialAutoReconnect"));
    reconnectCheck->setChecked(getParam(QStringLiteral("autoReconnect")).toBool());
    connect(reconnectCheck, &QCheckBox::toggled, this, [this](bool on) {
        setParam(QStringLiteral("autoReconnect"), on);
    });
    layout->addWidget(reconnectCheck);

    auto *intervalSpin = new QSpinBox();
    intervalSpin->setObjectName(QStringLiteral("serialReconnectInterval"));
    intervalSpin->setRange(500, 60000);
    intervalSpin->setSingleStep(500);
    intervalSpin->setValue(getParam(QStringLiteral("reconnectInterval")).toInt());
    connect(intervalSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int v) {
        setParam(QStringLiteral("reconnectInterval"), v);
    });
    layout->addWidget(new QLabel(QStringLiteral("\u91CD\u8FDE\u95F4\u9694(ms):")));
    layout->addWidget(intervalSpin);

    // Connect button
    auto *connectBtn = new QPushButton(m_connected ? QStringLiteral("\u65AD\u5F00\u8FDE\u63A5") : QStringLiteral("\u6253\u5F00\u8FDE\u63A5"));
    connectBtn->setObjectName(QStringLiteral("serialConnect"));
    connect(connectBtn, &QPushButton::clicked, this, [this, connectBtn]() {
        if (m_connected) {
            closeConnection();
            connectBtn->setText(QStringLiteral("\u6253\u5F00\u8FDE\u63A5"));
        } else {
            openConnection();
            connectBtn->setText(m_connected ? QStringLiteral("\u65AD\u5F00\u8FDE\u63A5") : QStringLiteral("\u6253\u5F00\u8FDE\u63A5"));
        }
    });
    layout->addWidget(connectBtn);

    layout->addStretch();
    return panel;
}

void SerialCommNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *cb = panel->findChild<QComboBox *>(QStringLiteral("serialPort"))) {
        QSignalBlocker b(cb);
        QString port = m_params.value(QStringLiteral("portName")).toString();
        int idx = cb->findText(port);
        if (idx >= 0) cb->setCurrentIndex(idx);
    }
    if (auto *cb = panel->findChild<QComboBox *>(QStringLiteral("serialBaud"))) {
        QSignalBlocker b(cb);
        int idx = cb->findData(m_params.value(QStringLiteral("baudRate"), 9600).toInt());
        if (idx >= 0) cb->setCurrentIndex(idx);
    }
    if (auto *cb = panel->findChild<QComboBox *>(QStringLiteral("serialDataBits"))) {
        QSignalBlocker b(cb);
        const int idx = cb->findData(m_params.value(QStringLiteral("dataBits"), 8).toInt());
        if (idx >= 0) cb->setCurrentIndex(idx);
    }
    if (auto *cb = panel->findChild<QComboBox *>(QStringLiteral("serialStopBits"))) {
        QSignalBlocker b(cb);
        const int idx = cb->findData(m_params.value(QStringLiteral("stopBits"), 1).toInt());
        if (idx >= 0) cb->setCurrentIndex(idx);
    }
    if (auto *cb = panel->findChild<QComboBox *>(QStringLiteral("serialParity"))) {
        QSignalBlocker b(cb);
        const int idx = cb->findData(
            m_params.value(QStringLiteral("parity"), QStringLiteral("None")).toString());
        if (idx >= 0) cb->setCurrentIndex(idx);
    }
    if (auto *ck = panel->findChild<QCheckBox *>(QStringLiteral("serialAutoReconnect"))) {
        QSignalBlocker b(ck);
        ck->setChecked(getParam(QStringLiteral("autoReconnect")).toBool());
    }
    if (auto *sp = panel->findChild<QSpinBox *>(QStringLiteral("serialReconnectInterval"))) {
        QSignalBlocker b(sp);
        sp->setValue(getParam(QStringLiteral("reconnectInterval")).toInt());
    }
    if (auto *btn = panel->findChild<QPushButton *>(QStringLiteral("serialConnect"))) {
        btn->setText(m_connected ? QStringLiteral("\u65AD\u5F00\u8FDE\u63A5") : QStringLiteral("\u6253\u5F00\u8FDE\u63A5"));
    }
}
