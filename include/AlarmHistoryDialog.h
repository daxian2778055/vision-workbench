#pragma once

#include <QDialog>
#include <QShowEvent>
#include <QTableWidget>
#include <QDateTimeEdit>
#include <QPushButton>
#include <QComboBox>

class QLabel;

class AlarmHistoryDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AlarmHistoryDialog(QWidget *parent = nullptr);
    ~AlarmHistoryDialog();

    /// 清空报警历史的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString writeRefusalReason();

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void onQuery();
    void onClear();

private:
    bool ensureWriteAllowed(const QString &action);
    void refreshWriteAccess();
    void setupUI();
    void refreshAlarms();

    QTableWidget *m_alarmTable;
    QDateTimeEdit *m_fromDateTime;
    QDateTimeEdit *m_toDateTime;
    QPushButton *m_queryButton;
    QPushButton *m_clearButton;
    QLabel *m_readOnlyHint;
    QPushButton *m_closeButton;
};
