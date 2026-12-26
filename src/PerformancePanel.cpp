#include "PerformancePanel.h"
#include "CsvEscape.h"
#include "ComputeBackend.h"
#include "FlowExecutor.h"
#include "UiEventProfiler.h"   // OP-070：UI 消费者侧事件画像
#include "NodeBase.h"
#include <QAbstractItemView>
#include <QHeaderView>
#include <QFileDialog>
#include <QTextStream>
#include <QDateTime>
#include <QMessageBox>

PerformancePanel::PerformancePanel(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
}

void PerformancePanel::bindExecutor(FlowExecutor *executor)
{
    // AH3c：同一执行器重复绑定不清空统计（切页会反复调用），换执行器才重置。
    if (m_boundExecutor == executor && executor)
        return;
    if (m_boundExecutor)
        unbindExecutor();

    // AH3c：新绑定立即清空旧流程数据，即使新流程已在后台运行、启动信号早已发出。
    clearStats();
    m_boundExecutor = executor;
    const quint64 generation = ++m_bindGeneration;
    if (executor) {
        m_nodeTimeConnection = connect(
            executor, &FlowExecutor::nodeExecutionTime, this,
            [this, generation, executor](const QString &name, int type, int moduleId, qint64 ms) {
                UiEventScope uiEventScope(executor, UiEventKinds::NodeExecutionTime);
                if (generation == m_bindGeneration)
                    onNodeExecutionTime(name, type, moduleId, ms);
            });
        m_flowTimeConnection = connect(
            executor, &FlowExecutor::flowExecutionTime, this,
            [this, generation](qint64 ms) {
                if (generation == m_bindGeneration)
                    onFlowExecutionTime(ms);
            });
        m_startConnection = connect(
            executor, &FlowExecutor::executionStarted, this, [this, generation]() {
                if (generation == m_bindGeneration)
                    clearStats();
            });
    }
}

FlowExecutor *PerformancePanel::boundExecutor() const
{
    return m_boundExecutor.data();
}

void PerformancePanel::unbindExecutor()
{
    // AH3c：解绑也推进代次，已排队的旧信号即使投递进来也会被过滤。
    ++m_bindGeneration;
    disconnect(m_nodeTimeConnection);
    disconnect(m_flowTimeConnection);
    disconnect(m_startConnection);
    if (m_boundExecutor) {
        disconnect(m_boundExecutor, nullptr, this, nullptr);
        m_boundExecutor = nullptr;
    }
    // AH3/AH4：解绑时把已累计的终值刷到界面；统计是值数据，解绑后仍可读。
    m_uiRefreshTimer.invalidate();
    updateTable();
    updateSummary();
}

void PerformancePanel::setupUi()
{
    m_backendLabel = new QLabel(ComputeBackend::instance().describe());
    m_backendLabel->setObjectName(QStringLiteral("computeBackendLabel"));
    m_backendLabel->setStyleSheet(QStringLiteral("color: #0a7;"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    // 标题栏
    auto *headerLayout = new QHBoxLayout();
    auto *titleLabel = new QLabel(QStringLiteral("性能分析"));
    titleLabel->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 14px;"));
    headerLayout->addWidget(titleLabel);
    headerLayout->addStretch();
    // 计算后端状态（2026-10-27）：现场要看清当前是 GPU 加速还是回退 CPU
    headerLayout->addWidget(m_backendLabel);

    m_clearBtn = new QPushButton(QStringLiteral("清空"));
    m_clearBtn->setToolTip(QStringLiteral("清空统计数据"));
    connect(m_clearBtn, &QPushButton::clicked, this, &PerformancePanel::clearStats);
    headerLayout->addWidget(m_clearBtn);

    m_exportBtn = new QPushButton(QStringLiteral("导出"));
    m_exportBtn->setToolTip(QStringLiteral("导出统计数据到 CSV 文件"));
    connect(m_exportBtn, &QPushButton::clicked, this, [this]() {
        QString filePath = QFileDialog::getSaveFileName(
            this, QStringLiteral("导出性能数据"),
            QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss") + "_performance.csv",
            QStringLiteral("CSV 文件 (*.csv)"));
        if (!filePath.isEmpty()) {
            exportToCsv(filePath);
        }
    });
    headerLayout->addWidget(m_exportBtn);

    layout->addLayout(headerLayout);

    // 整体耗时
    m_flowTimeLabel = new QLabel(QStringLiteral("流程总耗时: --"));
    m_flowTimeLabel->setStyleSheet(QStringLiteral("font-size: 12px; color: #666;"));
    layout->addWidget(m_flowTimeLabel);

    // 统计表格
    m_table = new QTableWidget();
    m_table->setColumnCount(7);
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("算子名称"),
        QStringLiteral("类型"),
        QStringLiteral("执行次数"),
        QStringLiteral("总耗时(ms)"),
        QStringLiteral("平均耗时(ms)"),
        QStringLiteral("最小耗时(ms)"),
        QStringLiteral("最大耗时(ms)")
    });

    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_table->setSelectionBehavior(QTableWidget::SelectRows);
    m_table->setSelectionMode(QTableWidget::SingleSelection);
    m_table->setAlternatingRowColors(true);
    m_table->setSortingEnabled(true);

    // 点击行时发出信号
    connect(m_table, &QTableWidget::cellClicked, this, [this](int row, int column) {
        Q_UNUSED(column);
        QTableWidgetItem *item = m_table->item(row, 0);
        if (item) {
            const int moduleId = item->data(Qt::UserRole).toInt();
            if (moduleId > 0)
                emit nodeClicked(moduleId);
        }
    });

    layout->addWidget(m_table);

    // 汇总信息
    m_summaryLabel = new QLabel(QStringLiteral("共 0 个算子，总执行次数: 0"));
    m_summaryLabel->setStyleSheet(QStringLiteral("font-size: 11px; color: #888;"));
    layout->addWidget(m_summaryLabel);
}

void PerformancePanel::onNodeExecutionTime(const QString &nodeName, int nodeType,
                                           int moduleId, qint64 elapsedMs)
{
    NodeStats &stats = m_nodeStats[moduleId];
    stats.nodeName = nodeName;
    // P8：表头是"类型"，此前却显示整数枚举值；改为可读分类名
    static const char *kTypeNames[] = {"图像采集", "图像处理", "形状分析", "测量", "逻辑", "输出"};
    stats.nodeType = (nodeType >= 0 && nodeType < 6)
                         ? QString::fromUtf8(kTypeNames[nodeType])
                         : QString::number(nodeType);
    stats.executionCount++;
    stats.totalTime += elapsedMs;
    stats.minTime = qMin(stats.minTime, elapsedMs);
    stats.maxTime = qMax(stats.maxTime, elapsedMs);
    stats.lastTime = elapsedMs;

    // AG3：高帧率下每节点都重建整张表会把 GUI 事件队列堆满；统计每秒刷新 10 次足够读数。
    if (!m_uiRefreshTimer.isValid() || m_uiRefreshTimer.elapsed() >= 100) {
        m_uiRefreshTimer.restart();
        updateTable();
        updateSummary();
    }
}

void PerformancePanel::onFlowExecutionTime(qint64 totalMs)
{
    m_flowTimes.append({QDateTime::currentMSecsSinceEpoch(), totalMs});
    // P10：连续模式长时间运行无界增长会吃内存；保留最近 5000 轮（导出/显示足够）
    constexpr int kMaxFlowTimes = 5000;
    if (m_flowTimes.size() > kMaxFlowTimes)
        m_flowTimes.remove(0, m_flowTimes.size() - kMaxFlowTimes);
    m_flowTimeLabel->setText(QStringLiteral("流程总耗时: %1 ms").arg(totalMs));

    // AH4：流程耗时在全部节点信号之后发出，是末批统计的天然 flush 点。
    // 0ms 定时器把同一事件循环内的多轮 flush 合并，既保证终值可见又不破坏 100ms 节流。
    if (!m_flushPending) {
        m_flushPending = true;
        QTimer::singleShot(0, this, [this]() {
            m_flushPending = false;
            m_uiRefreshTimer.invalidate();
            updateTable();
            updateSummary();
        });
    }
}

void PerformancePanel::clearStats()
{
    m_nodeStats.clear();
    m_flowTimes.clear();
    m_uiRefreshTimer.invalidate();
    m_table->setRowCount(0);
    m_flowTimeLabel->setText(QStringLiteral("流程总耗时: --"));
    m_summaryLabel->setText(QStringLiteral("共 0 个算子，总执行次数: 0"));
}

void PerformancePanel::updateTable()
{
    m_table->setSortingEnabled(false);

    // 保存当前选中行
    int selectedRow = -1;
    QList<QTableWidgetItem*> selectedItems = m_table->selectedItems();
    if (!selectedItems.isEmpty()) {
        selectedRow = selectedItems.first()->row();
    }

    m_table->setRowCount(m_nodeStats.size());

    int row = 0;
    for (auto it = m_nodeStats.begin(); it != m_nodeStats.end(); ++it, ++row) {
        const int moduleId = it.key();
        const NodeStats &stats = it.value();

        auto *nameItem = new QTableWidgetItem(stats.nodeName);
        nameItem->setData(Qt::UserRole, moduleId);
        m_table->setItem(row, 0, nameItem);

        m_table->setItem(row, 1, new QTableWidgetItem(stats.nodeType));
        m_table->setItem(row, 2, new QTableWidgetItem(QString::number(stats.executionCount)));
        m_table->setItem(row, 3, new QTableWidgetItem(QString::number(stats.totalTime)));
        m_table->setItem(row, 4, new QTableWidgetItem(QString::number(stats.averageTime(), 'f', 2)));
        m_table->setItem(row, 5, new QTableWidgetItem(QString::number(stats.minTime)));
        m_table->setItem(row, 6, new QTableWidgetItem(QString::number(stats.maxTime)));

        // 高亮耗时较长的算子（平均耗时 > 100ms）
        if (stats.averageTime() > 100) {
            for (int col = 0; col < m_table->columnCount(); ++col) {
                QTableWidgetItem *item = m_table->item(row, col);
                if (item) {
                    item->setBackground(QColor(255, 200, 200));
                }
            }
        }
    }

    // 恢复选中行
    if (selectedRow >= 0 && selectedRow < m_table->rowCount()) {
        m_table->selectRow(selectedRow);
    }

    m_table->setSortingEnabled(true);
}

void PerformancePanel::updateSummary()
{
    int totalNodes = m_nodeStats.size();
    int totalExecutions = 0;
    qint64 totalTime = 0;

    for (const auto &stats : m_nodeStats) {
        totalExecutions += stats.executionCount;
        totalTime += stats.totalTime;
    }

    m_summaryLabel->setText(
        QStringLiteral("共 %1 个算子，总执行次数: %2，总耗时: %3 ms")
            .arg(totalNodes)
            .arg(totalExecutions)
            .arg(totalTime));
}

void PerformancePanel::exportToCsv(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                           QStringLiteral("无法打开文件: %1").arg(filePath));
        return;
    }

    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);

    // BOM：此前用 C 字符串写三个字节，实测只写出中文正文、BOM 没落盘
    // （Qt 把该字节串按本地 8 位解释，与 QTextStream 的 Utf8 编码不同步）。
    // 与报表导出/本测试统一用 QChar(0xFEFF)，中文 Windows Excel 才不乱码。
    stream << QChar(0xFEFF);

    // 写入表头
    stream << QStringLiteral("算子名称,类型,执行次数,总耗时(ms),平均耗时(ms),最小耗时(ms),最大耗时(ms)\n");

    // P8/P10：字段转义收在公共工具（列结构＋公式注入，两处导出同形）
    for (auto it = m_nodeStats.begin(); it != m_nodeStats.end(); ++it) {
        const NodeStats &stats = it.value();
        stream << csvField(stats.nodeName) << ","
               << csvField(stats.nodeType) << ","
               << stats.executionCount << ","
               << stats.totalTime << ","
               << QString::number(stats.averageTime(), 'f', 2) << ","
               << stats.minTime << ","
               << stats.maxTime << "\n";
    }

    // 写入汇总
    stream << "\n";
    stream << QStringLiteral("流程执行记录\n");
    stream << QStringLiteral("时间戳,耗时(ms)\n");
    for (const auto &record : m_flowTimes) {
        stream << QDateTime::fromMSecsSinceEpoch(record.first).toString("yyyy-MM-dd hh:mm:ss.zzz")
               << "," << record.second << "\n";
    }

    stream.flush();
    const bool writeOk = (stream.status() == QTextStream::Ok);
    file.close();
    if (!writeOk) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                             QStringLiteral("写入性能数据时出错，文件可能不完整: %1").arg(filePath));
        return;
    }
    QMessageBox::information(this, QStringLiteral("导出成功"),
                           QStringLiteral("性能数据已导出到: %1").arg(filePath));
}
