#include "HelpDialog.h"
#include "WindowGeometryPolicy.h"

#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextOption>
#include <QVBoxLayout>
#include <QPushButton>
#include <QHBoxLayout>
#include <QScrollBar>
#include <QTimer>

HelpDialog::HelpDialog(const QString &markdownText, QWidget *parent)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("helpManualDialog"));
    setWindowTitle(QStringLiteral("VisionFlowPlatform 使用手册"));
    resize(900, 700);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    m_browser = new QTextBrowser(this);
    m_browser->setObjectName(QStringLiteral("helpManualBrowser"));
    m_browser->setOpenExternalLinks(true);
    m_browser->setLineWrapMode(QTextEdit::WidgetWidth);
    m_browser->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_browser->setStyleSheet(
        "QTextBrowser { background: #fafafa; color: #222; font-size: 13px; }"
    );
    QTextOption opt = m_browser->document()->defaultTextOption();
    opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    m_browser->document()->setDefaultTextOption(opt);
    // Qt 6 Markdown 渲染（标题/列表/表格/代码块/粗体斜体）
    m_browser->document()->setMarkdown(markdownText);
    wrapDocumentToViewport();
    resetViewToStart();
    layout->addWidget(m_browser, 1);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch();
    auto *closeBtn = new QPushButton(QStringLiteral("关闭"), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    btnRow->addWidget(closeBtn);
    layout->addLayout(btnRow);
}

void HelpDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
    wrapDocumentToViewport();
    resetViewToStart();
    QTimer::singleShot(0, this, [this]() {
        wrapDocumentToViewport();
        resetViewToStart();
    });
}

void HelpDialog::resizeEvent(QResizeEvent *event)
{
    QDialog::resizeEvent(event);
    wrapDocumentToViewport();
}

void HelpDialog::wrapDocumentToViewport()
{
    if (!m_browser || !m_browser->viewport())
        return;
    const int width = m_browser->viewport()->width();
    if (width > 0)
        m_browser->document()->setTextWidth(width);
}

void HelpDialog::resetViewToStart()
{
    if (!m_browser)
        return;
    m_browser->moveCursor(QTextCursor::Start);
    if (QScrollBar *v = m_browser->verticalScrollBar())
        v->setValue(v->minimum());
    if (QScrollBar *h = m_browser->horizontalScrollBar())
        h->setValue(h->minimum());
}
