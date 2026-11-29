#include "SendEvent.h"
#include "CommunicationManager.h"
#include "CommunicationNodeBase.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QDataStream>
#include <QIODevice>
#include <QRegularExpression>
#include <QVariantMap>
#include <cmath>
#include <limits>

namespace {
template<typename Integer>
bool writeCheckedInteger(QDataStream &stream, const QVariant &value)
{
    // 先检查原始数值，避免整数字段静默截断小数或发生有符号/无符号回绕。
    bool rangeOk = false;
    const double original = value.toDouble(&rangeOk);
    const auto minimum = (std::numeric_limits<Integer>::min)();
    const auto maximum = (std::numeric_limits<Integer>::max)();
    if (!rangeOk || !std::isfinite(original) || std::trunc(original) != original
        || original < minimum || original > maximum)
        return false;
    bool numberOk = false;
    const qint64 number = value.toLongLong(&numberOk);
    if (!numberOk || number < minimum || number > maximum)
        return false;
    stream << static_cast<Integer>(number);
    return true;
}
}

// ==================== SendEvent Base ====================

SendEvent::SendEvent(const QString &id, const QString &deviceName,
                     SendType type, QObject *parent)
    : QObject(parent), m_eventId(id), m_deviceName(deviceName), m_sendType(type)
{
}

QJsonObject SendEvent::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("id")] = m_eventId;
    obj[QStringLiteral("deviceName")] = m_deviceName;
    obj[QStringLiteral("type")] = static_cast<int>(m_sendType);
    obj[QStringLiteral("enabled")] = m_enabled;
    obj[QStringLiteral("flowName")] = m_flowName;
    return obj;
}

void SendEvent::fromJson(const QJsonObject &json)
{
    m_eventId = json[QStringLiteral("id")].toString();
    m_deviceName = json[QStringLiteral("deviceName")].toString();
    m_sendType = static_cast<SendType>(json[QStringLiteral("type")].toInt());
    m_enabled = json[QStringLiteral("enabled")].toBool(true);
    m_flowName = json[QStringLiteral("flowName")].toString();
}

// ==================== TextDirectSendEvent ====================

TextDirectSendEvent::TextDirectSendEvent(const QString &id, const QString &deviceName,
                                           QObject *parent)
    : SendEvent(id, deviceName, TEXT_DIRECT, parent)
{
}

bool TextDirectSendEvent::send(const QVariant &data, const std::shared_ptr<FlowRunContext> &flow)
{
    if (!m_enabled) return false;

    QString text;
    if (data.typeId() == QMetaType::QVariantMap) {
        // 多字段命名占位符：{模块号.参数名} / {global.变量名}（与流程"变量引用"同语法）。
        // 每轮结束时由 MainWindow 注入本轮结果，模板如 "{1.结果},{global.计数}".
        const QVariantMap map = data.toMap();
        // S1 复核：必须单次扫描拼接。原来收集 pairs 后在 out 上逐条 replace，
        // 若前一条插入值恰好长得像后一条占位符，就会被二次替换（变量值含 {...} 时）。
        QString out;
        int last = 0;
        const QRegularExpression re(QStringLiteral("\\{([^{}]+)\\}"));
        auto it = re.globalMatch(m_template);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            const QString key = m.captured(1);
            if (!map.contains(key))
                continue;
            out += m_template.mid(last, m.capturedStart() - last);
            out += map.value(key).toString();
            last = m.capturedEnd();
        }
        out += m_template.mid(last);
        text = out;
    } else if (data.typeId() == QMetaType::QString) {
        text = data.toString();
    } else {
        text = m_template;
        if (!data.isNull()) {
            text.replace(QStringLiteral("{}"), data.toString());
        }
    }

    text += m_suffix;

    // 真正发送：此前这里只 emit 了一个无人接收的 sendCompleted（注释写着
    // "We emit a signal that CommunicationManager connects to"，但没有任何接收者），
    // 且全仓库无人调用 send() ⇒ 配好的"发送事件"永远不会把数据发出去。
    auto *cm = CommunicationManager::instance();
    const bool ok = cm->sendData(m_deviceName, text.toUtf8(), flow);
    if (!ok) {
        qWarning() << QStringLiteral("TextDirectSendEvent: 发送未入队（请检查设备连接、发送支持与队列容量）：")
                   << m_eventId << m_deviceName;
    }
    emit sendCompleted(m_eventId, ok);
    return ok;
}

QJsonObject TextDirectSendEvent::toJson() const
{
    QJsonObject obj = SendEvent::toJson();
    obj[QStringLiteral("template")] = m_template;
    obj[QStringLiteral("suffix")] = m_suffix;
    return obj;
}

void TextDirectSendEvent::fromJson(const QJsonObject &json)
{
    SendEvent::fromJson(json);
    m_template = json[QStringLiteral("template")].toString();
    m_suffix = json[QStringLiteral("suffix")].toString(QStringLiteral("\n"));
}

// ==================== BytePackSendEvent ====================

BytePackSendEvent::BytePackSendEvent(const QString &id, const QString &deviceName,
                                       QObject *parent)
    : SendEvent(id, deviceName, BYTE_PACK, parent)
{
}

void BytePackSendEvent::addField(const BytePackField &field)
{
    m_fields.append(field);
}

void BytePackSendEvent::clearFields()
{
    m_fields.clear();
}

bool BytePackSendEvent::resolveFieldLayout(const BytePackField &field, qsizetype currentSize,
                                          qsizetype &position, qsizetype &width)
{
    int natural = 0;
    if (field.dataType == QStringLiteral("byte")) natural = 1;
    else if (field.dataType == QStringLiteral("int16") || field.dataType == QStringLiteral("uint16")) natural = 2;
    else if (field.dataType == QStringLiteral("int32") || field.dataType == QStringLiteral("uint32")
             || field.dataType == QStringLiteral("float")) natural = 4;
    else return false;

    if (field.length < 0 || currentSize < 0 || currentSize > CommunicationNodeBase::kMaxSendBytes)
        return false;
    const qsizetype candidateWidth = field.length > 0 ? field.length : natural;
    const qsizetype candidatePosition = field.absoluteOffset ? field.offset : currentSize;
    if (candidatePosition < 0 || candidatePosition > CommunicationNodeBase::kMaxSendBytes
        || candidateWidth > CommunicationNodeBase::kMaxSendBytes - candidatePosition)
        return false; // 先减后比较，禁止偏移与长度求和溢出；长度 0 使用真实类型宽度
    position = candidatePosition;
    width = candidateWidth;
    return true;
}

bool BytePackSendEvent::encodeFieldValue(const QString &dataType, const QVariant &value, QByteArray &encoded)
{
    encoded.clear();
    if (!value.isValid() || value.isNull()) return false;
    QDataStream stream(&encoded, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    bool numberOk = false;
    if (dataType == QStringLiteral("int16")) {
        numberOk = writeCheckedInteger<qint16>(stream, value);
    } else if (dataType == QStringLiteral("uint16")) {
        numberOk = writeCheckedInteger<quint16>(stream, value);
    } else if (dataType == QStringLiteral("int32")) {
        numberOk = writeCheckedInteger<qint32>(stream, value);
    } else if (dataType == QStringLiteral("uint32")) {
        numberOk = writeCheckedInteger<quint32>(stream, value);
    } else if (dataType == QStringLiteral("float")) {
        const float number = static_cast<float>(value.toDouble(&numberOk));
        numberOk = numberOk && std::isfinite(number);
        if (numberOk) stream << number;
    } else if (dataType == QStringLiteral("byte")) {
        numberOk = writeCheckedInteger<quint8>(stream, value);
    }
    if (!numberOk) encoded.clear();
    return numberOk;
}

QByteArray BytePackSendEvent::packData(const QVariant &source) const
{
    QByteArray result;
    const bool mapSource = source.typeId() == QMetaType::QVariantMap;
    const QVariantMap values = mapSource ? source.toMap() : QVariantMap();
    // R3 复核：offset/length 会写进 JSON、UI 也可编辑，但原 packData 完全没读它们，
    // 只按字段顺序追加 ⇒ 界面配置的报文布局与实际上线报文不符。现按偏移落位：
    // 默认宽度按类型（byte=1 / int16=2 / int32,float=4），length 可覆盖；
    // 比自然宽度宽则高位补零，窄则保留低位（小端）；未覆盖的偏移补零。
    for (const auto &field : m_fields) {
        QVariant value = field.fixedValue;
        if (!value.isValid()) {
            if (!field.sourceKey.isEmpty()) {
                const auto it = values.constFind(field.sourceKey);
                if (!mapSource || it == values.cend()) return {};
                value = it.value();
            } else {
                if (mapSource) return {}; // 自动上报必须显式选择变量，不能静默发送零值
                value = source;           // 兼容历史 send(标量)
            }
        }
        if (!value.isValid() || value.isNull()) return {};
        qsizetype pos = 0;
        qsizetype width = 0;
        if (!resolveFieldLayout(field, result.size(), pos, width)) return {};
        QByteArray encoded;
        if (!encodeFieldValue(field.dataType, value, encoded)) return {};
        encoded.resize(width, '\0');
        if (result.size() < pos + width)
            result.resize(pos + width, '\0');
        result.replace(pos, width, encoded);
    }
    return result;
}

bool BytePackSendEvent::send(const QVariant &data, const std::shared_ptr<FlowRunContext> &flow)
{
    if (!m_enabled) return false;

    QByteArray packed = packData(data);
    if (packed.isEmpty()) {
        CommunicationNodeBase::recordSendFailure(flow.get());
        qWarning() << "BytePackSendEvent: invalid field layout/value; a round payload requires sourceKey" << m_eventId;
        emit sendCompleted(m_eventId, false);
        return false;
    }

    // 同 TextDirectSendEvent：此前只 emit 信号，数据从未真正发出
    auto *cm = CommunicationManager::instance();
    const bool ok = cm->sendData(m_deviceName, packed, flow);
    if (!ok) {
        qWarning() << QStringLiteral("BytePackSendEvent: 发送未入队（请检查设备连接、发送支持与队列容量）：")
                   << m_eventId << m_deviceName;
    }
    emit sendCompleted(m_eventId, ok);
    return ok;
}

QJsonObject BytePackSendEvent::toJson() const
{
    QJsonObject obj = SendEvent::toJson();
    QJsonArray fieldsArr;
    for (const auto &f : m_fields) {
        QJsonObject fObj;
        fObj[QStringLiteral("offset")] = f.offset;
        fObj[QStringLiteral("absoluteOffset")] = f.absoluteOffset;
        fObj[QStringLiteral("length")] = f.length;
        fObj[QStringLiteral("dataType")] = f.dataType;
        fObj[QStringLiteral("sourceKey")] = f.sourceKey;
        if (f.fixedValue.isValid()) {
            fObj[QStringLiteral("fixedValue")] = QJsonValue::fromVariant(f.fixedValue);
        }
        fieldsArr.append(fObj);
    }
    obj[QStringLiteral("fields")] = fieldsArr;
    return obj;
}

void BytePackSendEvent::fromJson(const QJsonObject &json)
{
    SendEvent::fromJson(json);
    m_fields.clear();
    QJsonArray fieldsArr = json[QStringLiteral("fields")].toArray();
    for (const auto &v : fieldsArr) {
        const QJsonObject fObj = v.toObject(); // const 读取不插入缺失键，兼容无 offset 的顺序字段
        BytePackField f;
        f.offset = fObj[QStringLiteral("offset")].toInt();
        f.absoluteOffset = fObj[QStringLiteral("absoluteOffset")].toBool(fObj.contains(QStringLiteral("offset")));
        f.length = fObj[QStringLiteral("length")].toInt(2);
        f.dataType = fObj[QStringLiteral("dataType")].toString(QStringLiteral("int16"));
        f.sourceKey = fObj[QStringLiteral("sourceKey")].toString();
        if (fObj.contains(QStringLiteral("fixedValue"))) {
            f.fixedValue = fObj[QStringLiteral("fixedValue")].toVariant();
        }
        m_fields.append(f);
    }
}
