#pragma once

#include <QDialog>
#include <QResizeEvent>
#include <QShowEvent>

class QTextBrowser;

/// 使用手册查看对话框（Markdown 渲染，只读）
class HelpDialog : public QDialog
{
    Q_OBJECT
public:
    explicit HelpDialog(const QString &markdownText, QWidget *parent = nullptr);

protected:
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void resetViewToStart();
    void wrapDocumentToViewport();

    QTextBrowser *m_browser = nullptr;
};
