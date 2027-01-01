// 模块编辑窗「自动重算」挂钩验证：
//   参数控件变更 → 去抖（400ms）→ autoRecomputeRequested；连续微调只触发一次；关掉开关后不再触发。
// P1-10（对标 VM 确定/取消语义）：自动预览默认**关闭**——改动只暂存，点「确定」才提交；
//   本用例显式勾选后才验证去抖链路。
// 说明：不 show() 窗口，因此可在无桌面的 CI（自托管 Windows runner）上稳定运行。
#include <QtTest>
#include <QScrollArea>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QLabel>
#include <QMenu>
#include <QAction>
#include <QFocusEvent>
#include <QApplication>
#include <QPushButton>
#include <QToolButton>
#include <QSlider>
#include <QTabWidget>
#include <QTableWidget>
#include <QListWidget>
#include <QRadioButton>
#include <QSignalSpy>
#include <QPointer>
#include <QComboBox>
#include <QGroupBox>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QScopeGuard>
#include <QScreen>
#include <QGuiApplication>
#include <QSettings>
#include <QTimer>

#include "ModuleEditorDialog.h"
#include "TemplateConfigDialog.h"
#include "ImageDisplayController.h"
#include "HalconWindow.h"
#include "FlowScene.h"
#include "NodeBase.h"
#include "OpencvTemplateMatchNode.h"
#include "OpencvBlobNode.h"
#include "OpencvPixelStatsNode.h"
#include "DelayNode.h"
#include "GlobalVariableManager.h"
#include "SessionManager.h"
#include "DataObject.h"
#include "OpencvUtil.h"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <cmath>

class ModuleEditorTest : public QObject
{
    Q_OBJECT

private slots:
    void testParamEditTriggersDebouncedRecompute();
    void testCancelStopsPendingNodePreview();
    void testPlainTextEditAlsoTriggersRecompute();   // P3：多行文本改动也要标脏+重算
    void testVariableReferenceInsert();
    void testTeachingButtonLeavesMatchMode();
    void testVmModuleWindowTabs();
    void testDrawRequestsMainCanvas();
    void testCanvasPickWritesRegionWithoutTraining();
    // OP-062：ROI 模式切换/取消不残留旧目标，掩膜编辑结束清掉叠加
    void testRoiModeSwitchAndCancelLeaveNoStaleTarget();
    void testMaskEditStopClearsOverlay();
    void testCanvasSearchRegionPolygonDisplay();
    void testSearchRegionEditTargetPrefersPolygon();
    void testTemplateConfigUndoRedo();
    void testAllModuleWindowsArePureTabs();
    void testResultOverlayUsesDisplayConfig();
    // P2-6：文本显示 OK/NG 双色 + 位置 X/Y 的 UI 写回与预设互斥
    void testResultTextOkNgAndXyControls();
    void testEditorNodePointerClearsOnDelete();
    void testModuleResultPageUsesResultFields();
    void testFailedResultDoesNotShowSilentZero();
    void testCancelKeepsRuntimeResultStatus();
    // P0-5：结果表「尺度 Y」不得复制「尺度 X」（XY 模式两轴独立）
    void testTemplateResultTableUsesPerTargetScaleY();
    void testTemplateListCheckAndReorder();
    void testTemplateConfigEnhanceCheckboxWritesEntry();
    void testTemplateConfigScaleModeWritesEntry();
    // P2-3：橡皮擦大小滑块（VM 擦除轮廓点按钮右下角三角）
    void testTemplateEraserRadiusSliderWritesEraseCircle();
    // P2-4：复制掩膜（右击/工具条），偏移 10px 且继承增强匹配勾选
    void testTemplateConfigCopyMaskDuplicatesShape();
    // P1-8：ROI「继承方式 / 屏蔽区创建」UI 写回参数 + 屏蔽区绘制请求
    void testTemplateRoiInheritAndMaskUiWritesParams();
    // OP-062：编辑期参数引用体检——无效引用定位到字段（红框 + 原因），改回有效后清除
    void testInvalidParamReferenceHintLocatedAtField();
    // OP-062：取消回滚 ROI/掩膜改动并触发下游重算
    void testCancelRestoresRoiAndMaskEdits();
    // OP-083：模板配置/模块窗保存模板受写闸与角色闸保护
    void testTemplateSavesAreWriteAndRoleGated();
    // OP-083：模板配置对话框只读态与实时刷新
    void testTemplateConfigReadOnlyStateTracksSession();
    // OP-062：模块窗一次编辑会话 = 一步场景撤销；取消不留撤销点
    void testModuleEditorSessionUndoIsSingleStep();
    // OP-061：恢复的越界几何夹回当前屏幕可用区
    void testModuleEditorClampsRestoredGeometry();
    // OP-062：恢复默认值后画布 ROI 等派生显示同步回填
    void testRestoreDefaultsRefreshesDerivedViews();
    // OP-062：顶部自动预览与底部连续执行双向同步，关闭时取消挂起去抖
    void testAutoPreviewToggleSyncAndCancelsPending();
    // OP-062：清几何/清掩膜/清模板等改动纳入确定提交与取消回滚语义
    void testClearAndTemplateMutationsMarkDirty();
    // OP-062/OP-083：析构销毁未提交的模块窗同样回滚参数（权限收窗不留半改状态）
    void testDestructorRestoresUncommittedEdits();
    // OP-083：写闸/角色拒绝模块窗确定提交并回滚未提交改动
    void testAcceptRefusedByGateAndRole();
    // OP-083：写闸/角色拒绝模块窗直接写槽（ROI/掩膜/清几何/训练/模板操作）
    void testDirectMutationSlotsRefusedByGateAndRole();
    // OP-083：模块窗只读态与参数面板/区域/绘制/模板载入等直接入口闸
    void testModuleEditorReadOnlyStateTracksSession();
    // OP-062/OP-083：启用开关受写闸并纳入取消/析构回滚
    void testEnabledToggleIsGatedAndRolledBack();
    // OP-062/OP-083：模板列表拒绝时回滚选中行与勾选状态
    void testTemplateListRefusalRollsBackSelectionAndCheck();
    // OP-062/OP-083：ROI 开关/单选项/位置修正下拉拒绝时回滚界面状态
    void testRoiControlsRefusalRollBack();
    // OP-062/OP-083：结果显示/判断控件拒绝时回滚界面状态
    void testResultControlsRefusalRollBack();
    // OP-062/OP-083：结果判断条件表只读态与拒绝回滚
    void testJudgeConditionsReadOnlyAndRefusalRollBack();
    // OP-083：画布拾取写回受写闸/角色保护
    void testCanvasWriteBackRefusedByGateAndRole();
    // OP-061：模板配置窗显示时收进屏幕可用区
    void testTemplateConfigClampsToAvailableScreen();
};

void ModuleEditorTest::testParamEditTriggersDebouncedRecompute()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(120, 120),
                                      QStringLiteral("OpenCV二值化"));
    QVERIFY2(node != nullptr, "无法创建测试节点");

    ModuleEditorDialog dlg(node);
    int autoRequests = 0;
    QObject::connect(&dlg, &ModuleEditorDialog::autoRecomputeRequested, &dlg,
                     [&autoRequests]() { ++autoRequests; }, Qt::DirectConnection);

    // 参数面板由节点自建、控件种类不定；注入一个受挂钩控件，使测试不依赖具体节点实现
    auto *host = dlg.findChild<QScrollArea *>();
    QVERIFY2(host != nullptr, "未找到参数面板容器");
    QWidget *panel = host->widget();
    QVERIFY2(panel != nullptr, "参数面板为空");
    auto *spin = new QSpinBox(panel);   // 以面板为父对象 → 会被挂钩逻辑发现
    spin->setRange(0, 1000);
    dlg.refreshParamHooks();            // 面板内容变化后重新挂钩

    // P1-10：自动预览默认关闭 ⇒ 改参数不应发起重算（改动只暂存，等「确定」提交）
    spin->setValue(1);
    spin->setValue(2);
    QTest::qWait(700);
    QCOMPARE(autoRequests, 0);

    auto *toggle = dlg.findChild<QCheckBox *>(QStringLiteral("autoRecomputeCheck"));
    QVERIFY2(toggle != nullptr, "未找到「自动预览」开关");
    QVERIFY2(!toggle->isChecked(), "自动预览默认应为关闭（P1-10 确定/取消语义）");
    toggle->setChecked(true);           // 显式打开：之后才走「改参数即重算」链路

    // 连续微调三次 → 去抖后只请求一次
    spin->setValue(3);
    spin->setValue(4);
    spin->setValue(5);
    QCOMPARE(autoRequests, 0);          // 去抖期内不应立即请求
    QTest::qWait(700);
    QCOMPARE(autoRequests, 1);

    // 再次变更仍能触发（挂钩未失效）
    spin->setValue(6);
    QTest::qWait(700);
    QCOMPARE(autoRequests, 2);

    // 关掉「自动重算」后，再改也不请求
    toggle->setChecked(false);
    spin->setValue(7);
    QTest::qWait(700);
    QCOMPARE(autoRequests, 2);
}

void ModuleEditorTest::testCancelStopsPendingNodePreview()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(120, 120),
                                      QStringLiteral("OpenCV二值化"));
    QVERIFY(node);
    auto *halcon = qobject_cast<HalconNode *>(node);
    QVERIFY(halcon);
    halcon->setAutoPreviewEnabled(true);
    QSignalSpy previewSpy(halcon, &HalconNode::previewCompleted);

    auto *dlg = new ModuleEditorDialog(node);
    QPointer<ModuleEditorDialog> guard(dlg);
    auto *previewTimer = halcon->findChild<QTimer *>();
    QVERIFY2(previewTimer, "预览防抖定时器应是节点子对象");
    halcon->setParam(QStringLiteral("lowThreshold"), 42);   // 声明参数才会触发延时预览
    QTRY_VERIFY_WITH_TIMEOUT(previewTimer->isActive(), 200);  // 先证明确有排队预览，远小于 300ms 延迟
    dlg->reject();      // WA_DeleteOnClose：不得再 delete 栈对象
    QTest::qWait(500);
    QVERIFY(guard.isNull());
    QCOMPARE(previewSpy.count(), 0);
}

void ModuleEditorTest::testPlainTextEditAlsoTriggersRecompute()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(120, 120),
                                      QStringLiteral("OpenCV二值化"));
    QVERIFY(node);
    ModuleEditorDialog dlg(node);
    int requests = 0;
    QObject::connect(&dlg, &ModuleEditorDialog::autoRecomputeRequested, &dlg,
                     [&requests]() { ++requests; }, Qt::DirectConnection);

    auto *host = dlg.findChild<QScrollArea *>();
    QVERIFY(host && host->widget());
    auto *edit = new QPlainTextEdit(host->widget());
    dlg.refreshParamHooks();   // 新控件要重新挂钩

    auto *toggle = dlg.findChild<QCheckBox *>(QStringLiteral("autoRecomputeCheck"));
    QVERIFY(toggle);
    toggle->setChecked(true);

    // P3 修前：hook 白名单没有 QPlainTextEdit，改多行参数不会标脏/重算
    edit->setPlainText(QStringLiteral("line1"));
    QTest::qWait(700);
    QVERIFY2(requests == 1, "多行文本改动未触发自动重算（应对齐其它参数控件）");

    delete edit;
}

void ModuleEditorTest::testVariableReferenceInsert()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(120, 120),
                                      QStringLiteral("OpenCV二值化"));
    QVERIFY2(node != nullptr, "无法创建测试节点");

    ModuleEditorDialog dlg(node);

    // 注入一个参数编辑框（模拟节点自建的参数控件）
    auto *host = dlg.findChild<QScrollArea *>();
    QVERIFY2(host != nullptr, "未找到参数面板容器");
    QWidget *panel = host->widget();
    QVERIFY2(panel != nullptr, "参数面板为空");
    auto *edit = new QLineEdit(panel);
    edit->setText(QStringLiteral("阈值="));
    edit->setCursorPosition(edit->text().size());
    dlg.refreshParamHooks();   // 挂钩时会给控件装事件过滤器（用于记住最近编辑的控件）

    // 还没有编辑框获得过焦点时应拒绝插入，而不是静默失败
    const bool insertedWithoutTarget = dlg.insertReference(QStringLiteral("{9.none}"));
    if (insertedWithoutTarget)
        QFAIL("没有任何参数编辑框被编辑过时不应报告插入成功");

    // 拒绝必须在现场说得出原因：提示标签由 objectName 定位（不靠布局顺序），
    // 「没有目标」和「有目标但那个控件不吃引用」是两句话，混成一句等于没告诉用户下一步做什么。
    auto *hint = dlg.findChild<QLabel *>(QStringLiteral("paramHintLabel"));
    QVERIFY2(hint != nullptr, "未找到参数提示标签（objectName=paramHintLabel）");
    QCOMPARE(hint->text(), QStringLiteral("请先点一下要插入的参数输入框，再选择变量引用"));

    // 模拟该编辑框获得焦点（不 show 窗口也能派发焦点事件）
    QFocusEvent focusIn(QEvent::FocusIn);
    QApplication::sendEvent(edit, &focusIn);

    dlg.setVariableReferenceProvider([]() {
        return QStringList{QStringLiteral("{3.foregroundPixels}"),
                           QStringLiteral("{global.triggerCount}")};
    });
    auto *menu = dlg.findChild<QMenu *>(QStringLiteral("varRefMenu"));
    QVERIFY2(menu != nullptr, "未找到变量引用菜单");
    QCOMPARE(menu->actions().size(), 2);
    QCOMPARE(menu->actions().at(0)->text(), QStringLiteral("{3.foregroundPixels}"));

    // 触发第一个菜单项 → 引用插入到光标处（成为下游可解析的表达式）
    menu->actions().at(0)->trigger();
    QCOMPARE(edit->text(), QStringLiteral("阈值={3.foregroundPixels}"));

    // 无可用变量时给出不可点的提示项（避免空菜单让用户以为坏了）
    dlg.setVariableReferenceProvider([]() { return QStringList(); });
    QCOMPARE(menu->actions().size(), 1);
    QVERIFY2(!menu->actions().at(0)->isEnabled(), "空列表提示项应不可点击");

    // ── U-21：数值型参数（QDoubleSpinBox）拿到引用时，调用方要走「有目标但被拒」那一句话 ──
    // 它内嵌的 qt_spinbox_lineedit 会把自己的校验器先跑一遍，引用串当场被回退，
    // 所以 insertReferenceInto 必须返回 false；若这里还报 true，用户看到的就是假成功。
    auto *spin = new QDoubleSpinBox(panel);
    spin->setRange(0, 1000);
    dlg.refreshParamHooks();
    QFocusEvent focusInSpin(QEvent::FocusIn);
    QApplication::sendEvent(spin, &focusInSpin);

    const QString numericRef = QStringLiteral("{9.numeric}");
    const bool insertedIntoNumeric = dlg.insertReference(numericRef);
    if (insertedIntoNumeric)
        QFAIL("数值型参数不接受引用串，调用方不应报告插入成功");
    QCOMPARE(hint->text(), QStringLiteral("该参数不接受变量引用（只有文本框／多行文本可以插入）"));

    // 对照腿：同一个窗口里换成真能落字的编辑框，必须报成功、且提示里带着刚插入的那个引用。
    // 只断言「含引用串」而不是整句措辞——措辞可以改，「报成功的当次必须把落下去的引用回显出来」才是不变量。
    QFocusEvent focusInEdit(QEvent::FocusIn);
    QApplication::sendEvent(edit, &focusInEdit);
    QVERIFY2(dlg.insertReference(QStringLiteral("{9.text}")), "文本框应接受变量引用");
    QVERIFY2(hint->text().contains(QStringLiteral("{9.text}")),
             qPrintable(QStringLiteral("成功提示里没有回显被插入的引用：[%1]").arg(hint->text())));
}

// U-30（推进计划 §3.31）：编辑窗的「保存模板图像」按钮是教学的另一半——它自己写盘，
// 所以「写完留在匹配模式」这条口径在这个站点上必须单独钉一次：节点 execute 里的翻转
// 由 FeatureMatchTest 的落盘腿管，这里管的是用户真正会点的那个按钮。
// 用非空 templatePath 走免对话框分支 ⇒ 无桌面 CI 也能跑。
void ModuleEditorTest::testTeachingButtonLeavesMatchMode()
{
    QTemporaryDir dir;
    QVERIFY2(dir.isValid(), "临时目录建不出来，后面的断言无从谈起");

    cv::Mat canvas(400, 400, CV_8UC1, cv::Scalar(18));
    for (int i = 0; i < 128; i += 8) {
        cv::line(canvas, cv::Point(136, 136 + i), cv::Point(263, 136 + i), cv::Scalar(220), 2);
        cv::line(canvas, cv::Point(136 + i, 136), cv::Point(136 + i, 263), cv::Scalar(30), 2);
    }

    OpencvTemplateMatchNode node;
    node.init();
    node.setInputImage(OpencvUtil::matToImage(canvas));
    node.setParam(QStringLiteral("roiCenterCol"), 200.0);
    node.setParam(QStringLiteral("roiCenterRow"), 200.0);
    node.setParam(QStringLiteral("roiWidth"), 128.0);
    node.setParam(QStringLiteral("roiHeight"), 128.0);
    node.setParam(QStringLiteral("roiAngle"), 0.0);
    node.setParam(QStringLiteral("trainFromImage"), true);   // 用户这一轮要教学

    ModuleEditorDialog dlg(&node);
    QPushButton *saveBtn = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("保存模板图像")) {
            saveBtn = b;
            break;
        }
    }
    QVERIFY2(saveBtn != nullptr, "未找到「保存模板图像」按钮 ⇒ 本条腿的前提（那个按钮还在）已失效");
    QLabel *hint = dlg.findChild<QLabel *>(QStringLiteral("paramHintLabel"));
    QVERIFY2(hint != nullptr, "未找到提示标签（objectName=paramHintLabel）");

    const QString tpl = dir.filePath(QStringLiteral("tpl_button.png"));
    node.setParam(QStringLiteral("templatePath"), tpl);
    saveBtn->click();

    QVERIFY2(QFileInfo::exists(tpl), qPrintable(QStringLiteral("点按钮没有写出模板文件：") + tpl));
    const cv::Mat written = cv::imread(tpl.toStdString(), cv::IMREAD_GRAYSCALE);
    QVERIFY2(!written.empty(), "模板文件读不回像素");
    // 落盘的必须是 ROI 那块，而不是「随手存了张图」：尺寸对上，均值也得上。
    QVERIFY2(written.rows == 128 && written.cols == 128,
             qPrintable(QStringLiteral("模板尺寸不是 ROI 的 128×128：实际 %1×%2")
                        .arg(written.cols).arg(written.rows)));
    const double roiMean = cv::mean(canvas(cv::Rect(136, 136, 128, 128)))[0];
    QVERIFY2(std::abs(cv::mean(written)[0] - roiMean) <= 8.0,
             qPrintable(QStringLiteral("模板内容与 ROI 区域不符：均值 %1 vs %2")
                        .arg(cv::mean(written)[0]).arg(roiMean)));
    QVERIFY2(!node.getParam(QStringLiteral("trainFromImage")).toBool(),
             "按钮落盘成功后节点仍停在教学态 ⇒ 下一轮 execute 会重教并覆掉刚存的模板");
    QVERIFY2(hint->text().contains(tpl),
             qPrintable(QStringLiteral("成功提示没有回显落盘路径（现场无从确认存到哪）：") + hint->text()));

    // ── 负对照：写盘失败时不得翻回匹配模式（那时磁盘上没有可用模板，翻回去等于让节点下一轮平白判红）──
    // 让 imwrite 必然失败：把模板路径挂在一个「普通文件」下面，父目录建不出来。
    const QString blocker = dir.filePath(QStringLiteral("blocker.bin"));
    {
        QFile f(blocker);
        QVERIFY2(f.open(QIODevice::WriteOnly), "写失败腿的 blocker 文件建不出来");
        f.write("x");
    }
    const QString badPath = blocker + QStringLiteral("/tpl_bad.png");
    node.setParam(QStringLiteral("trainFromImage"), true);
    node.setParam(QStringLiteral("templatePath"), badPath);
    saveBtn->click();

    QVERIFY2(!QFileInfo::exists(badPath), qPrintable(QStringLiteral("本该写失败的模板竟然落盘了：") + badPath));
    QVERIFY2(node.getParam(QStringLiteral("trainFromImage")).toBool(),
             "模板写失败却翻回匹配模式 ⇒ 下一轮因找不到文件平白判红，真实原因（保存失败）被掩盖");
    QVERIFY2(hint->text().contains(QStringLiteral("失败")),
             qPrintable(QStringLiteral("写失败时现场提示应说「失败」，实际：") + hint->text()));
}

void ModuleEditorTest::testVmModuleWindowTabs()
{
    // VM 4.4 模块窗框架：4 个页签（基本参数 / 特征模板 / 运行参数 / 结果显示），
    // 输入端口只有 1 个。旧框架的 关于/输入参数/输出参数/ROI配置/参数面板/连线/工具特性 不得再出现。
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(80, 80),
                                      QStringLiteral("模板匹配"));
    QVERIFY(node);
    QCOMPARE(node->property("vfpNodeTypeId").toString(), QStringLiteral("OpencvTemplateMatchNode"));
    QCOMPARE(node->inputPorts().size(), 1);

    ModuleEditorDialog dlg(node);
    QTabWidget *tabs = dlg.findChild<QTabWidget *>(QStringLiteral("vmTabs"));
    QVERIFY2(tabs, "模块窗没有 VM 页签容器");
    QStringList names;
    for (int i = 0; i < tabs->count(); ++i)
        names << tabs->tabText(i);
    QStringList expected {QStringLiteral("基本参数"), QStringLiteral("特征模板"),
                          QStringLiteral("运行参数"), QStringLiteral("结果显示")};
    QCOMPARE(names, expected);
    // VM 轮廓匹配的固定结果判断行（数量/角度/尺度X/Y/分数/匹配点X/Y/匹配框X/Y）
    QTableWidget *judge = dlg.findChild<QTableWidget *>(QStringLiteral("templateJudgeTable"));
    QVERIFY2(judge, "模板匹配没有 VM 固定结果判断表");
    QCOMPARE(judge->rowCount(), 10);
    QCOMPARE(judge->columnCount(), 4);
    // VM 基本参数：输出掩膜开关 + ROI 区域类型/ROI 创建单选圆钮
    QVERIFY2(dlg.findChild<QCheckBox *>(QStringLiteral("outputMaskSwitch")),
             "缺少 VM 输出掩膜开关");
    QStringList radios;
    for (QRadioButton *r : dlg.findChildren<QRadioButton *>())
        radios << r->text();
    QVERIFY2(radios.contains(QStringLiteral("图形类型")) && radios.contains(QStringLiteral("图像类型")),
             qPrintable(QStringLiteral("缺少 ROI 区域类型单选：%1").arg(radios.join(QStringLiteral("、")))));
    QVERIFY2(radios.contains(QStringLiteral("绘制")) && radios.contains(QStringLiteral("继承")),
             qPrintable(QStringLiteral("缺少 ROI 创建单选：%1").arg(radios.join(QStringLiteral("、")))));

    // VM 基本参数的组顺序：图像输入 → ROI 区域订阅 → ROI区域 → 检测区域。
    // 之前订阅组被搬到 ROI 组下面，与 VM 截图不符（2026-11-04 现场对照）；
    // P1-8 起订阅组同时容纳「掩膜图像 / 屏蔽区」两个逻辑槽。
    QStringList groupOrder;
    for (int i = 0; i < tabs->widget(0)->layout()->count(); ++i) {
        if (auto *gb = qobject_cast<QGroupBox *>(tabs->widget(0)->layout()->itemAt(i)->widget()))
            groupOrder << gb->title();
    }
    const int iInput = groupOrder.indexOf(QStringLiteral("图像输入"));
    const int iSub = groupOrder.indexOf(QStringLiteral("ROI 区域订阅（掩膜图像 / 屏蔽区）"));
    const int iRoi = groupOrder.indexOf(QStringLiteral("ROI区域"));
    const int iDetect = groupOrder.indexOf(QStringLiteral("检测区域"));
    QVERIFY2(iInput >= 0 && iSub > iInput && iRoi > iSub && iDetect > iRoi,
             qPrintable(QStringLiteral("基本参数组顺序不是 VM 口径：%1")
                            .arg(groupOrder.join(QStringLiteral(" → ")))));
    // 「（参数修改后自动执行）」是全角括号，旧的半角前缀匹配漏隐藏（快照里仍可见）。
    for (QLabel *lb : dlg.findChildren<QLabel *>()) {
        if (lb->text().contains(QStringLiteral("参数修改后自动执行")))
            QVERIFY2(!lb->isVisibleTo(&dlg), "自动预览说明标签仍未隐藏");
    }

    // 标题按 VM：模块号 + 模块名
    QVERIFY2(dlg.windowTitle().startsWith(QString::number(node->moduleId())),
             qPrintable(QStringLiteral("标题不是模块号开头：%1").arg(dlg.windowTitle())));

    // 可选自检：设置 VFP_UI_SNAPSHOT 后把模块窗渲染成 PNG，供人工对照 VM 布局。
    const QString snapshot = qEnvironmentVariable("VFP_UI_SNAPSHOT");
    if (!snapshot.isEmpty()) {
        dlg.resize(520, 680);
        dlg.show();
        QTest::qWait(120);
        QVERIFY2(dlg.grab().save(snapshot), qPrintable(QStringLiteral("快照保存失败：%1").arg(snapshot)));
        // 特征模板页：训练入口是否显眼（VM：先框区域，再点训练）
        if (tabs->count() > 1) {
            tabs->setCurrentIndex(1);
            QTest::qWait(80);
            QVERIFY2(dlg.grab().save(snapshot + QStringLiteral(".feature.png")),
                     "特征模板页快照保存失败");
        }
        // 运行参数页：确认去掉 roiCol/roiRow 后没有空行/重复 ROI 字段
        if (tabs->count() > 2) {
            tabs->setCurrentIndex(2);
            QTest::qWait(80);
            QVERIFY2(dlg.grab().save(snapshot + QStringLiteral(".run.png")),
                     "运行参数页快照保存失败");
        }
    }

    // 可选自检：模板配置窗（图标工具条 + 右栏）
    const QString tmplSnapshot = qEnvironmentVariable("VFP_UI_SNAPSHOT_TMPL");
    if (!tmplSnapshot.isEmpty()) {
        TemplateConfigDialog cfg(qobject_cast<OpencvTemplateMatchNode *>(node));
        cfg.resize(1024, 720);
        cfg.show();
        QTest::qWait(120);
        QVERIFY2(cfg.grab().save(tmplSnapshot),
                 qPrintable(QStringLiteral("模板配置窗快照保存失败：%1").arg(tmplSnapshot)));
    }
}

// 现场问题（2026-11-04）：模块窗的「绘制」点了没反应——它操作的是本窗里已被隐藏的画布。
// 现在必须发出 templateRoiPickRequested（ROI 区域=模板框），由 MainWindow 在主画布上拾取；
// 检测区域的两个按钮发 searchRegionPickRequested（矩形/多边形）。
void ModuleEditorTest::testDrawRequestsMainCanvas()
{
    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("searchRegionCol"), 100);
    node.setParam(QStringLiteral("searchRegionRow"), 80);
    node.setParam(QStringLiteral("searchRegionWidth"), 200);
    node.setParam(QStringLiteral("searchRegionHeight"), 160);
    ModuleEditorDialog dlg(&node);

    QSignalSpy tmplSpy(&dlg, &ModuleEditorDialog::templateRoiPickRequested);
    QSignalSpy searchSpy(&dlg, &ModuleEditorDialog::searchRegionPickRequested);
    QSignalSpy coordSpy(&dlg, &ModuleEditorDialog::coordinatePickRequested);
    QComboBox *shape = dlg.findChild<QComboBox *>(QStringLiteral("roiShapeCombo"));
    QVERIFY2(shape, "ROI 区域缺少形状下拉（旋转矩形/矩形）");
    QCOMPARE(shape->count(), 2);

    QPushButton *drawBtn =
        dlg.findChild<QPushButton *>(QStringLiteral("templateRoiDrawButton"));
    QPushButton *boxBtn = nullptr;
    QPushButton *polyBtn = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("框选"))
            boxBtn = b;
        else if (b->text() == QStringLiteral("多边形"))
            polyBtn = b;
    }
    QVERIFY2(drawBtn, "ROI 区域没有「绘制」按钮 ⇒ 现场无从发起绘制");
    QVERIFY2(boxBtn && polyBtn, "检测区域没有「框选/多边形」绘制入口");

    // ROI 区域：默认旋转矩形 → 切换成矩形，两次都要发模板框拾取请求
    drawBtn->click();
    QCOMPARE(tmplSpy.count(), 1);
    QCOMPARE(tmplSpy.at(0).at(1).toBool(), true);   // 旋转矩形
    shape->setCurrentIndex(1);                      // 矩形
    drawBtn->click();
    QCOMPARE(tmplSpy.count(), 2);
    QCOMPARE(tmplSpy.at(1).at(1).toBool(), false);

    // 检测区域：矩形 / 多边形
    boxBtn->click();
    QCOMPARE(searchSpy.count(), 1);
    QCOMPARE(searchSpy.at(0).at(1).toBool(), false);
    polyBtn->click();
    QCOMPARE(searchSpy.count(), 2);
    QCOMPARE(searchSpy.at(1).at(1).toBool(), true);

    // VM 同款：每个检测区域输入框右侧的取点按钮（0=左列 1=上行 2=宽度 3=高度）
    QToolButton *pickWidth = dlg.findChild<QToolButton *>(QStringLiteral("searchPick2"));
    QVERIFY2(pickWidth, "检测区域「宽度」缺少图像取点按钮");
    pickWidth->click();
    QCOMPARE(coordSpy.count(), 1);
    QCOMPARE(coordSpy.at(0).at(1).toInt(), 2);
}

// 画布拾取 → 参数写回（与 UI 信号链互补）：直接调控制器，钉住
//   ① ROI 区域绘制写回模板框且**不自动训练**（VM：先框区域，再点训练）；
//   ② 检测区域矩形/多边形写回 searchRegion*，多边形优先。
void ModuleEditorTest::testCanvasPickWritesRegionWithoutTraining()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(80, 80),
                                      QStringLiteral("模板匹配"));
    QVERIFY(node);
    OpencvTemplateMatchNode *tmpl = qobject_cast<OpencvTemplateMatchNode *>(node);
    QVERIFY(tmpl);

    HalconWindow view;
    ImageDisplayController controller(&view, nullptr);

    // ① ROI 区域（模板框）：旋转矩形绘制后只写 roi* 参数，训练必须仍为 false
    QVERIFY(controller.startTemplateRoiPick(node, /*rotatedRect=*/true));
    RoiShape roi;
    roi.type = RoiType::RotatedRect;
    roi.p1 = QPointF(200.0, 160.0);
    roi.width = 120.0;
    roi.height = 90.0;
    roi.angleDeg = 0.0;
    QVERIFY(controller.writeRoiToNode(roi) != nullptr);
    QCOMPARE(tmpl->getParam(QStringLiteral("roiWidth")).toInt(), 120);
    QCOMPARE(tmpl->getParam(QStringLiteral("roiHeight")).toInt(), 90);
    QVERIFY2(!tmpl->getParam(QStringLiteral("trainFromImage")).toBool(),
             "框完 ROI 自动进入训练态 ⇒ 用户会以为「训练模板」按钮是摆设");

    // ② 检测区域：矩形 → 4 个 searchRegion 参数 + 清掉旧多边形
    QVERIFY(controller.startSearchRegionPick(node, /*polygon=*/false));
    RoiShape rect;
    rect.type = RoiType::Rect;
    rect.p1 = QPointF(40.0, 30.0);
    rect.p2 = QPointF(240.0, 190.0);
    QVERIFY(controller.writeRoiToNode(rect) != nullptr);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionCol")).toInt(), 40);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionRow")).toInt(), 30);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionWidth")).toInt(), 200);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionHeight")).toInt(), 160);
    QVERIFY(tmpl->getParam(QStringLiteral("searchRegionPolygon")).toString().isEmpty());

    // ③ 单字段取点：宽度/高度按当前左列/上行计算
    QVERIFY(controller.startCoordinatePick(node, 2));   // 宽度
    RoiShape pointW;
    pointW.type = RoiType::Point;
    pointW.p1 = QPointF(250.0, 100.0);
    QVERIFY(controller.writeRoiToNode(pointW) != nullptr);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionWidth")).toInt(), 210);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionCol")).toInt(), 40);

    QVERIFY(controller.startCoordinatePick(node, 3));   // 高度
    RoiShape pointH;
    pointH.type = RoiType::Point;
    pointH.p1 = QPointF(100.0, 200.0);
    QVERIFY(controller.writeRoiToNode(pointH) != nullptr);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionHeight")).toInt(), 170);

    // ③b 单字段取点反向：点在左/上方时左列/上行一起挪过去，宽高仍为正
    QVERIFY(controller.startCoordinatePick(node, 2));   // 宽度
    RoiShape pointWLeft;
    pointWLeft.type = RoiType::Point;
    pointWLeft.p1 = QPointF(10.0, 100.0);
    QVERIFY(controller.writeRoiToNode(pointWLeft) != nullptr);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionCol")).toInt(), 10);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionWidth")).toInt(), 30);

    QVERIFY(controller.startCoordinatePick(node, 3));   // 高度
    RoiShape pointHUp;
    pointHUp.type = RoiType::Point;
    pointHUp.p1 = QPointF(100.0, 5.0);
    QVERIFY(controller.writeRoiToNode(pointHUp) != nullptr);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionRow")).toInt(), 5);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionHeight")).toInt(), 25);

    // ④ 检测区域：多边形 → 写点串，矩形宽高归零（多边形优先于矩形）
    QVERIFY(controller.startSearchRegionPick(node, /*polygon=*/true));
    RoiShape poly;
    poly.type = RoiType::Polygon;
    poly.points = {QPointF(20.0, 20.0), QPointF(220.0, 40.0), QPointF(120.0, 200.0)};
    QVERIFY(controller.writeRoiToNode(poly) != nullptr);
    QVERIFY(!tmpl->getParam(QStringLiteral("searchRegionPolygon")).toString().isEmpty());
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionWidth")).toInt(), 0);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionHeight")).toInt(), 0);

    // ④b 多边形后单字段取点：写矩形参数同时清掉旧多边形（多边形优先，否则新矩形被遮掉）
    QVERIFY(controller.startCoordinatePick(node, 2));   // 宽度
    RoiShape pointWAfterPoly;
    pointWAfterPoly.type = RoiType::Point;
    pointWAfterPoly.p1 = QPointF(60.0, 100.0);
    QVERIFY(controller.writeRoiToNode(pointWAfterPoly) != nullptr);
    QVERIFY2(tmpl->getParam(QStringLiteral("searchRegionPolygon")).toString().isEmpty(),
             "单字段取点写矩形后旧多边形未清除");
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionCol")).toInt(), 10);
    QCOMPARE(tmpl->getParam(QStringLiteral("searchRegionWidth")).toInt(), 50);

    // ⑤ ROI 级屏蔽区：主画布每画一块追加到 maskRegionPolygon（';' 分隔，不覆盖旧块）
    QVERIFY(controller.startMaskRegionPick(node));
    RoiShape maskOne;
    maskOne.type = RoiType::Polygon;
    maskOne.points = {QPointF(10.0, 10.0), QPointF(110.0, 10.0), QPointF(60.0, 90.0)};
    QVERIFY(controller.writeRoiToNode(maskOne) != nullptr);
    const QString firstMask = tmpl->getParam(QStringLiteral("maskRegionPolygon")).toString();
    QVERIFY2(firstMask.contains(QStringLiteral("10,10")),
             qPrintable(QStringLiteral("屏蔽区没有写回 maskRegionPolygon：%1").arg(firstMask)));
    QVERIFY(controller.startMaskRegionPick(node));
    RoiShape maskTwo;
    maskTwo.type = RoiType::Polygon;
    maskTwo.points = {QPointF(200.0, 200.0), QPointF(300.0, 200.0), QPointF(250.0, 280.0)};
    QVERIFY(controller.writeRoiToNode(maskTwo) != nullptr);
    const QString bothMasks = tmpl->getParam(QStringLiteral("maskRegionPolygon")).toString();
    QVERIFY2(bothMasks.contains(QLatin1Char(';')) && bothMasks.contains(QStringLiteral("200,200")),
             qPrintable(QStringLiteral("第二块屏蔽区没有追加：%1").arg(bothMasks)));
}

// OP-062：ROI 模式互斥与取消无污染——屏蔽区绘制中切检测区域/取消选择后，
// 后续多边形不得继续写旧节点；结束掩膜编辑后画布不得残留掩膜叠加。
void ModuleEditorTest::testRoiModeSwitchAndCancelLeaveNoStaleTarget()
{
    FlowScene scene;
    NodeBase *tmplNode = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(80, 80),
                                          QStringLiteral("模板匹配"));
    QVERIFY(tmplNode);
    HalconWindow view;
    ImageDisplayController controller(&view, nullptr);

    // ① 屏蔽区绘制中切到「主画布编辑：搜索区域」
    QVERIFY(controller.startMaskRegionPick(tmplNode));
    QVERIFY(controller.showNodeSearchRegion(tmplNode));
    RoiShape poly;
    poly.type = RoiType::Polygon;
    poly.points = {QPointF(20.0, 20.0), QPointF(120.0, 20.0), QPointF(70.0, 90.0)};
    QVERIFY(controller.writeRoiToNode(poly) == tmplNode);
    QVERIFY2(tmplNode->getParam(QStringLiteral("maskRegionPolygon")).toString().isEmpty(),
             "切到检测区域编辑后仍把多边形写回旧屏蔽区");
    QVERIFY(!tmplNode->getParam(QStringLiteral("searchRegionPolygon")).toString().isEmpty());

    // ② 屏蔽区绘制中取消选择（showNodeGeometry(nullptr)）：后续多边形不得再落旧节点
    QVERIFY(controller.startMaskRegionPick(tmplNode));
    controller.showNodeGeometry(nullptr);
    QVERIFY2(controller.writeRoiToNode(poly) == nullptr,
             "取消选择后仍把多边形写回上一节点");
    QVERIFY(tmplNode->getParam(QStringLiteral("maskRegionPolygon")).toString().isEmpty());
}

// OP-062：检测区域多边形优先于矩形——主画布选中/勾选搜索区域时显示多边形且不给句柄；
// 关闭搜索区域编辑仍可回到模板框。
void ModuleEditorTest::testCanvasSearchRegionPolygonDisplay()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(80, 80),
                                      QStringLiteral("模板匹配"));
    QVERIFY(node);
    node->setParam(QStringLiteral("searchRegionPolygon"),
                   QStringLiteral("10,10 120,10 60,90"));
    node->setParam(QStringLiteral("searchRegionCol"), 0);
    node->setParam(QStringLiteral("searchRegionRow"), 0);
    node->setParam(QStringLiteral("searchRegionWidth"), 0);
    node->setParam(QStringLiteral("searchRegionHeight"), 0);
    HalconWindow view;
    ImageDisplayController controller(&view, nullptr);

    QVERIFY(controller.showNodeGeometry(node, /*preferSearchRegion=*/true));
    QCOMPARE(view.roiShape().type, RoiType::Polygon);
    QCOMPARE(view.roiShape().points.size(), 3);
    QCOMPARE(view.roiShape().points.at(1), QPointF(120, 10));
    QVERIFY(!view.isRoiHandleEditEnabled());

    QVERIFY(controller.showNodeSearchRegion(node));
    QCOMPARE(view.roiShape().type, RoiType::Polygon);
    QCOMPARE(view.roiShape().points.size(), 3);
    QCOMPARE(view.roiShape().points.at(2), QPointF(60, 90));
    QVERIFY(!view.isRoiHandleEditEnabled());

    QVERIFY(controller.showNodeGeometry(node, /*preferSearchRegion=*/false));
    QVERIFY(view.roiShape().type != RoiType::Polygon);
    QVERIFY(view.isRoiHandleEditEnabled());
}

// OP-062：模块窗「编辑：搜索区域」与主画布/执行口径一致——多边形优先于矩形，
// 即使矩形参数同时有值（旧布局/手工编辑）也显示多边形且不给句柄。
void ModuleEditorTest::testSearchRegionEditTargetPrefersPolygon()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(80, 80),
                                      QStringLiteral("模板匹配"));
    QVERIFY(node);
    node->setParam(QStringLiteral("searchRegionPolygon"),
                   QStringLiteral("10,10 120,10 60,90"));
    node->setParam(QStringLiteral("searchRegionCol"), 10);
    node->setParam(QStringLiteral("searchRegionRow"), 20);
    node->setParam(QStringLiteral("searchRegionWidth"), 200);
    node->setParam(QStringLiteral("searchRegionHeight"), 100);
    ModuleEditorDialog dlg(node);
    HalconWindow *view = dlg.findChild<HalconWindow *>();
    QVERIFY2(view, "模块窗缺少画布视图");
    QToolButton *targetSearch = nullptr;
    for (QToolButton *b : dlg.findChildren<QToolButton *>()) {
        if (b->text() == QStringLiteral("编辑：搜索区域")) {
            targetSearch = b;
            break;
        }
    }
    QVERIFY2(targetSearch, "模块窗缺少「编辑：搜索区域」按钮");
    targetSearch->click();
    QCOMPARE(view->roiShape().type, RoiType::Polygon);
    QCOMPARE(view->roiShape().points.size(), 3);
    QCOMPARE(view->roiShape().points.at(2), QPointF(60, 90));
    QVERIFY(!view->isRoiHandleEditEnabled());
}

// OP-062：掩膜编辑结束/切换后画布不得残留上一节点的掩膜叠加（取消无污染）。
void ModuleEditorTest::testMaskEditStopClearsOverlay()
{
    HalconWindow view;
    QImage img(32, 32, QImage::Format_Grayscale8);
    img.fill(200);
    view.setQImage(img);
    OpencvBlobNode blob;
    ImageDisplayController maskCtrl(&view, nullptr);
    QVERIFY(maskCtrl.startMaskEdit(&blob));
    QVERIFY(maskCtrl.maskEditActive());
    QVERIFY(!view.maskImage().isNull());
    maskCtrl.stopMaskEdit();
    QVERIFY(!maskCtrl.maskEditActive());
    QVERIFY2(view.maskImage().isNull(), "结束掩膜编辑后画布残留上一节点掩膜叠加");
}

// 模板配置工具条的撤销/重做：形状落下一块 → 撤销回到空 → 重做恢复。
// VM 工具条这两个按钮是活的，旧版一直置灰。
void ModuleEditorTest::testTemplateConfigUndoRedo()
{
    OpencvTemplateMatchNode node;
    node.init();
    TemplateConfigDialog cfg(&node);

    QPushButton *undoBtn = nullptr;
    QPushButton *redoBtn = nullptr;
    for (QPushButton *b : cfg.findChildren<QPushButton *>()) {
        if (b->toolTip() == QStringLiteral("撤销"))
            undoBtn = b;
        else if (b->toolTip() == QStringLiteral("重做"))
            redoBtn = b;
    }
    QVERIFY2(undoBtn && redoBtn, "模板配置工具条缺少撤销/重做按钮");
    QVERIFY2(!undoBtn->isEnabled(), "没有历史时撤销应置灰");
    QVERIFY2(!redoBtn->isEnabled(), "没有历史时重做应置灰");

    RoiShape rect;
    rect.type = RoiType::Rect;
    rect.p1 = QPointF(10, 10);
    rect.p2 = QPointF(70, 60);
    QVERIFY(QMetaObject::invokeMethod(&cfg, "onRoiEdited", Qt::DirectConnection,
                                      Q_ARG(RoiShape, rect)));
    QVERIFY2(undoBtn->isEnabled(), "落下一块形状后撤销应可用");

    QVERIFY(QMetaObject::invokeMethod(&cfg, "onUndo", Qt::DirectConnection));
    QVERIFY2(!undoBtn->isEnabled(), "撤销回初始状态后撤销应再次置灰");
    QVERIFY2(redoBtn->isEnabled(), "撤销后重做应可用");

    QVERIFY(QMetaObject::invokeMethod(&cfg, "onRedo", Qt::DirectConnection));
    QVERIFY2(undoBtn->isEnabled(), "重做恢复后撤销应再次可用");
    QVERIFY2(!redoBtn->isEnabled(), "重做到栈顶后重做应置灰");
}

// 纯页签窗（VM 口径）：所有算子都不再有内置图像区/工具条；
// 通用 ROI/掩膜入口只发请求，实际绘制由主画布承接。
void ModuleEditorTest::testAllModuleWindowsArePureTabs()
{
    FlowScene scene;
    NodeBase *crop = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(80, 80),
                                      QStringLiteral("ROI裁剪"));
    QVERIFY(crop);
    ModuleEditorDialog dlg(crop);
    QTabWidget *tabs = dlg.findChild<QTabWidget *>(QStringLiteral("vmTabs"));
    QVERIFY2(tabs, "所有算子都应有 VM 四页签框架（非模板为三页）");
    QCOMPARE(tabs->count(), 3);
    QWidget *toolbarHost = dlg.findChild<QWidget *>(QStringLiteral("moduleToolbarHost"));
    QVERIFY2(toolbarHost && toolbarHost->isHidden(), "模块窗不应再显示顶部工具条");
    HalconWindow *view = dlg.findChild<HalconWindow *>();
    QVERIFY2(view && view->isHidden(), "模块窗不应再内置图像区");

    QPushButton *drawBtn = dlg.findChild<QPushButton *>(QStringLiteral("genericRoiDrawButton"));
    QVERIFY2(drawBtn, "有几何 ROI 的算子应出现「ROI区域/绘制」入口");
    QSignalSpy geoSpy(&dlg, &ModuleEditorDialog::geometryPickRequested);
    drawBtn->click();
    QCOMPARE(geoSpy.count(), 1);

    // 可选自检：非模板窗纯页签快照（人工对照 VM 布局）
    const QString snap = qEnvironmentVariable("VFP_UI_SNAPSHOT_PURETAB");
    if (!snap.isEmpty())
        QVERIFY2(dlg.grab().save(snap), qPrintable(QStringLiteral("快照保存失败：%1").arg(snap)));

    // 掩膜：二值化支持 editMask，模块窗只发主画布编辑请求
    NodeBase *thr = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(320, 80),
                                     QStringLiteral("二值化"));
    QVERIFY(thr);
    ModuleEditorDialog maskDlg(thr);
    QPushButton *maskBtn = maskDlg.findChild<QPushButton *>(QStringLiteral("genericMaskEditButton"));
    QVERIFY2(maskBtn, "支持掩膜的算子应出现「掩膜/编辑掩膜」入口");
    QSignalSpy maskSpy(&maskDlg, &ModuleEditorDialog::maskEditRequested);
    maskBtn->click();
    QCOMPARE(maskSpy.count(), 1);

    // 二值化类型切换 → 只显示该类型自己的参数（VM 各类型参数分组）
    QComboBox *typeCombo = maskDlg.findChild<QComboBox *>(QStringLiteral("binaryType"));
    QSpinBox *lowSpin = maskDlg.findChild<QSpinBox *>(QStringLiteral("lowThreshold"));
    QSpinBox *kwSpin = maskDlg.findChild<QSpinBox *>(QStringLiteral("kernelWidth"));
    QVERIFY2(typeCombo && lowSpin && kwSpin, "二值化运行参数控件缺失");
    QVERIFY2(lowSpin->isHidden(), "默认均值二值化不应显示硬阈值参数");
    QVERIFY2(!kwSpin->isHidden(), "默认均值二值化应显示滤波核参数");
    typeCombo->setCurrentIndex(0);   // 硬阈值二值化
    QApplication::processEvents();
    QVERIFY2(!lowSpin->isHidden(), "硬阈值二值化应显示低阈值");
    QVERIFY2(kwSpin->isHidden(), "硬阈值二值化不应显示均值滤波核");

    const QString binarySnap = qEnvironmentVariable("VFP_UI_SNAPSHOT_BINARY");
    if (!binarySnap.isEmpty())
        QVERIFY2(maskDlg.grab().save(binarySnap),
                 qPrintable(QStringLiteral("快照保存失败：%1").arg(binarySnap)));
    const QString binaryRunSnap = qEnvironmentVariable("VFP_UI_SNAPSHOT_BINARY_RUN");
    if (!binaryRunSnap.isEmpty()) {
        if (QTabWidget *maskTabs = maskDlg.findChild<QTabWidget *>(QStringLiteral("vmTabs")))
            maskTabs->setCurrentIndex(1);   // 运行参数页
        QApplication::processEvents();
        QVERIFY2(maskDlg.grab().save(binaryRunSnap),
                 qPrintable(QStringLiteral("快照保存失败：%1").arg(binaryRunSnap)));
    }
}

// 2026-11-06：VM「结果显示 → 图像显示/文本显示」真正作用到画布叠加层。
// 老工程没有 resImage*/resText* 键时保持旧语义；一旦配置，颜色/透明度/线宽/四角文本都要生效。
void ModuleEditorTest::testResultOverlayUsesDisplayConfig()
{
    OpencvPixelStatsNode node;
    node.init();
    node.setParam(QStringLiteral("minGray"), 3.0);
    node.setParam(QStringLiteral("maxGray"), 40.0);
    node.setParam(QStringLiteral("meanGray"), 12.5);
    node.setParam(QStringLiteral("moduleStatus"), true);

    node.setParam(QStringLiteral("resImageColor"), QStringLiteral("#FF0000"));
    node.setParam(QStringLiteral("resImageOpacity"), 40);
    node.setParam(QStringLiteral("resImageLineWidth"), 5);
    node.setParam(QStringLiteral("resShowText"), true);
    node.setParam(QStringLiteral("resTextContent"),
                  QStringLiteral("{module}|{status}|{meanGray}"));
    node.setParam(QStringLiteral("resTextColor"), QStringLiteral("#00FF00"));
    node.setParam(QStringLiteral("resTextFontSize"), 20);
    node.setParam(QStringLiteral("resTextOpacity"), 60);
    node.setParam(QStringLiteral("resTextPosition"), 3);

    MeasureResult line;
    line.valid = true;
    line.type = QStringLiteral("line");
    line.point1 = QPointF(10.0, 20.0);
    line.point2 = QPointF(110.0, 120.0);
    auto data = QSharedPointer<DataObject>::create();
    data->setMeasureResult(line);
    node.setOutputData(0, data);

    HalconWindow view;
    ImageDisplayController controller(&view, nullptr);
    // 执行器推送的结果快照：{elapsed} 只存在于 vars（节点参数表没有 elapsedMs）
    controller.setResultVarsProvider([](NodeBase *n) {
        QVariantMap vars;
        vars.insert(QStringLiteral("meanGray"), 12.5);
        vars.insert(QStringLiteral("elapsedMs"), 21.0);
        if (n)
            vars.insert(QStringLiteral("moduleStatus"),
                        n->getParam(QStringLiteral("moduleStatus")));
        return vars;
    });

    const QVector<OverlayShape> shapes = controller.collectOverlayFromNode(&node);
    const OverlayShape *lineShape = nullptr;
    const OverlayShape *textShape = nullptr;
    for (const OverlayShape &s : shapes) {
        if (s.type == OverlayShape::Type::Line)
            lineShape = &s;
        else if (s.type == OverlayShape::Type::Text && s.textPosition >= 0)
            textShape = &s;
    }
    QVERIFY2(lineShape != nullptr, "结果线没有生成叠加图元");
    QCOMPARE(lineShape->color, QColor(255, 0, 0));   // 「叠加颜色」
    QCOMPARE(lineShape->lineWidth, 5);               // 「线宽」
    QCOMPARE(lineShape->opacity, 40);                // 「透明度」

    QVERIFY2(textShape != nullptr, "文本显示未生成四角文本图元");
    QCOMPARE(textShape->textPosition, 3);            // 「位置」= 右下
    QCOMPARE(textShape->fontSize, 20);               // 「字号」
    QCOMPARE(textShape->opacity, 60);                // 「透明度」
    QCOMPARE(textShape->color, QColor(0, 255, 0));   // 「颜色」
    // {module}/{status}/{meanGray}：meanGray 按 resultDisplayFields 的 2 位精度渲染
    QCOMPARE(textShape->text, QStringLiteral("灰度统计|OK|12.50"));

    // {elapsed} 从执行器快照解析（节点参数表没有 elapsedMs，只能走 vars）
    node.setParam(QStringLiteral("resTextContent"), QStringLiteral("{elapsed}ms"));
    const QVector<OverlayShape> timed = controller.collectOverlayFromNode(&node);
    const OverlayShape *timedText = nullptr;
    for (const OverlayShape &s : timed) {
        if (s.type == OverlayShape::Type::Text && s.textPosition >= 0)
            timedText = &s;
    }
    QVERIFY(timedText != nullptr);
    QCOMPARE(timedText->text, QStringLiteral("21ms"));

    // P2-6：OK颜色/NG颜色 按模块状态取色（老工程只有 resTextColor 时仍走上面的回退）
    node.setParam(QStringLiteral("resTextContent"), QStringLiteral("{status}"));
    node.setParam(QStringLiteral("resTextColorOk"), QStringLiteral("#00FF00"));
    node.setParam(QStringLiteral("resTextColorNg"), QStringLiteral("#FF0000"));
    node.setParam(QStringLiteral("moduleStatus"), false);
    const QVector<OverlayShape> ngShapes = controller.collectOverlayFromNode(&node);
    const OverlayShape *ngText = nullptr;
    for (const OverlayShape &s : ngShapes) {
        if (s.type == OverlayShape::Type::Text && s.textPosition >= 0)
            ngText = &s;
    }
    QVERIFY2(ngText != nullptr, "NG 状态文本缺失");
    QCOMPARE(ngText->text, QStringLiteral("NG"));
    QCOMPARE(ngText->color, QColor(255, 0, 0));   // NG颜色

    // P2-6：位置X/位置Y 生效时按图像坐标锚定（textPosition=-1 复用 p1 分支）
    node.setParam(QStringLiteral("resTextPosX"), 30.0);
    node.setParam(QStringLiteral("resTextPosY"), 40.0);
    const QVector<OverlayShape> xyShapes = controller.collectOverlayFromNode(&node);
    const OverlayShape *xyText = nullptr;
    for (const OverlayShape &s : xyShapes) {
        if (s.type == OverlayShape::Type::Text && s.p1 == QPointF(30.0, 40.0))
            xyText = &s;
    }
    QVERIFY2(xyText != nullptr, "位置X/Y 未生效");
    QCOMPARE(xyText->textPosition, -1);           // 按 p1 锚点，而非四角预设

    // 取消「显示结果图像」：结果图元整体不再绘制（灰度统计没有 ROI 参照，叠加应为空）
    node.setParam(QStringLiteral("resShowImage"), false);
    QVERIFY2(controller.collectOverlayFromNode(&node).isEmpty(),
             "关闭「显示结果图像」后仍在画结果图元");
}

// P2-6：文本显示 UI 的 OK/NG 双色 + 位置 X/Y 必须写回参数；选四角预设时清掉 X/Y，
// 否则 X/Y 会静默压过预设（用户会以为下拉没生效）。
void ModuleEditorTest::testResultTextOkNgAndXyControls()
{
    OpencvPixelStatsNode node;
    node.init();
    ModuleEditorDialog dlg(&node);
    auto *okBtn = dlg.findChild<QPushButton *>(QStringLiteral("resultTextOkBtn"));
    auto *ngBtn = dlg.findChild<QPushButton *>(QStringLiteral("resultTextNgBtn"));
    auto *posX = dlg.findChild<QDoubleSpinBox *>(QStringLiteral("resultTextPosXSpin"));
    auto *posY = dlg.findChild<QDoubleSpinBox *>(QStringLiteral("resultTextPosYSpin"));
    auto *posCombo = dlg.findChild<QComboBox *>(QStringLiteral("resultTextPosCombo"));
    QVERIFY2(okBtn != nullptr, "未找到 OK 颜色按钮 resultTextOkBtn");
    QVERIFY2(ngBtn != nullptr, "未找到 NG 颜色按钮 resultTextNgBtn");
    QVERIFY2(posX != nullptr && posY != nullptr, "未找到位置 X/Y 输入框");
    QVERIFY2(posCombo != nullptr, "未找到位置预设下拉");
    QCOMPARE(posX->value(), -1.0);   // 默认用四角预设
    QCOMPARE(posY->value(), -1.0);

    posX->setValue(25.0);
    posY->setValue(35.0);
    QCOMPARE(node.getParam(QStringLiteral("resTextPosX")).toDouble(), 25.0);
    QCOMPARE(node.getParam(QStringLiteral("resTextPosY")).toDouble(), 35.0);

    posCombo->setCurrentIndex(2);
    QCOMPARE(posX->value(), -1.0);
    QCOMPARE(posY->value(), -1.0);
    QCOMPARE(node.getParam(QStringLiteral("resTextPosX")).toDouble(), -1.0);
    QCOMPARE(node.getParam(QStringLiteral("resTextPosY")).toDouble(), -1.0);
    QCOMPARE(node.getParam(QStringLiteral("resTextPosition")).toInt(), 2);
}

// 2026-11-06：非模板模块窗的「结果显示」页改按 resultDisplayFields() 渲染，
// 与运行界面结果表同字段/名称/单位/精度；具名输出端口只在没有结果规范时兜底。
void ModuleEditorTest::testModuleResultPageUsesResultFields()
{
    OpencvPixelStatsNode node;
    node.init();
    node.setParam(QStringLiteral("minGray"), 3.0);
    node.setParam(QStringLiteral("maxGray"), 40.0);
    node.setParam(QStringLiteral("meanGray"), 12.5);
    node.setParam(QStringLiteral("moduleStatus"), true);

    ModuleEditorDialog dlg(&node);
    QTableWidget *table = dlg.findChild<QTableWidget *>(QStringLiteral("moduleResultTable"));
    QVERIFY2(table != nullptr, "模块窗缺少结果表（objectName=moduleResultTable）");
    QCOMPARE(table->columnCount(), 4);
    QCOMPARE(table->horizontalHeaderItem(0)->text(), QStringLiteral("结果项"));
    QCOMPARE(table->horizontalHeaderItem(2)->text(), QStringLiteral("单位"));

    auto findRow = [table](const QString &label) {
        for (int r = 0; r < table->rowCount(); ++r) {
            if (table->item(r, 0) && table->item(r, 0)->text() == label)
                return r;
        }
        return -1;
    };
    const int statusRow = findRow(QStringLiteral("模块状态"));
    QVERIFY2(statusRow >= 0, "结果表没有「模块状态」行 ⇒ 仍在按具名输出渲染");
    // 未执行时参数表里即使已有 moduleStatus/meanGray，也不得显示成 OK / 12.50
    QCOMPARE(table->item(statusRow, 1)->text(), QStringLiteral("-"));
    QCOMPARE(table->item(statusRow, 3)->text(), QStringLiteral("尚未执行"));

    const int meanRow = findRow(QStringLiteral("平均灰度"));
    QVERIFY2(meanRow >= 0, "结果表缺少算子声明的「平均灰度」字段");
    QCOMPARE(table->item(meanRow, 1)->text(), QStringLiteral("-"));
    QCOMPARE(table->item(meanRow, 3)->text(), QStringLiteral("尚未执行"));

    // 耗时由执行器统一推送，模块窗不得再自行编造数值
    const int elapsedRow = findRow(QStringLiteral("耗时"));
    QVERIFY2(elapsedRow >= 0, "结果表缺少「耗时」行");
    QCOMPARE(table->item(elapsedRow, 1)->text(), QStringLiteral("-"));
    QCOMPARE(table->item(elapsedRow, 2)->text(), QStringLiteral("ms"));

    // 禁用执行只置 hasExecuted，不跑算法，便于核对“执行后才展示结果字段”
    node.setEnabled(false);
    QVERIFY(node.execute());
    QVERIFY(node.hasExecuted());
    dlg.reloadFromNode();

    const int statusRowAfter = findRow(QStringLiteral("模块状态"));
    QVERIFY(statusRowAfter >= 0);
    QCOMPARE(table->item(statusRowAfter, 1)->text(), QStringLiteral("OK"));
    QCOMPARE(table->item(statusRowAfter, 3)->text(), QStringLiteral("有结果"));

    const int meanRowAfter = findRow(QStringLiteral("平均灰度"));
    QVERIFY(meanRowAfter >= 0);
    QCOMPARE(table->item(meanRowAfter, 1)->text(), QStringLiteral("12.50"));   // 字段精度 2 位
    QCOMPARE(table->item(meanRowAfter, 3)->text(), QStringLiteral("有结果"));
}

void ModuleEditorTest::testFailedResultDoesNotShowSilentZero()
{
    OpencvPixelStatsNode node;
    node.init();
    QVERIFY(!node.execute());
    QVERIFY(node.hasExecuted());
    QVERIFY(!node.executionSuccess());

    ModuleEditorDialog dlg(&node);
    dlg.reloadFromNode();
    QTableWidget *table = dlg.findChild<QTableWidget *>(QStringLiteral("moduleResultTable"));
    QVERIFY(table != nullptr);

    auto findRow = [table](const QString &label) {
        for (int r = 0; r < table->rowCount(); ++r) {
            if (table->item(r, 0) && table->item(r, 0)->text() == label)
                return r;
        }
        return -1;
    };
    const int statusRow = findRow(QStringLiteral("模块状态"));
    QVERIFY(statusRow >= 0);
    QCOMPARE(table->item(statusRow, 1)->text(), QStringLiteral("NG"));

    const int minRow = findRow(QStringLiteral("最小灰度"));
    QVERIFY(minRow >= 0);
    QCOMPARE(table->item(minRow, 1)->text(), QStringLiteral("-"));
    QCOMPARE(table->item(minRow, 3)->text(), QStringLiteral("尚未产生"));

    const int failRow = findRow(QStringLiteral("失败原因"));
    QVERIFY(failRow >= 0);
    QVERIFY(table->item(failRow, 1)->text().contains(QStringLiteral("输入图像")));
}

void ModuleEditorTest::testCancelKeepsRuntimeResultStatus()
{
    DelayNode node;
    node.init();
    ModuleEditorDialog dlg(&node);
    QVERIFY(node.execute());
    QVERIFY(node.executionSuccess());
    QCOMPARE(node.getParam(QStringLiteral("moduleStatus")).toBool(), true);

    dlg.reject();
    QCOMPARE(node.getParam(QStringLiteral("moduleStatus")).toBool(), true);
    QVERIFY(node.executionSuccess());

    dlg.reloadFromNode();
    QTableWidget *table = dlg.findChild<QTableWidget *>(QStringLiteral("moduleResultTable"));
    QVERIFY(table != nullptr);
    int statusRow = -1;
    for (int r = 0; r < table->rowCount(); ++r) {
        if (table->item(r, 0) && table->item(r, 0)->text() == QStringLiteral("模块状态"))
            statusRow = r;
    }
    QVERIFY(statusRow >= 0);
    QCOMPARE(table->item(statusRow, 1)->text(), QStringLiteral("OK"));
}

void ModuleEditorTest::testInvalidParamReferenceHintLocatedAtField()
{
    // OP-062：编辑期参数引用体检——无效的 {global.x} / {模块号.字段} 在字段上给出红框与原因提示，
    // 改回有效引用后提示清除；只做定位提示，不阻止编辑（执行期仍由 FlowExecutor 判红）。
    FlowScene scene;
    NodeBase *fmt = scene.createNode(NodeBase::SHAPE_ANALYSIS, QPointF(100, 100), QStringLiteral("N点标定"));
    NodeBase *other = scene.createNode(NodeBase::SHAPE_ANALYSIS, QPointF(300, 100), QStringLiteral("N点标定"));
    QVERIFY(fmt && other);
    QVERIFY(fmt->moduleId() != other->moduleId());
    QWidget *panel = fmt->createParamPanel();
    QVERIFY(panel);
    QLineEdit *edit = panel->findChild<QLineEdit *>(QStringLiteral("saveName"));
    QVERIFY2(edit, "N点标定节点应有 saveName 字符串参数编辑框");
    QVERIFY(!edit->property("vfpRefInvalid").toBool());

    // 不存在的全局变量 → 字段红框 + 原因
    edit->setText(QStringLiteral("{global.不存在的变量}"));
    QVERIFY2(edit->property("vfpRefInvalid").toBool(), "无效全局变量引用应标红");
    QVERIFY2(edit->styleSheet().contains(QStringLiteral("e05252")), qPrintable(edit->styleSheet()));
    QVERIFY2(edit->toolTip().contains(QStringLiteral("不存在的变量")), qPrintable(edit->toolTip()));

    // 不存在的模块号 → 字段红框 + 原因
    edit->setText(QStringLiteral("{9999.value}"));
    QVERIFY(edit->property("vfpRefInvalid").toBool());
    QVERIFY2(edit->toolTip().contains(QStringLiteral("9999")), qPrintable(edit->toolTip()));

    // 引用自身 → 判无效
    edit->setText(QStringLiteral("{%1.value}").arg(fmt->moduleId()));
    QVERIFY(edit->property("vfpRefInvalid").toBool());
    QVERIFY2(edit->toolTip().contains(QStringLiteral("自身")), qPrintable(edit->toolTip()));

    // 引用同场景其它模块 → 提示清除
    edit->setText(QStringLiteral("{%1.value}").arg(other->moduleId()));
    QVERIFY2(!edit->property("vfpRefInvalid").toBool(), qPrintable(edit->toolTip()));
    QVERIFY2(edit->styleSheet().isEmpty(), qPrintable(edit->styleSheet()));

    // 存在的全局变量 → 提示清除；删除变量后重新判无效
    GlobalVariableManager *gvm = GlobalVariableManager::instance();
    const QString varName = QStringLiteral("OP062计数");
    QVERIFY(gvm->addVariable(varName, GlobalVariableManager::IntType, 0));
    edit->setText(QStringLiteral("{global.%1}").arg(varName));
    QVERIFY2(!edit->property("vfpRefInvalid").toBool(), qPrintable(edit->toolTip()));
    QVERIFY(gvm->removeVariable(varName));
    edit->setText(QStringLiteral("{global.%1} ").arg(varName));
    QVERIFY2(edit->property("vfpRefInvalid").toBool(), "删除全局变量后引用应重新判无效");

    // 非参数引用花括号（如 {round.sequence}）不误报
    edit->setText(QStringLiteral("{round.sequence}"));
    QVERIFY2(!edit->property("vfpRefInvalid").toBool(), qPrintable(edit->toolTip()));
    delete panel;
}

// 复核（扫描清单「删除节点时脏编辑器继续执行」）：编辑器窗口可能比节点活得久。
// m_node 原是裸 NodeBase*，节点析构后指针仍非空 ⇒ 8 处 `if (!m_node)` 全部失效，
// 随后的 m_node->execute() / 参数读写直接踩已释放内存。改成 QPointer 后，
// 节点析构即自动置空，判空逻辑立刻生效。
void ModuleEditorTest::testEditorNodePointerClearsOnDelete()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(40, 40),
                                      QStringLiteral("OpenCV二值化"));
    QVERIFY2(node != nullptr, "无法创建测试节点");

    ModuleEditorDialog dlg(node);
    QVERIFY2(dlg.node() == node, "构造后应持有该节点");

    // 现场形态：删掉节点时模块配置窗还开着
    scene.removeNode(node);
    QVERIFY2(dlg.node() == nullptr,
             "节点删除后编辑器持有的节点必须自动置空（QPointer）；"
             "若仍非空，后续 m_node->execute() 就是 UAF");
}

// P0-5：模板匹配结果表的「尺度X / 尺度Y」必须分别取每目标自己的两个列表。
// 旧实现把尺度 Y 直接复制成尺度 X，非均匀缩放目标在结果表里看不出 Y 向差异。
void ModuleEditorTest::testTemplateResultTableUsesPerTargetScaleY()
{
    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("matchList"),
                  QStringLiteral("200,200,0.900,0.00,1.0000,200,200;"
                                 "300,400,0.800,0.00,0.6000,300,400"));
    node.setParam(QStringLiteral("matchScaleXs"), QStringLiteral("1.0000,0.6000"));
    node.setParam(QStringLiteral("matchScaleYs"), QStringLiteral("0.8000,1.3000"));

    ModuleEditorDialog dlg(&node);
    dlg.reloadFromNode();   // 构造函数已填过一次；这里显式重走公开入口，确保读的是当前参数表
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("moduleResultTable"));
    QVERIFY2(table != nullptr, "未找到结果表 moduleResultTable");
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(0, 6)->text(), QStringLiteral("1.0000"));   // 尺度X
    QCOMPARE(table->item(0, 7)->text(), QStringLiteral("0.8000"));   // 尺度Y
    QCOMPARE(table->item(1, 6)->text(), QStringLiteral("0.6000"));
    QCOMPARE(table->item(1, 7)->text(), QStringLiteral("1.3000"));
}

// P1-3（VM「特征模板」页）：勾选模板 + 上移/下移。
// 复选框状态必须写回 TemplateEntry.enabled（运行时按它过滤）；
// 排序必须同时改列表顺序与当前模板序号，且刷新后勾选状态不丢。
void ModuleEditorTest::testTemplateListCheckAndReorder()
{
    OpencvTemplateMatchNode node;
    node.init();
    TemplateEntry a;
    a.name = QStringLiteral("A");
    a.imagePath = QStringLiteral("a.png");
    TemplateEntry b;
    b.name = QStringLiteral("B");
    b.imagePath = QStringLiteral("b.png");
    node.setTemplates({a, b});
    node.setActiveTemplateIndex(0);

    ModuleEditorDialog dlg(&node);
    dlg.reloadFromNode();
    auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateList"));
    QVERIFY2(list != nullptr, "未找到模板列表 templateList");
    QCOMPARE(list->count(), 2);
    QCOMPARE(list->item(0)->text(), QStringLiteral("A"));
    QCOMPARE(list->item(0)->checkState(), Qt::Checked);
    QCOMPARE(list->item(1)->checkState(), Qt::Checked);

    // 取消勾选 A → 写回节点；再勾回
    list->item(0)->setCheckState(Qt::Unchecked);
    QVERIFY(!node.templates().at(0).enabled);
    QVERIFY(node.templates().at(1).enabled);
    list->item(0)->setCheckState(Qt::Checked);
    QVERIFY(node.templates().at(0).enabled);

    // 选中 B 后上移 → 列表变 [B,A]，当前模板跟着 B 走到第 0 位
    list->setCurrentRow(1);
    QCOMPARE(node.activeTemplateIndex(), 1);
    auto *up = dlg.findChild<QPushButton *>(QStringLiteral("templateMoveUpButton"));
    QVERIFY2(up != nullptr, "未找到上移按钮 templateMoveUpButton");
    up->click();
    QCOMPARE(node.templates().at(0).name, QStringLiteral("B"));
    QCOMPARE(node.templates().at(1).name, QStringLiteral("A"));
    QCOMPARE(node.activeTemplateIndex(), 0);
    QCOMPARE(list->currentRow(), 0);
    QCOMPARE(list->item(0)->text(), QStringLiteral("B"));
    QCOMPARE(list->item(0)->checkState(), Qt::Checked);   // 重排后勾选状态不丢

    // 再下移 → 回到 [A,B]，当前模板跟回第 1 位
    auto *down = dlg.findChild<QPushButton *>(QStringLiteral("templateMoveDownButton"));
    QVERIFY2(down != nullptr, "未找到下移按钮 templateMoveDownButton");
    down->click();
    QCOMPARE(node.templates().at(0).name, QStringLiteral("A"));
    QCOMPARE(node.templates().at(1).name, QStringLiteral("B"));
    QCOMPARE(node.activeTemplateIndex(), 1);
    QCOMPARE(list->currentRow(), 1);
}

// P1-9（VM「增强匹配」）：模板配置窗掩膜列表的复选框必须写回 TemplateEntry.enhancedShapes。
// 这里只走 UI：勾选第 1 块掩膜 → 点「确定」→ 节点模板列表里的 enhancedShapes 应为 {0}。
void ModuleEditorTest::testTemplateConfigEnhanceCheckboxWritesEntry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    cv::Mat tpl(100, 100, CV_8UC1, cv::Scalar(30));
    cv::rectangle(tpl, cv::Rect(10, 10, 30, 80), cv::Scalar(220), 3);
    cv::rectangle(tpl, cv::Rect(60, 10, 30, 80), cv::Scalar(180), 3);
    const QString tplPath = dir.filePath(QStringLiteral("enh-ui.png"));
    QVERIFY(cv::imwrite(tplPath.toStdString(), tpl));

    cv::Mat canvas(200, 300, CV_8UC1, cv::Scalar(30));
    tpl.copyTo(canvas(cv::Rect(100, 50, 100, 100)));

    OpencvTemplateMatchNode node;
    node.init();
    node.setInputImage(OpencvUtil::matToImage(canvas));
    TemplateEntry e;
    e.name = QStringLiteral("ui-enh");
    e.imagePath = tplPath;
    RoiShape a;
    a.type = RoiType::Rect;
    a.p1 = QPointF(0, 0);
    a.p2 = QPointF(50, 100);
    RoiShape b;
    b.type = RoiType::Rect;
    b.p1 = QPointF(50, 0);
    b.p2 = QPointF(100, 100);
    e.shapes = {a, b};
    e.shape = a;
    node.setTemplates({e});
    node.setActiveTemplateIndex(0);

    TemplateConfigDialog dlg(&node, 0);
    auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateShapeList"));
    QVERIFY2(list != nullptr, "未找到模板配置窗掩膜列表 templateShapeList");
    QCOMPARE(list->count(), 2);
    QVERIFY(list->item(0)->flags() & Qt::ItemIsUserCheckable);
    QCOMPARE(list->item(0)->checkState(), Qt::Unchecked);

    list->item(0)->setCheckState(Qt::Checked);

    QPushButton *okBtn = nullptr;
    for (QPushButton *b2 : dlg.findChildren<QPushButton *>()) {
        if (b2->text() == QStringLiteral("确定")) {
            okBtn = b2;
            break;
        }
    }
    QVERIFY2(okBtn != nullptr, "未找到模板配置窗「确定」按钮");
    okBtn->click();

    const QVector<TemplateEntry> back = node.templates();
    QCOMPARE(back.size(), 1);
    QCOMPARE(back.first().enhancedShapes, QVector<int>({0}));
}

// VM 模板配置「尺度模式」（默认自动）：配置窗下拉必须写回 TemplateEntry.scaleModeAuto，
// 并同步节点参数 scaleMode；自动时速度尺度输入框不可改（VM 同款）。
void ModuleEditorTest::testTemplateConfigScaleModeWritesEntry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    cv::Mat tpl(100, 100, CV_8UC1, cv::Scalar(30));
    cv::rectangle(tpl, cv::Rect(10, 10, 30, 80), cv::Scalar(220), 3);
    cv::rectangle(tpl, cv::Rect(60, 10, 30, 80), cv::Scalar(180), 3);
    const QString tplPath = dir.filePath(QStringLiteral("scale-ui.png"));
    QVERIFY(cv::imwrite(tplPath.toStdString(), tpl));

    cv::Mat canvas(200, 300, CV_8UC1, cv::Scalar(30));
    tpl.copyTo(canvas(cv::Rect(100, 50, 100, 100)));

    OpencvTemplateMatchNode node;
    node.init();
    node.setInputImage(OpencvUtil::matToImage(canvas));
    TemplateEntry e;
    e.name = QStringLiteral("ui-scale");
    e.imagePath = tplPath;
    e.scaleModeAuto = true;
    RoiShape a;
    a.type = RoiType::Rect;
    a.p1 = QPointF(0, 0);
    a.p2 = QPointF(100, 100);
    e.shapes = {a};
    e.shape = a;
    node.setTemplates({e});
    node.setActiveTemplateIndex(0);

    TemplateConfigDialog dlg(&node, 0);
    auto *mode = dlg.findChild<QComboBox *>(QStringLiteral("templateScaleModeCombo"));
    auto *speed = dlg.findChild<QSpinBox *>(QStringLiteral("templateSpeedScaleSpin"));
    QVERIFY2(mode != nullptr, "未找到模板配置窗尺度模式下拉 templateScaleModeCombo");
    QVERIFY2(speed != nullptr, "未找到模板配置窗速度尺度输入框 templateSpeedScaleSpin");
    QCOMPARE(mode->currentIndex(), 0);          // 默认自动
    QVERIFY2(!speed->isEnabled(), "尺度模式=自动时速度尺度不可改（VM 同款）");

    mode->setCurrentIndex(1);                    // 切手动
    QVERIFY2(speed->isEnabled(), "尺度模式=手动时速度尺度应可改");
    speed->setValue(9);

    QPushButton *okBtn = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("确定")) {
            okBtn = b;
            break;
        }
    }
    QVERIFY2(okBtn != nullptr, "未找到模板配置窗「确定」按钮");
    okBtn->click();

    const QVector<TemplateEntry> back = node.templates();
    QCOMPARE(back.size(), 1);
    QCOMPARE(back.first().scaleModeAuto, false);
    QCOMPARE(back.first().speedScale, 9);
    QCOMPARE(node.getParam(QStringLiteral("scaleMode")).toInt(), 0);
}

// P2-3：VM「擦除轮廓点」按钮右下角三角可弹滑块调橡皮擦大小。
// 本腿钉住：默认 20px；滑块改成 40 后图上单击写出的擦除圆半径 = 40（p2 = p1 + 40）。
void ModuleEditorTest::testTemplateEraserRadiusSliderWritesEraseCircle()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    cv::Mat tpl(100, 100, CV_8UC1, cv::Scalar(30));
    cv::rectangle(tpl, cv::Rect(10, 10, 30, 80), cv::Scalar(220), 3);
    cv::rectangle(tpl, cv::Rect(60, 10, 30, 80), cv::Scalar(180), 3);
    const QString tplPath = dir.filePath(QStringLiteral("erase-ui.png"));
    QVERIFY(cv::imwrite(tplPath.toStdString(), tpl));

    cv::Mat canvas(200, 300, CV_8UC1, cv::Scalar(30));
    tpl.copyTo(canvas(cv::Rect(100, 50, 100, 100)));

    OpencvTemplateMatchNode node;
    node.init();
    node.setInputImage(OpencvUtil::matToImage(canvas));
    TemplateEntry e;
    e.name = QStringLiteral("ui-erase");
    e.imagePath = tplPath;
    RoiShape a;
    a.type = RoiType::Rect;
    a.p1 = QPointF(0, 0);
    a.p2 = QPointF(100, 100);
    e.shapes = {a};
    e.shape = a;
    node.setTemplates({e});
    node.setActiveTemplateIndex(0);

    TemplateConfigDialog dlg(&node, 0);
    auto *slider = dlg.findChild<QSlider *>(QStringLiteral("eraseRadiusSlider"));
    auto *eraseBtn = dlg.findChild<QToolButton *>(QStringLiteral("eraseToolButton"));
    auto *sizeLabel = dlg.findChild<QLabel *>(QStringLiteral("eraseRadiusLabel"));
    QVERIFY2(slider != nullptr, "未找到橡皮擦大小滑块 eraseRadiusSlider");
    QVERIFY2(eraseBtn != nullptr, "未找到擦除轮廓点按钮 eraseToolButton");
    QVERIFY2(sizeLabel != nullptr, "未找到橡皮擦大小标签 eraseRadiusLabel");
    QCOMPARE(slider->value(), 20);   // 默认 20px（旧行为）
    QVERIFY2(sizeLabel->text().contains(QStringLiteral("20")), qPrintable(sizeLabel->text()));

    slider->setValue(40);
    QVERIFY2(sizeLabel->text().contains(QStringLiteral("40")), qPrintable(sizeLabel->text()));

    eraseBtn->click();   // 进入擦除模式
    const bool invoked = QMetaObject::invokeMethod(
        &dlg, "onImageClicked", Qt::DirectConnection, Q_ARG(QPointF, QPointF(60.0, 60.0)));
    QVERIFY2(invoked, "onImageClicked 不是可调用槽");

    QPushButton *okBtn = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("确定")) {
            okBtn = b;
            break;
        }
    }
    QVERIFY2(okBtn != nullptr, "未找到模板配置窗「确定」按钮");
    okBtn->click();

    const QVector<TemplateEntry> back = node.templates();
    QCOMPARE(back.size(), 1);
    const QVector<RoiShape> erases = back.first().erases;
    QCOMPARE(erases.size(), 1);
    QCOMPARE(erases.first().type, RoiType::Circle);
    QCOMPARE(erases.first().p1, QPointF(60.0, 60.0));
    QCOMPARE(erases.first().p2, QPointF(100.0, 60.0));   // 半径 = 滑块值 40
}

// P2-4：「复制掩膜」（VM 右击掩膜 → 复制）：工具条入口与右键菜单共用。
// 本腿钉住：复制行紧跟原行、偏移 10px、继承原行的增强匹配勾选，确定后写进 shapes/enhancedShapes。
void ModuleEditorTest::testTemplateConfigCopyMaskDuplicatesShape()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    cv::Mat tpl(100, 100, CV_8UC1, cv::Scalar(30));
    cv::rectangle(tpl, cv::Rect(10, 10, 30, 80), cv::Scalar(220), 3);
    cv::rectangle(tpl, cv::Rect(60, 10, 30, 80), cv::Scalar(180), 3);
    const QString tplPath = dir.filePath(QStringLiteral("copy-ui.png"));
    QVERIFY(cv::imwrite(tplPath.toStdString(), tpl));

    cv::Mat canvas(200, 300, CV_8UC1, cv::Scalar(30));
    tpl.copyTo(canvas(cv::Rect(100, 50, 100, 100)));

    OpencvTemplateMatchNode node;
    node.init();
    node.setInputImage(OpencvUtil::matToImage(canvas));
    TemplateEntry e;
    e.name = QStringLiteral("ui-copy");
    e.imagePath = tplPath;
    RoiShape a;
    a.type = RoiType::Rect;
    a.p1 = QPointF(0, 0);
    a.p2 = QPointF(50, 100);
    e.shapes = {a};
    e.shape = a;
    node.setTemplates({e});
    node.setActiveTemplateIndex(0);

    TemplateConfigDialog dlg(&node, 0);
    auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateShapeList"));
    auto *copyBtn = dlg.findChild<QPushButton *>(QStringLiteral("copyMaskButton"));
    QVERIFY2(list != nullptr, "未找到模板配置窗掩膜列表");
    QVERIFY2(copyBtn != nullptr, "未找到「复制掩膜」按钮 copyMaskButton");
    QCOMPARE(list->count(), 1);

    list->setCurrentRow(0);
    list->item(0)->setCheckState(Qt::Checked);   // 原行开增强匹配
    copyBtn->click();
    QCOMPARE(list->count(), 2);

    QPushButton *okBtn = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("确定")) {
            okBtn = b;
            break;
        }
    }
    QVERIFY2(okBtn != nullptr, "未找到模板配置窗「确定」按钮");
    okBtn->click();

    const QVector<TemplateEntry> back = node.templates();
    QCOMPARE(back.size(), 1);
    const QVector<RoiShape> shapes = back.first().shapes;
    QCOMPARE(shapes.size(), 2);
    QCOMPARE(shapes.at(0).p1, QPointF(0.0, 0.0));
    QCOMPARE(shapes.at(1).p1, QPointF(10.0, 10.0));    // 复制行偏移 10px
    QCOMPARE(shapes.at(1).p2, QPointF(60.0, 110.0));
    // 复制行继承原行的增强匹配勾选（索引 0/1 都在集合里）
    QCOMPARE(back.first().enhancedShapes, QVector<int>({0, 1}));
}

// P1-8：基本参数「继承方式 / 屏蔽区创建」的 UI 必须真的写回参数；屏蔽区绘制/清除两个按钮
// 分别发拾取请求、清空 maskRegionPolygon。
void ModuleEditorTest::testTemplateRoiInheritAndMaskUiWritesParams()
{
    OpencvTemplateMatchNode node;
    node.init();
    ModuleEditorDialog dlg(&node);
    QSignalSpy maskSpy(&dlg, &ModuleEditorDialog::maskRegionPickRequested);

    auto *createInherit = dlg.findChild<QRadioButton *>(QStringLiteral("roiCreateInheritRadio"));
    auto *inheritParam = dlg.findChild<QRadioButton *>(QStringLiteral("roiInheritParamRadio"));
    auto *maskInherit = dlg.findChild<QRadioButton *>(QStringLiteral("maskInheritRadio"));
    auto *maskDraw = dlg.findChild<QRadioButton *>(QStringLiteral("maskDrawRadio"));
    auto *drawMask = dlg.findChild<QPushButton *>(QStringLiteral("maskRegionDrawButton"));
    auto *clearMask = dlg.findChild<QPushButton *>(QStringLiteral("maskRegionClearButton"));
    auto *fixCombo = dlg.findChild<QComboBox *>(QStringLiteral("positionCorrectCombo"));
    QVERIFY2(createInherit && inheritParam, "缺少 ROI继承/继承方式 单选");
    QVERIFY2(maskInherit && maskDraw, "缺少 屏蔽区创建 单选");
    QVERIFY2(drawMask && clearMask, "缺少 屏蔽区 绘制/清除按钮");
    QVERIFY2(fixCombo, "缺少 位置修正方式 下拉");

    createInherit->setChecked(true);
    QCOMPARE(node.getParam(QStringLiteral("roiSource")).toInt(), 1);
    inheritParam->setChecked(true);
    QCOMPARE(node.getParam(QStringLiteral("roiInheritMode")).toInt(), 1);

    maskInherit->setChecked(true);
    QCOMPARE(node.getParam(QStringLiteral("maskSource")).toInt(), 1);
    maskDraw->setChecked(true);
    QCOMPARE(node.getParam(QStringLiteral("maskSource")).toInt(), 0);

    node.setParam(QStringLiteral("maskRegionPolygon"),
                  QStringLiteral("0,0 10,0 10,10"));
    clearMask->click();
    QVERIFY2(node.getParam(QStringLiteral("maskRegionPolygon")).toString().isEmpty(),
             "「清除」没有清空 maskRegionPolygon");

    drawMask->click();
    QCOMPARE(maskSpy.count(), 1);
    QCOMPARE(maskSpy.at(0).at(0).value<NodeBase *>(), static_cast<NodeBase *>(&node));

    QCOMPARE(fixCombo->currentIndex(), 0);          // 默认不启用
    fixCombo->setCurrentIndex(3);                   // 按坐标
    QCOMPARE(node.getParam(QStringLiteral("positionCorrectMode")).toInt(), 3);
    fixCombo->setCurrentIndex(1);                   // 按信息
    QCOMPARE(node.getParam(QStringLiteral("positionCorrectMode")).toInt(), 1);
}

// OP-062：ROI 拖拽与掩膜涂抹都改节点状态，取消必须回滚到打开时快照并触发一次下游重算；
// 确定则保留改动并提交一次重算。
void ModuleEditorTest::testCancelRestoresRoiAndMaskEdits()
{
    OpencvBlobNode node;
    node.init();
    node.setParam(QStringLiteral("roiRectRow"), 10);
    node.setParam(QStringLiteral("roiRectCol"), 20);
    node.setParam(QStringLiteral("roiRectWidth"), 50);
    node.setParam(QStringLiteral("roiRectHeight"), 40);
    QImage originalMask(20, 20, QImage::Format_Grayscale8);
    originalMask.fill(128);
    node.setEditMask(originalMask);

    ModuleEditorDialog dlg(&node);
    int recompute = 0;
    QObject::connect(&dlg, &ModuleEditorDialog::recomputeRequested, &dlg,
                     [&recompute]() { ++recompute; }, Qt::DirectConnection);
    auto *view = dlg.findChild<HalconWindow *>();
    QVERIFY2(view != nullptr, "未找到模块编辑窗图像视图");

    RoiShape rect;
    rect.type = RoiType::Rect;
    rect.p1 = QPointF(20, 30);
    rect.p2 = QPointF(80, 90);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onRoiEdited", Qt::DirectConnection,
                                      Q_ARG(RoiShape, rect)));
    QCOMPARE(node.getParam(QStringLiteral("roiRectRow")).toInt(), 30);
    QCOMPARE(node.getParam(QStringLiteral("roiRectCol")).toInt(), 20);
    QCOMPARE(node.getParam(QStringLiteral("roiRectWidth")).toInt(), 60);
    QCOMPARE(node.getParam(QStringLiteral("roiRectHeight")).toInt(), 60);

    QImage newMask(20, 20, QImage::Format_Grayscale8);
    newMask.fill(255);
    view->setMaskImage(newMask);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onMaskEdited", Qt::DirectConnection));
    QCOMPARE(qGray(node.editMask().pixel(0, 0)), 255);

    dlg.reject();
    QCOMPARE(recompute, 1);
    QCOMPARE(node.getParam(QStringLiteral("roiRectRow")).toInt(), 10);
    QCOMPARE(node.getParam(QStringLiteral("roiRectCol")).toInt(), 20);
    QCOMPARE(node.getParam(QStringLiteral("roiRectWidth")).toInt(), 50);
    QCOMPARE(node.getParam(QStringLiteral("roiRectHeight")).toInt(), 40);
    QCOMPARE(qGray(node.editMask().pixel(0, 0)), 128);
    QCOMPARE(qGray(view->maskImage().pixel(0, 0)), 128);

    ModuleEditorDialog dlg2(&node);
    int recompute2 = 0;
    QObject::connect(&dlg2, &ModuleEditorDialog::recomputeRequested, &dlg2,
                     [&recompute2]() { ++recompute2; }, Qt::DirectConnection);
    RoiShape rect2;
    rect2.type = RoiType::Rect;
    rect2.p1 = QPointF(5, 6);
    rect2.p2 = QPointF(15, 16);
    QVERIFY(QMetaObject::invokeMethod(&dlg2, "onRoiEdited", Qt::DirectConnection,
                                      Q_ARG(RoiShape, rect2)));
    dlg2.accept();
    QCOMPARE(recompute2, 1);
    QCOMPARE(node.getParam(QStringLiteral("roiRectRow")).toInt(), 6);
    QCOMPARE(node.getParam(QStringLiteral("roiRectCol")).toInt(), 5);
    QCOMPARE(node.getParam(QStringLiteral("roiRectWidth")).toInt(), 10);
    QCOMPARE(node.getParam(QStringLiteral("roiRectHeight")).toInt(), 10);
}

// OP-083：模板配置「确定」与模块窗「保存模板图像」都会写盘并改节点模板参数，必须受写闸与角色闸保护。
void ModuleEditorTest::testTemplateSavesAreWriteAndRoleGated()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    cv::Mat tpl(100, 100, CV_8UC1, cv::Scalar(30));
    cv::rectangle(tpl, cv::Rect(10, 10, 30, 80), cv::Scalar(220), 3);
    cv::rectangle(tpl, cv::Rect(60, 10, 30, 80), cv::Scalar(180), 3);
    const QString tplPath = dir.filePath(QStringLiteral("gate-tpl.png"));
    QVERIFY(cv::imwrite(tplPath.toStdString(), tpl));
    cv::Mat canvas(200, 300, CV_8UC1, cv::Scalar(30));
    tpl.copyTo(canvas(cv::Rect(100, 50, 100, 100)));

    OpencvTemplateMatchNode node;
    node.init();
    node.setInputImage(OpencvUtil::matToImage(canvas));
    TemplateEntry e;
    e.name = QStringLiteral("gate");
    e.imagePath = tplPath;
    RoiShape a;
    a.type = RoiType::Rect;
    a.p1 = QPointF(0, 0);
    a.p2 = QPointF(50, 100);
    RoiShape b;
    b.type = RoiType::Rect;
    b.p1 = QPointF(50, 0);
    b.p2 = QPointF(100, 100);
    e.shapes = {a, b};
    e.shape = a;
    node.setTemplates({e});
    node.setActiveTemplateIndex(0);

    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    auto clickDismissingModal = [](QPushButton *btn) {
        QTimer::singleShot(100, btn, []() {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                if (auto *mb = qobject_cast<QMessageBox *>(w)) {
                    if (mb->isVisible()) {
                        mb->accept();
                        return;
                    }
                }
            }
        });
        btn->click();
    };
    auto okButtonOf = [](QDialog *dlg) -> QPushButton * {
        for (QPushButton *b : dlg->findChildren<QPushButton *>()) {
            if (b->text() == QStringLiteral("确定"))
                return b;
        }
        return nullptr;
    };

    // ① 模板配置窗：写闸下拒绝确定，模板条目不变
    session->setWritesBlocked(true);
    {
        TemplateConfigDialog dlg(&node, 0);
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateShapeList"));
        QVERIFY(list && list->count() == 2);
        list->item(0)->setCheckState(Qt::Checked);
        QPushButton *okBtn = okButtonOf(&dlg);
        QVERIFY2(okBtn != nullptr, "未找到模板配置窗「确定」按钮");
        clickDismissingModal(okBtn);
        QVERIFY2(dlg.result() != QDialog::Accepted, "写闸下模板配置不应确定关闭");
        QVERIFY2(node.templates().first().enhancedShapes.isEmpty(),
                 "写闸下模板配置不应改写节点模板");
    }
    // ② 模板配置窗：Operator 角色拒绝确定
    session->setWritesBlocked(false);
    session->login(QStringLiteral("op-gate"), QStringLiteral("Operator"));
    {
        TemplateConfigDialog dlg(&node, 0);
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateShapeList"));
        QVERIFY(list && list->count() == 2);
        list->item(0)->setCheckState(Qt::Checked);
        QPushButton *okBtn = okButtonOf(&dlg);
        QVERIFY(okBtn != nullptr);
        clickDismissingModal(okBtn);
        QVERIFY2(dlg.result() != QDialog::Accepted, "Operator 不应能确定模板配置");
        QVERIFY2(node.templates().first().enhancedShapes.isEmpty(),
                 "Operator 不应能改写节点模板");
    }
    session->logout();
    // ③ 解除限制后同一路径恢复可用
    {
        TemplateConfigDialog dlg(&node, 0);
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateShapeList"));
        QVERIFY(list && list->count() == 2);
        list->item(0)->setCheckState(Qt::Checked);
        QPushButton *okBtn = okButtonOf(&dlg);
        QVERIFY(okBtn != nullptr);
        okBtn->click();
        QCOMPARE(dlg.result(), int(QDialog::Accepted));
        QCOMPARE(node.templates().first().enhancedShapes, QVector<int>({0}));
    }

    // ④ 模块窗「保存模板图像」：写闸/Operator 下不落盘，解除后落盘
    const QString outPath = dir.filePath(QStringLiteral("saved-gate.png"));
    node.setParam(QStringLiteral("templatePath"), outPath);
    ModuleEditorDialog dlg(&node);
    QPushButton *saveBtn = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("保存模板图像")) {
            saveBtn = b;
            break;
        }
    }
    QVERIFY2(saveBtn != nullptr, "未找到模块窗「保存模板图像」按钮");
    session->setWritesBlocked(true);
    clickDismissingModal(saveBtn);
    QVERIFY2(!QFileInfo::exists(outPath), "写闸下保存模板图像不应落盘");
    session->setWritesBlocked(false);
    session->login(QStringLiteral("op-gate"), QStringLiteral("Operator"));
    clickDismissingModal(saveBtn);
    QVERIFY2(!QFileInfo::exists(outPath), "Operator 不应能保存模板图像");
    session->logout();
    saveBtn->click();
    QVERIFY2(QFileInfo::exists(outPath), "解除写闸/角色限制后保存模板图像应落盘");
    session->setWritesBlocked(false);
}

void ModuleEditorTest::testTemplateConfigReadOnlyStateTracksSession()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    cv::Mat tpl(100, 100, CV_8UC1, cv::Scalar(30));
    cv::rectangle(tpl, cv::Rect(10, 10, 30, 80), cv::Scalar(220), 3);
    cv::rectangle(tpl, cv::Rect(60, 10, 30, 80), cv::Scalar(180), 3);
    const QString tplPath = dir.filePath(QStringLiteral("readonly-tpl.png"));
    QVERIFY(cv::imwrite(tplPath.toStdString(), tpl));
    cv::Mat canvas(200, 300, CV_8UC1, cv::Scalar(30));
    tpl.copyTo(canvas(cv::Rect(100, 50, 100, 100)));

    OpencvTemplateMatchNode node;
    node.init();
    node.setInputImage(OpencvUtil::matToImage(canvas));
    TemplateEntry e;
    e.name = QStringLiteral("readonly");
    e.imagePath = tplPath;
    e.autoThreshold = true;
    e.scaleModeAuto = true;
    e.chainModeAuto = true;
    RoiShape a;
    a.type = RoiType::Rect;
    a.p1 = QPointF(0, 0);
    a.p2 = QPointF(50, 100);
    RoiShape b;
    b.type = RoiType::Rect;
    b.p1 = QPointF(50, 0);
    b.p2 = QPointF(100, 100);
    e.shapes = {a, b};
    e.shape = a;
    node.setTemplates({e});
    node.setActiveTemplateIndex(0);

    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);

    TemplateConfigDialog dlg(&node, 0);
    auto *hint = dlg.findChild<QLabel *>(QStringLiteral("templateConfigReadOnlyHint"));
    auto *ok = dlg.findChild<QPushButton *>(QStringLiteral("templateConfigOkButton"));
    auto *rectBtn = dlg.findChild<QPushButton *>(QStringLiteral("templateShapeRectButton"));
    auto *saveFile = dlg.findChild<QPushButton *>(QStringLiteral("templateSaveFileButton"));
    auto *blockSwitch = dlg.findChild<QCheckBox *>(QStringLiteral("templateBlockSwitch"));
    auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateShapeList"));
    auto *scale = dlg.findChild<QComboBox *>(QStringLiteral("templateScaleModeCombo"));
    auto *speed = dlg.findChild<QSpinBox *>(QStringLiteral("templateSpeedScaleSpin"));
    auto *edge = dlg.findChild<QDoubleSpinBox *>(QStringLiteral("templateEdgeThresholdSpin"));
    auto *autoChk = dlg.findChild<QCheckBox *>(QStringLiteral("templateAutoThresholdCheck"));
    auto *anchorPick = dlg.findChild<QPushButton *>(QStringLiteral("templateAnchorPickButton"));
    QVERIFY(hint && ok && rectBtn && saveFile && blockSwitch && list && scale && speed && edge
            && autoChk && anchorPick);

    // 无会话夹具放行：写控件可用，子控件按当前模式决定可用态。
    QVERIFY(TemplateConfigDialog::writeRefusalReason().isEmpty());
    QVERIFY(hint->isHidden());
    QVERIFY(ok->isEnabled());
    QVERIFY(rectBtn->isEnabled());
    QVERIFY(saveFile->isEnabled());
    QVERIFY(blockSwitch->isEnabled());
    QVERIFY(list->isEnabled());
    QVERIFY(scale->isEnabled());
    QVERIFY(autoChk->isEnabled());
    QVERIFY(!speed->isEnabled());
    QVERIFY(!edge->isEnabled());
    QVERIFY(anchorPick->isEnabled());

    // 写操作闸实时生效：所有写控件禁用并显示写闸原因。
    session->setWritesBlocked(true);
    QVERIFY(!hint->isHidden());
    QVERIFY(hint->text().contains(QStringLiteral("只读")));
    QVERIFY(hint->text().contains(QStringLiteral("出厂默认口令")));
    QVERIFY(!ok->isEnabled());
    QVERIFY(!rectBtn->isEnabled());
    QVERIFY(!saveFile->isEnabled());
    QVERIFY(!blockSwitch->isEnabled());
    QVERIFY(!list->isEnabled());
    QVERIFY(!scale->isEnabled());
    QVERIFY(!speed->isEnabled());
    QVERIFY(!edge->isEnabled());
    QVERIFY(!autoChk->isEnabled());
    QVERIFY(!anchorPick->isEnabled());

    // Operator：无需重建对话框即可进入只读态并给出角色原因。
    session->setWritesBlocked(false);
    session->login(QStringLiteral("op-tpl"), QStringLiteral("Operator"));
    QVERIFY(!hint->isHidden());
    QVERIFY(hint->text().contains(QStringLiteral("当前角色无权保存模板配置")));
    QVERIFY(!TemplateConfigDialog::writeRefusalReason().isEmpty());
    QVERIFY(!ok->isEnabled());
    QVERIFY(!rectBtn->isEnabled());
    QVERIFY(!saveFile->isEnabled());
    QVERIFY(!list->isEnabled());
    QVERIFY(!scale->isEnabled());
    QVERIFY(!speed->isEnabled());
    QVERIFY(!edge->isEnabled());
    QVERIFY(!autoChk->isEnabled());

    // Engineer 可写：参数子控件按模式恢复，模式切换实时生效。
    session->login(QStringLiteral("eng-tpl"), QStringLiteral("Engineer"));
    QVERIFY(hint->isHidden());
    QVERIFY(ok->isEnabled());
    QVERIFY(rectBtn->isEnabled());
    QVERIFY(saveFile->isEnabled());
    QVERIFY(list->isEnabled());
    QVERIFY(scale->isEnabled());
    QVERIFY(autoChk->isEnabled());
    QVERIFY(!speed->isEnabled());
    QVERIFY(!edge->isEnabled());
    scale->setCurrentIndex(1);
    QVERIFY(speed->isEnabled());
    autoChk->setChecked(false);
    QVERIFY(edge->isEnabled());

    // 切回 Operator：已启用的子控件必须禁用；列表勾选与直接槽调用都被拒绝。
    session->login(QStringLiteral("op-tpl"), QStringLiteral("Operator"));
    QVERIFY(!hint->isHidden());
    QVERIFY(!ok->isEnabled());
    QVERIFY(!list->isEnabled());
    QVERIFY(!scale->isEnabled());
    QVERIFY(!speed->isEnabled());
    QVERIFY(!edge->isEnabled());
    QVERIFY(!autoChk->isEnabled());
    QListWidgetItem *item = list->item(0);
    QVERIFY(item != nullptr);
    QVERIFY(item->checkState() == Qt::Unchecked);
    item->setCheckState(Qt::Checked);
    QVERIFY2(item->checkState() == Qt::Unchecked, "只读态下模板列表勾选应被拒绝");
    const int beforeCount = list->count();
    RoiShape extra;
    extra.type = RoiType::Rect;
    extra.p1 = QPointF(1, 1);
    extra.p2 = QPointF(10, 10);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onRoiEdited", Qt::DirectConnection,
                                      Q_ARG(RoiShape, extra)));
    QCOMPARE(list->count(), beforeCount);
    QCOMPARE(node.templates().first().shapes.size(), 2);

    // 切回 Engineer：恢复可写；写闸再次实时禁用并恢复。
    session->login(QStringLiteral("eng-tpl"), QStringLiteral("Engineer"));
    QVERIFY(hint->isHidden());
    QVERIFY(ok->isEnabled());
    QVERIFY(list->isEnabled());
    QVERIFY(scale->isEnabled());
    QVERIFY(speed->isEnabled());
    QVERIFY(edge->isEnabled());
    session->setWritesBlocked(true);
    QVERIFY(!hint->isHidden());
    QVERIFY(hint->text().contains(QStringLiteral("出厂默认口令")));
    QVERIFY(!ok->isEnabled());
    QVERIFY(!list->isEnabled());
    QVERIFY(!speed->isEnabled());
    QVERIFY(!edge->isEnabled());
    session->setWritesBlocked(false);
    QVERIFY(hint->isHidden());
    QVERIFY(ok->isEnabled());
    QVERIFY(speed->isEnabled());
    QVERIFY(edge->isEnabled());
    session->logout();
}

// OP-062：模块窗编辑会话的撤销模型——打开时留场景快照，确定且确有改动才压一步；
// 取消不往场景撤销栈留半改快照；确定后撤销/重做恢复 ROI 与掩膜。
void ModuleEditorTest::testModuleEditorSessionUndoIsSingleStep()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(100, 100),
                                      QStringLiteral("Blob分析"));
    QVERIFY2(node != nullptr, "无法创建 Blob 分析节点");
    auto *hn = qobject_cast<HalconNode *>(node);
    QVERIFY(hn);
    hn->setParam(QStringLiteral("roiRectRow"), 10);
    hn->setParam(QStringLiteral("roiRectCol"), 20);
    hn->setParam(QStringLiteral("roiRectWidth"), 50);
    hn->setParam(QStringLiteral("roiRectHeight"), 40);
    QImage originalMask(20, 20, QImage::Format_Grayscale8);
    originalMask.fill(128);
    hn->setEditMask(originalMask);
    scene.clearUndoHistory();
    QVERIFY(!scene.canUndo());

    QImage newMask(20, 20, QImage::Format_Grayscale8);
    newMask.fill(255);
    {
        ModuleEditorDialog dlg(node);
        RoiShape rect;
        rect.type = RoiType::Rect;
        rect.p1 = QPointF(20, 30);
        rect.p2 = QPointF(80, 90);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onRoiEdited", Qt::DirectConnection,
                                          Q_ARG(RoiShape, rect)));
        auto *view = dlg.findChild<HalconWindow *>();
        QVERIFY(view);
        view->setMaskImage(newMask);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onMaskEdited", Qt::DirectConnection));
        dlg.reject();
        QVERIFY2(!scene.canUndo(), "取消不应留下场景撤销点");
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
        QCOMPARE(qGray(hn->editMask().pixel(0, 0)), 128);
    }
    {
        ModuleEditorDialog dlg(node);
        RoiShape rect;
        rect.type = RoiType::Rect;
        rect.p1 = QPointF(5, 6);
        rect.p2 = QPointF(15, 16);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onRoiEdited", Qt::DirectConnection,
                                          Q_ARG(RoiShape, rect)));
        auto *view = dlg.findChild<HalconWindow *>();
        QVERIFY(view);
        view->setMaskImage(newMask);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onMaskEdited", Qt::DirectConnection));
        dlg.accept();
        QVERIFY2(scene.canUndo(), "确定后应压入一步场景撤销");
        QCOMPARE(scene.undoDepth(), 1);
    }
    QVERIFY(scene.undo());
    QCOMPARE(scene.nodes().size(), 1);
    NodeBase *restored = scene.nodes().first();
    QVERIFY(restored);
    QCOMPARE(restored->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
    QCOMPARE(restored->getParam(QStringLiteral("roiRectCol")).toInt(), 20);
    QCOMPARE(restored->getParam(QStringLiteral("roiRectWidth")).toInt(), 50);
    QCOMPARE(restored->getParam(QStringLiteral("roiRectHeight")).toInt(), 40);
    auto *rhn = qobject_cast<HalconNode *>(restored);
    QVERIFY(rhn);
    QCOMPARE(qGray(rhn->editMask().pixel(0, 0)), 128);
    QVERIFY(scene.canRedo());
    QVERIFY(scene.redo());
    QCOMPARE(scene.nodes().size(), 1);
    NodeBase *redone = scene.nodes().first();
    QCOMPARE(redone->getParam(QStringLiteral("roiRectRow")).toInt(), 6);
    QCOMPARE(redone->getParam(QStringLiteral("roiRectCol")).toInt(), 5);
    auto *dhn = qobject_cast<HalconNode *>(redone);
    QVERIFY(dhn);
    QCOMPARE(qGray(dhn->editMask().pixel(0, 0)), 255);
}

// OP-061：模块窗恢复的几何经构造期限幅放大后可能越出屏幕，showEvent 必须夹回可用区。
void ModuleEditorTest::testModuleEditorClampsRestoredGeometry()
{
    const QString ini = QCoreApplication::applicationDirPath()
                        + QStringLiteral("/module_editor.ini");
    QFile existing(ini);
    const bool existed = existing.exists();
    QByteArray original;
    if (existed && existing.open(QIODevice::ReadOnly)) {
        original = existing.readAll();
        existing.close();
    }
    const auto restoreIni = qScopeGuard([&]() {
        if (existed) {
            QFile w(ini);
            if (w.open(QIODevice::WriteOnly | QIODevice::Truncate))
                w.write(original);
        } else {
            QFile::remove(ini);
        }
    });
    {
        // 右下角的小尺寸几何：Qt restoreGeometry 按旧尺寸放回后，构造函数把宽高下限放大到
        // 420×560 会把窗口推出右下角，showEvent 夹持必须再拉回可用区。
        QDialog dummy;
        dummy.setGeometry(1800, 1000, 300, 300);
        QSettings settings(ini, QSettings::IniFormat);
        settings.setValue(QStringLiteral("editor/geometry"), dummy.saveGeometry());
        settings.sync();
    }

    DelayNode node;
    node.init();
    ModuleEditorDialog dlg(&node);
    dlg.show();
    QTest::qWait(80);
    QScreen *scr = dlg.screen() ? dlg.screen() : QGuiApplication::primaryScreen();
    QVERIFY2(scr != nullptr, "找不到可用屏幕");
    const QRect avail = scr->availableGeometry();
    const QRect frame = dlg.frameGeometry();
    QVERIFY2(avail.adjusted(-2, -2, 2, 2).contains(frame),
             qPrintable(QStringLiteral("模块窗未夹回可用区 avail=%1,%2 %3x%4 frame=%5,%6 %7x%8")
                            .arg(avail.x()).arg(avail.y()).arg(avail.width()).arg(avail.height())
                            .arg(frame.x()).arg(frame.y()).arg(frame.width()).arg(frame.height())));
    dlg.reject();
}

// OP-062：恢复默认值不是只改参数表——画布 ROI/结果表/条件表等派生显示也要回到默认口径。
void ModuleEditorTest::testRestoreDefaultsRefreshesDerivedViews()
{
    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("roiCenterCol"), 120.0);
    node.setParam(QStringLiteral("roiCenterRow"), 80.0);
    node.setParam(QStringLiteral("roiWidth"), 90);
    node.setParam(QStringLiteral("roiHeight"), 50);
    node.setParam(QStringLiteral("roiAngle"), 10.0);
    node.setParam(QStringLiteral("searchRegionCol"), 15);
    node.setParam(QStringLiteral("searchRegionRow"), 25);
    node.setParam(QStringLiteral("searchRegionWidth"), 200);
    node.setParam(QStringLiteral("searchRegionHeight"), 100);

    ModuleEditorDialog dlg(&node);
    HalconWindow *view = dlg.findChild<HalconWindow *>();
    QVERIFY2(view, "模块窗缺少画布视图");
    QCOMPARE(view->roiShape().type, RoiType::RotatedRect);
    QCOMPARE(view->roiShape().width, 90.0);
    QCOMPARE(view->roiShape().height, 50.0);

    QPushButton *restore = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("恢复默认值")) {
            restore = b;
            break;
        }
    }
    QVERIFY2(restore, "模块窗缺少「恢复默认值」按钮");
    restore->click();

    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("roiHeight")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("searchRegionCol")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("searchRegionWidth")).toInt(), 0);
    QCOMPARE(view->roiShape().type, RoiType::None);
    dlg.reject();
}

// OP-062：自动预览与连续执行是同一开关两处入口，状态必须双向同步；关闭后不得再弹迟到预览。
void ModuleEditorTest::testAutoPreviewToggleSyncAndCancelsPending()
{
    OpencvTemplateMatchNode node;
    node.init();
    ModuleEditorDialog dlg(&node);
    QCheckBox *autoCheck = dlg.findChild<QCheckBox *>(QStringLiteral("autoRecomputeCheck"));
    QToolButton *continuous = dlg.findChild<QToolButton *>(QStringLiteral("continuousRunButton"));
    QVERIFY2(autoCheck, "模块窗缺少顶部自动预览开关");
    QVERIFY2(continuous, "模块窗缺少底部连续执行开关");
    QVERIFY(!autoCheck->isChecked());
    QVERIFY(!continuous->isChecked());

    autoCheck->setChecked(true);
    QVERIFY2(continuous->isChecked(), "勾选顶部「自动预览」后底部「连续执行」应同步勾选");
    continuous->setChecked(false);
    QVERIFY2(!autoCheck->isChecked(), "取消底部「连续执行」后顶部「自动预览」应同步取消");

    QSignalSpy autoSpy(&dlg, &ModuleEditorDialog::autoRecomputeRequested);
    autoCheck->setChecked(true);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onParamWidgetEdited", Qt::DirectConnection));
    autoCheck->setChecked(false);
    QTest::qWait(520);
    QCOMPARE(autoSpy.count(), 0);
}

// OP-062：清几何、清掩膜、清空模板列表都是配置改动——确定要提交/撤销，取消要回滚并触发下游重算。
void ModuleEditorTest::testClearAndTemplateMutationsMarkDirty()
{
    {
        FlowScene scene;
        NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(100, 100),
                                          QStringLiteral("Blob分析"));
        QVERIFY(node);
        auto *hn = qobject_cast<HalconNode *>(node);
        QVERIFY(hn);
        hn->setParam(QStringLiteral("roiRectRow"), 10);
        hn->setParam(QStringLiteral("roiRectCol"), 20);
        hn->setParam(QStringLiteral("roiRectWidth"), 50);
        hn->setParam(QStringLiteral("roiRectHeight"), 40);
        QImage originalMask(20, 20, QImage::Format_Grayscale8);
        originalMask.fill(128);
        hn->setEditMask(originalMask);
        scene.clearUndoHistory();

        {
            ModuleEditorDialog dlg(node);
            QSignalSpy recomputeSpy(&dlg, &ModuleEditorDialog::recomputeRequested);
            QVERIFY(QMetaObject::invokeMethod(&dlg, "onClearGeometry", Qt::DirectConnection));
            QVERIFY(QMetaObject::invokeMethod(&dlg, "onClearMask", Qt::DirectConnection));
            QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 0);
            QVERIFY(hn->editMask().isNull());
            dlg.reject();
            QCOMPARE(recomputeSpy.count(), 1);
            QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 50);
            QCOMPARE(qGray(hn->editMask().pixel(0, 0)), 128);
            QVERIFY2(!scene.canUndo(), "取消不应留下场景撤销点");
        }
        {
            ModuleEditorDialog dlg(node);
            QSignalSpy recomputeSpy(&dlg, &ModuleEditorDialog::recomputeRequested);
            QVERIFY(QMetaObject::invokeMethod(&dlg, "onClearGeometry", Qt::DirectConnection));
            QVERIFY(QMetaObject::invokeMethod(&dlg, "onClearMask", Qt::DirectConnection));
            dlg.accept();
            QCOMPARE(recomputeSpy.count(), 1);
            QVERIFY2(scene.canUndo(), "清几何/清掩膜后确定应压入一步场景撤销");
            QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 0);
            QVERIFY(hn->editMask().isNull());
        }
    }
    {
        OpencvTemplateMatchNode node;
        node.init();
        TemplateEntry e;
        e.name = QStringLiteral("t1");
        e.imagePath = QStringLiteral("t1.png");
        e.shape.type = RoiType::Rect;
        e.shape.p1 = QPointF(0, 0);
        e.shape.p2 = QPointF(40, 40);
        node.setTemplates({e});
        node.setActiveTemplateIndex(0);
        ModuleEditorDialog dlg(&node);
        QSignalSpy recomputeSpy(&dlg, &ModuleEditorDialog::recomputeRequested);
        QTimer::singleShot(100, []() {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                if (auto *mb = qobject_cast<QMessageBox *>(w)) {
                    if (!mb->isVisible())
                        continue;
                    if (auto *yes = qobject_cast<QPushButton *>(mb->button(QMessageBox::Yes)))
                        yes->click();
                    else
                        mb->accept();
                    return;
                }
            }
        });
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onDeleteTemplate", Qt::DirectConnection));
        QVERIFY(node.templates().isEmpty());
        dlg.reject();
        QCOMPARE(recomputeSpy.count(), 1);
        QCOMPARE(node.templates().size(), 1);
    }
}

void ModuleEditorTest::testDestructorRestoresUncommittedEdits()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(100, 100),
                                      QStringLiteral("Blob分析"));
    QVERIFY2(node != nullptr, "无法创建 Blob 分析节点");
    auto *hn = qobject_cast<HalconNode *>(node);
    QVERIFY(hn);
    hn->setParam(QStringLiteral("roiRectRow"), 10);
    hn->setParam(QStringLiteral("roiRectCol"), 20);
    hn->setParam(QStringLiteral("roiRectWidth"), 50);
    hn->setParam(QStringLiteral("roiRectHeight"), 40);

    {
        ModuleEditorDialog dlg(node);
        RoiShape rect;
        rect.type = RoiType::Rect;
        rect.p1 = QPointF(20, 30);
        rect.p2 = QPointF(80, 90);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onRoiEdited", Qt::DirectConnection,
                                          Q_ARG(RoiShape, rect)));
        // 编辑期参数实时写节点；未点确定/取消就被销毁（如权限收窗 delete）时必须回滚。
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 30);
        QCOMPARE(node->getParam(QStringLiteral("roiRectCol")).toInt(), 20);
        QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 60);
        QCOMPARE(node->getParam(QStringLiteral("roiRectHeight")).toInt(), 60);
    }
    QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
    QCOMPARE(node->getParam(QStringLiteral("roiRectCol")).toInt(), 20);
    QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 50);
    QCOMPARE(node->getParam(QStringLiteral("roiRectHeight")).toInt(), 40);
}

void ModuleEditorTest::testAcceptRefusedByGateAndRole()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(100, 100),
                                      QStringLiteral("Blob分析"));
    QVERIFY2(node != nullptr, "无法创建 Blob 分析节点");
    auto *hn = qobject_cast<HalconNode *>(node);
    QVERIFY(hn);
    hn->setParam(QStringLiteral("roiRectRow"), 10);
    hn->setParam(QStringLiteral("roiRectCol"), 20);
    hn->setParam(QStringLiteral("roiRectWidth"), 50);
    hn->setParam(QStringLiteral("roiRectHeight"), 40);

    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    auto dirtyRoi = [](ModuleEditorDialog *dlg) {
        RoiShape rect;
        rect.type = RoiType::Rect;
        rect.p1 = QPointF(20, 30);
        rect.p2 = QPointF(80, 90);
        return QMetaObject::invokeMethod(dlg, "onRoiEdited", Qt::DirectConnection,
                                         Q_ARG(RoiShape, rect));
    };

    // 写闸开启：确定提交被拒绝，未提交 ROI 回滚。
    {
        ModuleEditorDialog dlg(node);
        QVERIFY(dirtyRoi(&dlg));
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 30);
        session->setWritesBlocked(true);
        dlg.accept();
        QVERIFY2(dlg.result() != QDialog::Accepted, "写闸下模块窗不应确定关闭");
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
        QCOMPARE(node->getParam(QStringLiteral("roiRectCol")).toInt(), 20);
        QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 50);
        QCOMPARE(node->getParam(QStringLiteral("roiRectHeight")).toInt(), 40);
    }
    session->setWritesBlocked(false);

    // Operator：先在可写夹具改参数，再切 Operator；确定提交被拒绝并回滚。
    session->logout();
    {
        ModuleEditorDialog dlg(node);
        QVERIFY(dirtyRoi(&dlg));
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 30);
        session->login(QStringLiteral("op-mod"), QStringLiteral("Operator"));
        dlg.accept();
        QVERIFY2(dlg.result() != QDialog::Accepted, "Operator 不应能确定模块窗");
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
        QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 50);
    }

    // Engineer：恢复可确定提交。
    session->login(QStringLiteral("eng-mod"), QStringLiteral("Engineer"));
    {
        ModuleEditorDialog dlg(node);
        QVERIFY(dirtyRoi(&dlg));
        dlg.accept();
        QCOMPARE(dlg.result(), int(QDialog::Accepted));
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 30);
        QCOMPARE(node->getParam(QStringLiteral("roiRectCol")).toInt(), 20);
        QCOMPARE(node->getParam(QStringLiteral("roiRectWidth")).toInt(), 60);
        QCOMPARE(node->getParam(QStringLiteral("roiRectHeight")).toInt(), 60);
    }
    session->logout();
}

void ModuleEditorTest::testDirectMutationSlotsRefusedByGateAndRole()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(100, 100),
                                      QStringLiteral("Blob分析"));
    QVERIFY2(node != nullptr, "无法创建 Blob 分析节点");
    auto *hn = qobject_cast<HalconNode *>(node);
    QVERIFY(hn);
    hn->setParam(QStringLiteral("roiRectRow"), 10);
    hn->setParam(QStringLiteral("roiRectCol"), 20);
    hn->setParam(QStringLiteral("roiRectWidth"), 50);
    hn->setParam(QStringLiteral("roiRectHeight"), 40);
    QImage mask(20, 20, QImage::Format_Grayscale8);
    mask.fill(128);
    hn->setEditMask(mask);

    auto dirtyRoi = [](ModuleEditorDialog *dlg) {
        RoiShape rect;
        rect.type = RoiType::Rect;
        rect.p1 = QPointF(20, 30);
        rect.p2 = QPointF(80, 90);
        return QMetaObject::invokeMethod(dlg, "onRoiEdited", Qt::DirectConnection,
                                         Q_ARG(RoiShape, rect));
    };

    {
        ModuleEditorDialog dlg(node);
        QSignalSpy execSpy(&dlg, &ModuleEditorDialog::executeRequested);
        session->setWritesBlocked(true);
        QVERIFY(dirtyRoi(&dlg));
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onClearGeometry", Qt::DirectConnection));
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onClearMask", Qt::DirectConnection));
        QCOMPARE(qGray(hn->editMask().pixel(0, 0)), 128);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onMaskEdited", Qt::DirectConnection));
        QCOMPARE(qGray(hn->editMask().pixel(0, 0)), 128);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onTrainTemplate", Qt::DirectConnection));
        QCOMPARE(execSpy.count(), 0);

        session->setWritesBlocked(false);
        session->login(QStringLiteral("op-mod-slots"), QStringLiteral("Operator"));
        QVERIFY(dirtyRoi(&dlg));
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 10);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onTrainTemplate", Qt::DirectConnection));
        QCOMPARE(execSpy.count(), 0);

        session->login(QStringLiteral("eng-mod-slots"), QStringLiteral("Engineer"));
        QVERIFY(dirtyRoi(&dlg));
        QCOMPARE(node->getParam(QStringLiteral("roiRectRow")).toInt(), 30);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onTrainTemplate", Qt::DirectConnection));
        QCOMPARE(execSpy.count(), 1);
    }

    // 模板操作直接槽：写闸/Operator 下不得改模板列表或当前模板。
    OpencvTemplateMatchNode tmplNode;
    tmplNode.init();
    TemplateEntry e1;
    e1.name = QStringLiteral("slot-a");
    TemplateEntry e2;
    e2.name = QStringLiteral("slot-b");
    tmplNode.setTemplates({e1, e2});
    tmplNode.setActiveTemplateIndex(0);
    {
        ModuleEditorDialog dlg(&tmplNode);
        session->logout();
        session->setWritesBlocked(true);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onDeleteTemplate", Qt::DirectConnection));
        QCOMPARE(tmplNode.templates().size(), 2);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onMoveTemplateDown", Qt::DirectConnection));
        QCOMPARE(tmplNode.templates().first().name, QStringLiteral("slot-a"));
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onTemplateSelected", Qt::DirectConnection,
                                          Q_ARG(int, 1)));
        QCOMPARE(tmplNode.activeTemplateIndex(), 0);

        session->setWritesBlocked(false);
        session->login(QStringLiteral("op-mod-slots"), QStringLiteral("Operator"));
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onDeleteTemplate", Qt::DirectConnection));
        QCOMPARE(tmplNode.templates().size(), 2);
        QVERIFY(QMetaObject::invokeMethod(&dlg, "onTemplateSelected", Qt::DirectConnection,
                                          Q_ARG(int, 1)));
        QCOMPARE(tmplNode.activeTemplateIndex(), 0);
    }
    session->logout();
}

void ModuleEditorTest::testModuleEditorReadOnlyStateTracksSession()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("contrastThreshold"), 30);
    node.setParam(QStringLiteral("outputMask"), false);

    ModuleEditorDialog dlg(&node);
    auto *hint = dlg.findChild<QLabel *>(QStringLiteral("moduleEditorReadOnlyHint"));
    auto *host = dlg.findChild<QScrollArea *>(QStringLiteral("moduleEditorParamHost"));
    auto *ok = dlg.findChild<QPushButton *>(QStringLiteral("moduleEditorOkButton"));
    auto *restore = dlg.findChild<QPushButton *>(QStringLiteral("moduleEditorRestoreDefaultsButton"));
    auto *varRef = dlg.findChild<QToolButton *>(QStringLiteral("varRefButton"));
    auto *loadBtn = dlg.findChild<QPushButton *>(QStringLiteral("templateLoadButton"));
    auto *tmplList = dlg.findChild<QListWidget *>(QStringLiteral("templateList"));
    auto *maskSwitch = dlg.findChild<QCheckBox *>(QStringLiteral("outputMaskSwitch"));
    auto *enabled = dlg.findChild<QCheckBox *>(QStringLiteral("moduleEnabledCheck"));
    auto *spin = dlg.findChild<QSpinBox *>(QStringLiteral("contrastThreshold"));
    QVERIFY2(hint && host && ok && restore && varRef && loadBtn && tmplList && maskSwitch
             && enabled && spin, "模块窗只读态控件缺少 objectName 或参数控件缺失");
    QVERIFY(hint->isHidden());
    QVERIFY(host->isEnabled());
    QVERIFY(ok->isEnabled());
    QVERIFY(restore->isEnabled());
    QVERIFY(varRef->isEnabled());
    QVERIFY(loadBtn->isEnabled());
    QVERIFY(tmplList->isEnabled());
    QVERIFY(maskSwitch->isEnabled());
    QVERIFY(enabled->isEnabled());
    QVERIFY(spin->isEnabled());
    const int initialThreshold = node.getParam(QStringLiteral("contrastThreshold")).toInt();

    session->setWritesBlocked(true);
    QVERIFY(!hint->isHidden());
    QVERIFY(hint->text().contains(QStringLiteral("只读")));
    QVERIFY(hint->text().contains(QStringLiteral("出厂默认口令")));
    QVERIFY(!host->isEnabled());
    QVERIFY(!ok->isEnabled());
    QVERIFY(!restore->isEnabled());
    QVERIFY(!varRef->isEnabled());
    QVERIFY(!loadBtn->isEnabled());
    QVERIFY(!tmplList->isEnabled());
    QVERIFY(!maskSwitch->isEnabled());
    QVERIFY(!enabled->isEnabled());
    QVERIFY(!spin->isEnabled());
    // 参数面板控件信号在只读态被阻断：程序化改值也不能绕过写闸直接改节点。
    spin->setValue(initialThreshold + 111);
    QCOMPARE(node.getParam(QStringLiteral("contrastThreshold")).toInt(), initialThreshold);

    // 直接槽入口：绘制请求不发出，清几何不改节点。
    QSignalSpy geomSpy(&dlg, &ModuleEditorDialog::geometryPickRequested);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onDrawGeometry", Qt::DirectConnection));
    QCOMPARE(geomSpy.count(), 0);
    node.setParam(QStringLiteral("roiWidth"), 90);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onClearGeometry", Qt::DirectConnection));
    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toInt(), 90);

    // Operator：无需重建窗口即进入只读态并给出角色原因。
    session->setWritesBlocked(false);
    session->login(QStringLiteral("op-editor-ro"), QStringLiteral("Operator"));
    QVERIFY(!hint->isHidden());
    QVERIFY(hint->text().contains(QStringLiteral("当前角色无权修改模块配置")));
    QVERIFY(!host->isEnabled());
    QVERIFY(!ok->isEnabled());
    QVERIFY(!spin->isEnabled());
    spin->setValue(initialThreshold + 222);
    QCOMPARE(node.getParam(QStringLiteral("contrastThreshold")).toInt(), initialThreshold);
    // 绕过禁用控件直接触发 toggled：区域写槽与启用开关仍须拒绝。
    maskSwitch->blockSignals(false);
    maskSwitch->setChecked(true);
    QVERIFY2(!node.getParam(QStringLiteral("outputMask")).toBool(),
             "只读态下输出掩膜开关不得改节点参数");
    maskSwitch->setChecked(false);
    enabled->blockSignals(false);
    enabled->setChecked(false);
    QVERIFY2(enabled->isChecked(), "只读态下启用开关拒绝后应回弹");
    QVERIFY(node.isEnabled());

    // Engineer：恢复可写，参数面板改值正常落节点。
    session->login(QStringLiteral("eng-editor-ro"), QStringLiteral("Engineer"));
    QVERIFY(hint->isHidden());
    QVERIFY(host->isEnabled());
    QVERIFY(ok->isEnabled());
    QVERIFY(restore->isEnabled());
    QVERIFY(varRef->isEnabled());
    QVERIFY(loadBtn->isEnabled());
    QVERIFY(tmplList->isEnabled());
    QVERIFY(maskSwitch->isEnabled());
    QVERIFY(enabled->isEnabled());
    QVERIFY(spin->isEnabled());
    spin->setValue(initialThreshold + 77);
    QCOMPARE(node.getParam(QStringLiteral("contrastThreshold")).toInt(), initialThreshold + 77);

    // 写闸再次实时禁用；解除后恢复。
    session->setWritesBlocked(true);
    QVERIFY(!hint->isHidden());
    QVERIFY(!host->isEnabled());
    QVERIFY(!spin->isEnabled());
    session->setWritesBlocked(false);
    QVERIFY(hint->isHidden());
    QVERIFY(host->isEnabled());
    QVERIFY(spin->isEnabled());
    dlg.reject();
}

void ModuleEditorTest::testEnabledToggleIsGatedAndRolledBack()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::IMAGE_PROCESSING, QPointF(100, 100),
                                      QStringLiteral("Blob分析"));
    QVERIFY(node);
    QVERIFY(node->isEnabled());

    {
        ModuleEditorDialog dlg(node);
        auto *chk = dlg.findChild<QCheckBox *>(QStringLiteral("moduleEnabledCheck"));
        QVERIFY2(chk, "模块窗缺少启用开关");
        QVERIFY(chk->isChecked());
        session->setWritesBlocked(true);
        QVERIFY(!chk->isEnabled());
        chk->blockSignals(false);
        chk->setChecked(false);
        QVERIFY2(chk->isChecked(), "写闸拒绝启用开关后必须回弹");
        QVERIFY(node->isEnabled());
        session->setWritesBlocked(false);
        QVERIFY(chk->isEnabled());
        chk->setChecked(false);
        QVERIFY(!node->isEnabled());
    }
    QVERIFY2(node->isEnabled(), "析构必须回滚未提交的启用状态");

    {
        ModuleEditorDialog dlg(node);
        auto *chk = dlg.findChild<QCheckBox *>(QStringLiteral("moduleEnabledCheck"));
        QVERIFY(chk);
        chk->setChecked(false);
        QVERIFY(!node->isEnabled());
        session->login(QStringLiteral("eng-enabled"), QStringLiteral("Engineer"));
        dlg.accept();
        QCOMPARE(dlg.result(), int(QDialog::Accepted));
    }
    QVERIFY2(!node->isEnabled(), "确定提交后禁用状态应保留");
    node->setEnabled(true);
    session->logout();
}

void ModuleEditorTest::testTemplateListRefusalRollsBackSelectionAndCheck()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    OpencvTemplateMatchNode node;
    node.init();
    TemplateEntry e1;
    e1.name = QStringLiteral("rollback-a");
    e1.enabled = true;
    TemplateEntry e2;
    e2.name = QStringLiteral("rollback-b");
    e2.enabled = true;
    node.setTemplates({e1, e2});
    node.setActiveTemplateIndex(0);

    ModuleEditorDialog dlg(&node);
    auto *list = dlg.findChild<QListWidget *>(QStringLiteral("templateList"));
    QVERIFY2(list && list->count() == 2, "模块窗模板列表未生成");
    QCOMPARE(list->currentRow(), 0);
    QCOMPARE(list->item(1)->checkState(), Qt::Checked);

    session->setWritesBlocked(true);
    {
        const QSignalBlocker blocker(list);
        list->setCurrentRow(1);
        list->item(1)->setCheckState(Qt::Unchecked);
    }
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onTemplateSelected", Qt::DirectConnection,
                                      Q_ARG(int, 1)));
    QCOMPARE(node.activeTemplateIndex(), 0);
    QCOMPARE(list->currentRow(), 0);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onTemplateItemChanged", Qt::DirectConnection,
                                      Q_ARG(QListWidgetItem *, list->item(1))));
    QVERIFY(node.templates().at(1).enabled);
    QCOMPARE(list->item(1)->checkState(), Qt::Checked);

    session->setWritesBlocked(false);
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onTemplateSelected", Qt::DirectConnection,
                                      Q_ARG(int, 1)));
    QCOMPARE(node.activeTemplateIndex(), 1);
    {
        const QSignalBlocker blocker(list);
        list->item(1)->setCheckState(Qt::Unchecked);
    }
    QVERIFY(QMetaObject::invokeMethod(&dlg, "onTemplateItemChanged", Qt::DirectConnection,
                                      Q_ARG(QListWidgetItem *, list->item(1))));
    QVERIFY(!node.templates().at(1).enabled);
    dlg.reject();
}

void ModuleEditorTest::testRoiControlsRefusalRollBack()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("outputMask"), false);
    node.setParam(QStringLiteral("roiType"), 0);
    node.setParam(QStringLiteral("maskSource"), 0);
    node.setParam(QStringLiteral("positionCorrectMode"), 0);

    ModuleEditorDialog dlg(&node);
    auto *mask = dlg.findChild<QCheckBox *>(QStringLiteral("outputMaskSwitch"));
    auto *typeShape = dlg.findChild<QRadioButton *>(QStringLiteral("roiTypeShapeRadio"));
    auto *typeImage = dlg.findChild<QRadioButton *>(QStringLiteral("roiTypeImageRadio"));
    auto *maskDraw = dlg.findChild<QRadioButton *>(QStringLiteral("maskDrawRadio"));
    auto *maskInherit = dlg.findChild<QRadioButton *>(QStringLiteral("maskInheritRadio"));
    auto *fix = dlg.findChild<QComboBox *>(QStringLiteral("positionCorrectCombo"));
    QVERIFY2(mask && typeShape && typeImage && maskDraw && maskInherit && fix,
             "模块窗 ROI 区域控件缺少定位");

    session->setWritesBlocked(true);
    mask->blockSignals(false);
    mask->setChecked(true);
    QVERIFY(!node.getParam(QStringLiteral("outputMask")).toBool());
    QVERIFY2(!mask->isChecked(), "写闸拒绝后输出掩膜开关必须回弹");
    typeImage->blockSignals(false);
    typeImage->setChecked(true);
    QCOMPARE(node.getParam(QStringLiteral("roiType")).toInt(), 0);
    QVERIFY2(typeShape->isChecked() && !typeImage->isChecked(),
             "写闸拒绝后 ROI 区域类型单选必须回滚");
    maskInherit->blockSignals(false);
    maskInherit->setChecked(true);
    QCOMPARE(node.getParam(QStringLiteral("maskSource")).toInt(), 0);
    QVERIFY2(maskDraw->isChecked() && !maskInherit->isChecked(),
             "写闸拒绝后屏蔽区创建单选必须回滚");
    fix->blockSignals(false);
    fix->setCurrentIndex(2);
    QCOMPARE(node.getParam(QStringLiteral("positionCorrectMode")).toInt(), 0);
    QCOMPARE(fix->currentIndex(), 0);

    session->setWritesBlocked(false);
    mask->setChecked(true);
    QVERIFY(node.getParam(QStringLiteral("outputMask")).toBool());
    dlg.reject();
}

void ModuleEditorTest::testResultControlsRefusalRollBack()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("resJudgeMode"), 0);
    node.setParam(QStringLiteral("resShowImage"), false);
    node.setParam(QStringLiteral("resShowText"), true);
    node.setParam(QStringLiteral("resJudgeNumEnable"), false);
    node.setParam(QStringLiteral("resTextPosition"), 0);
    node.setParam(QStringLiteral("resTextPosX"), -1.0);

    ModuleEditorDialog dlg(&node);
    auto *showImage = dlg.findChild<QCheckBox *>(QStringLiteral("resultShowImageCheck"));
    auto *showText = dlg.findChild<QCheckBox *>(QStringLiteral("resultShowTextCheck"));
    auto *judgeMode = dlg.findChild<QComboBox *>(QStringLiteral("resultJudgeModeCombo"));
    auto *judgeTable = dlg.findChild<QTableWidget *>(QStringLiteral("templateJudgeTable"));
    auto *judgeEnable = judgeTable ? judgeTable->findChild<QCheckBox *>(
                                         QStringLiteral("judgeEnable_Num"))
                                   : nullptr;
    auto *posCombo = dlg.findChild<QComboBox *>(QStringLiteral("resultTextPosCombo"));
    auto *posX = dlg.findChild<QDoubleSpinBox *>(QStringLiteral("resultTextPosXSpin"));
    QVERIFY2(showImage && showText && judgeMode && judgeEnable && posCombo && posX,
             "模块窗结果显示/判断控件缺少定位");

    session->setWritesBlocked(true);
    showImage->blockSignals(false);
    showImage->setChecked(true);
    QVERIFY(!node.getParam(QStringLiteral("resShowImage")).toBool());
    QVERIFY2(!showImage->isChecked(), "写闸拒绝后显示结果图像开关必须回弹");
    showText->blockSignals(false);
    showText->setChecked(false);
    QVERIFY(node.getParam(QStringLiteral("resShowText")).toBool());
    QVERIFY2(showText->isChecked(), "写闸拒绝后显示结果文本开关必须回弹");
    judgeMode->blockSignals(false);
    judgeMode->setCurrentIndex(1);
    QCOMPARE(node.getParam(QStringLiteral("resJudgeMode")).toInt(), 0);
    QCOMPARE(judgeMode->currentIndex(), 0);
    judgeEnable->blockSignals(false);
    judgeEnable->setChecked(true);
    QVERIFY(!node.getParam(QStringLiteral("resJudgeNumEnable")).toBool());
    QVERIFY2(!judgeEnable->isChecked(), "写闸拒绝后模板判断启用勾选必须回弹");
    posCombo->blockSignals(false);
    posCombo->setCurrentIndex(2);
    QCOMPARE(node.getParam(QStringLiteral("resTextPosition")).toInt(), 0);
    QCOMPARE(posCombo->currentIndex(), 0);
    posX->blockSignals(false);
    posX->setValue(50.0);
    QCOMPARE(node.getParam(QStringLiteral("resTextPosX")).toDouble(), -1.0);
    QCOMPARE(posX->value(), -1.0);

    session->setWritesBlocked(false);
    showImage->setChecked(true);
    QVERIFY(node.getParam(QStringLiteral("resShowImage")).toBool());
    dlg.reject();
}

void ModuleEditorTest::testJudgeConditionsReadOnlyAndRefusalRollBack()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    OpencvTemplateMatchNode node;
    node.init();
    const QString initial =
        QStringLiteral("[{\"param\":\"Num\",\"op\":\">=\",\"value\":\"1\"}]");
    node.setParam(QStringLiteral("resJudgeConditions"), initial);

    ModuleEditorDialog dlg(&node);
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("resultJudgeTable"));
    auto *addBtn = dlg.findChild<QPushButton *>(QStringLiteral("judgeAddConditionButton"));
    auto *delBtn = dlg.findChild<QPushButton *>(QStringLiteral("judgeDeleteConditionButton"));
    QVERIFY2(table && addBtn && delBtn, "模块窗结果判断条件表缺少定位");
    QVERIFY(table->isEnabled() && addBtn->isEnabled() && delBtn->isEnabled());
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("1"));

    session->setWritesBlocked(true);
    QVERIFY2(!table->isEnabled() && !addBtn->isEnabled() && !delBtn->isEnabled(),
             "只读态下结果判断条件表与增删按钮必须禁用");
    table->blockSignals(false);
    table->item(0, 2)->setText(QStringLiteral("99"));
    QCoreApplication::processEvents();
    QCOMPARE(node.getParam(QStringLiteral("resJudgeConditions")).toString(), initial);
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("1"));

    session->setWritesBlocked(false);
    QVERIFY(table->isEnabled() && addBtn->isEnabled() && delBtn->isEnabled());
    table->item(0, 2)->setText(QStringLiteral("5"));
    QVERIFY(node.getParam(QStringLiteral("resJudgeConditions")).toString().contains(
        QStringLiteral("\"5\"")));
    dlg.reject();
}

void ModuleEditorTest::testCanvasWriteBackRefusedByGateAndRole()
{
    SessionManager *session = SessionManager::instance();
    session->logout();
    session->setWritesBlocked(false);
    const auto cleanup = qScopeGuard([session]() {
        session->logout();
        session->setWritesBlocked(false);
    });

    OpencvTemplateMatchNode node;
    node.init();
    node.setParam(QStringLiteral("roiWidth"), 50);
    node.setParam(QStringLiteral("roiHeight"), 40);
    QImage initialMask(20, 20, QImage::Format_Grayscale8);
    initialMask.fill(100);
    node.setEditMask(initialMask);

    HalconWindow view;
    ImageDisplayController controller(&view, nullptr);
    QVERIFY(controller.startTemplateRoiPick(&node, true));
    RoiShape roi;
    roi.type = RoiType::RotatedRect;
    roi.p1 = QPointF(200.0, 160.0);
    roi.width = 120.0;
    roi.height = 90.0;
    roi.angleDeg = 0.0;

    session->setWritesBlocked(true);
    QCOMPARE(controller.writeRoiToNode(roi), nullptr);
    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toInt(), 50);
    QCOMPARE(node.getParam(QStringLiteral("roiHeight")).toInt(), 40);

    session->setWritesBlocked(false);
    session->login(QStringLiteral("op-canvas"), QStringLiteral("Operator"));
    QCOMPARE(controller.writeRoiToNode(roi), nullptr);
    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toInt(), 50);

    session->login(QStringLiteral("eng-canvas"), QStringLiteral("Engineer"));
    QVERIFY(controller.startTemplateRoiPick(&node, true));
    QVERIFY(controller.writeRoiToNode(roi) != nullptr);
    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toInt(), 120);
    QCOMPARE(node.getParam(QStringLiteral("roiHeight")).toInt(), 90);

    OpencvBlobNode blob;
    blob.init();
    blob.setEditMask(initialMask);
    HalconWindow maskView;
    ImageDisplayController maskCtrl(&maskView, nullptr);
    QVERIFY(maskCtrl.startMaskEdit(&blob));
    QImage newMask(20, 20, QImage::Format_Grayscale8);
    newMask.fill(180);
    maskView.setMaskImage(newMask);
    session->setWritesBlocked(true);
    QVERIFY(!maskCtrl.writeMaskBack());
    QCOMPARE(qGray(blob.editMask().pixel(0, 0)), 100);
    session->setWritesBlocked(false);
    session->login(QStringLiteral("eng-canvas"), QStringLiteral("Engineer"));
    QVERIFY(maskCtrl.writeMaskBack());
    QCOMPARE(qGray(blob.editMask().pixel(0, 0)), 180);
    session->logout();
}

void ModuleEditorTest::testTemplateConfigClampsToAvailableScreen()
{
    OpencvTemplateMatchNode node;
    node.init();
    TemplateConfigDialog dlg(&node, -1);
    QScreen *scr = dlg.screen() ? dlg.screen() : QGuiApplication::primaryScreen();
    QVERIFY2(scr, "无法获取屏幕");
    const QRect avail = scr->availableGeometry();
    dlg.setGeometry(avail.right() - 120, avail.bottom() - 120, 1000, 650);
    dlg.show();
    QTest::qWait(80);
    const QRect frame = dlg.frameGeometry();
    QVERIFY2(avail.adjusted(-2, -2, 2, 2).contains(frame),
             qPrintable(QStringLiteral("模板配置窗必须收进屏幕可用区 avail=%1,%2 %3x%4 frame=%5,%6 %7x%8")
                            .arg(avail.x()).arg(avail.y()).arg(avail.width()).arg(avail.height())
                            .arg(frame.x()).arg(frame.y()).arg(frame.width()).arg(frame.height())));
    dlg.reject();
}

QTEST_MAIN(ModuleEditorTest)
// 源文件内定义 Q_OBJECT 类时，AUTOMOC 要求显式包含生成的 moc
#include "module_editor_test.moc"
