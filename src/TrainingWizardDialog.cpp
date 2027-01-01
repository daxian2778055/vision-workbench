#include "TrainingWizardDialog.h"

#include "ClassifierTrainer.h"
#include <QtConcurrent>
#include <QMetaObject>
#include <QProgressBar>
#include <QPointer>
#include "OpencvClassifyNode.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>
#include "SessionManager.h"
#include "WindowGeometryPolicy.h"
#include <QGuiApplication>
#include <QScreen>
#include <QShowEvent>

TrainingWizardDialog::TrainingWizardDialog(QWidget *parent, const QString &datasetDir)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("trainingWizardDialog"));
    setWindowTitle(QStringLiteral("训练向导"));
    resize(980, 640);

    auto *root = new QVBoxLayout(this);

    // 数据集
    auto *dsRow = new QHBoxLayout();
    dsRow->addWidget(new QLabel(QStringLiteral("数据集目录（按类别子目录组织）：")));
    QString defaultDir = datasetDir.trimmed();
    if (defaultDir.isEmpty()) {
        defaultDir = QDir(QCoreApplication::applicationDirPath())
                         .filePath(QStringLiteral("annotations"));
    }
    // 与标注裁块同一目录。首次打开时建空目录，避免默认路径指向不存在的位置；
    // OP-083：只读态不替用户创建目录。
    if (writeRefusalReason().isEmpty())
        QDir().mkpath(defaultDir);
    m_dirEdit = new QLineEdit(defaultDir);
    m_dirEdit->setObjectName(QStringLiteral("trainingWizardDatasetDir"));
    dsRow->addWidget(m_dirEdit, 1);
    auto *browseBtn = new QPushButton(QStringLiteral("浏览…"));
    connect(browseBtn, &QPushButton::clicked, this, [this]() {
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("选择数据集目录"),
                                                            m_dirEdit->text());
        if (!d.isEmpty())
            m_dirEdit->setText(d);
    });
    dsRow->addWidget(browseBtn);
    auto *refreshBtn = new QPushButton(QStringLiteral("刷新统计"));
    connect(refreshBtn, &QPushButton::clicked, this, &TrainingWizardDialog::refreshDataset);
    dsRow->addWidget(refreshBtn);
    root->addLayout(dsRow);
    m_readOnlyHint = new QLabel(this);
    m_readOnlyHint->setObjectName(QStringLiteral("trainingWizardReadOnlyHint"));
    m_readOnlyHint->setStyleSheet(QStringLiteral("color: #b04a4a;"));
    m_readOnlyHint->setWordWrap(true);
    m_readOnlyHint->setVisible(false);
    root->addWidget(m_readOnlyHint);

    // 类别统计
    m_classTable = new QTableWidget();
    m_classTable->setColumnCount(2);
    m_classTable->setHorizontalHeaderLabels({QStringLiteral("类别"), QStringLiteral("样本数")});
    m_classTable->horizontalHeader()->setStretchLastSection(true);
    m_classTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    root->addWidget(m_classTable, 1);

    // 训练参数
    auto *form = new QFormLayout();
    m_featureMode = new QComboBox();
    m_featureMode->addItems({QStringLiteral("HOG 64×64（更稳）"), QStringLiteral("32×32 灰度（更快）")});
    form->addRow(QStringLiteral("特征"), m_featureMode);
    m_hidden = new QSpinBox();
    m_hidden->setRange(4, 512);
    m_hidden->setValue(64);
    form->addRow(QStringLiteral("隐层神经元"), m_hidden);
    m_iters = new QSpinBox();
    m_iters->setRange(50, 10000);
    m_iters->setValue(500);
    form->addRow(QStringLiteral("最大迭代"), m_iters);
    m_valRatio = new QDoubleSpinBox();
    m_valRatio->setRange(0.05, 0.95);
    m_valRatio->setSingleStep(0.05);
    m_valRatio->setValue(0.30);
    form->addRow(QStringLiteral("验证比例"), m_valRatio);
    m_modelName = new QLineEdit(QStringLiteral("model.yaml"));
    form->addRow(QStringLiteral("模型文件名"), m_modelName);
    m_augEnable = new QCheckBox(QStringLiteral("启用数据增广（小样本必开）"));
    form->addRow(QString(), m_augEnable);
    m_augFactor = new QSpinBox();
    m_augFactor->setRange(1, 10);
    m_augFactor->setValue(3);
    form->addRow(QStringLiteral("每图扩成 N 张"), m_augFactor);
    m_augRotate = new QDoubleSpinBox();
    m_augRotate->setRange(0.0, 45.0);
    m_augRotate->setValue(8.0);
    form->addRow(QStringLiteral("随机旋转 ±°"), m_augRotate);
    m_augNoise = new QDoubleSpinBox();
    m_augNoise->setRange(0.0, 30.0);
    m_augNoise->setValue(6.0);
    form->addRow(QStringLiteral("高斯噪声 σ"), m_augNoise);
    root->addLayout(form);

    // 按钮
    auto *btns = new QHBoxLayout();
    m_trainBtn = new QPushButton(QStringLiteral("训练"));
    m_trainBtn->setObjectName(QStringLiteral("trainingWizardTrainBtn"));
    connect(m_trainBtn, &QPushButton::clicked, this, &TrainingWizardDialog::onTrain);
    m_evalBtn = new QPushButton(QStringLiteral("评估"));
    m_evalBtn->setObjectName(QStringLiteral("trainingWizardEvalBtn"));
    connect(m_evalBtn, &QPushButton::clicked, this, &TrainingWizardDialog::onEvaluate);
    m_progress = new QProgressBar();
    m_progress->setRange(0, 0);
    m_progress->setVisible(false);
    btns->addWidget(m_progress);
    m_cancelBtn = new QPushButton(QStringLiteral("取消"));
    m_cancelBtn->setObjectName(QStringLiteral("trainingWizardCancelBtn"));
    m_cancelBtn->setVisible(false);
    connect(m_cancelBtn, &QPushButton::clicked, this, [this]() {
        m_cancel->store(true);
        m_cancelBtn->setEnabled(false);
        m_log->appendPlainText(QStringLiteral("正在取消…（当前样本处理完即停）"));
    });
    btns->addWidget(m_cancelBtn);
    m_publishBtn = new QPushButton(QStringLiteral("发布并插入分类节点"));
    m_publishBtn->setObjectName(QStringLiteral("trainingWizardPublishBtn"));
    connect(m_publishBtn, &QPushButton::clicked, this, &TrainingWizardDialog::onPublish);
    m_closeBtn = new QPushButton(QStringLiteral("关闭"));
    m_closeBtn->setObjectName(QStringLiteral("trainingWizardCloseBtn"));
    connect(m_closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(m_trainBtn);
    btns->addWidget(m_evalBtn);
    btns->addWidget(m_publishBtn);
    btns->addStretch();
    btns->addWidget(m_closeBtn);
    root->addLayout(btns);

    // 结果区
    auto *mid = new QHBoxLayout();
    m_log = new QPlainTextEdit();
    m_log->setReadOnly(true);
    mid->addWidget(m_log, 3);
    auto *right = new QVBoxLayout();
    m_summary = new QLabel(QStringLiteral("尚未评估"));
    right->addWidget(m_summary);
    m_confusion = new QTableWidget();
    right->addWidget(m_confusion, 1);
    mid->addLayout(right, 2);
    root->addLayout(mid, 2);

    m_watcher = new QFutureWatcher<void>(this);
    connect(m_watcher, &QFutureWatcher<void>::finished, this, [this]() {
        setRunning(false);
        m_stopLogged = false;
        // 用户已请求关闭 → 收尾后自动关窗（2026-10-28 复核：文案说"会关闭"就要真关，
        // 否则和"关窗"的直觉不符）
        if (m_closeRequested) {
            m_closeRequested = false;
            accept();
        }
    });
    refreshDataset();
    refreshWriteAccess();
    SessionManager *session = SessionManager::instance();
    connect(session, &SessionManager::sessionChanged, this, [this]() { refreshWriteAccess(); });
    connect(session, &SessionManager::writesLockChanged, this, [this]() { refreshWriteAccess(); });
}

void TrainingWizardDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampToAvailableScreen();
}

void TrainingWizardDialog::clampToAvailableScreen()
{
    QScreen *scr = screen();
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    if (!scr)
        return;
    const WindowClampResult clamp = clampWindowToAvailable(
        scr->availableGeometry(), frameGeometry(), size());
    if (clamp.sizeChanged)
        resize(clamp.size);
    if (clamp.positionChanged)
        move(clamp.position);
}

QString TrainingWizardDialog::writeRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString gate = session->writeGateRefusal();
    if (!gate.isEmpty())
        return gate;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权训练或发布模型（需要工程师或以上角色）");
    return QString();
}

void TrainingWizardDialog::refreshWriteAccess()
{
    const QString refusal = writeRefusalReason();
    const bool writable = refusal.isEmpty();
    if (m_trainBtn) m_trainBtn->setEnabled(writable && !m_running);
    if (m_publishBtn) m_publishBtn->setEnabled(writable && !m_running);
    if (m_evalBtn) m_evalBtn->setEnabled(!m_running);
    if (m_closeBtn) m_closeBtn->setEnabled(!m_running);
    if (m_readOnlyHint) {
        m_readOnlyHint->setVisible(!writable);
        m_readOnlyHint->setText(writable ? QString() : QStringLiteral("只读：%1").arg(refusal));
    }
}

void TrainingWizardDialog::setRunning(bool on)
{
    m_running = on;
    // 动作按钮统一禁用（2026-10-28 P1）：原实现只开关进度条与取消键，
    // 连点两次「训练」会起两个任务同时写同一个 model.yaml。
    refreshWriteAccess();
    m_cancelBtn->setVisible(on);
    m_cancelBtn->setEnabled(on);
    m_progress->setVisible(on);
    if (on)
        m_cancel->store(false);
}

void TrainingWizardDialog::closeEvent(QCloseEvent *e)
{
    if (m_running) {
        // 拒绝关闭而不是阻塞等待（2026-10-28 复核）：waitForFinished 会冻结 GUI，
        // 而"正在停止…"那行也刷不出来；最终 ANN 训练段本身不可逐样本取消，会冻到训练结束。
        // 策略：请求取消 + 明确提示；收尾后由 finished 自动关窗（见构造里的连接）。
        requestStopAndMaybeClose();
        e->ignore();
        return;
    }
    QDialog::closeEvent(e);
}

void TrainingWizardDialog::reject()
{
    // Esc 不经过 closeEvent（2026-10-28 复核）：如果不在这里拦，训练中按 Esc 会立刻关窗，
    // worker 继续跑完并写盘，对话框已消失。
    if (m_running) {
        requestStopAndMaybeClose();
        return;
    }
    QDialog::reject();
}

void TrainingWizardDialog::requestStopAndMaybeClose()
{
    m_cancel->store(true);
    m_closeRequested = true;
    // 连按关闭/Esc 不要刷屏（2026-10-28 复核）：只在第一次请求时记一条
    if (!m_stopLogged) {
        m_stopLogged = true;
        m_log->appendPlainText(QStringLiteral("已请求停止：任务收尾后窗口会自动关闭"));
    }
    statusBarHint();
}

void TrainingWizardDialog::statusBarHint()
{
    // 轻量提示：不阻塞、不弹模态（避免又一个"关不掉"）
    if (m_summary)
        m_summary->setText(QStringLiteral("正在停止后台任务…（完成后可关闭）"));
}

QString TrainingWizardDialog::datasetDir() const
{
    return m_dirEdit->text().trimmed();
}

QString TrainingWizardDialog::modelPath() const
{
    QString name = m_modelName->text().trimmed();
    if (name.isEmpty())
        name = QStringLiteral("model.yaml");
    return QDir(datasetDir()).filePath(name);
}

void TrainingWizardDialog::refreshDataset()
{
    m_classTable->setRowCount(0);
    const QDir dir(datasetDir());
    if (!dir.exists()) {
        m_log->appendPlainText(QStringLiteral("数据集目录不存在：%1").arg(datasetDir()));
        return;
    }
    const QStringList subs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    int total = 0;
    for (const QString &sub : subs) {
        const int n = QDir(dir.filePath(sub))
                          .entryList({QStringLiteral("*.png"), QStringLiteral("*.jpg"),
                                      QStringLiteral("*.jpeg"), QStringLiteral("*.bmp")},
                                     QDir::Files)
                          .size();
        const int row = m_classTable->rowCount();
        m_classTable->insertRow(row);
        m_classTable->setItem(row, 0, new QTableWidgetItem(sub));
        m_classTable->setItem(row, 1, new QTableWidgetItem(QString::number(n)));
        total += n;
    }
    m_log->appendPlainText(QStringLiteral("数据集：%1 个类别，共 %2 张").arg(subs.size()).arg(total));
    if (subs.size() < 2)
        m_log->appendPlainText(QStringLiteral("提示：训练需要至少 2 个类别子目录"));
}

void TrainingWizardDialog::onTrain()
{
    if (m_running) return;   // 重入守卫（2026-10-28 P1）
    const QString refusal = writeRefusalReason();
    if (!refusal.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("失败"),
                             QStringLiteral("训练操作未执行：%1").arg(refusal));
        return;
    }
    const QString dir = datasetDir();
    if (!QDir(dir).exists()) {
        QMessageBox::warning(this, QStringLiteral("失败"), QStringLiteral("数据集目录不存在"));
        return;
    }
    // ClsTrainer 按本地代码页处理路径与类名（与训练/分类节点一致）；给 UTF-8 时中文目录会报不存在
    const QString savePath = modelPath();
    m_log->appendPlainText(QStringLiteral("开始训练：%1 …（后台运行，可取消）").arg(modelPath()));
    ClsTrainer::AugmentOptions aug;
    aug.enabled = m_augEnable->isChecked();
    aug.factor = m_augFactor->value();
    aug.rotateDeg = m_augRotate->value();
    aug.noiseSigma = m_augNoise->value();
    // 验证比例同时作用于**训练留出**（2026-10-27 P2-2）：训练不得见验证样本
    m_lastTrainOk = false;   // AA1：本轮成功回调才置回 true，失败后禁止发布/评估旧模型
    setRunning(true);
    const int featMode = m_featureMode->currentIndex();
    const int hidden = m_hidden->value();
    const int iters = m_iters->value();
    const double valRatio = m_valRatio->value();
    QPointer<TrainingWizardDialog> self(this);
    auto cancel = m_cancel;
    m_watcher->setFuture(QtConcurrent::run([self, cancel, dir, savePath, featMode,
                                            hidden, iters, aug, valRatio]() {
        const ClsTrainer::TrainStats st = ClsTrainer::trainFromDir(
            dir.toLocal8Bit().toStdString(), savePath.toLocal8Bit().toStdString(),
            featMode, hidden, iters, aug,
            valRatio, 42,
            [self](int done, int) {
                if (!self) return;
                QMetaObject::invokeMethod(self, [self, done]() {
                    if (self) self->m_progress->setFormat(
                        QStringLiteral("已处理 %1 个样本…").arg(done));
                }, Qt::QueuedConnection);
            },
            [cancel]() { return cancel->load(); });
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, st, savePath]() {
            if (!self) return;
            if (st.ok) {
                self->m_lastTrainOk = true;
                self->m_log->appendPlainText(
                    QStringLiteral("训练完成：%1 个样本 / %2 类 / 特征 %3 维\n模型已保存：%4")
                        .arg(st.samples).arg(st.classes).arg(st.featDim)
                        .arg(savePath));
                if (!st.warning.empty())
                    self->m_log->appendPlainText(
                        QStringLiteral("注意：%1").arg(QString::fromStdString(st.warning)));
                self->m_log->appendPlainText(
                    QStringLiteral("下一步：点「评估」看模型质量；发布时把模型路径填到分类节点。"));
            } else {
                const QString why = QString::fromStdString(st.error);
                // 取消不是失败（2026-10-28 复核 P3）：用中性措辞，别把主动取消写成红字"失败"
                if (why.contains(QStringLiteral("取消")))
                    self->m_log->appendPlainText(
                        QStringLiteral("已取消（未完成；模型文件未更新）"));
                else
                    self->m_log->appendPlainText(QStringLiteral("训练失败：%1").arg(why));
            }
        }, Qt::QueuedConnection);
    }));
    m_log->appendPlainText(
        QStringLiteral("提示：classes.txt 与数据集目录同级——同一目录放多个模型会共用类名表，"
                       "换模型请分目录或重新训练。"));
}

void TrainingWizardDialog::onPublish()
{
    const QString refusal = writeRefusalReason();
    if (!refusal.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("失败"),
                             QStringLiteral("发布操作未执行：%1").arg(refusal));
        return;
    }
    if (!m_lastTrainOk) {
        QMessageBox::warning(this, QStringLiteral("失败"),
                             QStringLiteral("本轮尚未训练成功，不能发布旧模型；请先训练"));
        return;
    }
    if (!QFile::exists(modelPath())) {
        QMessageBox::warning(this, QStringLiteral("失败"),
                             QStringLiteral("模型不存在，请先训练：%1").arg(modelPath()));
        return;
    }
    QJsonObject params;
    params[QStringLiteral("modelPath")] = modelPath();
    if (insertNode) {
        // 回调返回成败（2026-10-27 P2-3）：画布锁定时插入会失败，原先照样写"已插入"，
        // 现场以为节点进图了——现在失败明确写红
        if (insertNode(QStringLiteral("OpencvClassifyNode"), params)) {
            m_log->appendPlainText(QStringLiteral("已插入分类节点并预填模型路径：%1").arg(modelPath()));
        } else {
            m_log->appendHtml(QStringLiteral("<span style='color:#c22'>插入失败：画布已锁定或无可用流程页——模型未进图</span>"));
        }
    } else {
        m_log->appendPlainText(QStringLiteral("发布：请把模型路径填到分类节点 → %1").arg(modelPath()));
    }
}

void TrainingWizardDialog::onEvaluate()
{
    if (m_running) return;   // 重入守卫（2026-10-28 P1）
    if (!m_lastTrainOk) {
        QMessageBox::warning(this, QStringLiteral("失败"),
                             QStringLiteral("本轮尚未训练成功，不能评估旧模型；请先训练"));
        return;
    }
    const QString mp = modelPath();
    if (!QFile::exists(mp)) {
        QMessageBox::warning(this, QStringLiteral("失败"),
                             QStringLiteral("模型文件不存在，请先训练：%1").arg(mp));
        return;
    }
    // 评估用模型自带特征模式（2026-10-27 P3-2）：下拉在评估时禁用，避免误以为生效
    m_featureMode->setEnabled(false);
    setRunning(true);
    const int featMode = m_featureMode->currentIndex();
    const double valRatio = m_valRatio->value();
    const QString ds = datasetDir();
    QPointer<TrainingWizardDialog> self(this);
    auto cancel = m_cancel;
    m_watcher->setFuture(QtConcurrent::run([self, cancel, mp, ds, featMode, valRatio]() {
        const ClsTrainer::EvalResult ev = ClsTrainer::evaluateFromDir(
            mp.toLocal8Bit().toStdString(), ds.toLocal8Bit().toStdString(),
            featMode, valRatio, 42,
            [self](int done, int) {
                if (!self) return;
                QMetaObject::invokeMethod(self, [self, done]() {
                    if (self) self->m_progress->setFormat(
                        QStringLiteral("已评估 %1 张…").arg(done));
                }, Qt::QueuedConnection);
            },
            [cancel]() { return cancel->load(); });
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, ev]() {
            if (!self) return;
            self->m_featureMode->setEnabled(true);
            if (!ev.ok) {
                const QString why = QString::fromStdString(ev.error);
                if (why.contains(QStringLiteral("取消"))) {
                    self->m_log->appendPlainText(QStringLiteral("评估已取消"));
                    self->m_summary->setText(QStringLiteral("已取消"));
                } else {
                    self->m_log->appendPlainText(QStringLiteral("评估失败：%1").arg(why));
                    self->m_summary->setText(QStringLiteral("评估失败"));
                }
                return;
            }
            self->m_log->appendPlainText(
                QStringLiteral("评估：%1/%2 正确（%3%）")
                    .arg(ev.correct).arg(ev.total).arg(ev.accuracy * 100.0, 0, 'f', 1));
            if (!ev.warning.empty())
                self->m_log->appendPlainText(
                    QStringLiteral("注意：%1").arg(QString::fromStdString(ev.warning)));
            // AA1：ratio=0 的训练没有留出集，不能把样本内准确率写成"未参与训练"
            self->m_summary->setText(
                ev.inSample
                    ? QStringLiteral("样本内评估 %1 张（本轮未留验证集），正确 %2，准确率 %3%")
                          .arg(ev.total).arg(ev.correct).arg(ev.accuracy * 100.0, 0, 'f', 1)
                    : QStringLiteral("留出验证集 %1 张（未参与训练），正确 %2，准确率 %3%")
                          .arg(ev.total).arg(ev.correct).arg(ev.accuracy * 100.0, 0, 'f', 1));
            const int n = int(ev.classNames.size());
            self->m_confusion->clear();
            self->m_confusion->setRowCount(n);
            self->m_confusion->setColumnCount(n + 1);
            QStringList headers{QStringLiteral("真\\预")};
            for (const auto &c : ev.classNames)
                headers << QString::fromLocal8Bit(c.c_str());
            self->m_confusion->setHorizontalHeaderLabels(headers);
            for (int i = 0; i < n; ++i) {
                self->m_confusion->setItem(i, 0,
                    new QTableWidgetItem(QString::fromLocal8Bit(ev.classNames[size_t(i)].c_str())));
                for (int j = 0; j < n; ++j)
                    self->m_confusion->setItem(i, j + 1,
                        new QTableWidgetItem(QString::number(ev.confusion[size_t(i)][size_t(j)])));
            }
        }, Qt::QueuedConnection);
    }));
}
