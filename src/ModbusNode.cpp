#include "ModbusNode.h"
#include "registerbyteorder.h"
#include "AppLog.h"
#include <QModbusDataUnit>
#include <QModbusReply>
#include <QVBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QSpinBox>
#include <QCheckBox>
#include <QSignalBlocker>
#include <QJsonDocument>
#include <QJsonArray>
#include <QPointer>
#include <QJsonObject>
#include <QDataStream>

// 字节序归一化工具统一放在 registerbyteorder.h（assembleRegisterBytes / disassembleValueToWords），
// 读、写路径共用，保证往返对称。这里直接引入到当前翻译单元，原有调用点无需改动。
using RegisterByteOrder::assembleRegisterBytes;

ModbusNode::ModbusNode(QObject *parent)
    : CommunicationNodeBase(parent)
{
    setName(QStringLiteral("Modbus\u901A\u4FE1"));
    m_commType = CommunicationNodeBase::MODBUS_MASTER;
    m_type = OUTPUT;
}

namespace {
/// P0-4 切片①：服务器模式映射的线圈数量（0..kServerCoilCount-1）。
/// 固定值而非可配置：本切片的目标是"协议基础 + 端到端可用"，避免为线圈引入新的配置面；
/// 若将来需要"部分线圈有效"的语义，再把它做成参数（届时同步补面板与用例）。
constexpr quint16 kServerCoilCount = 1024;
}   // namespace

void ModbusNode::init()
{
    // 不调用 HalconNode::init() / CommunicationNodeBase::init() — Modbus 不处理图像
    // 添加输入和输出端口
    addInputPort(QStringLiteral("data"), PortDataType::String);
    addOutputPort(QStringLiteral("\u5BC4\u5B58\u5668\u6570\u636E"), PortDataType::String);

    // 参数初始化
    m_params[QStringLiteral("role")] = QStringLiteral("\u5BA2\u6237\u7AEF"); // 客户端 / 服务器
    m_params[QStringLiteral("slaveAddress")] = 1;
    m_params[QStringLiteral("connectionType")] = QStringLiteral("TCP");
    m_params[QStringLiteral("host")] = QStringLiteral("127.0.0.1");
    m_params[QStringLiteral("port")] = 502;
    m_params[QStringLiteral("autoReconnect")] = true;
    m_params[QStringLiteral("reconnectInterval")] = 3000;
    m_params[QStringLiteral("writeVerify")] = false;   // S4：回写三段确认（默认关闭）
    m_params[QStringLiteral("pollInterval")] = 100;
    m_params[QStringLiteral("bindAddress")] = QString(); // U-202：留空 = 未配置，从站拒启动（要全网卡写 0.0.0.0）
    setParamDirect(QStringLiteral("connected"), false);

    // 自动重连定时器
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
        // 参数唯一来源：参数表（角色判定仍读运行期 m_role，见头文件说明）
        if (!m_connected && getParam(QStringLiteral("autoReconnect")).toBool()
            && m_role == MODBUS_CLIENT) {
            VFP_DEBUG << "Modbus auto-reconnecting...";
            openConnection();
        }
    });

    // 轮询定时器
    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &ModbusNode::onPollTimeout);
}

void ModbusNode::setRole(Role role)
{
    if (m_role == role) return;
    bool wasConnected = m_connected;
    closeConnection();
    m_role = role;
    m_params[QStringLiteral("role")] = (role == MODBUS_SERVER)
        ? QStringLiteral("\u670D\u52A1\u5668") : QStringLiteral("\u5BA2\u6237\u7AEF");
    if (wasConnected) openConnection();
}

void ModbusNode::applyRoleParam(const QString &mode)
{
    if (mode == QStringLiteral("\u670D\u52A1\u5668") || mode == QStringLiteral("Server")) {
        if (m_role != MODBUS_SERVER) {
            bool wasConnected = m_connected;
            closeConnection();
            m_role = MODBUS_SERVER;
            if (wasConnected) openConnection();
        }
    } else {
        if (m_role != MODBUS_CLIENT) {
            bool wasConnected = m_connected;
            closeConnection();
            m_role = MODBUS_CLIENT;
            if (wasConnected) openConnection();
        }
    }
}

bool ModbusNode::openConnection()
{
    closeConnection();
    m_userClosed = false;            // 本次是主动建立连接，允许后续断线自动重连（S1）
    m_everReallyConnected = false;   // 以"真正连上"为唯一判据，避免异步发起被误判为曾连接（S1）

    // ===== 服务器模式：监听端口，对外提供寄存器 =====
    if (m_role == MODBUS_SERVER) {
        // 从站监听地址解析（CommBind 见基类头注）。U-202：未配置（留空）= 拒启动并留可执行
        // 提示；显式 = 该地址原样绑定（0.0.0.0 即显式全网卡）；无效 = 拒启动不静默回落（N4 同形）。
        const CommBind::BindChoice bind = CommBind::resolveListenAddress(
            m_params.value(QStringLiteral("bindAddress")).toString());
        if (bind.kind == CommBind::BindKind::Missing) {
            emit communicationError(QStringLiteral(
                "Modbus 从站监听地址未配置：请显式填写要监听的 IP 字面量（如需全网卡请写 0.0.0.0）"));
            m_connected = false;
            setParamDirect(QStringLiteral("connected"), false);
            return false;
        }
        if (bind.kind == CommBind::BindKind::Invalid) {
            emit communicationError(QStringLiteral(
                "Modbus 从站监听地址配置无效（应填 IP 字面量，如需全网卡请写 0.0.0.0）"));
            m_connected = false;
            setParamDirect(QStringLiteral("connected"), false);
            return false;
        }
        m_modbusServer = new QModbusTcpServer(this);
        m_modbusServer->setServerAddress(
            static_cast<quint8>(getParam(QStringLiteral("slaveAddress")).toInt()));
        m_modbusServer->setConnectionParameter(
            QModbusDevice::NetworkPortParameter,
            m_params.value(QStringLiteral("port"), 502).toInt());
        // U-202：解析器已保证走到这里必是 Explicit —— 从站监听地址一律显式设置
        // （不设 NetworkAddressParameter 即 Qt 原生全网卡，那是 U-202 前的旧默认面）。
        m_modbusServer->setConnectionParameter(
            QModbusDevice::NetworkAddressParameter, bind.address.toString());

        // 必须先 setMap：QModbusServer 默认寄存器表为空，未映射地址的写入会被直接拒绝——
        // 既不会改值、也不会触发 dataWritten（表现为"客户端写成功、服务器毫无反应"）。
        // 这里按寄存器表格把保持寄存器区映射出来，并至少保留一个可写寄存器。
        {
            // S7：范围上限必须覆盖宽类型占用的第二个字（int32/uint32/float 占 addr 与 addr+1）。
            // 旧实现只取 item 地址的 max → 宽类型项的第二字落在映射外，客户端按宽类型读 2 个寄存器
            // 会被服务器判非法地址（读回 0/异常）。宽窄判定复用共享拆字工具，避免两处各写一份。
            int maxAddr = -1;
            for (const auto &r : m_registers) {
                if (r.address < 0 || r.address > 65535) continue;
                QVector<quint16> words;
                const int span = RegisterByteOrder::disassembleValueToWords(
                                     r.currentValue, r.dataType, r.byteOrder, words)
                                     ? qMax(1, words.size()) : 1;
                maxAddr = qMax(maxAddr, qMin(65535, r.address + span - 1));
            }
            // N-4：maxAddr=65535 时 maxAddr+1=65536，static_cast<quint16> 会回绕成 0 →
            // 整个保持寄存器区不映射（症状正是"客户端写成功、服务器毫无反应"）。qMin 到 65535 防回绕。
            const quint16 count = static_cast<quint16>(qBound(1, qMin(65535, maxAddr + 1), 65535));
            QModbusDataUnitMap map;
            map.insert(QModbusDataUnit::HoldingRegisters,
                       QModbusDataUnit(QModbusDataUnit::HoldingRegisters, 0, count));
            // P0-4 切片①：线圈区（数字 IO 的协议基础）——寄存器表格没有线圈配置项，故先固定映射
            // 0..kServerCoilCount-1（1024 位 = 128 字节，代价可忽略）；需要"哪些线圈有效"时再做成可配置。
            map.insert(QModbusDataUnit::Coils,
                       QModbusDataUnit(QModbusDataUnit::Coils, 0, kServerCoilCount));
            m_modbusServer->setMap(map);
        }

        // 用寄存器表格初始化服务器的数据单元
        syncServerRegisters();

        connect(m_modbusServer, &QModbusServer::dataWritten,
                this, &ModbusNode::onServerDataWritten);
        connect(m_modbusServer, &QModbusDevice::stateChanged,
                this, &ModbusNode::onServerStateChanged);

        if (!m_modbusServer->connectDevice()) {
            m_connected = false;
            setParamDirect(QStringLiteral("connected"), false);
            emit communicationError(
                QStringLiteral("Modbus\u670D\u52A1\u5668\u542F\u52A8\u5931\u8D25: %1")
                    .arg(m_modbusServer->errorString()));
            return false;
        }

        m_connected = true;
        m_everReallyConnected = true;   // 服务器监听已起 = 真正可用（S1）
        setParamDirect(QStringLiteral("connected"), true);
        emit connectionOpened();
        VFP_DEBUG << "Modbus server listening on"
                  << (bind.kind == CommBind::BindKind::Explicit
                          ? bind.address.toString() : QStringLiteral("0.0.0.0"))
                  << "port" << m_params.value(QStringLiteral("port"), 502).toInt();
        return true;
    }

    // ===== 客户端模式：连接外部设备 =====
    QString connType = m_params.value(QStringLiteral("connectionType")).toString();
    if (connType == QStringLiteral("TCP")) {
        m_modbus = new QModbusTcpClient(this);
    } else {
        m_modbus = new QModbusRtuSerialMaster(this);
    }

    if (!m_modbus) return false;

    // 连接参数
    if (connType == QStringLiteral("TCP")) {
        m_modbus->setConnectionParameter(QModbusDevice::NetworkPortParameter,
                                          m_params.value(QStringLiteral("port"), 502).toInt());
        m_modbus->setConnectionParameter(QModbusDevice::NetworkAddressParameter,
                                          m_params.value(QStringLiteral("host")).toString());
    } else {
        // RTU（RS485）：必须先下发串口参数，否则 QModbusRtuSerialMaster 无从连接
        // （历史缺陷：这里一个参数都不设，配了 RTU 只能无限重连循环，功能不可用）
        m_modbus->setConnectionParameter(QModbusDevice::SerialPortNameParameter,
                                          m_params.value(QStringLiteral("portName")).toString());
        m_modbus->setConnectionParameter(QModbusDevice::SerialBaudRateParameter,
                                          m_params.value(QStringLiteral("baudRate"), 9600).toInt());
        m_modbus->setConnectionParameter(QModbusDevice::SerialDataBitsParameter,
                                          m_params.value(QStringLiteral("dataBits"), 8).toInt());
        m_modbus->setConnectionParameter(QModbusDevice::SerialStopBitsParameter,
                                          m_params.value(QStringLiteral("stopBits"), 1).toInt());
        // 校验：None / Even / Odd → QSerialPort::Parity 枚举值 0 / 2 / 3
        const QString parity =
            m_params.value(QStringLiteral("parity"), QStringLiteral("None")).toString().toLower();
        int parityValue = 0;
        if (parity == QStringLiteral("even") || parity == QStringLiteral("偶"))
            parityValue = 2;
        else if (parity == QStringLiteral("odd") || parity == QStringLiteral("奇"))
            parityValue = 3;
        m_modbus->setConnectionParameter(QModbusDevice::SerialParityParameter, parityValue);
    }

    // 状态变更信号
    connect(m_modbus, &QModbusClient::stateChanged,
            this, &ModbusNode::onModbusStateChanged);

    if (!m_modbus->connectDevice()) {
        m_connected = false;
        setParamDirect(QStringLiteral("connected"), false);
        emit communicationError(QStringLiteral("Modbus\u8FDE\u63A5\u5931\u8D25"));

        // 自动重连（与 Unconnected 分支一致：用户主动关闭后不得"复活"，S1 nit 对齐）
        // 参数唯一来源：参数表（原先读成员）
        if (getParam(QStringLiteral("autoReconnect")).toBool() && m_reconnectTimer && !m_userClosed) {
            m_reconnectTimer->start(getParam(QStringLiteral("reconnectInterval")).toInt());
        }
        return false;
    }

    // 异步发起：真正连上由 onModbusStateChanged(ConnectedState) 负责置 m_connected + emit
    // connectionOpened（S1）。这里只取从站地址并启动轮询（连上前读会失败，无碍）。
    // 注：原先这里把 slaveAddress 缓存进成员；收口后各使用点直接读参数表（唯一来源），故删除该缓存。
    startPolling();
    return true;
}

void ModbusNode::closeConnection()
{
    // S1：标记"用户主动关闭"→ 抑制 onModbusStateChanged(Unconnected) 的自动重连"复活"；
    // 同时停止重连定时器，避免 disconnectDevice 触发的 Unconnected 信号又拉起重连。
    m_userClosed = true;
    // 状态守卫（N2 同款）：以"曾真正连上"为唯一判据，与 TCP/串口/PLC 一致——照常拆解设备，
    // 仅抑制 emit。connectDevice() 仅表示"异步发起"，不能当作"曾连接"：关闭从未建立的连接
    // 不得发假 connectionClosed（此前 m_connected 在发起时即置位，导致假断开）。
    const bool was = m_everReallyConnected;
    m_everReallyConnected = false;   // L1：立即复位"曾连上"——网络瞬断（Unconnected 分支已报一次）后再 close，或重复 close，均不得二次上报 connectionClosed
    // S1：必须先落"未连接"状态再 disconnectDevice()——后者会同步触发
    // onModbusStateChanged(Unconnected)，若此时 m_connected 仍为真会二次上报 connectionClosed。
    m_connected = false;
    stopPolling();
    m_pendingQueue.clear();

    if (m_reconnectTimer) m_reconnectTimer->stop();

    if (m_modbus) {
        m_modbus->disconnectDevice();
        m_modbus->deleteLater();
        m_modbus = nullptr;
    }
    if (m_modbusServer) {
        m_modbusServer->disconnectDevice();
        m_modbusServer->deleteLater();
        m_modbusServer = nullptr;
    }
    setParamDirect(QStringLiteral("connected"), false);
    if (was)
        emit connectionClosed();
}

bool ModbusNode::isConnected() const
{
    return m_connected;
}

bool ModbusNode::isServerListening() const
{
    return m_role == MODBUS_SERVER && m_modbusServer
           && m_modbusServer->state() == QModbusDevice::ConnectedState;
}

void ModbusNode::syncServerRegisters()
{
    if (!m_modbusServer) return;

    // 将每个寄存器写入服务器数据单元（Hold 寄存器），宽类型按 dataType/byteOrder 拆两字。
    // OP-042：非法地址、非法数据类型/字节序、宽类型越界都属于配置错误：
    // 显式上报 lastError + communicationError，整条跳过且不进入通信失败桶。
    for (const auto &r : m_registers) {
        if (r.address < 0 || r.address > 65535) {
            noteSendConfigurationError(QStringLiteral(
                "Modbus服务器寄存器配置错误：地址 %1 超出范围（0~65535），已跳过").arg(r.address));
            continue;
        }
        QVector<quint16> words;
        if (!RegisterByteOrder::disassembleValueToWords(r.currentValue, r.dataType, r.byteOrder, words)
            || words.isEmpty()) {
            noteSendConfigurationError(QStringLiteral(
                "Modbus服务器寄存器配置错误(地址%1)：数据类型/字节序不受支持或数值无法编码，已跳过")
                .arg(r.address));
            continue;
        }
        if (r.address + words.size() - 1 > 65535) {
            noteSendConfigurationError(QStringLiteral(
                "Modbus服务器寄存器配置错误(地址%1，宽度%2)：写回超出 65535，已整条跳过")
                .arg(r.address).arg(words.size()));
            continue;
        }
        for (int i = 0; i < words.size(); ++i) {
            m_modbusServer->setData(QModbusDataUnit::HoldingRegisters,
                                    static_cast<quint16>(r.address + i), words[i]);
        }
    }
}

void ModbusNode::setRegisters(const QList<ModbusRegisterItem> &regs)
{
    m_registers = regs;
    m_currentRegIdx = 0;
    if (m_role == MODBUS_SERVER && m_modbusServer) {
        syncServerRegisters();
    }
}

bool ModbusNode::setLocalRegisterValue(int address, double value)
{
    // 查该地址寄存器配置（dataType/byteOrder），按字节序逆变换拆字（与读路径对称，S3）。
    QString dataType = QStringLiteral("int16");
    QString byteOrder = QStringLiteral("ABCD");
    for (const auto &r : m_registers) {
        if (r.address == address) { dataType = r.dataType; byteOrder = r.byteOrder; break; }
    }
    QVector<quint16> words;
    if (!RegisterByteOrder::disassembleValueToWords(value, dataType, byteOrder, words)
        || words.isEmpty()) {
        noteSendConfigurationError(QStringLiteral(
            "Modbus寄存器配置错误(地址%1)：数据类型/字节序不受支持或数值无法编码")
            .arg(address));
        return false;
    }
    if (address < 0 || address + words.size() - 1 > 65535) {
        // D 复核：32 位宽类型写在 65535 时第二字 static_cast<quint16>(65536)=0，
        // 会把高字写进保持寄存器 0。越界属于配置错误：显式上报，不混入通信失败桶。
        noteSendConfigurationError(
            QStringLiteral("Modbus寄存器地址越界(地址%1，宽度%2)").arg(address).arg(words.size()));
        return false;
    }

    // 更新本地寄存器表（存解析值，供显示）
    for (auto &r : m_registers) {
        if (r.address == address) {
            r.currentValue = value;
            r.displayValue = QString::number(value, 'f', dataType == QStringLiteral("float") ? 4 : 0);
            break;
        }
    }

    if (m_role == MODBUS_SERVER && m_modbusServer) {
        bool ok = true;
        for (int i = 0; i < words.size(); ++i) {
            if (!m_modbusServer->setData(QModbusDataUnit::HoldingRegisters,
                                         static_cast<quint16>(address + i), words[i]))
                ok = false;
        }
        if (ok)
            emit registerCurrentValueChanged(address, value,
                                             QString::number(value, 'f',
                                                             dataType == QStringLiteral("float") ? 4 : 0));
        return ok;
    }
    // 客户端模式下作为写请求发送给外部设备
    return writeRegister(address, value);
}

// ---- P0-4 切片①：线圈（Coils）----

bool ModbusNode::setLocalCoilValue(int address, bool on)
{
    if (m_role == MODBUS_SERVER && m_modbusServer) {
        if (address < 0 || address > 65535) {
            noteSendConfigurationError(
                QStringLiteral("Modbus线圈地址越界(地址%1)").arg(address));
            return false;
        }
        return m_modbusServer->setData(QModbusDataUnit::Coils,
                                       static_cast<quint16>(address), on ? 1 : 0);
    }
    // 客户端模式：作为写请求发给外部设备（与 setLocalRegisterValue 同构想）。
    // 地址校验与失败记账统一由 writeCoil 负责，避免两个入口重复计数。
    return writeCoil(address, on);
}

bool ModbusNode::writeCoil(int address, bool on)
{
    // OP-042：地址越界是配置错误，显式上报但不计入通信失败桶；
    // 运行期通信拒绝按当前发起上下文记账，异步路径复用同一 token。
    if (address < 0 || address > 65535) {
        noteSendConfigurationError(
            QStringLiteral("Modbus线圈地址越界(地址%1)").arg(address));
        return false;
    }
    const vfp::domain::SendToken requestToken = currentSendToken();
    if (!m_connected || !m_modbus) {
        recordSendFailure(requestToken);
        return false;
    }

    QModbusDataUnit writeUnit(QModbusDataUnit::Coils, address, 1);
    writeUnit.setValue(0, on ? 1 : 0);

    // 从站号唯一来源：参数表（与 writeRegister 同口径）
    QModbusReply *reply = m_modbus->sendWriteRequest(
        writeUnit, getParam(QStringLiteral("slaveAddress")).toInt());
    if (!reply) {
        recordSendFailure(requestToken);
        return false;
    }

    // 回执处理与 writeRegister 同款（K-2 同族）：错误必须上报 communicationError，
    // 且同步完成 / 异步完成两条路径共用同一份处理，避免"写完就断"时静默丢弃。
    const QPointer<QModbusClient> requestClient = m_modbus;
    const auto handleReply = [this, address, requestClient, requestToken](QModbusReply *r) {
        if (m_settledWriteReplies.contains(r))
            return;
        m_settledWriteReplies.insert(r);
        connect(r, &QObject::destroyed, this, [this, r] {
            m_settledWriteReplies.remove(r);
        });
        if (requestClient.isNull() || requestClient != m_modbus) {
            r->deleteLater();
            return;
        }
        if (r->error() != QModbusDevice::NoError) {
            VFP_DEBUG << "Modbus coil write error at address" << address << ":" << r->errorString();
            recordSendFailure(requestToken);
            emit communicationError(QStringLiteral("Modbus写线圈失败(地址%1):%2")
                                        .arg(address).arg(r->errorString()));
        }
        r->deleteLater();
    };
    if (reply->isFinished()) {
        handleReply(reply);
    } else {
        connect(reply, &QModbusReply::finished, this, [reply, handleReply]() { handleReply(reply); });
    }
    return true;
}

bool ModbusNode::readCoil(int address)
{
    if (address < 0 || address > 65535) return false;
    if (!m_connected || !m_modbus) return false;

    QModbusDataUnit readUnit(QModbusDataUnit::Coils, address, 1);
    QModbusReply *reply = m_modbus->sendReadRequest(
        readUnit, getParam(QStringLiteral("slaveAddress")).toInt());
    if (!reply) return false;

    // 关闭/重连后旧客户端的回执不得把旧线圈状态当成当前值上报。
    const QPointer<QModbusClient> requestClient = m_modbus;
    const auto handleReply = [this, address, requestClient](QModbusReply *r) {
        if (requestClient.isNull() || requestClient != m_modbus) {
            r->deleteLater();
            return;
        }
        if (r->error() == QModbusDevice::NoError) {
            const QModbusDataUnit du = r->result();
            emit coilStateRead(address, du.valueCount() > 0 && du.value(0) != 0);
        } else {
            emit communicationError(QStringLiteral("Modbus读线圈失败(地址%1):%2")
                                        .arg(address).arg(r->errorString()));
        }
        r->deleteLater();
    };
    if (reply->isFinished()) {
        handleReply(reply);
    } else {
        connect(reply, &QModbusReply::finished, this, [reply, handleReply]() { handleReply(reply); });
    }
    return true;
}

void ModbusNode::onServerDataWritten(QModbusDataUnit::RegisterType table, int address, int size)
{
    if (!m_modbusServer) return;

    // P0-4 切片①：线圈被外部客户端写入 —— 上报给上层（IO 反馈 / 接收事件 / 用例观测）。
    // 线圈不走寄存器表格，故不做"未配置地址忽略"的过滤（线圈区本身就是确定映射的连续区）。
    if (table == QModbusDataUnit::Coils) {
        for (int i = 0; i < size; ++i) {
            const int coilAddr = address + i;
            if (coilAddr < 0 || coilAddr > 65535) continue;
            quint16 raw = 0;
            if (!m_modbusServer->data(QModbusDataUnit::Coils,
                                      static_cast<quint16>(coilAddr), &raw)) {
                continue;
            }
            emit coilWrittenByClient(coilAddr, raw != 0);
        }
        return;
    }

    if (table != QModbusDataUnit::HoldingRegisters) return;

    for (int i = 0; i < size; ++i) {
        const int regAddr = address + i;

        // 高字折叠：本地址若是某个宽类型寄存器（int32/uint32/float）的"高字"
        // （其基础地址 regAddr-1 配置为宽类型），该值已在基础地址那次迭代组装进同一笔
        // 逻辑值——此处直接跳过，避免同一次写向事件链投两帧（旧实现会多投一帧错误高字）。
        const int base = regAddr - 1;
        bool isHighWordOfWide = false;
        for (int k = 0; k < m_registers.size(); ++k) {
            if (m_registers[k].address == base) {
                const QString dt = m_registers[k].dataType;
                if (dt == QStringLiteral("int32") || dt == QStringLiteral("uint32")
                    || dt == QStringLiteral("float")) {
                    isHighWordOfWide = true;
                }
                break;
            }
        }
        if (isHighWordOfWide)
            continue;

        if (regAddr < 0 || regAddr > 65535)
            continue;

        quint16 first = 0;
        if (!m_modbusServer->data(QModbusDataUnit::HoldingRegisters,
                                  static_cast<quint16>(regAddr), &first)) {
            continue;
        }

        // 只处理"已配置"的寄存器：服务器映射表（setMap 连续覆盖到 maxAddr）允许写入任意地址，
        // 但监控表不应被外部客户端无限撑大——未配置地址直接忽略，不再无脑补行。
        int idx = -1;
        for (int k = 0; k < m_registers.size(); ++k) {
            if (m_registers[k].address == regAddr) { idx = k; break; }
        }
        if (idx < 0)
            continue;

        // 32 位类型跨 2 个寄存器：按该行配置的字节序组装 4 字节；否则服务器模式下
        // int32/uint32/float 永远只有 2 字节 → 接收事件按长度不符丢弃（换了新死的半边）
        const QString dataType = m_registers[idx].dataType;
        const QString byteOrder = m_registers[idx].byteOrder;
        const bool wide = (dataType == QStringLiteral("int32")
                           || dataType == QStringLiteral("uint32")
                           || dataType == QStringLiteral("float"));
        QVector<quint16> words;
        words.append(first);
        if (wide) {
            // 边界：基础地址已是 65535 时，高字地址 65536 会回绕到 0 读到错误值，必须截断
            if (regAddr + 1 <= 65535) {
                quint16 second = 0;
                if (m_modbusServer->data(QModbusDataUnit::HoldingRegisters,
                                         static_cast<quint16>(regAddr + 1), &second)) {
                    words.append(second);
                }
            }
        }
        const QByteArray rawBytes = assembleRegisterBytes(words, byteOrder);

        // 与轮询路径对齐：currentValue 存解析值（此前服务器模式存 16 位原始字，int32/float 行显示半个值）
        m_registers[idx].currentValue = RegisterByteOrder::parseRawToValue(rawBytes, dataType, byteOrder);
        m_registers[idx].displayValue = QString::number(
            m_registers[idx].currentValue, 'f', dataType == QStringLiteral("float") ? 4 : 0);
        emit registerCurrentValueChanged(regAddr, m_registers[idx].currentValue,
                                        m_registers[idx].displayValue);
        emit registerWrittenByClient(regAddr, first);

        // 关键修复：服务器模式此前只发上面两个 UI 信号、**从不发 registerValueChanged** ——
        // 接收事件/触发链路（CM 转发 → GlobalTriggerManager → 流程）对"客户端写服务器"
        // 完全失聪，等于整条死。按与轮询路径同一「原始字节」约定补齐，
        // 且只在值变化时发（与轮询一致，避免同值重复写反复触发）。
        if (!m_registers[idx].hasLastValue || rawBytes != m_registers[idx].lastRaw) {
            m_registers[idx].lastRaw = rawBytes;
            m_registers[idx].hasLastValue = true;
            emit registerValueChanged(regAddr, rawBytes, dataType);
        }
    }
}

void ModbusNode::onServerStateChanged(int state)
{
    if (state == QModbusDevice::ConnectedState) {
        VFP_DEBUG << "Modbus server client connected";
    } else if (state == QModbusDevice::UnconnectedState) {
        VFP_DEBUG << "Modbus server client disconnected";
    }
}

void ModbusNode::setParam(const QString &name, const QVariant &value)
{
    // role：仍是运行期角色状态（写路径带连接重建副作用），参数表只是它的持久化表示 ⇒ 保留原处理。
    if (name == QStringLiteral("role")) {
        applyRoleParam(value.toString());
        CommunicationNodeBase::setParam(name, value);
        return;
    }
    // 其余 5 个真参数：只写参数表（基类加锁 + 校验 + 随方案序列化）。
    // 两个带下限的把**钳制放写侧**（旧实现成员钳、参数表存原值 ⇒ 两个口径）。
    if (name == QStringLiteral("reconnectInterval")) {
        CommunicationNodeBase::setParam(name, qMax(500, value.toInt()));
        return;
    }
    if (name == QStringLiteral("pollInterval")) {
        const int v = qMax(10, value.toInt());
        CommunicationNodeBase::setParam(name, v);
        if (m_pollTimer) m_pollTimer->setInterval(v);   // 副作用保留（不写回参数表）
        return;
    }
    CommunicationNodeBase::setParam(name, value);
}

QVariant ModbusNode::getParam(const QString &name) const
{
    return CommunicationNodeBase::getParam(name);
}

// ---- 轮询 ----

int ModbusNode::syncRegistersNow()
{
    if (!m_connected || !m_modbus) return 0;
    // 与 onPollTimeout 同一派发口径：从站号取参数表、宽度按数据类型折算、
    // 请求未发出立即回滚队列条目（不留永久非空的 pendingQueue）
    const int slaveAddress = getParam(QStringLiteral("slaveAddress")).toInt();
    int issued = 0;
    for (int idx = 0; idx < m_registers.size(); ++idx) {
        const auto &reg = m_registers[idx];
        if (!reg.enabled) continue;
        if (!RegisterByteOrder::isValidDataType(reg.dataType)
            || !RegisterByteOrder::isValidByteOrder(reg.byteOrder)) {
            reportReadFailure(QStringLiteral(
                "Modbus寄存器配置错误(地址%1)：数据类型/字节序不受支持（%2/%3）")
                .arg(reg.address).arg(reg.dataType, reg.byteOrder));
            continue;
        }
        const int wordCount = RegisterByteOrder::wordCountForType(reg.dataType);
        if (wordCount <= 0 || reg.address < 0 || reg.address + wordCount - 1 > 65535) {
            reportReadFailure(QStringLiteral(
                "Modbus读地址配置错误(地址%1，宽度%2)：超出 0~65535")
                .arg(reg.address).arg(wordCount));
            continue;
        }
        PendingRead pr;
        pr.requestId = ++m_nextReadRequestId;
        pr.slaveAddr = slaveAddress;
        pr.regAddr = reg.address;
        pr.count = wordCount;
        pr.regIndex = idx;
        m_pendingQueue.append(pr);
        if (!readRegister(slaveAddress, reg.address, wordCount, pr.requestId)) {
            discardPendingRead(pr.requestId);
            continue;
        }
        ++issued;
    }
    return issued;
}

void ModbusNode::startPolling()
{
    if (!m_pollTimer) return;
    m_currentRegIdx = 0;
    m_pollTimer->setInterval(getParam(QStringLiteral("pollInterval")).toInt());   // 参数表唯一来源
    m_pollTimer->start();
}

void ModbusNode::stopPolling()
{
    if (m_pollTimer) m_pollTimer->stop();
}

void ModbusNode::onPollTimeout()
{
    if (!m_connected || !m_modbus || m_registers.isEmpty()) return;

    // 按寄存器表格逐一读取（一次读一个，避免冲突）
    // 先处理队列中的残留请求
    if (!m_pendingQueue.isEmpty()) return;

    // 找到下一个启用的寄存器
    int startIdx = m_currentRegIdx;
    for (int i = 0; i < m_registers.size(); ++i) {
        int idx = (startIdx + i) % m_registers.size();
        const auto &reg = m_registers[idx];
        if (!reg.enabled) continue;

        if (!RegisterByteOrder::isValidDataType(reg.dataType)
            || !RegisterByteOrder::isValidByteOrder(reg.byteOrder)) {
            reportReadFailure(QStringLiteral(
                "Modbus寄存器配置错误(地址%1)：数据类型/字节序不受支持（%2/%3）")
                .arg(reg.address).arg(reg.dataType, reg.byteOrder));
            m_currentRegIdx = (idx + 1) % m_registers.size();
            continue;
        }
        const int regCount = RegisterByteOrder::wordCountForType(reg.dataType); // 每个寄存器 2 字节
        if (regCount <= 0 || reg.address < 0 || reg.address + regCount - 1 > 65535) {
            reportReadFailure(QStringLiteral(
                "Modbus读地址配置错误(地址%1，宽度%2)：超出 0~65535")
                .arg(reg.address).arg(regCount));
            m_currentRegIdx = (idx + 1) % m_registers.size();
            continue;
        }

        // 从站号唯一来源：参数表（本轮取一次，保证同一批读用同一个从站号）
        const int slaveAddress = getParam(QStringLiteral("slaveAddress")).toInt();

        PendingRead pr;
        pr.requestId = ++m_nextReadRequestId;
        pr.slaveAddr = slaveAddress;
        pr.regAddr = reg.address;
        pr.count = regCount;
        pr.regIndex = idx;

        m_pendingQueue.append(pr);
        if (!readRegister(slaveAddress, reg.address, regCount, pr.requestId)) {
            // 请求未能发出（离线/忙）：立刻按 ID 回滚队列条目——否则 pendingQueue 非空会让
            // 后续每次轮询都在入口处直接 return（轮询永久冻结且无任何报警）
            discardPendingRead(pr.requestId);
            VFP_DEBUG << "Modbus read dispatch failed at address" << reg.address;
            reportReadFailure(QStringLiteral("Modbus 读取失败(地址%1)").arg(reg.address));
        }
        // 只推进一步。历史缺陷：此处推进后函数末尾又无条件推进一次 → 偶数个寄存器时
        // 每逢一个跳过一个，一半寄存器永久不刷新，界面/日志却"看起来正常"。
        m_currentRegIdx = (idx + 1) % m_registers.size();
        break;
    }
}

bool ModbusNode::readRegister(int slaveAddr, int regAddr, int count, quint64 requestId)
{
    if (!m_modbus) return false;

    QModbusDataUnit readUnit(QModbusDataUnit::HoldingRegisters, regAddr, count);
    QModbusReply *reply = m_modbus->sendReadRequest(readUnit, slaveAddr);
    if (!reply) {
        // 请求未发出（设备离线/忙）：返回失败，调用方回滚 pendingQueue 条目。
        // 否则该条目永远无人消费 → 轮询入口 !isEmpty 检查让轮询永久冻结且无报警。
        return false;
    }

    const QPointer<QModbusClient> requestClient = m_modbus;
    auto handler = [this, reply, regAddr, requestClient, requestId]() {
                // 关闭/重连后旧客户端的回执不得操作新连接的 pending 或寄存器状态。
                if (requestClient.isNull() || requestClient != m_modbus) {
                    reply->deleteLater();
                    return;
                }
                // 只消费本次请求 ID；找不到说明 close 已清空队列或请求已回滚，
                // 不能按同地址误删另一笔新请求。
                int regIndex = -1;
                bool requestKnown = false;
                for (int i = 0; i < m_pendingQueue.size(); ++i) {
                    if (m_pendingQueue[i].requestId == requestId) {
                        regIndex = m_pendingQueue[i].regIndex;
                        m_pendingQueue.removeAt(i);
                        requestKnown = true;
                        break;
                    }
                }
                if (!requestKnown) {
                    reply->deleteLater();
                    return;
                }

                if (reply->error() == QModbusDevice::NoError) {
                // 只在"确实有读失败待复位"时清 lastError（r19 复核 P3）：
        // 无差别清会把最近一次**写**失败的文本也抹掉，诊断偏乐观。
        if (!m_lastReadError.isEmpty()) {
            // 只有 lastError 仍是那条读失败文本时才清（r19 复核 P3）：
            // 否则"读失败→写失败→读成功"会把写失败的文本一起抹掉。
            if (getParam(QStringLiteral("lastError")).toString() == m_lastReadError)
                setParam(QStringLiteral("lastError"), QString());
            m_lastReadError.clear();
        }
                    const QModbusDataUnit unit = reply->result();
                    const QVector<quint16> values = unit.values();

                    if (!values.isEmpty() && regIndex >= 0 && regIndex < m_registers.size()) {
                        auto &reg = m_registers[regIndex];

                        // 将 values 转为原始字节（与服务器写入路径共用同一字节序约定）
                        const QByteArray raw = assembleRegisterBytes(values, reg.byteOrder);

                        // 更新当前解析值
                        double parsed = RegisterByteOrder::parseRawToValue(raw, reg.dataType, reg.byteOrder);
                        reg.currentValue = parsed;
                        reg.displayValue = QString::number(parsed, 'f',
                            reg.dataType == QStringLiteral("float") ? 4 : 0);
                        emit registerCurrentValueChanged(reg.address, parsed, reg.displayValue);

                        // 检查值是否变化
                        if (!reg.hasLastValue || raw != reg.lastRaw) {
                            reg.lastRaw = raw;
                            reg.hasLastValue = true;

                            emit registerValueChanged(
                                reg.address, raw, reg.dataType);
                        }
                    }
                } else {
                    VFP_DEBUG << "Modbus read error at address" << regAddr << ":" << reply->errorString();
            reportReadFailure(QStringLiteral("Modbus 读取失败(地址%1)").arg(regAddr));
                }
                reply->deleteLater();
    };
    if (reply->isFinished())
        handler();   // 同步完成（罕见）：必须立即消费，否则 pendingQueue 条目永久滞留
    else
        connect(reply, &QModbusReply::finished, this, handler);
    return true;
}

void ModbusNode::discardPendingRead(quint64 requestId)
{
    for (int i = 0; i < m_pendingQueue.size(); ++i) {
        if (m_pendingQueue[i].requestId == requestId) {
            m_pendingQueue.removeAt(i);
            return;
        }
    }
}

void ModbusNode::onModbusStateChanged(int state)
{
    if (state == QModbusDevice::ConnectedState) {
        m_everReallyConnected = true;   // 真正连上（S1）
        if (!m_connected) {
            m_connected = true;
            setParamDirect(QStringLiteral("connected"), true);
            emit connectionOpened();
            startPolling();
        }
        if (m_reconnectTimer) m_reconnectTimer->stop();
    } else if (state == QModbusDevice::UnconnectedState) {
        if (m_connected) {
            m_connected = false;
            m_everReallyConnected = false;   // L1：断线即复位"曾连上"，随后主动 close 不再二次上报
            setParamDirect(QStringLiteral("connected"), false);
            emit connectionClosed();
            stopPolling();
        }

        // 自动重连：用户主动关闭（m_userClosed）后不得"复活"（S1）；其余断线才自愈
        // 参数唯一来源：参数表（原先读成员）
        if (getParam(QStringLiteral("autoReconnect")).toBool() && m_reconnectTimer && !m_userClosed) {
            m_reconnectTimer->start(getParam(QStringLiteral("reconnectInterval")).toInt());
        }
    }
}

void ModbusNode::reportReadFailure(const QString &text)
{
    if (text == m_lastReadError)
        return;   // 同一故障只报一次；恢复后再犯会重新报
    m_lastReadError = text;
    setParam(QStringLiteral("lastError"), text);
    emit communicationError(text);
}

void ModbusNode::run(bool /*autoSwitch*/)
{
    // Modbus 运行时不执行图像处理
    // 轮询数据在 onPollTimeout 中异步完成
    // 输出会通过 registerValueChanged 信号 + receiveEvent 系统路由
}

bool ModbusNode::writeRegister(int address, double value)
{
    // 查该地址寄存器配置（dataType/byteOrder），按字节序逆变换拆成 1~2 个寄存器字后写入，
    // 保证与读路径归一化往返对称（S3）：修复 16 位 BADC/DCBA 写 100 读回 25600、32 位只写单寄存器截断。
    QString dataType = QStringLiteral("int16");
    QString byteOrder = QStringLiteral("ABCD");
    for (const auto &r : m_registers) {
        if (r.address == address) { dataType = r.dataType; byteOrder = r.byteOrder; break; }
    }
    QVector<quint16> words;
    if (!RegisterByteOrder::disassembleValueToWords(value, dataType, byteOrder, words) || words.isEmpty()) {
        noteSendConfigurationError(QStringLiteral(
            "Modbus寄存器配置错误(地址%1)：数据类型/字节序不受支持或数值无法编码").arg(address));
        return false;
    }
    if (address < 0 || address + words.size() - 1 > 65535) {
        noteSendConfigurationError(
            QStringLiteral("Modbus寄存器地址越界(地址%1，宽度%2)").arg(address).arg(words.size()));
        return false;
    }
    if (!m_connected || !m_modbus) {
        noteSendWriteFailure(QStringLiteral("Modbus写寄存器失败:设备未连接"));
        return false;
    }
    // 写请求发出前冻结轮次；回执可能晚于本轮，不能读回调时的新轮上下文。
    const vfp::domain::SendToken requestToken = currentSendToken();

    QModbusDataUnit writeUnit(QModbusDataUnit::HoldingRegisters, address, words.size());
    for (int i = 0; i < words.size(); ++i)
        writeUnit.setValue(i, words[i]);

    // 从站号唯一来源：参数表
    QModbusReply *reply = m_modbus->sendWriteRequest(
        writeUnit, getParam(QStringLiteral("slaveAddress")).toInt());
    if (reply) {
        // 回执处理抽成一份（K-2 同族修复）：原来 `isFinished()` 为真时只 deleteLater ——
        // "写完就断"使 reply 同步完成时，**错误上报与 S4 回读校验都被静默丢掉**（且仍返回 true）。
        const QPointer<QModbusClient> requestClient = m_modbus;
        const auto handleWriteReply = [this, address, value, dataType, byteOrder, requestClient,
                                       requestToken](QModbusReply *r2) {
            // 同一 reply 的 finished 可能由中止、queued 信号或测试重放再次投递。
            // 先登记再处理：首次回调内同步触发的重复 finished 也不能二次结算。
            if (m_settledWriteReplies.contains(r2))
                return;
            m_settledWriteReplies.insert(r2);
            connect(r2, &QObject::destroyed, this, [this, r2] {
                m_settledWriteReplies.remove(r2);
            });
            if (requestClient.isNull() || requestClient != m_modbus) {
                r2->deleteLater();
                return;
            }
            if (r2->error() == QModbusDevice::NoError) {
                VFP_DEBUG << "Modbus write success at address" << address;
                // S4 段③：回读比对（段①②=已发出写 + 从站回执 OK；仅选项开启时执行）
                if (getParam(QStringLiteral("writeVerify")).toBool())
                    verifyWrittenValue(address, value, dataType, byteOrder, requestToken);
            } else {
                VFP_DEBUG << "Modbus write error at address" << address << ":" << r2->errorString();
                recordSendFailure(requestToken);
                emit communicationError(
                    QStringLiteral("Modbus写寄存器失败(地址%1):%2")
                        .arg(address).arg(r2->errorString()));
            }
            r2->deleteLater();
        };
        if (reply->isFinished()) {
            handleWriteReply(reply);
        } else {
            connect(reply, &QModbusReply::finished, this,
                    [handleWriteReply, reply]() { handleWriteReply(reply); });
        }
        return true;
    }
    noteSendWriteFailure(QStringLiteral("Modbus写寄存器失败:请求未能发出(地址%1)").arg(address));
    return false;
}

void ModbusNode::verifyWrittenValue(int address, double expected, const QString &dataType,
                                    const QString &byteOrder,
                                    const vfp::domain::SendToken &token)
{
    if (!m_modbus) return;
    const int wordCount = RegisterByteOrder::wordCountForType(dataType);   // M-4：宽度判定单一来源
    QModbusDataUnit readUnit(QModbusDataUnit::HoldingRegisters, address, wordCount);
    QModbusReply *r = m_modbus->sendReadRequest(
        readUnit, getParam(QStringLiteral("slaveAddress")).toInt());
    if (!r) return;
    // 关闭/重连后旧客户端的读回回执不得清掉新连接的错误，也不得把旧失败记进当前轮。
    const QPointer<QModbusClient> requestClient = m_modbus;
    // 一份处理逻辑，同步/异步两条路径共用（K-2：同步完成且**成功**的 reply 不得被误判成"读回失败"）
    const auto handleVerifyReply = [this, address, expected, dataType, byteOrder,
                                    requestClient, token](QModbusReply *reply) {
        if (m_settledWriteReplies.contains(reply))
            return;
        m_settledWriteReplies.insert(reply);
        connect(reply, &QObject::destroyed, this, [this, reply] {
            m_settledWriteReplies.remove(reply);
        });
        if (requestClient.isNull() || requestClient != m_modbus) {
            reply->deleteLater();
            return;
        }
        if (reply->error() == QModbusDevice::NoError) {
                // 只在"确实有读失败待复位"时清 lastError（r19 复核 P3）：
        // 无差别清会把最近一次**写**失败的文本也抹掉，诊断偏乐观。
        if (!m_lastReadError.isEmpty()) {
            // 只有 lastError 仍是那条读失败文本时才清（r19 复核 P3）：
            // 否则"读失败→写失败→读成功"会把写失败的文本一起抹掉。
            if (getParam(QStringLiteral("lastError")).toString() == m_lastReadError)
                setParam(QStringLiteral("lastError"), QString());
            m_lastReadError.clear();
        }
            const QModbusDataUnit du = reply->result();
            QVector<quint16> words;
            words.reserve(du.valueCount());
            for (int i = 0; i < du.valueCount(); ++i)
                words.append(du.value(i));
            const double actual = RegisterByteOrder::parseRawToValue(
                RegisterByteOrder::assembleRegisterBytes(words, byteOrder), dataType, byteOrder);
            if (!RegisterByteOrder::valueMatches(expected, actual, dataType)) {
                recordSendFailure(token);
                emit communicationError(
                    QStringLiteral("Modbus回写校验失败(地址%1):期望%2 实读%3")
                        .arg(address).arg(expected).arg(actual));
            }
        } else {
            recordSendFailure(token);
            emit communicationError(
                QStringLiteral("Modbus回写校验读回失败(地址%1):%2")
                    .arg(address).arg(reply->errorString()));
        }
        reply->deleteLater();
    };
    if (r->isFinished()) {
        // M-3：设备恰好断开时 sendReadRequest 可能返回"已完成且带错误"的 reply。此处必须照常上报——
        // 否则回写校验恰恰在最需要报警的场景（写完就断）静默通过。
        // K-2（本轮）：但"同步完成**且成功**"的 reply 不能报失败（QModbus 现状几乎不可能，纯防御）——
        // 故与异步路径共用 handleVerifyReply：成功则照常解析比对，只有真出错才报"读回失败"。
        handleVerifyReply(r);
        return;
    }
    connect(r, &QModbusReply::finished, this, [handleVerifyReply, r]() { handleVerifyReply(r); });
}

double ModbusNode::registerCurrentValue(int address) const
{
    for (const auto &r : m_registers) {
        if (r.address == address) return r.currentValue;
    }
    return 0.0;
}

QString ModbusNode::registerDisplayValue(int address) const
{
    for (const auto &r : m_registers) {
        if (r.address == address) return r.displayValue;
    }
    return QString();
}

QJsonObject ModbusNode::toJson() const
{
    QJsonObject obj = CommunicationNodeBase::toJson();
    obj[QStringLiteral("role")] = (m_role == MODBUS_SERVER)
        ? QStringLiteral("\u670D\u52A1\u5668") : QStringLiteral("\u5BA2\u6237\u7AEF");
    // 顶层键保留（老读取方兼容），5 个真参数的值一律取自参数表（唯一来源）
    obj[QStringLiteral("autoReconnect")] = QJsonValue::fromVariant(getParam(QStringLiteral("autoReconnect")));
    obj[QStringLiteral("writeVerify")] = QJsonValue::fromVariant(getParam(QStringLiteral("writeVerify")));
    obj[QStringLiteral("reconnectInterval")] = QJsonValue::fromVariant(getParam(QStringLiteral("reconnectInterval")));
    obj[QStringLiteral("pollInterval")] = QJsonValue::fromVariant(getParam(QStringLiteral("pollInterval")));
    obj[QStringLiteral("slaveAddress")] = QJsonValue::fromVariant(getParam(QStringLiteral("slaveAddress")));

    QJsonArray regsArr;
    for (const auto &r : m_registers) {
        QJsonObject ro;
        ro[QStringLiteral("address")] = r.address;
        ro[QStringLiteral("dataType")] = r.dataType;
        ro[QStringLiteral("byteOrder")] = r.byteOrder;
        ro[QStringLiteral("accessMode")] = r.accessMode;
        ro[QStringLiteral("enabled")] = r.enabled;
        ro[QStringLiteral("description")] = r.description;
        regsArr.append(ro);
    }
    obj[QStringLiteral("registers")] = regsArr;
    return obj;
}

void ModbusNode::fromJson(const QJsonObject &json)
{
    CommunicationNodeBase::fromJson(json);
    QString role = json[QStringLiteral("role")].toString(QStringLiteral("\u5BA2\u6237\u7AEF"));
    m_role = (role == QStringLiteral("\u670D\u52A1\u5668") || role == QStringLiteral("Server"))
        ? MODBUS_SERVER : MODBUS_CLIENT;
    m_params[QStringLiteral("role")] = (m_role == MODBUS_SERVER)
        ? QStringLiteral("\u670D\u52A1\u5668") : QStringLiteral("\u5BA2\u6237\u7AEF");
    // 5 个真参数由基类从 params 恢复（唯一来源）。兼容更早方案：这些键曾只存在顶层（无 params 段）。
    // 与旧实现逐字对齐：旧代码是 `.toX(默认)` = **缺键回落该默认值**（不是"保留原值"），
    // 故这里同样用 toX(默认)；默认值与 init() 初值一致。
    // 注：走 setParam 后，越界值会按写侧下限（500ms / 10ms）钳制——这是把已文档化的下限真正执行。
    if (!json.contains(QStringLiteral("params"))) {
        setParam(QStringLiteral("autoReconnect"),
                 json.value(QStringLiteral("autoReconnect")).toBool(true));
        setParam(QStringLiteral("writeVerify"),
                 json.value(QStringLiteral("writeVerify")).toBool(false));   // S4（默认关闭）
        setParam(QStringLiteral("reconnectInterval"),
                 json.value(QStringLiteral("reconnectInterval")).toInt(3000));
        setParam(QStringLiteral("pollInterval"),
                 json.value(QStringLiteral("pollInterval")).toInt(100));
        setParam(QStringLiteral("slaveAddress"),
                 json.value(QStringLiteral("slaveAddress")).toInt(1));
    }

    m_registers.clear();
    QJsonArray regsArr = json[QStringLiteral("registers")].toArray();
    for (const auto &v : regsArr) {
        QJsonObject ro = v.toObject();
        ModbusRegisterItem r;
        r.address = ro[QStringLiteral("address")].toInt();
        r.dataType = ro[QStringLiteral("dataType")].toString(QStringLiteral("int16"));
        r.byteOrder = ro[QStringLiteral("byteOrder")].toString(QStringLiteral("ABCD"));
        r.accessMode = ro[QStringLiteral("accessMode")].toString(QStringLiteral("Read"));
        r.enabled = ro[QStringLiteral("enabled")].toBool(true);
        r.description = ro[QStringLiteral("description")].toString();
        m_registers.append(r);
    }

    // 收口说明：原先这里把 5 个成员"成套回写"进 m_params（"成员 = 唯一来源"的旧做法）；
    // 现在参数表本身就是唯一来源、写侧即入库，故整段删除。
}
