#include "ReportDialog.h"
#include "WindowGeometryPolicy.h"
#include "CsvEscape.h"
#include "VmSharedText.h"
#include "AppDatabase.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QGroupBox>
#include <QDateTime>
#include <QPainter>
#include <QPaintEvent>
#include <QFileDialog>
#include <QFile>
#include <QTextStream>
#include <QMessageBox>
#include <QTimer>
#include <QApplication>
#include <QMap>

namespace {

class ReportChartWidget : public QWidget
{
public:
    struct Bar {
        QString name;
        int total = 0;
        int passed = 0;
        int failed = 0;
    };

    explicit ReportChartWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("reportChart"));
        setMinimumHeight(140);
    }

    void setBars(const QList<Bar> &bars)
    {
        m_bars = bars;
        update();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QWidget::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor(0x25, 0x25, 0x28));
        painter.setPen(QColor(0x3c, 0x3c, 0x42));
        painter.drawRect(rect().adjusted(0, 0, -1, -1));

        QRectF area = rect().adjusted(40, 20, -20, -30);
        if (area.width() <= 0 || area.height() <= 0)
            return;

        if (m_bars.isEmpty()) {
            painter.setPen(QColor(0xc8, 0xc8, 0xd0));
            painter.drawText(area, Qt::AlignCenter, QStringLiteral("暂无数据"));
            return;
        }

        double maxTotal = 1.0;
        for (const auto &s : m_bars)
            maxTotal = qMax(maxTotal, static_cast<double>(s.total));

        const double barWidth = area.width() / m_bars.size() * 0.6;
        const double gap = area.width() / m_bars.size();

        painter.setPen(QColor(0x3c, 0x3c, 0x42));
        painter.drawLine(QPointF(area.left(), area.bottom()),
                         QPointF(area.right(), area.bottom()));

        for (int i = 0; i < m_bars.size(); ++i) {
            const auto &s = m_bars[i];
            const double x = area.left() + i * gap + (gap - barWidth) / 2.0;
            const double passH = area.height() * s.passed / maxTotal;
            const double failH = area.height() * s.failed / maxTotal;

            painter.fillRect(QRectF(x, area.bottom() - passH, barWidth, passH),
                             QColor(0x52, 0xc4, 0x1a));
            painter.fillRect(QRectF(x, area.bottom() - passH - failH, barWidth, failH),
                             QColor(0xe6, 0x53, 0x00));

            painter.setPen(QColor(0xc8, 0xc8, 0xd0));
            QFont f = painter.font();
            f.setPointSizeF(8.5);
            painter.setFont(f);
            painter.drawText(QRectF(x, area.bottom() + 4, barWidth + 8, 18),
                             Qt::AlignHCenter, s.name);
            painter.setPen(QColor(0xe8, 0xe8, 0xec));
            painter.drawText(QRectF(x, area.top() - 2, barWidth, 16),
                             Qt::AlignHCenter, QString::number(s.total));
        }
    }

private:
    QList<Bar> m_bars;
};

} // namespace

ReportDialog::ReportDialog(QWidget *parent)
    : QDialog(parent)
{
    setupUI();
}

ReportDialog::~ReportDialog()
{
}

void ReportDialog::setupUI()
{
    setWindowTitle(QStringLiteral("\u68C0\u6D4B\u62A5\u8868"));
    setMinimumSize(800, 560);
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    auto *mainLayout = new QVBoxLayout(this);

    auto *titleLabel = new QLabel(QStringLiteral("<b>\u68C0\u6D4B\u7ED3\u679C\u7EDF\u8BA1\u62A5\u8868</b>"));
    titleLabel->setStyleSheet("font-size: 14px;");
    mainLayout->addWidget(titleLabel);

    m_hintLabel = new QLabel(this);
    m_hintLabel->setObjectName(QStringLiteral("reportHint"));
    m_hintLabel->setStyleSheet(QStringLiteral("color: #c8c8d0;"));
    mainLayout->addWidget(m_hintLabel);

    auto *filterGroup = new QGroupBox(QStringLiteral("\u67E5\u8BE2\u8303\u56F4"));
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

    m_queryBtn = new QPushButton(QStringLiteral("\u7EDF\u8BA1"));
    m_queryBtn->setMinimumHeight(28);
    filterLayout->addWidget(m_queryBtn);

    m_exportBtn = new QPushButton(QStringLiteral("\u5BFC\u51FA CSV"));
    m_exportBtn->setMinimumHeight(28);
    filterLayout->addWidget(m_exportBtn);

    filterLayout->addStretch();
    mainLayout->addWidget(filterGroup);

    m_statTable = new QTableWidget();
    m_statTable->setColumnCount(4);
    m_statTable->setHorizontalHeaderLabels({
        QStringLiteral("\u6D41\u7A0B"),
        QStringLiteral("\u603B\u6570"),
        QStringLiteral("\u901A\u8FC7"),
        QStringLiteral("\u5931\u8D25")
    });
    m_statTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_statTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_statTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    mainLayout->addWidget(m_statTable);

    auto *chartLabel = new QLabel(QStringLiteral("\u901A\u8FC7\u7387\u56FE\u8868:"));
    chartLabel->setStyleSheet("font-weight: bold; margin-top: 6px;");
    mainLayout->addWidget(chartLabel);

    m_chart = new ReportChartWidget(this);
    mainLayout->addWidget(m_chart);

    connect(m_queryBtn, &QPushButton::clicked, this, &ReportDialog::onQuery);
    connect(m_exportBtn, &QPushButton::clicked, this, &ReportDialog::onExport);
}

void ReportDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
    if (!m_initialLoadDone) {
        m_initialLoadDone = true;
        setBusy(true);
        QApplication::processEvents();
        QTimer::singleShot(0, this, [this]() {
            refreshStats();
            setBusy(false);
        });
    }
}

void ReportDialog::setBusy(bool busy)
{
    m_busy = busy;
    if (m_hintLabel)
        m_hintLabel->setText(busy ? VmSharedText::reportBusyHint() : QString());
    if (m_queryBtn)
        m_queryBtn->setEnabled(!busy);
    if (m_exportBtn)
        m_exportBtn->setEnabled(!busy);
}

void ReportDialog::refreshStats()
{
    m_stats.clear();
    // P10：10 万条上限此前静默截断（对比统计报表有提示）；多查 1 条判定并在表格上方标注
    auto results = AppDatabase::instance()->queryResults(
        m_fromDateTime->dateTime(), m_toDateTime->dateTime(), 100001);
    const bool truncated = results.size() > 100000;
    if (truncated)
        results.removeLast();

    QMap<QString, FlowStat> map;
    for (const auto &r : results) {
        FlowStat &s = map[r.flowName];
        s.flowName = r.flowName;
        ++s.total;
        if (r.passed) ++s.passed;
        else ++s.failed;
    }
    m_stats = map.values();

    m_statTable->setRowCount(0);
    for (const auto &s : m_stats) {
        int row = m_statTable->rowCount();
        m_statTable->insertRow(row);
        m_statTable->setItem(row, 0, new QTableWidgetItem(s.flowName));
        m_statTable->setItem(row, 1, new QTableWidgetItem(QString::number(s.total)));
        m_statTable->setItem(row, 2, new QTableWidgetItem(QString::number(s.passed)));
        m_statTable->setItem(row, 3, new QTableWidgetItem(QString::number(s.failed)));
    }
    // P10：截断时标题栏提示
    setWindowTitle(truncated ? QStringLiteral("检测报表（统计已截断至 10 万条，请缩小时间范围）")
                             : QStringLiteral("检测报表"));

    QList<ReportChartWidget::Bar> bars;
    for (const auto &s : m_stats) {
        ReportChartWidget::Bar bar;
        bar.name = s.flowName;
        bar.total = s.total;
        bar.passed = s.passed;
        bar.failed = s.failed;
        bars.append(bar);
    }
    if (auto *chart = static_cast<ReportChartWidget *>(m_chart))
        chart->setBars(bars);
}

void ReportDialog::onQuery()
{
    if (m_busy)
        return;
    setBusy(true);
    QApplication::processEvents();
    QTimer::singleShot(0, this, [this]() {
        refreshStats();
        setBusy(false);
    });
}

void ReportDialog::onExport()
{
    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("\u5BFC\u51FA\u62A5\u8868"), QString(),
        QStringLiteral("CSV (*.csv)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, QStringLiteral("\u5931\u8D25"),
            QStringLiteral("\u65E0\u6CD5\u5199\u5165\u6587\u4EF6"));
        return;
    }
    QTextStream out(&file);
    // 写 UTF-8 BOM：中文 Windows 的 Excel 默认按 ANSI 解析 CSV，没有 BOM 就会把中文表头/流程名
    // 显示成乱码（结果表与检测记录两处导出已经这么做了，这里补齐一致）。
    out << QChar(0xFEFF);
    out << QStringLiteral("\u6D41\u7A0B,\u603B\u6570,\u901A\u8FC7,\u5931\u8D25\n");
    // P8/P10：流程名可由用户改为公式样文本，转义收在公共工具（列结构＋公式注入）
    for (const auto &s : m_stats) {
        out << csvField(s.flowName) << ',' << s.total << ',' << s.passed << ',' << s.failed << '\n';
    }
    out.flush();
    const bool writeOk = (out.status() == QTextStream::Ok);
    file.close();
    if (!writeOk) {
        QMessageBox::warning(this, QStringLiteral("\u5931\u8D25"),
            QStringLiteral("\u5199\u5165\u62A5\u8868\u65F6\u51FA\u9519\uFF0C\u6587\u4EF6\u53EF\u80FD\u4E0D\u5B8C\u6574"));
        return;
    }
    QMessageBox::information(this, QStringLiteral("\u63D0\u793A"),
        QStringLiteral("\u5DF2\u5BFC\u51FA\u5230: %1").arg(path));
}
