#pragma once

#include <QObject>
#include <QMap>
#include <QString>
#include <QList>
#include <QVariant>
#include <QJsonObject>
#include <QJsonArray>
#include <QMutex>
#include <QStringList>
#include <memory>

#include "SchemeSwitchTable.h"

class FlowScene;
class FlowExecutor;
class FlowExecutorToken;

/// 全局触发管理器 — 将外部触发信号映射到流程执行
/// 注意：onDataReceived / onEventTriggered 由通信线程同步调用，而 set*/remove*/fromJson
/// 由界面线程调用，二者共享的多张表须加锁保护。
class GlobalTriggerManager : public QObject
{
    Q_OBJECT
public:
    static GlobalTriggerManager *instance();

    /// 全局触发配置写操作拒绝原因（OP-083）：写闸优先，其次已登录非 Engineer；
    /// 空串 = 放行。fromJson 载入路径不受此闸限制。
    static QString configWriteRefusalReason();

    /// 触发类型
    enum TriggerType {
        STRING_TRIGGER,   /// 字符串触发：匹配接收到的字符串
        EVENT_TRIGGER     /// 事件触发：匹配接收事件ID
    };

    struct TriggerEntry {
        QString id;
        TriggerType type;
        QString triggerSource; /// 触发源：触发字符 / 事件ID
        QString flowName;      /// 目标流程名
        bool enabled = true;
        int triggerCount = 0;
    };

    // ---- 字符串触发 ----
    bool setStringTrigger(const QString &triggerChar, const QString &flowName);
    bool removeStringTrigger(const QString &triggerChar);
    QString flowForStringTrigger(const QString &triggerChar) const;

    // ---- 事件触发 ----
    bool setEventTrigger(const QString &eventId, const QString &flowName);
    bool removeEventTrigger(const QString &eventId);
    QString flowForEventTrigger(const QString &eventId) const;
    /// 接收事件被重命名时跟随映射（条目 id 与目标流程不变，仅触发源换名）；无映射则无操作。
    void renameEventTrigger(const QString &oldEventId, const QString &newEventId);

    struct TriggerRejection {
        QString flowName;
        QString triggerSource;
        QString reason;
        qint64 timestampMs = 0;
        /// 已分配的 GTM 单调触发号（>0 时为对账用；0 表示未提供）。
        quint64 triggerId = 0;
    };
    /// 最近一次执行器拒绝的只读副本（字符串/事件两类共用）；仅诊断，不持久化。
    TriggerRejection lastTriggerRejection() const;

    // ---- 触发执行 ----
    /// 通信数据到达时调用：依次尝试匹配字符串触发和接收事件触发
    void onDataReceived(const QString &deviceName, const QByteArray &data);

    /// 接收事件触发（由 ReceiveEvent 的系统调用）
    void onEventTriggered(const QString &eventId, const QList<QVariant> &fields);

    // ---- 查询 ----
    QList<TriggerEntry> allTriggers() const;
    TriggerEntry triggerEntry(const QString &id) const;

    // ---- 流程注册 ----
    /// 注册流程绑定（P3c 期：绑定改持令牌）。绑定只持令牌的**弱**引用：路由取用时先 lock，
    /// 拿到强引用副本再调方法（调用期间本体不会被收）——绑定因此**不延长**本体寿命，
    /// 界面侧放掉最后一个强令牌即收尾，绑定随之失联（绝不指向已死本体）。
    void registerFlow(const QString &name, FlowScene *scene,
                      const std::shared_ptr<FlowExecutorToken> &token);
    void unregisterFlow(const QString &name);
    /// 分配一个全局唯一的"流程 N"名称（扫描当前已注册绑定，返回首个空闲序号）。
    /// 用于新建流程命名，避免删除流程后 size() 复用导致同名覆盖仍存流程的触发路由（L2 存量）。
    QString allocFlowName() const;
    /// 按执行器身份注销：仅当当前绑定确实指向该执行器时才移除，避免迟到析构（deleteLater /
    /// 复用）误删新方案同名流程的注册（"载入后触发静默失效"复活路径）。
    void unregisterExecutor(FlowExecutor *executor);
    /// 经令牌借出本体（令牌已收 ⇒ 返回空）。
    FlowExecutor *executorForFlow(const QString &name) const;
    /// 取令牌（触发路由用：出锁后持它调用，见 onDataReceived/onEventTriggered）。
    std::shared_ptr<FlowExecutorToken> tokenForFlow(const QString &name) const;

    // ---- 方案自动切换（WS-07）----
    /// 更新方案自动切换表（界面保存后调用；线程安全）。
    void setSchemeSwitchConfig(const SchemeSwitchTable::Config &cfg);
    /// 从本机配置重新读取方案自动切换表（构造与测试用）。
    void reloadSchemeSwitchConfig();
    SchemeSwitchTable::Config schemeSwitchConfig() const;

    // ---- 序列化 ----
    QJsonObject toJson() const;
    /// 加载面与配置面同一枚前缀歧义闸（U-154）：空串源（万用前缀）与互为前缀的字符串条目
    /// 整条不进，逐条拒因走 rejected 留痕给调用方（同 CalibrationManager 的对账形状）；
    /// 同源覆盖照旧语义（换流程、旧表项携 id 一并撤下）。事件触发不走前缀匹配，不经此闸。
    void fromJson(const QJsonObject &json, QStringList *rejected = nullptr);

    /// 当前已注册流程名列表（供对话框枚举真实流程名，避免按页签序号猜名，S5）。
    QStringList registeredFlowNames() const;
    /// OP-041/GTM：最近一次匹配触发分配的单调触发号（从 1 开始；每次匹配到触发事件 +1，
    /// 含被执行器拒绝的触发——PLC 已发出该笔触发，计数仍对齐；未匹配的数据/事件不消耗）。
    quint64 triggerSequence() const;
    /// 分配下一个单调触发号（m_mutex 保护；供匹配触发与硬触发轮首共用，保证 PLC 计数对齐）。
    quint64 nextTriggerSequence();

signals:
    void triggerFired(const QString &flowName, const QString &triggerSource);
    /// 仅在执行器明确不受理时发出；不改变既有 triggerFired/计数口径。
    void triggerRejected(const QString &flowName, const QString &triggerSource,
                         const QString &reason);
    void triggerAdded(const QString &id);
    void triggerRemoved(const QString &id);
    /// 流程名同名覆盖时告警（S2）：说明触发路由可能被重定向到新流程。
    void flowNameCollision(const QString &name);
    /// WS-07：收到命中方案自动切换表的通信字符串（由界面线程执行事务式加载）。
    void schemeSwitchRequested(const QString &commString, const QString &path,
                               const QString &passwordProtected);

private:
    GlobalTriggerManager(QObject *parent = nullptr);
    ~GlobalTriggerManager() override;
    GlobalTriggerManager(const GlobalTriggerManager &) = delete;
    GlobalTriggerManager &operator=(const GlobalTriggerManager &) = delete;

    /// 调用者必须已持有 m_mutex（供 onDataReceived/onEventTriggered 在持锁并发起查找时复用，避免嵌套加锁）
    std::shared_ptr<FlowExecutorToken> tokenForFlowLocked(const QString &name) const;
    void recordTriggerRejection(const QString &flowName, const QString &triggerSource,
                                const QString &reason, quint64 triggerId = 0);

    int m_nextId = 1;
    quint64 m_triggerSequence = 0;   ///< 单调触发号（m_mutex 保护）
    QMap<QString, TriggerEntry> m_stringTriggers;
    QMap<QString, TriggerEntry> m_eventTriggers;
    QMap<QString, TriggerEntry> m_allTriggers;
    SchemeSwitchTable::Config m_schemeSwitch;   ///< WS-07：方案自动切换表（m_mutex 保护）

    // 流程名 → {场景, 身份键, 令牌}
    struct FlowBinding {
        FlowScene *scene = nullptr;
        /// 身份键：只做**比对**，不解引用、不借出（unregisterExecutor 的配对判据）。
        FlowExecutor *executor = nullptr;
        /// 取用面：触发路由经它借本体（弱引用 ⇒ 绑定不延长本体寿命）。
        std::weak_ptr<FlowExecutorToken> token;
    };
    QMap<QString, FlowBinding> m_flowBindings;

    TriggerRejection m_lastTriggerRejection;
    /// 保护 m_nextId、触发表与最近拒绝记录的并发读写。
    mutable QMutex m_mutex;
};