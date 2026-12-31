#include "AppDatabase.h"
#include <atomic>
#include "AppLog.h"
#include "SchemeCrypto.h"
#include "SessionManager.h"
#include <QSqlQuery>
#include <QSqlError>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QMutexLocker>
#include <QStringList>
#include <QThread>

// 2026-10-30 r19 P1-2：全局一把锁拆三份 ——
//   s_connMutex：只保护「按线程取连接」的 Qt 连接注册表（短，threadDatabase 内部用）；
//   s_writeMutex：串行化写事务（落库/建表/清理/改账号）；
//   读接口**两把都不拿**：各自用本线程连接，WAL 下读者与写者本就可并发。
// 动机：原先 25 处一把 s_writeMutex，GUI 大查询（每 60 秒 5 万行、报表 20 万行）
// 会堵住执行器的轮末落库（r19 P1-2）。
static QMutex s_connMutex;
static QMutex s_writeMutex;
// 错误串单独一把锁（r19 P2 复核）：拆锁后 noteFailure 可能在 s_connMutex 下
// 写、而 lastDatabaseError() 在 s_writeMutex 下读 —— QString 数据竞争。
static QMutex s_errMutex;
// 写锁持有计数（2026-10-30 r19 P1-2）：把「写正在持锁」变成可观测事实，
// 测试据此判断读者写者是否真并发（时序采样会被置标志与抢锁之间的空隙骗过）。
static std::atomic<int> s_writeLockHolders{0};
namespace {
struct WriteLock {
    QMutexLocker<QMutex> locker;
    explicit WriteLock(QMutex *m) : locker(m) { ++s_writeLockHolders; }
    ~WriteLock() { --s_writeLockHolders; }
};
}   // namespace

bool AppDatabase::writeLockHeldForTest()
{
    return s_writeLockHolders.load() > 0;
}

namespace {
// ---- 时间戳口径（2026-10-25 复核 P1）----
// 库里所有时间戳都由 SQLite CURRENT_TIMESTAMP 写入：**UTC**，格式 "yyyy-MM-dd HH:mm:ss"。
// 三个口径此前互相打架，现场后果是"凌晨查报表/报警/结果全是 0 行、界面时间整体慢 8 小时"：
//   ① 查询把 QDateTime 直接 addBindValue：Qt 6 写成**本地** ISO-T（2026-10-24T23:53:32.219），
//      与库里的 ' ' 分隔串做 BETWEEN 时 'T' > ' ' ⇒ 同一天的行全落在下界之外；
//   ② 读回 q.value(...).toDateTime()：把 UTC 墙钟当**本地**解析 ⇒ 界面整体慢一个时区偏移；
//   ③ purgeOldRecords 的 cutoff 用本地时间串 ⇒ 清理边界比预期早一个时区偏移。
// 统一收口在这两个函数：绑 UTC 同格式串、读回按 UTC 解析再转本地。无历史数据迁移
// （存量行本就是 UTC，只是此前查/读的口径错）。
constexpr char kTsFormat[] = "yyyy-MM-dd HH:mm:ss";

QString utcBindText(const QDateTime &dt)
{
    return dt.toUTC().toString(QString::fromLatin1(kTsFormat));
}

QDateTime readUtcTimestamp(const QVariant &v)
{
    const QString text = v.toString();
    QDateTime dt = QDateTime::fromString(text, QString::fromLatin1(kTsFormat));
    if (!dt.isValid())
        return v.toDateTime();   // 兼容带 T 的 ISO / 空值：不猜
    dt.setTimeSpec(Qt::UTC);     // 这段墙钟是 UTC
    return dt.toLocalTime();     // 回给界面的是本地时刻（比较/分组都按它）
}

} // namespace

namespace {
// 账户口令 KDF：PBKDF2-HMAC-SHA256（SchemeCrypto 里那份实现，与方案信封共源）。
// 先前的形状是「加盐 12000 轮裸 SHA-256 自制迭代链」——升级的是构造不是成本线（152 行）。
// 2026-10-30 P2-1：轮数 60000 → 210000（先量后定：本机 CNG/BCrypt 实测 60k=157ms、
// 210k=550ms、600k=1246ms。取 210000 是 OWASP 对 PBKDF2-HMAC-SHA512 的档位——比现状强
// 3.5 倍而登录仍约 0.55s；OWASP 对 SHA-256 的 600k 在本机是 1.25s，产线机更慢，故不取）。
// 轮数原本就写在 token 里，抬值不需要迁移旧串；登录成功时顺带把低轮数 token 换成新轮数。
// 旧注（原文照抄）：// 167 行拍板把轮数抬到 60000（仍在本机一次派生 ≈0.6s 量级，与方案信封 100000 轮那条
// ~1s 的派生成本同档，登录是低频操作）；旧 token 自报轮数照常校验，不破旧账。
constexpr int kHashIterations = 210000;
// 读侧封顶：token 里的轮数是数据不是报价——0 轮与上限外的 token 一概不进派生（与方案信封
// 进口的先值检同一叙事，见 SchemePackage.h 的头注）。
constexpr quint32 kHashIterationsMax = 1000000;
// token 形：pbkdf2$<轮数>$<盐hex>$<摘要hex>——轮数写进 token 本身，未来抬默认不破旧账
// （旧 token 按它自报的轮数照常校验；盖在登录路径上的自动迁移把成功登录的旧格式换写成它）。
const char kKdfTokenPrefix[] = "pbkdf2$";
// 遗留格式一（2026-10 之前唯一的加盐形态）的轮数，只为旧账校验保留
constexpr int kHashIterationsLegacy = 12000;
// 每个账户独立盐的字节数
constexpr int kSaltBytes = 16;

/// 每条连接建立后必须执行的 PRAGMA（WAL / 外键 / 忙等超时）。
/// 抽成一份的原因：initialize() 与 threadDatabase() 两条建连接路径都要设一遍，
/// 各写一份就会走偏（历史上每线程那条连返回值都没接）。
const QStringList &dbPragmas()
{
    static const QStringList kValues = {
        QStringLiteral("PRAGMA journal_mode=WAL"),
        QStringLiteral("PRAGMA foreign_keys=ON"),
        QStringLiteral("PRAGMA busy_timeout=5000"),   // 多连接并发时避免立即返回 SQLITE_BUSY
        // 2026-10-30 r19 P1-2（安全的一半）：WAL 下 synchronous=NORMAL 让提交不必每次
        // 落盘——批量落库的事务提交开销下降。代价是**断电/系统崩溃**时可能丢最后几个
        // 事务（应用崩溃不受影响，库不会损坏）；检测记录属可重算数据，这个取舍合理。
        QStringLiteral("PRAGMA synchronous=NORMAL"),
    };
    return kValues;
}

// 遗留格式一的哈希：「加盐 12000 轮裸 SHA-256 自制迭代链」。现写户一律走 PBKDF2（见
// createPasswordHash），这函数只为已存旧串的登录比对保留，谁也别再拿它造新串。
QByteArray stretchHashLegacy(const QByteArray &salt, const QString &password)
{
    QByteArray digest = QCryptographicHash::hash(salt + password.toUtf8(), QCryptographicHash::Sha256);
    for (int i = 1; i < kHashIterationsLegacy; ++i) {
        digest = QCryptographicHash::hash(digest + password.toUtf8(), QCryptographicHash::Sha256);
    }
    return digest;
}
}

AppDatabase *AppDatabase::instance()
{
    static AppDatabase *inst = new AppDatabase();
    return inst;
}

QString AppDatabase::databasePath() const
{
    QMutexLocker pathLocker(&m_pathMutex);
    return m_dbPath;
}

QString AppDatabase::failureText(const QString &op, const QString &stage,
                                 const QSqlDatabase &db, const QString &driverReason) const
{
    const QString pathSnapshot = databasePath();
    // label=value 片段拼接而非模板 + arg()：诊断串里要放库路径与驱动原文，
    // 它们一旦含 "%N" 就会被后续 arg 吃掉（先代入的值成了后一个占位符的替换源）。
    const QStringList fields = {
        QStringLiteral("op=") + op,
        QStringLiteral("stage=") + stage,
        QStringLiteral("conn=") + db.connectionName(),
        db.isOpen() ? QStringLiteral("open=yes") : QStringLiteral("open=no"),
        pathSnapshot.isEmpty() ? QStringLiteral("db=(空：initialize 未成功)")
                               : QStringLiteral("db=") + pathSnapshot,
        driverReason.isEmpty() ? QStringLiteral("driver=(驱动未给出原因)")
                               : QStringLiteral("driver=") + driverReason,
    };
    return QStringLiteral("AppDatabase 数据库失败 ") + fields.join(QLatin1Char(' '));
}

void AppDatabase::noteFailure(const QString &op, const QSqlDatabase &db,
                              const QString &driverReason, const QString &stage) const
{
    QString snapshot;
    {
        QMutexLocker<QMutex> errLock(&s_errMutex);
        m_lastDatabaseError = failureText(op, stage, db, driverReason);
        snapshot = m_lastDatabaseError;   // 锁内取副本，避免锁外读成员（r19 复核 P3）
    }
    // V2 复核：qCDebug 在默认部署下被 Qt 过滤，审计写失败会完全不可见。
    // 统一提升到 Warning，保证 crashLogHandler 的默认日志能留痕。
    qCWarning(vfpCat) << snapshot;
}

bool AppDatabase::prepareWrite(QSqlQuery &q, const QSqlDatabase &db,
                               const QString &sql, const QString &op) const
{
    if (q.prepare(sql)) {
        return true;
    }
    noteFailure(op, db, q.lastError().text(), QStringLiteral("prepare"));
    return false;
}

// 读侧与写侧共用同一份判据（见头注释）。U-97 补读族六处时量到的形状是：
// 读侧原来"prepare 根本不查、exec 查了也只是 return records"，而 lastDatabaseError 的
// 成功路径不清空，于是"空表"与"上一笔写失败留下的旧原因"会一起被送到界面上。
// 读侧不改变失败时返回什么，只让失败开口。
bool AppDatabase::prepareRead(QSqlQuery &q, const QSqlDatabase &db,
                              const QString &sql, const QString &op) const
{
    return prepareWrite(q, db, sql, op);
}

// 读侧 exec 判据只留一份。原先五处写的是 `if (!q.exec()) return records;`——返回值接了，
// 原因一个字都不留：调用方拿着空表去问 lastDatabaseError()，读到的是上一笔写失败留下的旧串。
bool AppDatabase::execRead(QSqlQuery &q, const QSqlDatabase &db, const QString &op) const
{
    if (q.exec()) {
        return true;
    }
    noteFailure(op, db, q.lastError().text());
    return false;
}

QString AppDatabase::lastDatabaseError() const
{
    WriteLock locker(&s_writeMutex);
    QMutexLocker<QMutex> errLock(&s_errMutex);
    return m_lastDatabaseError;
}

AppDatabase::AppDatabase(QObject *parent)
    : QObject(parent)
{
}

AppDatabase::~AppDatabase()
{
    if (m_db.isOpen()) {
        m_db.close();
    }
}

QString AppDatabase::createPasswordHash(const QString &password)
{
    // 每个账户使用随机盐，保证相同密码哈希不同；token 自报轮数，读侧按 token 走同一份 PBKDF2。
    // 盐是密钥材料：直接走 OS 的 CSPRNG 流（QRandomGenerator::system()，Qt 文档注明其
    // 输出可用于生成密码学凭据）；global() 的 MT 流只适合 Monte-Carlo，不再用于盐。
    QByteArray salt(kSaltBytes, '\0');
    quint32 word = 0;
    quint32 left = 0;
    for (int i = 0; i < salt.size(); ++i) {
        if (left == 0) {
            word = QRandomGenerator::system()->generate();
            left = 4;
        }
        salt[i] = static_cast<char>(word & 0xFFu);
        word >>= 8;
        --left;
    }
    const QByteArray dk = SchemeCrypto::pbkdf2HmacSha256(password.toUtf8(), salt,
                                                         kHashIterations, 32);
    return QString::fromLatin1(kKdfTokenPrefix)
         + QString::number(kHashIterations)
         + QStringLiteral("$") + QString::fromLatin1(salt.toHex())
         + QStringLiteral("$") + QString::fromLatin1(dk.toHex());
}

bool AppDatabase::verifyPassword(const QString &password, const QString &stored)
{
    if (stored.startsWith(QLatin1String(kKdfTokenPrefix))) {
        // pbkdf2$<轮数>$<盐hex>$<摘要hex>：轮数是 token 的一部分，读侧封顶后进派生
        const QStringList parts = stored.split(QLatin1Char('$'));
        if (parts.size() != 4) return false;
        bool itersOk = false;
        const quint64 iters = parts[1].toULongLong(&itersOk);
        if (!itersOk || iters < 1 || iters > quint64(kHashIterationsMax)) return false;
        const QByteArray salt = QByteArray::fromHex(parts[2].toLatin1());
        const QByteArray expected = QByteArray::fromHex(parts[3].toLatin1());
        const QByteArray dk = SchemeCrypto::pbkdf2HmacSha256(
            password.toUtf8(), salt, static_cast<int>(iters), 32);
        // 恒时比较（见 SchemeCrypto.h 侧注）：摘要本身不保密，差异位置不该进耗时
        return SchemeCrypto::constTimeEquals(dk, expected);
    }
    const int colon = stored.indexOf(QLatin1Char(':'));
    if (colon < 0) {
        // 遗留格式二（最早的形态）：无盐 SHA-256（登录成功后由调用方迁移）。
        // 摘要比对同走恒时——旧格式不能比新格式多出一条时序侧道。
        const QByteArray legacy = QCryptographicHash::hash(password.toUtf8(), QCryptographicHash::Sha256);
        return SchemeCrypto::constTimeEquals(legacy, QByteArray::fromHex(stored.toLatin1()));
    }
    // 遗留格式一：盐hex:摘要hex（自制迭代链，登录成功后由调用方迁移）
    const QByteArray salt = QByteArray::fromHex(stored.left(colon).toLatin1());
    return SchemeCrypto::constTimeEquals(stretchHashLegacy(salt, password),
                                         QByteArray::fromHex(stored.mid(colon + 1).toLatin1()));
}

bool AppDatabase::initialize(const QString &dbPath)
{
    WriteLock locker(&s_writeMutex);

    // fail-closed：初始化失败时统一撤销"可用"状态，任何失败出口都不能留下
    // "日志报失败但写入照常"的窗口（旧库唯一索引迁移失败尤其危险：
    // 重放的 ON CONFLICT 依赖该索引，缺索引会让幂等静默失效）。
    m_initialized.store(false, std::memory_order_release);
    {
        // 重配置/迁移期间不发布主连接归属：原归属线程也改走独立连接，
        // 避免在 PRAGMA/建表途中复制正在使用的 m_db。成功末尾再发布。
        QMutexLocker pathLocker(&m_pathMutex);
        m_ownerThread = nullptr;
    }
    auto initFailureGuard = qScopeGuard([this] {
        m_initialized.store(false, std::memory_order_release);
        if (m_db.isOpen())
            m_db.close();
        // 不能清空 m_dbPath：轮末记录交付依赖它把失败批次落 JSONL 兜底并报错。
        // 清空会让“已配置但初始化失败”退化成“未启用数据库”，整轮记录静默丢失。
        // 写入口由 m_initialized 拒绝（threadDatabase 返回空句柄）。
    });

    QString selectedPath = dbPath;
    if (selectedPath.isEmpty()) {
        // Default: <app>/data/visionflow.db
        QString appDir = QCoreApplication::applicationDirPath();
        QDir dir(appDir + QStringLiteral("/data"));
        if (!dir.exists()) {
            dir.mkpath(QStringLiteral("."));
        }
        selectedPath = dir.absoluteFilePath(QStringLiteral("visionflow.db"));
    }
    {
        // 与 databasePath()/threadDatabase() 的路径快照同步；锁内只复制 QString。
        QMutexLocker pathLocker(&m_pathMutex);
        m_dbPath = selectedPath;
    }

    {
        // Qt 的连接注册表整体非线程安全：与 threadDatabase()/finished 清理共用连接锁。
        // 锁序仍为写锁 → 连接锁 → 路径锁；不在此锁内执行建表或 PRAGMA。
        QMutexLocker connLocker(&s_connMutex);
        if (QSqlDatabase::contains(QStringLiteral("visionflow_conn"))) {
            m_db = QSqlDatabase::database(QStringLiteral("visionflow_conn"));
        } else {
            m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("visionflow_conn"));
        }
    }
    {
        QMutexLocker connLocker(&s_connMutex);
        // 显式重新初始化到另一个路径时，先关闭仍打开的主连接；否则 setDatabaseName
        // 对已打开连接不会可靠切换文件，后续“迁移/查询”可能仍落在旧库上。
        if (m_db.isOpen())
            m_db.close();
        m_db.setDatabaseName(selectedPath);
        if (!m_db.open()) {
            noteFailure(QStringLiteral("initialize"), m_db, m_db.lastError().text(), QStringLiteral("open"));
            return false;
        }
    }
    {
        QMutexLocker pathLocker(&m_pathMutex);
        m_ownerThread = QThread::currentThread();
    }
    // 建表/迁移期间允许本线程经 threadDatabase() 取连接；失败由守卫统一撤销。
    // 并发的写入口被 s_writeMutex 串行化，初始化结束前拿不到锁。
    m_initialized.store(true, std::memory_order_release);

    // Enable WAL mode for better concurrent performance
    // 三条 PRAGMA 逐条查返回值：历史上连返回值都没接，busy_timeout 没生效时现场只会
    // 以"随机 database is locked"的形式在别处冒出来，日志里查不到根。
    // 但**不因此判初始化失败**：WAL 在网络共享盘等场景可能开不起来，那是降级（并发性能变差），
    // 中止初始化会把整个检测记录功能停掉，后果更重。失败留痕 + 继续。
    const QStringList &pragmas = dbPragmas();
    for (const QString &sql : pragmas) {
        QSqlQuery pragma(m_db);
        if (!pragma.exec(sql)) {
            noteFailure(QStringLiteral("initialize"), m_db, pragma.lastError().text(), sql);
        }
    }

    if (!createTables()) {
        return false;   // 具体哪条语句失败已由 createTables 逐条记录
    }
    {
        // 建表/迁移完成后才允许初始化线程复用主连接。
        QMutexLocker pathLocker(&m_pathMutex);
        m_ownerThread = QThread::currentThread();
    }

    VFP_DEBUG << "AppDatabase initialized at:" << selectedPath;
    initFailureGuard.dismiss();   // 成功：保留连接与路径
    m_initialized.store(true, std::memory_order_release);
    return true;
}

QSqlDatabase AppDatabase::threadDatabase() const
{
    // 初始化失败后不得再建连接：空 m_dbPath 会让 QSQLITE 退化成一个临时内存库，
    // 写入"成功"却随进程消失。返回无效句柄，既有 prepare/open 诊断自然报 open=no。
    if (!m_initialized.load(std::memory_order_acquire))
        return QSqlDatabase();
    // Qt 的连接注册表不是线程安全的；这里只锁取连接这一段（P1-2 拆锁）。
    // 连接锁 → 路径锁的顺序与 databasePath() 的单独路径锁不构成环。
    QMutexLocker connLocker(&s_connMutex);
    QString pathSnapshot;
    QThread *ownerThread = nullptr;
    {
        QMutexLocker pathLocker(&m_pathMutex);
        pathSnapshot = m_dbPath;
        ownerThread = m_ownerThread;
    }
    // 初始化线程复用主连接，保持既有连接名与“手动关闭主连接”故障注入语义。
    // 只能在确定归属后复制；initialize 的重配置与这里同持 s_connMutex，避免并发改 m_db。
    if (ownerThread && ownerThread == QThread::currentThread() && m_db.isValid())
        return m_db;

    // 其余线程（如 FlowExecutor 工作线程）各自持有一条独立连接。
    // 连接名 = 线程 + 当前库路径：切换数据库后同一线程会得到指向新库的新连接，
    // 而不是复用仍指向旧文件的连接；旧连接留给线程结束时的 finished 清理，
    // 避免跨线程 retarget 一个可能正在被使用的连接。
    const QString name = QStringLiteral("visionflow_conn_%1_%2")
                             .arg(reinterpret_cast<quintptr>(QThread::currentThreadId()))
                             .arg(qHash(pathSnapshot), 0, 16);
    if (QSqlDatabase::contains(name))
        return QSqlDatabase::database(name);

    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
    db.setDatabaseName(pathSnapshot);
    if (!db.open()) {
        // 打开失败不能把"未打开的句柄"留在 Qt 连接注册表里（r19 P2）：注册表按线程名 contains
        // 命中后会一直返回这条坏连接，本线程**再也不重试**——库里一旦恢复可用也写不进去。
        // 记下失败后移除注册项、返回空句柄，下次调用重新 open。
        noteFailure(QStringLiteral("threadDatabase"), db, db.lastError().text(),
                    QStringLiteral("open %1").arg(name));
        db = QSqlDatabase();                    // 先释放引用，removeDatabase 才不会告警
        QSqlDatabase::removeDatabase(name);
        return QSqlDatabase();
    }
    const QStringList &pragmas = dbPragmas();
    for (const QString &sql : pragmas) {
        QSqlQuery pragma(db);
        if (!pragma.exec(sql)) {
            noteFailure(QStringLiteral("threadDatabase"), db, pragma.lastError().text(), sql);
        }
    }

    // 线程结束时摘除本线程的连接（2026-10-25 复核 P3-10）：连接名按线程 ID 编，
    // 而线程退出后其 ID 可能被新线程复用——旧连接仍挂在 QSqlDatabase 注册表里，
    // 新线程 contains(name) 为真、拿到的却是"别人家的线程"建的连接（Qt 只告警，
    // 随后查询失败），长期换方案时是"换了方案却连到旧库"一类难查现象。
    // 只有 QThread 管理的线程能挂 finished；裸 std::thread 建的连接留到进程退出
    //（数量有界，且这些线程目前不写库）。
    if (QThread *self = QThread::currentThread()) {
        QObject::connect(self, &QThread::finished, this, [name]() {
            // AH8h：QSqlDatabase 注册表非线程安全；threadDatabase 全程持 s_connMutex，
            // 这条 DirectConnection 清理必须同锁，否则与后台线程的 addDatabase 数据竞争。
            QMutexLocker connLocker(&s_connMutex);
            if (QSqlDatabase::contains(name))
                QSqlDatabase::removeDatabase(name);
        }, Qt::DirectConnection);
    }
    return db;
}

bool AppDatabase::createTables()
{
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);

    const QString createAlarms = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS alarms ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  module TEXT NOT NULL,"
        "  level TEXT NOT NULL,"
        "  message TEXT NOT NULL,"
        "  timestamp DATETIME DEFAULT CURRENT_TIMESTAMP"
        ")"
    );
    if (!q.exec(createAlarms)) {
        noteFailure(QStringLiteral("createTables/alarms"), db, q.lastError().text());
        return false;
    }

    const QString createResults = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS inspection_results ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  flow_name TEXT NOT NULL,"
        "  node_name TEXT NOT NULL,"
        "  passed INTEGER NOT NULL,"
        "  value TEXT,"
        "  timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,"
        "  run_id TEXT,"
        "  round_id INTEGER,"
        "  record_id TEXT,"
        "  image_path TEXT"
        ")"
    );
    if (!q.exec(createResults)) {
        noteFailure(QStringLiteral("createTables/inspection_results"), db, q.lastError().text());
        return false;
    }

    // 旧库只追加可空轮次列，不重写历史行：NULL 表示“轮次身份未知/非轮次记录”。
    // 逐列检查保证重复初始化幂等；任何迁移失败都中止初始化，避免后续写入在缺列时
    // 以“0 个绑定值/无此列”失败并造成整轮记录丢失。
    const QPair<const char *, const char *> resultColumns[] = {
        {"run_id", "TEXT"},
        {"round_id", "INTEGER"},
        {"record_id", "TEXT"},
        {"image_path", "TEXT"},
    };
    for (const auto &column : resultColumns) {
        QSqlQuery info(db);
        if (!info.exec(QStringLiteral("PRAGMA table_info(inspection_results)"))) {
            noteFailure(QStringLiteral("migrateResults/table_info"), db, info.lastError().text());
            return false;
        }
        bool exists = false;
        while (info.next()) {
            if (info.value(1).toString() == QLatin1String(column.first)) {
                exists = true;
                break;
            }
        }
        if (exists)
            continue;
        QSqlQuery alter(db);
        const QString sql = QStringLiteral("ALTER TABLE inspection_results ADD COLUMN %1 %2")
                                .arg(QLatin1String(column.first), QLatin1String(column.second));
        if (!alter.exec(sql)) {
            noteFailure(QStringLiteral("migrateResults/alter"), db, alter.lastError().text(), sql);
            return false;
        }
    }

    const QString createUsers = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS users ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  name TEXT UNIQUE NOT NULL,"
        "  password_hash TEXT NOT NULL,"
        "  role TEXT NOT NULL DEFAULT 'Operator',"
        "  created_at DATETIME DEFAULT CURRENT_TIMESTAMP"
        ")"
    );
    if (!q.exec(createUsers)) {
        noteFailure(QStringLiteral("createTables/users"), db, q.lastError().text());
        return false;
    }

    const QString createFeatureSamples = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS feature_samples ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  name TEXT NOT NULL,"
        "  detector TEXT NOT NULL,"
        "  image BLOB,"
        "  keypoints BLOB NOT NULL,"
        "  descriptors BLOB NOT NULL,"
        "  desc_rows INTEGER NOT NULL,"
        "  desc_cols INTEGER NOT NULL,"
        "  desc_type INTEGER NOT NULL,"
        "  created_at DATETIME DEFAULT CURRENT_TIMESTAMP"
        ")"
    );
    if (!q.exec(createFeatureSamples)) {
        noteFailure(QStringLiteral("createTables/feature_samples"), db, q.lastError().text());
        return false;
    }

    const QString createLogs = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS operation_logs ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user TEXT NOT NULL,"
        "  action TEXT NOT NULL,"
        "  detail TEXT,"
        "  timestamp DATETIME DEFAULT CURRENT_TIMESTAMP"
        ")"
    );
    if (!q.exec(createLogs)) {
        noteFailure(QStringLiteral("createTables/operation_logs"), db, q.lastError().text());
        return false;
    }

    // 高频查询/清理索引（时间倒序查询）
    // 失败只留痕、不判建表失败：索引缺失只让查询变慢，不影响数据完整性，
    // 但一句都不打的话，"清理/查询越来越慢"在现场就查不到根。
    const QStringList indexes = {
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_alarms_ts ON alarms(timestamp)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_results_ts ON inspection_results(timestamp)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_results_round ON inspection_results(run_id, round_id)"),
        // 只约束非空执行记录身份：历史 NULL/空串可重复，不做数据回填。
        // 重放的 ON CONFLICT(record_id) 依赖这个唯一索引；若历史库已有人为重复的
        // 非空 record_id，迁移必须显式失败，不能跳过索引后假装幂等已生效。
        QStringLiteral("CREATE UNIQUE INDEX IF NOT EXISTS idx_results_record "
                       "ON inspection_results(record_id) WHERE record_id IS NOT NULL AND record_id <> ''"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_operlogs_ts ON operation_logs(timestamp)"),
    };
    for (const QString &sql : indexes) {
        QSqlQuery iq(db);
        if (!iq.exec(sql)) {
            noteFailure(QStringLiteral("createTables/index"), db, iq.lastError().text(), sql);
            if (sql.contains(QStringLiteral("idx_results_record")))
                return false;
        }
    }

    // Insert default admin user if none exists
    QSqlQuery countQ(db);
    if (!countQ.exec(QStringLiteral("SELECT COUNT(*) FROM users"))) {
        noteFailure(QStringLiteral("createTables/countUsers"), db, countQ.lastError().text());
        return false;
    }
    if (countQ.next() && countQ.value(0).toInt() == 0) {
        QSqlQuery ins(db);
        // 播种默认账户是出厂口令守卫的地基：这里静默失败 = users 表为空 =
        // 「默认口令仍在使用」的判定与写操作闸全都落空，所以必须留痕。
        if (!prepareWrite(ins, db,
                          QStringLiteral("INSERT INTO users (name, password_hash, role) VALUES (?, ?, ?)"),
                          QStringLiteral("createTables/seedAdmin"))) {
            return false;
        }
        ins.addBindValue(QStringLiteral("admin"));
        ins.addBindValue(createPasswordHash(QStringLiteral("admin")));
        ins.addBindValue(QStringLiteral("Admin"));
        if (!ins.exec()) {
            noteFailure(QStringLiteral("createTables/seedAdmin"), db, ins.lastError().text());
            return false;
        }
    }

    return true;
}

// ---- Alarm operations ----

int AppDatabase::addAlarm(const QString &module, const QString &level, const QString &message)
{
    WriteLock locker(&s_writeMutex);
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareWrite(q, db,
                      QStringLiteral("INSERT INTO alarms (module, level, message) VALUES (?, ?, ?)"),
                      QStringLiteral("addAlarm"))) {
        return -1;
    }
    q.addBindValue(module);
    q.addBindValue(level);
    q.addBindValue(message);
    if (!q.exec()) {
        noteFailure(QStringLiteral("addAlarm"), db, q.lastError().text());
        return -1;
    }
    return q.lastInsertId().toInt();
}

bool AppDatabase::addAlarms(const QList<AlarmRecord> &alarms)
{
    if (alarms.isEmpty())
        return true;
    WriteLock locker(&s_writeMutex);
    if (!m_initialized.load(std::memory_order_acquire)) {
        noteFailure(QStringLiteral("addAlarms"), QSqlDatabase(),
                    QStringLiteral("数据库初始化失败，拒绝落库"), QStringLiteral("not initialized"));
        return false;
    }
    QSqlDatabase db = threadDatabase();
    if (!db.isOpen()) {
        QSqlQuery probe(db);
        prepareWrite(probe, db, QStringLiteral("SELECT 1"), QStringLiteral("addAlarms"));
        return false;
    }
    if (!db.transaction()) {
        noteFailure(QStringLiteral("addAlarms"), db, db.lastError().text(),
                    QStringLiteral("transaction"));
        return false;
    }
    QSqlQuery q(db);
    if (!prepareWrite(q, db,
                      QStringLiteral("INSERT INTO alarms (module, level, message) VALUES (?, ?, ?)"),
                      QStringLiteral("addAlarms"))) {
        if (!db.rollback())
            VFP_DEBUG << "Rollback after prepare failure failed:" << db.lastError().text();
        return false;
    }
    for (int i = 0; i < alarms.size(); ++i) {
        const AlarmRecord &a = alarms.at(i);
        q.addBindValue(a.module);
        q.addBindValue(a.level);
        q.addBindValue(a.message);
        if (!q.exec()) {
            noteFailure(QStringLiteral("addAlarms"), db, q.lastError().text(),
                        QStringLiteral("exec alarm %1/%2 module=%3")
                            .arg(i + 1).arg(alarms.size()).arg(a.module));
            if (!db.rollback())
                VFP_DEBUG << "Rollback after batch failure failed:" << db.lastError().text();
            return false;
        }
    }
    if (!db.commit()) {
        noteFailure(QStringLiteral("addAlarms"), db, db.lastError().text(), QStringLiteral("commit"));
        if (!db.rollback())
            VFP_DEBUG << "Rollback after commit failure failed:" << db.lastError().text();
        return false;
    }
    return true;
}

QList<AlarmRecord> AppDatabase::queryAlarms(const QDateTime &from, const QDateTime &to, int limit) const
{
    QList<AlarmRecord> records;
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareRead(q, db, QStringLiteral(
                           "SELECT id, module, level, message, timestamp FROM alarms "
                           "WHERE timestamp BETWEEN ? AND ? ORDER BY timestamp DESC LIMIT ?"),
                     QStringLiteral("queryAlarms"))) {
        return records;
    }
    q.addBindValue(utcBindText(from));
    q.addBindValue(utcBindText(to));
    q.addBindValue(limit);
    if (!execRead(q, db, QStringLiteral("queryAlarms"))) return records;

    while (q.next()) {
        AlarmRecord r;
        r.id = q.value(0).toInt();
        r.module = q.value(1).toString();
        r.level = q.value(2).toString();
        r.message = q.value(3).toString();
        r.timestamp = readUtcTimestamp(q.value(4));
        records.append(r);
    }
    return records;
}

QString AppDatabase::clearAlarmsRefusalReason()
{
    SessionManager *sm = SessionManager::instance();
    if (const QString refusal = sm->writeGateRefusal(); !refusal.isEmpty())
        return refusal;
    if (sm->isLoggedIn() && !sm->canEditScheme())
        return QStringLiteral("当前角色无权清空报警历史（需要工程师或以上角色）");
    return QString();
}

bool AppDatabase::clearAlarms()
{
    WriteLock locker(&s_writeMutex);
    if (const QString refusal = clearAlarmsRefusalReason(); !refusal.isEmpty()) {
        VFP_DEBUG << "报警历史清空被权限判据拒绝:" << refusal;
        return false;
    }
    const QSqlDatabase db = threadDatabase();
    if (!db.isOpen()) {
        noteFailure(QStringLiteral("clearAlarms"), db, QStringLiteral("数据库未打开"));
        return false;
    }
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral("DELETE FROM alarms"))) {
        noteFailure(QStringLiteral("clearAlarms"), db, q.lastError().text());
        return false;
    }
    return true;
}

// ---- Inspection results ----

bool AppDatabase::saveInspectionResults(const QList<InspectionRecord> &records)
{
    return writeInspectionBatch(records, false,
                                QStringLiteral("saveInspectionResults(%1)").arg(records.size()),
                                nullptr);
}

bool AppDatabase::writeInspectionBatch(const QList<InspectionRecord> &records,
                                       bool idempotentReplay, const QString &op, int *inserted)
{
    if (inserted)
        *inserted = 0;
    if (records.isEmpty())
        return true;   // 空批不产生事务
    WriteLock locker(&s_writeMutex);
    if (!m_initialized.load(std::memory_order_acquire)) {
        noteFailure(op, QSqlDatabase(), QStringLiteral("数据库初始化失败，拒绝落库"),
                    QStringLiteral("not initialized"));
        return false;   // fail-closed：初始化失败不得"日志报失败却照常写入"
    }
    // 注意：不能用 const —— QSqlDatabase::transaction/commit/rollback 都是非 const 成员
    QSqlDatabase db = threadDatabase();
    const QString batchOp = op;
    for (int i = 0; i < records.size(); ++i) {
        const InspectionRecord &record = records.at(i);
        if (isValidRoundIdentity(record.runId, record.roundId))
            continue;
        // 半套身份无法用 queryRoundResults 精确取回，也不能静默归到 NULL/0 历史行。
        // 必须在开启事务前拒绝，避免提前 return 留下未提交事务和同连接后续写入异常。
        noteFailure(batchOp, db, QStringLiteral("runId/roundId 必须同时为空或同时有效"),
                    QStringLiteral("validate record %1 node=%2").arg(i + 1).arg(record.nodeName));
        return false;
    }
    if (!db.isOpen()) {
        // 与旧单条写路径一致：连接未打开应在 prepare 阶段给出 open=no，而不是先尝试
        // transaction 并把诊断退化成“驱动未知错误”。也避免无意义的事务状态变化。
        QSqlQuery probe(db);
        prepareWrite(probe, db, QStringLiteral("SELECT 1"), batchOp);
        return false;
    }
    if (!db.transaction()) {
        noteFailure(batchOp, db, db.lastError().text(), QStringLiteral("transaction"));
        return false;
    }
    QSqlQuery q(db);
    // prepare 的返回值必须查：整批用同一条语句，prepare 一旦失败而放过，后面每条 exec()
    // 都是「占位符与绑定值数量不符」，报出来的是与真因无关的 "Parameter count mismatch"，
    // 连续模式下每轮的全部检测结果就这样丢掉而查不到根。
    QString sql = QStringLiteral(
        "INSERT INTO inspection_results "
        "(flow_name, node_name, passed, value, run_id, round_id, timestamp, record_id, image_path) "
        "VALUES (?, ?, ?, ?, ?, ?, COALESCE(?, CURRENT_TIMESTAMP), ?, ?)");
    if (idempotentReplay) {
        // 只忽略 record_id 冲突；不用 INSERT OR IGNORE，避免 NOT NULL/类型/其它约束错误
        // 也被静默跳过。changes() 在冲突跳过时为 0，可据此精确统计实际导入行数。
        sql += QStringLiteral(
            " ON CONFLICT(record_id) WHERE record_id IS NOT NULL AND record_id <> '' "
            "DO NOTHING");
    }
    if (!prepareWrite(q, db, sql, op)) {
        // 回滚是二次动作：只进调试日志，不覆盖上面那条主原因（见 lastDatabaseError 的注释）
        if (!db.rollback()) {
            VFP_DEBUG << "Rollback after prepare failure failed:" << db.lastError().text();
        }
        return false;
    }
    bool ok = true;
    int insertedCount = 0;
    for (int i = 0; i < records.size(); ++i) {
        const InspectionRecord &r = records.at(i);
        q.addBindValue(r.flowName);
        q.addBindValue(r.nodeName);
        q.addBindValue(r.passed ? 1 : 0);
        q.addBindValue(r.value);
        q.addBindValue(r.runId.isEmpty() ? QVariant() : QVariant(r.runId));
        q.addBindValue(r.roundId > 0 ? QVariant::fromValue<qulonglong>(r.roundId)
                                     : QVariant());
        // 轮末汇总与重放历史行都保留记录自身时间；无效时间由 SQL 层取当前 UTC。
        q.addBindValue(r.timestamp.isValid() ? QVariant(utcBindText(r.timestamp))
                                             : QVariant());
        q.addBindValue(r.recordId.isEmpty() ? QVariant() : QVariant(r.recordId));
        q.addBindValue(r.imagePath.isEmpty() ? QVariant() : QVariant(r.imagePath));
        if (!q.exec()) {
            noteFailure(op, db, q.lastError().text(),
                        QStringLiteral("exec record %1/%2 node=%3").arg(i + 1).arg(records.size()).arg(r.nodeName));
            ok = false;
            break;
        }
        if (idempotentReplay)
            insertedCount += q.numRowsAffected() > 0 ? 1 : 0;
    }
    if (!ok) {
        // 整批原子：任一条失败则全部回滚，避免"半轮结果"。回滚失败只进调试日志——
        // 覆盖掉上面那条"第几条写不进去"的主原因，现场就只能看到副作用。
        if (!db.rollback()) {
            VFP_DEBUG << "Rollback after batch failure failed:" << db.lastError().text();
        }
        return false;
    }
    if (!db.commit()) {
        noteFailure(op, db, db.lastError().text(), QStringLiteral("commit"));
        if (!db.rollback()) {
            VFP_DEBUG << "Rollback after commit failure failed:" << db.lastError().text();
        }
        return false;
    }
    if (inserted)
        *inserted = insertedCount;
    return true;
}

bool AppDatabase::saveInspectionResult(const QString &flowName, const QString &nodeName,
                                        bool passed, const QString &value,
                                        const QString &runId, quint64 roundId,
                                        const QString &recordId)
{
    if (!isValidRoundIdentity(runId, roundId)) {
        // 保留旧接口的操作名：半套身份必须能直接定位到流程和节点。
        WriteLock locker(&s_writeMutex);
        const QSqlDatabase db = threadDatabase();
        noteFailure(QStringLiteral("saveInspectionResult %1/%2").arg(flowName, nodeName), db,
                    QStringLiteral("runId/roundId 必须同时为空或同时有效"),
                    QStringLiteral("validate"));
        return false;
    }
    InspectionRecord record;
    record.flowName = flowName;
    record.nodeName = nodeName;
    record.passed = passed;
    record.value = value;
    record.runId = runId;
    record.roundId = roundId;
    record.recordId = recordId;
    return writeInspectionBatch({record}, false,
                                QStringLiteral("saveInspectionResult %1/%2").arg(flowName, nodeName),
                                nullptr);
}

QList<InspectionRecord> AppDatabase::queryResults(const QDateTime &from, const QDateTime &to,
                                                  int limit, const QString &flowNameFilter) const
{
    QList<InspectionRecord> records;
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareRead(q, db, QStringLiteral(
                           "SELECT id, flow_name, node_name, passed, value, timestamp, run_id, round_id, record_id, image_path "
                           "FROM inspection_results "
                           "WHERE timestamp BETWEEN ? AND ? AND (? = '' OR flow_name LIKE ?) "
                           "ORDER BY timestamp DESC, id DESC LIMIT ?"),
                     QStringLiteral("queryResults"))) {
        return records;
    }
    q.addBindValue(utcBindText(from));
    q.addBindValue(utcBindText(to));
    const QString filterText = flowNameFilter.isNull() ? QStringLiteral("") : flowNameFilter;
    const QString pattern = filterText.isEmpty() ? QStringLiteral("") : QStringLiteral("%%1%").arg(filterText);
    q.addBindValue(filterText);
    q.addBindValue(pattern);
    q.addBindValue(limit);
    if (!execRead(q, db, QStringLiteral("queryResults"))) return records;

    while (q.next()) {
        InspectionRecord r;
        r.id = q.value(0).toInt();
        r.flowName = q.value(1).toString();
        r.nodeName = q.value(2).toString();
        r.passed = q.value(3).toInt() != 0;
        r.value = q.value(4).toString();
        r.timestamp = readUtcTimestamp(q.value(5));
        r.runId = q.value(6).toString();
        r.roundId = q.value(7).toULongLong();
        r.recordId = q.value(8).toString();
        r.imagePath = q.value(9).toString();
        records.append(r);
    }
    return records;
}

QList<InspectionRecord> AppDatabase::queryRoundResults(const QString &runId, quint64 roundId,
                                                       int limit) const
{
    QList<InspectionRecord> records;
    if (!hasRoundIdentity(runId, roundId))
        return records;   // 未知轮次不能匹配成一大批 NULL/0 历史行（与写侧共用身份口径）

    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    QString sql = QStringLiteral(
        "SELECT id, flow_name, node_name, passed, value, timestamp, run_id, round_id, record_id, image_path "
        "FROM inspection_results WHERE run_id = ? AND round_id = ? "
        "ORDER BY id ASC");
    if (limit > 0)
        sql += QStringLiteral(" LIMIT ?");
    if (!prepareRead(q, db, sql, QStringLiteral("queryRoundResults")))
        return records;
    q.addBindValue(runId);
    q.addBindValue(QVariant::fromValue<qulonglong>(roundId));
    if (limit > 0)
        q.addBindValue(limit);
    if (!execRead(q, db, QStringLiteral("queryRoundResults")))
        return records;

    while (q.next()) {
        InspectionRecord record;
        record.id = q.value(0).toInt();
        record.flowName = q.value(1).toString();
        record.nodeName = q.value(2).toString();
        record.passed = q.value(3).toInt() != 0;
        record.value = q.value(4).toString();
        record.timestamp = readUtcTimestamp(q.value(5));
        record.runId = q.value(6).toString();
        record.roundId = q.value(7).toULongLong();
        record.recordId = q.value(8).toString();
        record.imagePath = q.value(9).toString();
        records.append(record);
    }
    return records;
}

bool AppDatabase::queryRoundResultsPage(const QString &runId, quint64 roundId, int limit,
                                        QList<InspectionRecord> *rows, int *total) const
{
    if (rows)
        rows->clear();
    if (total)
        *total = 0;
    if (!hasRoundIdentity(runId, roundId) || limit <= 0 || !rows || !total)
        return false;

    // COUNT 与分页查询使用同一线程连接；中间没有写锁，极端并发下总数与页内容
    // 可能来自不同 SQLite 读快照。该入口只做人工查看，不作为对账事务。
    QSqlDatabase db = threadDatabase();
    QSqlQuery countQuery(db);
    if (!prepareRead(countQuery, db,
                     QStringLiteral("SELECT COUNT(*) FROM inspection_results "
                                    "WHERE run_id = ? AND round_id = ?"),
                     QStringLiteral("queryRoundResultsPage/count")))
        return false;
    countQuery.addBindValue(runId);
    countQuery.addBindValue(QVariant::fromValue<qulonglong>(roundId));
    if (!execRead(countQuery, db, QStringLiteral("queryRoundResultsPage/count")) || !countQuery.next())
        return false;
    *total = countQuery.value(0).toInt();

    QSqlQuery q(db);
    if (!prepareRead(q, db,
                     QStringLiteral("SELECT id, flow_name, node_name, passed, value, timestamp, "
                                    "run_id, round_id, record_id, image_path FROM inspection_results "
                                    "WHERE run_id = ? AND round_id = ? ORDER BY id ASC LIMIT ?"),
                     QStringLiteral("queryRoundResultsPage/rows")))
        return false;
    q.addBindValue(runId);
    q.addBindValue(QVariant::fromValue<qulonglong>(roundId));
    q.addBindValue(limit);
    if (!execRead(q, db, QStringLiteral("queryRoundResultsPage/rows")))
        return false;
    while (q.next()) {
        InspectionRecord record;
        record.id = q.value(0).toInt();
        record.flowName = q.value(1).toString();
        record.nodeName = q.value(2).toString();
        record.passed = q.value(3).toInt() != 0;
        record.value = q.value(4).toString();
        record.timestamp = readUtcTimestamp(q.value(5));
        record.runId = q.value(6).toString();
        record.roundId = q.value(7).toULongLong();
        record.recordId = q.value(8).toString();
        record.imagePath = q.value(9).toString();
        rows->append(record);
    }
    return true;
}

bool AppDatabase::replayInspectionJsonl(const QString &filePath, int *imported,
                                        int *rejected, QString *firstError)
{
    if (imported) *imported = 0;
    if (rejected) *rejected = 0;
    if (firstError) firstError->clear();

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (firstError)
            *firstError = QStringLiteral("无法打开 JSONL 兜底文件：") + f.errorString();
        return false;
    }

    // 按完整身份分组，仅用于控制事务大小；分组键不参与解析或查重。
    // 历史/手工行也走同一个批量入口，以保留 JSONL 中的原始 timestamp。
    QHash<QPair<QString, quint64>, QList<InspectionRecord>> batches;
    QList<InspectionRecord> unkeyedRows;
    QHash<QString, int> legacyOccurrences;
    int lineNo = 0;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine().trimmed();
        ++lineNo;
        if (line.isEmpty())
            continue;
        InspectionRecord r;
        QString err;
        if (!parseInspectionReplayLine(line, &r, &err)) {
            if (rejected) ++(*rejected);
            if (firstError && firstError->isEmpty())
                *firstError = QStringLiteral("第 %1 行：%2").arg(lineNo).arg(err);
            continue;   // 坏行不中断其余行，但必须计数并给出首条原因
        }
        if (r.recordId.isEmpty()) {
            // 旧 spill 没有 recordId。相同内容的第 N 次出现使用不同 occurrence，
            // 因而循环保留多行；同一文件原样重放时序号稳定，不会重复插入。
            const QString signature = QStringLiteral("%1\x1f%2\x1f%3\x1f%4\x1f%5\x1f%6\x1f%7")
                .arg(r.runId, QString::number(r.roundId), r.flowName, r.nodeName,
                     r.passed ? QStringLiteral("1") : QStringLiteral("0"), r.value,
                     r.timestamp.isValid() ? r.timestamp.toUTC().toString(Qt::ISODateWithMs)
                                           : QString());
            const int occurrence = legacyOccurrences.value(signature, 0);
            legacyOccurrences.insert(signature, occurrence + 1);
            r.recordId = legacyReplayRecordId(r, occurrence);
        }
        if (hasRoundIdentity(r.runId, r.roundId))
            batches[qMakePair(r.runId, r.roundId)].append(r);
        else
            unkeyedRows.append(r);
    }
    f.close();

    int importedCount = 0;
    bool writeFailed = false;
    const auto flush = [this, &importedCount, &writeFailed, firstError](
                           const QList<InspectionRecord> &batch, const QString &op) {
        if (batch.isEmpty())
            return;
        int inserted = 0;
        if (writeInspectionBatch(batch, true, op, &inserted)) {
            importedCount += inserted;
            return;
        }
        writeFailed = true;
        if (firstError && firstError->isEmpty())
            *firstError = QStringLiteral("%1：%2").arg(op, lastDatabaseError());
    };
    for (auto it = batches.constBegin(); it != batches.constEnd(); ++it) {
        flush(it.value(), QStringLiteral("replayInspectionJsonl(run=%1 round=%2)")
                              .arg(it.key().first).arg(it.key().second));
    }
    // 无身份行没有 run/round 分组键，按固定大小分批，避免超大文件形成单事务。
    constexpr int kLegacyBatchSize = 500;
    for (int offset = 0; offset < unkeyedRows.size(); offset += kLegacyBatchSize) {
        const int count = qMin(kLegacyBatchSize, unkeyedRows.size() - offset);
        flush(unkeyedRows.mid(offset, count),
              QStringLiteral("replayInspectionJsonl(legacy offset=%1)").arg(offset));
    }
    if (imported) *imported = importedCount;
    return !writeFailed;
}

// ---- User management ----

bool AppDatabase::addUser(const QString &name, const QString &password, const QString &role)
{
    WriteLock locker(&s_writeMutex);
    // W-1①：闸必须落在这里。此前"用户管理需 Admin"只在菜单置灰上体现，而
    // enforceFactoryPasswordPolicy() 的文案宣称用户管理已被禁止——拿到出厂口令的人
    // 仍能建一个 Admin 账户当后门。落库层拒绝才是 fail-closed。
    auto *sm = SessionManager::instance();
    // W-1② + P 复核：已登录但非 Admin 必须 fail-closed；无会话（单测夹具）放行
    if (!sm->writeGateRefusal().isEmpty() || (sm->isLoggedIn() && !sm->canManageUsers())) {
        VFP_DEBUG << "用户新增被权限/写操作闸拒绝:" << name;
        return false;
    }
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareWrite(q, db,
                      QStringLiteral("INSERT INTO users (name, password_hash, role) VALUES (?, ?, ?)"),
                      QStringLiteral("addUser"))) {
        return false;
    }
    q.addBindValue(name);
    q.addBindValue(createPasswordHash(password));
    q.addBindValue(role);
    if (!q.exec()) {
        noteFailure(QStringLiteral("addUser %1").arg(name), db, q.lastError().text());
        return false;
    }
    return true;
}

bool AppDatabase::authenticateUser(const QString &name, const QString &password,
                                   bool *readFailed) const
{
    // 出参在入口就写成「判定做得出来」：原先只有两条失败出口写 true，三条成功路径一个字节
    // 都不写，调用方拿到的是它自己那个初值——本遍的反向对照腿就是这么把它抓红的。
    if (readFailed) {
        *readFailed = false;
    }
    WriteLock locker(&s_writeMutex);
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareRead(q, db, QStringLiteral("SELECT id, password_hash FROM users WHERE name = ?"),
                     QStringLiteral("authenticateUser"))) {
        if (readFailed) { *readFailed = true; }
        return false;
    }
    q.addBindValue(name);
    if (!execRead(q, db, QStringLiteral("authenticateUser"))) {
        if (readFailed) { *readFailed = true; }
        return false;
    }
    // 语句跑通了而没有这一行：那是「没有这个账户」，判定做得出来，不算读失败。
    if (!q.next()) return false;

    const QString stored = q.value(1).toString();
    if (!verifyPassword(password, stored)) return false;

    // 登录成功后的透明升级（2026-10-30 P2-1）：不只看"非 PBKDF2 旧格式"，
    // **PBKDF2 token 的轮数低于当前目标**也要换写——否则抬了 kHashIterations 之后，
    // 老账号会永远停在旧成本上（读侧照旧校验，只是强度不涨）。
    bool needsUpgrade = !stored.startsWith(QLatin1String(kKdfTokenPrefix));
    if (!needsUpgrade) {
        const QStringList parts = stored.split(QLatin1Char('$'));
        if (parts.size() == 4) {
            bool itersOk = false;
            const quint64 iters = parts[1].toULongLong(&itersOk);
            needsUpgrade = itersOk && iters < quint64(kHashIterations);
        }
    }
    if (needsUpgrade) {
        QSqlQuery up(db);
        // 迁移失败**不改变登录结果**（口令已验证通过），但必须留痕：静默失败意味着
        // 这条账户一直是无盐哈希，而界面上没人看得出来（原实现 prepare/exec 返回值都没查）。
        if (prepareWrite(up, db,
                         QStringLiteral("UPDATE users SET password_hash = ? WHERE id = ?"),
                         QStringLiteral("authenticateUser/migrateHash"))) {
            up.addBindValue(createPasswordHash(password));
            up.addBindValue(q.value(0).toInt());
            if (!up.exec()) {
                noteFailure(QStringLiteral("authenticateUser/migrateHash"), db, up.lastError().text());
            } else if (up.numRowsAffected() <= 0) {
                noteFailure(QStringLiteral("authenticateUser/migrateHash"), db,
                            QStringLiteral("UPDATE 影响 0 行（刚查到的 id 不见了）"),
                            QStringLiteral("affected"));
            }
        }
    }
    return true;
}

bool AppDatabase::changeUserPassword(const QString &name, const QString &newPassword,
                                     bool privileged)
{
    // V2：与 addUser/removeUser 同层的 fail-closed。出厂口令退役流程已校验 admin 原口令，
    // 通过 privileged=true 走特权路径；无会话（单测夹具）仍放行。
    SessionManager *sm = SessionManager::instance();
    if (!privileged
        && (!sm->writeGateRefusal().isEmpty() || (sm->isLoggedIn() && !sm->canManageUsers()))) {
        VFP_DEBUG << "改密被权限/写操作闸拒绝:" << name;
        return false;
    }
    WriteLock locker(&s_writeMutex);
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareWrite(q, db,
                      QStringLiteral("UPDATE users SET password_hash = ? WHERE name = ?"),
                      QStringLiteral("changeUserPassword"))) {
        return false;
    }
    q.addBindValue(createPasswordHash(newPassword));
    q.addBindValue(name);
    if (!q.exec()) {
        noteFailure(QStringLiteral("changeUserPassword %1").arg(name), db, q.lastError().text());
        return false;
    }
    // 影响 0 行 = 该用户不存在：必须报失败，否则调用方会以为口令已被改掉（出厂口令仍在用却解锁）
    if (q.numRowsAffected() <= 0) {
        noteFailure(QStringLiteral("changeUserPassword %1").arg(name), db,
                    QStringLiteral("UPDATE 影响 0 行（账户不存在）"), QStringLiteral("affected"));
        return false;
    }
    return true;
}

AdminPasswordState AppDatabase::adminPasswordState() const
{
    // 不能复用 authenticateUser()：它自己锁 s_writeMutex，而 QMutex 不可重入，这里再锁一次即自锁。
    // 只做读+校验，不做旧版哈希迁移（那是登录路径的事）。
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareRead(q, db, QStringLiteral("SELECT password_hash FROM users WHERE name = ?"),
                     QStringLiteral("adminPasswordState"))) {
        return AdminPasswordState::Unreadable;
    }
    q.addBindValue(QStringLiteral("admin"));
    if (!execRead(q, db, QStringLiteral("adminPasswordState"))) {
        return AdminPasswordState::Unreadable;
    }
    if (!q.next()) {
        // 读通了而没有这一行 = 没有 admin 账户 ⇒ 出厂口令不可能在使用中；这是做出来的判定。
        return AdminPasswordState::Retired;
    }
    return verifyPassword(QStringLiteral("admin"), q.value(0).toString())
        ? AdminPasswordState::InUse : AdminPasswordState::Retired;
}

AccountSurface AppDatabase::accountSurface() const
{
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareRead(q, db, QStringLiteral("SELECT COUNT(*) FROM users"),
                     QStringLiteral("accountSurface"))) {
        return AccountSurface::Unreadable;
    }
    if (!execRead(q, db, QStringLiteral("accountSurface"))) {
        return AccountSurface::Unreadable;
    }
    if (!q.next()) {
        // COUNT(*) 必然回一行。走到这里说明语句被动过或驱动异常——按「读不出来」交，
        // 不得按「没有账户」交：后者在登录页那边是一条创建 Admin 的路。
        return AccountSurface::Unreadable;
    }
    return q.value(0).toInt() > 0 ? AccountSurface::HasAccounts : AccountSurface::NoneYet;
}

QList<UserRecord> AppDatabase::queryUsers() const
{
    QList<UserRecord> records;
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    // 这条没有占位符，失败只可能出在 exec；但它原来连 exec 的返回值都不接。
    if (!q.exec(QStringLiteral("SELECT id, name, role, created_at FROM users ORDER BY id"))) {
        noteFailure(QStringLiteral("queryUsers"), db, q.lastError().text());
        return records;
    }
    while (q.next()) {
        UserRecord r;
        r.id = q.value(0).toInt();
        r.name = q.value(1).toString();
        r.role = q.value(2).toString();
        r.createdAt = readUtcTimestamp(q.value(3));
        records.append(r);
    }
    return records;
}

bool AppDatabase::removeUser(const QString &name)
{
    WriteLock locker(&s_writeMutex);
    auto *sm = SessionManager::instance();
    if (!sm->writeGateRefusal().isEmpty() || (sm->isLoggedIn() && !sm->canManageUsers())) {
        VFP_DEBUG << "用户删除被权限/写操作闸拒绝:" << name;
        return false;
    }
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareWrite(q, db,
                      QStringLiteral("DELETE FROM users WHERE name = ?"),
                      QStringLiteral("removeUser"))) {
        return false;
    }
    q.addBindValue(name);
    if (!q.exec()) {
        noteFailure(QStringLiteral("removeUser %1").arg(name), db, q.lastError().text());
        return false;
    }
    // 与 changeUserPassword 同口径：影响 0 行 = 该账户本来就不存在，调用方不该收到"已删除"
    if (q.numRowsAffected() <= 0) {
        noteFailure(QStringLiteral("removeUser %1").arg(name), db,
                    QStringLiteral("DELETE 影响 0 行（账户不存在）"), QStringLiteral("affected"));
        return false;
    }
    return true;
}

// ---- Operation logs ----

bool AppDatabase::logOperation(const QString &user, const QString &action, const QString &detail)
{
    WriteLock locker(&s_writeMutex);
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    // 返回 void：操作日志写不进去不该挡住业务动作，但失败必须留痕（原实现 prepare 没查，
    // 现场表现为"审计记录凭空少了一段"而日志里一个字都没有）
    if (!prepareWrite(q, db,
                      QStringLiteral("INSERT INTO operation_logs (user, action, detail) VALUES (?, ?, ?)"),
                      QStringLiteral("logOperation"))) {
        return false;
    }
    q.addBindValue(user.isEmpty() ? QStringLiteral("factory-recovery") : user);
    q.addBindValue(action);
    q.addBindValue(detail);
    if (!q.exec()) {
        noteFailure(QStringLiteral("logOperation %1").arg(action), db, q.lastError().text());
        return false;
    }
    return true;
}

QList<OperationLogRecord> AppDatabase::queryOperationLogs(const QDateTime &from, const QDateTime &to,
                                                           int limit, const QString &userFilter) const
{
    QList<OperationLogRecord> records;
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!prepareRead(q, db, QStringLiteral(
                           "SELECT id, user, action, detail, timestamp FROM operation_logs "
                           "WHERE timestamp BETWEEN ? AND ? AND (? = '' OR user = ?) "
                           "ORDER BY timestamp DESC, id DESC LIMIT ?"),
                     QStringLiteral("queryOperationLogs"))) {
        return records;
    }
    // QString() 绑定为 SQL NULL，NULL = '' 不成立 ⇒ 默认查询会返回 0 条；必须显式空串
    const QString filter = userFilter.isNull() ? QStringLiteral("") : userFilter;
    q.addBindValue(utcBindText(from));
    q.addBindValue(utcBindText(to));
    q.addBindValue(filter);
    q.addBindValue(filter);
    q.addBindValue(limit);
    if (!execRead(q, db, QStringLiteral("queryOperationLogs"))) return records;

    while (q.next()) {
        OperationLogRecord r;
        r.id = q.value(0).toInt();
        r.user = q.value(1).toString();
        r.action = q.value(2).toString();
        r.detail = q.value(3).toString();
        r.timestamp = readUtcTimestamp(q.value(4));
        records.append(r);
    }
    return records;
}

int AppDatabase::purgeOldRecords(int retainDays, bool *complete)
{
    if (retainDays < 1) retainDays = 30;
    // cutoff 与存储同口径（UTC）：用本地时间串会让清理边界比预期早一个时区偏移
    const QString cutoff = QDateTime::currentDateTimeUtc()
                               .addDays(-retainDays)
                               .toString(QString::fromLatin1(kTsFormat));

    int total = 0;
    bool allOk = true;
    const QSqlDatabase db = threadDatabase();

    // 表名 + 时间列（r19 P2）：feature_samples 用的是 created_at，其余是 timestamp。
    // 它原先不在清理列表里 ⇒ BLOB（缩略图/关键点/描述子）只增不减。
    struct PurgeTarget {
        const char *table;
        const char *tsColumn;
    };
    const PurgeTarget targets[] = {
        {"alarms", "timestamp"},
        {"inspection_results", "timestamp"},
        {"operation_logs", "timestamp"},
        {"feature_samples", "created_at"},
    };

    {
        // 写锁只覆盖 DELETEs（r19 P2）：原先把 VACUUM 也罩在锁内，而 VACUUM 会重写整个
        // 库文件——期间所有写排队在这把进程内锁上，还把界面拖住。
        WriteLock locker(&s_writeMutex);
        for (const PurgeTarget &t : targets) {
            QSqlQuery q(db);
            const QString op = QStringLiteral("purgeOldRecords %1").arg(QLatin1String(t.table));
            if (!prepareWrite(q, db,
                              QStringLiteral("DELETE FROM %1 WHERE %2 < ?")
                                  .arg(QLatin1String(t.table), QLatin1String(t.tsColumn)),
                              op)) {
                allOk = false;
                continue;   // 这条表本轮清不动，计数不含它
            }
            q.addBindValue(cutoff);
            if (q.exec()) {
                total += q.numRowsAffected();
            } else {
                allOk = false;
                noteFailure(op, db, q.lastError().text());
            }
        }
    }

    if (total > 0) {
        // VACUUM 在锁外（r19 P2）：SQLite 自己会拿库级排他锁，不需要我们再端一把进程内锁
        QSqlQuery vq(db);
        if (!vq.exec(QStringLiteral("VACUUM"))) {
            // 记录已删但库文件没收缩：现场问"为什么还在涨"时这条是唯一线索
            allOk = false;
            noteFailure(QStringLiteral("purgeOldRecords/VACUUM"), db, vq.lastError().text());
        }
        VFP_DEBUG << "AppDatabase::purgeOldRecords removed" << total
                  << "records older than" << retainDays << "days";
    }
    if (complete)
        *complete = allOk;
    return total;
}

QString AppDatabase::featureSampleWriteRefusalReason()
{
    SessionManager *sm = SessionManager::instance();
    if (const QString refusal = sm->writeGateRefusal(); !refusal.isEmpty())
        return refusal;
    if (sm->isLoggedIn() && !sm->canEditScheme())
        return QStringLiteral("当前角色无权修改特征库（需要工程师或以上角色）");
    return QString();
}

bool AppDatabase::saveFeatureSample(const FeatureSample &sample)
{
    WriteLock locker(&s_writeMutex);
    if (const QString refusal = featureSampleWriteRefusalReason(); !refusal.isEmpty()) {
        VFP_DEBUG << "特征样本保存被写操作闸或角色判据拒绝:" << sample.name << refusal;
        return false;
    }
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO feature_samples (name, detector, image, keypoints, descriptors,"
        " desc_rows, desc_cols, desc_type, created_at)"
        " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)"));
    q.addBindValue(sample.name);
    q.addBindValue(sample.detector);
    q.addBindValue(sample.imagePng);
    q.addBindValue(sample.keypoints);
    q.addBindValue(sample.descriptors);
    q.addBindValue(sample.descRows);
    q.addBindValue(sample.descCols);
    q.addBindValue(sample.descType);
    q.addBindValue(utcBindText(sample.createdAt.isValid() ? sample.createdAt
                                                          : QDateTime::currentDateTimeUtc()));
    if (!q.exec()) {
        noteFailure(QStringLiteral("saveFeatureSample"), db, q.lastError().text());
        return false;
    }
    return true;
}

QList<FeatureSample> AppDatabase::loadFeatureSamples(const QString &detector) const
{
    QList<FeatureSample> out;
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT id, name, detector, image, keypoints, descriptors,"
        " desc_rows, desc_cols, desc_type, created_at FROM feature_samples"
        " WHERE detector = ? ORDER BY id"));
    q.addBindValue(detector);
    if (!q.exec()) {
        noteFailure(QStringLiteral("loadFeatureSamples"), db, q.lastError().text());
        return out;
    }
    int skipped = 0;
    while (q.next()) {
        FeatureSample s;
        s.id = q.value(0).toInt();
        s.name = q.value(1).toString();
        s.detector = q.value(2).toString();
        s.imagePng = q.value(3).toByteArray();
        s.keypoints = q.value(4).toByteArray();
        s.descriptors = q.value(5).toByteArray();
        s.descRows = q.value(6).toInt();
        s.descCols = q.value(7).toInt();
        s.descType = q.value(8).toInt();
        s.createdAt = readUtcTimestamp(q.value(9));
        // 形状校验（2026-10-27 P2-4）：半写/损坏行跳过，不让坏 blob 进 BFMatcher
        if (!s.isValid()) {
            ++skipped;
            continue;
        }
        out.append(s);
    }
    if (skipped > 0)
        noteFailure(QStringLiteral("loadFeatureSamples/shape"),
                    db, QStringLiteral("跳过 %1 个损坏样本").arg(skipped));
    return out;
}

QList<FeatureSample> AppDatabase::loadFeatureSamplesMeta(const QString &detector) const
{
    // 元数据查询（2026-10-27 P3-4）：检索/按名查找不需要图像 BLOB——样本多了每次检索
    // 都搬几百 MB，现场明显卡顿。图像只在预览时取。
    QList<FeatureSample> out;
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT id, name, detector, keypoints, descriptors,"
        " desc_rows, desc_cols, desc_type, created_at FROM feature_samples"
        " WHERE detector = ? ORDER BY id"));
    q.addBindValue(detector);
    if (!q.exec()) {
        noteFailure(QStringLiteral("loadFeatureSamplesMeta"), db, q.lastError().text());
        return out;
    }
    while (q.next()) {
        FeatureSample s;
        s.id = q.value(0).toInt();
        s.name = q.value(1).toString();
        s.detector = q.value(2).toString();
        s.keypoints = q.value(3).toByteArray();
        s.descriptors = q.value(4).toByteArray();
        s.descRows = q.value(5).toInt();
        s.descCols = q.value(6).toInt();
        s.descType = q.value(7).toInt();
        s.createdAt = readUtcTimestamp(q.value(8));
        if (!s.isValid())
            continue;
        out.append(s);
    }
    return out;
}

bool AppDatabase::deleteFeatureSample(int id)
{
    WriteLock locker(&s_writeMutex);
    if (const QString refusal = featureSampleWriteRefusalReason(); !refusal.isEmpty()) {
        VFP_DEBUG << "特征样本删除被写操作闸或角色判据拒绝:" << id << refusal;
        return false;
    }
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM feature_samples WHERE id = ?"));
    q.addBindValue(id);
    if (!q.exec()) {
        noteFailure(QStringLiteral("deleteFeatureSample"), db, q.lastError().text());
        return false;
    }
    return q.numRowsAffected() > 0;
}

bool AppDatabase::clearFeatureSamples()
{
    WriteLock locker(&s_writeMutex);
    if (const QString refusal = featureSampleWriteRefusalReason(); !refusal.isEmpty()) {
        VFP_DEBUG << "特征库清空被写操作闸或角色判据拒绝:" << refusal;
        return false;
    }
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral("DELETE FROM feature_samples"))) {
        noteFailure(QStringLiteral("clearFeatureSamples"), db, q.lastError().text());
        return false;
    }
    return true;
}

FeatureSample AppDatabase::loadFeatureSampleByName(const QString &name) const
{
    // 按名取单行（含图像 BLOB）：FeatureMatch 按名做参照时用——比"整库读完再找名"
    // 省掉全部图像传输（2026-10-27 P3-4）。
    FeatureSample s;
    const QSqlDatabase db = threadDatabase();
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT id, name, detector, image, keypoints, descriptors,"
        " desc_rows, desc_cols, desc_type, created_at FROM feature_samples"
        " WHERE name = ? ORDER BY id DESC LIMIT 1"));
    q.addBindValue(name);
    if (!q.exec()) {
        noteFailure(QStringLiteral("loadFeatureSampleByName"), db, q.lastError().text());
        return s;
    }
    if (!q.next())
        return s;
    s.id = q.value(0).toInt();
    s.name = q.value(1).toString();
    s.detector = q.value(2).toString();
    s.imagePng = q.value(3).toByteArray();
    s.keypoints = q.value(4).toByteArray();
    s.descriptors = q.value(5).toByteArray();
    s.descRows = q.value(6).toInt();
    s.descCols = q.value(7).toInt();
    s.descType = q.value(8).toInt();
    s.createdAt = readUtcTimestamp(q.value(9));
    return s;
}
