#pragma once

#include <QDialog>
#include <QShowEvent>
#include <QTableWidget>
#include <QDateTimeEdit>
#include <QPushButton>
#include <QLineEdit>

class InspectionResultDialog : public QDialog
{
    Q_OBJECT

public:
    explicit InspectionResultDialog(QWidget *parent = nullptr);
    ~InspectionResultDialog();

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void onQuery();
    void onExport();
    void onOpenImage();

private:
    void setupUI();
    void refreshResults();
    void openImageAt(int row);

    QTableWidget *m_resultTable;
    QDateTimeEdit *m_fromDateTime;
    QDateTimeEdit *m_toDateTime;
    QLineEdit *m_flowFilter;
    QPushButton *m_queryButton;
    QPushButton *m_exportButton;
    QPushButton *m_openImageButton;
    QPushButton *m_closeButton;
};
