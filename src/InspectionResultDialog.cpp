#include "InspectionResultDialog.h"
#include "WindowGeometryPolicy.h"
#include <QShowEvent>
#include "AppDatabase.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QGroupBox>
#include <QFileDialog>
#include <QMessageBox>
#include <QFile>
#include <QFileInfo>
#include <QDesktopServices>
#include <QUrl>
#include <QTextStream>
#include "ExportWriteCheck.h"
#include "CsvEscape.h"   // AG4：统一 CSV 转义含公式注入防护

InspectionResultDialog::InspectionResultDialog(QWidget *parent)
    : QDialog(parent)
{
    setupUI();
    refreshResults();
}

InspectionResultDialog::~InspectionResultDialog()
{
}

void InspectionResultDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
}

void InspectionResultDialog::setupUI()
{
    setWindowTitle(QStringLiteral("\u68C0\u6D4B\u7ED3\u679C"));
    setMinimumSize(800, 500);
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    auto *mainLayout = new QVBoxLayout(this);

    auto *titleLabel = new QLabel(QStringLiteral("<b>\u68C0\u6D4B\u7ED3\u679C\u8BB0\u5F55</b>"));
    titleLabel->setStyleSheet("font-size: 14px;");
    mainLayout->addWidget(titleLabel);

    // Filter area
    auto *filterGroup = new QGroupBox(QStringLiteral("\u67E5\u8BE2\u6761\u4EF6"));
    auto *filterLayout = new QHBoxLayout(filterGroup);

    filterLayout->addWidget(new QLabel(QStringLiteral("\u4ECE:")));
    m_fromDateTime = new QDateTimeEdit(QDateTime::currentDateTime().addDays(-1));
    m_fromDateTime->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    m_fromDateTime->setCalendarPopup(true);
    filterLayout->addWidget(m_fromDateTime);

    filterLayout->addWidget(new QLabel(QStringLiteral("\u5230:")));
    m_toDateTime = new QDateTimeEdit(QDateTime::currentDateTime());
    m_toDateTime->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    m_toDateTime->setCalendarPopup(true);
    filterLayout->addWidget(m_toDateTime);

    filterLayout->addWidget(new QLabel(QStringLiteral("\u6D41\u7A0B:")));
    m_flowFilter = new QLineEdit();
    m_flowFilter->setPlaceholderText(QStringLiteral("\u6D41\u7A0B\u540D\u79F0"));
    m_flowFilter->setMinimumWidth(120);
    filterLayout->addWidget(m_flowFilter);

    m_queryButton = new QPushButton(QStringLiteral("\u67E5\u8BE2"));
    m_queryButton->setMinimumHeight(28);
    filterLayout->addWidget(m_queryButton);

    m_exportButton = new QPushButton(QStringLiteral("\u5BFC\u51FACSV"));
    m_exportButton->setMinimumHeight(28);
    filterLayout->addWidget(m_exportButton);

    mainLayout->addWidget(filterGroup);

    // Result table
    m_resultTable = new QTableWidget();
    m_resultTable->setObjectName(QStringLiteral("inspectionResultTable"));
    m_resultTable->setColumnCount(7);
    m_resultTable->setHorizontalHeaderLabels({
        QStringLiteral("ID"),
        QStringLiteral("\u65F6\u95F4"),
        QStringLiteral("\u6D41\u7A0B"),
        QStringLiteral("\u7B97\u5B50"),
        QStringLiteral("\u7ED3\u679C"),
        QStringLiteral("\u503C"),
        QStringLiteral("\u56FE\u7247")
    });
    m_resultTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_resultTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_resultTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_resultTable->horizontalHeader()->setStretchLastSection(true);
    mainLayout->addWidget(m_resultTable);

    auto *buttonLayout = new QHBoxLayout();
    m_openImageButton = new QPushButton(QStringLiteral("\u6253\u5F00\u56FE\u7247"));
    m_openImageButton->setObjectName(QStringLiteral("inspectionOpenImageButton"));
    m_openImageButton->setMinimumHeight(30);
    m_openImageButton->setEnabled(false);
    m_openImageButton->setToolTip(QStringLiteral("\u6253\u5F00\u9009\u4E2D\u8BB0\u5F55\u5173\u8054\u7684\u56FE\u7247"));
    m_closeButton = new QPushButton(QStringLiteral("\u5173\u95ED"));
    m_closeButton->setMinimumHeight(30);
    buttonLayout->addStretch();
    buttonLayout->addWidget(m_openImageButton);
    buttonLayout->addWidget(m_closeButton);
    mainLayout->addLayout(buttonLayout);

    connect(m_queryButton, &QPushButton::clicked, this, &InspectionResultDialog::onQuery);
    connect(m_exportButton, &QPushButton::clicked, this, &InspectionResultDialog::onExport);
    connect(m_openImageButton, &QPushButton::clicked, this, &InspectionResultDialog::onOpenImage);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_resultTable, &QTableWidget::cellDoubleClicked, this,
            [this](int row, int) { openImageAt(row); });
    connect(m_resultTable, &QTableWidget::itemSelectionChanged, this, [this]() {
        const int row = m_resultTable->currentRow();
        auto *item = row >= 0 ? m_resultTable->item(row, 6) : nullptr;
        m_openImageButton->setEnabled(item && !item->text().trimmed().isEmpty());
    });
}

void InspectionResultDialog::onQuery()
{
    refreshResults();
}

void InspectionResultDialog::onExport()
{
    QString filePath = QFileDialog::getSaveFileName(this,
        QStringLiteral("\u5BFC\u51FA\u68C0\u6D4B\u7ED3\u679C"),
        QStringLiteral("inspection_results.csv"),
        QStringLiteral("CSV Files (*.csv)"));
    if (filePath.isEmpty()) return;

    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, QStringLiteral("\u5931\u8D25"), QStringLiteral("\u65E0\u6CD5\u521B\u5EFA\u6587\u4EF6"));
        return;
    }

    QTextStream out(&file);
    // BOM for Excel compatibility
    out.setEncoding(QStringConverter::Utf8);
    out << QChar(0xFEFF);

    // Header
    out << QStringLiteral("ID,\u65F6\u95F4,\u6D41\u7A0B,\u7B97\u5B50,\u7ED3\u679C,\u503C,\u56FE\u7247\n");

    for (int row = 0; row < m_resultTable->rowCount(); ++row) {
        for (int col = 0; col < m_resultTable->columnCount(); ++col) {
            if (col > 0) out << QStringLiteral(",");
            auto *item = m_resultTable->item(row, col);
            if (item)
                out << csvField(item->text());   // AG4：引号 + 公式注入统一转义
        }
        out << QStringLiteral("\n");
    }

    // 写成功才算导出成功（2026-10-26）：收尾检查集中在 ExportWriteCheck
    if (!ExportWriteCheck::finishTextExport(this, file, out, filePath))
        return;
    QMessageBox::information(this, QStringLiteral("\u6210\u529F"), QStringLiteral("\u68C0\u6D4B\u7ED3\u679C\u5DF2\u5BFC\u51FA"));
}

void InspectionResultDialog::onOpenImage()
{
    openImageAt(m_resultTable->currentRow());
}

void InspectionResultDialog::openImageAt(int row)
{
    if (row < 0 || row >= m_resultTable->rowCount())
        return;
    auto *item = m_resultTable->item(row, 6);
    const QString path = item ? item->text().trimmed() : QString();
    if (path.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("\u6253\u5F00\u56FE\u7247"),
                             QStringLiteral("\u8BE5\u8BB0\u5F55\u6CA1\u6709\u5173\u8054\u56FE\u7247\u3002"));
        return;
    }
    if (!QFileInfo::exists(path)) {
        QMessageBox::warning(this, QStringLiteral("\u6253\u5F00\u56FE\u7247"),
                             QStringLiteral("\u56FE\u7247\u4E0D\u5B58\u5728\uFF08\u53EF\u80FD\u5C1A\u672A\u5199\u5165\u6216\u5DF2\u88AB\u6E05\u7406\uFF09\uFF1A\n%1").arg(path));
        return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
        QMessageBox::warning(this, QStringLiteral("\u6253\u5F00\u56FE\u7247"),
                             QStringLiteral("\u65E0\u6CD5\u6253\u5F00\u56FE\u7247\uFF1A\n%1").arg(path));
    }
}

void InspectionResultDialog::refreshResults()
{
    m_resultTable->setRowCount(0);
    QDateTime from = m_fromDateTime->dateTime();
    QDateTime to = m_toDateTime->dateTime();

    // P10 复核：截断判定必须在筛选之后——原SQL先取全局 500 条、在内存里筛流程名，
    // 筛后只剩几条却仍写"仅显示最近 500 条"，且真正匹配的行可能在被丢弃的那批里。
    // 把流程名筛选下推到 SQL 的 WHERE，501 条探测与展示都是同一筛选集。
    QString flowFilter = m_flowFilter->text().trimmed();
    auto results = AppDatabase::instance()->queryResults(from, to, 501, flowFilter);
    const bool truncated = results.size() > 500;
    if (truncated)
        results.removeLast();

    for (const auto &r : results) {

        int row = m_resultTable->rowCount();
        m_resultTable->insertRow(row);
        m_resultTable->setItem(row, 0, new QTableWidgetItem(QString::number(r.id)));
        m_resultTable->setItem(row, 1, new QTableWidgetItem(r.timestamp.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
        m_resultTable->setItem(row, 2, new QTableWidgetItem(r.flowName));
        m_resultTable->setItem(row, 3, new QTableWidgetItem(r.nodeName));

        auto *resultItem = new QTableWidgetItem(r.passed ? QStringLiteral("OK") : QStringLiteral("NG"));
        resultItem->setForeground(r.passed ? QColor(0, 128, 0) : Qt::red);
        m_resultTable->setItem(row, 4, resultItem);

        m_resultTable->setItem(row, 5, new QTableWidgetItem(r.value));
        m_resultTable->setItem(row, 6, new QTableWidgetItem(r.imagePath));
    }
    m_resultTable->resizeColumnsToContents();
    setWindowTitle(truncated ? QStringLiteral("检查明细（仅显示最近 500 条，请缩小时间范围）")
                             : QStringLiteral("检查明细"));
}
