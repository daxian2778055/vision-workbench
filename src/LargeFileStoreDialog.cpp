#include "LargeFileStoreDialog.h"
#include "LargeFileImageStore.h"
#include "SessionManager.h"
#include "WindowGeometryPolicy.h"
#include <QShowEvent>

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>
#include <atomic>
#include <exception>

LargeFileStoreDialog::LargeFileStoreDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("采集策略"));
    resize(640, 480);

    auto *layout = new QVBoxLayout(this);

    auto *form = new QFormLayout();
    m_enabledCheck = new QCheckBox(QStringLiteral("启用大文件存图"), this);
    m_enabledCheck->setObjectName(QStringLiteral("largeFileStoreEnabled"));
    form->addRow(QString(), m_enabledCheck);

    auto *dirRow = new QHBoxLayout();
    m_dirEdit = new QLineEdit(this);
    m_dirEdit->setObjectName(QStringLiteral("largeFileStoreDir"));
    m_dirEdit->setPlaceholderText(QStringLiteral("选择 .dat 保存目录"));
    m_browseBtn = new QPushButton(QStringLiteral("浏览…"), this);
    m_browseBtn->setObjectName(QStringLiteral("largeFileStoreBrowse"));
    dirRow->addWidget(m_dirEdit, 1);
    dirRow->addWidget(m_browseBtn);
    form->addRow(QStringLiteral("大文件路径"), dirRow);

    m_batchSpin = new QSpinBox(this);
    m_batchSpin->setObjectName(QStringLiteral("largeFileStoreBatch"));
    m_batchSpin->setRange(1, 10000);
    m_batchSpin->setValue(100);
    m_batchSpin->setSuffix(QStringLiteral(" 张/批"));
    form->addRow(QStringLiteral("每批张数"), m_batchSpin);
    layout->addLayout(form);

    auto *note = new QLabel(
        QStringLiteral("开启后，各输出图像模块不再按自身路径逐张写盘，而是攒够一批后统一写成 .dat；"
                       "关闭或停止流程时会把未满一批立即落盘。"),
        this);
    note->setWordWrap(true);
    note->setStyleSheet(QStringLiteral("color:#8f9aa8;"));
    layout->addWidget(note);
    m_readOnlyHint = new QLabel(this);
    m_readOnlyHint->setObjectName(QStringLiteral("largeFileStoreReadOnlyHint"));
    m_readOnlyHint->setStyleSheet(QStringLiteral("color: #b04a4a;"));
    m_readOnlyHint->setWordWrap(true);
    m_readOnlyHint->setVisible(false);
    layout->addWidget(m_readOnlyHint);

    auto *pendingRow = new QHBoxLayout();
    m_pendingLabel = new QLabel(this);
    auto *flushBtn = new QPushButton(QStringLiteral("立即写入当前批次"), this);
    pendingRow->addWidget(m_pendingLabel, 1);
    pendingRow->addWidget(flushBtn);
    layout->addLayout(pendingRow);

    layout->addWidget(new QLabel(QStringLiteral("已生成的批次文件（双击可解包）："), this));
    m_table = new QTableWidget(0, 3, this);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("文件"), QStringLiteral("大小"), QStringLiteral("修改时间")});
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(m_table, 1);

    auto *bottom = new QHBoxLayout();
    auto *refreshBtn = new QPushButton(QStringLiteral("刷新列表"), this);
    m_extractBtn = new QPushButton(QStringLiteral("解包选中批次…"), this);
    m_extractBtn->setEnabled(false);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, this);
    m_applyBtn = buttons->button(QDialogButtonBox::Apply);
    if (m_applyBtn) {
        m_applyBtn->setObjectName(QStringLiteral("largeFileStoreApply"));
        m_applyBtn->setText(QStringLiteral("应用"));
    }
    if (QPushButton *closeBtn = buttons->button(QDialogButtonBox::Close))
        closeBtn->setText(QStringLiteral("关闭"));
    bottom->addWidget(refreshBtn);
    bottom->addWidget(m_extractBtn);
    bottom->addStretch();
    bottom->addWidget(buttons);
    layout->addLayout(bottom);

    connect(m_enabledCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (!writeRefusalReason().isEmpty()) {
            const QSignalBlocker blocker(m_enabledCheck);
            m_enabledCheck->setChecked(!on);
            refreshWriteAccess();
            return;
        }
        const bool writable = writeRefusalReason().isEmpty();
        m_dirEdit->setEnabled(on && writable);
        m_browseBtn->setEnabled(on && writable);
        m_batchSpin->setEnabled(on && writable);
    });
    connect(m_browseBtn, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择大文件存图目录"), m_dirEdit->text());
        if (!dir.isEmpty())
            m_dirEdit->setText(dir);
    });
    connect(flushBtn, &QPushButton::clicked, this, [this]() {
        applySettings();
        // P10：区分"无数据/写成功/写失败"——此前三者都静默，用户不知道是否真的落盘
        QString flushError;
        const auto result = LargeFileImageStore::instance()->flush(&flushError);
        if (result == LargeFileImageStore::FlushResult::Written)
            QMessageBox::information(this, QStringLiteral("采集策略"),
                                     QStringLiteral("当前批次已写入磁盘。"));
        else if (result == LargeFileImageStore::FlushResult::Failed)
            QMessageBox::warning(this, QStringLiteral("写入失败"), flushError);
        else
            QMessageBox::information(this, QStringLiteral("采集策略"),
                                     QStringLiteral("当前没有待写入的图像。"));
        refreshPendingLabel();
        refreshBatchList();
    });
    connect(refreshBtn, &QPushButton::clicked, this, &LargeFileStoreDialog::refreshBatchList);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    // Apply 按钮不触发 accepted/rejected，单独接
    if (m_applyBtn)
        connect(m_applyBtn, &QPushButton::clicked, this, &LargeFileStoreDialog::applySettings);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this]() {
        m_extractBtn->setEnabled(m_table->currentRow() >= 0);
    });
    connect(m_table, &QTableWidget::doubleClicked, this,
            [this](const QModelIndex &) { extractSelected(); });
    connect(m_extractBtn, &QPushButton::clicked, this, &LargeFileStoreDialog::extractSelected);

    loadSettingsToUi();
    refreshPendingLabel();
    refreshBatchList();
    refreshWriteAccess();
    SessionManager *session = SessionManager::instance();
    connect(session, &SessionManager::sessionChanged, this, [this]() { refreshWriteAccess(); });
    connect(session, &SessionManager::writesLockChanged, this, [this]() { refreshWriteAccess(); });
}

QString LargeFileStoreDialog::writeRefusalReason()
{
    return LargeFileImageStore::settingsWriteRefusalReason();
}

void LargeFileStoreDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
}

void LargeFileStoreDialog::refreshWriteAccess()
{
    const QString refusal = writeRefusalReason();
    const bool writable = refusal.isEmpty();
    const bool on = m_enabledCheck && m_enabledCheck->isChecked();
    if (m_enabledCheck) m_enabledCheck->setEnabled(writable);
    if (m_dirEdit) m_dirEdit->setEnabled(writable && on);
    if (m_browseBtn) m_browseBtn->setEnabled(writable && on);
    if (m_batchSpin) m_batchSpin->setEnabled(writable && on);
    if (m_applyBtn) m_applyBtn->setEnabled(writable);
    if (m_readOnlyHint) {
        m_readOnlyHint->setVisible(!writable);
        m_readOnlyHint->setText(writable ? QString() : QStringLiteral("只读：%1").arg(refusal));
    }
}

void LargeFileStoreDialog::loadSettingsToUi()
{
    const LargeFileImageStore::Settings s = LargeFileImageStore::instance()->settings();
    const QSignalBlocker blocker(m_enabledCheck);
    m_enabledCheck->setChecked(s.enabled);
    m_dirEdit->setText(s.directory);
    m_batchSpin->setValue(s.batchSize);
    m_dirEdit->setEnabled(s.enabled);
    m_browseBtn->setEnabled(s.enabled);
    m_batchSpin->setEnabled(s.enabled);
}

void LargeFileStoreDialog::applySettings()
{
    const QString refusal = writeRefusalReason();
    if (!refusal.isEmpty()) {
        loadSettingsToUi();
        refreshWriteAccess();
        QMessageBox::warning(this, QStringLiteral("采集策略"),
                             QStringLiteral("大文件存图设置未写回：%1").arg(refusal));
        return;
    }
    LargeFileImageStore::Settings s;
    s.enabled = m_enabledCheck->isChecked();
    s.directory = m_dirEdit->text().trimmed();
    s.batchSize = m_batchSpin->value();
    QString error;
    if (!LargeFileImageStore::instance()->setSettings(s, &error)) {
        QMessageBox::warning(this, QStringLiteral("采集策略"), error);
        return;
    }
    m_dirEdit->setText(s.directory);
    refreshPendingLabel();
    refreshBatchList();
}

void LargeFileStoreDialog::refreshPendingLabel()
{
    const auto s = LargeFileImageStore::instance()->settings();
    m_pendingLabel->setText(QStringLiteral("状态：%1 ｜ 待写入 %2 张 ｜ 每批 %3 张")
                                .arg(s.enabled ? QStringLiteral("已启用")
                                               : QStringLiteral("未启用"))
                                .arg(LargeFileImageStore::instance()->pendingCount())
                                .arg(s.batchSize));
}

void LargeFileStoreDialog::refreshBatchList()
{
    m_table->setRowCount(0);
    m_extractBtn->setEnabled(false);
    const QString dir = m_dirEdit->text().trimmed();
    if (dir.isEmpty())
        return;
    QDir d(dir);
    const QFileInfoList files = d.entryInfoList({QStringLiteral("*.dat")}, QDir::Files,
                                                QDir::Name | QDir::Reversed);
    for (const QFileInfo &fi : files) {
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        auto *nameItem = new QTableWidgetItem(fi.fileName());
        nameItem->setData(Qt::UserRole, fi.absoluteFilePath());
        m_table->setItem(row, 0, nameItem);
        m_table->setItem(row, 1, new QTableWidgetItem(
                                     QStringLiteral("%1 KB").arg(fi.size() / 1024)));
        m_table->setItem(row, 2, new QTableWidgetItem(
                                     fi.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
    }
}

void LargeFileStoreDialog::extractSelected()
{
    const int row = m_table->currentRow();
    if (row < 0)
        return;
    const QString path = m_table->item(row, 0)->data(Qt::UserRole).toString();
    const QString outDir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择解包输出目录"), QFileInfo(path).absolutePath());
    if (outDir.isEmpty())
        return;
    // P10：解包会按 <序号>_<名称>.png 写文件，不确认可能静默覆盖已有产物。
    // 改为元数据预检（只读条目名，不解码 256MB 原始像素），避免 GUI 线程大内存峰值。
    QStringList names;
    QString probeError;
    if (!LargeFileImageStore::readBatchNames(path, &names, &probeError)) {
        QMessageBox::warning(this, QStringLiteral("解包失败"),
                             probeError.isEmpty() ? QStringLiteral("批次文件损坏") : probeError);
        return;
    }
    int existing = 0;
    for (int i = 0; i < names.size(); ++i) {
        QString base = QFileInfo(names[i]).fileName();
        if (base.isEmpty()) base = QStringLiteral("image");
        const QString outPath = QDir(outDir).filePath(
            QStringLiteral("%1_%2.png").arg(i + 1, 4, 10, QLatin1Char('0')).arg(base));
        if (QFileInfo::exists(outPath))
            ++existing;
    }
    if (existing > 0
        && QMessageBox::question(this, QStringLiteral("覆盖确认"),
               QStringLiteral("输出目录已有 %1 个同名 PNG，解包会覆盖它们。是否继续？")
                   .arg(existing),
               QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;

    // 流式解包放到工作线程，GUI 线程仅显示模态进度并支持取消，避免大批次解包卡死界面。
    QProgressDialog progress(QStringLiteral("正在校验并解包批次…"), QStringLiteral("取消"), 0,
                             qMax(1, names.size()), this);
    progress.setWindowTitle(QStringLiteral("解包"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    std::atomic_bool cancel{false};
    connect(&progress, &QProgressDialog::canceled, this, [&cancel, &progress]() {
        cancel.store(true);
        progress.setLabelText(QStringLiteral("正在取消解包…"));
    });

    QString error;
    int count = 0;
    QThread *worker = QThread::create([&]() {
        try {
            count = LargeFileImageStore::extractBatch(
                path, outDir, &error, [&](int done, int total) -> bool {
                    QMetaObject::invokeMethod(
                        &progress,
                        [&progress, done, total]() {
                            progress.setMaximum(qMax(1, total));
                            progress.setValue(done);
                        },
                        Qt::QueuedConnection);
                    return !cancel.load();
                });
        } catch (const std::exception &e) {
            count = 0;
            error = QStringLiteral("解包异常：%1").arg(QString::fromUtf8(e.what()));
        } catch (...) {
            count = 0;
            error = QStringLiteral("解包异常");
        }
    });
    QEventLoop loop;
    connect(worker, &QThread::finished, &loop, &QEventLoop::quit);
    connect(worker, &QThread::finished, &progress, &QDialog::accept);
    worker->start();
    progress.show();
    loop.exec();
    worker->wait();
    delete worker;

    if (cancel.load()) {
        QMessageBox::information(
            this, QStringLiteral("已取消"),
            QStringLiteral("已取消解包，已写出 %1 张图像到：\n%2").arg(count).arg(outDir));
        return;
    }
    if (count <= 0 || !error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("解包失败"),
                             error.isEmpty() ? QStringLiteral("没有可解包的图像") : error);
        return;
    }
    QMessageBox::information(this, QStringLiteral("解包完成"),
                             QStringLiteral("已解出 %1 张图像到：\n%2").arg(count).arg(outDir));
}
