#pragma once

#include <QDialog>
#include "HalconWindow.h"

class NodeBase;
class QComboBox;
class QLabel;
class QPushButton;
class QShowEvent;

/// 在图上框选并按类别保存裁块到 annotations/<类名>/
class AnnotationDialog : public QDialog
{
    Q_OBJECT
public:
    AnnotationDialog(NodeBase *node, const QString &annotationDir, QWidget *parent = nullptr);

    QString annotationDir() const { return m_dir; }
    /// 标注写操作拒绝原因（OP-083）：写闸优先，其次已登录非 Engineer；空串 = 放行。
    /// 对话框自身与调用方（分类器训练节点回写 trainDir）共用同一判据。
    static QString writeRefusalReason();

protected:
    /// OP-061：显示时把窗口收进当前屏幕可用区
    void showEvent(QShowEvent *event) override;

private slots:
    void onDrawBox();
    void onRoiEdited(const RoiShape &shape);
    void refreshClassList();

private:
    void clampToAvailableScreen();
    void loadImage();
    void refreshWriteAccess();
    bool ensureWriteAllowed(const QString &action);

    NodeBase *m_node = nullptr;
    QString m_dir;
    HalconWindow *m_view = nullptr;
    QComboBox *m_classCombo = nullptr;
    QPushButton *m_drawBtn = nullptr;
    QLabel *m_hint = nullptr;
};
