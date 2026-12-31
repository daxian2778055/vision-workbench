#pragma once

#include <QObject>
#include <QString>
#include <QList>
#include "FeatureIndex.h"
#include <QDateTime>
#include <QMutex>
#include <QSqlDatabase>

#include <atomic>

#include "InspectionRecord.h"   // 瘦头文件：不让 QtSql 依赖扩散到执行器侧

class QThread;
class QSqlQuery;

// 读侧判定的返回类型：把「今天做不出这条判定」保留成第三种可能。
// 为什么不能是 bool：false 同时说得出「出厂口令已改掉」与「用户表读不到」，
// 而这两个方向一个该放开写操作闸、一个该把它钉死。空表同理，既能说「还没有账户」
// 又能说「读不到账户」，后一次判定若走首装分支就是凭空建一个 Admin 并当场登录进去。
enum class AdminPasswordState { InUse, Retired, Unreadable };
enum class AccountSurface { HasAccounts, NoneYet, Unreadable };

/// \u62A5\u8B66\u8BB0\u5F55
struct AlarmRecord {
    int id = 0;
    QString module;
    QString level;   // "Info", "Warning", "Error"
    QString message;
    QDateTime timestamp;
};

/// \u7528\u6237\u8BB0\u5F55
struct UserRecord {
    int id = 0;
    QString name;
    QString role;     // "Admin", "Operator", "Engineer"
    QDateTime createdAt;
};

/// \u64CD\u4F5C\u65E5\u5FD7\u8BB0\u5F55
struct OperationLogRecord {
    int id = 0;
    QString user;
    QString action;
    QString detail;
    QDateTime timestamp;
};

/// SQLite \u6570\u636E\u5E93\u5355\u4F8B\uFF0C\u7528\u4E8E\u62A5\u8B66\u3001\u68C0\u6D4B\u7ED3\u679C\u3001\u7528\u6237\u7BA1\u7406\u548C\u64CD\u4F5C\u65E5\u5FD7\u7684\u6301\u4E45\u5316
class AppDatabase : public QObject
{
    Q_OBJECT
public:

    /// 测试用（2026-10-30 r19 P1-2）：写事务是否正持有全局写锁。
    /// 并发腿据此断言读者写者真并发，而不是靠时序采样。
    static bool writeLockHeldForTest();
    static AppDatabase *instance();

    /// \u521D\u59CB\u5316\u6570\u636E\u5E93\uFF08\u521B\u5EFA/\u6253\u5F00\uFF09
    bool initialize(const QString &dbPath = QString());

    // ---- \u62A5\u8B66\u8BB0\u5F55 ----
    int addAlarm(const QString &module, const QString &level, const QString &message);
    /// WS-19：批量写报警（整批同一事务）；后台写队列合并多轮报警后调用。
    bool addAlarms(const QList<AlarmRecord> &alarms);
    QList<AlarmRecord> queryAlarms(const QDateTime &from, const QDateTime &to,
                                   int limit = 500) const;
    /// 清空报警历史的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString clearAlarmsRefusalReason();
    /// 清空全部报警记录（P8：报警历史"清空"必须真删库，否则重开又全部回来）
    bool clearAlarms();

    // ---- \u68C0\u6D4B\u7ED3\u679C ----
    /// 单条写入兼容入口：runId 为空/roundId=0 时写 NULL，不伪造轮次。
    /// 带轮次的生产路径应使用 InspectionRecord 批量重载，与同轮节点/汇总统一提交。
    bool saveInspectionResult(const QString &flowName, const QString &nodeName,
                              bool passed, const QString &value,
                              const QString &runId = QString(), quint64 roundId = 0,
                              const QString &recordId = QString());
    /// 批量写入检测结果：整批在**同一个事务**内提交。
    /// 为什么需要它：SQLite 每次自动提交都是一次真实的写事务（WAL 下要写帧、可能触发检查点），
    /// 而连续模式下一轮里每个节点都会写一条记录（40 节点 = 40 次提交/轮），这是主要的固定开销；
    /// 同一轮的结果本就是一次逻辑写入，合并成一个事务既省开销，语义也更合理。
    /// 空列表直接返回 true（不产生任何事务）。
    /// 带非空 recordId 的在线记录若与已有 ID 冲突，整批失败；重放请使用
    /// replayInspectionJsonl 的幂等写入路径，避免把重试误当新执行。
    bool saveInspectionResults(const QList<InspectionRecord> &records);
    QList<InspectionRecord> queryResults(const QDateTime &from, const QDateTime &to,
                                         int limit = 500, const QString &flowNameFilter = QString()) const;
    /// 按 runId + roundId 精确取回节点记录与整轮汇总，二者必须同时匹配；
    /// limit<=0 表示不限制。新记录的 runId 是运行会话 UUID，roundId 为 run 内序号；
    /// 旧历史行可能使用 flowName#sequence 文本，本查询不校验格式、不重写历史身份。
    /// flowName 仅用于显示/过滤；projectId/flowId 尚未持久化，不能据此替代工程级追溯。
    QList<InspectionRecord> queryRoundResults(const QString &runId, quint64 roundId,
                                              int limit = 1000) const;

    /// OP-022：重放 FlowExecutor 写库失败时的 JSONL 兜底文件。
    /// 逐行 parseInspectionReplayLine 校验（与写侧共用身份口径），拒绝的行计数返回，
    /// 不静默跳过；通过的行按 recordId 幂等写入，重复记录不计入 imported。
    /// 返回 false 表示存在文件读取或数据库写入失败；个别坏行只计入 rejected，
    /// 不中断其余行。firstError 保存首条可读原因，调用方仍应检查 imported/rejected。
    bool replayInspectionJsonl(const QString &filePath, int *imported, int *rejected,
                               QString *firstError = nullptr);
    /// 只取某轮前 limit 条及该轮总行数，供 UI 有界展示；limit 必须 >0。
    bool queryRoundResultsPage(const QString &runId, quint64 roundId, int limit,
                               QList<InspectionRecord> *rows, int *total) const;

    // ---- \u7528\u6237\u7BA1\u7406 ----
    bool addUser(const QString &name, const QString &password, const QString &role);
    /// 校验口令。readFailed 非空时告知道调用方「这次判定没能做出来」：
    /// 库读不到与「用户名或口令错」是两件事，前者不得显示成后者——原实现只有 false 一种结果，
    /// 于是一次 database is locked 报成「密码错误」，还被当作失败登录写进操作日志。
    bool authenticateUser(const QString &name, const QString &password,
                          bool *readFailed = nullptr) const;
    QList<UserRecord> queryUsers() const;

    /// 特征库（2026-10-27）：图库索引的持久化出入口，与其它表同一把锁/同一套线程连接。
    /// 特征库写入/删除/清空的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString featureSampleWriteRefusalReason();
    bool saveFeatureSample(const FeatureSample &sample);
    QList<FeatureSample> loadFeatureSamples(const QString &detector) const;
    /// 不带图像 BLOB 的元数据查询（检索/按名查找用，2026-10-27 P3-4）
    QList<FeatureSample> loadFeatureSamplesMeta(const QString &detector) const;
    /// 按名取单行（含图像）：参照匹配用（2026-10-27 P3-4）
    FeatureSample loadFeatureSampleByName(const QString &name) const;
    bool deleteFeatureSample(int id);
    bool clearFeatureSamples();

    /// 账户面三态：有账户 / 确实一个都没有 / 今天读不出来。登录页据此决定走
    /// 「首次使用初始化管理员」还是走认证。为什么不能就地用 queryUsers().isEmpty()：
    /// 读失败交回来的同样是空表，而那条分支的动作是创建一个 Admin 并直接给它 Admin 会话。
    AccountSurface accountSurface() const;
    bool removeUser(const QString &name);

    /// 覆盖指定用户的口令（加盐迭代哈希后写回）。
    /// 返回 false：数据库写入失败**或该用户不存在**（影响 0 行）——调用方必须把失败显示出来。
    /// privileged=true 仅供已通过出厂口令鉴权的 FactoryPasswordGuard 退役流程使用
    bool changeUserPassword(const QString &name, const QString &newPassword,
                            bool privileged = false);

    /// 出厂默认口令判定：InUse = admin 账户的哈希仍能匹配口令 "admin"；
    /// Retired = 已改掉、或读通了而根本没有 admin 账户；Unreadable = 这条判定今天做不出来。
    /// 口令字面量只出现在这一处，避免各处调用 authenticateUser("admin","admin")。
    /// 为什么原来是 bool：false 既说「已改掉」也说「读不到」，而调用方拿到 false 就把写操作闸放开
    /// ——这道闸存在的唯一目的就是拦住出厂口令，被一次读失败解开等于没有这道闸。
    AdminPasswordState adminPasswordState() const;

    // ---- \u64CD\u4F5C\u65E5\u5FD7 ----
    /// 写操作审计；返回 false = 审计落库失败（调用方应通过错误通道留痕）
    bool logOperation(const QString &user, const QString &action, const QString &detail);
    /// userFilter 非空时下推到 SQL（避免 LIMIT 后再过滤漏行）
    QList<OperationLogRecord> queryOperationLogs(const QDateTime &from, const QDateTime &to,
                                                  int limit = 500,
                                                  const QString &userFilter = QString()) const;

    /// 获取数据库路径的线程安全副本。initialize() 可能在工作线程存活期间重开/切库，
    /// 调用方不得把返回值与随后的 threadDatabase() 内部路径读取假定为同一快照。
    QString databasePath() const;

    /// 最近一次数据库失败的诊断文本（初始化 / 建表 / 写入与读取失败时写入；成功路径不清空，
    /// 因为「上一轮写失败」正是下一轮排查要看的现场信息）。
    /// 为什么需要它：写侧原先只看 exec() 的返回值，prepare() 的返回值一处都没查。
    /// 本轮撤闸自证实测到的形态：把 prepare 的检查撤掉后，同一条批量写在 exec() 报出的是
    /// driver=Parameter count mismatch（一条没准备好的语句有 0 个占位符，却配了 4 个绑定值），
    /// 真因（no such table / 连接没打开）整个被这句冒名顶替——现场只能对着它猜。
    /// 本串把「操作名 + 阶段 + 连接名 + 是否已打开 + 库路径 + 驱动原文」拼在一起，
    /// 调用方拿到 false 之后必须把它显示出来（判红原因、状态栏、日志），不能只当布尔用。
    /// 口径：串里记的是**主失败**（调用方据以返回 false 的那一步）；回滚/收尾这类二次动作
    /// 的失败只进调试日志，不覆盖它，否则现场看到的原因是副作用而不是丢数据的那一步。
    /// 可依赖的契约：写库函数凡返回 false、读侧凡 prepare 或 exec 失败，本串都已先写好
    /// ——调用方直接显示即可，不必判空。
    /// 读族的 exec 那一半此前是断的：六处里只有 queryUsers 接了 exec 留痕，另五处仍是
    /// `if (!q.exec()) return ...;`，于是「空表」与「上一笔写失败留下的旧原因」能一起到界面。
    QString lastDatabaseError() const;

    /// \u6E05\u7406\u8FC7\u671F\u6570\u636E\uFF1A\u5220\u9664\u6309\u65E5\u671F\u8FC7\u4E8E\u4FDD\u7559\u5929\u6570\u7684\u62A5\u8B66/\u68C0\u6D4C\u7ED3\u679C/\u64CD\u4F5C\u65E5\u5FD7\u8BB0\u5F55
    /// \u9ED8\u8BA4\u4FDD\u7559 30 \u5929\uFF0C\u8FD4\u56DE\u88AB\u5220\u9664\u7684\u8BB0\u5F55\u603B\u6570\u3002\u53EF\u5728\u8FDE\u7EED\u8FD0\u884C\u4E0B\u5B9A\u671F\u8C03\u7528\u4EE5\u63A7\u5236\u6570\u636E\u5E93\u589E\u957F\u3002
    /// complete 非空时写回本次清理是否全部成功（任一表 DELETE 或 VACUUM 失败为 false，原因见 lastDatabaseError）。
    int purgeOldRecords(int retainDays = 30, bool *complete = nullptr);

// ---- 密码哈希 ----
    /// 生成加盐迭代哈希（格式："<saltHex>:<hashHex>"），用于新增用户 / 默认账户 / 登录迁移
    static QString createPasswordHash(const QString &password);
    /// 校验密码：兼容"<salt>:<hash>"新格式与旧版无盐 SHA-256 格式
    static bool verifyPassword(const QString &password, const QString &stored);

private:
    AppDatabase(QObject *parent = nullptr);
    ~AppDatabase();
    AppDatabase(const AppDatabase &) = delete;
    AppDatabase &operator=(const AppDatabase &) = delete;

    /// 建表。**调用方必须已持有 s_dbMutex**：本函数自己不取锁，今天唯一的调用方是
    /// initialize()（它持锁）。函数体内有 7 处 noteFailure 与 1 处 prepareWrite，
    /// 全都按这个前提写。这条前提原来只写在 noteFailure / prepareWrite 的注释上，
    /// 这两个中间节点自己是空档——下一个从无锁路径调它们的人不会收到任何信号。
    bool createTables();

    /// 返回当前线程可用的数据库连接。
    /// QSqlDatabase 具有线程亲和性：一个连接只能在创建它的线程使用，
    /// 跨线程复用会报 "requested database does not belong to the calling thread"
    /// 并可能直接崩溃。检测流程在工作线程写库，因此必须按线程取连接。
    /// **调用方必须已持有 s_dbMutex**：本函数自己不取锁，体内 2 处 noteFailure 按这个前提写。
    /// 今天的不变式靠调用方纪律维持：initialize() 持锁、11 个读/写方法各自持锁。
    /// 与 createTables() 同一条：这两个中间节点的契约原来没人写。
    QSqlDatabase threadDatabase() const;

    /// 拼一条失败诊断：操作名 / 阶段 / 连接名 / 是否已打开 / 库路径 / 驱动原文。
    /// const 且写 mutable 成员：写侧既有 const 方法（authenticateUser 的旧版哈希迁移）。
    QString failureText(const QString &op, const QString &stage,
                        const QSqlDatabase &db, const QString &driverReason) const;

    /// 记录一次数据库失败到 m_lastDatabaseError，并同步写调试日志。
    /// **调用方必须已持有 s_dbMutex**（本函数不加锁：QMutex 不可重入，加锁即自锁）。
    /// stage 默认 "exec"（多数站点就是执行失败）；open / transaction / commit / rollback 另传。
    void noteFailure(const QString &op, const QSqlDatabase &db,
                     const QString &driverReason,
                     const QString &stage = QStringLiteral("exec")) const;

    /// 带失败记录的 prepare()。返回值必须查：prepare 失败一旦放过，后面的 exec()
    /// 会拿 0 个占位符去配 N 个绑定值，报出的是与真因无关的 "Parameter count mismatch"。
    /// **调用方必须已持有 s_dbMutex。**
    bool prepareWrite(QSqlQuery &q, const QSqlDatabase &db,
                      const QString &sql, const QString &op) const;

    /// 读侧同一个 prepare 判据，另起一个名字只为让调用点读得懂。读失败不改返回值
    /// （空表 / 登录失败），但必须留痕：lastDatabaseError() 的头注释明写"成功路径不清空"，
    /// 所以读侧一旦无声，queryResults 返回空表时调用方去问 lastDatabaseError()，
    /// 读到的是上一笔写失败留下的旧串——把上一轮的错当成这次的错显示给现场。
    /// 实现就是 prepareWrite：判据只有一份，不会出现"修了一处忘了另一处"。
    /// **调用方必须已持有 s_dbMutex。**
    bool prepareRead(QSqlQuery &q, const QSqlDatabase &db,
                     const QString &sql, const QString &op) const;

    /// 读侧同一个 exec 判据：失败先留痕再交回 false，返回值语义不变（空表 / 登录失败）。
    /// 抽成一处的理由与 prepareRead 同一条：判据只有一份，不会出现「修了一处忘了另一处」。
    /// **调用方必须已持有 s_dbMutex。**
    bool execRead(QSqlQuery &q, const QSqlDatabase &db, const QString &op) const;

    /// 批量写入的唯一事务实现。idempotentReplay=true 时仅忽略 record_id 唯一冲突，
    /// inserted（若非空）返回 SQLite 实际插入行数；普通在线写入不允许重复 record_id。
    bool writeInspectionBatch(const QList<InspectionRecord> &records, bool idempotentReplay,
                              const QString &op, int *inserted);

    mutable QString m_lastDatabaseError;   ///< 最近一次失败诊断（由 s_dbMutex 保护的调用方写）
    /// initialize() 成功的硬门槛：失败后所有写/读路径必须拒绝，不能"日志报失败但照常落库"。
    std::atomic<bool> m_initialized{false};
    /// 保护 m_dbPath 与 m_ownerThread 的跨线程快照。该锁只短暂持有，
    /// 不得在其下执行 SQL、打开连接或调用 noteFailure（锁序：写锁/连接锁 → 路径锁）。
    mutable QMutex m_pathMutex;
    QString m_dbPath;
    QSqlDatabase m_db;          ///< 初始化线程复用的主连接；重初始化与获取由 s_connMutex 保护
    QThread *m_ownerThread = nullptr;
};
