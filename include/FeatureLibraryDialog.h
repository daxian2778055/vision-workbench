#pragma once

#include <QDialog>

class QComboBox;
class QLabel;
class QShowEvent;
class QTableWidget;
class QPushButton;

/// 特征库管理（2026-10-27）：现场要看得到库里有什么——浏览/预览/删除/清空。
/// 之前只能靠节点入库，库里状态不可见，换型排查无从下手。
class FeatureLibraryDialog : public QDialog
{
    Q_OBJECT
public:
    explicit FeatureLibraryDialog(QWidget *parent = nullptr);

    /// 特征库删除/清空的拒绝理由（写闸优先，其次已登录非 Engineer）；空串表示允许
    static QString writeRefusalReason();

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void reload();
    void onDeleteSelected();
    void onClearAll();
    void onSelectionChanged();

private:
    bool ensureWriteAllowed(const QString &action);
    void refreshWriteAccess();
    void fillTable();

    QComboBox *m_detectorFilter = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_preview = nullptr;
    QLabel *m_summary = nullptr;
    QLabel *m_readOnlyHint = nullptr;
    QPushButton *m_deleteBtn = nullptr;
    QPushButton *m_clearBtn = nullptr;
};
