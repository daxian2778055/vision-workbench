#include "RecipeDialog.h"
#include "WindowGeometryPolicy.h"
#include <QShowEvent>
#include "ConfirmDestructive.h"
#include "RecipeManager.h"
#include "SessionManager.h"
#include "AppLog.h"
#include "FlowScene.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QInputDialog>
#include <QFileDialog>
#include <QCheckBox>
#include <QLabel>

RecipeDialog::RecipeDialog(QWidget *parent)
    : QDialog(parent)
{
    setupUI();
    refreshRecipeList();
    refreshWriteAccess();
    SessionManager *session = SessionManager::instance();
    connect(session, &SessionManager::sessionChanged, this, [this]() { refreshWriteAccess(); });
    connect(session, &SessionManager::writesLockChanged, this, [this]() { refreshWriteAccess(); });
}

QString RecipeDialog::writeRefusalReason()
{
    return RecipeManager::configWriteRefusalReason();
}

bool RecipeDialog::ensureWriteAllowed(const QString &action)
{
    const QString refusal = writeRefusalReason();
    if (refusal.isEmpty())
        return true;
    VFP_DEBUG << "配方操作被写操作闸或角色权限拒绝:" << action << refusal;
    QMessageBox::warning(this, QStringLiteral("权限不足"),
                         QStringLiteral("配方操作未执行：%1（%2）").arg(action, refusal));
    return false;
}

void RecipeDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
}

void RecipeDialog::refreshWriteAccess()
{
    const QString refusal = writeRefusalReason();
    const bool writable = refusal.isEmpty();
    for (QPushButton *b : {m_newButton, m_loadButton, m_deleteButton, m_exportButton, m_importButton}) {
        if (b)
            b->setEnabled(writable);
    }
    m_readOnlyHint->setVisible(!writable);
    m_readOnlyHint->setText(writable ? QString() : QStringLiteral("只读：%1").arg(refusal));
}

RecipeDialog::~RecipeDialog()
{
}

void RecipeDialog::setupUI()
{
    setWindowTitle(QStringLiteral("\u914D\u65B9\u7BA1\u7406"));
    setMinimumSize(500, 400);
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    auto *mainLayout = new QVBoxLayout(this);

    auto *titleLabel = new QLabel(QStringLiteral("<b>\u914D\u65B9\u7BA1\u7406</b>"));
    titleLabel->setStyleSheet("font-size: 14px;");
    mainLayout->addWidget(titleLabel);

    m_recipeList = new QListWidget();
    m_recipeList->setAlternatingRowColors(true);
    mainLayout->addWidget(m_recipeList);

    m_infoLabel = new QLabel();
    m_infoLabel->setStyleSheet("color: gray;");
    m_infoLabel->hide();
    mainLayout->addWidget(m_infoLabel);

    // WS-02b：换型时流程里混着两个产品的参数有误判风险，默认整体套用；需要时再取消勾选
    m_allOrNothingCheck = new QCheckBox(QStringLiteral("整体套用（任一算子对不上则全部放弃）"), this);
    m_allOrNothingCheck->setObjectName(QStringLiteral("recipeAllOrNothingCheck"));
    m_allOrNothingCheck->setChecked(true);
    m_allOrNothingCheck->setToolTip(QStringLiteral(
        "勾选：先校验全部算子，有任何差异都不改动参数；取消勾选：只套用能对上的算子，其余保持原值"));
    mainLayout->addWidget(m_allOrNothingCheck);

    auto *buttonLayout = new QHBoxLayout();

    m_newButton = new QPushButton(QStringLiteral("\u65B0\u5EFA\u914D\u65B9"));
    m_newButton->setObjectName(QStringLiteral("recipeNewBtn"));
    m_loadButton = new QPushButton(QStringLiteral("\u52A0\u8F7D\u914D\u65B9"));
    m_loadButton->setObjectName(QStringLiteral("recipeLoadBtn"));
    m_deleteButton = new QPushButton(QStringLiteral("\u5220\u9664\u914D\u65B9"));
    m_deleteButton->setObjectName(QStringLiteral("recipeDeleteBtn"));
    m_exportButton = new QPushButton(QStringLiteral("\u5BFC\u51FA"));
    m_exportButton->setObjectName(QStringLiteral("recipeExportBtn"));
    m_importButton = new QPushButton(QStringLiteral("\u5BFC\u5165"));
    m_importButton->setObjectName(QStringLiteral("recipeImportBtn"));
    m_closeButton = new QPushButton(QStringLiteral("\u5173\u95ED"));
    m_closeButton->setObjectName(QStringLiteral("recipeCloseBtn"));

    buttonLayout->addWidget(m_newButton);
    buttonLayout->addWidget(m_loadButton);
    buttonLayout->addWidget(m_deleteButton);
    buttonLayout->addStretch();
    buttonLayout->addWidget(m_exportButton);
    buttonLayout->addWidget(m_importButton);
    buttonLayout->addWidget(m_closeButton);
    mainLayout->addLayout(buttonLayout);
    m_readOnlyHint = new QLabel();
    m_readOnlyHint->setObjectName(QStringLiteral("recipeReadOnlyHint"));
    m_readOnlyHint->setStyleSheet(QStringLiteral("color:#b04a4a;"));
    mainLayout->addWidget(m_readOnlyHint);

    connect(m_newButton, &QPushButton::clicked, this, &RecipeDialog::onNewRecipe);
    connect(m_loadButton, &QPushButton::clicked, this, &RecipeDialog::onLoadRecipe);
    connect(m_deleteButton, &QPushButton::clicked, this, &RecipeDialog::onDeleteRecipe);
    connect(m_exportButton, &QPushButton::clicked, this, &RecipeDialog::onExportRecipe);
    connect(m_importButton, &QPushButton::clicked, this, &RecipeDialog::onImportRecipe);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_recipeList, &QListWidget::itemDoubleClicked, this, &RecipeDialog::onLoadRecipe);
}

void RecipeDialog::setFlowScene(FlowScene *scene)
{
    m_scene = scene;
}

void RecipeDialog::onNewRecipe()
{
    if (!ensureWriteAllowed(QStringLiteral("新建配方")))
        return;
    bool ok = false;
    QString name = QInputDialog::getText(this,
        QStringLiteral("\u65B0\u5EFA\u914D\u65B9"),
        QStringLiteral("\u914D\u65B9\u540D\u79F0:"),
        QLineEdit::Normal, QString(), &ok);
    if (!ok || name.trimmed().isEmpty()) return;

    QString desc = QInputDialog::getText(this,
        QStringLiteral("\u914D\u65B9\u63CF\u8FF0"),
        QStringLiteral("\u63CF\u8FF0:"),
        QLineEdit::Normal, QString(), &ok);
    if (!ok) desc.clear();

    // 这里以前传的是 nullptr：RecipeManager 会立刻 return false，
    // 于是"什么都没存"却照样 emit recipeSaved、界面还提示成功。
    // 宁可不做，也不要假装做成了。
    if (!m_scene) {
        QMessageBox::warning(this, QStringLiteral("无法保存配方"),
                             QStringLiteral("没有关联的流程，抓取不到算子参数。"));
        return;
    }

    const QString recipeName = name.trimmed();
    if (!RecipeManager::instance()->saveRecipe(recipeName, desc, m_scene)) {
        QMessageBox::warning(this, QStringLiteral("保存配方失败"),
                             QStringLiteral("配方「%1」未能保存。").arg(recipeName));
        return;
    }
    refreshRecipeList();
    emit recipeSaved(recipeName);
    QMessageBox::information(this, QStringLiteral("成功"),
                             QStringLiteral("配方「%1」已保存（当前流程 %2 个算子）。")
                                 .arg(recipeName)
                                 .arg(m_scene->nodes().size()));
}

void RecipeDialog::onLoadRecipe()
{
    if (!ensureWriteAllowed(QStringLiteral("加载配方")))
        return;
    auto *item = m_recipeList->currentItem();
    if (!item) {
        QMessageBox::warning(this, QStringLiteral("\u63D0\u793A"), QStringLiteral("\u8BF7\u9009\u62E9\u8981\u52A0\u8F7D\u7684\u914D\u65B9"));
        return;
    }
    const QString name = item->text();

    if (!m_scene) {
        QMessageBox::warning(this, QStringLiteral("无法加载配方"),
                             QStringLiteral("没有关联的流程，配方参数无从写回。"));
        return;
    }

    // 以前这里只发信号、不真的加载，却无条件弹"已加载"——提示与实际脱节
    // （而且信号当时根本没人接）。现在同步加载，并按**真实结果**提示。
    QStringList mismatches;
    const RecipeManager::LoadMode mode =
        (m_allOrNothingCheck && m_allOrNothingCheck->isChecked())
            ? RecipeManager::LoadMode::AllOrNothing
            : RecipeManager::LoadMode::Partial;
    const bool loaded = RecipeManager::instance()->loadRecipe(name, m_scene, &mismatches, mode);
    m_scene->update();   // 参数已变，重绘画布上的算子摘要

    if (loaded) {
        emit recipeSelected(name);   // 仍发信号：MainWindow 可据此做后续刷新
        if (mismatches.isEmpty()) {
            QMessageBox::information(this, QStringLiteral("成功"),
                                     QStringLiteral("配方「%1」已加载。").arg(name));
        } else {
            // 只套上一部分时，流程里混着两个产品的参数，不能按"成功"提示后直接生产
            constexpr int kMaxShown = 8;
            QString detail = mismatches.mid(0, kMaxShown).join(QLatin1Char('\n'));
            if (mismatches.size() > kMaxShown)
                detail += QStringLiteral("\n…共 %1 项").arg(mismatches.size());
            QMessageBox::warning(
                this, QStringLiteral("配方未完整套用"),
                QStringLiteral("配方「%1」与当前流程不完全一致，有 %2 项需要核对：\n\n%3\n\n"
                               "没有套上的算子仍是原来的参数，请核对后再开始生产。")
                    .arg(name).arg(mismatches.size()).arg(detail));
        }
    } else if (mode == RecipeManager::LoadMode::AllOrNothing && !mismatches.isEmpty()) {
        // 整体套用：任一算子对不上就全部放弃，参数一个都不改
        constexpr int kMaxShown = 8;
        QString detail = mismatches.mid(0, kMaxShown).join(QLatin1Char('\n'));
        if (mismatches.size() > kMaxShown)
            detail += QStringLiteral("\n…共 %1 项").arg(mismatches.size());
        QMessageBox::warning(
            this, QStringLiteral("配方未套用"),
            QStringLiteral("配方「%1」与当前流程有 %2 项对不上，已整体放弃：所有算子参数保持套用前的值。\n\n%3\n\n"
                           "如需只套用能对上的部分，取消勾选「整体套用」后再加载。")
                .arg(name).arg(mismatches.size()).arg(detail));
    } else {
        // 配方按算子 ID 匹配：换了工程/流程后 ID 对不上，就会一个都匹配不到。
        // 这时如实说清原因，比弹"已加载"有用得多。
        QMessageBox::warning(
            this, QStringLiteral("加载失败"),
            QStringLiteral("配方「%1」没有任何参数匹配到当前流程的算子。\n"
                           "配方按算子 ID 匹配，通常需先打开保存该配方时的工程。")
                .arg(name));
    }
}

void RecipeDialog::onDeleteRecipe()
{
    if (!ensureWriteAllowed(QStringLiteral("删除配方")))
        return;
    auto *item = m_recipeList->currentItem();
    if (!item) {
        QMessageBox::warning(this, QStringLiteral("\u63D0\u793A"), QStringLiteral("\u8BF7\u9009\u62E9\u8981\u5220\u9664\u7684\u914D\u65B9"));
        return;
    }

    // 破坏性操作默认落"否"（2026-10-26 复核 P3）
    if (confirmDestructive(this, QStringLiteral("\u786E\u8BA4"), QStringLiteral("\u786E\u5B9A\u8981\u5220\u9664\u914D\u65B9 \"%1\" \u5417\uFF1F").arg(item->text()))) {
        RecipeManager::instance()->deleteRecipe(item->text());
        refreshRecipeList();
    }
}

void RecipeDialog::onExportRecipe()
{
    if (!ensureWriteAllowed(QStringLiteral("导出配方")))
        return;
    auto *item = m_recipeList->currentItem();
    if (!item) {
        QMessageBox::warning(this, QStringLiteral("\u63D0\u793A"), QStringLiteral("\u8BF7\u9009\u62E9\u8981\u5BFC\u51FA\u7684\u914D\u65B9"));
        return;
    }

    QString filePath = QFileDialog::getSaveFileName(this,
        QStringLiteral("\u5BFC\u51FA\u914D\u65B9"),
        item->text() + QStringLiteral(".json"),
        QStringLiteral("JSON Files (*.json)"));
    if (filePath.isEmpty()) return;

    if (RecipeManager::instance()->exportRecipe(item->text(), filePath)) {
        QMessageBox::information(this, QStringLiteral("\u6210\u529F"), QStringLiteral("\u914D\u65B9\u5BFC\u51FA\u6210\u529F"));
    } else {
        QMessageBox::warning(this, QStringLiteral("\u5931\u8D25"), QStringLiteral("\u914D\u65B9\u5BFC\u51FA\u5931\u8D25"));
    }
}

void RecipeDialog::onImportRecipe()
{
    if (!ensureWriteAllowed(QStringLiteral("导入配方")))
        return;
    QString filePath = QFileDialog::getOpenFileName(this,
        QStringLiteral("\u5BFC\u5165\u914D\u65B9"),
        QString(),
        QStringLiteral("JSON Files (*.json)"));
    if (filePath.isEmpty()) return;

    if (RecipeManager::instance()->importRecipe(filePath)) {
        refreshRecipeList();
        QMessageBox::information(this, QStringLiteral("\u6210\u529F"), QStringLiteral("\u914D\u65B9\u5BFC\u5165\u6210\u529F"));
    } else {
        QMessageBox::warning(this, QStringLiteral("\u5931\u8D25"), QStringLiteral("\u914D\u65B9\u5BFC\u5165\u5931\u8D25"));
    }
}

void RecipeDialog::refreshRecipeList()
{
    m_recipeList->clear();
    QStringList names = RecipeManager::instance()->recipeNames();
    for (const QString &name : names) {
        m_recipeList->addItem(name);
    }

    if (names.isEmpty()) {
        m_infoLabel->setText(QStringLiteral("\u6682\u65E0\u914D\u65B9\uFF0C\u8BF7\u65B0\u5EFA"));
        m_infoLabel->show();
    } else {
        m_infoLabel->hide();
    }
}
