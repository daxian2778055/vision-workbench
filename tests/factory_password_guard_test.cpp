// A1-①「出厂默认口令 → 写操作闸」的行为锁定测试（纯逻辑，不起 GUI）
//
// 为什么需要它：改密之前的实现是"登录后弹一次告警然后照常放行"，而且全仓没有任何
// 修改口令的接口（用户管理只能增删），那条告警在现场根本无法执行——等于出厂口令永久有效。
// 现在收口为：出厂口令仍在用 ⇒ 配置写入类权限一律为假 + 方案落盘被持久化层拒绝，
// 直到 admin 的口令被真正改掉。本套件锁住两件事：
//   1) 闸的覆盖面（Admin 也拦、运行不拦）与 fail-closed 方向——三条写入路径都要有直接
//      断言：saveProject、exportEncryptedProject、用户表 addUser/removeUser（W-1① 补）；
//   2) 解锁路径确实有效：改密成功后出厂口令判定消失、方案能落盘。
// 未覆盖（如实写明）：ProjectManager::saveProjectInteractive() 的拒绝路径先弹
// QMessageBox（模态），无头环境跑不动 ⇒ 不断言它；改为锁住它内部调用的同一条判据
// （writeGateRefusal_isTheSinglePredicate），弹框与顺序由代码走查保证。
#include <QtTest/QtTest>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>   // probeExec 要把驱动原文当断言消息交出去

#include "AppDatabase.h"
#include "SessionManager.h"
#include "FactoryPasswordGuard.h"
#include "ProjectManager.h"

class FactoryPasswordGuardTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void writesLock_disablesConfigPermissionsEvenForAdmin();
    void flowStartGate_refusesWhileWritesBlocked();
    void retire_refusesWhenFactoryPasswordWrong();
    void retire_rejectsWeakOrMismatchedNewPassword();
    void saveProject_refusedWhileWritesBlocked();
    void exportEncryptedProject_refusedWhileWritesBlocked();
    void writeGateRefusal_isTheSinglePredicate();
    void sessionSignals_emittedOnLoginLogoutAndGate();   // P10：会话/写闸信号必须发出
    void userTableWrites_refusedWhileWritesBlocked();
    void retire_unlocksWritesOnSuccess();
    void saveProject_allowedAfterRetire();
    void userTableWrites_allowedAfterRetire();
    void changeAdminPassword_refusesWrongCurrentAndWeakNew();
    void changeAdminPassword_updatesHashAfterRetire();
    void changePassword_failsForUnknownUser();
    // 第九轮复核 P1-1：读不到用户表时闸必须保持禁止，解锁通道也走不通（本腿排最后，
    // 它要 DROP users 表，前面每条腿的前提都是「这张表读得出来」）。
    void stateUnreadable_keepsWritesBlockedAndRefusesRetire();

private:
    QTemporaryDir m_tempDir;
};

void FactoryPasswordGuardTest::initTestCase()
{
    QVERIFY2(m_tempDir.isValid(), "无法创建临时目录");
    // 独立临时库：AppDatabase 建表时会自动插入 admin/admin，正是本套件要验证的默认态
    QVERIFY2(AppDatabase::instance()->initialize(m_tempDir.filePath(QStringLiteral("guard.db"))),
             "数据库初始化失败");
    // 三态之后这句才真正是「前提」：读不通的话本套件的断言全部失去夹具，必须当场停在这里。
    QVERIFY2(AppDatabase::instance()->adminPasswordState() == AdminPasswordState::InUse,
             "新建库应读得出出厂口令在用（否则本套件的断言全部失去前提）");
}

void FactoryPasswordGuardTest::sessionSignals_emittedOnLoginLogoutAndGate()
{
    auto *s = SessionManager::instance();
    s->logout();
    s->setWritesBlocked(false);   // 确保初态干净，下面的置位才会真发信号
    QSignalSpy sessionSpy(s, &SessionManager::sessionChanged);
    QSignalSpy gateSpy(s, &SessionManager::writesLockChanged);
    QVERIFY(sessionSpy.isValid());
    QVERIFY(gateSpy.isValid());

    s->login(QStringLiteral("u10"), QStringLiteral("Engineer"));
    QCOMPARE(sessionSpy.count(), 1);
    QCOMPARE(sessionSpy.at(0).at(0).toString(), QStringLiteral("u10"));
    s->logout();
    QCOMPARE(sessionSpy.count(), 2);
    s->setWritesBlocked(true);
    QCOMPARE(gateSpy.count(), 1);
    s->setWritesBlocked(false);
    QCOMPARE(gateSpy.count(), 2);

    // 恢复干净状态，避免影响后续用例
    s->setWritesBlocked(false);
    s->logout();
}

void FactoryPasswordGuardTest::writesLock_disablesConfigPermissionsEvenForAdmin()
{
    auto *s = SessionManager::instance();
    s->login(QStringLiteral("tester"), QStringLiteral("Admin"));

    s->setWritesBlocked(false);
    QVERIFY(s->canEditScheme());
    QVERIFY(s->canManageUsers());
    QVERIFY(s->canConfigCommunications());

    s->setWritesBlocked(true);
    QVERIFY2(!s->canEditScheme(), "闸开启后 Admin 仍可编辑方案：闸未接进权限判断");
    QVERIFY2(!s->canManageUsers(), "闸开启后仍可增删用户：拿到出厂口令就能建后门账户");
    QVERIFY2(!s->canConfigCommunications(), "闸开启后仍可改通信配置");

    s->setWritesBlocked(false);
}

// 173 行拍板：闸开不发新跑——canRunFlow 从「只看登录」翻成「登录且闸未开」。
// A1 的产线不停线原义保持在运行态那半边（正在跑的流程不被打断），这里判的是新一次发起；
// 原先那条「有意不加闸」的单向钉腿就地翻成三向（基线放行/闸开拒/解除恢复）。
void FactoryPasswordGuardTest::flowStartGate_refusesWhileWritesBlocked()
{
    auto *s = SessionManager::instance();
    s->login(QStringLiteral("operator"), QStringLiteral("Operator"));

    QVERIFY2(s->canRunFlow(), "闸未开时登录即可运行：基线不得错杀正常操作");

    s->setWritesBlocked(true);
    QVERIFY2(!s->canRunFlow(),
             "闸开启须拦新跑：出厂口令未改的会话不得再发起一轮脚本/流程运行");

    s->setWritesBlocked(false);
    QVERIFY2(s->canRunFlow(), "闸解除后运行恢复（改密成功即恢复发跑，无需重登）");

    // V1：Viewer（含 --preview-ui 只读预览）即使闸解除也不得发跑
    s->login(QStringLiteral("viewer"), QStringLiteral("Viewer"));
    QVERIFY2(!s->canRunFlow(), "只读预览角色不得发起运行");
    s->login(QStringLiteral("operator"), QStringLiteral("Operator"));
}

void FactoryPasswordGuardTest::retire_refusesWhenFactoryPasswordWrong()
{
    QVERIFY2(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::InUse,
             "本用例前提：出厂口令仍在使用，闸应处于开启态");

    QString error;
    const bool ok = FactoryPasswordGuard::retireFactoryPassword(
        QStringLiteral("not-the-factory-password"),
        QStringLiteral("N3wStrongPass"), QStringLiteral("N3wStrongPass"), &error);

    QVERIFY2(!ok, "出厂口令填错却改密成功：任何人都能替 admin 改口令");
    QVERIFY2(!error.isEmpty(), "失败必须给出原因，不能静默");
    QVERIFY2(SessionManager::instance()->writesBlocked(), "改密失败后闸必须仍然开启");
    QVERIFY(AppDatabase::instance()->adminPasswordState() == AdminPasswordState::InUse);
}

void FactoryPasswordGuardTest::retire_rejectsWeakOrMismatchedNewPassword()
{
    QVERIFY(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::InUse);

    QString error;
    // 过短
    QVERIFY(!FactoryPasswordGuard::retireFactoryPassword(
        QStringLiteral("admin"), QStringLiteral("123"), QStringLiteral("123"), &error));
    QVERIFY(!error.isEmpty());
    // 两次输入不一致
    QVERIFY(!FactoryPasswordGuard::retireFactoryPassword(
        QStringLiteral("admin"), QStringLiteral("N3wStrongPass"), QStringLiteral("N3wOtherPass"), &error));
    QVERIFY(!error.isEmpty());
    // 改来改去还是出厂口令（绕一圈等于没改）
    QVERIFY(!FactoryPasswordGuard::retireFactoryPassword(
        QStringLiteral("admin"), QStringLiteral("admin"), QStringLiteral("admin"), &error));
    QVERIFY(!error.isEmpty());

    QVERIFY2(AppDatabase::instance()->adminPasswordState() == AdminPasswordState::InUse,
             "三次非法输入后口令不应被改动");
    QVERIFY2(SessionManager::instance()->writesBlocked(), "失败路径不得解锁");
}

void FactoryPasswordGuardTest::saveProject_refusedWhileWritesBlocked()
{
    QVERIFY(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::InUse);
    SessionManager::instance()->setWritesBlocked(true);

    const QString path = m_tempDir.filePath(QStringLiteral("blocked.vfp"));
    ProjectManager pm;
    QVERIFY2(!pm.saveProject(path, {}), "闸开启时方案仍能落盘：持久化层未收口");
    QVERIFY2(!QFileInfo::exists(path), "拒绝后不得留下（哪怕是空的）方案文件");
}

// S-3：三条方案/账户写入路径各是独立的一处代码，只测一处等于另外两处可以被人删掉而全绿。
void FactoryPasswordGuardTest::exportEncryptedProject_refusedWhileWritesBlocked()
{
    QVERIFY(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::InUse);
    SessionManager::instance()->setWritesBlocked(true);

    const QString path = m_tempDir.filePath(QStringLiteral("blocked.vfps"));
    ProjectManager pm;
    QVERIFY2(!pm.exportEncryptedProject(path, {}, QStringLiteral("P@ssphrase-1"), false),
             "闸开启时加密方案仍能导出：持久化层未收口");
    QVERIFY2(!QFileInfo::exists(path), "拒绝后不得留下（哪怕是空的）导出包");
}

// W-1：所有写入路径与菜单可用态必须取同一个理由串。判据一旦各写一份，
// "文案说禁了、代码没禁"就会重演（本用例把这条锁住）。
void FactoryPasswordGuardTest::writeGateRefusal_isTheSinglePredicate()
{
    auto *s = SessionManager::instance();

    s->setWritesBlocked(false);
    QVERIFY2(s->writeGateRefusal().isEmpty(), "闸关闭时判据必须放行（返回非空即拒绝一切写入）");

    s->setWritesBlocked(true);
    const QString refusal = s->writeGateRefusal();
    QVERIFY2(!refusal.isEmpty(), "闸开启时判据必须给出拒绝理由");
    QVERIFY2(refusal.contains(QStringLiteral("admin/admin")),
             "理由要点明是哪把口令没换，否则用户不知道该做什么");
    QVERIFY2(refusal.contains(QStringLiteral("画布")),
             "P0：理由须点名画布与模块编辑这格新禁面——内存里改完脚本/参数立刻跑，落库闸拦不住");
    QVERIFY2(s->canvasEditShouldBeLocked(false),
             "P0 组合判据：闸开启应锁画布编辑——即便流程没在跑");
    QVERIFY2(s->canvasEditShouldBeLocked(true),
             "P0 组合判据：运行态锁图与写闸取或，任一开启都得锁");

    s->login(QStringLiteral("root"), QStringLiteral("Admin"));
    QVERIFY(!s->canEditScheme());
    QVERIFY(!s->canManageUsers());
    QVERIFY2(!s->canConfigCommunications(),
             "W-1②：该谓词已接进 MainWindow 的通信菜单，判据不得再退化成死码");
    s->setWritesBlocked(false);
    QVERIFY2(!s->canvasEditShouldBeLocked(false),
             "P0 组合判据：闸解除且流程未跑，画布照常可编辑");
    QVERIFY2(s->canvasEditShouldBeLocked(true),
             "P0 组合判据：闸解除但流程在跑，仍按运行态锁图");

    // P9：Operator 角色必须锁画布（此前只靠菜单禁用，画布双击/右键/工具库加节点能绕过）
    s->login(QStringLiteral("op"), QStringLiteral("Operator"));
    QVERIFY2(!s->canEditScheme(), "Operator 不应有编辑方案的权限");
    QVERIFY2(s->canvasEditShouldBeLocked(false),
             "P9：Operator 登录后即使闸未开、流程没跑，画布也必须锁——堵住菜单禁用后的旁路");
    s->logout();
}

// W-1①：闸此前只管方案文件；用户管理只灰菜单，而改密弹框一直宣称"用户管理已被禁止"
void FactoryPasswordGuardTest::userTableWrites_refusedWhileWritesBlocked()
{
    QVERIFY(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::InUse);
    SessionManager::instance()->setWritesBlocked(true);

    QVERIFY2(!AppDatabase::instance()->addUser(QStringLiteral("gate_probe_blocked"),
                                               QStringLiteral("Xy7#mKp2q"), QStringLiteral("Admin")),
             "闸开启时仍能建用户：拿到出厂口令就能开后门账户");
    QVERIFY2(!AppDatabase::instance()->removeUser(QStringLiteral("admin")),
             "闸开启时仍能删用户");

    QStringList names;
    for (const UserRecord &u : AppDatabase::instance()->queryUsers()) {
        names << u.name;
    }
    QVERIFY2(!names.contains(QStringLiteral("gate_probe_blocked")), "拒绝后用户表里不得出现该账户");
    QVERIFY2(names.contains(QStringLiteral("admin")), "拒绝删用户后 admin 必须还在表里");

    SessionManager::instance()->setWritesBlocked(false);
}

void FactoryPasswordGuardTest::retire_unlocksWritesOnSuccess()
{
    QVERIFY(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::InUse);

    QString error;
    const bool ok = FactoryPasswordGuard::retireFactoryPassword(
        QStringLiteral("admin"),
        QStringLiteral("N3wStrongPass"), QStringLiteral("N3wStrongPass"), &error);

    QVERIFY2(ok, qPrintable(error.isEmpty() ? QStringLiteral("改密失败且未给出原因") : error));
    QVERIFY2(!SessionManager::instance()->writesBlocked(), "改密成功后写操作闸应自动解除");
    // 「消失」必须是被读出来的 Retired：判不出（Unreadable）在这一格同样会把闸留着不放，
    // 那说明改密其实没落地，本腿的结论就不能算成立。
    QVERIFY2(AppDatabase::instance()->adminPasswordState() == AdminPasswordState::Retired,
             "出厂口令判定应读得出 Retired（而不是判不出）");
    QVERIFY(AppDatabase::instance()->authenticateUser(QStringLiteral("admin"),
                                                     QStringLiteral("N3wStrongPass")));
    QVERIFY2(!AppDatabase::instance()->authenticateUser(QStringLiteral("admin"),
                                                       QStringLiteral("admin")),
             "旧出厂口令仍能登录：哈希未被真正覆盖");
}

// 反向对照：上一用例的"拒绝"不是环境造成的假象——解锁后同一条写路径必须能成功
void FactoryPasswordGuardTest::saveProject_allowedAfterRetire()
{
    QVERIFY2(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::Retired,
             "前提：出厂口令已被改掉（依赖 retire_unlocksWritesOnSuccess 先跑）");

    const QString path = m_tempDir.filePath(QStringLiteral("allowed.vfp"));
    ProjectManager pm;
    QVERIFY2(pm.saveProject(path, {}), "解锁后方案保存仍失败：上一用例的拒绝没有说服力");
    QVERIFY2(QFileInfo::exists(path), "方案文件应已生成");
}

// 反向对照：解锁后同一条用户表写路径必须能成功，证明上一条的"拒绝"不是 addUser 本身坏掉
void FactoryPasswordGuardTest::userTableWrites_allowedAfterRetire()
{
    QVERIFY2(AppDatabase::instance()->addUser(QStringLiteral("gate_probe_ok"),
                                              QStringLiteral("Xy7#mKp2q"), QStringLiteral("Operator")),
             "解锁后仍拒绝建用户：上一条用例的拒绝没有说服力");
    QVERIFY(AppDatabase::instance()->removeUser(QStringLiteral("gate_probe_ok")));
}

void FactoryPasswordGuardTest::changeAdminPassword_refusesWrongCurrentAndWeakNew()
{
    QVERIFY2(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::Retired,
             "前提：出厂口令已被改掉");

    QString error;
    QVERIFY2(!FactoryPasswordGuard::changeAdminPassword(
                 QStringLiteral("wrong-pass"),
                 QStringLiteral("Another9x"), QStringLiteral("Another9x"), &error),
             "当前口令错误时仍改密成功");
    QVERIFY2(!error.isEmpty(), "当前口令错误必须给出原因");
    QVERIFY(AppDatabase::instance()->authenticateUser(QStringLiteral("admin"),
                                                     QStringLiteral("N3wStrongPass")));

    error.clear();
    QVERIFY2(!FactoryPasswordGuard::changeAdminPassword(
                 QStringLiteral("N3wStrongPass"),
                 QStringLiteral("123"), QStringLiteral("123"), &error),
             "过短新口令仍被接受");
    QVERIFY(AppDatabase::instance()->authenticateUser(QStringLiteral("admin"),
                                                     QStringLiteral("N3wStrongPass")));
}

void FactoryPasswordGuardTest::changeAdminPassword_updatesHashAfterRetire()
{
    QVERIFY2(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::Retired,
             "前提：出厂口令已被改掉");

    QString error;
    QVERIFY2(FactoryPasswordGuard::changeAdminPassword(
                 QStringLiteral("N3wStrongPass"),
                 QStringLiteral("R3tiredPass"), QStringLiteral("R3tiredPass"), &error),
             qPrintable(error.isEmpty() ? QStringLiteral("停用后改密失败且未给出原因") : error));
    QVERIFY(AppDatabase::instance()->authenticateUser(QStringLiteral("admin"),
                                                     QStringLiteral("R3tiredPass")));
    QVERIFY2(!AppDatabase::instance()->authenticateUser(QStringLiteral("admin"),
                                                       QStringLiteral("N3wStrongPass")),
             "旧口令仍能登录：哈希未被真正覆盖");
    QVERIFY2(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::Retired,
             "停用后改密不得把写闸重新拉上");

    // 后续 Unreadable 腿不依赖具体口令，但仍把口令改回，避免夹具状态 silently 漂移
    error.clear();
    QVERIFY2(FactoryPasswordGuard::changeAdminPassword(
                 QStringLiteral("R3tiredPass"),
                 QStringLiteral("N3wStrongPass"), QStringLiteral("N3wStrongPass"), &error),
             qPrintable(error));
}

void FactoryPasswordGuardTest::changePassword_failsForUnknownUser()
{
    // 影响 0 行必须报失败：否则调用方会以为口令已改，闸也就被错误解除
    QVERIFY2(!AppDatabase::instance()->changeUserPassword(
                 QStringLiteral("no_such_user"), QStringLiteral("Whatever123")),
             "给不存在的用户改口令返回了成功");
}

// 第九轮复核 P1-1：读不到用户表不等于出厂口令已改掉。
// 这条腿要推的是两处 fail-open 出口——refreshWritesLock 放开闸、retireFactoryPassword 报成功；
// 旧口径里这两处都只认 bool 的 false，一次 database is locked 就能把闸解开。
void FactoryPasswordGuardTest::stateUnreadable_keepsWritesBlockedAndRefusesRetire()
{
    AppDatabase *db = AppDatabase::instance();
    QVERIFY2(db->adminPasswordState() == AdminPasswordState::Retired,
             "前提：前面的用例已把出厂口令改掉，本腿要看的是它翻成 Unreadable");

    QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                  QStringLiteral("guard_probe_unreadable"));
    probe.setDatabaseName(db->databasePath());
    QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
    {
        QSqlQuery drop(probe);
        QVERIFY2(drop.exec(QStringLiteral("DROP TABLE users")), qPrintable(drop.lastError().text()));
    }
    probe.close();
    QSqlDatabase::removeDatabase(QStringLiteral("guard_probe_unreadable"));

    QVERIFY2(db->adminPasswordState() == AdminPasswordState::Unreadable,
             "表已不在，判定却交出了一个实答案");
    const AdminPasswordState afterRefresh = FactoryPasswordGuard::refreshWritesLock();
    qDebug().noquote() << QStringLiteral("[U133-GATE-UNREADABLE] state=%1 writes_blocked=%2")
                              .arg(afterRefresh == AdminPasswordState::Unreadable ?
                                       "unreadable" : "other")
                              .arg(SessionManager::instance()->writesBlocked() ? "yes" : "no");
    QVERIFY2(afterRefresh == AdminPasswordState::Unreadable, qPrintable(db->lastDatabaseError()));
    QVERIFY2(SessionManager::instance()->writesBlocked(),
             "读不到用户表却把写操作闸放开：拿到出厂口令的人从此能改方案、能建账户");

    // 解锁通道也得走不通——它是放开这条闸的唯一入口
    QString error;
    QVERIFY2(!FactoryPasswordGuard::retireFactoryPassword(QStringLiteral("admin"),
                 QStringLiteral("N3wStrongPass"), QStringLiteral("N3wStrongPass"), &error),
             "读不到用户表却能「改密成功」：那是从判不出这个口子把闸解开");
    QVERIFY2(!error.isEmpty(), "拒绝必须给出原因，不能静默");
    QVERIFY2(error.contains(QStringLiteral("读不到用户表")), qPrintable(error));
    QVERIFY2(SessionManager::instance()->writesBlocked(), "改密被拒后闸仍须保持禁止");

    // 恢复对照：表建回来、判定重新做得出来，同一条通道才重新走得通。
    // 没有这一格，上面的拒绝只是「retireFactoryPassword 坏掉了」而不是这条判据在起作用。
    QSqlDatabase back = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                 QStringLiteral("guard_probe_restore"));
    back.setDatabaseName(db->databasePath());
    QVERIFY2(back.open(), qPrintable(back.lastError().text()));
    {
        QSqlQuery make(back);
        QVERIFY2(make.exec(QStringLiteral(
            "CREATE TABLE users ("
            "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  name TEXT UNIQUE NOT NULL,"
            "  password_hash TEXT NOT NULL,"
            "  role TEXT NOT NULL DEFAULT 'Operator',"
            "  created_at DATETIME DEFAULT CURRENT_TIMESTAMP)")),
                 qPrintable(make.lastError().text()));
        QSqlQuery seed(back);
        QVERIFY2(seed.exec(QStringLiteral(
            "INSERT INTO users (name, password_hash, role) VALUES ('admin', '%1', 'Admin')")
            .arg(AppDatabase::createPasswordHash(QStringLiteral("N3wStrongPass")))),
             qPrintable(seed.lastError().text()));
    }
    back.close();
    QSqlDatabase::removeDatabase(QStringLiteral("guard_probe_restore"));

    QVERIFY2(FactoryPasswordGuard::refreshWritesLock() == AdminPasswordState::Retired,
             "表建回来后判定应重新读得出 Retired");
    QVERIFY2(!SessionManager::instance()->writesBlocked(),
             "判定恢复后闸应自动放开（否则前一条的拒绝就不是因为读不到）");
    SessionManager::instance()->setWritesBlocked(false);
}

QTEST_GUILESS_MAIN(FactoryPasswordGuardTest)

#include "factory_password_guard_test.moc"
