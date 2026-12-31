#include "GlobalTriggerManager.h"
#include "FlowScene.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "CommunicationManager.h"
#include "ReceiveEvent.h"
#include "AppLog.h"
#include "SessionManager.h"
#include <QJsonDocument>
#include <QFile>
#include <QMutexLocker>
#include <QDebug>   // qWarning（S2 同名覆盖告警）
#include <QDateTime>

GlobalTriggerManager *GlobalTriggerManager::instance()
{
    // 静态局部变量初始化在 C++11 后线程安全，且指针常驻避免析构顺序问题
    //
    // 线程前提（座腿钉住，见 tests/flow_executor_ownership_test.cpp）：本单例的归属线程
    // = 首次创建它的线程；现状首次创建发生在界面线程构造执行器时，故触发路由与执行器
    // 析构同在界面线程——路由里「出锁后解引用执行器指针」的那一小段窗口因此不会与析构
    // 并发（析构的注销动作也要取本管理器这把锁）。若将来把首次创建挪到工作线程，
    // 该窗口即被激活：路由在别的线程解引用一个正被析构的执行器。
    static GlobalTriggerManager *inst = new GlobalTriggerManager();
    return inst;
}

QString GlobalTriggerManager::configWriteRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改全局触发配置（需要工程师或以上角色）");
    return QString();
}

GlobalTriggerManager::GlobalTriggerManager(QObject *parent)
    : QObject(parent)
{
    // 全局转发连线（CM dataReceived → 本管理器 onDataReceived）在此建立**一次**。
    // 此前它被塞进 FlowExecutor 构造的 static 局部，导致"只要没人建过执行器"链路就不存在——
    // 单跑触发用例 / 载入方案后无执行器的触发路径整条失效（假阴性 + 负向断言恒真=假阳性）。
    // GTM 是单例、构造只发生一次，故此处连接天然恰好一次；UniqueConnection 防重。
    QObject::connect(CommunicationManager::instance(), &CommunicationManager::dataReceived,
                    this, &GlobalTriggerManager::onDataReceived, Qt::UniqueConnection);
    reloadSchemeSwitchConfig();
}

GlobalTriggerManager::~GlobalTriggerManager()
{
}

// ---- String Triggers ----

bool GlobalTriggerManager::setStringTrigger(const QString &triggerChar, const QString &flowName)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "String trigger write refused by write gate or role:" << triggerChar;
        return false;
    }
    if (triggerChar.isEmpty() || flowName.isEmpty()) return false;

    // AH8m：持锁 emit 会让新增的 UI 同步槽回锁同一把非递归 QMutex 自死锁。
    QString addedId;
    {
    QMutexLocker locker(&m_mutex);

    // 前缀歧义闸：匹配侧（onDataReceived）的语义是「全串等值或前缀命中、首个匹配赢」。
    // 两条触发源互为前缀时，赢谁取决于散列序——同一输入今天起这条流程、明天起那条，
    // 而且配置面板上看不出有任何不对。这种配置在进门处拒收，非冲突集零行为变化；
    // 同键重设（覆盖旧流程）从这条闸旁路走，不误伤。
    for (auto it = m_stringTriggers.constBegin(); it != m_stringTriggers.constEnd(); ++it) {
        const QString &other = it.key();
        if (other == triggerChar) continue;
        if (other.startsWith(triggerChar) || triggerChar.startsWith(other)) {
            VFP_DEBUG << "String trigger rejected for prefix ambiguity:"
                      << triggerChar << "collides with" << other;
            return false;
        }
    }

    TriggerEntry entry;
    entry.id = QStringLiteral("str_") + QString::number(m_nextId++);
    entry.type = STRING_TRIGGER;
    entry.triggerSource = triggerChar;
    entry.flowName = flowName;
    entry.enabled = true;

    // Remove previous trigger for same char
    if (m_stringTriggers.contains(triggerChar)) {
        QString oldId = m_stringTriggers[triggerChar].id;
        m_allTriggers.remove(oldId);
    }

    m_stringTriggers[triggerChar] = entry;
    m_allTriggers[entry.id] = entry;
    addedId = entry.id;
    }
    if (!addedId.isEmpty()) emit triggerAdded(addedId);
    return true;
}

bool GlobalTriggerManager::removeStringTrigger(const QString &triggerChar)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "String trigger remove refused by write gate or role:" << triggerChar;
        return false;
    }
    if (triggerChar.isEmpty()) return false;

    QString removedId;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_stringTriggers.contains(triggerChar)) return false;
        removedId = m_stringTriggers[triggerChar].id;
        m_allTriggers.remove(removedId);
        m_stringTriggers.remove(triggerChar);
    }
    emit triggerRemoved(removedId);   // AH8m：锁外 emit
    return true;
}

QString GlobalTriggerManager::flowForStringTrigger(const QString &triggerChar) const
{
    QMutexLocker locker(&m_mutex);
    return m_stringTriggers.value(triggerChar).flowName;
}

// ---- Event Triggers ----

bool GlobalTriggerManager::setEventTrigger(const QString &eventId, const QString &flowName)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "Event trigger write refused by write gate or role:" << eventId;
        return false;
    }
    if (eventId.isEmpty() || flowName.isEmpty()) return false;

    QString addedId;
    {
    QMutexLocker locker(&m_mutex);

    TriggerEntry entry;
    entry.id = QStringLiteral("evt_") + QString::number(m_nextId++);
    entry.type = EVENT_TRIGGER;
    entry.triggerSource = eventId;
    entry.flowName = flowName;
    entry.enabled = true;

    if (m_eventTriggers.contains(eventId)) {
        QString oldId = m_eventTriggers[eventId].id;
        m_allTriggers.remove(oldId);
    }

    m_eventTriggers[eventId] = entry;
    m_allTriggers[entry.id] = entry;
    addedId = entry.id;
    }
    if (!addedId.isEmpty()) emit triggerAdded(addedId);   // AH8m：锁外 emit
    return true;
}

bool GlobalTriggerManager::removeEventTrigger(const QString &eventId)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "Event trigger remove refused by write gate or role:" << eventId;
        return false;
    }
    if (eventId.isEmpty()) return false;

    QString removedId;
    {
        QMutexLocker locker(&m_mutex);
        if (!m_eventTriggers.contains(eventId)) return false;
        removedId = m_eventTriggers[eventId].id;
        m_allTriggers.remove(removedId);
        m_eventTriggers.remove(eventId);
    }
    emit triggerRemoved(removedId);   // AH8m：锁外 emit
    return true;
}

void GlobalTriggerManager::renameEventTrigger(const QString &oldEventId, const QString &newEventId)
{
    if (!configWriteRefusalReason().isEmpty()) {
        VFP_DEBUG << "Event trigger rename refused by write gate or role:" << oldEventId;
        return;
    }
    if (oldEventId.isEmpty() || newEventId.isEmpty() || oldEventId == newEventId) return;

    QMutexLocker locker(&m_mutex);
    auto it = m_eventTriggers.find(oldEventId);
    if (it == m_eventTriggers.end()) return;
    TriggerEntry entry = it.value();
    m_eventTriggers.erase(it);
    entry.triggerSource = newEventId;
    // 目标名上可能已有另一条事件触发（例如源事件被删后重名）：覆盖前必须把被覆盖
    // 条目的 id 从 m_allTriggers 撤下，否则保存/重载后两条同源项互相覆盖、目标翻转。
    if (auto occupied = m_eventTriggers.find(newEventId); occupied != m_eventTriggers.end())
        m_allTriggers.remove(occupied.value().id);
    m_eventTriggers[newEventId] = entry;
    m_allTriggers[entry.id] = entry;
}

QString GlobalTriggerManager::flowForEventTrigger(const QString &eventId) const
{
    QMutexLocker locker(&m_mutex);
    return m_eventTriggers.value(eventId).flowName;
}

// ---- Trigger Execution ----

// S9 外部触发语义（本条为定稿口径）：
//   忙（运行/暂停）时**不再丢弃**，改为在 FlowExecutor 内有界排队补跑（最多 3 轮）；
//   超出上限才丢——丢"最旧"一笔（保留最新件、避免越跑越落后），并累计 droppedExternalRounds + 打警告。
//   不做"合并"（N 次触发只跑 1 轮）：检测场景下那等于静默少检 N-1 件，比晚检更糟。
//   触发计数移到"确认会被执行"之后（排队也算），既不虚报也不漏报。

GlobalTriggerManager::TriggerRejection GlobalTriggerManager::lastTriggerRejection() const
{
    QMutexLocker locker(&m_mutex);
    return m_lastTriggerRejection;
}

void GlobalTriggerManager::recordTriggerRejection(const QString &flowName,
                                                  const QString &triggerSource,
                                                  const QString &reason,
                                                  quint64 triggerId)
{
    // 触发号在受理前已分配（PLC 已发出该笔触发），被拒也占号；把触发号附在原因与
    // 拒绝记录里，现场对账可直接核对跳号，不必从日志反推。
    const QString detail = triggerId > 0
        ? QStringLiteral("%1（触发号 %2）").arg(reason).arg(triggerId)
        : reason;
    {
        QMutexLocker locker(&m_mutex);
        m_lastTriggerRejection = {flowName, triggerSource, detail,
                                  QDateTime::currentMSecsSinceEpoch(), triggerId};
    }
    VFP_RUNTIME_INFO.noquote()
        << QStringLiteral("外部触发未受理：%1 → %2，原因：%3")
               .arg(triggerSource, flowName, detail);
    emit triggerRejected(flowName, triggerSource, detail);
}

quint64 GlobalTriggerManager::nextTriggerSequence()
{
    QMutexLocker locker(&m_mutex);
    return ++m_triggerSequence;
}

quint64 GlobalTriggerManager::triggerSequence() const
{
    QMutexLocker locker(&m_mutex);
    return m_triggerSequence;
}

void GlobalTriggerManager::onDataReceived(const QString &deviceName, const QByteArray &data)
{
    QString text = QString::fromUtf8(data).trimmed();

    // 手册 5.2.1 数据上传：未启用时设备数据不上传软件——字符串触发（含方案自动切换）
    // 不受理；同页明示「无论该参数是否启用，不影响接收事件」，故下方事件解析段照常执行。
    const bool uploadEnabled =
        CommunicationManager::instance()->isDataUploadEnabled(deviceName);

    // 1. 字符串触发：锁内定位首个匹配并拷贝必要信息，锁外再受理/计数，避免长任务持锁
    bool matched = false;
    QString flowName;
    QString matchedSource;
    QString matchedId;
    QString matchedKey;
    FlowExecutor *executor = nullptr;
    // P3c：令牌强引用副本——锁内取出、出锁后持它调用（路由期间本体不会被收尾）。
    std::shared_ptr<FlowExecutorToken> routeToken;

    if (uploadEnabled) {
        // WS-07：方案自动切换优先于流程字符串触发（同一字符串命中切换表即切换方案，不再触发流程）
        SchemeSwitchTable::Entry switchEntry;
        bool switchMatched = false;
        {
            QMutexLocker locker(&m_mutex);
            if (const SchemeSwitchTable::Entry *entry =
                    SchemeSwitchTable::findByCommString(m_schemeSwitch, text)) {
                switchEntry = *entry;
                switchMatched = true;
            }
        }
        if (switchMatched) {
            VFP_DEBUG << "Scheme switch requested by comm string:" << switchEntry.commString
                      << "->" << switchEntry.path;
            emit schemeSwitchRequested(switchEntry.commString, switchEntry.path,
                                       switchEntry.passwordProtected);
            return;
        }
        QMutexLocker locker(&m_mutex);
        for (auto it = m_stringTriggers.constBegin(); it != m_stringTriggers.constEnd(); ++it) {
            const TriggerEntry &entry = it.value();
            if (!entry.enabled) continue;

            if (text == entry.triggerSource || text.startsWith(entry.triggerSource)) {
                matched = true;
                flowName = entry.flowName;
                matchedSource = entry.triggerSource;
                matchedId = entry.id;
                matchedKey = it.key();
                routeToken = tokenForFlowLocked(flowName);
                executor = routeToken ? routeToken->executor() : nullptr;
                break; // First match wins
            }
        }
    }

    if (matched) {
        // S9：仅"超界丢弃"时不发 triggerFired；硬触发模式/无执行器仍按原语义"匹配即通知"
        bool accepted = true;
        if (executor && !executor->canTriggerFromExternal()) {
            VFP_DEBUG << "Flow is in hardware-trigger mode, external trigger ignored:" << flowName;
        } else if (!executor) {
            VFP_DEBUG << "String trigger matched but executor missing:" << matchedSource
                      << "→" << flowName;
        } else {
            // 忙则有界排队补跑；超界才丢（丢最旧）并计数。
            // 使用本次调用的拒绝原因，避免并发触发覆盖执行器中的“最近原因”。
            QString rejectionReason;
            const quint64 triggerId = nextTriggerSequence();
            accepted = executor->requestExternalRound(triggerId, &rejectionReason);
            if (accepted) {
                QMutexLocker locker(&m_mutex);
                // 计数口径：排队也算"会被执行"（不虚报、不漏报）。
                // N-3：必须 find 判存在——匹配与计数之间该触发可能已被注销（载入工程/删流程），
                // 用 operator[] 会插入 count=1、flowName 为空的幽灵项（统计多一条且永不触发）。
                auto allIt = m_allTriggers.find(matchedId);
                if (allIt != m_allTriggers.end())
                    allIt->triggerCount++;
                auto strIt = m_stringTriggers.find(matchedKey);
                if (strIt != m_stringTriggers.end())
                    strIt->triggerCount++;
            } else {
                // 保留不计数/不发 triggerFired 的既有口径，只把具体拒绝原因送到诊断面。
                const QString reason = rejectionReason;
                recordTriggerRejection(flowName, matchedSource,
                    reason.isEmpty() ? QStringLiteral("执行器未受理外部触发") : reason,
                    triggerId);
            }
        }
        if (accepted) {
            VFP_DEBUG << "String trigger matched:" << matchedSource << "→ flow:" << flowName
                      << "待补跑:" << (executor ? executor->pendingExternalRounds() : 0);
            emit triggerFired(flowName, matchedSource);
        }
        return;
    }

    // 2. Route to receive events for further parsing
    CommunicationManager *cm = CommunicationManager::instance();
    for (const QString &evId : cm->receiveEventIds()) {
        ReceiveEvent *ev = cm->receiveEvent(evId);
        if (!ev || !ev->enabled()) continue;
        // 必须按设备过滤：A 设备的数据不得触发绑定在 B 设备上的接收事件
        // （历史缺陷：deviceName 被 Q_UNUSED 忽略，任何设备的一帧数据都会跑遍全部
        // 接收事件；现场表现为"另一个设备的数据把无关流程拉起来"——安全事故级）
        if (ev->deviceName() != deviceName) continue;

        QList<QVariant> fields;
        if (ev->parse(data, fields)) {
            // 解析成功即视为该事件发生，交给事件触发路径。
            // 此前这里什么都不做（注释写着"Will be handled via onEventTriggered"，但没有
            // 任何地方调用它）⇒ 事件触发整条链是断的：配了"接收事件触发"也不会有流程被启动。
            //
            // 说明：ReceiveEvent 内部同时会 emit eventGenerated（供外部监听），这里**故意**
            // 直连 onEventTriggered 而不依赖该信号——避免将来有人用同一事件做"测试解析"时
            // 意外触发流程（一次数据到达只应触发一次）。
            onEventTriggered(ev->eventId(), fields);
        }
    }
}

void GlobalTriggerManager::onEventTriggered(const QString &eventId, const QList<QVariant> &fields)
{
    Q_UNUSED(fields)

    // 锁内定位匹配的事件触发并累加计数，锁外执行流程
    bool matched = false;
    QString flowName;
    QString matchedEventId;
    QString matchedId;
    QString matchedKey;
    FlowExecutor *executor = nullptr;
    // P3c：令牌强引用副本（同 onDataReceived：出锁后调用，副本保证本体存活）。
    std::shared_ptr<FlowExecutorToken> routeToken;

    {
        QMutexLocker locker(&m_mutex);
        for (auto it = m_eventTriggers.constBegin(); it != m_eventTriggers.constEnd(); ++it) {
            const TriggerEntry &entry = it.value();
            if (!entry.enabled) continue;

            if (entry.triggerSource == eventId) {
                matched = true;
                flowName = entry.flowName;
                matchedEventId = eventId;
                routeToken = tokenForFlowLocked(flowName);
                executor = routeToken ? routeToken->executor() : nullptr;
                matchedId = entry.id;
                matchedKey = it.key();
                break; // First match wins
            }
        }
    }

    if (matched) {
        // S9：仅"超界丢弃"时不发 triggerFired；硬触发模式/无执行器仍按原语义"匹配即通知"
        bool accepted = true;
        if (executor && !executor->canTriggerFromExternal()) {
            VFP_DEBUG << "Flow is in hardware-trigger mode, event trigger ignored:" << flowName;
        } else if (!executor) {
            VFP_DEBUG << "Event trigger matched but executor missing:" << matchedEventId
                      << "→" << flowName;
        } else {
            // 忙则有界排队补跑；超界才丢（丢最旧）并计数。
            // 使用本次调用的拒绝原因，避免并发触发覆盖执行器中的“最近原因”。
            QString rejectionReason;
            const quint64 triggerId = nextTriggerSequence();
            accepted = executor->requestExternalRound(triggerId, &rejectionReason);
            if (accepted) {
                QMutexLocker locker(&m_mutex);
                // 计数口径：排队也算"会被执行"（不虚报、不漏报）。
                // N-3：find 判存在，避免注销竞态插入幽灵统计项（同字符串触发）。
                auto allIt = m_allTriggers.find(matchedId);
                if (allIt != m_allTriggers.end())
                    allIt->triggerCount++;
                auto evIt = m_eventTriggers.find(matchedKey);
                if (evIt != m_eventTriggers.end())
                    evIt->triggerCount++;
            } else {
                // 与字符串触发共用同一拒绝记录结构，避免两类触发原因口径漂移。
                const QString reason = rejectionReason;
                recordTriggerRejection(flowName, matchedEventId,
                    reason.isEmpty() ? QStringLiteral("执行器未受理外部触发") : reason,
                    triggerId);
            }
        }
        if (accepted) {
            VFP_DEBUG << "Event trigger matched:" << matchedEventId << "→ flow:" << flowName
                      << "待补跑:" << (executor ? executor->pendingExternalRounds() : 0);
            emit triggerFired(flowName, matchedEventId);
        }
    }
}

// ---- 方案自动切换（WS-07）----

void GlobalTriggerManager::setSchemeSwitchConfig(const SchemeSwitchTable::Config &cfg)
{
    QMutexLocker locker(&m_mutex);
    m_schemeSwitch = cfg;
}

void GlobalTriggerManager::reloadSchemeSwitchConfig()
{
    const SchemeSwitchTable::Config cfg = SchemeSwitchTable::loadConfig();
    QMutexLocker locker(&m_mutex);
    m_schemeSwitch = cfg;
}

SchemeSwitchTable::Config GlobalTriggerManager::schemeSwitchConfig() const
{
    QMutexLocker locker(&m_mutex);
    return m_schemeSwitch;
}

// ---- Query ----

QList<GlobalTriggerManager::TriggerEntry> GlobalTriggerManager::allTriggers() const
{
    QMutexLocker locker(&m_mutex);
    return m_allTriggers.values();
}

GlobalTriggerManager::TriggerEntry GlobalTriggerManager::triggerEntry(const QString &id) const
{
    QMutexLocker locker(&m_mutex);
    return m_allTriggers.value(id);
}

// ---- Flow Registration ----

void GlobalTriggerManager::registerFlow(const QString &name, FlowScene *scene,
                                       const std::shared_ptr<FlowExecutorToken> &token)
{
    if (!token) {
        return;   // 无令牌即无取用面：登记进去也只是一条永不路由的条目
    }
    bool existed = false;
    {
        QMutexLocker locker(&m_mutex);
        existed = m_flowBindings.contains(name);
        FlowBinding fb;
        fb.scene = scene;
        fb.executor = token->executor();   // 身份键：只做比对（unregisterExecutor）
        fb.token = token;                  // 取用面：弱引用，不延长本体寿命
        m_flowBindings[name] = fb;
    }
    if (existed) {
        // S2：同名覆盖意味着触发路由可能被重定向到新流程（旧流程绑定被砸）。告警而非静默吞掉。
        qWarning() << "GlobalTriggerManager: 流程名已存在，覆盖旧绑定（触发路由可能重定向）:" << name;
        emit flowNameCollision(name);
    }
}

QStringList GlobalTriggerManager::registeredFlowNames() const
{
    QMutexLocker locker(&m_mutex);
    return m_flowBindings.keys();
}

QString GlobalTriggerManager::allocFlowName() const
{
    QMutexLocker locker(&m_mutex);
    // 扫描当前已注册绑定，返回首个空闲的"流程 N"。新建流程据此命名，避免删除流程后
    // 用 size() 复用序号导致同名覆盖仍存流程的触发路由（L2 存量）。
    int n = 1;
    QString candidate;
    do {
        candidate = QStringLiteral("流程 %1").arg(n++);
    } while (m_flowBindings.contains(candidate));
    return candidate;
}

void GlobalTriggerManager::unregisterFlow(const QString &name)
{
    QMutexLocker locker(&m_mutex);
    m_flowBindings.remove(name);
}

void GlobalTriggerManager::unregisterExecutor(FlowExecutor *executor)
{
    if (!executor)
        return;
    QMutexLocker locker(&m_mutex);
    // 按执行器身份注销：仅移除确实绑定到该执行器的条目。晚到的析构（deleteLater / 复用）
    // 若此时同名流程已被新方案注册，旧执行器身份不匹配 → 跳过，绝不误删新注册。
    for (auto it = m_flowBindings.begin(); it != m_flowBindings.end();) {
        if (it.value().executor == executor)
            it = m_flowBindings.erase(it);
        else
            ++it;
    }
}

FlowExecutor *GlobalTriggerManager::executorForFlow(const QString &name) const
{
    const std::shared_ptr<FlowExecutorToken> token = tokenForFlow(name);
    return token ? token->executor() : nullptr;
}

std::shared_ptr<FlowExecutorToken> GlobalTriggerManager::tokenForFlow(const QString &name) const
{
    QMutexLocker locker(&m_mutex);
    return tokenForFlowLocked(name);
}

std::shared_ptr<FlowExecutorToken> GlobalTriggerManager::tokenForFlowLocked(const QString &name) const
{
    // 弱引用过期 ⇒ 本体已被收尾（P3c：绑定不延长寿命）⇒ 路由拿不到目标，安全空转
    return m_flowBindings.value(name).token.lock();
}

// ---- Serialization ----

QJsonObject GlobalTriggerManager::toJson() const
{
    QMutexLocker locker(&m_mutex);

    QJsonObject root;
    QJsonArray arr;

    for (auto it = m_allTriggers.constBegin(); it != m_allTriggers.constEnd(); ++it) {
        const TriggerEntry &e = it.value();
        QJsonObject obj;
        obj[QStringLiteral("id")] = e.id;
        obj[QStringLiteral("type")] = static_cast<int>(e.type);
        obj[QStringLiteral("triggerSource")] = e.triggerSource;
        obj[QStringLiteral("flowName")] = e.flowName;
        obj[QStringLiteral("enabled")] = e.enabled;
        obj[QStringLiteral("triggerCount")] = e.triggerCount;
        arr.append(obj);
    }
    root[QStringLiteral("triggers")] = arr;
    return root;
}

void GlobalTriggerManager::fromJson(const QJsonObject &json, QStringList *rejected)
{
    QMutexLocker locker(&m_mutex);

    m_allTriggers.clear();
    m_stringTriggers.clear();
    m_eventTriggers.clear();

    QJsonArray arr = json[QStringLiteral("triggers")].toArray();
    int orderedIndex = 0;
    for (const auto &v : arr) {
        QJsonObject obj = v.toObject();
        TriggerEntry e;
        e.id = obj[QStringLiteral("id")].toString();
        e.type = static_cast<TriggerType>(obj[QStringLiteral("type")].toInt());
        e.triggerSource = obj[QStringLiteral("triggerSource")].toString();
        e.flowName = obj[QStringLiteral("flowName")].toString();
        e.enabled = obj[QStringLiteral("enabled")].toBool(true);
        e.triggerCount = obj[QStringLiteral("triggerCount")].toInt();
        ++orderedIndex;

        if (e.id.isEmpty()) {
            e.id = QStringLiteral("trg_") + QString::number(m_nextId++);
        } else {
            // Extract numeric ID for nextId tracking
            int num = e.id.mid(4).toInt();
            if (num >= m_nextId) m_nextId = num + 1;
        }

        if (e.type == STRING_TRIGGER) {
            // 加载面走与配置面（setStringTrigger 的前缀歧义闸，U-154）同一枚门。
            // 空串源是万用前缀——startsWith("") 对任何输入都成立，等于给这枚流程挂上
            // 「来任何数据都起」的线；旧账直接进表，此格当场拒收。
            if (e.triggerSource.isEmpty()) {
                if (rejected) {
                    rejected->append(QStringLiteral("%1 字符串触发源为空（空串前缀匹配任何输入）未装")
                                         .arg(orderedIndex));
                }
                continue;
            }
            // 互为前缀的两源命中谁由散列序定——批量输入按序逐条对表，冲突者整条不进
            // （连同 id 从 allTriggers 撤下），拒因留痕，静默少装的现场对应物是
            // 「方案打开后触发表短了一截」（同 U-27 标定条的痕迹形状）。
            bool collide = false;
            for (auto pit = m_stringTriggers.constBegin(); pit != m_stringTriggers.constEnd(); ++pit) {
                const QString &installed = pit.key();
                if (installed == e.triggerSource) {
                    // 同源覆盖照旧语义（换流程），旧表项携 id 一并撤下，不留幽灵条目
                    m_allTriggers.remove(pit.value().id);
                    m_stringTriggers.erase(pit);
                    break;
                }
                if (installed.startsWith(e.triggerSource) || e.triggerSource.startsWith(installed)) {
                    collide = true;
                    if (rejected) {
                        rejected->append(QStringLiteral("%1 触发源「%2」与已装源「%3」互为前缀未装")
                                             .arg(orderedIndex).arg(e.triggerSource, installed));
                    }
                    break;
                }
            }
            if (collide)
                continue;
            m_stringTriggers[e.triggerSource] = e;
        } else {
            // 同源覆盖与字符串分支同口径：旧表项携 id 一并撤下，不留幽灵条目
            if (auto occupied = m_eventTriggers.find(e.triggerSource); occupied != m_eventTriggers.end())
                m_allTriggers.remove(occupied.value().id);
            m_eventTriggers[e.triggerSource] = e;
        }
        m_allTriggers[e.id] = e;
    }
}
