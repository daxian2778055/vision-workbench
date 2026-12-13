#pragma once

#include <QObject>
#include <QString>
#include <QByteArray>
#include <QList>
#include <QVariant>
#include <QJsonObject>
#include <memory>
#include "RoundResult.h"

class FlowRunContext;

/// 发送事件基类 — 将数据格式化为指定协议并发送到外部设备
class SendEvent : public QObject
{
    Q_OBJECT
public:
    enum SendType {
        TEXT_DIRECT,     /// 文本-直接输出：直接发送字符串
        BYTE_PACK        /// 字节组包：组装二进制数据包发送
    };

    explicit SendEvent(const QString &id, const QString &deviceName,
                       SendType type, QObject *parent = nullptr);
    virtual ~SendEvent() = default;

    QString eventId() const { return m_eventId; }
    QString deviceName() const { return m_deviceName; }
    /// 重命名入口（仅 CommunicationManager::rename* 调用；跨线程读取面与 setEnabled 同款既有口径）
    void setEventId(const QString &id) { m_eventId = id; }
    void setDeviceName(const QString &name) { m_deviceName = name; }
    SendType sendType() const { return m_sendType; }
    bool enabled() const { return m_enabled; }
    void setEnabled(bool e) { m_enabled = e; }
    /// 空值兼容旧方案：任意流程；非空只在该流程轮末自动触发。
    QString flowName() const { return m_flowName; }
    void setFlowName(const QString &name) { m_flowName = name; }

    /// true 仅表示已入队，不代表本地写入完成，更不代表对端 ACK。
    virtual bool send(const QVariant &data, const std::shared_ptr<FlowRunContext> &flow = {},
                      const vfp::domain::SendToken &token = {}) = 0;

    virtual QJsonObject toJson() const;
    virtual void fromJson(const QJsonObject &json);

signals:
    /// 历史信号名保留：success 仅指入队结果，不是异步写入或协议回执。
    void sendCompleted(const QString &eventId, bool success);

protected:
    QString m_eventId;
    QString m_deviceName;
    SendType m_sendType;
    bool m_enabled = true;
    QString m_flowName;
};

/// 文本-直接输出
class TextDirectSendEvent : public SendEvent
{
    Q_OBJECT
public:
    explicit TextDirectSendEvent(const QString &id, const QString &deviceName,
                                 QObject *parent = nullptr);

    void setTemplate(const QString &tmpl) { m_template = tmpl; }
    QString templateText() const { return m_template; }
    void setSuffix(const QString &suffix) { m_suffix = suffix; }
    QString suffix() const { return m_suffix; }

    bool send(const QVariant &data, const std::shared_ptr<FlowRunContext> &flow = {},
              const vfp::domain::SendToken &token = {}) override;

    QJsonObject toJson() const override;
    void fromJson(const QJsonObject &json) override;

private:
    QString m_template;
    QString m_suffix = QStringLiteral("\n");
};

/// 字节组包发送
struct BytePackField {
    int offset = 0;
    int length = 2;
    QString dataType = QStringLiteral("int16");
    QVariant fixedValue;
    /// true 按 offset 绝对定位，false 顺序追加；UI 与 JSON 均保留此模式。
    /// 程序化 addField（历史调用）缺省仍顺序追加，旧 JSON 有 offset 时按绝对定位。
    bool absoluteOffset = false;
    /// 无固定值时从轮末 QVariantMap 按此键取值（如 7.result / global.count）。
    /// 空键仅兼容 send(标量)，不得把整张结果表隐式转换成 0。
    QString sourceKey;
};

class BytePackSendEvent : public SendEvent
{
    Q_OBJECT
public:
    explicit BytePackSendEvent(const QString &id, const QString &deviceName,
                               QObject *parent = nullptr);

    void addField(const BytePackField &field);
    void clearFields();
    QList<BytePackField> fields() const { return m_fields; }

    bool send(const QVariant &data, const std::shared_ptr<FlowRunContext> &flow = {},
              const vfp::domain::SendToken &token = {}) override;

    QJsonObject toJson() const override;
    void fromJson(const QJsonObject &json) override;

    /// 按字段 offset/length 布局后的原始字节（公开便于 UI 预览与行为测试）
    QByteArray packData(const QVariant &source) const;

    /// 编辑器与组包器共用：按当前报文长度解析字段位置/宽度，不分配报文内存。
    static bool resolveFieldLayout(const BytePackField &field, qsizetype currentSize,
                                   qsizetype &position, qsizetype &width);
    /// 按类型校验并编码自然宽度数值；失败清空 encoded，编辑器可用于校验固定值。
    static bool encodeFieldValue(const QString &dataType, const QVariant &value, QByteArray &encoded);

private:
    QList<BytePackField> m_fields;
};
