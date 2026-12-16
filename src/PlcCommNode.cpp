#include "PlcCommNode.h"
#include "ModbusNode.h"  // ModbusRegisterItem
#include "registerbyteorder.h"
#include "AppLog.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QSpinBox>
#include <QCheckBox>
#include <QSignalBlocker>
#include <QJsonObject>
#include <QDataStream>
#include <QMutexLocker>
#include <QPointer>

PlcCommNode::PlcCommNode(QObject *parent) : CommunicationNodeBase(parent)
{
    setName(QStringLiteral("PLC\u901A\u4FE1"));
    m_commType = PLC;
    m_type = OUTPUT;
}

void PlcCommNode::init()
{
    CommunicationNodeBase::init();
    m_params[QStringLiteral("plcBrand")] = QStringLiteral("Siemens");
    m_params[QStringLiteral("host")] = QStringLiteral("192.168.0.1");
    m_params[QStringLiteral("port")] = 502;
    m_params[QStringLiteral("slaveAddress")] = 1;
    m_params[QStringLiteral("autoReconnect")] = true;
    m_params[QStringLiteral("reconnectInterval")] = 3000;
    m_params[QStringLiteral("writeVerify")] = false;   // S4：回写三段确认（默认关闭）
    m_params[QStringLiteral("pollInterval")] = 100;

    // 自动重连定时器
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
        // 参数唯一来源：参数表（原先读成员，与界面线程写构成无保护竞态）
        if (!m_connected && getParam(QStringLiteral("autoReconnect")).toBool()) {
            VFP_DEBUG << "PLC auto-reconnecting...";
            openConnection();
        }
    });

    // 轮询定时器
    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &PlcCommNode::onPollTimeout);
}

bool PlcCommNode::openConnection()
{
    closeConnection();
    m_userClosed = false;            // 本次是主动建立连接，允许后续断线自动重连（S1，同 ModbusNode）
    m_everReallyConnected = false;   // 以"真正连上"为唯一判据，避免异步发起被误判为曾连接（S1）

    m_modbus = new QModbusTcpClient(this);
    if (!m_modbus) return false;

    m_modbus->setConnectionParameter(QModbusDevice::NetworkPortParameter,
                                      m_params.value(QStringLiteral("port"), 502).toInt());
    m_modbus->setConnectionParameter(QModbusDevice::NetworkAddressParameter,
                                      m_params.value(QStringLiteral("host")).toString());

    connect(m_modbus, &QModbusClient::stateChanged,
            this, &PlcCommNode::onModbusStateChanged);

    if (!m_modbus->connectDevice()) {
        m_connected = false;
        setParamDirect(QStringLiteral("connected"), false);
        emit communicationError(QStringLiteral("PLC\u8FDE\u63A5\u5931\u8D25: %1").arg(m_modbus->errorString()));
        // 自动重连（与 Unconnected 分支一致：用户主动关闭后不得"复活"，S1 nit 对齐）
        // 参数唯一来源：参数表（原先读成员）
        if (getParam(QStringLiteral("autoReconnect")).toBool() && m_reconnectTimer && !m_userClosed) {
            m_reconnectTimer->start(getParam(QStringLiteral("reconnectInterval")).toInt());
        }
        return false;
    }

    // 异步发起：真正连上由 onModbusStateChanged(ConnectedState) 置 m_connected + emit（S1）。
    // 注：原先这里把 slaveAddress 缓存进成员；收口后各使用点直接读参数表（唯一来源），故删除该缓存。
    startPolling();
    return true;
}

void PlcCommNode::closeConnection()
{
    m_userClosed = true;   // S1：抑制自动重连"复活"
    stopPolling();
    {
        QMutexLocker locker(&m_pollMutex);
        m_pendingQueue.clear();
        m_consecutiveReadTimeouts = 0;
        m_consecutiveWriteTimeouts = 0;
        m_halfOpenReconnectPending = false;
    }
    if (m_reconnectTimer) m_reconnectTimer->stop();

    // 只在"确实连过"时上报断开（S-2：判据统一为 m_everReallyConnected，同 ModbusNode；
    // connectDevice() 仅表示异步发起，不能当作"曾连接"）：重复 close / removeDevice 不得发假"断开"。
    const bool wasConnected = m_everReallyConnected;
    m_everReallyConnected = false;   // L1：立即复位"曾连上"，网络瞬断后再 close 或重复 close 均不二次上报
    // S1：必须先落"未连接"状态再 disconnectDevice()——后者会同步触发
    // onModbusStateChanged(Unconnected)，若此时 m_connected 仍为真会二次上报 connectionClosed。
    m_connected = false;
    if (m_modbus) {
        m_modbus->disconnectDevice();
        m_modbus->deleteLater();
        m_modbus = nullptr;
    }
    setParamDirect(QStringLiteral("connected"), false);   // 参数照旧写（不emit），保持界面数值真实
    if (!wasConnected)
        return;
    emit connectionClosed();
}

bool PlcCommNode::isConnected() const
{
    return m_connected;
}

void PlcCommNode::reportReadFailure(const QString &text)
{
    {
        QMutexLocker locker(&m_pollMutex);
        if (text == m_lastReadError)
            return;   // 同一故障只报一次；恢复后再犯会重新报
        m_lastReadError = text;
    }
    setParam(QStringLiteral("lastError"), text);
    emit communicationError(text);
}

void PlcCommNode::run(bool /*autoSwitch*/)
{
    // PLC 轮询数据在 onPollTimeout 中异步完成
}

void PlcCommNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类加锁 + 校验 + 随方案序列化）。
    // 两个带下限的参数把**钳制放写侧**（旧实现成员钳、参数表存原值 ⇒ 两个口径）：
    //  · reconnectInterval ≥ 500ms；pollInterval ≥ 10ms（并且改周期要立即作用于轮询定时器）。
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

QVariant PlcCommNode::getParam(const QString &name) const
{
    return CommunicationNodeBase::getParam(name);
}

void PlcCommNode::setRegisters(const QList<ModbusRegisterItem> &regs)
{
    QMutexLocker locker(&m_pollMutex);
    m_registers = regs;
    m_currentRegIdx = 0;
}

bool PlcCommNode::writeRegister(int address, double value)
{
    // 查该地址寄存器配置（dataType/byteOrder），按字节序逆变换拆成 1~2 个寄存器字后写入，
    // 保证与读路径归一化往返对称（S3）。
    QString dataType = QStringLiteral("int16");
    QString byteOrder = QStringLiteral("ABCD");
    {
        QMutexLocker locker(&m_pollMutex);
        for (const auto &r : m_registers) {
            if (r.address == address) { dataType = r.dataType; byteOrder = r.byteOrder; break; }
        }
    }
    QVector<quint16> words;
    if (!RegisterByteOrder::disassembleValueToWords(value, dataType, byteOrder, words) || words.isEmpty()) {
        noteSendConfigurationError(QStringLiteral(
            "PLC寄存器配置错误(地址%1)：数据类型/字节序不受支持或数值无法编码").arg(address));
        return false;
    }
    if (address < 0 || address + words.size() - 1 > 65535) {
        noteSendConfigurationError(
            QStringLiteral("PLC寄存器地址越界(地址%1，宽度%2)").arg(address).arg(words.size()));
        return false;
    }
    if (!m_connected || !m_modbus) {
        noteSendWriteFailure(QStringLiteral("PLC写寄存器失败:设备未连接"));
        return false;
    }
    // 写请求发出前冻结轮次：finished 可能在数秒后、甚至下一轮才到达。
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
            bool reconnectForHalfOpen = false;
            {
                QMutexLocker locker(&m_pollMutex);
                reconnectForHalfOpen = noteDirectionResultLocked(
                    r2->error() == QModbusDevice::TimeoutError,
                    m_consecutiveWriteTimeouts);
            }
            if (reconnectForHalfOpen)
                scheduleHalfOpenReconnect(requestClient, QStringLiteral("写入"));
            if (r2->error() != QModbusDevice::NoError) {
                VFP_DEBUG << "PLC write error at address" << address << ":" << r2->errorString();
                recordSendFailure(requestToken);
                emit communicationError(
                    QStringLiteral("PLC写寄存器失败(地址%1):%2")
                        .arg(address).arg(r2->errorString()));
            } else if (getParam(QStringLiteral("writeVerify")).toBool()) {
                // S4 段③：回读比对（段①②=已发出写 + 从站回执 OK；仅选项开启时执行）。
                // 回读是这笔写的后果校验，必须沿用写请求的轮次身份。
                verifyWrittenValue(address, value, dataType, byteOrder, requestToken);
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
    noteSendWriteFailure(QStringLiteral("PLC写寄存器失败:请求未能发出(地址%1)").arg(address));
    return false;
}

void PlcCommNode::verifyWrittenValue(int address, double expected, const QString &dataType,
                                     const QString &byteOrder,
                                     const vfp::domain::SendToken &token)
{
    if (!m_modbus) return;
    const int wordCount = RegisterByteOrder::wordCountForType(dataType);   // M-4：宽度判定单一来源
    QModbusDataUnit readUnit(QModbusDataUnit::HoldingRegisters, address, wordCount);
    QModbusReply *r = m_modbus->sendReadRequest(readUnit, getParam(QStringLiteral("slaveAddress")).toInt());
    if (!r) return;
    // 一份处理逻辑，同步/异步两条路径共用（K-2：同步完成且**成功**的 reply 不得被误判成"读回失败"）
    const QPointer<QModbusClient> requestClient = m_modbus;
    const auto handleVerifyReply = [this, address, expected, dataType, byteOrder, requestClient,
                                    token](QModbusReply *reply) {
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
            {
                QMutexLocker locker(&m_pollMutex);
                if (!m_lastReadError.isEmpty()) {
                    // 只有 lastError 仍是那条读失败文本时才清（r19 复核 P3）：
                    // 否则"读失败→写失败→读成功"会把写失败的文本一起抹掉。
                    if (getParam(QStringLiteral("lastError")).toString() == m_lastReadError)
                        setParam(QStringLiteral("lastError"), QString());
                    m_lastReadError.clear();
                }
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
                    QStringLiteral("PLC回写校验失败(地址%1):期望%2 实读%3")
                        .arg(address).arg(expected).arg(actual));
            }
        } else {
            recordSendFailure(token);
            emit communicationError(
                QStringLiteral("PLC回写校验读回失败(地址%1):%2")
                    .arg(address).arg(reply->errorString()));
        }
        reply->deleteLater();
    };
    if (r->isFinished()) {
        // M-3：瞬断时 reply 可能"已完成且带错误"——必须照常上报，不能静默丢弃
        // K-2（本轮）：但"同步完成**且成功**"的 reply 不能报失败（QModbus 现状几乎不可能，纯防御）
        // → 与异步路径共用 handleVerifyReply：成功则照常解析比对，只有真出错才报"读回失败"
        handleVerifyReply(r);
        return;
    }
    connect(r, &QModbusReply::finished, this, [handleVerifyReply, r]() { handleVerifyReply(r); });
}

double PlcCommNode::registerCurrentValue(int address) const
{
    QMutexLocker locker(&m_pollMutex);
    for (const auto &r : m_registers) {
        if (r.address == address) return r.currentValue;
    }
    return 0.0;
}

QString PlcCommNode::registerDisplayValue(int address) const
{
    QMutexLocker locker(&m_pollMutex);
    for (const auto &r : m_registers) {
        if (r.address == address) return r.displayValue;
    }
    return QString();
}

// ---- 轮询 ----

int PlcCommNode::syncRegistersNow()
{
    if (!m_connected || !m_modbus) return 0;
    // 与 onPollTimeout 同一派发口径：从站号取参数表、宽度按数据类型折算、
    // 请求未发出立即回滚队列条目（不留永久非空的 pendingQueue）
    const int slaveAddress = getParam(QStringLiteral("slaveAddress")).toInt();
    QMutexLocker locker(&m_pollMutex);
    int issued = 0;
    QString configError;
    for (int idx = 0; idx < m_registers.size(); ++idx) {
        const auto &reg = m_registers[idx];
        if (!reg.enabled) continue;
        if (!RegisterByteOrder::isValidDataType(reg.dataType)
            || !RegisterByteOrder::isValidByteOrder(reg.byteOrder)) {
            if (configError.isEmpty()) {
                configError = QStringLiteral(
                    "PLC寄存器配置错误(地址%1)：数据类型/字节序不受支持（%2/%3）")
                    .arg(reg.address).arg(reg.dataType, reg.byteOrder);
            }
            continue;
        }
        const int wordCount = RegisterByteOrder::wordCountForType(reg.dataType);
        if (wordCount <= 0 || reg.address < 0 || reg.address + wordCount - 1 > 65535) {
            if (configError.isEmpty()) {
                configError = QStringLiteral(
                    "PLC读地址配置错误(地址%1，宽度%2)：超出 0~65535")
                    .arg(reg.address).arg(wordCount);
            }
            continue;
        }
        PendingRead pr;
        {
            QMutexLocker locker(&m_pollMutex);
            pr.requestId = ++m_nextReadRequestId;
            pr.slaveAddr = slaveAddress;
            pr.regAddr = reg.address;
            pr.count = wordCount;
            pr.regIndex = idx;
            m_pendingQueue.append(pr);
        }
        if (!readRegister(slaveAddress, reg.address, wordCount, pr.requestId)) {
            discardPendingRead(pr.requestId);
            continue;
        }
        ++issued;
    }
    locker.unlock();
    if (!configError.isEmpty())
        reportReadFailure(configError);
    return issued;
}

void PlcCommNode::startPolling()
{
    if (!m_pollTimer) return;
    QMutexLocker locker(&m_pollMutex);
    m_currentRegIdx = 0;
    m_pollTimer->setInterval(getParam(QStringLiteral("pollInterval")).toInt());   // 参数表唯一来源
    m_pollTimer->start();
}

void PlcCommNode::stopPolling()
{
    if (m_pollTimer) m_pollTimer->stop();
}

void PlcCommNode::onPollTimeout()
{
    // P2 复核：锁只包住「查表 + 改队列 + 推进索引」，不跨 Modbus 网络 I/O 与
    // 下游回调（报失败的 emit 必须放锁外，否则同步槽回头取 m_pollMutex 会互等）。
    PendingRead pr;
    bool dispatch = false;
    int failedAddress = -1;
    QString configError;
    {
        QMutexLocker locker(&m_pollMutex);
        if (!m_connected || !m_modbus || m_registers.isEmpty()) return;
        if (!m_pendingQueue.isEmpty()) return;

        const int startIdx = m_currentRegIdx;
        for (int i = 0; i < m_registers.size(); ++i) {
            const int idx = (startIdx + i) % m_registers.size();
            const auto &reg = m_registers.at(idx);
            if (!reg.enabled) continue;

            if (!RegisterByteOrder::isValidDataType(reg.dataType)
                || !RegisterByteOrder::isValidByteOrder(reg.byteOrder)) {
                if (configError.isEmpty()) {
                    configError = QStringLiteral(
                        "PLC寄存器配置错误(地址%1)：数据类型/字节序不受支持（%2/%3）")
                        .arg(reg.address).arg(reg.dataType, reg.byteOrder);
                }
                m_currentRegIdx = (idx + 1) % m_registers.size();
                continue;
            }
            const int regCount = RegisterByteOrder::wordCountForType(reg.dataType);
            if (regCount <= 0 || reg.address < 0 || reg.address + regCount - 1 > 65535) {
                if (configError.isEmpty()) {
                    configError = QStringLiteral(
                        "PLC读地址配置错误(地址%1，宽度%2)：超出 0~65535")
                        .arg(reg.address).arg(regCount);
                }
                m_currentRegIdx = (idx + 1) % m_registers.size();
                continue;
            }
            const int slaveAddress = getParam(QStringLiteral("slaveAddress")).toInt();

            pr.requestId = ++m_nextReadRequestId;
            pr.slaveAddr = slaveAddress;
            pr.regAddr = reg.address;
            pr.count = regCount;
            pr.regIndex = idx;
            m_pendingQueue.append(pr);
            dispatch = true;
            failedAddress = reg.address;
            // 只推进一步（偶数寄存器时末尾再推进会让一半永不刷新）
            m_currentRegIdx = (idx + 1) % m_registers.size();
            break;
        }
    }
    if (!configError.isEmpty())
        reportReadFailure(configError);
    if (!dispatch)
        return;
    // 网络 I/O 与失败上报放锁外：readRegister 走 sendReadRequest（发 Modbus 请求），
    // reportReadFailure 内部会 emit communicationError（下游同步槽可能回取本锁）。
    if (!readRegister(pr.slaveAddr, pr.regAddr, pr.count, pr.requestId)) {
        discardPendingRead(pr.requestId);
        VFP_DEBUG << "PLC read dispatch failed at address" << pr.regAddr;
        reportReadFailure(QStringLiteral("PLC 读取失败(地址%1)").arg(failedAddress));
    }
}

bool PlcCommNode::readRegister(int slaveAddr, int regAddr, int count, quint64 requestId)
{
    if (!m_modbus) return false;

    QModbusDataUnit readUnit(QModbusDataUnit::HoldingRegisters, regAddr, count);
    QModbusReply *reply = m_modbus->sendReadRequest(readUnit, slaveAddr);
    if (!reply) {
        // 请求未发出（设备离线/忙）：返回失败，调用方回滚 pendingQueue 条目。
        // 否则该条目永远无人消费 → 轮询入口 !isEmpty 检查让轮询永久冻结且无报警。
        return false;
    }

    QPointer<QModbusClient> requestClient = m_modbus;
    auto handler = [this, reply, regAddr, requestClient, requestId]() {
                if (requestClient.isNull() || requestClient != m_modbus) {
                    reply->deleteLater();
                    return;
                }
                int regIndex = -1;
                bool requestKnown = false;
                bool reconnectForHalfOpen = false;
                {
                    QMutexLocker locker(&m_pollMutex);
                    for (int i = 0; i < m_pendingQueue.size(); ++i) {
                        if (m_pendingQueue[i].requestId == requestId) {
                            regIndex = m_pendingQueue[i].regIndex;
                            m_pendingQueue.removeAt(i);
                            requestKnown = true;
                            break;
                        }
                    }
                    // 关闭/重建已清空 pending 后才到的回执不属于当前请求代际：
                    // 不得消费同地址的新请求，也不得改变当前连接的超时计数。
                    if (requestKnown) {
                        reconnectForHalfOpen = noteDirectionResultLocked(
                            reply->error() == QModbusDevice::TimeoutError,
                            m_consecutiveReadTimeouts);
                    }
                }
                if (!requestKnown) {
                    reply->deleteLater();
                    return;
                }
                if (reconnectForHalfOpen)
                    scheduleHalfOpenReconnect(requestClient, QStringLiteral("读取"));
                if (reply->error() == QModbusDevice::NoError) {
                // 只在"确实有读失败待复位"时清 lastError（r19 复核 P3）：
        // 无差别清会把最近一次**写**失败的文本也抹掉，诊断偏乐观。
                    {
                        QMutexLocker locker(&m_pollMutex);
                        if (!m_lastReadError.isEmpty()) {
                            // 只有 lastError 仍是那条读失败文本时才清（r19 复核 P3）：
                            // 否则"读失败→写失败→读成功"会把写失败的文本一起抹掉。
                            if (getParam(QStringLiteral("lastError")).toString() == m_lastReadError)
                                setParam(QStringLiteral("lastError"), QString());
                            m_lastReadError.clear();
                        }
                    }
                    const QModbusDataUnit unit = reply->result();
                    const QVector<quint16> values = unit.values();

                    if (!values.isEmpty()) {
                        // 持锁期间只做查表+改字段；emit 放锁外避免下游同步回调死锁
                        int address = -1;
                        double parsed = 0.0;
                        QString display;
                        QByteArray raw;
                        QString dataType;
                        bool shouldEmitChanged = false;
                        {
                            QMutexLocker locker(&m_pollMutex);
                            if (regIndex >= 0 && regIndex < m_registers.size()) {
                                auto &reg = m_registers[regIndex];
                                // 用统一工具归一化（与写路径 disassemble 配对，往返对称，S3）
                                raw = RegisterByteOrder::assembleRegisterBytes(values, reg.byteOrder);
                                parsed = RegisterByteOrder::parseRawToValue(raw, reg.dataType, reg.byteOrder);
                                reg.currentValue = parsed;
                                reg.displayValue = QString::number(parsed, 'f',
                                    reg.dataType == QStringLiteral("float") ? 4 : 0);
                                address = reg.address;
                                display = reg.displayValue;
                                dataType = reg.dataType;
                                if (!reg.hasLastValue || raw != reg.lastRaw) {
                                    reg.lastRaw = raw;
                                    reg.hasLastValue = true;
                                    shouldEmitChanged = true;
                                }
                            }
                        }
                        if (address >= 0) {
                            emit registerCurrentValueChanged(address, parsed, display);
                            if (shouldEmitChanged)
                                emit plcRegisterChanged(m_deviceName, address, raw, dataType);
                        }
                    }
                } else {
                    VFP_DEBUG << "PLC read error at address" << regAddr << ":" << reply->errorString();
            reportReadFailure(QStringLiteral("PLC 读取失败(地址%1)").arg(regAddr));
                }
                reply->deleteLater();
    };
    if (reply->isFinished())
        handler();   // 同步完成（罕见）：必须立即消费，否则 pendingQueue 条目永久滞留
    else
        connect(reply, &QModbusReply::finished, this, handler);
    return true;
}

void PlcCommNode::discardPendingRead(quint64 requestId)
{
    QMutexLocker locker(&m_pollMutex);
    for (int i = 0; i < m_pendingQueue.size(); ++i) {
        if (m_pendingQueue[i].requestId == requestId) {
            m_pendingQueue.removeAt(i);
            return;
        }
    }
}

bool PlcCommNode::noteDirectionResultLocked(bool timedOut, int &consecutiveTimeouts)
{
    // closeConnection 可能同步中止其余 reply；这些内部回执不得解除重建守卫。
    if (m_halfOpenReconnectPending)
        return false;
    if (!timedOut) {
        consecutiveTimeouts = 0;
        return false;
    }
    if (!m_connected || !m_modbus)
        return false;

    ++consecutiveTimeouts;
    // Qt 默认 1000ms 超时并内部重试 3 次。阈值 2 表示至少两个完整请求周期无响应，
    // 避免单次丢包就拆掉仍可恢复的连接；持续黑洞则不能只依赖 TCP 自身的 keepalive。
    constexpr int kHalfOpenTimeoutThreshold = 2;
    if (consecutiveTimeouts < kHalfOpenTimeoutThreshold)
        return false;

    m_halfOpenReconnectPending = true;
    consecutiveTimeouts = 0;
    return true;
}

void PlcCommNode::scheduleHalfOpenReconnect(const QPointer<QModbusClient> &requestClient,
                                            const QString &directionText)
{
    if (!m_halfOpenReconnectPending)
        return;
    stopPolling();
    emit communicationError(QStringLiteral("PLC 连续%1超时，判定连接可能已半开，即将重建连接")
                                .arg(directionText));

    // 排队到当前 reply finished 信号栈返回后再销毁旧客户端；若期间用户关闭/重开，
    // closeConnection 会清除 pending，且句柄比较也保证旧任务不会拆毁新连接。
    QMetaObject::invokeMethod(this, [this, requestClient] {
        if (!m_halfOpenReconnectPending || m_userClosed
            || requestClient.isNull() || requestClient != m_modbus)
            return;
        // 走既有状态机：先报 connectionClosed 并停止轮询，再按 autoReconnect 决定是否重连。
        // closeConnection 会清理 pending；随后 openConnection 再显式允许本次自动重连。
        closeConnection();
        if (getParam(QStringLiteral("autoReconnect")).toBool()) {
            openConnection();
        } else {
            m_halfOpenReconnectPending = false;
        }
    }, Qt::QueuedConnection);
}

void PlcCommNode::onModbusStateChanged(int state)
{
    if (state == QModbusDevice::ConnectedState) {
        {
            QMutexLocker locker(&m_pollMutex);
            m_consecutiveReadTimeouts = 0;
            m_consecutiveWriteTimeouts = 0;
            m_halfOpenReconnectPending = false;
        }
        m_everReallyConnected = true;   // 真正连上（S1）
        if (!m_connected) {
            m_connected = true;
            setParamDirect(QStringLiteral("connected"), true);
            emit connectionOpened();
            startPolling();
        }
        if (m_reconnectTimer) m_reconnectTimer->stop();
    } else if (state == QModbusDevice::UnconnectedState) {
        {
            QMutexLocker locker(&m_pollMutex);
            m_consecutiveReadTimeouts = 0;
            m_consecutiveWriteTimeouts = 0;
            m_halfOpenReconnectPending = false;
        }
        if (m_connected) {
            m_connected = false;
            m_everReallyConnected = false;   // L1：断线即复位"曾连上"，随后主动 close 不再二次上报
            setParamDirect(QStringLiteral("connected"), false);
            emit connectionClosed();
            stopPolling();
        }
        // 自动重连：用户主动关闭（m_userClosed）后不得"复活"（S1）；其余断线才自愈。
        // 参数唯一来源：参数表（原先读成员）
        if (getParam(QStringLiteral("autoReconnect")).toBool() && m_reconnectTimer && !m_userClosed) {
            m_reconnectTimer->start(getParam(QStringLiteral("reconnectInterval")).toInt());
        }
    }
}

QJsonObject PlcCommNode::toJson() const
{
    QJsonObject obj = CommunicationNodeBase::toJson();
    obj[QStringLiteral("plcBrand")] = m_params.value(QStringLiteral("plcBrand")).toString();
    obj[QStringLiteral("host")] = m_params.value(QStringLiteral("host")).toString();
    obj[QStringLiteral("port")] = m_params.value(QStringLiteral("port")).toInt();
    // 顶层键保留（老读取方兼容），5 个真参数的值一律取自参数表（唯一来源）
    obj[QStringLiteral("slaveAddress")] = QJsonValue::fromVariant(getParam(QStringLiteral("slaveAddress")));
    obj[QStringLiteral("autoReconnect")] = QJsonValue::fromVariant(getParam(QStringLiteral("autoReconnect")));
    obj[QStringLiteral("writeVerify")] = QJsonValue::fromVariant(getParam(QStringLiteral("writeVerify")));
    obj[QStringLiteral("reconnectInterval")] = QJsonValue::fromVariant(getParam(QStringLiteral("reconnectInterval")));
    obj[QStringLiteral("pollInterval")] = QJsonValue::fromVariant(getParam(QStringLiteral("pollInterval")));

    QJsonArray regsArr;
    {
        QMutexLocker locker(&m_pollMutex);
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
    }
    obj[QStringLiteral("registers")] = regsArr;
    return obj;
}

void PlcCommNode::fromJson(const QJsonObject &json)
{
    CommunicationNodeBase::fromJson(json);
    if (json.contains(QStringLiteral("plcBrand")))
        m_params[QStringLiteral("plcBrand")] = json[QStringLiteral("plcBrand")].toString();
    if (json.contains(QStringLiteral("host")))
        m_params[QStringLiteral("host")] = json[QStringLiteral("host")].toString();
    if (json.contains(QStringLiteral("port")))
        m_params[QStringLiteral("port")] = json[QStringLiteral("port")].toInt();
    // 5 个真参数由基类从 params 恢复（唯一来源）。兼容更早方案：这些键曾只存在顶层（无 params 段）。
    // 与旧实现逐字对齐：旧代码是 `.toX(默认)` = **缺键回落该默认值**（注意：不是"保留原值"），
    // 故此处同样用 toX(默认) 取值；这些默认值与 init() 的初值一致。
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

    QList<ModbusRegisterItem> loaded;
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
        loaded.append(r);
    }
    {
        QMutexLocker locker(&m_pollMutex);
        m_registers = loaded;
        m_currentRegIdx = 0;
        m_pendingQueue.clear();
    }

    // 收口说明：原先这里把 5 个成员"成套回写"进 m_params（"成员 = 唯一来源"的旧做法）；
    // 现在参数表本身就是唯一来源、写侧即入库，故整段删除。
}

QWidget *PlcCommNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>PLC \u901A\u4FE1</b>")));

    // PLC 品牌
    layout->addWidget(new QLabel(QStringLiteral("\u54C1\u724C:")));
    auto *brandCombo = new QComboBox();
    brandCombo->setObjectName(QStringLiteral("plcBrand"));
    brandCombo->addItems({QStringLiteral("Siemens"), QStringLiteral("Mitsubishi"),
                          QStringLiteral("Omron"), QStringLiteral("Keyence"),
                          QStringLiteral("Panasonic"), QStringLiteral("\u901A\u7528")});
    brandCombo->setCurrentText(m_params.value(QStringLiteral("plcBrand")).toString());
    connect(brandCombo, &QComboBox::currentTextChanged, this, [this](const QString &b) {
        setParam(QStringLiteral("plcBrand"), b);
    });
    layout->addWidget(brandCombo);

    // IP 地址
    layout->addWidget(new QLabel(QStringLiteral("\u4E3B\u673A\u5730\u5740:")));
    auto *ipEdit = new QLineEdit();
    ipEdit->setObjectName(QStringLiteral("plcIp"));
    ipEdit->setText(m_params.value(QStringLiteral("host")).toString());
    connect(ipEdit, &QLineEdit::editingFinished, this, [this, ipEdit]() {
        setParam(QStringLiteral("host"), ipEdit->text());
    });
    layout->addWidget(ipEdit);

    // 端口
    layout->addWidget(new QLabel(QStringLiteral("\u7AEF\u53E3:")));
    auto *portSpin = new QSpinBox();
    portSpin->setObjectName(QStringLiteral("plcPort"));
    portSpin->setRange(1, 65535);
    portSpin->setValue(m_params.value(QStringLiteral("port"), 502).toInt());
    connect(portSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int p) {
        setParam(QStringLiteral("port"), p);
    });
    layout->addWidget(portSpin);

    // 从站地址
    layout->addWidget(new QLabel(QStringLiteral("\u4ECE\u7AD9\u5730\u5740:")));
    auto *slaveSpin = new QSpinBox();
    slaveSpin->setObjectName(QStringLiteral("plcSlave"));
    slaveSpin->setRange(1, 247);
    slaveSpin->setValue(m_params.value(QStringLiteral("slaveAddress"), 1).toInt());
    connect(slaveSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int v) {
        setParam(QStringLiteral("slaveAddress"), v);
    });
    layout->addWidget(slaveSpin);

    // 连接切换开关
    auto *toggleBtn = new QPushButton();
    toggleBtn->setObjectName(QStringLiteral("plcToggle"));
    toggleBtn->setCheckable(true);
    toggleBtn->setMinimumHeight(30);
    connect(toggleBtn, &QPushButton::clicked, this, [this, toggleBtn]() {
        if (m_connected) {
            closeConnection();
        } else {
            openConnection();
        }
        updateParamPanel(toggleBtn->parentWidget() ? toggleBtn->parentWidget() : nullptr);
    });
    layout->addWidget(toggleBtn);

    auto *infoLabel = new QLabel(QStringLiteral(
        "\u8BF4\u660E: PLC \u901A\u8FC7 Modbus TCP \u534F\u8BAE\u8FDE\u63A5\uFF0C\u901A\u7528\u4E8E\u652F\u6301 "
        "Modbus TCP \u7684\u5404\u54C1\u724C PLC\u3002\n"
        "\u5BC4\u5B58\u5668\u914D\u7F6E\u8BF7\u5728\u5168\u5C40\u901A\u4FE1\u7BA1\u7406\u7684\u8BBE\u5907\u914D\u7F6E\u4E2D\u5B8C\u6210\u3002"));
    infoLabel->setWordWrap(true);
    infoLabel->setStyleSheet("color: gray; font-size: 11px;");
    layout->addWidget(infoLabel);

    layout->addStretch();
    updateParamPanel(panel);
    return panel;
}

void PlcCommNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *cb = panel->findChild<QComboBox *>(QStringLiteral("plcBrand"))) {
        QSignalBlocker b(cb);
        cb->setCurrentText(m_params.value(QStringLiteral("plcBrand")).toString());
    }
    if (auto *le = panel->findChild<QLineEdit *>(QStringLiteral("plcIp"))) {
        QSignalBlocker b(le);
        le->setText(m_params.value(QStringLiteral("host")).toString());
    }
    if (auto *sp = panel->findChild<QSpinBox *>(QStringLiteral("plcPort"))) {
        QSignalBlocker b(sp);
        sp->setValue(m_params.value(QStringLiteral("port"), 502).toInt());
    }
    if (auto *sp = panel->findChild<QSpinBox *>(QStringLiteral("plcSlave"))) {
        QSignalBlocker b(sp);
        sp->setValue(m_params.value(QStringLiteral("slaveAddress"), 1).toInt());
    }
    if (auto *btn = panel->findChild<QPushButton *>(QStringLiteral("plcToggle"))) {
        btn->setChecked(m_connected);
        if (m_connected) {
            btn->setText(QStringLiteral("\u2714 \u5DF2\u8FDE\u63A5"));
            btn->setStyleSheet(
                "QPushButton { background-color: #4CAF50; color: white; border: none; "
                "border-radius: 4px; padding: 4px 12px; font-weight: bold; }");
        } else {
            btn->setText(QStringLiteral("\u25B6 \u8FDE\u63A5 PLC"));
            btn->setStyleSheet(
                "QPushButton { background-color: #f44336; color: white; border: none; "
                "border-radius: 4px; padding: 4px 12px; font-weight: bold; }"
                "QPushButton:checked { background-color: #4CAF50; }");
        }
    }
}
