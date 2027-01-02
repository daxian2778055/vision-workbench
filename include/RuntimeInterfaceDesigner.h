#pragma once

#include <QDialog>
#include <QList>
#include <QPointer>
#include <QPoint>
#include <QShowEvent>
#include "RuntimeInterface.h"

class QListWidget;
class QComboBox;
class QLineEdit;
class QSpinBox;
class QLabel;
class QPushButton;
class QCheckBox;
class QScrollArea;
class QTimer;
class QFormLayout;
class QDoubleSpinBox;
class QDragEnterEvent;
class QDropEvent;
class QContextMenuEvent;
class QGroupBox;
class QTableWidget;
class RuntimeDesignerCanvas;

/// 自定义运行界面设计器（对齐 VisionMaster 4.4 运行界面设计；多页 + 结果表格 + IO 状态）
class RuntimeInterfaceDesigner : public QDialog
{
    Q_OBJECT

public:
    explicit RuntimeInterfaceDesigner(
        const QStringList &nodeFullNames,
        QWidget *parent = nullptr);

    /// OP-083：写闸优先、已登录非 Engineer 拒绝；空串放行（无会话夹具放行）。
    static QString writeRefusalReason();
    /// 设计结果（供应用/保存）
    const RuntimeInterface &resultInterface() const { return m_layout; }
    /// 默认布局文件路径（应用目录下）
    static QString defaultLayoutPath();
    /// 撤销栈深度（回归测试 / 现场诊断用）
    int undoDepth() const { return m_undo.undoDepth(); }

protected:
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private slots:
    void addCurrentPaletteControl();
    void deleteSelected();
    void clearAll();
    void saveLayout();
    void loadLayout();
    void applyAndClose();
    void onControlSelected(int index);
    void onPropertyEdited();
    // 结果表格列交互
    void onColumnAdd();
    void onColumnDel();
    // 控件复制（Ctrl+D 原位级联；Ctrl+C / Ctrl+V 走官方剪贴板语义）
    void duplicateSelected();
    void copySelected();
    void pasteControl();
    /// 按钮「数据源配置」弹窗（官方实机：触发命令类型 | 方法 | 输入参数）
    void configureButtonActions();
    /// 控件库拖放到画布：pos 为画布坐标（官方 9.2.2「按住左键移动到编辑区松开」）
    void addControlAt(const QPoint &pos);
    /// 控件右键菜单（官方 9.1：删除 / 撤销 / 重做 / 图层位置）
    void onControlContextMenu(int index, const QPoint &globalPos);
    /// 线图阵列：添加/删除一条数据系列
    void onChartSeriesAdd();
    void onChartSeriesDel();
    /// 条件信号灯：增删条件 / 条件表单元格改值
    void onLightCondAdd();
    void onLightCondDel();
    void onLightCondChanged(int row, int column);
    /// 启用/关闭当前页的内层 Tab（官方 9.3「Tab页」，页级实现）
    void enableInnerTabs();
    // 控件层级（官方工具条 4 档：顶层 / 上一层 / 底层 / 下一层）
    void raiseSelected();
    void lowerSelected();
    void raiseToTop();
    void lowerToBottom();
    // 撤销/重做（结构性操作）
    void undo();
    void redo();
    /// 几何编辑（拖动/缩放/方向键）手势的开始/结束：一次手势只入栈一枚「改前快照」
    void onGeometryEditStarted();
    void onGeometryEditFinished();
    // 多选批量对齐（官方 6 种：左/水平居中/右/顶/垂直居中/底；分布 2 种）
    void onAlignLeft();
    void onAlignHCenter();
    void onAlignRight();
    void onAlignTop();
    void onAlignVCenter();
    void onAlignBottom();
    void onAlignHSpread();
    void onAlignVSpread();
    // 多页管理
    void addPage();
    void removePage();
    void duplicatePage();
    void movePageUp();
    void movePageDown();
    void renamePage();
    void onPageSelected(int index);
    // 模板（官方 9.1 工具条：选择已保存模板应用 / 把当前设计另存为模板）
    void saveAsTemplate();
    void applyTemplate();

private:
    void refreshWriteAccess();
    bool ensureWriteAllowed(const QString &action);
    void rebuildCanvas();
    /// 按 m_layout.canvas 设画布尺寸并挂当前页（原先 8 处重复 setPage）
    void setCanvasPage();
    /// 文本框组合：重建「行」表与所选行的颜色条件表；条件表改值写回
    void refreshTextEntryRows();
    void refreshTextEntryCondTable();
    void onTextEntryCondChanged(int row, int column);
    /// 当前编辑页：子界面编辑态返回 subPages[id]，否则根当前页。
    RuntimeInterfacePage *effectivePage();
    void updateSubEditUi();
    /// 刷新「编辑内层Tab」选择器（随页/内层 Tab 变化重建候选并回选画布当前目标）
    void refreshEditInnerTabCombo();
    /// 画布滚动区上方的页内 Tab 条：标签和提示不依赖画布横向滚动
    void refreshInnerTabBar();
    void syncInnerTabBarChecks();
    /// 刷新画布尺寸 / 固定栏厚度输入框（随画布配置或切页变化，不触发写回）
    void refreshCanvasConfigControls();
    /// 「应用画布尺寸」：按勾选等比缩放画布区控件后改画布尺寸并重建
    void applyCanvasSize();
    /// 固定栏厚度写回当前页（四个 spin 共用一个入口，只留一个撤销点）
    void onBarThicknessChanged();
    void populateBindKeyCombo();
    void refreshPropertyPanel();
    void refreshPageList();
    void pushUndo();
    /// 属性面板里的「直接改控件字段」统一入口（2026-11-11）：
    /// 压一次撤销点（600ms 内合并，拖数字框只留一个）。此前 15 处 lambda 各自
    /// 改字段却不进撤销栈，等于面板上一半的编辑无法回退。
    bool markPropertyEdit();

public:
    /// 只读：主页控件副本（回归测试断言面板编辑是否真能撤销用，不参与产品流程；
    /// 与 serialIoThreadForTest 等既有测试钩子同风格）
    QList<RuntimeControl> controlsForTest() const;

private:
    void afterRestore();
    void movePage(int delta);
    RuntimeControl *selectedControl();
    /// 按控件库行号添加；dropPos 非空时以它为中心放控件
    void addControlByRow(int row, const QPoint &dropPos = QPoint());

    RuntimeInterface m_layout;
    QStringList m_nodeNames;
    RuntimeInterfaceUndoStack m_undo;   /// 结构性操作快照的撤销/重做栈（值语义深拷贝）
    /// 几何手势的「改前快照」：手势开始时拷一份，结束时与当前布局比对后再入栈
    RuntimeInterface m_geometryUndoBefore;
    bool m_geometryEditActive = false;
    /// 有未保存修改（保存/加载/应用成功后清零；关闭时据此提示）
    bool m_dirty = false;
    /// 属性编辑的撤销合并定时器：600ms 内的连续输入只留一个撤销点
    QTimer *m_propUndoTimer = nullptr;

    QListWidget *m_pageList = nullptr;
    QListWidget *m_palette = nullptr;
    RuntimeDesignerCanvas *m_canvas = nullptr;
    QScrollArea *m_canvasScroll = nullptr;
    /// 画布上方固定页内 Tab 条（objectName=designerInnerTabBar）
    QWidget *m_innerTabBar = nullptr;
    QWidget *m_innerTabButtonHost = nullptr;
    QLabel *m_innerTabHint = nullptr;
    /// 编辑内层Tab选择器（-1 = 全部画布；仅当前页启用内层 Tab 时可用）
    QComboBox *m_editInnerTabCombo = nullptr;
    // 画布尺寸 + 固定栏厚度（官方 9.1/9.3；B1「按比例适配」）
    QSpinBox *m_canvasWidthSpin = nullptr;
    QSpinBox *m_canvasHeightSpin = nullptr;
    QCheckBox *m_canvasScaleCheck = nullptr;
    QSpinBox *m_barTopSpin = nullptr;
    QSpinBox *m_barBottomSpin = nullptr;
    QSpinBox *m_barLeftSpin = nullptr;
    QSpinBox *m_barRightSpin = nullptr;
    /// refreshCanvasConfigControls() 播种期间置真：拦掉 valueChanged 写回，避免四个撤销点
    bool m_updatingCanvasConfig = false;

    // 属性面板
    QLineEdit *m_titleEdit = nullptr;
    QLabel *m_typeLabel = nullptr;
QLabel *m_geometryLabel = nullptr;   /// 布局组只读显示尺寸/位置（官方 T/B/L/R 待 B2）
    QComboBox *m_bindTypeCombo = nullptr;
    QComboBox *m_bindKeyCombo = nullptr;
    QLineEdit *m_colorEdit = nullptr;
    QSpinBox *m_fontSpin = nullptr;
    // 官方外观分组（2026-11-09 按实机截图补）：字形加粗 + 背景 / 边框 / 点击色
    QCheckBox *m_boldCheck = nullptr;
    QLineEdit *m_bgColorEdit = nullptr;
    QLineEdit *m_borderColorEdit = nullptr;
    QLineEdit *m_pressedColorEdit = nullptr;
    /// 官方按钮「数据源」是一个「配置」按钮（打开动作表）；非按钮控件隐藏该行
    QPushButton *m_actionConfigBtn = nullptr;
    QFormLayout *m_dataForm = nullptr;   /// 数据源分组，用于按控件类型切行可见性
    QFormLayout *m_appearForm = nullptr; /// 外观分组，用于按类型隐藏图片/时区行
    QLabel *m_layoutHint = nullptr;      /// 布局说明，需完整换行可见
    QLabel *m_readOnlyHint = nullptr;    ///< OP-083 只读态提示
    QList<QPointer<QWidget>> m_readOnlyBlockedWidgets; ///< 只读态下被阻断信号的属性控件
    // 参数设置控件（官方 9.3）：订阅节点 int/float 参数
    QLineEdit *m_paramKeyEdit = nullptr;
    QDoubleSpinBox *m_paramMinSpin = nullptr;
    QDoubleSpinBox *m_paramMaxSpin = nullptr;
    QWidget *m_paramRangeHost = nullptr;   /// 取值范围整行的容器（按类型隐藏）
    QLineEdit *m_comboOptionsEdit = nullptr;   /// 组合框候选值（逗号分隔，仅该类型显示）
    // 图片 / 世界时钟（官方 9.3）
    QLineEdit *m_imagePathEdit = nullptr;
    QSpinBox *m_tzOffsetSpin = nullptr;
    QWidget *m_imageHost = nullptr;    /// 图片路径整行容器（按类型隐藏）
    QWidget *m_tzHost = nullptr;       /// 时区偏移整行容器
    // 所属区域（官方固定栏）：画布 / 上 / 下 / 左 / 右
    QComboBox *m_zoneCombo = nullptr;
    /// 内层 Tab 归属（仅当当前页启用了内层 Tab 时显示）
    QComboBox *m_innerTabCombo = nullptr;
    QLabel *m_innerTabLabel = nullptr;   /// 内层Tab行标签（随组合框一起隐藏）
    QCheckBox *m_visibleCheck = nullptr;   /// 运行时是否显示（隐藏控件仍留在设计画布上以便编辑）
    QPushButton *m_raiseBtn = nullptr;     /// 上移一层
    QPushButton *m_lowerBtn = nullptr;     /// 下移一层
    // 结果表格专用（列 = 下拉添加 / 列表删除）
    QListWidget *m_columnList = nullptr;
    QComboBox *m_columnSource = nullptr;
    QPushButton *m_columnAddBtn = nullptr;
    QPushButton *m_columnDelBtn = nullptr;
    QWidget *m_colBtnHost = nullptr;     /// 添加列/删除列整行，非表格时隐藏
    QSpinBox *m_tableMaxRows = nullptr;
    // 线图阵列专用（官方 9.3 图表）：数据系列 + 标题/标题栏/最新执行条数/颜色
    QGroupBox *m_chartGroup = nullptr;
    QLineEdit *m_chartTitleEdit = nullptr;
    QCheckBox *m_chartShowTitleCheck = nullptr;
    QSpinBox *m_chartHistorySpin = nullptr;
    QLineEdit *m_chartBgEdit = nullptr;
    QLineEdit *m_chartAxisEdit = nullptr;
    QComboBox *m_chartSource = nullptr;
    QListWidget *m_chartSeriesList = nullptr;
    QPushButton *m_chartSeriesAddBtn = nullptr;
    QPushButton *m_chartSeriesDelBtn = nullptr;
    // 设置变量 / OK-NG / 条件信号灯（官方 9.3 基础组）
    QComboBox *m_bindKey2Combo = nullptr;        ///< OK/NG 的 NG 绑定键（仅该类型显示）
    QGroupBox *m_lightCondGroup = nullptr;       ///< 条件信号灯条件表
    QTableWidget *m_lightCondTable = nullptr;
    QPushButton *m_lightCondAddBtn = nullptr;
    QPushButton *m_lightCondDelBtn = nullptr;
    // 多图像 / 运行状态 / 界面日志（官方「控件配置参考」）
    QGroupBox *m_multiGroup = nullptr;
    QSpinBox *m_multiCount = nullptr;
    QComboBox *m_multiLayout = nullptr;
    QTableWidget *m_multiTable = nullptr;
    QGroupBox *m_statusGroup = nullptr;
    QComboBox *m_statusSource = nullptr;
    QSpinBox *m_statusRadius = nullptr;
    // 产量看板（WS-11）：统计流程 + 统计区间
    QGroupBox *m_statsGroup = nullptr;
    QComboBox *m_statsFlowCombo = nullptr;
    QComboBox *m_statsPeriodCombo = nullptr;
    QGroupBox *m_logGroup = nullptr;
    QCheckBox *m_logShowTitle = nullptr;
    QSpinBox *m_logMaxLines = nullptr;
    // 文本框组合（官方「控件配置参考」）
    QGroupBox *m_textEntryGroup = nullptr;
    QComboBox *m_textEntryOrientation = nullptr;
    QSpinBox *m_textEntrySpacing = nullptr;
    QCheckBox *m_textEntryShowTitle = nullptr;
    QTableWidget *m_textEntryTable = nullptr;
    QPushButton *m_textEntryAddBtn = nullptr;
    QPushButton *m_textEntryDelBtn = nullptr;
    QTableWidget *m_textEntryCondTable = nullptr;
    QPushButton *m_textEntryCondAddBtn = nullptr;
    QPushButton *m_textEntryCondDelBtn = nullptr;
    int m_textEntryCondRow = -1;   ///< 条件表当前编辑的条目下标
    // 子界面（官方「子界面」）：页存在 RuntimeInterface::subPages，控件只持 id
    QGroupBox *m_pageGroup = nullptr;            ///< 子界面编辑时禁用页管理
    QWidget *m_subEditBanner = nullptr;          ///< 画布上方「正在编辑子界面」条
    QLabel *m_subEditLabel = nullptr;
    QPushButton *m_subBackBtn = nullptr;
    QGroupBox *m_subGroup = nullptr;
    QPushButton *m_subEditBtn = nullptr;
    QLineEdit *m_subPasswordEdit = nullptr;
    QCheckBox *m_subIconCheck = nullptr;
    QSpinBox *m_subRadius = nullptr;
    QString m_editingSubPageId;                  ///< 空 = 编辑根页

    int m_selected = -1;
    bool m_updatingProps = false;
    bool m_updatingPages = false;

    /// 打开后把窗口收进屏幕可用区；主窗更小时也不超出主窗，避免 1366 下超宽超高。
    void clampToAvailableScreen();
    /// 大屏上把设计器铺到可用区，让默认 1200×760 画布尽量完整露出。
    void fitCanvasWorkspaceToHost();
    QRect designerAvailableRect() const;
};

/// 设计画布：网格背景 + 可拖动/缩放的控件（工作于当前页；支持 Ctrl+点击多选与批量对齐）
class RuntimeDesignerCanvas : public QWidget
{
    Q_OBJECT

public:
    /// 官方 9.1 工具条：对齐 6 种（多选 ≥2）、分布 2 种（多选 ≥3）
    enum AlignMode { AlignLeft, AlignHCenter, AlignRight,
                     AlignTop, AlignVCenter, AlignBottom,
                     AlignHSpread, AlignVSpread };

    explicit RuntimeDesignerCanvas(QWidget *parent = nullptr);
    void setPage(RuntimeInterfacePage *page);
    /// 画布逻辑尺寸（官方 9.3.1 画布可配置；默认 1200×760）
    void setCanvasSize(const QSize &size);
    /// 写闸/角色拒绝时禁止画布几何拖动、缩放与方向键微调
    void setGeometryWritable(bool writable);
    /// 聚焦编辑某个内层 Tab（-1 = 全部画布；越界钳制，变更后重建画布）
    void setEditInnerTab(int idx);
    int editInnerTab() const { return m_editInnerTab; }
    /// 设计器已在滚动区外画出 Tab 条时，画布只保留占位，避免窄视口裁切标签
    void setInnerTabChromeExternal(bool on);

    /// 控件存储坐标（画布区/固定栏各自的局部坐标）→ 画布绝对坐标（设计器 1:1 显示用）
    QRect toCanvasRect(const RuntimeControl &ctrl) const;
    /// 画布绝对坐标 → 该控件所属区域的局部坐标（拖动/缩放后写回用）
    QRect toStoredRect(const RuntimeControl &ctrl, const QRect &canvasRect) const;
    void rebuild();
    void selectIndex(int index);
    void selectIndex(int index, bool additive);   /// additive=true 时切换多选
    int selectedIndex() const { return m_selected; }
    const QList<int> &selectedSet() const { return m_selectedSet; }
    void alignSelected(AlignMode mode);

signals:
    void controlSelected(int index);
    /// 控件库条目被拖放到画布（行类型由设计器按 m_palette->currentRow() 取）
    void paletteDropped(const QPoint &pos);
    /// 控件上右键（官方 9.1：删除/撤销/重做/图层位置支持右键操作）
    void controlContextMenu(int index, const QPoint &globalPos);
    /// 几何编辑（拖动/缩放/方向键）开始/结束：设计器据此记录「改前快照」
    void geometryEditStarted();
    void geometryEditFinished();

protected:
    void paintEvent(QPaintEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

public:
    /// 刷新指定控件（属性修改后调用）
    void refreshControl(int index);

private:
    RuntimeInterfacePage *m_layout = nullptr;
    QList<QWidget *> m_frames;
    int m_editInnerTab = -1;      /// 正在编辑的内层 Tab（-1 = 显示全部控件）
    bool m_innerTabChromeExternal = false;
    bool m_geometryWritable = true;   /// 写闸/角色拒绝时画布几何编辑只读
    int m_selected = -1;          /// 最后选中（属性面板目标）
    QList<int> m_selectedSet;     /// 选中集合（多选）

    friend class DesignerControlFrame;
};

/// 设计器控件框（可拖动/右下角缩放/方向键微调）
class DesignerControlFrame : public QWidget
{
    Q_OBJECT

public:
    DesignerControlFrame(RuntimeDesignerCanvas *canvas, int index);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
    RuntimeDesignerCanvas *m_canvas;
    int m_index;
    bool m_dragging = false;
    bool m_resizing = false;
    QPoint m_dragStartGlobal;
    QRect m_geoStart;
};
