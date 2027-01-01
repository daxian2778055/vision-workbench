#include <QLineEdit>
#include <QDoubleSpinBox>
#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QSlider>
#include "TemplateSearchBudget.h"
#include "ModuleEditorDialog.h"
#include "DprIcon.h"
#include "HalconNode.h"
#include "OpencvTemplateMatchNode.h"
#include "TemplateConfigDialog.h"
#include <QAbstractItemView>
#include <QGroupBox>
#include <QHeaderView>
#include <QListWidget>
#include <QTabWidget>
#include <QMessageBox>
#include <QTableWidget>
#include "OpencvUtil.h"
#include "DataObject.h"
#include "FlowScene.h"
#include "NodeRegistry.h"
#include "Port.h"
#include "Connection.h"
#include "VariablePanel.h"
#include "VisionWorkbenchStyle.h"
#include "NodeResultFields.h"
#include "RoiGeometry.h"
#include "SessionManager.h"
#include "WindowGeometryPolicy.h"

#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QGuiApplication>
#include <QScreen>
#include <QShowEvent>
#include <QSplitter>
#include <QPushButton>
#include <QLabel>
#include <QScrollArea>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QCheckBox>
#include <QRadioButton>
#include <QButtonGroup>
#include <QSpinBox>
#include <QComboBox>
#include <QColorDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTimer>
#include <QHeaderView>
#include <QToolButton>
#include <QMenu>
#include <QApplication>
#include <QEvent>
#include <functional>
#include <QSettings>
#include <QScreen>
#include <QPainter>
#include <QPixmap>
#include <QIcon>
#include <opencv2/imgcodecs.hpp>
#include "ImageFileIO.h"
#include <opencv2/imgproc.hpp>


namespace {
/// 窗口几何持久化文件（应用目录，随包走）。
/// 不用 QSettings 默认构造（注册表）：现场实测注册表写入被静默丢弃
/// （保存日志 66 字节但注册表无键，疑似权限虚拟化/组策略），INI 直写文件可靠可见。
QString geometryStorePath()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/module_editor.ini");
}

/// 关闭回滚只还原配置。moduleStatus / 测量值 / 失败原因属于本轮运行结果，
/// 取消编辑不能把成功轮打回 NG，也不能把失败轮打回打开时的 OK。
bool isPreservedRuntimeResult(NodeBase *node, const QString &name)
{
    if (name == QLatin1String("moduleStatus")
        || name == QLatin1String("elapsedMs")
        || isNodeReasonKey(name)) {
        return true;
    }
    if (name.startsWith(QLatin1String("roi")))
        return false;
    if (!node)
        return false;
    const QVector<NodeResultField> fields = node->resultDisplayFields();
    for (const NodeResultField &field : fields) {
        if (field.key == name)
            return true;
    }
    return false;
}

/// 检测区域每个输入框右侧的「图像取点」小图标（VM 同款：十字准星）。
QIcon searchPickIcon()
{
    DprIcon::Canvas canvas(QSize(16, 16));
    QPainter &p = canvas.painter();
    QPen pen(QColor(QStringLiteral("#FFFFFF")));
    pen.setWidthF(1.3);
    p.setPen(pen);
    p.drawEllipse(QPointF(8, 8), 4.0, 4.0);
    p.drawLine(QPointF(8, 1), QPointF(8, 4));
    p.drawLine(QPointF(8, 12), QPointF(8, 15));
    p.drawLine(QPointF(1, 8), QPointF(4, 8));
    p.drawLine(QPointF(12, 8), QPointF(15, 8));
    return QIcon(canvas.finish());
}
}

ModuleEditorDialog::ModuleEditorDialog(NodeBase *node, QWidget *parent)
    : QDialog(parent)
    , m_node(node)
{
    setAttribute(Qt::WA_DeleteOnClose);
    // VM 子窗浅色主题：主工作台深色，但模块配置子窗是 #F2F3F5 底、#E76900 主题色。
    setStyleSheet(VisionWorkbenchStyle::moduleDialogStylesheet());
    // VM 模块窗标题：「<模块号> <模块名>」（如「3 轮廓匹配」），不再写"编辑模块 — xxx"。
    setWindowTitle(node ? QStringLiteral("%1 %2").arg(node->moduleId()).arg(node->name())
                        : QStringLiteral("模块配置"));
    // 窗口几何持久化：用户拖过一次就永久记住（含位置），下次直接用；
    // 首次（无存档）按屏幕可用区自适应，绝不超出屏幕（旧固定 1100×720 在小屏/缩放屏会溢出）
    {
        QSettings settings(geometryStorePath(), QSettings::IniFormat);
        const QByteArray geo = settings.value(QStringLiteral("editor/geometry")).toByteArray();
        qDebug() << "ModuleEditor: restore geometry bytes =" << geo.size()
                 << "from" << geometryStorePath();
        if (geo.isEmpty() || !restoreGeometry(geo)) {
            QRect avail;
            if (const QScreen *scr = QGuiApplication::primaryScreen())
                avail = scr->availableGeometry();
            // VM 4.4 模块窗是窄栏工具窗（约 400×570），不是宽屏对话框。
            resize(qMin(440, qMax(400, avail.width() - 40)),
                   qMin(620, qMax(560, avail.height() - 80)));
        }
    }

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);

    // 工具条装进独立容器：模板匹配按 VM 只保留页签（下面的动作已在各页内提供），
    // 其它算子仍需要绘制/掩膜等入口，保留这一行。
    auto *toolbarHost = new QWidget(this);
    toolbarHost->setObjectName(QStringLiteral("moduleToolbarHost"));
    auto *toolbar = new QHBoxLayout(toolbarHost);
    toolbar->setContentsMargins(0, 0, 0, 0);
    // P1-1：左上角帮助入口（对标 VM 模块窗的 ? 按钮）
    m_helpBtn = new QToolButton(this);
    m_helpBtn->setObjectName(QStringLiteral("moduleHelpButton"));
    m_helpBtn->setText(QStringLiteral("?"));
    m_helpBtn->setToolTip(QStringLiteral("查看本算子的帮助说明"));
    m_helpBtn->setFixedSize(26, 26);
    auto *execBtn = new QPushButton(QStringLiteral("执行算子"));
    auto *recomputeBtn = new QPushButton(QStringLiteral("重算下游"));
    recomputeBtn->setToolTip(QStringLiteral("参数改完后：作废本算子及其下游的缓存，只重跑这一段链路（不重跑无关分支）"));
    auto *drawBtn = new QPushButton(QStringLiteral("在图上绘制"));
    auto *searchBtn = new QPushButton(QStringLiteral("\u7ed8\u5236\u641c\u7d22\u533a\u57df"));   // 绘制搜索区域
    auto *polyBtn = new QPushButton(QStringLiteral("\u7ed8\u5236\u591a\u8fb9\u5f62\u533a\u57df"));   // 绘制多边形区域
    polyBtn->setToolTip(QStringLiteral("\u5355\u51fb\u9010\u70b9\u3001\u53cc\u51fb\u5b8c\u6210\uff1a\u591a\u8fb9\u5f62\u641c\u7d22\u533a\u57df\uff08\u4f18\u5148\u4e8e\u77e9\u5f62\uff09"));
    searchBtn->setToolTip(QStringLiteral("\u5728\u56fe\u4e0a\u6846\u5b9a\u641c\u7d22\u533a\u57df\uff1a\u53ea\u5728\u8fd9\u4e2a\u6846\u5185\u627e\u6a21\u677f"));
    // B2：编辑对象切换。两个互斥按钮，句柄只出现在当前对象上——
    // 之前两个框同时可拖，点哪个都不中（现场"拖不动/拖错"）。
    m_targetGeomBtn = new QToolButton();
    m_targetGeomBtn->setText(QStringLiteral("编辑：模板框"));
    m_targetGeomBtn->setCheckable(true);
    m_targetGeomBtn->setChecked(true);
    m_targetGeomBtn->setToolTip(QStringLiteral("当前编辑对象 = 模板框（绿色，带角点/旋转柄）"));
    m_targetSearchBtn = new QToolButton();
    m_targetSearchBtn->setText(QStringLiteral("编辑：搜索区域"));
    m_targetSearchBtn->setCheckable(true);
    m_targetSearchBtn->setToolTip(QStringLiteral("当前编辑对象 = 搜索区域（青色，可直接拖角点改大小）"));
    auto *clearGeomBtn = new QPushButton(QStringLiteral("清除几何"));
    auto *maskBtn = new QPushButton(QStringLiteral("编辑掩膜"));
    auto *clearMaskBtn = new QPushButton(QStringLiteral("清除掩膜"));
    auto *saveTmplBtn = new QPushButton(QStringLiteral("保存模板图像"));
    // 训练模板（r19 补全清单第 3 项）：按当前 ROI 从图像训练并落盘，
    // 训练完立刻刷新模板预览、并在画布上显示匹配结果（VM 的训练手感）。
    m_trainTmplBtn = new QPushButton(QStringLiteral("训练模板"));
    auto *evalBtn = new QPushButton(QStringLiteral("评估模板"));
    auto *budgetBtn = new QPushButton(QStringLiteral("参数体检"));
    auto *wizardBtn = new QPushButton(QStringLiteral("向导"));
    wizardBtn->setToolTip(QStringLiteral("按步骤训练模板：画框 → 设范围 → 评估"));
    budgetBtn->setToolTip(QStringLiteral("算一下角度×尺度的组合数与预计耗时，防止现场卡顿"));
    evalBtn->setToolTip(QStringLiteral("按当前参数跑一次，给出模板质量评级与改进建议"));
    m_trainTmplBtn->setToolTip(QStringLiteral("按当前 ROI 从图像训练并保存模板，随后刷新预览与结果"));
    auto *fitBtn = new QPushButton(QStringLiteral("适应窗口"));
    m_autoRecomputeCheck = new QCheckBox(QStringLiteral("自动预览"));
    m_autoRecomputeCheck->setObjectName(QStringLiteral("autoRecomputeCheck"));
    m_autoRecomputeCheck->setChecked(false);
    m_autoRecomputeCheck->setToolTip(QStringLiteral(
        "勾选后：改参数 / 拖 ROI / 涂掩膜立即重算预览（去抖 400ms）。\n"
        "不勾选时改动只暂存在本窗口，点「确定」才提交并重算；点「取消」丢弃本次改动。"));
    toolbar->addWidget(execBtn);
    toolbar->addWidget(recomputeBtn);
    toolbar->addWidget(drawBtn);
    toolbar->addWidget(m_targetGeomBtn);
    toolbar->addWidget(m_targetSearchBtn);
    toolbar->addWidget(clearGeomBtn);
    toolbar->addWidget(maskBtn);
    toolbar->addWidget(clearMaskBtn);
    // P2-10：模板专属动作收进「模板工具」下拉，避免一行十几个按钮把通用动作挤没
    //（VM 的模块窗也不会把所有模板动作平铺在主工具条上）。
    auto *tmplToolsBtn = new QToolButton(this);
    tmplToolsBtn->setObjectName(QStringLiteral("templateToolsButton"));
    tmplToolsBtn->setText(QStringLiteral("模板工具"));
    tmplToolsBtn->setToolTip(QStringLiteral("模板匹配专属动作：搜索区域、训练、评估、体检、向导"));
    tmplToolsBtn->setPopupMode(QToolButton::InstantPopup);
    {
        QMenu *menu = new QMenu(tmplToolsBtn);
        auto addActionFor = [menu](const QString &text, QPushButton *button) {
            QAction *act = menu->addAction(text);
            QObject::connect(act, &QAction::triggered, button, &QPushButton::click);
        };
        addActionFor(QStringLiteral("绘制搜索区域"), searchBtn);
        addActionFor(QStringLiteral("绘制多边形区域"), polyBtn);
        addActionFor(QStringLiteral("保存模板图像"), saveTmplBtn);
        addActionFor(QStringLiteral("训练模板"), m_trainTmplBtn);
        addActionFor(QStringLiteral("评估模板"), evalBtn);
        addActionFor(QStringLiteral("参数体检"), budgetBtn);
        addActionFor(QStringLiteral("向导"), wizardBtn);
        tmplToolsBtn->setMenu(menu);
    }
    toolbar->addWidget(tmplToolsBtn);
    // P2-10：模板专属动作收进菜单后，按钮本体仍保留（菜单项通过 click() 触发），
    // 但不参与工具条布局。统一挂在隐藏容器里，避免无父控件时游离在窗口左上角，
    // 也保证既有按按钮文本查找的调用方/测试仍能找到它们。
    {
        auto *tmplButtonHost = new QWidget(this);
        auto *tmplButtonLay = new QHBoxLayout(tmplButtonHost);
        tmplButtonLay->setContentsMargins(0, 0, 0, 0);
        for (QPushButton *b : {searchBtn, polyBtn, saveTmplBtn, m_trainTmplBtn,
                               evalBtn, budgetBtn, wizardBtn}) {
            tmplButtonLay->addWidget(b);
        }
        tmplButtonHost->setVisible(false);
    }
    toolbar->addWidget(m_autoRecomputeCheck);

    // 变量引用：点开即列出可引用的 {模块号.参数名} / {global.名称}，选中插入到参数编辑框。
    // 列表在展开时实时生成（provider），因此运行中出现的新变量也能立刻引用。
    m_varRefButton = new QToolButton(this);
    m_varRefButton->setObjectName(QStringLiteral("varRefButton"));
    m_varRefButton->setText(QStringLiteral("变量引用"));
    m_varRefButton->setToolTip(QStringLiteral("把变量引用插入到「最近编辑的参数框」光标处，"
                                              "实现上游结果 → 下游参数的表达式联动"));
    m_varRefButton->setPopupMode(QToolButton::InstantPopup);
    m_varRefMenu = new QMenu(m_varRefButton);
    m_varRefMenu->setObjectName(QStringLiteral("varRefMenu"));
    m_varRefButton->setMenu(m_varRefMenu);
    connect(m_varRefMenu, &QMenu::aboutToShow, this, &ModuleEditorDialog::rebuildReferenceMenu);
    toolbar->addWidget(fitBtn);
    toolbar->addStretch();
    root->addWidget(toolbarHost);

    // VM 模块窗是纯页签窗：顶部只保留帮助入口；「变量引用」是参数订阅的等价入口，
    // 与帮助同放一行，不占页签高度（旧版把它塞在长工具条里，模板窗隐藏工具条后入口就丢了）。
    auto *topBar = new QHBoxLayout();
    topBar->setContentsMargins(0, 0, 0, 0);
    topBar->addWidget(m_helpBtn);
    topBar->addWidget(m_varRefButton);
    m_readOnlyHint = new QLabel();
    m_readOnlyHint->setObjectName(QStringLiteral("moduleEditorReadOnlyHint"));
    m_readOnlyHint->setStyleSheet(QStringLiteral("color:#C0392B;"));
    m_readOnlyHint->setVisible(false);
    topBar->addWidget(m_readOnlyHint);
    topBar->addStretch();
    root->addLayout(topBar);

    m_hintLabel = new QLabel();
    m_hintLabel->setObjectName(QStringLiteral("paramHintLabel"));
    // VM 模块窗页签上方没有提示行；提示放到底部状态位（不占页签高度）。
    m_hintLabel->setWordWrap(true);
    m_hintLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    m_hintLabel->setMinimumWidth(160);
    m_hintLabel->setStyleSheet(QStringLiteral("color:#666;"));

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    m_view = new HalconWindow(splitter);
    m_view->setMinimumWidth(480);

    auto *right = new QWidget(splitter);
    auto *rightLay = new QVBoxLayout(right);
    rightLay->setContentsMargins(0, 0, 0, 0);

    m_templatePreview = new QLabel(QStringLiteral("模板预览"));
    m_templatePreview->setAlignment(Qt::AlignCenter);
    m_templatePreview->setMinimumHeight(120);
    m_templatePreview->setStyleSheet(QStringLiteral("background:#FFFFFF; color:#9A9A9A; border:1px solid #D8D8D8;"));
    rightLay->addWidget(m_templatePreview);

    // VM「特征模板」页：模板列表 + 创建/编辑/删除（列表项 = 一个模板对象，不是文件路径）
    m_templateList = new QListWidget();
    m_templateList->setObjectName(QStringLiteral("templateList"));
    m_templateList->setMinimumHeight(160);
    m_templateList->setToolTip(QStringLiteral("当前算子的模板列表；点一行即切换当前匹配用的模板"));
    rightLay->addWidget(m_templateList);
    auto *tmplBtns = new QHBoxLayout();
    m_tmplNewBtn = new QPushButton(QStringLiteral("创建"));
    m_tmplLoadBtn = new QPushButton(QStringLiteral("载入"));
    m_tmplLoadBtn->setObjectName(QStringLiteral("templateLoadButton"));
    m_tmplEditBtn = new QPushButton(QStringLiteral("编辑模板"));
    m_tmplUpBtn = new QPushButton(QStringLiteral("上移"));
    m_tmplDownBtn = new QPushButton(QStringLiteral("下移"));
    m_tmplDelBtn = new QPushButton(QStringLiteral("删除所有模板"));
    m_tmplUpBtn->setObjectName(QStringLiteral("templateMoveUpButton"));
    m_tmplDownBtn->setObjectName(QStringLiteral("templateMoveDownButton"));
    m_tmplNewBtn->setToolTip(QStringLiteral("打开「模板配置」窗：在图上框形状、调参数、确定即创建"));
    m_tmplLoadBtn->setToolTip(QStringLiteral("从本地图像载入一个模板（VM「特征模板」页的载入）"));
    m_tmplEditBtn->setToolTip(QStringLiteral("编辑列表里选中的模板（原地更新）"));
    m_tmplUpBtn->setToolTip(QStringLiteral("把选中的模板上移一位（未开全部搜索模式时优先试靠前的模板）"));
    m_tmplDownBtn->setToolTip(QStringLiteral("把选中的模板下移一位"));
    m_tmplDelBtn->setToolTip(QStringLiteral("清空该算子的模板列表（文件不删）"));
    tmplBtns->addWidget(m_tmplNewBtn);
    tmplBtns->addWidget(m_tmplLoadBtn);
    tmplBtns->addWidget(m_tmplEditBtn);
    tmplBtns->addWidget(m_tmplUpBtn);
    tmplBtns->addWidget(m_tmplDownBtn);
    tmplBtns->addWidget(m_tmplDelBtn);
    rightLay->addLayout(tmplBtns);

    // VM 结果表口径：每个命中一行，列 = 序号/中心X/中心Y/匹配点X/匹配点Y/角度/尺度X/尺度Y/分数
    m_resultTable = new QTableWidget(0, 10);
    m_resultTable->setObjectName(QStringLiteral("moduleResultTable"));
    m_resultTable->setHorizontalHeaderLabels(
        {QStringLiteral("序号"), QStringLiteral("中心X"), QStringLiteral("中心Y"),
         QStringLiteral("匹配点X"), QStringLiteral("匹配点Y"), QStringLiteral("角度"),
         QStringLiteral("尺度X"), QStringLiteral("尺度Y"), QStringLiteral("分数"),
         QStringLiteral("模板")});
    m_resultTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_resultTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_resultTable->verticalHeader()->setVisible(false);
    m_resultTable->horizontalHeader()->setStretchLastSection(true);
    m_resultTable->setMaximumHeight(130);
    rightLay->addWidget(m_resultTable);

    m_paramHost = new QScrollArea();
    m_paramHost->setObjectName(QStringLiteral("moduleEditorParamHost"));
    m_paramHost->setWidgetResizable(true);
    // 参数区只允许纵向滚动：横向滚动条强制关闭（参数被横向裁切/来回滚看的体验根因）
    m_paramHost->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    rightLay->addWidget(m_paramHost, 1);

    // 参数面板保底宽度：无论窗口怎么缩，右侧参数一列始终放得下（≥360px）
    right->setMinimumWidth(360);

    m_splitter = splitter;
    splitter->addWidget(m_view);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    // 分栏比例持久化：无存档时右侧固定 420px（参数列足够宽），左侧拿剩余
    {
        QSettings settings;
        const QByteArray splitState =
            settings.value(QStringLiteral("moduleEditor/splitter")).toByteArray();
        if (splitState.isEmpty() || !splitter->restoreState(splitState)) {
            QList<int> sizes { qMax(520, width() - 420), 420 };
            splitter->setSizes(sizes);
        }
    }
    root->addWidget(splitter, 1);

    auto *bottom = new QHBoxLayout();
    // 掩膜画笔半径入口：此前 HalconWindow::setMaskBrushRadius 有实现却**没有任何调用者**，
    // 半径永远固定为默认的 16，粗结构上涂抹太慢、细小区域又太糙。这里补上入口
    // （只在支持掩膜的算子上显示），改动立即作用于正在进行的涂抹。
    auto *maskBrushLabel = new QLabel(QStringLiteral("画笔半径:"));
    auto *maskBrushSpin = new QSpinBox();
    maskBrushSpin->setRange(2, 80);
    maskBrushSpin->setValue(16);
    maskBrushSpin->setToolTip(QStringLiteral("掩膜涂抹的画笔半径（像素），范围 2–80。"));
    if (m_view) {
        m_view->setMaskBrushRadius(maskBrushSpin->value());
    }
    connect(maskBrushSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        if (m_view) {
            m_view->setMaskBrushRadius(v);
        }
        emit maskBrushRadiusChanged(v);   // 画笔实际落在主画布
    });
    auto *maskEraseCheck = new QCheckBox(QStringLiteral("擦除"));
    maskEraseCheck->setToolTip(QStringLiteral("勾选后在图上拖拽即擦除掩膜；取消则涂抹保留"));
    connect(maskEraseCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (m_view)
            m_view->setMaskPaintKeep(!on);
        emit maskEraseModeChanged(on);   // 画笔实际落在主画布
    });
    bottom->addWidget(maskEraseCheck);
    bottom->addWidget(maskBrushLabel);
    bottom->addWidget(maskBrushSpin);
    // P2-8：左下角「恢复默认值」（VM 运行参数页左下角口径；只对声明式参数算子可见）
    m_restoreDefaultsBtn = new QPushButton(QStringLiteral("恢复默认值"));
    m_restoreDefaultsBtn->setObjectName(QStringLiteral("moduleEditorRestoreDefaultsButton"));
    m_restoreDefaultsBtn->setToolTip(QStringLiteral("把本算子的全部参数恢复为出厂默认值；点「确定」后才提交"));
    bottom->addWidget(m_restoreDefaultsBtn);
    bottom->addWidget(m_hintLabel, 1);

    // VM 4.4 模块窗底部按钮：连续执行 / 执行 / 确定（图 13「轮廓匹配特征模板列表」）。
    // 先留弹性空间，三个按钮保持 sizeHint、靠右排（VM 不是等宽铺满整行）。
    bottom->addStretch(1);
    m_continuousBtn = new QToolButton();
    m_continuousBtn->setObjectName(QStringLiteral("continuousRunButton"));
    m_continuousBtn->setText(QStringLiteral("连续执行"));
    m_continuousBtn->setCheckable(true);
    m_continuousBtn->setStyleSheet(QStringLiteral(
        "QToolButton { background:#FCFCFC; color:#333333; border:1px solid #C9C9C9;"
        " border-radius:2px; padding:4px 10px; min-height:22px; }"
        "QToolButton:hover { background:#F2F2F2; border-color:#E76900; }"
        "QToolButton:checked { background:#E76900; color:#FFFFFF; border-color:#E76900; }"));
    m_continuousBtn->setToolTip(QStringLiteral("勾选后改动即重算（自动预览）；取消则改完点「执行」或「确定」"));
    connect(m_continuousBtn, &QToolButton::toggled, this, [this](bool on) {
        if (m_autoRecomputeCheck && m_autoRecomputeCheck->isChecked() != on)
            m_autoRecomputeCheck->setChecked(on);
        if (!on && m_autoRecomputeTimer)
            m_autoRecomputeTimer->stop();
        if (on)
            emit executeRequested();
    });
    // 顶部「自动预览」与底部「连续执行」是同一开关的两处入口：双向同步；
    // 关掉时取消挂起的 400ms 去抖，避免关闭后仍弹出一次迟到的自动重算。
    connect(m_autoRecomputeCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (m_continuousBtn && m_continuousBtn->isChecked() != on) {
            const QSignalBlocker block(m_continuousBtn);
            m_continuousBtn->setChecked(on);
        }
        if (!on && m_autoRecomputeTimer)
            m_autoRecomputeTimer->stop();
    });
    auto *bottomExecBtn = new QPushButton(QStringLiteral("执行"));
    bottomExecBtn->setToolTip(QStringLiteral("按当前参数执行一次本算子"));
    connect(bottomExecBtn, &QPushButton::clicked, this, &ModuleEditorDialog::executeRequested);
    m_cancelBtn = new QPushButton(QStringLiteral("取消"), this);
    m_cancelBtn->setToolTip(QStringLiteral("放弃本次修改并回滚到打开时的参数"));
    m_okBtn = new QPushButton(QStringLiteral("确定"));
    m_okBtn->setObjectName(QStringLiteral("moduleEditorOkButton"));
    m_okBtn->setDefault(true);
    m_okBtn->setToolTip(QStringLiteral("提交本次修改并重算本算子及其下游"));
    bottom->addWidget(m_continuousBtn);
    bottom->addWidget(bottomExecBtn);
    bottom->addWidget(m_okBtn);
    // 旧「取消」按钮保留对象（既有调用/测试按文本查找），但不进入 VM 布局：
    // 关闭窗口 = 放弃未提交改动，与 VM 右上角 X 一致。
    m_cancelBtn->setVisible(false);
    root->addLayout(bottom);

    HalconNode *hn = halconNode();
    const bool hasGeom = hn && hn->geometryRoiType() != RoiType::None;
    const bool hasMask = hn && hn->supportsMaskEdit();
    const bool isTmpl = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    m_restoreDefaultsBtn->setVisible(hn && !hn->paramSpecs().isEmpty());
    drawBtn->setVisible(hasGeom);
    clearGeomBtn->setVisible(hasGeom);
    maskBtn->setVisible(hasMask);
    clearMaskBtn->setVisible(hasMask);
    maskBrushLabel->setVisible(hasMask);
    maskEraseCheck->setVisible(hasMask);
    maskBrushSpin->setVisible(hasMask);
    saveTmplBtn->setVisible(isTmpl);
    // P0-3：模板专属按钮只对模板匹配算子可见（旧版对所有节点可见，点下去读不到参数）
    tmplToolsBtn->setVisible(isTmpl);
    searchBtn->setVisible(isTmpl);
    polyBtn->setVisible(isTmpl);
    m_trainTmplBtn->setVisible(isTmpl);
    evalBtn->setVisible(isTmpl);
    budgetBtn->setVisible(isTmpl);
    wizardBtn->setVisible(isTmpl);
    m_templatePreview->setVisible(isTmpl);
    // 模板匹配的内置图像区已隐藏（VM 模块窗不含图像），这两个"在窗内切换编辑对象"的按钮
    // 失去落点；模板框/搜索区域改在独立的「模板配置」窗与主画布编辑。
    m_targetGeomBtn->setVisible(false);
    m_targetSearchBtn->setVisible(false);
    m_templateList->setVisible(isTmpl);
    m_tmplNewBtn->setVisible(isTmpl);
    m_tmplLoadBtn->setVisible(isTmpl);
    m_trainTmplBtn->setVisible(isTmpl);
    m_tmplEditBtn->setVisible(isTmpl);
    m_tmplDelBtn->setVisible(isTmpl);
    // P0-2：结果显示是所有模块的通用页（非模板算子显示通用输出/状态/耗时）
    m_resultTable->setVisible(true);

    // VM 4.4 模块窗是"纯页签"窗口（图 13 轮廓匹配：约 400×570，无内置图像区）。
    // 所有算子统一：隐藏内置图像区与顶部工具条，ROI/掩膜绘制落在主画布；
    // 模板匹配的模板框/屏蔽区仍在独立「模板配置」窗完成。
    if (m_view)
        m_view->setVisible(false);
    if (m_splitter)
        m_splitter->setSizes({0, 520});
    toolbarHost->setVisible(false);
    // 存档几何可能是旧版大窗（历史上默认 760×720）；每次打开都收敛到 VM 窄栏工具窗范围，
    // 保证现场看到的模块窗与 VM 一致。上限比 VM 略宽/高，给四页签留一点余量。
    resize(qBound(420, width(), 540), qBound(560, height(), 760));

    if (hasGeom) {
        m_hintLabel->setText(QStringLiteral(
            "在图上拖拽绘制；画完后可拖中心移动、拖角点缩放、拖蓝点旋转。右键取消。"));
    } else if (hasMask) {
        m_hintLabel->setText(QStringLiteral("左键涂抹保留区（白），右键擦除（品红=忽略）。掩膜会在执行时与结果按位与。"));
    } else {
        m_hintLabel->setText(QStringLiteral("在此修改完整参数并执行。画布单击只显示摘要。"));
    }

    connect(execBtn, &QPushButton::clicked, this, &ModuleEditorDialog::executeRequested);
    connect(recomputeBtn, &QPushButton::clicked, this, &ModuleEditorDialog::recomputeRequested);
    connect(drawBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onDrawGeometry);
    connect(searchBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onDrawSearchRegion);
    connect(polyBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onDrawSearchPolygon);
    connect(m_targetGeomBtn, &QToolButton::clicked, this, &ModuleEditorDialog::onEditTargetGeometry);
    connect(m_targetSearchBtn, &QToolButton::clicked, this, &ModuleEditorDialog::onEditTargetSearch);
    connect(m_tmplNewBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onNewTemplate);
    connect(m_tmplLoadBtn, &QPushButton::clicked, this, [this]() {
        if (!ensureWriteAllowed(QStringLiteral("载入模板")))
            return;
        OpencvTemplateMatchNode *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
        if (!tmplNode)
            return;
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("载入模板图像"), QString(),
            QStringLiteral("图像文件 (*.png *.bmp *.jpg *.jpeg *.tif *.tiff)"));
        if (path.isEmpty())
            return;
        QVector<TemplateEntry> list = tmplNode->templates();
        TemplateEntry entry;
        entry.name = QFileInfo(path).baseName();
        entry.imagePath = path;
        list.append(entry);
        tmplNode->setTemplates(list);
        tmplNode->setActiveTemplateIndex(list.size() - 1);
        refreshTemplateList();
        m_paramsDirty = true;
        scheduleAutoRecompute();
    });
    connect(m_tmplEditBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onEditTemplate);
    connect(m_tmplUpBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onMoveTemplateUp);
    connect(m_tmplDownBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onMoveTemplateDown);
    connect(m_tmplDelBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onDeleteTemplate);
    connect(m_templateList, &QListWidget::currentRowChanged, this,
            &ModuleEditorDialog::onTemplateSelected);
    connect(m_templateList, &QListWidget::itemChanged, this,
            &ModuleEditorDialog::onTemplateItemChanged);
    connect(clearGeomBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onClearGeometry);
    connect(maskBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onEditMask);
    connect(clearMaskBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onClearMask);
    connect(saveTmplBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onSaveTemplate);
    connect(wizardBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onWizardGuide);
    connect(budgetBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onCheckBudget);
    connect(evalBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onEvaluateTemplate);
    connect(m_trainTmplBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onTrainTemplate);
    connect(fitBtn, &QPushButton::clicked, m_view, &HalconWindow::fitToWindow);
    connect(m_helpBtn, &QToolButton::clicked, this, [this]() { emit helpRequested(m_node); });
    connect(m_cancelBtn, &QPushButton::clicked, this, [this]() { reject(); });
    connect(m_okBtn, &QPushButton::clicked, this, [this]() { accept(); });
    connect(m_restoreDefaultsBtn, &QPushButton::clicked, this,
            &ModuleEditorDialog::restoreParamDefaults);
    connect(m_view, &HalconWindow::roiEdited, this, &ModuleEditorDialog::onRoiEdited);
    connect(m_view, &HalconWindow::roiHandleEdited, this, &ModuleEditorDialog::onRoiEdited);
    connect(m_view, &HalconWindow::maskEdited, this, &ModuleEditorDialog::onMaskEdited);

    // 自动重算去抖：连续微调参数只触发一次重算
    m_autoRecomputeTimer = new QTimer(this);
    m_autoRecomputeTimer->setSingleShot(true);
    m_autoRecomputeTimer->setInterval(400);
    connect(m_autoRecomputeTimer, &QTimer::timeout, this, &ModuleEditorDialog::onAutoRecomputeTimeout);

    // 几何即时持久化（去抖 600ms）：编辑窗是非模态的，用户习惯"调完大小直接双击下一个"，
    // 旧窗不关则关闭钩子永远不触发（首版只在 done() 保存即踩中此坑）——拖完 600ms 就落盘
    m_geoSaveTimer = new QTimer(this);
    m_geoSaveTimer->setSingleShot(true);
    m_geoSaveTimer->setInterval(600);
    connect(m_geoSaveTimer, &QTimer::timeout, this, &ModuleEditorDialog::saveGeometryNow);

    rebuildParamPanel();
    reloadFromNode();
    if (auto *hn = halconNode())
        hn->resumePreviewForEditing();
    // P1-10：记录打开时参数，作为「取消」的回滚基线
    snapshotParams();
    m_paramsDirty = false;
    // OP-062：一次模块窗编辑会话 = 一步场景撤销；取消不留撤销点，确定才压打开时快照。
    if (auto *hn = halconNode()) {
        if (FlowScene *fs = hn->flowSceneRef()) {
            m_undoScene = fs;
            m_openSceneSnapshot = fs->currentSceneSnapshot();
        }
    }
    if (SessionManager *session = SessionManager::instance()) {
        connect(session, &SessionManager::sessionChanged, this,
                [this](const QString &, const QString &) { refreshWriteAccess(); });
        connect(session, &SessionManager::writesLockChanged, this,
                [this](bool) { refreshWriteAccess(); });
    }
    refreshWriteAccess();
}

QString ModuleEditorDialog::writeRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改模块配置（需要工程师或以上角色）");
    return QString();
}

bool ModuleEditorDialog::ensureWriteAllowed(const QString &action)
{
    const QString refusal = writeRefusalReason();
    if (refusal.isEmpty())
        return true;
    if (m_hintLabel)
        m_hintLabel->setText(QStringLiteral("%1未执行：%2").arg(action, refusal));
    return false;
}

void ModuleEditorDialog::refreshWriteAccess()
{
    const QString refusal = writeRefusalReason();
    const bool writable = refusal.isEmpty();
    if (m_readOnlyHint) {
        m_readOnlyHint->setText(writable ? QString() : QStringLiteral("只读：%1").arg(refusal));
        m_readOnlyHint->setVisible(!writable);
    }
    if (m_paramHost)
        m_paramHost->setEnabled(writable);
    if (m_restoreDefaultsBtn)
        m_restoreDefaultsBtn->setEnabled(writable);
    if (m_okBtn)
        m_okBtn->setEnabled(writable);
    if (m_varRefButton)
        m_varRefButton->setEnabled(writable);
    if (m_templateList)
        m_templateList->setEnabled(writable);
    for (QPushButton *b : { m_tmplNewBtn, m_tmplLoadBtn, m_tmplEditBtn, m_tmplUpBtn,
                            m_tmplDownBtn, m_tmplDelBtn, m_trainTmplBtn }) {
        if (b)
            b->setEnabled(writable);
    }
    if (!writable) {
        if (m_paramHost) {
            for (QWidget *w : m_paramHost->findChildren<QWidget *>()) {
                if (!w || w->signalsBlocked())
                    continue;
                if (!qobject_cast<QAbstractButton *>(w)
                    && !qobject_cast<QAbstractSpinBox *>(w)
                    && !qobject_cast<QComboBox *>(w)
                    && !qobject_cast<QLineEdit *>(w)
                    && !qobject_cast<QPlainTextEdit *>(w)
                    && !qobject_cast<QTextEdit *>(w)
                    && !qobject_cast<QTableWidget *>(w)
                    && !qobject_cast<QListWidget *>(w)
                    && !qobject_cast<QSlider *>(w)) {
                    continue;
                }
                w->blockSignals(true);
                m_readOnlyBlockedWidgets.append(w);
            }
        }
    } else {
        for (const QPointer<QWidget> &w : m_readOnlyBlockedWidgets) {
            if (w)
                w->blockSignals(false);
        }
        m_readOnlyBlockedWidgets.clear();
    }
}

ModuleEditorDialog::~ModuleEditorDialog()
{
    if (m_autoRecomputeTimer)
        m_autoRecomputeTimer->stop();
    if (m_geoSaveTimer)
        m_geoSaveTimer->stop();
    if (m_paramsDirty && m_node) {
        restoreParams();
        m_paramsDirty = false;
    }
}

void ModuleEditorDialog::done(int r)
{
    // 窗口几何的兜底保存（平时调整大小/移动即已即时落盘）
    saveGeometryNow();
    if (m_autoRecomputeTimer)
        m_autoRecomputeTimer->stop();
    // OP-033：关闭/取消/确定都不再让关闭前排队的节点延时预览覆盖结果。
    // 只取消尚未触发的预览；下面显式发起的一次基线/提交重算仍保留。
    if (auto *hn = halconNode())
        hn->cancelPendingPreview();

    // P1-10：取消 = 回滚到打开时快照；确定 = 保留并提交一次重算。
    // 右上角 X / Esc 与「取消」同义（不意外提交半改状态）。
    if (r == QDialog::Rejected) {
        const bool dirty = m_paramsDirty;
        restoreParams();
        m_paramsDirty = false;
        m_openSceneSnapshot = QJsonObject();
        if (dirty)
            emit recomputeRequested();   // 让下游回到快照值
    } else if (r == QDialog::Accepted) {
        const QString refusal = writeRefusalReason();
        if (!refusal.isEmpty()) {
            // OP-083：写闸/角色拒绝确定提交，按取消语义回滚并保持拒绝结果。
            restoreParams();
            m_paramsDirty = false;
            m_openSceneSnapshot = QJsonObject();
            if (m_hintLabel)
                m_hintLabel->setText(QStringLiteral("确定未执行：%1").arg(refusal));
            QDialog::done(QDialog::Rejected);
            return;
        }
        const bool dirty = m_paramsDirty;
        m_paramsDirty = false;
        if (dirty) {
            // OP-062：一次编辑会话 = 一步撤销；只有实际改动且场景仍在时才压栈
            if (m_undoScene && !m_openSceneSnapshot.isEmpty()
                && m_undoScene->currentSceneSnapshot() != m_openSceneSnapshot) {
                m_undoScene->pushUndoSnapshot(m_openSceneSnapshot);
            }
            emit recomputeRequested();   // 一次性提交，而不是每个控件各算一次
        }
        m_openSceneSnapshot = QJsonObject();
    }
    QDialog::done(r);
}

void ModuleEditorDialog::snapshotParams()
{
    m_paramSnapshot.clear();
    m_initialParamNames.clear();
    m_maskSnapshot = QImage();
    if (!m_node)
        return;
    for (const QString &name : m_node->getAllParamNames()) {
        if (isPreservedRuntimeResult(m_node, name))
            continue;
        m_paramSnapshot.insert(name, m_node->getParam(name));
        m_initialParamNames.insert(name);
    }
    if (auto *hn = qobject_cast<HalconNode *>(m_node))
        m_maskSnapshot = hn->editMask();
    m_enabledSnapshot = m_node->isEnabled();
}

void ModuleEditorDialog::restoreParams()
{
    if (!m_node)
        return;
    m_paramHookBusy = true;
    if (m_autoRecomputeTimer)
        m_autoRecomputeTimer->stop();
    for (auto it = m_paramSnapshot.cbegin(); it != m_paramSnapshot.cend(); ++it) {
        if (isPreservedRuntimeResult(m_node, it.key()))
            continue;
        if (auto *hn = qobject_cast<HalconNode *>(m_node))
            hn->setParam(it.key(), it.value());   // 一次回滚，避免每个参数各自触发预览
        else
            m_node->setParam(it.key(), it.value());
    }
    // P3 复核：编辑期经 writeParam/setParam 新增的 res* 键不在打开时快照里，
    // 不放回无效值则"取消"后节点仍保留改动。无 removeParam API，用无效 QVariant
    // 置回——结果字段消费者按 isValid() 过滤，等价于该参数未被编辑过。
    // 运行结果键不在快照里，取消时必须留下，否则成功轮会被打成 NG。
    if (auto *hn = qobject_cast<HalconNode *>(m_node)) {
        for (const QString &name : hn->getAllParamNames()) {
            if (m_initialParamNames.contains(name) || isPreservedRuntimeResult(m_node, name))
                continue;
            hn->setParam(name, QVariant());
        }
        // OP-062：掩膜不在参数快照里，取消必须一并回滚到打开时状态（含画布叠加）
        hn->setEditMask(m_maskSnapshot);
        if (m_view)
            m_view->setMaskImage(m_maskSnapshot);
    }
    if (m_node->isEnabled() != m_enabledSnapshot)
        m_node->setEnabled(m_enabledSnapshot);
    if (m_enabledCheck) {
        const QSignalBlocker blocker(m_enabledCheck);
        m_enabledCheck->setChecked(m_enabledSnapshot);
    }
    if (QWidget *panel = m_paramHost ? m_paramHost->widget() : nullptr)
        m_node->updateParamPanel(panel);
    m_paramHookBusy = false;
    // 参数回滚后，图形 ROI/搜索框/结果表也要回到基线
    echoGeometry();
    refreshTemplatePreview();
    refreshTemplateList();
    refreshResultTable();
    // P3：结果判断条件表是参数驱动的动态控件，取消回滚时必须一起回填，
    // 否则参数表已回到快照值、界面上显示的还是用户刚改的条件。
    if (m_judgeTable)
        loadJudgeConditions();
    refreshJudgePageControls();
    refreshParamHooks();
}

void ModuleEditorDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampToAvailableScreen();
}

void ModuleEditorDialog::clampToAvailableScreen()
{
    QScreen *scr = screen();
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    if (!scr)
        return;
    const WindowClampResult clamp = clampWindowToAvailable(
        scr->availableGeometry(), frameGeometry(), size());
    if (clamp.sizeChanged)
        resize(clamp.size);
    if (clamp.positionChanged)
        move(clamp.position);
}

void ModuleEditorDialog::resizeEvent(QResizeEvent *event)
{
    QDialog::resizeEvent(event);
    if (m_geoSaveTimer)
        m_geoSaveTimer->start();
}

void ModuleEditorDialog::moveEvent(QMoveEvent *event)
{
    QDialog::moveEvent(event);
    if (m_geoSaveTimer)
        m_geoSaveTimer->start();
}

void ModuleEditorDialog::saveGeometryNow()
{
    const QByteArray geo = saveGeometry();
    QSettings settings(geometryStorePath(), QSettings::IniFormat);
    settings.setValue(QStringLiteral("editor/geometry"), geo);
    if (m_splitter)
        settings.setValue(QStringLiteral("editor/splitter"), m_splitter->saveState());
    qDebug() << "ModuleEditor: geometry saved bytes =" << geo.size()
             << "size =" << size() << "to" << geometryStorePath();
}

HalconNode *ModuleEditorDialog::halconNode() const
{
    return qobject_cast<HalconNode *>(m_node);
}

void ModuleEditorDialog::reloadFromNode()
{
    loadImage();
    echoGeometry();
    if (HalconNode *hn = halconNode())
        m_view->setMaskImage(hn->editMask());
    refreshTemplatePreview();
    refreshTemplateList();
    refreshResultTable();
    // P3：结果判断页的条件表也是参数驱动的动态控件，外部改参后必须一起回填，
    // 否则自动重算后用户看到的还是旧条件（此前只有自动面板控件会更新）。
    if (m_judgeTable)
        loadJudgeConditions();
    refreshJudgePageControls();
    // 程序化回填参数不应触发自动重算（否则会与用户操作形成回路）
    m_paramHookBusy = true;
    if (QWidget *panel = m_paramHost->widget())
        m_node->updateParamPanel(panel);
    m_paramHookBusy = false;
    refreshParamHooks();   // 节点可能在回填时重建控件，重新挂钩
}

void ModuleEditorDialog::loadImage()
{
    if (!m_node || !m_view)
        return;
    ImageFrame img;
    if (auto *hn = halconNode()) {
        img = hn->getInputImage();
        if (!img.IsInitialized())
            img = hn->getOutputImage();
    }
    if (!img.IsInitialized()) {
        if (auto data = m_node->getOutputData(0))
            img = data->getImage();
    }
    if (img.IsInitialized())
        m_view->setImage(img, m_node->fullName());
    else
        m_view->clear();
}

void ModuleEditorDialog::rebuildParamPanel()
{
    if (!m_node || !m_paramHost)
        return;
    QWidget *panel = m_node->createParamPanel();

    // 布局修复（r19 批 A 第 1 项，现场反馈"右边参数部分没看全"）：
    // ① 包一层 QScrollArea——参数多时能滚；② 内容给最小宽度，长数值不再被裁；
    // ③ 数值输入框统一最小宽度，`2391.00` 这类不再掉一位。
    if (panel) {
        panel->setMinimumWidth(390);
        for (QLineEdit *w : panel->findChildren<QLineEdit *>())
            w->setMinimumWidth(150);
        for (QDoubleSpinBox *w : panel->findChildren<QDoubleSpinBox *>())
            w->setMinimumWidth(100);
        for (QSpinBox *w : panel->findChildren<QSpinBox *>())
            w->setMinimumWidth(90);
        for (QComboBox *w : panel->findChildren<QComboBox *>()) {
            w->setMinimumWidth(176);
            if (w->toolTip().isEmpty())
                w->setToolTip(w->currentText());
        }
        for (QLabel *w : panel->findChildren<QLabel *>()) {
            if (w->wordWrap())
                continue;
            w->setWordWrap(true);
            if (w->toolTip().isEmpty())
                w->setToolTip(w->text());
        }
        // VM 的表单是"标签左、控件右且不拉满"：控件保持 sizeHint，不随页宽拉伸，
        // 行距压到 4，避免参数区看起来松散。
        for (QFormLayout *f : panel->findChildren<QFormLayout *>()) {
            f->setVerticalSpacing(4);
            f->setHorizontalSpacing(6);
            f->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
        }

        auto *scroll = new QScrollArea();
        scroll->setWidget(panel);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        m_paramHost->setWidget(scroll);
    } else {
        m_paramHost->setWidget(panel);
    }
    installParamHooks(panel);
    rebuildVmTabs();
}

// VM 4.4 工具窗 = 基本参数 / 特征模板 / 运行参数 / 结果显示 四页（截图 1~4）。
// 此前右侧是一长条平铺：参数组、模板列表、结果表挤在一起，看着乱。
// 这里把面板里按 ParamSpec.group 生成的 QGroupBox 归位到四页签上；
// 所有控件仍留在 panel 的子树里，updateParamPanel 的 findChild 查找不受影响。
void ModuleEditorDialog::rebuildVmTabs()
{
    if (!m_paramHost)
        return;
    QWidget *panel = m_paramHost->widget();
    while (panel && qobject_cast<QScrollArea *>(panel))
        panel = qobject_cast<QScrollArea *>(panel)->widget();
    if (!panel || panel->findChild<QTabWidget *>(QStringLiteral("vmTabs"),
                                                 Qt::FindDirectChildrenOnly))
        return;

    // P0-2：基本/运行/结果显示三页签对**所有模块**生效；「特征模板」页仅模板匹配算子有。
    const bool isTmpl = qobject_cast<OpencvTemplateMatchNode *>(m_node) != nullptr;

    m_vmTabs = new QTabWidget(panel);
    m_vmTabs->setObjectName(QStringLiteral("vmTabs"));
    auto makePage = [&](QWidget **page, QVBoxLayout **lay) {
        *page = new QWidget();
        *lay = new QVBoxLayout(*page);
        // VM 子窗是紧凑排布：页边距 6、行距 4，避免大块空白把内容推得很散。
        (*lay)->setContentsMargins(6, 6, 6, 6);
        (*lay)->setSpacing(4);
    };
    QWidget *basicPage, *runPage, *resPage;
    QVBoxLayout *basicLay, *runLay, *resLay;
    makePage(&basicPage, &basicLay);
    makePage(&runPage, &runLay);
    makePage(&resPage, &resLay);

    QWidget *tmplPage = nullptr;
    QVBoxLayout *tmplLay = nullptr;
    if (isTmpl)
        makePage(&tmplPage, &tmplLay);

    // ① 参数分组框按标题归位（图像输入/ROI → 基本；模板配置 → 特征模板；其余 → 运行）
    QGroupBox *roiAutoBox = nullptr;   // 模板匹配：自动生成的 ROI 参数组（后面拆成 VM 控件）
    const QList<QGroupBox *> boxes =
        panel->findChildren<QGroupBox *>(QString(), Qt::FindDirectChildrenOnly);
    for (QGroupBox *box : boxes) {
        const QString t = box->title();
        if (t == QStringLiteral("图像输入") || t == QStringLiteral("ROI区域")
            || t.contains(QStringLiteral("基本"))) {
            if (t == QStringLiteral("ROI区域") && isTmpl)
                roiAutoBox = box;
            basicLay->addWidget(box);
        } else if ((t == QStringLiteral("模板配置") || t == QStringLiteral("特征模板")) && isTmpl) {
            // VM 的「特征模板」页只有模板列表/缩略图/编辑按钮，不放参数表单。
            // 这些模板参数在独立的「模板配置」窗里编辑，页面上不再堆一长条控件。
            box->setVisible(false);
        } else {
            runLay->addWidget(box);
        }
    }
    // 非分组式面板（部分节点直接平铺控件）：把 panel 直属控件整体归入「基本参数」。
    // 必须跳过 m_vmTabs 本身：它也是 panel 的直属子控件，若被塞进自己的子页布局，
    // 同一控件会被两套布局反复设置几何 → 布局激活死循环（实测直接卡住测试与界面）。
    for (QWidget *w : panel->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
        if (qobject_cast<QGroupBox *>(w) || w == m_vmTabs)
            continue;
        basicLay->addWidget(w);
    }
    // 旧「工具特性」页的启用开关并入基本参数：VM 模块窗没有单独的特性页，
    // 但"禁用此模块"是执行语义，不能因为改布局而丢掉。
    {
        auto *enabledCheck = new QCheckBox(QStringLiteral("启用此模块（禁用后执行时跳过）"), basicPage);
        enabledCheck->setObjectName(QStringLiteral("moduleEnabledCheck"));
        enabledCheck->setChecked(m_node->isEnabled());
        m_enabledCheck = enabledCheck;
        connect(enabledCheck, &QCheckBox::toggled, this,
                [this, enabledCheck](bool on) {
                    if (!m_node)
                        return;
                    if (!ensureWriteAllowed(QStringLiteral("启用/禁用模块"))) {
                        const QSignalBlocker blocker(enabledCheck);
                        enabledCheck->setChecked(m_node->isEnabled());
                        return;
                    }
                    if (m_node->isEnabled() == on)
                        return;
                    m_node->setEnabled(on);
                    m_paramsDirty = true;
                    scheduleAutoRecompute();
                });
        if (isTmpl) {
            // VM 模块窗没有这两项：禁用模块在画布上做，自动预览由底部「连续执行」承担。
            enabledCheck->setVisible(false);
        } else {
            basicLay->addWidget(enabledCheck);
        }
        // 「自动预览」与自动执行提示不是 VM 模块窗内容（连续执行按钮已承担该语义）。
        for (QCheckBox *cb : basicPage->findChildren<QCheckBox *>()) {
            if (cb->text().startsWith(QStringLiteral("自动预览")))
                cb->setVisible(false);
        }
        for (QLabel *lb : basicPage->findChildren<QLabel *>()) {
            if (lb->text().contains(QStringLiteral("参数修改后自动执行")))
                lb->setVisible(false);
        }
        if (isTmpl) {
            if (m_hintLabel)
                m_hintLabel->setVisible(false);   // 底部按钮行只留 VM 的三个按钮
            // VM 的参数组是"贴着内容"的：组框不吸收页面剩余高度，
            // 否则最后一个组会拉出一大块空白，整体看起来松散。
            for (QGroupBox *gb : basicPage->findChildren<QGroupBox *>())
                gb->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        }
    }
    basicLay->addStretch();
    // VM「运行参数」页 = 运行参数本身；不再额外插入旧框架的「参数订阅」表。
    runLay->addStretch();
    if (runLay->count() <= 1) {
        auto *emptyHint = new QLabel(QStringLiteral("该算子无独立运行参数。"));
        emptyHint->setStyleSheet(QStringLiteral("color:#888;"));
        runLay->insertWidget(0, emptyHint);
    }

    // ② 特征模板页：预览 + 列表 + 创建/编辑/删除（仅模板算子）
    if (isTmpl) {
        // VM「特征模板」页布局（帮助文档图 13）：顶部 创建 / 载入；中间模板列表；
        // 右侧缩略图 + 编辑模板 / 删除所有模板。这里用纵向等价排布，不改变操作顺序。
        auto *createRow = new QWidget();
        auto *createLay = new QHBoxLayout(createRow);
        createLay->setContentsMargins(0, 0, 0, 0);
        for (QPushButton *b : {m_tmplNewBtn, m_tmplLoadBtn, m_trainTmplBtn}) {
            if (b)
                createLay->addWidget(b);
        }
        createLay->addStretch();
        // 三个入口固定在页首：页面内容再长也不用滚动才能找到（VM 图 13 同款位置）。
        tmplLay->insertWidget(0, createRow);
        // VM 图 13：左侧模板列表，右侧缩略图 + 编辑模板/删除所有模板。
        auto *contentRow = new QWidget();
        auto *contentLay = new QHBoxLayout(contentRow);
        contentLay->setContentsMargins(0, 0, 0, 0);
        if (m_templateList)
            contentLay->addWidget(m_templateList, 1);
        auto *thumbCol = new QWidget();
        auto *thumbLay = new QVBoxLayout(thumbCol);
        thumbLay->setContentsMargins(0, 0, 0, 0);
        thumbCol->setMinimumWidth(150);
        if (m_templatePreview) {
            m_templatePreview->setMinimumSize(130, 130);
            thumbLay->addWidget(m_templatePreview);
        }
        for (QPushButton *b : {m_tmplEditBtn, m_tmplDelBtn}) {
            if (b)
                thumbLay->addWidget(b);
        }
        thumbLay->addStretch();
        contentLay->addWidget(thumbCol, 0, Qt::AlignTop);
        tmplLay->addWidget(contentRow, 1);
    }

    // ③ 结果显示页：结果表 + VM「结果判断/图像显示/文本显示」配置
    if (m_resultTable) {
        m_resultTable->setMaximumHeight(QWIDGETSIZE_MAX);
        m_resultTable->setMinimumHeight(120);
        resLay->addWidget(m_resultTable, 1);
    }
    buildResultDisplayPage(resLay);

    // ── 实装 4.4 工具通用框架：关于 / 输入参数 / 输出参数 / ROI配置 /
    //    参数面板 / 连线 / 工具特性（每个工具都有，模块专属页排在其后）──
    auto makeReadOnlyTable = [](const QStringList &headers) {
        auto *table = new QTableWidget(0, headers.size());
        table->setHorizontalHeaderLabels(headers);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->verticalHeader()->setVisible(false);
        table->horizontalHeader()->setStretchLastSection(true);
        table->setAlternatingRowColors(true);
        return table;
    };
    auto nodeTypeText = [](NodeBase::NodeType type) {
        switch (type) {
        case NodeBase::IMAGE_ACQUISITION: return QStringLiteral("图像采集");
        case NodeBase::IMAGE_PROCESSING: return QStringLiteral("图像处理");
        case NodeBase::SHAPE_ANALYSIS: return QStringLiteral("特征定位");
        case NodeBase::MEASUREMENT: return QStringLiteral("几何测量");
        case NodeBase::LOGIC: return QStringLiteral("逻辑控制");
        case NodeBase::OUTPUT: return QStringLiteral("结果输出");
        }
        return QStringLiteral("未知");
    };
    auto roiTypeText = [](RoiType type) {
        switch (type) {
        case RoiType::Rect: return QStringLiteral("矩形");
        case RoiType::Circle: return QStringLiteral("圆");
        case RoiType::Line: return QStringLiteral("线段");
        case RoiType::Polygon: return QStringLiteral("多边形");
        case RoiType::RotatedRect: return QStringLiteral("旋转矩形");
        case RoiType::Point: return QStringLiteral("点");
        default: return QStringLiteral("无");
        }
    };
    auto sectionLabel = [](const QString &text) {
        auto *label = new QLabel(QStringLiteral("<b>%1</b>").arg(text));
        label->setStyleSheet(QStringLiteral("color:#4E5054; margin-top:6px;"));
        return label;
    };

    const NodeRegistration *reg =
        NodeRegistry::instance().findById(m_node->property("vfpNodeTypeId").toString());

    // 关于
    auto *aboutPage = new QWidget();
    auto *aboutLay = new QVBoxLayout(aboutPage);
    aboutLay->setContentsMargins(10, 10, 10, 10);
    aboutLay->setSpacing(8);
    {
        auto *title = new QLabel(m_node->fullName());
        title->setStyleSheet(QStringLiteral("font-size:16px; font-weight:bold; color:#ffffff;"));
        aboutLay->addWidget(title);
        auto *meta = new QLabel(QStringLiteral("分组：%1　类型：%2　模块号：%3")
                                    .arg(reg ? reg->group : QStringLiteral("未知"),
                                         nodeTypeText(m_node->type()))
                                    .arg(m_node->moduleId()));
        meta->setStyleSheet(QStringLiteral("color:#9fb3c8;"));
        aboutLay->addWidget(meta);
        auto *desc = new QLabel(reg && !reg->description.isEmpty()
                                    ? reg->description
                                    : QStringLiteral("该算子暂无简介。"));
        desc->setWordWrap(true);
        desc->setStyleSheet(QStringLiteral("color:#d8dee9;"));
        aboutLay->addWidget(desc);
        auto *helpBtn = new QPushButton(QStringLiteral("查看帮助"));
        connect(helpBtn, &QPushButton::clicked, this, [this]() { emit helpRequested(m_node); });
        aboutLay->addWidget(helpBtn, 0, Qt::AlignLeft);
        aboutLay->addStretch();
    }

    // VM「基本参数 → 图像输入」：一行「输入源」，不再用端口表。
    {
        auto *inputGroup = new QGroupBox(QStringLiteral("图像输入"));
        auto *inputForm = new QFormLayout(inputGroup);
        inputForm->setVerticalSpacing(4);
        inputForm->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
        auto *sourceCombo = new QComboBox(inputGroup);
        sourceCombo->setObjectName(QStringLiteral("inputSourceCombo"));
        QStringList sources;
        for (Port *port : m_node->inputPorts()) {
            for (MyProject::Connection *conn : port->connections()) {
                if (conn && conn->getSourceNode())
                    sources << conn->getSourceNode()->fullName();
            }
        }
        sourceCombo->addItem(sources.isEmpty() ? QStringLiteral("未连接")
                                               : sources.join(QStringLiteral("、")));
        sourceCombo->setEnabled(false);   // 改来源请在主画布重新连线
        sourceCombo->setToolTip(QStringLiteral("当前输入图像来源；如需切换，请在流程画布上重新连线"));
        inputForm->addRow(QStringLiteral("输入源"), sourceCombo);
        basicLay->insertWidget(0, inputGroup);
    }

    // B2 单输入契约：逻辑输入槽的「订阅」选择（VM 基本参数页的输入源/掩膜图像订阅）。
    // 画布上不再有第 2 个输入点，多图/多值来源统一在这里选前序模块的输出。
    {
        const int realInputs = m_node->inputPorts().size();
        const int logicalInputs = m_node->logicalInputPortCount();
        if (logicalInputs > realInputs) {
            const bool tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node) != nullptr;
            auto *box = new QGroupBox(tmplNode ? QStringLiteral("ROI 区域订阅（掩膜图像 / 屏蔽区）")
                                               : QStringLiteral("输入订阅"));
            auto *boxLay = new QVBoxLayout(box);
            boxLay->setContentsMargins(6, 6, 6, 6);
            boxLay->setSpacing(4);
            const QMap<int, NodeBase::InputBinding> currentBindings = m_node->inputBindings();
            FlowScene *scene = m_node->flowSceneRef();
            for (int slot = realInputs; slot < logicalInputs; ++slot) {
                const QString slotName = m_node->inputSlotName(slot);
                if (slotName.isEmpty())
                    continue;
                auto *row = new QWidget(box);
                auto *rowLay = new QHBoxLayout(row);
                rowLay->setContentsMargins(0, 0, 0, 0);
                auto *label = new QLabel(slotName, row);
                label->setMinimumWidth(76);
                auto *combo = new QComboBox(row);
                combo->setObjectName(QStringLiteral("inputBindingCombo_%1").arg(slot));
                combo->addItem(QStringLiteral("未订阅"), QVariant());
                if (scene) {
                    for (NodeBase *src : scene->nodes()) {
                        if (!src || src == m_node)
                            continue;
                        const QList<Port *> outs = src->outputPorts();
                        for (int p = 0; p < outs.size(); ++p) {
                            combo->addItem(QStringLiteral("%1 [%2]").arg(src->fullName(), outs.at(p)->name()),
                                           QVariant::fromValue(QPair<int, int>(src->moduleId(), p)));
                        }
                    }
                }
                if (currentBindings.contains(slot)) {
                    const NodeBase::InputBinding b = currentBindings.value(slot);
                    for (int i = 1; i < combo->count(); ++i) {
                        const QPair<int, int> pair = combo->itemData(i).value<QPair<int, int>>();
                        if (pair.first == b.sourceModuleId && pair.second == b.sourcePort) {
                            combo->setCurrentIndex(i);
                            break;
                        }
                    }
                }
                connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                        [this, combo, slot, previousIndex = combo->currentIndex()](int index) mutable {
                            if (!m_node)
                                return;
                            if (!ensureWriteAllowed(QStringLiteral("修改输入订阅"))) {
                                const QSignalBlocker blocker(combo);
                                combo->setCurrentIndex(previousIndex);
                                return;
                            }
                            previousIndex = index;
                            if (index <= 0) {
                                m_node->clearInputBinding(slot);
                            } else {
                                const QPair<int, int> pair =
                                    combo->itemData(index).value<QPair<int, int>>();
                                m_node->setInputBinding(slot, pair.first, pair.second);
                            }
                            m_paramsDirty = true;
                            scheduleAutoRecompute();
                        });
                rowLay->addWidget(label);
                rowLay->addWidget(combo, 1);
                boxLay->addWidget(row);
            }
            basicLay->insertWidget(1, box);
        }
    }

    // 非模板算子的通用 ROI / 掩膜入口（VM 模块窗是纯页签窗，绘制落在主画布）：
    // 有几何 ROI 的算子出现「ROI区域」，可涂抹掩膜的算子出现「掩膜」。
    if (!isTmpl) {
        HalconNode *hn = halconNode();
        int insertAt = qMax(0, basicLay->count() - 1);   // 插在底部 stretch 之前
        if (hn && hn->geometryRoiType() != RoiType::None) {
            auto *roiBox = new QGroupBox(QStringLiteral("ROI区域"), panel);
            auto *roiForm = new QFormLayout(roiBox);
            roiForm->setVerticalSpacing(4);
            roiForm->setHorizontalSpacing(6);
            roiForm->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
            roiForm->addRow(QStringLiteral("形状"),
                            new QLabel(roiTypeText(hn->geometryRoiType()), roiBox));
            auto *row = new QWidget(roiBox);
            auto *lay = new QHBoxLayout(row);
            lay->setContentsMargins(0, 0, 0, 0);
            lay->setSpacing(4);
            auto *drawBtn = new QPushButton(QStringLiteral("绘制"), row);
            drawBtn->setObjectName(QStringLiteral("genericRoiDrawButton"));
            drawBtn->setToolTip(QStringLiteral("在主画布上绘制本算子的几何 ROI（右键取消）"));
            auto *clearBtn = new QPushButton(QStringLiteral("清除"), row);
            clearBtn->setObjectName(QStringLiteral("genericRoiClearButton"));
            clearBtn->setToolTip(QStringLiteral("清除本算子的几何 ROI"));
            connect(drawBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onDrawGeometry);
            connect(clearBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onClearGeometry);
            lay->addWidget(drawBtn);
            lay->addWidget(clearBtn);
            lay->addStretch();
            roiForm->addRow(row);
            basicLay->insertWidget(insertAt++, roiBox);
        }
        if (hn && hn->supportsMaskEdit()) {
            auto *maskBox = new QGroupBox(QStringLiteral("掩膜"), panel);
            auto *maskForm = new QFormLayout(maskBox);
            maskForm->setVerticalSpacing(4);
            maskForm->setHorizontalSpacing(6);
            maskForm->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
            auto *row = new QWidget(maskBox);
            auto *lay = new QHBoxLayout(row);
            lay->setContentsMargins(0, 0, 0, 0);
            lay->setSpacing(4);
            auto *editBtn = new QPushButton(QStringLiteral("编辑掩膜"), row);
            editBtn->setObjectName(QStringLiteral("genericMaskEditButton"));
            editBtn->setToolTip(QStringLiteral("在主画布上涂抹掩膜（左键保留、右键擦除）"));
            auto *clearBtn = new QPushButton(QStringLiteral("清除掩膜"), row);
            clearBtn->setObjectName(QStringLiteral("genericMaskClearButton"));
            connect(editBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onEditMask);
            connect(clearBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onClearMask);
            lay->addWidget(editBtn);
            lay->addWidget(clearBtn);
            lay->addStretch();
            maskForm->addRow(row);
            basicLay->insertWidget(insertAt++, maskBox);
        }
    }

    // VM「基本参数 → ROI区域」：把自动面板里的数字下拉换成 VM 的开关/单选圆钮。
    // 搜索区域（检测区域）仍沿用自动面板的字段，只是标题改成 VM 的叫法。
    if (isTmpl && roiAutoBox) {
        QFormLayout *form = qobject_cast<QFormLayout *>(roiAutoBox->layout());
        QMap<QString, int> searchRows;
        if (form) {
            for (int row = 0; row < form->rowCount(); ++row) {
                QLayoutItem *labelItem = form->itemAt(row, QFormLayout::LabelRole);
                QLabel *label = labelItem ? qobject_cast<QLabel *>(labelItem->widget()) : nullptr;
                if (!label)
                    continue;
                const QString text = label->text();
                if (text.startsWith(QStringLiteral("搜索区域")))
                    searchRows.insert(text, row);
                // 只折叠旧「输出掩膜（把最终搜索区域…）」行；检测区域自己的
                // 「输出掩膜（把此区域作为算子掩膜输入）」要保留（VM 截图同款）。
                if (text.contains(QStringLiteral("最终搜索区域"))
                    || text == QStringLiteral("ROI区域类型") || text == QStringLiteral("ROI创建")
                    || text.startsWith(QStringLiteral("继承方式"))
                    || text == QStringLiteral("屏蔽区创建")
                    || text == QStringLiteral("位置修正方式")) {
                    // 只 hide() 的话 QFormLayout 仍保留整行空位（组框会拖出一截空白）；
                    // setRowVisible 才是真正折叠该行（Qt 6.4+）。
                    label->hide();
                    if (QLayoutItem *field = form->itemAt(row, QFormLayout::FieldRole)) {
                        if (QWidget *w = field->widget())
                            w->hide();
                    }
                    form->setRowVisible(row, false);
                }
            }

            // VM 的每个检测区域输入框右侧都有一个「图像取点」按钮：单击后在主画布点一下，
            // 把该字段写成点击位置/两点距离（宽度、高度按当前左列/上行算）。
            auto addSearchPick = [&](const QString &labelText, int field, const QString &tip) {
                const int row = searchRows.value(labelText, -1);
                if (row < 0)
                    return;
                QLayoutItem *item = form->itemAt(row, QFormLayout::FieldRole);
                QWidget *editor = item ? item->widget() : nullptr;
                if (!editor)
                    return;
                // VM 的搜索区域数值框比通用参数框更宽（现场要在图上核对坐标，太窄看不清）
                if (auto *spin = qobject_cast<QSpinBox *>(editor))
                    spin->setMinimumWidth(160);
                auto *wrap = new QWidget(roiAutoBox);
                auto *lay = new QHBoxLayout(wrap);
                lay->setContentsMargins(0, 0, 0, 0);
                lay->setSpacing(2);
                lay->addWidget(editor);          // 原输入框移入包裹层（objectName 不变，回填仍可查找）
                auto *pick = new QToolButton(wrap);
                pick->setObjectName(QStringLiteral("searchPick%1").arg(field));
                pick->setIcon(searchPickIcon());
                pick->setIconSize(QSize(14, 14));
                pick->setFixedSize(18, 22);
                pick->setStyleSheet(QStringLiteral(
                    "QToolButton { background:#4A4A4A; border:1px solid #3A3A3A;"
                    " border-radius:2px; }"
                    "QToolButton:hover { background:#E76900; border-color:#E76900; }"));
                pick->setToolTip(tip);
                lay->addWidget(pick);
                form->setWidget(row, QFormLayout::FieldRole, wrap);
                connect(pick, &QToolButton::clicked, this,
                        [this, field]() { emit coordinatePickRequested(m_node, field); });
            };
            addSearchPick(QStringLiteral("搜索区域左列"), 0,
                          QStringLiteral("在图像上单击：把「左列」设为点击处 X"));
            addSearchPick(QStringLiteral("搜索区域上行"), 1,
                          QStringLiteral("在图像上单击：把「上行」设为点击处 Y"));
            addSearchPick(QStringLiteral("搜索区域宽度"), 2,
                          QStringLiteral("在图像上单击：宽度 = 点击处 X − 左列"));
            addSearchPick(QStringLiteral("搜索区域高度"), 3,
                          QStringLiteral("在图像上单击：高度 = 点击处 Y − 上行"));
        }
        roiAutoBox->setTitle(QStringLiteral("检测区域"));

        auto *roiBox = new QGroupBox(QStringLiteral("ROI区域"), basicPage);
        auto *roiForm = new QFormLayout(roiBox);
        roiForm->setVerticalSpacing(4);
        roiForm->setHorizontalSpacing(6);
        roiForm->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
        auto write = [this](const QString &key, const QVariant &value,
                            const std::function<void()> &rollback = {}) {
            if (!m_node || !ensureWriteAllowed(QStringLiteral("修改区域参数"))) {
                if (rollback)
                    rollback();
                return;
            }
            m_node->setParam(key, value);
            m_paramsDirty = true;
            scheduleAutoRecompute();
        };

        // 输出掩膜（VM 开关）
        auto *maskSwitch = new QCheckBox(roiBox);
        maskSwitch->setObjectName(QStringLiteral("outputMaskSwitch"));
        maskSwitch->setChecked(m_node->getParam(QStringLiteral("outputMask")).toBool());
        maskSwitch->setStyleSheet(QStringLiteral(
            "QCheckBox::indicator { width:34px; height:18px; border-radius:9px; background:#C9C9C9; }"
            "QCheckBox::indicator:checked { background:#E76900; }"));
        roiForm->addRow(QStringLiteral("输出掩膜"), maskSwitch);
        connect(maskSwitch, &QCheckBox::toggled, this,
                [this, write, maskSwitch](bool on) {
                    write(QStringLiteral("outputMask"), on, [this, maskSwitch]() {
                        if (!m_node)
                            return;
                        const QSignalBlocker blocker(maskSwitch);
                        maskSwitch->setChecked(
                            m_node->getParam(QStringLiteral("outputMask")).toBool());
                    });
                });

        // ROI区域类型（VM 单选）
        auto *typeShape = new QRadioButton(QStringLiteral("图形类型"), roiBox);
        typeShape->setObjectName(QStringLiteral("roiTypeShapeRadio"));
        auto *typeImage = new QRadioButton(QStringLiteral("图像类型"), roiBox);
        typeImage->setObjectName(QStringLiteral("roiTypeImageRadio"));
        const int roiType = m_node->getParam(QStringLiteral("roiType")).toInt();
        (roiType == 1 ? typeImage : typeShape)->setChecked(true);
        auto *typeRow = new QWidget(roiBox);
        auto *typeLay = new QHBoxLayout(typeRow);
        typeLay->setContentsMargins(0, 0, 0, 0);
        typeLay->addWidget(typeShape);
        typeLay->addWidget(typeImage);
        typeLay->addStretch();
        roiForm->addRow(QStringLiteral("ROI区域类型"), typeRow);
        auto restoreRoiType = [this, typeShape, typeImage]() {
            if (!m_node)
                return;
            const int type = m_node->getParam(QStringLiteral("roiType")).toInt();
            const QSignalBlocker blockerShape(typeShape);
            const QSignalBlocker blockerImage(typeImage);
            (type == 1 ? typeImage : typeShape)->setChecked(true);
        };
        connect(typeShape, &QRadioButton::toggled, this, [write, restoreRoiType](bool on) {
            if (on)
                write(QStringLiteral("roiType"), 0, restoreRoiType);
        });
        connect(typeImage, &QRadioButton::toggled, this, [write, restoreRoiType](bool on) {
            if (on)
                write(QStringLiteral("roiType"), 1, restoreRoiType);
        });

        // ROI创建（VM 单选）
        auto *srcDraw = new QRadioButton(QStringLiteral("绘制"), roiBox);
        srcDraw->setObjectName(QStringLiteral("roiCreateDrawRadio"));
        auto *srcInherit = new QRadioButton(QStringLiteral("继承"), roiBox);
        srcInherit->setObjectName(QStringLiteral("roiCreateInheritRadio"));
        const int roiSource = m_node->getParam(QStringLiteral("roiSource")).toInt();
        (roiSource == 1 ? srcInherit : srcDraw)->setChecked(true);
        auto *srcRow = new QWidget(roiBox);
        auto *srcLay = new QHBoxLayout(srcRow);
        srcLay->setContentsMargins(0, 0, 0, 0);
        srcLay->addWidget(srcDraw);
        srcLay->addWidget(srcInherit);
        srcLay->addStretch();
        roiForm->addRow(QStringLiteral("ROI创建"), srcRow);
        connect(srcDraw, &QRadioButton::toggled, this, [write](bool on) {
            if (on)
                write(QStringLiteral("roiSource"), 0);
        });
        connect(srcInherit, &QRadioButton::toggled, this, [write](bool on) {
            if (on)
                write(QStringLiteral("roiSource"), 1);
        });

        // 继承方式（VM：ROI创建=继承 时的「按区域 / 按参数」）。
        auto *inheritRegion = new QRadioButton(QStringLiteral("按区域"), roiBox);
        inheritRegion->setObjectName(QStringLiteral("roiInheritRegionRadio"));
        auto *inheritParam = new QRadioButton(QStringLiteral("按参数"), roiBox);
        inheritParam->setObjectName(QStringLiteral("roiInheritParamRadio"));
        const int inheritMode = m_node->getParam(QStringLiteral("roiInheritMode")).toInt();
        (inheritMode == 1 ? inheritParam : inheritRegion)->setChecked(true);
        inheritRegion->setToolTip(QStringLiteral("订阅前序命中框/区域作为搜索区域"));
        inheritParam->setToolTip(QStringLiteral(
            "用继承中心 X/Y、宽/高、角度参数；可在「参数订阅」表逐项订阅上游结果"));
        auto *inheritRow = new QWidget(roiBox);
        auto *inheritLay = new QHBoxLayout(inheritRow);
        inheritLay->setContentsMargins(0, 0, 0, 0);
        inheritLay->addWidget(inheritRegion);
        inheritLay->addWidget(inheritParam);
        inheritLay->addStretch();
        roiForm->addRow(QStringLiteral("继承方式"), inheritRow);
        inheritRow->setVisible(roiSource == 1);
        connect(srcDraw, &QRadioButton::toggled, inheritRow,
                [inheritRow](bool on) { if (on) inheritRow->setVisible(false); });
        connect(srcInherit, &QRadioButton::toggled, inheritRow,
                [inheritRow](bool on) { if (on) inheritRow->setVisible(true); });
        connect(inheritRegion, &QRadioButton::toggled, this, [write](bool on) {
            if (on)
                write(QStringLiteral("roiInheritMode"), 0);
        });
        connect(inheritParam, &QRadioButton::toggled, this, [write](bool on) {
            if (on)
                write(QStringLiteral("roiInheritMode"), 1);
        });

        // 形状：VM 的 ROISelecter 是「旋转矩形 / 矩形」选择；「绘制」画的是训练用的 ROI 区域
        // （模板框）。检测区域的绘制入口在下面「检测区域」组内，两者语义不同，不能混用。
        auto *shapeRow = new QWidget(roiBox);
        auto *shapeLay = new QHBoxLayout(shapeRow);
        shapeLay->setContentsMargins(0, 0, 0, 0);
        shapeLay->setSpacing(4);
        auto *shapeCombo = new QComboBox(shapeRow);
        shapeCombo->setObjectName(QStringLiteral("roiShapeCombo"));
        shapeCombo->addItems({QStringLiteral("旋转矩形"), QStringLiteral("矩形")});
        connect(shapeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int index) { m_roiShapeRotated = (index == 0); });
        auto *drawRoiBtn = new QPushButton(QStringLiteral("绘制"), shapeRow);
        drawRoiBtn->setObjectName(QStringLiteral("templateRoiDrawButton"));
        drawRoiBtn->setToolTip(QStringLiteral("在主画布图像上框定 ROI 区域（模板框），框完点「训练模板」"));
        auto *clearRoiBtn = new QPushButton(QStringLiteral("清除"), shapeRow);
        clearRoiBtn->setToolTip(QStringLiteral("清除 ROI 区域（模板框）"));
        shapeLay->addWidget(shapeCombo);
        shapeLay->addWidget(drawRoiBtn);
        shapeLay->addWidget(clearRoiBtn);
        shapeLay->addStretch();
        connect(drawRoiBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onDrawTemplateRoi);
        connect(clearRoiBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onClearGeometry);
        roiForm->addRow(QStringLiteral("形状"), shapeRow);

        // VM 里「ROI创建 = 绘制」就是进入画布的绘制态：这里同样直接发起 ROI 拾取，
        // 已选中「绘制」时再点一次没有信号，用户可点形状行的「绘制」重画。
        connect(srcDraw, &QRadioButton::toggled, this, [this](bool on) {
            if (on)
                onDrawTemplateRoi();
        });

        // 检测区域（搜索区域）的绘制入口：VM 里这组是纯数值/取点，没有独立绘制按钮；
        // 我们补一行紧凑按钮，保证没有内部画布的模块窗也能在画布上框出搜索区域。
        {
            auto *searchRow = new QWidget(roiBox);
            auto *searchLay = new QHBoxLayout(searchRow);
            searchLay->setContentsMargins(0, 0, 0, 0);
            searchLay->setSpacing(4);
            auto *drawSearchBtn = new QPushButton(QStringLiteral("框选"), searchRow);
            drawSearchBtn->setToolTip(QStringLiteral("在主画布上框定检测区域（右键取消）"));
            auto *drawPolyBtn = new QPushButton(QStringLiteral("多边形"), searchRow);
            drawPolyBtn->setToolTip(QStringLiteral("在主画布上逐点绘制检测区域（双击完成）"));
            connect(drawSearchBtn, &QPushButton::clicked, this,
                    &ModuleEditorDialog::onDrawSearchRegion);
            connect(drawPolyBtn, &QPushButton::clicked, this,
                    &ModuleEditorDialog::onDrawSearchPolygon);
            searchLay->addWidget(drawSearchBtn);
            searchLay->addWidget(drawPolyBtn);
            searchLay->addStretch();
            if (auto *form = qobject_cast<QFormLayout *>(roiAutoBox->layout()))
                form->addRow(QStringLiteral("检测区域绘制"), searchRow);
        }

        // VM「屏蔽区创建」：ROI 级运行期掩膜（与模板掩膜 TemplateEntry.excludes 不同）。
        //   绘制 = 主画布上画多边形写入 maskRegionPolygon（可画多块，';' 分隔）；
        //   继承 = 订阅逻辑槽「屏蔽区」，运行期把上游 Region/掩膜图当屏蔽区。
        auto *maskDraw = new QRadioButton(QStringLiteral("绘制"), roiBox);
        maskDraw->setObjectName(QStringLiteral("maskDrawRadio"));
        auto *maskInherit = new QRadioButton(QStringLiteral("继承"), roiBox);
        maskInherit->setObjectName(QStringLiteral("maskInheritRadio"));
        const int maskSource = m_node->getParam(QStringLiteral("maskSource")).toInt();
        (maskSource == 1 ? maskInherit : maskDraw)->setChecked(true);
        maskDraw->setToolTip(QStringLiteral("在主画布上逐点绘制屏蔽区（双击完成；可画多块）"));
        maskInherit->setToolTip(QStringLiteral("订阅前序模块的屏蔽区 Region / 掩膜图"));
        auto *maskRow = new QWidget(roiBox);
        auto *maskLay = new QHBoxLayout(maskRow);
        maskLay->setContentsMargins(0, 0, 0, 0);
        maskLay->addWidget(maskDraw);
        maskLay->addWidget(maskInherit);
        maskLay->addStretch();
        roiForm->addRow(QStringLiteral("屏蔽区创建"), maskRow);
        auto restoreMaskSource = [this, maskDraw, maskInherit]() {
            if (!m_node)
                return;
            const int source = m_node->getParam(QStringLiteral("maskSource")).toInt();
            const QSignalBlocker blockerDraw(maskDraw);
            const QSignalBlocker blockerInherit(maskInherit);
            (source == 1 ? maskInherit : maskDraw)->setChecked(true);
        };
        connect(maskDraw, &QRadioButton::toggled, this, [write, restoreMaskSource](bool on) {
            if (on)
                write(QStringLiteral("maskSource"), 0, restoreMaskSource);
        });
        connect(maskInherit, &QRadioButton::toggled, this, [write, restoreMaskSource](bool on) {
            if (on)
                write(QStringLiteral("maskSource"), 1, restoreMaskSource);
        });

        auto *maskBtnRow = new QWidget(roiBox);
        auto *maskBtnLay = new QHBoxLayout(maskBtnRow);
        maskBtnLay->setContentsMargins(0, 0, 0, 0);
        maskBtnLay->setSpacing(4);
        auto *drawMaskBtn = new QPushButton(QStringLiteral("绘制"), maskBtnRow);
        drawMaskBtn->setObjectName(QStringLiteral("maskRegionDrawButton"));
        drawMaskBtn->setToolTip(QStringLiteral("在主画布上逐点绘制屏蔽区（双击完成，可画多块）"));
        auto *clearMaskBtn = new QPushButton(QStringLiteral("清除"), maskBtnRow);
        clearMaskBtn->setObjectName(QStringLiteral("maskRegionClearButton"));
        clearMaskBtn->setToolTip(QStringLiteral("清除全部屏蔽区多边形"));
        maskBtnLay->addWidget(drawMaskBtn);
        maskBtnLay->addWidget(clearMaskBtn);
        maskBtnLay->addStretch();
        roiForm->addRow(QStringLiteral("屏蔽区"), maskBtnRow);
        connect(drawMaskBtn, &QPushButton::clicked, this, [this]() {
            if (m_node && ensureWriteAllowed(QStringLiteral("绘制屏蔽区")))
                emit maskRegionPickRequested(m_node);
        });
        connect(clearMaskBtn, &QPushButton::clicked, this, [write]() {
            write(QStringLiteral("maskRegionPolygon"), QString());
        });

        // 模板掩膜（TemplateEntry.excludes）：属于模板特征提取层，与上面的 ROI 屏蔽区不同。
        auto *excludeBtn = new QToolButton(roiBox);
        excludeBtn->setText(QStringLiteral("模板掩膜"));
        excludeBtn->setToolTip(QStringLiteral("编辑当前模板的掩膜（挖掉的区域不参与模板特征提取）"));
        roiForm->addRow(QStringLiteral("模板掩膜"), excludeBtn);
        connect(excludeBtn, &QToolButton::clicked, this, &ModuleEditorDialog::onEditTemplateMask);

        // VM「位置修正」：基准点 = 模板 ROI 中心/角度；运行点来自 Fixture（按信息）
        // 或 positionRunX/Y/Angle/ScaleX/Y（按点可订阅、按坐标手填）；只作用于绘制的检测区域。
        auto *fixCombo = new QComboBox(roiBox);
        fixCombo->setObjectName(QStringLiteral("positionCorrectCombo"));
        fixCombo->addItems({QStringLiteral("不启用"), QStringLiteral("按信息"),
                            QStringLiteral("按点"), QStringLiteral("按坐标")});
        fixCombo->setCurrentIndex(qBound(0, m_node->getParam(QStringLiteral("positionCorrectMode")).toInt(), 3));
        fixCombo->setToolTip(QStringLiteral(
            "按信息=订阅 Fixture 位姿；按点=订阅运行点参数；"
            "按坐标=手填；基准点取模板 ROI 中心/角度"));
        roiForm->addRow(QStringLiteral("位置修正"), fixCombo);
        auto restoreFixMode = [this, fixCombo]() {
            if (!m_node)
                return;
            const QSignalBlocker blocker(fixCombo);
            fixCombo->setCurrentIndex(qBound(
                0, m_node->getParam(QStringLiteral("positionCorrectMode")).toInt(), 3));
        };
        connect(fixCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [write, restoreFixMode](int index) {
                    write(QStringLiteral("positionCorrectMode"), index, restoreFixMode);
                });

        const int insertAt = basicLay->indexOf(roiAutoBox);
        basicLay->insertWidget(insertAt >= 0 ? insertAt : 0, roiBox);
        // VM 基本参数顺序：图像输入 → ROI掩膜图像（订阅）→ ROI区域 → 检测区域。
        // 订阅组在构造时已插到「图像输入」后的第 2 位，这里不再搬动。
    }

    // 输出参数
    auto *outputPage = new QWidget();
    auto *outputLay = new QVBoxLayout(outputPage);
    outputLay->setContentsMargins(10, 10, 10, 10);
    outputLay->setSpacing(8);
    {
        outputLay->addWidget(sectionLabel(QStringLiteral("输出端口与最近结果")));
        auto *outputTable = makeReadOnlyTable(
            {QStringLiteral("输出端口"), QStringLiteral("最近输出")});
        const QList<Port *> outputs = m_node->outputPorts();
        for (int i = 0; i < outputs.size(); ++i) {
            auto data = m_node->getOutputData(i);
            const int row = outputTable->rowCount();
            outputTable->insertRow(row);
            outputTable->setItem(row, 0, new QTableWidgetItem(outputs.at(i)->name()));
            outputTable->setItem(row, 1, new QTableWidgetItem(
                                           data ? QStringLiteral("有数据")
                                                : QStringLiteral("无数据（尚未执行）")));
        }
        if (outputs.isEmpty()) {
            outputTable->insertRow(0);
            outputTable->setItem(0, 0, new QTableWidgetItem(QStringLiteral("无输出端口")));
        }
        outputLay->addWidget(outputTable, 1);
        auto *note = new QLabel(QStringLiteral("运行后的详细数值见「结果显示」页或主界面结果区。"));
        note->setStyleSheet(QStringLiteral("color:#8f9aa8;"));
        note->setWordWrap(true);
        outputLay->addWidget(note);
    }

    // ROI 配置
    auto *roiPage = new QWidget();
    auto *roiLay = new QVBoxLayout(roiPage);
    roiLay->setContentsMargins(10, 10, 10, 10);
    roiLay->setSpacing(8);
    {
        HalconNode *halcon = halconNode();
        if (halcon) {
            roiLay->addWidget(sectionLabel(QStringLiteral("当前 ROI")));
            const RoiShape shape = halcon->geometryRoi();
            const QString info = QStringLiteral("类型：%1　P1=(%2, %3)　P2=(%4, %5)　点数：%6")
                                     .arg(roiTypeText(halcon->geometryRoiType()))
                                     .arg(shape.p1.x(), 0, 'f', 1)
                                     .arg(shape.p1.y(), 0, 'f', 1)
                                     .arg(shape.p2.x(), 0, 'f', 1)
                                     .arg(shape.p2.y(), 0, 'f', 1)
                                     .arg(shape.points.size());
            auto *infoLabel = new QLabel(info);
            infoLabel->setWordWrap(true);
            infoLabel->setStyleSheet(QStringLiteral("color:#d8dee9;"));
            roiLay->addWidget(infoLabel);
        } else {
            auto *infoLabel = new QLabel(QStringLiteral("该算子没有几何 ROI，使用参数面板中的坐标参数。"));
            infoLabel->setWordWrap(true);
            infoLabel->setStyleSheet(QStringLiteral("color:#8f9aa8;"));
            roiLay->addWidget(infoLabel);
        }

        auto *btnRow = new QHBoxLayout();
        if (halcon && halcon->geometryRoiType() != RoiType::None) {
            auto *drawBtn = new QPushButton(QStringLiteral("在图上绘制"));
            auto *clearBtn = new QPushButton(QStringLiteral("清除几何"));
            connect(drawBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onDrawGeometry);
            connect(clearBtn, &QPushButton::clicked, this, &ModuleEditorDialog::onClearGeometry);
            btnRow->addWidget(drawBtn);
            btnRow->addWidget(clearBtn);
        }
        if (isTmpl) {
            auto *searchBtn = new QPushButton(QStringLiteral("绘制搜索区域"));
            auto *polyBtn = new QPushButton(QStringLiteral("绘制多边形区域"));
            connect(searchBtn, &QPushButton::clicked, this,
                    &ModuleEditorDialog::onDrawSearchRegion);
            connect(polyBtn, &QPushButton::clicked, this,
                    &ModuleEditorDialog::onDrawSearchPolygon);
            btnRow->addWidget(searchBtn);
            btnRow->addWidget(polyBtn);
        }
        btnRow->addStretch();
        roiLay->addLayout(btnRow);

        auto *note = new QLabel(
            QStringLiteral("画完后可拖中心移动、拖角点缩放、拖蓝点旋转；运行中修改在下一轮执行生效。"));
        note->setWordWrap(true);
        note->setStyleSheet(QStringLiteral("color:#8f9aa8;"));
        roiLay->addWidget(note);
        roiLay->addStretch();
    }

    // 连线
    auto *connPage = new QWidget();
    auto *connLay = new QVBoxLayout(connPage);
    connLay->setContentsMargins(10, 10, 10, 10);
    connLay->setSpacing(8);
    {
        connLay->addWidget(sectionLabel(QStringLiteral("上游 / 下游连线")));
        auto *connTable = makeReadOnlyTable({QStringLiteral("方向"), QStringLiteral("本端端口"),
                                             QStringLiteral("对端模块"), QStringLiteral("对端端口")});
        auto addRow = [connTable](const QString &dir, const QString &port,
                                  const QString &nodeName, const QString &otherPort) {
            const int row = connTable->rowCount();
            connTable->insertRow(row);
            connTable->setItem(row, 0, new QTableWidgetItem(dir));
            connTable->setItem(row, 1, new QTableWidgetItem(port));
            connTable->setItem(row, 2, new QTableWidgetItem(nodeName));
            connTable->setItem(row, 3, new QTableWidgetItem(otherPort));
        };
        for (Port *port : m_node->inputPorts()) {
            for (MyProject::Connection *conn : port->connections()) {
                if (!conn || !conn->getSourceNode())
                    continue;
                addRow(QStringLiteral("输入"), port->name(),
                       conn->getSourceNode()->fullName(),
                       conn->sourcePort() ? conn->sourcePort()->name() : QString());
            }
        }
        for (Port *port : m_node->outputPorts()) {
            for (MyProject::Connection *conn : port->connections()) {
                if (!conn || !conn->getDestinationNode())
                    continue;
                addRow(QStringLiteral("输出"), port->name(),
                       conn->getDestinationNode()->fullName(),
                       conn->targetPort() ? conn->targetPort()->name() : QString());
            }
        }
        if (connTable->rowCount() == 0) {
            connTable->insertRow(0);
            connTable->setItem(0, 0, new QTableWidgetItem(QStringLiteral("暂无连线")));
        }
        connLay->addWidget(connTable, 1);
    }

    // 工具特性
    auto *traitPage = new QWidget();
    auto *traitLay = new QVBoxLayout(traitPage);
    traitLay->setContentsMargins(10, 10, 10, 10);
    traitLay->setSpacing(8);
    {
        traitLay->addWidget(sectionLabel(QStringLiteral("执行特性")));
        auto *info = new QLabel(
            QStringLiteral("节点类型：%1\n模块号：%2\n输出聚合：%3\n缓存复用：%4\n自动预览：%5")
                .arg(nodeTypeText(m_node->type()))
                .arg(m_node->moduleId())
                .arg(m_node->aggregatesOutputPorts() ? QStringLiteral("是") : QStringLiteral("否"))
                .arg(m_node->reusesCachedOutput() ? QStringLiteral("是（确定性输出）")
                                                 : QStringLiteral("否"))
                .arg(m_autoRecomputeCheck && m_autoRecomputeCheck->isChecked()
                         ? QStringLiteral("开启（顶部工具栏切换）")
                         : QStringLiteral("关闭（顶部工具栏切换）")));
        info->setWordWrap(true);
        info->setStyleSheet(QStringLiteral("color:#d8dee9;"));
        traitLay->addWidget(info);
        auto *enabledCheck = new QCheckBox(QStringLiteral("启用此模块（禁用后执行时跳过）"));
        enabledCheck->setChecked(m_node->isEnabled());
        connect(enabledCheck, &QCheckBox::toggled, this,
                [this](bool on) {
                    if (m_node)
                        m_node->setEnabled(on);
                });
        traitLay->addWidget(enabledCheck);
        traitLay->addStretch();
    }

    // VM 4.4 模块窗只有这四页（帮助文档「轮廓匹配」：基本参数 / 特征模板 / 运行参数 / 结果显示）。
    // 关于/输入参数/输出参数/ROI配置/参数面板/连线/工具特性是旧框架，已移除；
    // 其中仍需保留的内容（输入源、ROI 绘制入口、启用开关）并入「基本参数」。
    m_vmTabs->addTab(basicPage, QStringLiteral("基本参数"));
    if (isTmpl)
        m_vmTabs->addTab(tmplPage, QStringLiteral("特征模板"));
    m_vmTabs->addTab(runPage, QStringLiteral("运行参数"));
    m_vmTabs->addTab(resPage, QStringLiteral("结果显示"));

    // 未挂到页签的旧页面没有父控件，不显式释放会随着每次打开工具窗泄漏。
    delete aboutPage;
    delete outputPage;
    delete roiPage;
    delete connPage;
    delete traitPage;

    // ④ panel 布局清空后放页签（GroupBox 已被 addWidget 移走，剩下的是 stretch/空项）
    QLayout *lay = panel->layout();
    if (lay) {
        while (QLayoutItem *it = lay->takeAt(0))
            delete it;
        lay->addWidget(m_vmTabs);
    }
}

void ModuleEditorDialog::buildParamSubscriptionGroup(QVBoxLayout *runLay)
{
    HalconNode *hn = halconNode();
    if (!runLay || !hn || hn->paramSpecs().isEmpty())
        return;

    auto *box = new QGroupBox(QStringLiteral("参数订阅（自定义 / 订阅）"));
    auto *lay = new QVBoxLayout(box);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(6);

    auto *hint = new QLabel(
        QStringLiteral("「订阅」表示该参数在每轮执行前由外部变量覆盖；"
                       "支持 {global.变量名} 与 {模块号.参数名}。留空则保持自定义值。"));
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color:#8f9aa8; font-size:12px;"));
    lay->addWidget(hint);

    const QString subPrefix = QStringLiteral("__sub__");
    m_paramSubscriptionTable = new QTableWidget(0, 4, box);
    m_paramSubscriptionTable->setObjectName(QStringLiteral("paramSubscriptionTable"));
    m_paramSubscriptionTable->setHorizontalHeaderLabels(
        {QStringLiteral("参数"), QStringLiteral("当前值"),
         QStringLiteral("来源"), QStringLiteral("订阅表达式")});
    m_paramSubscriptionTable->horizontalHeader()->setStretchLastSection(true);
    m_paramSubscriptionTable->verticalHeader()->setVisible(false);
    m_paramSubscriptionTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_paramSubscriptionTable->setEditTriggers(QAbstractItemView::NoEditTriggers);

    int row = 0;
    for (const ParamSpec &spec : hn->paramSpecs()) {
        if (spec.type != ParamType::Int && spec.type != ParamType::Double)
            continue;
        m_paramSubscriptionTable->insertRow(row);

        auto *nameItem = new QTableWidgetItem(spec.label.isEmpty() ? spec.name : spec.label);
        nameItem->setToolTip(QStringLiteral("%1（%2）").arg(spec.label, spec.name));
        nameItem->setData(Qt::UserRole, spec.name);
        m_paramSubscriptionTable->setItem(row, 0, nameItem);

        auto *valueItem = new QTableWidgetItem(m_node->getParam(spec.name).toString());
        m_paramSubscriptionTable->setItem(row, 1, valueItem);

        auto *sourceCombo = new QComboBox(m_paramSubscriptionTable);
        sourceCombo->addItem(QStringLiteral("自定义"));
        sourceCombo->addItem(QStringLiteral("订阅"));
        const QString expr = m_node->getParam(subPrefix + spec.name).toString();
        sourceCombo->setCurrentIndex(expr.isEmpty() ? 0 : 1);
        m_paramSubscriptionTable->setCellWidget(row, 2, sourceCombo);

        auto *exprEdit = new QLineEdit(m_paramSubscriptionTable);
        exprEdit->setPlaceholderText(QStringLiteral("{global.变量名} 或 {模块号.参数名}"));
        exprEdit->setText(expr);
        exprEdit->setEnabled(!expr.isEmpty());
        m_paramSubscriptionTable->setCellWidget(row, 3, exprEdit);

        connect(sourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this, spec, exprEdit, subPrefix, sourceCombo,
                 previousIndex = sourceCombo->currentIndex()](int index) mutable {
                    const bool subscribe = index == 1;
                    if (!ensureWriteAllowed(QStringLiteral("修改参数订阅"))) {
                        const QSignalBlocker blocker(sourceCombo);
                        sourceCombo->setCurrentIndex(previousIndex);
                        return;
                    }
                    previousIndex = index;
                    exprEdit->setEnabled(subscribe);
                    if (!subscribe) {
                        m_paramHookBusy = true;
                        m_node->setParam(subPrefix + spec.name, QString());
                        m_paramHookBusy = false;
                        m_paramsDirty = true;
                        return;
                    }
                    exprEdit->setFocus();
                    const QString current = exprEdit->text().trimmed();
                    if (!current.isEmpty()) {
                        m_paramHookBusy = true;
                        m_node->setParam(subPrefix + spec.name, current);
                        m_paramHookBusy = false;
                    }
                    m_paramsDirty = true;
                });
        connect(exprEdit, &QLineEdit::editingFinished, this, [this, spec, exprEdit, subPrefix]() {
            if (!ensureWriteAllowed(QStringLiteral("修改参数订阅"))) {
                const QSignalBlocker blocker(exprEdit);
                exprEdit->setText(m_node ? m_node->getParam(subPrefix + spec.name).toString()
                                         : QString());
                return;
            }
            m_paramHookBusy = true;
            m_node->setParam(subPrefix + spec.name, exprEdit->text().trimmed());
            m_paramHookBusy = false;
            m_paramsDirty = true;
        });
        ++row;
    }

    m_paramSubscriptionTable->resizeColumnsToContents();
    m_paramSubscriptionTable->setMaximumHeight(180);
    lay->addWidget(m_paramSubscriptionTable);
    runLay->insertWidget(runLay->count(), box);
}

void ModuleEditorDialog::restoreParamDefaults()
{
    if (!ensureWriteAllowed(QStringLiteral("恢复默认值")))
        return;
    HalconNode *hn = halconNode();
    if (!hn)
        return;
    const int restored = hn->restoreDefaultParams();
    if (restored <= 0) {
        m_hintLabel->setText(QStringLiteral("该算子没有可恢复的默认参数。"));
        return;
    }
    // 回填面板显示值（不触发自动重算），并把本次改动标记为待提交
    m_paramHookBusy = true;
    QWidget *panel = m_paramHost ? m_paramHost->widget() : nullptr;
    while (panel && qobject_cast<QScrollArea *>(panel))
        panel = qobject_cast<QScrollArea *>(panel)->widget();
    if (panel)
        hn->updateParamPanel(panel);
    m_paramHookBusy = false;
    // 默认值会改变模板框/搜索区域/模板列表/结果判断等派生显示：与取消回滚同口径全部回填，
    // 否则画布还停在旧 ROI、结果表/条件表还显示改前值（用户以为默认值没生效）。
    echoGeometry();
    refreshTemplatePreview();
    refreshTemplateList();
    refreshResultTable();
    if (m_judgeTable)
        loadJudgeConditions();
    refreshJudgePageControls();
    refreshParamHooks();
    m_paramsDirty = true;
    m_hintLabel->setText(QStringLiteral("已恢复 %1 个参数为默认值；点「确定」提交。").arg(restored));
}

void ModuleEditorDialog::refreshParamHooks()
{
    installParamHooks(m_paramHost ? m_paramHost->widget() : nullptr);
}

void ModuleEditorDialog::buildResultDisplayPage(QVBoxLayout *resLay)
{
    if (!resLay || !m_node)
        return;

    // 写参数不触发自动重算（这些是显示配置，不是算法参数）
    auto writeParam = [this](const QString &key, const QVariant &value) {
        if (!m_node || !ensureWriteAllowed(QStringLiteral("修改结果显示配置"))) {
            refreshJudgePageControls();
            return;
        }
        m_paramHookBusy = true;
        // 显示配置不参与算法，走 setParam 跳过节点内的延迟预览
        if (auto *hn = qobject_cast<HalconNode *>(m_node))
            hn->setParam(key, value);
        else
            m_node->setParam(key, value);
        m_paramHookBusy = false;
        m_paramsDirty = true;
    };
    auto boolParam = [this](const QString &key, bool def) {
        return m_node->getAllParamNames().contains(key) ? m_node->getParam(key).toBool() : def;
    };
    auto intParam = [this](const QString &key, int def) {
        return m_node->getAllParamNames().contains(key) ? m_node->getParam(key).toInt() : def;
    };
    auto strParam = [this](const QString &key, const QString &def) {
        return m_node->getAllParamNames().contains(key) ? m_node->getParam(key).toString() : def;
    };
    auto doubleParam = [this](const QString &key, double def) {
        return m_node->getAllParamNames().contains(key) ? m_node->getParam(key).toDouble() : def;
    };

    // ① 结果判断（VM「结果显示」页）：全部/任一条件 + 条件表
    auto *judgeGroup = new QGroupBox(QStringLiteral("结果判断"));
    auto *judgeLay = new QVBoxLayout(judgeGroup);
    auto *modeRow = new QHBoxLayout();
    modeRow->addWidget(new QLabel(QStringLiteral("判断方式:")));
    m_judgeModeCombo = new QComboBox();
    m_judgeModeCombo->setObjectName(QStringLiteral("resultJudgeModeCombo"));
    m_judgeModeCombo->addItem(QStringLiteral("全部条件满足 (AND)"));
    m_judgeModeCombo->addItem(QStringLiteral("任一条件满足 (OR)"));
    m_judgeModeCombo->setCurrentIndex(intParam(QStringLiteral("resJudgeMode"), 0) == 1 ? 1 : 0);
    modeRow->addWidget(m_judgeModeCombo, 1);
    judgeLay->addLayout(modeRow);

    m_judgeTable = new QTableWidget(0, 3);
    m_judgeTable->setObjectName(QStringLiteral("resultJudgeTable"));
    m_judgeTable->setHorizontalHeaderLabels(
        {QStringLiteral("参数"), QStringLiteral("运算符"), QStringLiteral("值")});
    m_judgeTable->verticalHeader()->setVisible(false);
    m_judgeTable->horizontalHeader()->setStretchLastSection(true);
    m_judgeTable->setMinimumHeight(110);
    m_judgeTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    judgeLay->addWidget(m_judgeTable);

    auto *judgeBtnRow = new QHBoxLayout();
    auto *addCondBtn = new QPushButton(QStringLiteral("添加条件"));
    addCondBtn->setObjectName(QStringLiteral("judgeAddConditionButton"));
    auto *delCondBtn = new QPushButton(QStringLiteral("删除条件"));
    delCondBtn->setObjectName(QStringLiteral("judgeDeleteConditionButton"));
    judgeBtnRow->addWidget(addCondBtn);
    judgeBtnRow->addWidget(delCondBtn);
    judgeBtnRow->addStretch();
    judgeLay->addLayout(judgeBtnRow);
    resLay->addWidget(judgeGroup);

    connect(m_judgeModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, writeParam](int index) {
                writeParam(QStringLiteral("resJudgeMode"), index);
            });
    connect(addCondBtn, &QPushButton::clicked, this, [this]() {
        if (!m_judgeTable || !ensureWriteAllowed(QStringLiteral("修改结果判断条件")))
            return;
        const int r = m_judgeTable->rowCount();
        m_judgeTable->insertRow(r);
        // VM 口径：条件只能落在**模块结果字段**上，不能拿配置参数做判断。
        // 结果字段来自 resultDisplayFields()（与「当前结果」面板同一口径）；
        // 文本类结果不支持数值比较，已有值时直接过滤掉。
        QStringList names;
        if (m_node) {
            QSet<QString> seen;
            for (const NodeResultField &field : m_node->resultDisplayFields()) {
                if (field.kind != NodeResultField::Value)
                    continue;
                if (field.key == QStringLiteral("elapsedMs")
                    || field.key == QStringLiteral("moduleStatus"))
                    continue;
                if (seen.contains(field.key))
                    continue;
                const QVariant current = m_node->getParam(field.key);
                if (current.isValid() && !current.isNull()
                    && current.typeId() != QMetaType::Bool) {
                    bool numeric = false;
                    current.toDouble(&numeric);
                    if (!numeric)
                        continue;
                }
                seen.insert(field.key);
                names << field.key;
            }
            if (names.isEmpty())   // 非 HalconNode 或结果规范为空时兜底
                names = m_node->getAllParamNames();
        }
        m_judgeTable->setItem(r, 0, new QTableWidgetItem(names.value(0)));
        auto *opCombo = new QComboBox();
        opCombo->addItems({QStringLiteral(">="), QStringLiteral("<="), QStringLiteral(">"),
                           QStringLiteral("<"), QStringLiteral("=="), QStringLiteral("!=")});
        m_judgeTable->setCellWidget(r, 1, opCombo);
        m_judgeTable->setItem(r, 2, new QTableWidgetItem(QStringLiteral("0")));
        connect(opCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int) { persistJudgeConditions(); });
        persistJudgeConditions();
    });
    connect(delCondBtn, &QPushButton::clicked, this, [this]() {
        if (!m_judgeTable || !ensureWriteAllowed(QStringLiteral("修改结果判断条件")))
            return;
        const int row = m_judgeTable->currentRow();
        if (row >= 0)
            m_judgeTable->removeRow(row);
        persistJudgeConditions();
    });
    connect(m_judgeTable, &QTableWidget::itemChanged, this,
            [this](QTableWidgetItem *) { persistJudgeConditions(); });

    loadJudgeConditions();

    // ①-b VM 4.4 轮廓匹配的固定结果判断行（帮助文档「结果显示 → 结果判断」）。
    // 只对模板匹配显示；其它工具继续用上面的通用条件表。
    if (qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        auto *fixedGroup = new QGroupBox(QStringLiteral("结果判断（模板匹配）"));
        auto *fixedLay = new QVBoxLayout(fixedGroup);

        auto *okZero = new QCheckBox(QStringLiteral("无目标时判定 OK（OKWhenNumIsZero）"));
        okZero->setChecked(boolParam(QStringLiteral("resJudgeOkWhenZero"), false));
        fixedLay->addWidget(okZero);
        connect(okZero, &QCheckBox::toggled, this, [writeParam](bool on) {
            writeParam(QStringLiteral("resJudgeOkWhenZero"), on);
        });

        struct JudgeRow { QString key; QString label; double lo; double hi; int decimals; };
        const QVector<JudgeRow> rows {
            {QStringLiteral("Num"), QStringLiteral("匹配数量"), 1.0, 1000.0, 0},
            {QStringLiteral("Angle"), QStringLiteral("角度"), -180.0, 180.0, 2},
            {QStringLiteral("Scale"), QStringLiteral("尺度"), 0.0, 10.0, 3},
            {QStringLiteral("ScaleX"), QStringLiteral("尺度X"), 0.0, 10.0, 3},
            {QStringLiteral("ScaleY"), QStringLiteral("尺度Y"), 0.0, 10.0, 3},
            {QStringLiteral("Score"), QStringLiteral("匹配分数"), 0.0, 1.0, 3},
            {QStringLiteral("PointX"), QStringLiteral("匹配点X"), 0.0, 100000.0, 2},
            {QStringLiteral("PointY"), QStringLiteral("匹配点Y"), 0.0, 100000.0, 2},
            {QStringLiteral("BoxX"), QStringLiteral("匹配框中心X"), 0.0, 100000.0, 2},
            {QStringLiteral("BoxY"), QStringLiteral("匹配框中心Y"), 0.0, 100000.0, 2},
        };

        auto *table = new QTableWidget(rows.size(), 4, fixedGroup);
        table->setObjectName(QStringLiteral("templateJudgeTable"));
        table->setHorizontalHeaderLabels({QStringLiteral("启用"), QStringLiteral("条件"),
                                          QStringLiteral("下限"), QStringLiteral("上限")});
        table->verticalHeader()->setVisible(false);
        table->horizontalHeader()->setStretchLastSection(true);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionMode(QAbstractItemView::NoSelection);
        table->setMinimumHeight(260);

        for (int r = 0; r < rows.size(); ++r) {
            const JudgeRow &spec = rows.at(r);
            auto *enable = new QCheckBox(table);
            enable->setObjectName(QStringLiteral("judgeEnable_%1").arg(spec.key));
            enable->setChecked(boolParam(QStringLiteral("resJudge%1Enable").arg(spec.key), false));
            auto *enableHost = new QWidget(table);
            auto *enableLay = new QHBoxLayout(enableHost);
            enableLay->setContentsMargins(0, 0, 0, 0);
            enableLay->addWidget(enable, 0, Qt::AlignCenter);
            table->setCellWidget(r, 0, enableHost);

            QTableWidgetItem *nameItem = new QTableWidgetItem(spec.label);
            nameItem->setFlags(Qt::ItemIsEnabled);
            table->setItem(r, 1, nameItem);

            auto makeSpin = [&](const QString &suffix, double def) {
                auto *spin = new QDoubleSpinBox(table);
                spin->setRange(-100000.0, 100000.0);
                spin->setDecimals(spec.decimals);
                spin->setValue(m_node->getParam(QStringLiteral("resJudge%1%2").arg(spec.key, suffix))
                                   .toDouble());
                if (!m_node->getAllParamNames().contains(
                        QStringLiteral("resJudge%1%2").arg(spec.key, suffix)))
                    spin->setValue(def);
                return spin;
            };
            auto *lowSpin = makeSpin(QStringLiteral("Low"), spec.lo);
            auto *highSpin = makeSpin(QStringLiteral("High"), spec.hi);
            table->setCellWidget(r, 2, lowSpin);
            table->setCellWidget(r, 3, highSpin);

            connect(enable, &QCheckBox::toggled, this,
                    [writeParam, key = spec.key](bool on) {
                        writeParam(QStringLiteral("resJudge%1Enable").arg(key), on);
                    });
            connect(lowSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                    [writeParam, key = spec.key](double v) {
                        writeParam(QStringLiteral("resJudge%1Low").arg(key), v);
                    });
            connect(highSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                    [writeParam, key = spec.key](double v) {
                        writeParam(QStringLiteral("resJudge%1High").arg(key), v);
                    });
        }
        fixedLay->addWidget(table);
        resLay->addWidget(fixedGroup);
    }

    // ② 图像显示
    auto *imageGroup = new QGroupBox(QStringLiteral("图像显示"));
    auto *imageLay = new QVBoxLayout(imageGroup);
    m_showResultImageCheck = new QCheckBox(QStringLiteral("显示结果图像"));
    m_showResultImageCheck->setObjectName(QStringLiteral("resultShowImageCheck"));
    m_showResultImageCheck->setChecked(boolParam(QStringLiteral("resShowImage"), true));
    imageLay->addWidget(m_showResultImageCheck);

    auto *imageColorRow = new QHBoxLayout();
    imageColorRow->addWidget(new QLabel(QStringLiteral("叠加颜色:")));
    m_resultImageColor = strParam(QStringLiteral("resImageColor"), QStringLiteral("#00C8FF"));
    m_resultImageColorBtn = new QPushButton(m_resultImageColor);
    m_resultImageColorBtn->setFixedWidth(110);
    m_resultImageColorBtn->setStyleSheet(
        QStringLiteral("background-color:%1; color:#000;").arg(m_resultImageColor));
    imageColorRow->addWidget(m_resultImageColorBtn);
    imageColorRow->addStretch();
    imageLay->addLayout(imageColorRow);

    auto *imageOpacityRow = new QHBoxLayout();
    imageOpacityRow->addWidget(new QLabel(QStringLiteral("透明度:")));
    m_resultImageOpacitySpin = new QSpinBox();
    m_resultImageOpacitySpin->setRange(0, 100);
    m_resultImageOpacitySpin->setSuffix(QStringLiteral(" %"));
    m_resultImageOpacitySpin->setValue(intParam(QStringLiteral("resImageOpacity"), 100));
    imageOpacityRow->addWidget(m_resultImageOpacitySpin);
    imageOpacityRow->addSpacing(16);
    imageOpacityRow->addWidget(new QLabel(QStringLiteral("线宽:")));
    m_resultImageLineWidthSpin = new QSpinBox();
    m_resultImageLineWidthSpin->setRange(1, 10);
    m_resultImageLineWidthSpin->setValue(intParam(QStringLiteral("resImageLineWidth"), 2));
    imageOpacityRow->addWidget(m_resultImageLineWidthSpin);
    imageOpacityRow->addStretch();
    imageLay->addLayout(imageOpacityRow);
    resLay->addWidget(imageGroup);

    connect(m_showResultImageCheck, &QCheckBox::toggled, this, [writeParam](bool on) {
        writeParam(QStringLiteral("resShowImage"), on);
    });
    connect(m_resultImageColorBtn, &QPushButton::clicked, this, [this, writeParam]() {
        const QColor color = QColorDialog::getColor(QColor(m_resultImageColor), this,
                                                    QStringLiteral("选择叠加颜色"));
        if (!color.isValid())
            return;
        m_resultImageColor = color.name(QColor::HexRgb).toUpper();
        m_resultImageColorBtn->setText(m_resultImageColor);
        m_resultImageColorBtn->setStyleSheet(
            QStringLiteral("background-color:%1; color:%2;")
                .arg(m_resultImageColor,
                     color.lightness() > 128 ? QStringLiteral("#000") : QStringLiteral("#fff")));
        writeParam(QStringLiteral("resImageColor"), m_resultImageColor);
    });
    connect(m_resultImageOpacitySpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [writeParam](int v) { writeParam(QStringLiteral("resImageOpacity"), v); });
    connect(m_resultImageLineWidthSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [writeParam](int v) { writeParam(QStringLiteral("resImageLineWidth"), v); });

    // ③ 文本显示
    auto *textGroup = new QGroupBox(QStringLiteral("文本显示"));
    auto *textLay = new QVBoxLayout(textGroup);
    m_showResultTextCheck = new QCheckBox(QStringLiteral("显示结果文本"));
    m_showResultTextCheck->setObjectName(QStringLiteral("resultShowTextCheck"));
    m_showResultTextCheck->setChecked(boolParam(QStringLiteral("resShowText"), true));
    textLay->addWidget(m_showResultTextCheck);

    auto *textRow = new QHBoxLayout();
    textRow->addWidget(new QLabel(QStringLiteral("内容:")));
    m_resultTextEdit = new QLineEdit(strParam(QStringLiteral("resTextContent"),
                                              QStringLiteral("{module}: {status}  {elapsed}ms")));
    textRow->addWidget(m_resultTextEdit, 1);
    textLay->addLayout(textRow);

    auto *textStyleRow = new QHBoxLayout();
    auto styleColorButton = [](QPushButton *btn, const QString &color) {
        btn->setText(color);
        btn->setFixedWidth(86);
        btn->setStyleSheet(
            QStringLiteral("background-color:%1; color:%2;")
                .arg(color, QColor(color).lightness() > 128 ? QStringLiteral("#000")
                                                            : QStringLiteral("#fff")));
    };
    textStyleRow->addWidget(new QLabel(QStringLiteral("OK颜色:")));
    // 旧工程只有 resTextColor（单色）：OK/NG 都回退到它，保持旧观感
    const QString legacyColor = strParam(QStringLiteral("resTextColor"), QString());
    m_resultTextColor = strParam(QStringLiteral("resTextColorOk"),
                                 legacyColor.isEmpty() ? QStringLiteral("#1B7F37") : legacyColor);
    m_resultTextColorBtn = new QPushButton(m_resultTextColor);
    m_resultTextColorBtn->setObjectName(QStringLiteral("resultTextOkBtn"));
    styleColorButton(m_resultTextColorBtn, m_resultTextColor);
    textStyleRow->addWidget(m_resultTextColorBtn);
    textStyleRow->addSpacing(8);
    textStyleRow->addWidget(new QLabel(QStringLiteral("NG颜色:")));
    m_resultTextColorNg = strParam(QStringLiteral("resTextColorNg"),
                                   legacyColor.isEmpty() ? QStringLiteral("#C02B1D") : legacyColor);
    m_resultTextColorNgBtn = new QPushButton(m_resultTextColorNg);
    m_resultTextColorNgBtn->setObjectName(QStringLiteral("resultTextNgBtn"));
    styleColorButton(m_resultTextColorNgBtn, m_resultTextColorNg);
    textStyleRow->addWidget(m_resultTextColorNgBtn);
    textStyleRow->addSpacing(12);
    textStyleRow->addWidget(new QLabel(QStringLiteral("字号:")));
    m_resultTextSizeSpin = new QSpinBox();
    m_resultTextSizeSpin->setRange(8, 48);
    m_resultTextSizeSpin->setValue(intParam(QStringLiteral("resTextFontSize"), 14));
    textStyleRow->addWidget(m_resultTextSizeSpin);
    textStyleRow->addSpacing(12);
    textStyleRow->addWidget(new QLabel(QStringLiteral("透明度:")));
    m_resultTextOpacitySpin = new QSpinBox();
    m_resultTextOpacitySpin->setRange(0, 100);
    m_resultTextOpacitySpin->setSuffix(QStringLiteral(" %"));
    m_resultTextOpacitySpin->setValue(intParam(QStringLiteral("resTextOpacity"), 100));
    textStyleRow->addWidget(m_resultTextOpacitySpin);
    textStyleRow->addStretch();
    textLay->addLayout(textStyleRow);

    auto *textPosRow = new QHBoxLayout();
    textPosRow->addWidget(new QLabel(QStringLiteral("位置:")));
    m_resultTextPosCombo = new QComboBox();
    m_resultTextPosCombo->setObjectName(QStringLiteral("resultTextPosCombo"));
    m_resultTextPosCombo->addItems({QStringLiteral("左上"), QStringLiteral("右上"),
                                    QStringLiteral("左下"), QStringLiteral("右下")});
    m_resultTextPosCombo->setCurrentIndex(intParam(QStringLiteral("resTextPosition"), 0) & 3);
    textPosRow->addWidget(m_resultTextPosCombo);
    textPosRow->addSpacing(8);
    textPosRow->addWidget(new QLabel(QStringLiteral("位置X:")));
    m_resultTextPosXSpin = new QDoubleSpinBox();
    m_resultTextPosXSpin->setObjectName(QStringLiteral("resultTextPosXSpin"));
    m_resultTextPosXSpin->setRange(-1.0, 100000.0);
    m_resultTextPosXSpin->setDecimals(1);
    m_resultTextPosXSpin->setSpecialValueText(QStringLiteral("预设"));
    m_resultTextPosXSpin->setValue(doubleParam(QStringLiteral("resTextPosX"), -1.0));
    textPosRow->addWidget(m_resultTextPosXSpin);
    textPosRow->addWidget(new QLabel(QStringLiteral("位置Y:")));
    m_resultTextPosYSpin = new QDoubleSpinBox();
    m_resultTextPosYSpin->setObjectName(QStringLiteral("resultTextPosYSpin"));
    m_resultTextPosYSpin->setRange(-1.0, 100000.0);
    m_resultTextPosYSpin->setDecimals(1);
    m_resultTextPosYSpin->setSpecialValueText(QStringLiteral("预设"));
    m_resultTextPosYSpin->setValue(doubleParam(QStringLiteral("resTextPosY"), -1.0));
    textPosRow->addWidget(m_resultTextPosYSpin);
    textPosRow->addStretch();
    textLay->addLayout(textPosRow);
    resLay->addWidget(textGroup);
    resLay->addStretch();

    connect(m_showResultTextCheck, &QCheckBox::toggled, this, [writeParam](bool on) {
        writeParam(QStringLiteral("resShowText"), on);
    });
    connect(m_resultTextEdit, &QLineEdit::editingFinished, this, [this, writeParam]() {
        writeParam(QStringLiteral("resTextContent"), m_resultTextEdit->text());
    });
    connect(m_resultTextColorBtn, &QPushButton::clicked, this, [this, writeParam]() {
        const QColor color = QColorDialog::getColor(QColor(m_resultTextColor), this,
                                                    QStringLiteral("选择 OK 颜色"));
        if (!color.isValid())
            return;
        m_resultTextColor = color.name(QColor::HexRgb).toUpper();
        m_resultTextColorBtn->setText(m_resultTextColor);
        m_resultTextColorBtn->setStyleSheet(
            QStringLiteral("background-color:%1; color:%2;")
                .arg(m_resultTextColor,
                     color.lightness() > 128 ? QStringLiteral("#000") : QStringLiteral("#fff")));
        writeParam(QStringLiteral("resTextColorOk"), m_resultTextColor);
        // 兼容旧读取方（只有 resTextColor 的工程/报表）
        writeParam(QStringLiteral("resTextColor"), m_resultTextColor);
    });
    connect(m_resultTextColorNgBtn, &QPushButton::clicked, this, [this, writeParam]() {
        const QColor color = QColorDialog::getColor(QColor(m_resultTextColorNg), this,
                                                    QStringLiteral("选择 NG 颜色"));
        if (!color.isValid())
            return;
        m_resultTextColorNg = color.name(QColor::HexRgb).toUpper();
        m_resultTextColorNgBtn->setText(m_resultTextColorNg);
        m_resultTextColorNgBtn->setStyleSheet(
            QStringLiteral("background-color:%1; color:%2;")
                .arg(m_resultTextColorNg,
                     color.lightness() > 128 ? QStringLiteral("#000") : QStringLiteral("#fff")));
        writeParam(QStringLiteral("resTextColorNg"), m_resultTextColorNg);
    });
    connect(m_resultTextSizeSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [writeParam](int v) { writeParam(QStringLiteral("resTextFontSize"), v); });
    connect(m_resultTextOpacitySpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [writeParam](int v) { writeParam(QStringLiteral("resTextOpacity"), v); });
    connect(m_resultTextPosCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, writeParam](int index) {
                writeParam(QStringLiteral("resTextPosition"), index);
                // 选了四角预设就清掉 X/Y（否则 X/Y 会静默压过预设，用户以为下拉没生效）
                if (m_resultTextPosXSpin && m_resultTextPosXSpin->value() != -1.0) {
                    QSignalBlocker blockX(m_resultTextPosXSpin);
                    m_resultTextPosXSpin->setValue(-1.0);
                    writeParam(QStringLiteral("resTextPosX"), -1.0);
                }
                if (m_resultTextPosYSpin && m_resultTextPosYSpin->value() != -1.0) {
                    QSignalBlocker blockY(m_resultTextPosYSpin);
                    m_resultTextPosYSpin->setValue(-1.0);
                    writeParam(QStringLiteral("resTextPosY"), -1.0);
                }
            });
    connect(m_resultTextPosXSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [writeParam](double v) { writeParam(QStringLiteral("resTextPosX"), v); });
    connect(m_resultTextPosYSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [writeParam](double v) { writeParam(QStringLiteral("resTextPosY"), v); });
}

void ModuleEditorDialog::persistJudgeConditions()
{
    if (!m_node || !m_judgeTable)
        return;
    if (!ensureWriteAllowed(QStringLiteral("修改结果判断条件"))) {
        QTimer::singleShot(0, this, [this]() { loadJudgeConditions(); });
        return;
    }
    QJsonArray conditions;
    for (int r = 0; r < m_judgeTable->rowCount(); ++r) {
        QJsonObject condition;
        condition.insert(QStringLiteral("param"),
                         m_judgeTable->item(r, 0) ? m_judgeTable->item(r, 0)->text() : QString());
        QString op = QStringLiteral(">=");
        if (auto *combo = qobject_cast<QComboBox *>(m_judgeTable->cellWidget(r, 1)))
            op = combo->currentText();
        else if (m_judgeTable->item(r, 1))
            op = m_judgeTable->item(r, 1)->text();
        condition.insert(QStringLiteral("op"), op);
        condition.insert(QStringLiteral("value"),
                         m_judgeTable->item(r, 2) ? m_judgeTable->item(r, 2)->text() : QString());
        conditions.append(condition);
    }
    m_paramHookBusy = true;
    if (auto *hn = qobject_cast<HalconNode *>(m_node))
        hn->setParam(QStringLiteral("resJudgeConditions"),
                           QJsonDocument(conditions).toJson(QJsonDocument::Compact));
    else
        m_node->setParam(QStringLiteral("resJudgeConditions"),
                         QJsonDocument(conditions).toJson(QJsonDocument::Compact));
    m_paramHookBusy = false;
    m_paramsDirty = true;
    scheduleAutoRecompute();   // P3：改判断条件也要立即看到结果变化（此前只写参数不重算）
}

void ModuleEditorDialog::loadJudgeConditions()
{
    if (!m_node || !m_judgeTable)
        return;
    m_judgeTable->blockSignals(true);
    m_judgeTable->setRowCount(0);
    const QString raw = m_node->getParam(QStringLiteral("resJudgeConditions")).toString();
    if (!raw.trimmed().isEmpty()) {
        const QJsonArray arr = QJsonDocument::fromJson(raw.toUtf8()).array();
        for (const QJsonValue &value : arr) {
            const QJsonObject condition = value.toObject();
            const int r = m_judgeTable->rowCount();
            m_judgeTable->insertRow(r);
            m_judgeTable->setItem(r, 0, new QTableWidgetItem(condition.value(QStringLiteral("param")).toString()));
            auto *opCombo = new QComboBox();
            opCombo->addItems({QStringLiteral(">="), QStringLiteral("<="), QStringLiteral(">"),
                               QStringLiteral("<"), QStringLiteral("=="), QStringLiteral("!=")});
            const QString op = condition.value(QStringLiteral("op")).toString();
            const int opIndex = opCombo->findText(op);
            if (opIndex >= 0)
                opCombo->setCurrentIndex(opIndex);
            m_judgeTable->setCellWidget(r, 1, opCombo);
            m_judgeTable->setItem(r, 2, new QTableWidgetItem(condition.value(QStringLiteral("value")).toString()));
            connect(opCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                    [this](int) { persistJudgeConditions(); });
        }
    }
    m_judgeTable->blockSignals(false);
}

bool ModuleEditorDialog::isJudgeTableEditing() const
{
    // QAbstractItemView::state() 是 protected；用公开可观察信号判断：焦点在表格的
    // 行编辑器（QLineEdit 子控件）上即视为编辑态，此时 reloadFromNode 会吞掉未提交输入。
    if (!m_judgeTable || !m_judgeTable->hasFocus())
        return false;
    QWidget *focus = QApplication::focusWidget();
    return focus && focus != m_judgeTable && m_judgeTable->isAncestorOf(focus)
           && qobject_cast<QLineEdit *>(focus) != nullptr;
}

void ModuleEditorDialog::refreshJudgePageControls()
{
    // P2 复核：结果判断页控件在构造期一次性从参数初始化，写回走 writeParam；它们不是
    // ParamSpec，updateParamPanel 统一回填覆盖不到。取消回滚/外部回填后必须按节点参数
    // 重新同步，否则界面显示刚改过的值而节点参数已回滚，长期不一致。
    if (!m_node || !m_judgeModeCombo)
        return;
    const auto get = [this](const QString &key, const QVariant &def) {
        const QVariant v = m_node->getParam(key);
        return v.isValid() ? v : def;
    };
    const QSignalBlocker bMode(m_judgeModeCombo);
    m_judgeModeCombo->setCurrentIndex(get(QStringLiteral("resJudgeMode"), 0).toInt() == 1 ? 1 : 0);
    if (m_showResultImageCheck) {
        const QSignalBlocker b(m_showResultImageCheck);
        m_showResultImageCheck->setChecked(get(QStringLiteral("resShowImage"), true).toBool());
    }
    if (m_resultImageOpacitySpin) {
        const QSignalBlocker b(m_resultImageOpacitySpin);
        m_resultImageOpacitySpin->setValue(get(QStringLiteral("resImageOpacity"), 100).toInt());
    }
    if (m_resultImageLineWidthSpin) {
        const QSignalBlocker b(m_resultImageLineWidthSpin);
        m_resultImageLineWidthSpin->setValue(get(QStringLiteral("resImageLineWidth"), 2).toInt());
    }
    if (m_showResultTextCheck) {
        const QSignalBlocker b(m_showResultTextCheck);
        m_showResultTextCheck->setChecked(get(QStringLiteral("resShowText"), true).toBool());
    }
    if (m_resultTextEdit) {
        const QSignalBlocker b(m_resultTextEdit);
        m_resultTextEdit->setText(get(QStringLiteral("resTextContent"), QString()).toString());
    }
    if (m_resultTextSizeSpin) {
        const QSignalBlocker b(m_resultTextSizeSpin);
        m_resultTextSizeSpin->setValue(get(QStringLiteral("resTextFontSize"), 14).toInt());
    }
    if (m_resultTextOpacitySpin) {
        const QSignalBlocker b(m_resultTextOpacitySpin);
        m_resultTextOpacitySpin->setValue(get(QStringLiteral("resTextOpacity"), 100).toInt());
    }
    if (m_resultTextPosCombo) {
        const QSignalBlocker b(m_resultTextPosCombo);
        m_resultTextPosCombo->setCurrentIndex(get(QStringLiteral("resTextPosition"), 0).toInt() & 3);
    }
    m_resultImageColor = get(QStringLiteral("resImageColor"), QStringLiteral("#00C8FF")).toString();
    m_resultTextColorNg = get(QStringLiteral("resTextColorNg"), QStringLiteral("#C02B1D")).toString();
    const QString legacy = get(QStringLiteral("resTextColor"), QString()).toString();
    m_resultTextColor = legacy.isEmpty()
        ? get(QStringLiteral("resTextColorOk"), QStringLiteral("#FFFFFF")).toString() : legacy;

    // P3 复核：X/Y 微调框、颜色按钮外观、模板匹配固定判断行都在构造期一次性初始化，
    // 之前 refresh 漏掉——取消回滚后界面仍显示改过的值。全部按节点参数回填并阻断信号。
    if (m_resultTextPosXSpin) {
        const QSignalBlocker b(m_resultTextPosXSpin);
        m_resultTextPosXSpin->setValue(get(QStringLiteral("resTextPosX"), -1.0).toDouble());
    }
    if (m_resultTextPosYSpin) {
        const QSignalBlocker b(m_resultTextPosYSpin);
        m_resultTextPosYSpin->setValue(get(QStringLiteral("resTextPosY"), -1.0).toDouble());
    }
    auto refreshColorButton = [this](QPushButton *btn, const QString &color, const QString &fallback) {
        if (!btn) return;
        const QSignalBlocker b(btn);
        btn->setText(color.isEmpty() ? fallback : color);
        btn->setStyleSheet(QStringLiteral("QPushButton { background-color: %1; color: #ffffff; }")
                               .arg(color.isEmpty() ? fallback : color));
    };
    refreshColorButton(m_resultImageColorBtn, m_resultImageColor, QStringLiteral("#00C8FF"));
    refreshColorButton(m_resultTextColorBtn, m_resultTextColor, QStringLiteral("#FFFFFF"));
    refreshColorButton(m_resultTextColorNgBtn, m_resultTextColorNg, QStringLiteral("#C02B1D"));

    // 模板匹配固定判断行（非 ParamSpec，写回走 writeParam）：按 objectName 找控件回填
    if (auto *table = findChild<QTableWidget *>(QStringLiteral("templateJudgeTable"))) {
        const QSignalBlocker bt(table);
        for (int r = 0; r < table->rowCount(); ++r) {
            // 列0 的 cellWidget 是承载 QCheckBox 的 QWidget，QCheckBox 的 objectName
            // 形如 judgeEnable_<key>——由它取稳定 key（列1 是显示用 label，不能当 key）。
            QWidget *host = table->cellWidget(r, 0);
            QCheckBox *enable = host ? host->findChild<QCheckBox *>() : nullptr;
            if (!enable) continue;
            const QString key = enable->objectName();
            if (!key.startsWith(QStringLiteral("judgeEnable_"))) continue;
            const QString paramKey = key.mid(QStringLiteral("judgeEnable_").size());
            const QSignalBlocker b(enable);
            enable->setChecked(get(QStringLiteral("resJudge%1Enable").arg(paramKey), false).toBool());
            if (auto *low = qobject_cast<QDoubleSpinBox *>(table->cellWidget(r, 2))) {
                const QSignalBlocker bl(low);
                low->setValue(get(QStringLiteral("resJudge%1Low").arg(paramKey), low->minimum()).toDouble());
            }
            if (auto *high = qobject_cast<QDoubleSpinBox *>(table->cellWidget(r, 3))) {
                const QSignalBlocker bh(high);
                high->setValue(get(QStringLiteral("resJudge%1High").arg(paramKey), high->minimum()).toDouble());
            }
        }
    }
}

void ModuleEditorDialog::installParamHooks(QWidget *panel)
{
    if (!panel)
        return;

    // 参数面板由各节点自行创建、控件种类不一，且 NodeBase 没有「参数已变更」信号。
    // 这里不对任何节点做改动：用元对象系统按「基类 + 信号是否存在」通用挂钩可编辑控件，
    // 变更后经去抖再请求重算下游（改参数即可立刻看到下游结果刷新）。
    // base 用于排除同名的无关控件（如滚动条的 valueChanged、分组框的 toggled）。
    static const struct { const char *base; const char *sig; } kHooks[] = {
        { "QAbstractSpinBox", "valueChanged(int)" },      // QSpinBox
        { "QAbstractSpinBox", "valueChanged(double)" },   // QDoubleSpinBox
        { "QComboBox",        "currentIndexChanged(int)" },
        { "QAbstractButton",  "toggled(bool)" },          // QCheckBox / QRadioButton
        { "QSlider",          "valueChanged(int)" },      // 注意：不含 QScrollBar
        { "QLineEdit",        "editingFinished()" },
        // P3：多行文本改动、FilePath 浏览按钮选完文件都会改参数，但既不是 editingFinished
        // 也不在白名单 ⇒ 参数已变却没标脏、不触发自动重算。补这两类（只挂 QPushButton，
        // 不挂 QAbstractButton::clicked，避免 QCheckBox 点击与 toggled 双触发）。
        // OP-033：QTextEdit 与 QPlainTextEdit 是两个独立基类；公式面板使用前者，
        // 漏掉它会导致表达式已写入正式表、取消时却因 m_paramsDirty=false 不回滚。
        { "QPlainTextEdit",   "textChanged()" },
        { "QTextEdit",        "textChanged()" },
        { "QPushButton",      "clicked(bool)" },
    };

    const QList<QWidget *> widgets = panel->findChildren<QWidget *>();
    for (QWidget *w : widgets) {
        if (!w)
            continue;
        for (const auto &hook : kHooks) {
            if (!w->inherits(hook.base))
                continue;
            // P2 复核：QPushButton 白名单只给"确认改参"的按钮（FilePath 浏览 / 变量引用）。
            // 其它按钮（取消、颜色选择、确定/关闭等）点击并不改参，挂钩会制造"假脏"并触发
            // 无谓重算。对真正改参的按钮，还要在 clicked 后比较参数是否真变——用户取消
            // 文件对话框时 setParam 不会被调用，不能标脏。
            const bool paramButton = qstrcmp(hook.base, "QPushButton") == 0
                && (!w->property("_fileParamName").toString().isEmpty()
                    || !w->property("_refParamName").toString().isEmpty());
            if (qstrcmp(hook.base, "QPushButton") == 0 && !paramButton)
                continue;
            const QByteArray norm = QMetaObject::normalizedSignature(hook.sig);
            if (w->metaObject()->indexOfSignal(norm.constData()) < 0)
                continue;   // 控件没有该信号：先判存在，避免连接时打印告警
            // 旧式 connect 的信号串必须以成员代码 '2' 开头（等价于 SIGNAL() 宏的展开）：
            // 少这个前缀时 Qt 会把首字符当成代码、截断信号名（valueChanged → alueChanged），
            // 连接静默失效。
            const QByteArray sig = QByteArray("2") + norm;
            // 先断开旧连接：面板刷新时重复挂钩也不会重复触发
            QObject::disconnect(w, sig.constData(), this, SLOT(onParamWidgetEdited()));
            if (paramButton && m_node) {
                const QString key = w->property("_fileParamName").toString().isEmpty()
                                    ? w->property("_refParamName").toString()
                                    : w->property("_fileParamName").toString();
                auto *paramBtn = qobject_cast<QPushButton *>(w);
                // 先断开旧连接防重复挂钩（面板刷新会重挂）
                QObject::disconnect(paramBtn, &QPushButton::pressed, this, nullptr);
                QObject::disconnect(paramBtn, &QPushButton::clicked, this, nullptr);
                // pressed 在按钮 lambda 改参之前触发，记录改前值；clicked 后（改参 lambda
                // 已执行）比较——只有真变了才标脏/重算。
                connect(paramBtn, &QPushButton::pressed, this, [this, key]() {
                    m_paramButtonBefore = m_node ? m_node->getParam(key) : QVariant();
                });
                connect(paramBtn, &QPushButton::clicked, this, [this, key]() {
                    if (!m_node || m_paramHookBusy)
                        return;
                    const QVariant after = m_node->getParam(key);
                    if (m_paramButtonBefore.isValid() && after == m_paramButtonBefore)
                        return;   // 用户取消对话框，参数没变——不标脏、不重算
                    m_paramsDirty = true;
                    scheduleAutoRecompute();
                });
            } else {
                QObject::connect(w, sig.constData(), this, SLOT(onParamWidgetEdited()));
            }
        }
        // 记录「最近被编辑的参数控件」，「变量引用」据此把引用插到正确位置
        w->installEventFilter(this);
    }
}

void ModuleEditorDialog::setVariableReferenceProvider(std::function<QStringList()> provider)
{
    m_varRefProvider = std::move(provider);
    rebuildReferenceMenu();
}

void ModuleEditorDialog::rebuildReferenceMenu()
{
    if (!m_varRefMenu)
        return;
    m_varRefMenu->clear();

    const QStringList refs = m_varRefProvider ? m_varRefProvider() : QStringList();
    if (refs.isEmpty()) {
        QAction *empty = m_varRefMenu->addAction(QStringLiteral("（暂无可引用变量：先运行一次流程）"));
        empty->setEnabled(false);
        return;
    }
    for (const QString &ref : refs) {
        QAction *act = m_varRefMenu->addAction(ref);
        connect(act, &QAction::triggered, this, [this, ref]() { insertReference(ref); });
    }
}

bool ModuleEditorDialog::insertReference(const QString &ref)
{
    if (ref.isEmpty())
        return false;

    // 菜单展开时焦点已转到按钮上，所以优先用「最近编辑过的编辑框」；
    // 直接用 focusWidget() 会把文本插到菜单/按钮上，等于丢失。
    QWidget *target = m_lastEditor ? m_lastEditor : QApplication::focusWidget();
    if (target && VariablePanel::insertReferenceInto(target, ref)) {
        if (m_hintLabel)
            m_hintLabel->setText(QStringLiteral("已插入引用 %1（执行时按上游当前值解析）").arg(ref));
        return true;
    }
    if (m_hintLabel) {
        m_hintLabel->setText(target
            ? QStringLiteral("该参数不接受变量引用（只有文本框／多行文本可以插入）")
            : QStringLiteral("请先点一下要插入的参数输入框，再选择变量引用"));
    }
    return false;
}

bool ModuleEditorDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (event && event->type() == QEvent::FocusIn) {
        if (auto *w = qobject_cast<QWidget *>(watched))
            m_lastEditor = w;
    }
    return QDialog::eventFilter(watched, event);
}

void ModuleEditorDialog::onParamWidgetEdited()
{
    // 参数→图形（r19 批 A 第 4 步）：面板改数值时把几何 ROI 拉回画布，
    // 与 onRoiEdited 的「图形→参数」构成双向同步（VM 的手感就是这条）。
    if (HalconNode *hn = halconNode()) {
        if (m_view)
            m_view->setRoiShape(hn->geometryRoi());
    }
    refreshSearchOverlay();

    if (m_paramHookBusy)
        return;
    m_paramsDirty = true;   // P1-10：本次编辑有改动（确定提交 / 取消回滚的判据）
    scheduleAutoRecompute();
}

void ModuleEditorDialog::scheduleAutoRecompute()
{
    if (!m_autoRecomputeTimer)
        return;
    if (m_autoRecomputeCheck && !m_autoRecomputeCheck->isChecked())
        return;   // 用户关掉了「自动重算」
    m_autoRecomputeTimer->start();   // 去抖：连续微调只触发一次
}

void ModuleEditorDialog::onAutoRecomputeTimeout()
{
    emit autoRecomputeRequested();
}

void ModuleEditorDialog::echoGeometry()
{
    HalconNode *hn = halconNode();
    if (!hn || !m_view)
        return;
    if (hn->geometryRoiType() != RoiType::None) {
        m_view->setRoiShape(hn->geometryRoi());
        m_view->setRoiHandleEditEnabled(true);
    }
    applyEditTarget();
    // 训练后的特征点：VM 模板配置里那层绿点，画的是"这次打分真正用到的边缘"
    m_view->setFeaturePoints(hn->editorFeaturePoints());
    refreshSearchOverlay();
}

void ModuleEditorDialog::onEditTargetGeometry()
{
    m_editTarget = 0;
    m_targetGeomBtn->setChecked(true);
    m_targetSearchBtn->setChecked(false);
    applyEditTarget();
    refreshSearchOverlay();
    m_hintLabel->setText(QStringLiteral(
        "编辑对象：模板框。可拖角点缩放、拖中心移动、拖蓝点旋转；改完自动重算。"));
}

void ModuleEditorDialog::onEditTargetSearch()
{
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        m_hintLabel->setText(QStringLiteral("当前算子不支持搜索区域。"));
        return;
    }
    m_editTarget = 1;
    m_targetGeomBtn->setChecked(false);
    m_targetSearchBtn->setChecked(true);
    applyEditTarget();
    refreshSearchOverlay();
    m_hintLabel->setText(QStringLiteral(
        "编辑对象：搜索区域。直接拖青框角点/中心即可改；点「绘制搜索区域」可重画。"));
}

void ModuleEditorDialog::applyEditTarget()
{
    HalconNode *hn = halconNode();
    if (!hn || !m_view)
        return;
    m_view->setMaskEditable(false);
    m_view->setRoiColor(m_editTarget == 1 ? QColor(0, 200, 255) : QColor(0, 200, 80));
    if (m_editTarget == 1 && hn->geometryRoiType() != RoiType::None) {
        // 搜索区域：多边形优先于矩形（与节点执行口径一致）；无有效多边形再回显矩形。
        m_view->setRoiEditable(false);
        const QString poly =
            hn->getParam(QStringLiteral("searchRegionPolygon")).toString().trimmed();
        const QVector<QPointF> pts = parseRoiPolygonText(poly);
        if (pts.size() >= 3) {
            RoiShape s;
            s.type = RoiType::Polygon;
            s.points = pts;
            m_view->setRoiShape(s);
            m_view->setRoiHandleEditEnabled(false);   // 顶点不可拖：重画走「绘制多边形区域」
            return;
        }
        const double col = hn->getParam(QStringLiteral("searchRegionCol")).toDouble();
        const double row = hn->getParam(QStringLiteral("searchRegionRow")).toDouble();
        const double w = hn->getParam(QStringLiteral("searchRegionWidth")).toDouble();
        const double h = hn->getParam(QStringLiteral("searchRegionHeight")).toDouble();
        if (w <= 1.0 || h <= 1.0) {
            // 没有矩形（=整图搜索）：不要把 0×0 的框挂在原点当句柄
            m_view->clearRoi();
            m_view->setRoiHandleEditEnabled(false);
            return;
        }
        RoiShape s;
        s.type = RoiType::Rect;
        s.p1 = QPointF(col, row);
        s.p2 = QPointF(col + w, row + h);
        m_view->setRoiShape(s);
        m_view->setRoiHandleEditEnabled(true);
    } else if (hn->geometryRoiType() != RoiType::None) {
        m_view->setRoiEditable(false);
        m_view->setRoiShape(hn->geometryRoi());
        m_view->setRoiHandleEditEnabled(true);
    }
}

QVector<OverlayShape> ModuleEditorDialog::geometryOverlayShapes() const
{
    QVector<OverlayShape> out;
    HalconNode *hn = halconNode();
    if (!hn || hn->geometryRoiType() == RoiType::None)
        return out;
    const RoiShape s = hn->geometryRoi();
    OverlayShape o;
    o.color = QColor(0, 200, 80);
    switch (s.type) {
    case RoiType::Rect:
        o.type = OverlayShape::Type::RotatedRect;
        o.p1 = QPointF((s.p1.x() + s.p2.x()) * 0.5, (s.p1.y() + s.p2.y()) * 0.5);
        o.width = qAbs(s.p2.x() - s.p1.x());
        o.height = qAbs(s.p2.y() - s.p1.y());
        break;
    case RoiType::RotatedRect:
        o.type = OverlayShape::Type::RotatedRect;
        o.p1 = s.p1;
        o.width = s.width;
        o.height = s.height;
        o.angleDeg = s.angleDeg;
        break;
    case RoiType::Line:
        o.type = OverlayShape::Type::Line;
        o.p1 = s.p1;
        o.p2 = s.p2;
        break;
    case RoiType::Circle:
        o.type = OverlayShape::Type::Circle;
        o.p1 = s.p1;
        o.radius = std::hypot(s.p2.x() - s.p1.x(), s.p2.y() - s.p1.y());
        break;
    case RoiType::Point:
        o.type = OverlayShape::Type::Point;
        o.p1 = s.p1;
        break;
    case RoiType::Polygon:
        for (int i = 0; i + 1 < s.points.size(); ++i) {
            OverlayShape e;
            e.type = OverlayShape::Type::Line;
            e.p1 = s.points[i];
            e.p2 = s.points[i + 1];
            e.color = o.color;
            out.append(e);
        }
        if (s.points.size() >= 3) {
            OverlayShape e;
            e.type = OverlayShape::Type::Line;
            e.p1 = s.points.last();
            e.p2 = s.points.first();
            e.color = o.color;
            out.append(e);
        }
        return out;
    default:
        return out;
    }
    out.append(o);
    return out;
}

void ModuleEditorDialog::setResultOverlay(const QVector<OverlayShape> &shapes)
{
    // 结果叠加与搜索区域框合并（r19 批 A 第 4 步）：两者同屏，现场才看得出
    // "在整个图里找" 与 "只在这个框里找" 的区别。
    m_resultOverlay = shapes;
    refreshSearchOverlay();
}

void ModuleEditorDialog::onDrawGeometry()
{
    if (!ensureWriteAllowed(QStringLiteral("绘制几何")))
        return;
    HalconNode *hn = halconNode();
    if (!hn || hn->geometryRoiType() == RoiType::None) {
        m_hintLabel->setText(QStringLiteral("当前算子没有可绘制的几何 ROI。"));
        return;
    }
    // VM 模块窗是纯页签窗：绘制落在主画布，由 MainWindow/ImageDisplayController 承接。
    emit geometryPickRequested(m_node);
    m_hintLabel->setText(QStringLiteral("请在主画布上拖拽绘制；画完后可拖角点/中心继续改。"));
}

void ModuleEditorDialog::onDrawTemplateRoi()
{
    if (!ensureWriteAllowed(QStringLiteral("绘制模板框")))
        return;
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        m_hintLabel->setText(QStringLiteral("当前算子不支持 ROI 区域。"));
        return;
    }
    if (!m_node) {
        m_hintLabel->setText(QStringLiteral("无法绘制：算子未就绪"));
        return;
    }
    // VM 的「ROI创建 = 绘制」画的是训练模板用的 ROI 区域（模板框），绘制落在主画布。
    // 框完不训练：训练由「特征模板」页的「训练模板」按钮显式触发（VM 流程）。
    emit templateRoiPickRequested(m_node, m_roiShapeRotated);
}

void ModuleEditorDialog::onDrawSearchRegion()
{
    if (!ensureWriteAllowed(QStringLiteral("绘制搜索区域")))
        return;
    // P0-3：搜索区域仅模板匹配算子有（非模板节点直接拒绝，避免写不存在参数）
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        m_hintLabel->setText(QStringLiteral("当前算子不支持搜索区域。"));
        return;
    }
    if (!m_node) {
        m_hintLabel->setText(QStringLiteral("无法绘制：算子未就绪"));
        return;
    }
    // VM 模块窗没有内置图像区：绘制请求交给主画布（MainWindow::beginSearchRegionPick）。
    // 之前这里操作的是本窗内被隐藏的 m_view ⇒ 点「绘制」看不到任何反应（现场反馈 ROI 绘制用不了）。
    emit searchRegionPickRequested(m_node, /*polygon=*/false);
}

OverlayShape ModuleEditorDialog::searchRegionShape() const
{
    OverlayShape s;
    HalconNode *hn = halconNode();
    if (!hn)
        return s;
    const double col = hn->getParam(QStringLiteral("searchRegionCol")).toDouble();
    const double row = hn->getParam(QStringLiteral("searchRegionRow")).toDouble();
    const double w = hn->getParam(QStringLiteral("searchRegionWidth")).toDouble();
    const double h = hn->getParam(QStringLiteral("searchRegionHeight")).toDouble();
    if (w <= 1.0 || h <= 1.0)
        return s;                              // 宽/高为 0 ⇒ 整图搜索，不画框
    s.type = OverlayShape::Type::RotatedRect;
    s.p1 = QPointF(col + w * 0.5, row + h * 0.5);
    s.width = w;
    s.height = h;
    s.angleDeg = 0.0;
    s.color = QColor(0, 200, 255);             // 青色：搜索区域（绿色是结果框）
    s.text = QStringLiteral("search");
    return s;
}

void ModuleEditorDialog::refreshSearchOverlay()
{
    if (!m_view)
        return;
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        // 非模板算子没有搜索区域，只显示测量结果叠加
        m_view->setOverlay(m_resultOverlay);
        return;
    }
    QVector<OverlayShape> all = m_resultOverlay;
    // 编辑搜索区域时：该框是画布上的可编辑 ROI（带句柄），不再重复画成叠加；
    // 反过来把模板框画成只读叠加，让"当前在改哪个"一眼可见。
    if (m_editTarget == 1) {
        all += geometryOverlayShapes();
    } else {
        const OverlayShape sr = searchRegionShape();
        if (sr.width > 1.0)
            all.append(sr);
    }
    // 多边形搜索区域：顶点串 → 闭合折线（青色），与矩形框同色系
    HalconNode *hn = halconNode();
    const QString polyText =
        hn ? hn->getParam(QStringLiteral("searchRegionPolygon")).toString().trimmed() : QString();
    if (!polyText.isEmpty()) {
        const QVector<QPointF> pts = parseRoiPolygonText(polyText);
        for (int i = 0; i + 1 < pts.size(); ++i) {
            OverlayShape e;
            e.type = OverlayShape::Type::Line;
            e.p1 = pts[i];
            e.p2 = pts[i + 1];
            e.color = QColor(0, 200, 255);
            all.append(e);
        }
        if (pts.size() >= 3) {
            OverlayShape e;
            e.type = OverlayShape::Type::Line;
            e.p1 = pts.last();
            e.p2 = pts.first();
            e.color = QColor(0, 200, 255);
            all.append(e);
        }
    }
    // ROI 级屏蔽区（maskRegionPolygon，可多条 ';'）：红色闭合折线，和搜索区域区分开。
    const QString maskText =
        hn ? hn->getParam(QStringLiteral("maskRegionPolygon")).toString().trimmed() : QString();
    for (const QString &chunk : maskText.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QVector<QPointF> pts = parseRoiPolygonText(chunk);
        if (pts.size() < 3)
            continue;
        for (int i = 0; i < pts.size(); ++i) {
            OverlayShape e;
            e.type = OverlayShape::Type::Line;
            e.p1 = pts[i];
            e.p2 = pts[(i + 1) % pts.size()];
            e.color = QColor(230, 80, 80);
            all.append(e);
        }
    }
    m_view->setOverlay(all);
}

void ModuleEditorDialog::onDrawSearchPolygon()
{
    if (!ensureWriteAllowed(QStringLiteral("绘制多边形搜索区域")))
        return;
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        m_hintLabel->setText(QStringLiteral("当前算子不支持搜索区域。"));
        return;
    }
    if (!m_node) {
        m_hintLabel->setText(QStringLiteral("无法绘制：算子未就绪"));
        return;
    }
    // 同上：多边形也在主画布逐点绘制（双击完成、右键取消），本窗不再操作隐藏画布。
    emit searchRegionPickRequested(m_node, /*polygon=*/true);
}

void ModuleEditorDialog::onClearGeometry()
{
    if (!ensureWriteAllowed(QStringLiteral("清除几何")))
        return;
    if (HalconNode *hn = halconNode()) {
        hn->applyGeometryRoi(RoiShape());
        m_paramHookBusy = true;
        if (QWidget *panel = m_paramHost->widget())
            hn->updateParamPanel(panel);
        m_paramHookBusy = false;
        m_paramsDirty = true;   // OP-062：清几何同样纳入确定提交/取消回滚语义
    }
    if (m_view)
        m_view->clearRoi();
    scheduleAutoRecompute();
}

void ModuleEditorDialog::onEditMask()
{
    if (!ensureWriteAllowed(QStringLiteral("编辑掩膜")))
        return;
    if (!halconNode() || !halconNode()->supportsMaskEdit()) {
        m_hintLabel->setText(QStringLiteral("当前算子不支持掩膜编辑。"));
        return;
    }
    // 模块窗没有内置图像区：掩膜画笔落在主画布。
    emit maskEditRequested(m_node);
    m_hintLabel->setText(QStringLiteral("请在主画布上涂抹掩膜：左键保留，右键擦除（品红区执行时忽略）。"));
}

void ModuleEditorDialog::onClearMask()
{
    if (!ensureWriteAllowed(QStringLiteral("清除掩膜")))
        return;
    if (HalconNode *hn = halconNode()) {
        hn->clearEditMask();
        m_paramsDirty = true;   // OP-062：清掩膜同样纳入确定提交/取消回滚语义
    }
    if (m_view) {
        m_view->setMaskImage(QImage());
        m_view->setMaskEditable(false);
    }
    scheduleAutoRecompute();
}

void ModuleEditorDialog::onRoiEdited(const RoiShape &shape)
{
    if (!ensureWriteAllowed(QStringLiteral("修改几何")))
        return;
    HalconNode *hn = halconNode();
    if (!hn)
        return;

    // 检测区域的绘制/编辑已迁到主画布（ImageDisplayController::writeRoiToNode），
    // 本窗的 m_view 在模板匹配下是隐藏的，只保留模板框/几何 ROI 的拖拽写回。
    // OP-062：拖动期间不逐次 recordUndo（取消会留下撤销点）；打开时快照在确定时统一压栈。
    hn->applyGeometryRoi(shape);
    m_paramsDirty = true;   // OP-062：拖 ROI 也是参数改动，取消要回滚并触发下游重算
    m_view->setRoiEditable(false);
    m_view->setRoiShape(hn->geometryRoi());
    m_view->setRoiHandleEditEnabled(true);
    // 回填面板值属程序化更新，不重复触发自动重算
    m_paramHookBusy = true;
    if (QWidget *panel = m_paramHost->widget())
        hn->updateParamPanel(panel);
    m_paramHookBusy = false;
    refreshTemplatePreview();
    m_hintLabel->setText(QStringLiteral("几何已写回并自动重算下游；可拖角点/中心/旋转柄继续改。"));
        // 向导 ②：画完模板框 → 进入第2步（设范围 + 体检）
        if (m_wizardStep == 1) {
            m_wizardStep = 2;
            onCheckBudget();
            m_hintLabel->setText(QStringLiteral("向导 2/3：按需调整角度/尺度范围（上一行是耗时体检）；满意后点「评估模板」"));
        }
    scheduleAutoRecompute();
}

void ModuleEditorDialog::onMaskEdited()
{
    if (!ensureWriteAllowed(QStringLiteral("修改掩膜")))
        return;
    if (HalconNode *hn = halconNode()) {
        hn->setEditMask(m_view->maskImage());
        m_paramsDirty = true;   // OP-062：掩膜改动纳入确定/取消语义
    }
    scheduleAutoRecompute();   // 掩膜在执行时才参与运算，不重算就看不到效果
}

void ModuleEditorDialog::onWizardGuide()
{
    if (!ensureWriteAllowed(QStringLiteral("训练向导")))
        return;
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        m_hintLabel->setText(QStringLiteral("训练向导仅适用于模板匹配算子。"));
        return;
    }
    // 训练向导 ②/4：步进引导（不新建对话框，复用已有三个动作）
    m_wizardStep = 1;
    onDrawGeometry();
    m_hintLabel->setText(
        QStringLiteral("向导 1/3：在图像上拖框选出模板区域（含明显轮廓）；画完自动进入下一步"));
}

void ModuleEditorDialog::onCheckBudget()
{
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        m_hintLabel->setText(QStringLiteral("参数体检仅适用于模板匹配算子。"));
        return;
    }
    HalconNode *hn = halconNode();
    if (!hn)
        return;
    const double aMin = hn->getParam(QStringLiteral("angleMin")).toDouble();
    const double aMax = hn->getParam(QStringLiteral("angleMax")).toDouble();
    const double aStep = hn->getParam(QStringLiteral("angleStep")).toDouble();
    const double sMin = hn->getParam(QStringLiteral("scaleMin")).toDouble();
    const double sMax = hn->getParam(QStringLiteral("scaleMax")).toDouble();
    const double sStep = hn->getParam(QStringLiteral("scaleStep")).toDouble();

    const int combos = TemplateSearchBudget::comboCount(aMin, aMax, aStep, sMin, sMax, sStep);
    m_hintLabel->setText(TemplateSearchBudget::describe(combos));
}

void ModuleEditorDialog::onEvaluateTemplate()
{
    if (!ensureWriteAllowed(QStringLiteral("评估模板")))
        return;
    if (!qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        m_hintLabel->setText(QStringLiteral("模板评估仅适用于模板匹配算子。"));
        return;
    }
    HalconNode *hn = halconNode();
    if (!hn || !m_view)
        return;

    // 先跑一次（沿用手动执行路径：执行完会刷新结果叠加）
    emit executeRequested();

    const double score = hn->getParam(QStringLiteral("matchScore")).toDouble();
    const int count = hn->getParam(QStringLiteral("matchCount")).toInt();
    const bool ok = hn->getParam(QStringLiteral("moduleStatus")).toBool();
    const QString why = hn->getParam(QStringLiteral("trainStatus")).toString();

    // 评级：VM 里"模板质量"最重要的是能不能稳定找到 + 分数是否留有余量
    QString grade;
    QString advice;
    if (!ok || score < 0.6) {
        grade = QStringLiteral("差");
        advice = QStringLiteral("分数 %1：模板可能取错区域，或目标在搜索区域外。"
                                "建议重新框选模板区（确保框内含明显轮廓），必要时勾选从图像训练。")
                     .arg(score, 0, 'f', 3);
    } else if (score < 0.85) {
        grade = QStringLiteral("一般");
        advice = QStringLiteral("分数 %1：能匹配但余量不大。建议缩小角度/尺度范围，"
                                "或提高「最低匹配度」以免误检。")
                     .arg(score, 0, 'f', 3);
    } else {
        grade = QStringLiteral("好");
        advice = QStringLiteral("分数 %1：模板轮廓清晰、定位稳定。"
                                "可考虑把「最低匹配度」提到 %2 以减少误检。")
                     .arg(score, 0, 'f', 3)
                     .arg(qBound(0.5, score - 0.15, 0.95), 0, 'f', 2);
    }

    hn->setParam(QStringLiteral("trainStatus"),
                 QStringLiteral("模板评估：%1（分数 %2，实例 %3）")
                     .arg(grade)
                     .arg(score, 0, 'f', 3)
                     .arg(count));
    m_hintLabel->setText(QStringLiteral("模板评估：%1 — %2 %3")
                             .arg(grade, advice,
                                  why.isEmpty() ? QString() : QStringLiteral("（%1）").arg(why)));

    // 面板刷新，让 trainStatus 可见
    m_paramHookBusy = true;
    if (QWidget *panel = m_paramHost->widget())
        hn->updateParamPanel(panel);
    m_paramHookBusy = false;
    refreshTemplatePreview();
    // 向导 ②：评估即收尾（评级已在提示条）
    if (m_wizardStep >= 2)
        m_wizardStep = 0;
}

void ModuleEditorDialog::onTrainTemplate()
{
    if (!ensureWriteAllowed(QStringLiteral("训练模板")))
        return;
    if (!m_node)
        return;
    m_node->setParam(QStringLiteral("trainFromImage"), true);
    m_paramsDirty = true;          // OP-062：训练/改参纳入确定提交与场景撤销
    emit executeRequested();       // MainWindow: executeNodeOnce（含 reload + setResultOverlay）
    refreshTemplatePreview();      // 训练后立刻刷新模板预览
    // 训练完直接给一组可用的边缘参数（阈值/特征尺度/速度尺度），省掉"画完再猜参数"
    if (auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node)) {
        if (tmplNode->applySuggestedParams()) {
            if (QWidget *panel = m_paramHost->widget())
                tmplNode->updateParamPanel(panel);
            m_hintLabel->setText(
                QStringLiteral("已训练，并按模板自动给出参数：阈值 %1 / 特征尺度 %2 / 速度尺度 %3")
                    .arg(tmplNode->getParam(QStringLiteral("contrastThreshold")).toInt())
                    .arg(tmplNode->getParam(QStringLiteral("featureScale")).toInt())
                    .arg(tmplNode->getParam(QStringLiteral("speedScale")).toInt()));
            return;
        }
    }
    m_hintLabel->setText(QStringLiteral(
        "已按 ROI 训练；图上绿点 = 模板轮廓点（GOC 用它打分，灰度法仅作质量参考）"));
}

void ModuleEditorDialog::onSaveTemplate()
{
    // OP-083：模板存图会写盘并改节点模板参数，属方案结构写操作，入口先过写闸/角色闸。
    const QString refusal = writeRefusalReason();
    if (!refusal.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("写操作已被禁止"), refusal);
        return;
    }
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    HalconNode *hn = halconNode();
    if (!tmplNode || !hn)
        return;
    ImageFrame input(hn->getInputImage());
    if (!input.IsInitialized())
        return;
    cv::Mat gray = OpencvUtil::imageToMatView(input);
    if (gray.empty())
        return;
    if (gray.channels() == 3)
        cv::cvtColor(gray, gray, cv::COLOR_BGR2GRAY);

    const RoiShape roi = tmplNode->geometryRoi();
    cv::Mat crop = OpencvTemplateMatchNode::extractTemplatePatch(gray, roi);
    if (crop.empty())
        crop = gray(cv::Rect(gray.cols / 4, gray.rows / 4, gray.cols / 2, gray.rows / 2)).clone();

    QString path = tmplNode->getParam(QStringLiteral("templatePath")).toString();
    if (path.isEmpty()) {
        path = QFileDialog::getSaveFileName(this, QStringLiteral("保存模板"),
                                            QStringLiteral("template.png"),
                                            QStringLiteral("PNG (*.png);;BMP (*.bmp)"));
        if (path.isEmpty())
            return;
        tmplNode->setParam(QStringLiteral("templatePath"), path);
    } else {
        QFileInfo fi(path);
        if (!fi.dir().exists())
            QDir().mkpath(fi.absolutePath());
    }
    const bool saved = ImageFileIO::write(path, crop);
    // 教学已经在这里落盘：成功就留在匹配模式，下一轮不必重教覆写；写失败才保留教学态重试
    tmplNode->setParam(QStringLiteral("trainFromImage"), !saved);
    m_paramsDirty = true;          // OP-062：保存模板改了 templatePath/trainFromImage
    scheduleAutoRecompute();
    refreshTemplatePreview();
    if (QWidget *panel = m_paramHost->widget())
        tmplNode->updateParamPanel(panel);
    m_hintLabel->setText(saved ? QStringLiteral("模板已保存：%1").arg(path)
                               : QStringLiteral("模板保存失败：%1").arg(path));
}

void ModuleEditorDialog::refreshResultTable()
{
    if (!m_resultTable)
        return;
    m_resultTable->setRowCount(0);
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode) {
        // VM「模块结果」口径（2026-11-06）：优先按 resultDisplayFields() 渲染
        //（与运行界面结果表同一份字段/名称/单位/精度），不再把"具名输出端口"当成结果项。
        // 未声明结果规范的节点（NodeBase 默认空表）回退到旧的具名输出列表。
        const QVector<NodeResultField> spec =
            m_node ? m_node->resultDisplayFields() : QVector<NodeResultField>();
        m_resultTable->clear();
        m_resultTable->setColumnCount(4);
        m_resultTable->setHorizontalHeaderLabels({QStringLiteral("结果项"), QStringLiteral("值"),
                                                  QStringLiteral("单位"), QStringLiteral("状态")});
        if (!spec.isEmpty()) {
            int row = 0;
            for (const NodeResultField &field : spec) {
                // 分组字段属于"逐目标结果"，运行界面结果表按分组渲染；模块窗只列模块级单值/状态
                if (field.key.isEmpty() || !field.group.isEmpty())
                    continue;
                const QVariant value = m_node->getParam(field.key);
                const bool executed = m_node->hasExecuted();
                // 执行失败且结果无效时，参数表里残留的默认 0 不能标成「有结果」。
                // 判 NG 但结果仍有效（isResultNg）时继续展示本轮测量值。
                const bool resultValid = executed
                    && (m_node->executionSuccess() || m_node->isResultNg());
                const bool hasValue = resultValid && value.isValid() && !value.isNull();
                QString valueText = QStringLiteral("-");
                QString statusText = !executed ? QStringLiteral("尚未执行")
                                              : (hasValue ? QStringLiteral("有结果")
                                                          : QStringLiteral("尚未产生"));
                if (field.kind == NodeResultField::Status) {
                    if (!executed) {
                        valueText = QStringLiteral("-");
                    } else {
                        const bool ok = resultValid && value.isValid() && value.toBool();
                        valueText = ok ? QStringLiteral("OK") : QStringLiteral("NG");
                        statusText = QStringLiteral("有结果");
                    }
                } else if (hasValue) {
                    if (value.typeId() == QMetaType::Bool) {
                        valueText = value.toBool() ? QStringLiteral("true")
                                                   : QStringLiteral("false");
                    } else {
                        bool numeric = false;
                        const double number = value.toDouble(&numeric);
                        if (numeric && value.typeId() != QMetaType::QString) {
                            valueText = field.decimals >= 0
                                            ? QString::number(number, 'f', field.decimals)
                                            : QString::number(number, 'g', 10);
                        } else {
                            valueText = value.toString();
                        }
                    }
                }
                m_resultTable->insertRow(row);
                m_resultTable->setItem(row, 0, new QTableWidgetItem(field.label));
                m_resultTable->setItem(row, 1, new QTableWidgetItem(valueText));
                m_resultTable->setItem(row, 2, new QTableWidgetItem(field.unit));
                m_resultTable->setItem(row, 3, new QTableWidgetItem(statusText));
                ++row;
            }
            if (m_node->hasExecuted() && !m_node->executionSuccess()) {
                const QString lastError = m_node->getParam(QStringLiteral("lastError")).toString().trimmed();
                if (!lastError.isEmpty()) {
                    m_resultTable->insertRow(row);
                    m_resultTable->setItem(row, 0, new QTableWidgetItem(QStringLiteral("失败原因")));
                    m_resultTable->setItem(row, 1, new QTableWidgetItem(lastError));
                    m_resultTable->setItem(row, 2, new QTableWidgetItem(QString()));
                    m_resultTable->setItem(row, 3, new QTableWidgetItem(QStringLiteral("NG")));
                }
            }
            return;
        }
        // 无结果规范：回退到具名输出列表（数据/通讯类节点）
        m_resultTable->setHorizontalHeaderLabels({QStringLiteral("输出项"), QStringLiteral("值"),
                                                   QStringLiteral("类型"), QStringLiteral("状态")});
        const auto named = m_node ? m_node->namedOutputs() : QVector<QPair<QString, ConstDataObjectPtr>>();
        int row = 0;
        for (const auto &entry : named) {
            const QString name = entry.first.isEmpty()
                                     ? QStringLiteral("输出 %1").arg(row + 1)
                                     : entry.first;
            QString value = QStringLiteral("-");
            QString type = QStringLiteral("未知");
            QString status = QStringLiteral("无数据");
            if (entry.second) {
                status = QStringLiteral("有数据");
                type = entry.second->getTypeString();
                if (entry.second->getImage().IsInitialized()) {
                    value = QStringLiteral("图像");
                } else {
                    const QVariant primary = entry.second->primaryValue();
                    if (primary.isValid())
                        value = primary.toString();
                }
            }
            m_resultTable->insertRow(row);
            m_resultTable->setItem(row, 0, new QTableWidgetItem(name));
            m_resultTable->setItem(row, 1, new QTableWidgetItem(value));
            m_resultTable->setItem(row, 2, new QTableWidgetItem(type));
            m_resultTable->setItem(row, 3, new QTableWidgetItem(status));
            ++row;
        }
        if (m_node && m_node->hasExecuted() && !m_node->executionSuccess()) {
            const QString lastError = m_node->getParam(QStringLiteral("lastError")).toString().trimmed();
            if (!lastError.isEmpty()) {
                m_resultTable->insertRow(row);
                m_resultTable->setItem(row, 0, new QTableWidgetItem(QStringLiteral("失败原因")));
                m_resultTable->setItem(row, 1, new QTableWidgetItem(lastError));
                m_resultTable->setItem(row, 2, new QTableWidgetItem(QString()));
                m_resultTable->setItem(row, 3, new QTableWidgetItem(QStringLiteral("NG")));
            }
        }
        return;
    }

    m_resultTable->clear();
    m_resultTable->setColumnCount(10);
    m_resultTable->setHorizontalHeaderLabels(
        {QStringLiteral("序号"), QStringLiteral("中心X"), QStringLiteral("中心Y"),
         QStringLiteral("匹配点X"), QStringLiteral("匹配点Y"), QStringLiteral("角度"),
         QStringLiteral("尺度X"), QStringLiteral("尺度Y"), QStringLiteral("分数"),
         QStringLiteral("模板")});

    QStringList rows = tmplNode->getParam(QStringLiteral("matchList"))
                           .toString()
                           .split(QLatin1Char(';'), Qt::SkipEmptyParts);
    // 每目标的尺度 X/Y 列表（与 matchList 同序）；matchList 只有单值尺度，XY 模式下
    // 不能拿它当尺度 Y 用（P0-5：原实现直接把尺度 Y 复制成尺度 X）。
    const QStringList scaleXs = tmplNode->getParam(QStringLiteral("matchScaleXs"))
                                    .toString()
                                    .split(QLatin1Char(','), Qt::SkipEmptyParts);
    const QStringList scaleYs = tmplNode->getParam(QStringLiteral("matchScaleYs"))
                                    .toString()
                                    .split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (rows.isEmpty() && tmplNode->getParam(QStringLiteral("matchScore")).toDouble() > 0.0) {
        // 没有 matchList（老工程/单结果）时用单结果参数合成一行，列序与 matchList 一致
        rows << QStringLiteral("%1,%2,%3,%4,%5,%6,%7")
                    .arg(tmplNode->getParam(QStringLiteral("matchRow")).toDouble(), 0, 'f', 1)
                    .arg(tmplNode->getParam(QStringLiteral("matchCol")).toDouble(), 0, 'f', 1)
                    .arg(tmplNode->getParam(QStringLiteral("matchScore")).toDouble(), 0, 'f', 3)
                    .arg(tmplNode->getParam(QStringLiteral("matchAngle")).toDouble(), 0, 'f', 2)
                    .arg(tmplNode->getParam(QStringLiteral("matchScale")).toDouble(), 0, 'f', 4)
                    .arg(tmplNode->getParam(QStringLiteral("matchPointRow")).toDouble(), 0, 'f', 1)
                    .arg(tmplNode->getParam(QStringLiteral("matchPointCol")).toDouble(), 0, 'f', 1);
    }
    int hitIndex = -1;
    for (const QString &line : rows) {
        const QStringList f = line.split(QLatin1Char(','));
        if (f.size() < 3)
            continue;
        ++hitIndex;
        const int r = m_resultTable->rowCount();
        m_resultTable->insertRow(r);
        auto set = [&](int col, const QString &text) {
            m_resultTable->setItem(r, col, new QTableWidgetItem(text));
        };
        set(0, QString::number(r + 1));
        set(1, f[1]);                                        // 匹配框中心 X
        set(2, f[0]);                                        // 匹配框中心 Y
        set(3, f.size() >= 7 ? f[6] : QStringLiteral("-"));   // 匹配点 X
        set(4, f.size() >= 7 ? f[5] : QStringLiteral("-"));   // 匹配点 Y
        set(5, f.size() >= 5 ? f[3] : QStringLiteral("-"));   // 角度
        const QString scaleX = hitIndex < scaleXs.size()
                                   ? scaleXs.at(hitIndex)
                                   : (f.size() >= 5 ? f[4] : QStringLiteral("-"));
        const QString scaleY = hitIndex < scaleYs.size() ? scaleYs.at(hitIndex) : scaleX;
        set(6, scaleX);                                      // 尺度 X
        set(7, scaleY);                                      // 尺度 Y（XY 模式独立）
        set(8, f[2]);                                        // 分数
        const QString tmplName =
            tmplNode->getParam(QStringLiteral("matchTemplateName")).toString();
        set(9, tmplName.isEmpty() ? QStringLiteral("-") : tmplName);   // 命中模板（多模板模式）
    }
}

void ModuleEditorDialog::refreshTemplateList()
{
    if (!m_templateList)
        return;
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    m_templateList->blockSignals(true);
    m_templateList->clear();
    if (!tmplNode) {
        m_templateList->blockSignals(false);
        return;
    }
    const QVector<TemplateEntry> entries = tmplNode->templates();
    for (const TemplateEntry &e : entries) {
        const QString name = e.name.trimmed().isEmpty() ? QFileInfo(e.imagePath).fileName() : e.name;
        auto *item = new QListWidgetItem(name, m_templateList);
        // VM「勾选模板」：复选框 = 是否参与匹配；勾选顺序即列表顺序。
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(e.enabled ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(e.enabled ? QStringLiteral("已勾选：参与匹配")
                                   : QStringLiteral("未勾选：不参与匹配"));
    }
    const int active = tmplNode->activeTemplateIndex();
    if (active >= 0 && active < m_templateList->count())
        m_templateList->setCurrentRow(active);
    m_templateList->blockSignals(false);
}

void ModuleEditorDialog::onTemplateSelected(int row)
{
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode || row < 0)
        return;
    if (!ensureWriteAllowed(QStringLiteral("切换模板"))) {
        if (m_templateList) {
            const QSignalBlocker blocker(m_templateList);
            const int active = tmplNode->activeTemplateIndex();
            m_templateList->setCurrentRow(
                active >= 0 && active < m_templateList->count() ? active : -1);
        }
        return;
    }
    const QVector<TemplateEntry> entries = tmplNode->templates();
    if (row >= entries.size())
        return;
    const TemplateEntry &e = entries.at(row);
    tmplNode->setActiveTemplateIndex(row);
    // 与老字段同步：run() 兜底路径、参数面板、其它读 templatePath 的代码都按当前模板走
    tmplNode->setParam(QStringLiteral("templatePath"), e.imagePath);
    tmplNode->setParam(QStringLiteral("contrastThreshold"), e.contrastThreshold);
    tmplNode->setParam(QStringLiteral("autoContrastThreshold"), e.autoThreshold);
    tmplNode->setParam(QStringLiteral("featureScale"), e.featureScale);
    tmplNode->setParam(QStringLiteral("speedScale"), e.speedScale);

    // 模板框跟着当前模板的形状走（applyGeometryRoi 会顺手把 trainFromImage 打开，
    // 这里必须还原——切模板不等于"要重新训练"）。
    if (e.shape.type != RoiType::None) {
        const bool wasTrain = tmplNode->getParam(QStringLiteral("trainFromImage")).toBool();
        tmplNode->applyGeometryRoi(e.shape);
        tmplNode->setParam(QStringLiteral("trainFromImage"), wasTrain);
    }
    m_paramsDirty = true;                 // OP-062：切换当前模板改了模板/几何参数
    scheduleAutoRecompute();
    refreshTemplatePreview();
    echoGeometry();                       // 特征点/模板框按新模板刷新
    if (QWidget *panel = m_paramHost->widget())
        tmplNode->updateParamPanel(panel);
    m_hintLabel->setText(QStringLiteral("当前模板：%1").arg(m_templateList->currentItem()
                                                              ? m_templateList->currentItem()->text()
                                                              : QString()));
}

void ModuleEditorDialog::onTemplateItemChanged(QListWidgetItem *item)
{
    if (!item || !m_templateList)
        return;
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode)
        return;
    const int row = m_templateList->row(item);
    QVector<TemplateEntry> entries = tmplNode->templates();
    if (row < 0 || row >= entries.size())
        return;
    if (!ensureWriteAllowed(QStringLiteral("修改模板启用状态"))) {
        const QSignalBlocker blocker(m_templateList);
        item->setCheckState(entries.at(row).enabled ? Qt::Checked : Qt::Unchecked);
        return;
    }
    const bool enabled = item->checkState() == Qt::Checked;
    if (entries.at(row).enabled == enabled)
        return;   // 刷新列表时程序化设置勾选状态，不算用户操作
    entries[row].enabled = enabled;
    tmplNode->setTemplates(entries);
    m_paramsDirty = true;
    scheduleAutoRecompute();

    int enabledCount = 0;
    for (const TemplateEntry &e : entries) {
        if (e.enabled)
            ++enabledCount;
    }
    const QString name = entries.at(row).name.trimmed().isEmpty()
                             ? QFileInfo(entries.at(row).imagePath).fileName()
                             : entries.at(row).name;
    if (enabledCount == 0) {
        m_hintLabel->setText(
            QStringLiteral("已取消勾选「%1」：当前没有勾选任何模板，匹配会判失败。").arg(name));
    } else {
        m_hintLabel->setText(enabled
                                 ? QStringLiteral("已勾选「%1」（参与匹配，共 %2 个）")
                                       .arg(name).arg(enabledCount)
                                 : QStringLiteral("已取消勾选「%1」（不参与匹配，其余 %2 个仍生效）")
                                       .arg(name).arg(enabledCount));
    }
}

void ModuleEditorDialog::onMoveTemplateUp()
{
    moveCurrentTemplate(-1);
}

void ModuleEditorDialog::onMoveTemplateDown()
{
    moveCurrentTemplate(1);
}

void ModuleEditorDialog::moveCurrentTemplate(int delta)
{
    if (!ensureWriteAllowed(QStringLiteral("调整模板顺序")))
        return;
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode || !m_templateList)
        return;
    const int row = m_templateList->currentRow();
    QVector<TemplateEntry> entries = tmplNode->templates();
    const int target = row + delta;
    if (row < 0 || row >= entries.size()) {
        m_hintLabel->setText(QStringLiteral("先在列表里选中要排序的模板。"));
        return;
    }
    if (target < 0 || target >= entries.size()) {
        m_hintLabel->setText(delta < 0 ? QStringLiteral("已经在列表顶部。")
                                       : QStringLiteral("已经在列表底部。"));
        return;
    }
    entries.swapItemsAt(row, target);
    // 当前模板跟着被移动的条目走（active 序号就是列表下标）
    const int active = tmplNode->activeTemplateIndex();
    if (active == row)
        tmplNode->setActiveTemplateIndex(target);
    else if (active == target)
        tmplNode->setActiveTemplateIndex(row);
    tmplNode->setTemplates(entries);
    refreshTemplateList();
    m_templateList->setCurrentRow(target);
    m_paramsDirty = true;
    scheduleAutoRecompute();

    const TemplateEntry &moved = entries.at(target);
    const QString name =
        moved.name.trimmed().isEmpty() ? QFileInfo(moved.imagePath).fileName() : moved.name;
    m_hintLabel->setText(QStringLiteral("模板顺序已调整：「%1」移到第 %2 位。")
                             .arg(name)
                             .arg(target + 1));
}

void ModuleEditorDialog::onNewTemplate()
{
    if (!ensureWriteAllowed(QStringLiteral("新建模板")))
        return;
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode)
        return;
    TemplateConfigDialog dlg(tmplNode, -1, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    m_paramsDirty = true;                 // OP-062：新建模板改模板列表
    scheduleAutoRecompute();
    refreshTemplateList();
    refreshTemplatePreview();
    echoGeometry();
    if (QWidget *panel = m_paramHost->widget())
        tmplNode->updateParamPanel(panel);
    m_hintLabel->setText(QStringLiteral("模板已创建：列表里选中它即用于匹配。"));
}

void ModuleEditorDialog::onEditTemplate()
{
    openTemplateConfig(false);
}

void ModuleEditorDialog::onEditTemplateMask()
{
    openTemplateConfig(true);
}

void ModuleEditorDialog::openTemplateConfig(bool maskMode)
{
    if (!ensureWriteAllowed(QStringLiteral("编辑模板")))
        return;
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode || !m_templateList)
        return;
    const int row = m_templateList->currentRow();
    if (row < 0 || row >= tmplNode->templates().size()) {
        m_hintLabel->setText(QStringLiteral("先在列表里选中要编辑的模板。"));
        return;
    }
    TemplateConfigDialog dlg(tmplNode, row, this, maskMode);
    if (dlg.exec() != QDialog::Accepted)
        return;
    m_paramsDirty = true;                 // OP-062：模板配置窗改了模板条目
    scheduleAutoRecompute();
    refreshTemplateList();
    refreshTemplatePreview();
    echoGeometry();
    if (QWidget *panel = m_paramHost->widget())
        tmplNode->updateParamPanel(panel);
    m_hintLabel->setText(maskMode ? QStringLiteral("屏蔽区已更新。")
                                  : QStringLiteral("模板已更新。"));
}

void ModuleEditorDialog::onDeleteTemplate()
{
    if (!ensureWriteAllowed(QStringLiteral("删除模板")))
        return;
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode || tmplNode->templates().isEmpty())
        return;
    if (QMessageBox::question(this, QStringLiteral("删除所有模板"),
                              QStringLiteral("确定清空该算子的模板列表？（模板文件不删除）"))
        != QMessageBox::Yes)
        return;
    tmplNode->setTemplates({});
    tmplNode->setActiveTemplateIndex(0);
    tmplNode->setParam(QStringLiteral("templatePath"), QString());
    m_paramsDirty = true;                 // OP-062：清空模板列表纳入确定/取消语义
    scheduleAutoRecompute();
    refreshTemplateList();
    refreshTemplatePreview();
    echoGeometry();
    m_hintLabel->setText(QStringLiteral("模板列表已清空。"));
}

void ModuleEditorDialog::refreshTemplatePreview()
{
    if (!m_templatePreview || !m_templatePreview->isVisible())
        return;
    auto *tmplNode = qobject_cast<OpencvTemplateMatchNode *>(m_node);
    if (!tmplNode)
        return;

    QImage preview;
    const QString path = tmplNode->getParam(QStringLiteral("templatePath")).toString();
    if (!path.isEmpty() && QFileInfo::exists(path)) {
        preview.load(path);
    } else if (HalconNode *hn = halconNode()) {
        ImageFrame input(hn->getInputImage());
        if (input.IsInitialized()) {
            cv::Mat gray = OpencvUtil::imageToMatView(input);
            if (!gray.empty()) {
                if (gray.channels() == 3)
                    cv::cvtColor(gray, gray, cv::COLOR_BGR2GRAY);
                const RoiShape roi = tmplNode->geometryRoi();
                cv::Mat crop = OpencvTemplateMatchNode::extractTemplatePatch(gray, roi);
                if (!crop.empty()) {
                    preview = QImage(crop.data, crop.cols, crop.rows, int(crop.step),
                                     QImage::Format_Grayscale8).copy();
                }
            }
        }
    }
    if (preview.isNull()) {
        m_templatePreview->setText(QStringLiteral("尚未框选或保存模板"));
        m_templatePreview->setPixmap(QPixmap());
        return;
    }
    // 训练向导 ④/4：矫正预览带徽标 —— 改参数时立刻看到"这组设置下的期望角度/尺度/分数"
    const double ang = tmplNode->getParam(QStringLiteral("roiAngle")).toDouble();
    const double scl = tmplNode->getParam(QStringLiteral("matchScale")).toDouble();
    const double sco = tmplNode->getParam(QStringLiteral("matchScore")).toDouble();
    m_templatePreview->setPixmap(QPixmap::fromImage(preview).scaled(
        m_templatePreview->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    m_templatePreview->setText(QStringLiteral("角度 %1° / 尺度 %2 / 分数 %3")
                                   .arg(ang, 0, 'f', 1)
                                   .arg(scl > 0.0 ? scl : 1.0, 0, 'f', 2)
                                   .arg(sco, 0, 'f', 3));
}
