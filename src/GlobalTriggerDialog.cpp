#include "GlobalTriggerDialog.h"
#include "WindowGeometryPolicy.h"
#include <QShowEvent>
#include "GlobalTriggerManager.h"
#include "SchemeSwitchTable.h"
#include "CommunicationManager.h"
#include "AppLog.h"
#include "SessionManager.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QInputDialog>
#include <QLabel>
#include <QFileInfo>

/// S5：默认目标流程名用"当前第一个真实流程名"，避免 L2 后按页签序号猜名（"流程 1" 可能不存在）。
static QString defaultTargetFlowName()
{
    return GlobalTriggerManager::instance()->registeredFlowNames().value(0,
                                                                       QStringLiteral("流程 1"));
}

bool ensureTriggerConfigWritable(QWidget *parent, const QString &action)
{
    const QString refusal = GlobalTriggerDialog::writeRefusalReason();
    if (refusal.isEmpty())
        return true;
    VFP_DEBUG << "全局触发配置操作被写操作闸或角色权限拒绝:" << action << refusal;
    QMessageBox::warning(parent, QStringLiteral("权限不足"),
                         QStringLiteral("全局触发配置操作未执行：%1（%2）").arg(action, refusal));
    return false;
}

GlobalTriggerDialog::GlobalTriggerDialog(QWidget *parent)
    : QDialog(parent)
{
    setupUI();
    refreshTriggerTable();
    refreshWriteAccess();
    SessionManager *session = SessionManager::instance();
    connect(session, &SessionManager::sessionChanged, this, [this]() { refreshWriteAccess(); });
    connect(session, &SessionManager::writesLockChanged, this, [this]() { refreshWriteAccess(); });
}

QString GlobalTriggerDialog::writeRefusalReason()
{
    return GlobalTriggerManager::configWriteRefusalReason();
}

void GlobalTriggerDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
}

void GlobalTriggerDialog::refreshWriteAccess()
{
    const QString refusal = writeRefusalReason();
    const bool writable = refusal.isEmpty();
    for (QPushButton *b : {m_addStringBtn, m_addEventBtn, m_removeBtn}) {
        if (b)
            b->setEnabled(writable);
    }
    m_readOnlyHint->setVisible(!writable);
    m_readOnlyHint->setText(writable ? QString() : QStringLiteral("只读：%1").arg(refusal));
}

GlobalTriggerDialog::~GlobalTriggerDialog()
{
}

void GlobalTriggerDialog::setupUI()
{
    setWindowTitle(QStringLiteral("\u5168\u5C40\u89E6\u53D1\u914D\u7F6E"));
    setMinimumSize(700, 400);
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    auto *mainLayout = new QVBoxLayout(this);

    auto *titleLabel = new QLabel(QStringLiteral("<b>\u5168\u5C40\u89E6\u53D1</b>"));
    titleLabel->setStyleSheet("font-size: 14px;");
    mainLayout->addWidget(titleLabel);

    m_infoLabel = new QLabel(QStringLiteral(
        "\u914D\u7F6E\u89E6\u53D1\u6E90\u4E0E\u6267\u884C\u6D41\u7A0B\u7684\u6620\u5C04\u5173\u7CFB\u3002\n"
        "\u652F\u6301\u4E24\u79CD\u89E6\u53D1\u6A21\u5F0F: \u5B57\u7B26\u4E32\u89E6\u53D1(\u5339\u914D\u901A\u4FE1\u6570\u636E) / \u4E8B\u4EF6\u89E6\u53D1(\u5339\u914D\u63A5\u6536\u4E8B\u4EF6)"
    ));
    m_infoLabel->setWordWrap(true);
    m_infoLabel->setStyleSheet("color: gray; font-size: 11px;");
    mainLayout->addWidget(m_infoLabel);

    m_triggerTable = new QTableWidget();
    m_triggerTable->setObjectName(QStringLiteral("globalTriggerTable"));   // 供回归测试按名定位
    m_triggerTable->setColumnCount(5);
    m_triggerTable->setHorizontalHeaderLabels({
        QStringLiteral("\u89E6\u53D1\u540D\u79F0"),
        QStringLiteral("\u89E6\u53D1\u7C7B\u578B"),
        QStringLiteral("\u89E6\u53D1\u6E90"),
        QStringLiteral("\u76EE\u6807\u6D41\u7A0B"),
        QStringLiteral("\u89E6\u53D1\u6B21\u6570")
    });
    m_triggerTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_triggerTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_triggerTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_triggerTable->horizontalHeader()->setStretchLastSection(true);
    mainLayout->addWidget(m_triggerTable);

    auto *btnLayout = new QHBoxLayout();
    m_addStringBtn = new QPushButton(QStringLiteral("\u6DFB\u52A0\u5B57\u7B26\u4E32\u89E6\u53D1"));
    m_addStringBtn->setObjectName(QStringLiteral("globalTriggerAddStringBtn"));
    m_addEventBtn = new QPushButton(QStringLiteral("\u6DFB\u52A0\u4E8B\u4EF6\u89E6\u53D1"));
    m_addEventBtn->setObjectName(QStringLiteral("globalTriggerAddEventBtn"));
    m_removeBtn = new QPushButton(QStringLiteral("\u5220\u9664\u89E6\u53D1"));
    m_removeBtn->setObjectName(QStringLiteral("globalTriggerRemoveBtn"));

    btnLayout->addWidget(m_addStringBtn);
    btnLayout->addWidget(m_addEventBtn);
    btnLayout->addWidget(m_removeBtn);
    m_readOnlyHint = new QLabel();
    m_readOnlyHint->setObjectName(QStringLiteral("globalTriggerReadOnlyHint"));
    m_readOnlyHint->setStyleSheet(QStringLiteral("color:#b04a4a;"));
    btnLayout->addWidget(m_readOnlyHint);
    btnLayout->addStretch();

    m_closeBtn = new QPushButton(QStringLiteral("\u5173\u95ED"));
    m_closeBtn->setObjectName(QStringLiteral("globalTriggerCloseBtn"));
    btnLayout->addWidget(m_closeBtn);
    mainLayout->addLayout(btnLayout);

    connect(m_addStringBtn, &QPushButton::clicked, this, &GlobalTriggerDialog::onAddStringTrigger);
    connect(m_addEventBtn, &QPushButton::clicked, this, &GlobalTriggerDialog::onAddEventTrigger);
    connect(m_removeBtn, &QPushButton::clicked, this, &GlobalTriggerDialog::onRemoveTrigger);
    connect(m_closeBtn, &QPushButton::clicked, this, &GlobalTriggerDialog::onApply);
}

void GlobalTriggerDialog::refreshTriggerTable()
{
    m_triggerTable->setRowCount(0);
    auto triggers = GlobalTriggerManager::instance()->allTriggers();

    for (const auto &t : triggers) {
        int row = m_triggerTable->rowCount();
        m_triggerTable->insertRow(row);
        m_triggerTable->setItem(row, 0, new QTableWidgetItem(t.id));

        QString typeStr;
        if (t.type == GlobalTriggerManager::STRING_TRIGGER)
            typeStr = QStringLiteral("\u5B57\u7B26\u4E32\u89E6\u53D1");
        else
            typeStr = QStringLiteral("\u4E8B\u4EF6\u89E6\u53D1");
        m_triggerTable->setItem(row, 1, new QTableWidgetItem(typeStr));
        m_triggerTable->setItem(row, 2, new QTableWidgetItem(t.triggerSource));
        m_triggerTable->setItem(row, 3, new QTableWidgetItem(t.flowName));

        auto *countItem = new QTableWidgetItem(QString::number(t.triggerCount));
        countItem->setForeground(t.triggerCount > 0 ? QColor(0, 128, 0) : Qt::gray);
        m_triggerTable->setItem(row, 4, countItem);
    }

    // WS-07：方案自动切换表（全局触发 › 切换方案）——只读展示，配置入口在「设置 › 方案设置」
    const SchemeSwitchTable::Config switchCfg = SchemeSwitchTable::loadConfig();
    for (const auto &e : switchCfg.entries) {
        if (!e.enabled)
            continue;
        const int row = m_triggerTable->rowCount();
        m_triggerTable->insertRow(row);
        m_triggerTable->setItem(row, 0, new QTableWidgetItem(QStringLiteral("scheme_switch")));
        m_triggerTable->setItem(row, 1, new QTableWidgetItem(QStringLiteral("切换方案")));
        m_triggerTable->setItem(row, 2, new QTableWidgetItem(e.commString));
        m_triggerTable->setItem(row, 3, new QTableWidgetItem(QFileInfo(e.path).fileName()));
        auto *countItem = new QTableWidgetItem(QStringLiteral("—"));
        countItem->setForeground(Qt::gray);
        m_triggerTable->setItem(row, 4, countItem);
    }
    m_triggerTable->resizeColumnsToContents();
}

void GlobalTriggerDialog::onAddStringTrigger()
{
    if (!ensureTriggerConfigWritable(this, QStringLiteral("添加字符串触发")))
        return;
    bool ok = false;
    QString triggerChar = QInputDialog::getText(this,
        QStringLiteral("\u6DFB\u52A0\u5B57\u7B26\u4E32\u89E6\u53D1"),
        QStringLiteral("\u89E6\u53D1\u5B57\u7B26:"),
        QLineEdit::Normal, QStringLiteral("start"), &ok);
    if (!ok || triggerChar.trimmed().isEmpty()) return;

    QString flowName = QInputDialog::getText(this,
        QStringLiteral("\u76EE\u6807\u6D41\u7A0B"),
        QStringLiteral("\u76EE\u6807\u6D41\u7A0B\u540D\u79F0:"),
        QLineEdit::Normal, defaultTargetFlowName(), &ok);
    if (!ok || flowName.trimmed().isEmpty()) return;

    // 返回假只可能是前缀冲突（空参已在前门拦住）：把冲突讲给配置的人，否则消失得无声
    if (!GlobalTriggerManager::instance()->setStringTrigger(triggerChar.trimmed(), flowName.trimmed())) {
        QMessageBox::warning(this, QStringLiteral("触发器未添加"),
                             QStringLiteral("触发源「%1」与既有触发源互为前缀——前缀匹配下命中谁是未定序的，"
                                            "两个岗位会随机轮换。请先取消关联的既有触发源再配。")
                                 .arg(triggerChar.trimmed()));
    }
    refreshTriggerTable();
}

void GlobalTriggerDialog::onAddEventTrigger()
{
    if (!ensureTriggerConfigWritable(this, QStringLiteral("添加事件触发")))
        return;
    bool ok = false;
    QStringList eventIds = CommunicationManager::instance()->receiveEventIds();
    if (eventIds.isEmpty()) {
        // Allow manual entry
        QString eventId = QInputDialog::getText(this,
            QStringLiteral("\u6DFB\u52A0\u4E8B\u4EF6\u89E6\u53D1"),
            QStringLiteral("\u4E8B\u4EF6ID:"),
            QLineEdit::Normal, QString(), &ok);
        if (!ok || eventId.trimmed().isEmpty()) return;

        QString flowName = QInputDialog::getText(this,
            QStringLiteral("\u76EE\u6807\u6D41\u7A0B"),
            QStringLiteral("\u76EE\u6807\u6D41\u7A0B\u540D\u79F0:"),
            QLineEdit::Normal, defaultTargetFlowName(), &ok);
        if (!ok || flowName.trimmed().isEmpty()) return;

        GlobalTriggerManager::instance()->setEventTrigger(eventId.trimmed(), flowName.trimmed());
    } else {
        QString eventId = QInputDialog::getItem(this,
            QStringLiteral("\u6DFB\u52A0\u4E8B\u4EF6\u89E6\u53D1"),
            QStringLiteral("\u9009\u62E9\u4E8B\u4EF6:"),
            eventIds, 0, false, &ok);
        if (!ok) return;

        QString flowName = QInputDialog::getText(this,
            QStringLiteral("\u76EE\u6807\u6D41\u7A0B"),
            QStringLiteral("\u76EE\u6807\u6D41\u7A0B\u540D\u79F0:"),
            QLineEdit::Normal, defaultTargetFlowName(), &ok);
        if (!ok || flowName.trimmed().isEmpty()) return;

        GlobalTriggerManager::instance()->setEventTrigger(eventId, flowName.trimmed());
    }

    refreshTriggerTable();
}

void GlobalTriggerDialog::onRemoveTrigger()
{
    if (!ensureTriggerConfigWritable(this, QStringLiteral("删除触发")))
        return;
    int row = m_triggerTable->currentRow();
    if (row < 0) {
        QMessageBox::warning(this, QStringLiteral("\u63D0\u793A"),
            QStringLiteral("\u8BF7\u9009\u62E9\u8981\u5220\u9664\u7684\u89E6\u53D1\u89C4\u5219"));
        return;
    }

    QString triggerId = m_triggerTable->item(row, 0)->text();
    if (m_triggerTable->item(row, 1)->text() == QStringLiteral("切换方案")) {
        QMessageBox::information(this, QStringLiteral("提示"),
            QStringLiteral("方案自动切换请在「设置 › 方案设置」中修改"));
        return;
    }
    int typeCol = m_triggerTable->item(row, 1)->text() == QStringLiteral("\u5B57\u7B26\u4E32\u89E6\u53D1") ? 0 : 1;
    QString triggerSource = m_triggerTable->item(row, 2)->text();

    if (QMessageBox::question(this, QStringLiteral("\u786E\u8BA4"),
        QStringLiteral("\u786E\u5B9A\u8981\u5220\u9664\u89E6\u53D1\u89C4\u5219 %1 \u5417\uFF1F").arg(triggerId))
        == QMessageBox::Yes) {

        if (typeCol == 0) {
            GlobalTriggerManager::instance()->removeStringTrigger(triggerSource);
        } else {
            GlobalTriggerManager::instance()->removeEventTrigger(triggerSource);
        }
        refreshTriggerTable();
    }
}

void GlobalTriggerDialog::onApply()
{
    QMessageBox::information(this, QStringLiteral("\u63D0\u793A"),
        QStringLiteral("\u89E6\u53D1\u914D\u7F6E\u5DF2\u5E94\u7528"));
    accept();
}
