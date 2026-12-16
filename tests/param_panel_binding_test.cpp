// 参数面板绑定验证（推进计划 §3.6 F-2 的取证 + 契约）。
// 契约：updateParamPanel(panel) 必须把每个参数写回**它自己的**控件，且不得改动别的参数；
//      且刷新只改控件显示、不触发控件变更信号（不回写参数表）。
// 缺陷族：部分节点的 updateParamPanel 用**无名** findChild<T>() 取控件 ⇒ 每次拿到的是同一个
//        （子对象顺序里第一个匹配的）后代，多字段被写进同一控件，并经控件信号把错值回写进节点参数。
// 取证口径：控件一律按**面板内容**识别（下拉项文本 / 创建期初始值），不按 objectName 识别，
//          因此修复前（无名）与修复后（具名）用同一套识别逻辑定位"本应被写入的那个控件"，
//          断言不会因改名而失真；识别本身另有前置断言把守（识别错则先红在"识别前置"上）。
// 说明：不 show() 窗口，因此可在无桌面的 CI（自托管 Windows runner）上稳定运行。
// T5～T7（U-4 本轮新增）：把上面那条"具名查找只在有人断言的字段上成立"的边界收成一道全表闸——
//      逐条遍历 NodeRegistry 里每个算子的 paramSpecs()，按 controlsTheRefresherLooksFor 抄写的
//      updateAutoParamPanel 查找口径（控件名 ＋ 控件类型）去面板里找，找不到即红
//      （名字拼错／控件根本没建／类型对不上都从这里出）。
//      T7 另用四个合成夹具钉住"闸会报警"本身与产品代码里 0 目标的那条复合控件（Point／Rect）口径。
// ✅ 边界更新（推进计划 §3.13，U-7 收口；原登记见 §3.10 的 C4b）：那份 (名字,类型) 清单以前是
//      本文件里手抄的镜像、产品代码不读它 ⇒ 改坏建控件侧的命名可检（C1／C2 实测红），
//      只改刷新侧 updateAutoParamPanel 的查找名检不出。
//      T8 现在按同一份镜像认控件，再走真实刷新（改参数表 → updateParamPanel）回读同一批控件
//      实例的显示值 ⇒ 刷新侧的查找名／控件类型／写入值三处改坏都当场红（§3.13 表 2 的 A1～A7）。
// ✅ 边界更新（推进计划 §3.14，U-15 收口；原登记见 §3.13 的「登记未修」）：文件头第 3 行那条
//      契约的另一半（刷新**不得发**控件变更信号）以前没人守——撤掉 updateAutoParamPanel 的
//      QSignalBlocker 后 T5～T8 仍全绿。T9 按 createAutoParamPanel 的接线逐类挂 QSignalSpy，
//      要求一次真实刷新里 13 个控件零发射、预览防抖定时器没被重新点起、参数表没被反灌，
//      并用「直接写同一个控件必须发信号」排除 spy 挂错对象的假绿 ⇒ 12 处 blocker 撤任意一处都红。
//      仍未覆盖：48 个真算子的值级扫描（＝U-7 的路线②，另算一轮）与不走自动面板的手写面板
//      （契约见 §3.7 表 1，无 paramSpecs 的那 25 个算子见 §3.10 表 3／U-8）。
// ✅ U-16 本轮（推进计划 §3.16；原登记见 §3.14「登记未修」）：上面那句「仍未覆盖」里指的**建控件侧**
//      那 13 处 QSignalBlocker（createAutoParamPanel 播种段 :964～:1020）撤掉后没有任何测试会红。
//      T10 把「建面板这一步本身不得有对外写回痕迹」立成闸，跑两个场景（表值==默认值／表值≠默认值），
//      并用「直写同一个控件必须改参数表」排除零痕迹是空转；T11 把 §3.14 表 3 那条**静态推导**
//      （播种落在哪条腿／哪件控件，含 :982～:984 那条不可达腿）跑成运行期读数。
// ✅ U-14 本轮（推进计划 §3.17；原登记见 §3.13「登记未修」的 U-14）：上面那句「仍未覆盖：48 个
//      真算子的值级扫描」本轮落成 T12——按注册表逐个**真算子**建面板，只改参数表 → updateParamPanel
//      → 回读控件显示，四腿一起跑（创建期无痕／值级回读／刷新不发写回信号／刷新不改参数表）。
//      分桶不靠手抄名单：按自动面板（名字+类型）取得到控件的走强断言，取不到的判为手写面板、退成
//      「两轮显示必须不同」的弱断言，一个控件都认不到的如实计 noObservable、不当通过。
//      仍不覆盖：不发 paramSpecs 的那 25 个算子（＝U-8，本闸没有分母）。
// ✅ U-17 本轮（推进计划 §3.21；原登记见 §3.16 的「新发现 U-17」）：T13 把**载入侧**（fromJson）的
//      钳制／回退立成闸——越界值夹回区间端点、解析不出数回退 defaultValue、Enum 界外回退 defaultValue
//      界内照抄 index、没有 spec 的键原样直写。分母同样是 paramSpecs，所以那 25 个算子（U-8）在本闸
//      里依旧只报数、不判定。
#include <QtTest>
#include <QApplication>
#include <QSignalSpy>
#include <QComboBox>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QTableWidget>
#include <QWidget>
#include "PortDataType.h"
#include <QFormLayout>
#include <QVBoxLayout>
#include <QSet>
#include <QPointF>
#include <QRectF>
#include <QTimer>
#include <QJsonObject>
#include <QJsonValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPushButton>
#include <QCompleter>
#include <QStringListModel>
#include <limits>

#include "CalibrationNode.h"
#include "TcpCommNode.h"
#include "SendDataNode.h"
#include "ReceiveDataNode.h"
#include "CommunicationManager.h"
#include "ColorConversionNode.h"
#include "HalconImageSourceNode.h"
#include "HalconNode.h"
#include "MvsImageSourceNode.h"
#include "NodeRegistry.h"
#include "VariablePanel.h"

namespace {

// 按 item 文本唯一识别下拉框（内容签名 ⇒ 与控件创建顺序、objectName 无关）
QComboBox *comboByTexts(QWidget *root, const QStringList &texts)
{
    QList<QComboBox *> hits;
    const QList<QComboBox *> all = root->findChildren<QComboBox *>();
    for (QComboBox *c : all) {
        QStringList its;
        for (int i = 0; i < c->count(); ++i) its << c->itemText(i);
        if (its == texts) hits << c;
    }
    return hits.size() == 1 ? hits.first() : nullptr;
}

// 按**布局顺序**展平面板里的行编辑框（递归进嵌套布局）。
// 布局顺序 = 源码里 addWidget 的顺序 = 开发者意图，与 QObject 子对象顺序无关。
void collectLeafWidgets(QWidget *root, QList<QWidget *> &out)
{
    if (!root || !root->layout()) return;
    QList<QLayoutItem *> stack;
    QLayout *l = root->layout();
    for (int i = l->count() - 1; i >= 0; --i) stack << l->itemAt(i);
    while (!stack.isEmpty()) {
        QLayoutItem *item = stack.takeLast();
        if (!item) continue;
        if (QWidget *w = item->widget()) {
            out << w;
            continue;
        }
        if (QLayout *sub = item->layout()) {
            for (int i = sub->count() - 1; i >= 0; --i) stack << sub->itemAt(i);
        }
    }
}

QList<QLineEdit *> lineEditsInLayoutOrder(QWidget *root)
{
    QList<QWidget *> flat;
    collectLeafWidgets(root, flat);
    QList<QLineEdit *> edits;
    for (QWidget *w : flat) {
        if (QLineEdit *e = qobject_cast<QLineEdit *>(w)) edits << e;
    }
    return edits;
}

// ── U-4 全表闸用：把「生产代码怎么找控件」逐类型抄成一份可对照的清单 ──
// 口径来源＝src/HalconNode.cpp 的 updateAutoParamPanel（同一套名字与类型）：
//   Int→QSpinBox / Double→QDoubleSpinBox / Bool→QCheckBox / String,FilePath→QLineEdit /
//   MultiLine→QPlainTextEdit / Enum→QComboBox；Point 与 Rect 是复合控件，子件按
//   "<参数名>_x"（Rect 另有 _w/_h）命名，类型都是 QDoubleSpinBox。
struct NamedControl {
    QString name;
    const char *cls;
    /// U4 用：手写面板允许的等价控件类（U14 仍只把 cls 认作“自动面板控件”，
    /// 手写面板由此落进弱断言桶，不会被误判成自动面板）。
    const char *altCls = nullptr;
};

QList<NamedControl> controlsTheRefresherLooksFor(const ParamSpec &spec)
{
    const QString n = spec.name;
    switch (spec.type) {
    case ParamType::Int:    return {{n, "QSpinBox"}};
    case ParamType::Double: return {{n, "QDoubleSpinBox"}};
    case ParamType::Bool:   return {{n, "QCheckBox"}};
    case ParamType::String:
    case ParamType::FilePath: return {{n, "QLineEdit"}};
    case ParamType::MultiLine: return {{n, "QPlainTextEdit"}};
    case ParamType::Enum:   return {{n, "QComboBox"}};
    case ParamType::VariantList:
        // 自动面板：JSON 文本编辑器；手写面板（ProtocolParseNode）用结构化表格。
        return {{n, "QPlainTextEdit", "QTableWidget"}};
    case ParamType::Point:
        return {{n + QStringLiteral("_x"), "QDoubleSpinBox"},
                {n + QStringLiteral("_y"), "QDoubleSpinBox"}};
    case ParamType::Rect:
        return {{n + QStringLiteral("_x"), "QDoubleSpinBox"},
                {n + QStringLiteral("_y"), "QDoubleSpinBox"},
                {n + QStringLiteral("_w"), "QDoubleSpinBox"},
                {n + QStringLiteral("_h"), "QDoubleSpinBox"}};
    }
    return {{n, "QWidget"}};
}

// 真正照抄 Qt 的 findChild<T *>(name) 语义：按 children() 顺序深度优先，返回**第一个**
// 「objectName 相等且继承自 T」的后代。
// 为什么不能"先按名字取任意控件、再判类型"：自动面板里 String 型参数的**容器 QWidget** 也被
// 命名成参数名（src/HalconNode.cpp:950 只对 Point/Rect/FilePath 跳过覆盖），而生产代码要的是
// 容器里那个 QLineEdit ⇒ 容器同名是既有形态、不是缺陷，只有按类型过滤才量得准。
// Qt6 的 QMetaObject::inherits 只收 QMetaObject*，不收类名字符串 ⇒ 自己沿 superClass() 链比名字
bool metaInherits(const QMetaObject *mo, const char *cls)
{
    for (; mo; mo = mo->superClass())
        if (qstrcmp(mo->className(), cls) == 0) return true;
    return false;
}

QWidget *findChildByNameAndClass(QWidget *root, const char *cls, const QString &name)
{
    const QObjectList &children = root->children();
    for (QObject *child : children) {
        QWidget *w = qobject_cast<QWidget *>(child);
        if (!w) continue;
        if (w->objectName() == name && metaInherits(w->metaObject(), cls)) return w;
        if (QWidget *hit = findChildByNameAndClass(w, cls, name)) return hit;
    }
    return nullptr;
}

} // namespace

class ParamPanelBindingTest : public QObject
{
    Q_OBJECT

private slots:
    void testUnnamedFindChildIsPositional();
    void testColorConversionPanelWritesToOwnWidget();
    void testImageSourcePanelWritesToOwnWidget();
    void testImageSourceRefreshKeepsParamTable();
    // U-4：paramSpecs × 面板 objectName 的完整性闸（全注册表，不只看有断言的字段）
    void testEveryParamSpecHasControlTheRefresherLooksFor();
    void testNoDuplicateParamDeclarations();
    void testU4GateHasTeethOnSyntheticProbes();
    void testExplicitEnumDataDrivesAutoPanel();
    // U-22（EXEC-12）：列表型参数（fieldDefs 的通用契约）自动面板编辑器与归一化
    void testVariantListParamDrivesAutoPanel();
    // U-7：刷新侧自身的查找名／控件类型／写入值（值级回读，不再只靠手抄镜像）
    void testRefreshSideEmitsNoWriteBackSignal();
    void testRefreshSideWritesIntoMirrorNamedControl();
    // U-16：建面板这一步本身（createAutoParamPanel 的播种段）受检
    void testCreationPhaseLeavesNoWriteBackTrace();     // T10：创建期不得有对外写回痕迹
    void testCreationSeedLandingLegIsPinned();          // T11：播种落在哪条腿／哪件控件的运行期读数
    // U-14：把「48 个真算子的值级扫描」从路线②变成闸（四腿，见 §3.17）
    void testRealOperatorsValueLevelPanelSweep();
    // U-17：把「载入侧（fromJson）对声明过区间的参数做钳制／回退」立成闸（见 §3.21）
    void testLoadPathClampsOutOfRangeSpecValues();
    void testInvalidSpecValuesFallBackAcrossEntryPoints();
    void testNodeDescriptorExposesParamsResultsPortsAndThread();
    // U-8：把「哪些算子一个参数声明都不发」立成显式名单闸（见 §3.22）
    void testOperatorsWithoutParamSpecsAreExactlyThisRoster();
    // U-5 T15：两处无名 findChild（FilePath 浏览按钮／变量引用内嵌腿）的「单候选」运行期读数
    // U-20 T16：悬空的 QTimer::singleShot（无上下文对象）在面板／节点销毁后照样跑吗（机制＋分腿＋全表面名单）
    void testPendingSingleShotIsNotDetonatedByNextEventLoop();
    void testUnnamedFindChildSitesAreSingleCandidate();
    // U-21 T17：insertReferenceInto 的返回值必须与「引用串真的落进了被写过的那个控件」一致
    void testReferenceInsertReturnsTrueOnlyWhenTheTextLanded();
    // 动态参数候选：节点发布运行时候选（设备名），面板只做补全，不把它伪装成静态 Enum
    void testDynamicParamCandidatesDriveCompletion();
    void testDeviceBindingUsesDynamicCandidatesAndConfigRevision();
};

// ── T1 最小复现：把 F-2 的悬空前提变成实测 ──
// 前提内容：无名 findChild<T>() 只按"子对象顺序"返回第一个匹配后代，与语义无关；
//          具名 findChild<T>(name) 才精确命中。第一个控件即便已有 objectName 也救不了后面字段
//          ——因为无名那次调用根本不看名字。
void ParamPanelBindingTest::testUnnamedFindChildIsPositional()
{
    QWidget panel;
    QVBoxLayout *layout = new QVBoxLayout(&panel);

    auto *alpha = new QComboBox();          // 面板里第一个 QComboBox（且已具名）
    alpha->setObjectName(QStringLiteral("alphaCombo"));
    alpha->addItems({QStringLiteral("A0"), QStringLiteral("A1"), QStringLiteral("A2")});
    auto *label = new QLabel(QStringLiteral("中间标签"));
    auto *beta = new QComboBox();           // 第二个：真正的"目标"
    beta->setObjectName(QStringLiteral("betaCombo"));
    beta->addItems({QStringLiteral("B0"), QStringLiteral("B1"), QStringLiteral("B2")});

    layout->addWidget(alpha);
    layout->addWidget(label);
    layout->addWidget(beta);

    // ① 无名查找 ⇒ 命中第一个（alpha），而不是语义上该被找的那个（beta）
    QVERIFY2(panel.findChild<QComboBox *>() == alpha,
             "无名 findChild 命中的不是第一个 QComboBox（本用例的前提被推翻，需重开结论）");
    QVERIFY2(panel.findChild<QComboBox *>() != beta,
             "无名 findChild 精确命中了 beta ⇒ 缺陷族不可能发生");

    // ② 具名查找 ⇒ 精确命中 beta（修复方向的可行性前提）
    QVERIFY2(panel.findChild<QComboBox *>(QStringLiteral("betaCombo")) == beta,
             "具名 findChild 未能命中 beta");

    // ③ findChildren 顺序 = 布局加入顺序（本套件用"创建期初始值/内容签名"识别，不依赖此条，
    //    这里只作为读数记录）
    QCOMPARE(panel.findChildren<QComboBox *>().size(), 2);
    QVERIFY(panel.findChildren<QComboBox *>().first() == alpha);
}

// ── T2 真节点（ColorConversionNode）──
// 面板里两个下拉框：inputImageCombo（第一个）、conversionTypeCombo（第二个）。
// 未修复时 updateParamPanel 用无名 findChild ⇒ 把 conversionType 写进 inputImageCombo。
void ParamPanelBindingTest::testColorConversionPanelWritesToOwnWidget()
{
    auto *node = new ColorConversionNode();
    node->init();
    QWidget *panel = node->createParamPanel();
    QVERIFY2(panel != nullptr, "createParamPanel 返回空");

    // 识别前置：面板里必须恰好两个下拉框，其中一个是六种转换类型
    QCOMPARE(panel->findChildren<QComboBox *>().size(), 2);
    QComboBox *typeCombo = comboByTexts(panel, ColorConversionNode().getAvailableConversions());
    QVERIFY2(typeCombo != nullptr,
             "识别前置失败：未能按内容签名唯一定位『转换类型』下拉框");
    QComboBox *otherCombo = nullptr;
    const QList<QComboBox *> combos = panel->findChildren<QComboBox *>();
    for (QComboBox *c : combos) {
        if (c != typeCombo) otherCombo = c;
    }
    QVERIFY2(otherCombo != nullptr, "识别前置失败：未找到输入图像下拉框");

    // 创建期读数：类型下拉框停在参数表默认值（RGB_TO_GRAY=0）
    QCOMPARE(node->getParam(QStringLiteral("conversionType")).toInt(), 0);
    QCOMPARE(typeCombo->currentIndex(), 0);

    const int inputIndexBefore = otherCombo->currentIndex();

    // 造一次"面板已建好、参数随后被改"的常规场景（改配置 / fromJson / 程序化下发）
    node->setParam(QStringLiteral("conversionType"), 4);   // HSV转RGB
    QCOMPARE(node->getParam(QStringLiteral("conversionType")).toInt(), 4);

    // 契约③探针：程序化刷新不该触发控件变更信号（用 currentTextChanged 避开 Qt6 下 currentIndexChanged 的重载歧义）
    QSignalSpy typeChangedSpy(typeCombo, &QComboBox::currentTextChanged);

    node->updateParamPanel(panel);

    // 契约①：参数值必须出现在**它自己的**控件上
    QCOMPARE(typeCombo->currentIndex(), 4);

    // 契约②：不得顺手挪动别的控件
    QCOMPARE(otherCombo->currentIndex(), inputIndexBefore);

    // 契约③：刷新只写控件，不回写参数表（变更信号数为 0 ⇒ 挂在其上的 lambda 不会被触发）
    QCOMPARE((int)typeChangedSpy.count(), 0);

    // 释放 ColorConversionNode::createParamPanel 里 100ms 的延迟初始化
    // （其 lambda 裸捕获 panel/this，必须在对象存活期内跑完）
    QTest::qWait(200);

    delete panel;
    delete node;
}

// ── T3 真节点（HalconImageSourceNode）──
// **修复前**该面板 createParamPanel 里没有任何 setObjectName，updateParamPanel 八次无名查找
// （4 个 QComboBox + 4 个 QLineEdit）⇒ 五个下拉框的写入全落在第一个（图像源类型）、
// 四个输入框的写入全落在第一个（文件路径）。
void ParamPanelBindingTest::testImageSourcePanelWritesToOwnWidget()
{
    auto *node = new HalconImageSourceNode();

    // 建面板**之前**先把四个行编辑框的值设成互不相同的已知量 ⇒
    // 创建期读数即可反证"按布局顺序的位置识别"没有认错控件。
    const QString pathBefore = QStringLiteral("E:/vfp_u1/before.png");
    node->setParam(QStringLiteral("sourceType"), 0);          // 本地文件
    node->setParam(QStringLiteral("filePath"), pathBefore);
    node->setParam(QStringLiteral("isDirectory"), true);      // 必须在 filePath 之后：setParam(filePath) 会用 isDir() 重置它
    node->setParam(QStringLiteral("exposureTime"), 1234.0);
    node->setParam(QStringLiteral("gain"), 5.0);
    node->setParam(QStringLiteral("frameRate"), 24.0);
    node->setParam(QStringLiteral("triggerMode"), 0);         // 软件触发
    node->setParam(QStringLiteral("pixelFormat"), QStringLiteral("默认"));

    QWidget *panel = node->createParamPanel();
    QVERIFY2(panel != nullptr, "createParamPanel 返回空");

    // ── 识别前置（组合框：内容签名）──
    const QStringList sourceTypes{QStringLiteral("本地文件"), QStringLiteral("相机")};
    const QStringList fileModes{QStringLiteral("单文件"), QStringLiteral("多文件(目录)")};
    const QStringList triggerModes{QStringLiteral("软件触发"), QStringLiteral("硬件触发"),
                                   QStringLiteral("自由运行")};
    const QStringList pixelFormats{QStringLiteral("默认"), QStringLiteral("Mono8"),
                                   QStringLiteral("RGB8"), QStringLiteral("BayerRG8")};
    QComboBox *sourceTypeCombo = comboByTexts(panel, sourceTypes);
    QComboBox *fileModeCombo = comboByTexts(panel, fileModes);
    QComboBox *triggerModeCombo = comboByTexts(panel, triggerModes);
    QComboBox *pixelFormatCombo = comboByTexts(panel, pixelFormats);
    QVERIFY2(sourceTypeCombo && fileModeCombo && triggerModeCombo && pixelFormatCombo,
             "识别前置失败：未能按内容签名唯一定位四个下拉框");

    // ── 识别前置（行编辑框：四个创建期初始值互不相同）──
    const QList<QLineEdit *> edits = lineEditsInLayoutOrder(panel);
    QCOMPARE(edits.size(), 4);
    QCOMPARE(edits.at(0)->text(), pathBefore);
    QCOMPARE(edits.at(1)->text(), QString::number(1234.0));
    QCOMPARE(edits.at(2)->text(), QString::number(5.0));
    QCOMPARE(edits.at(3)->text(), QString::number(24.0));

    // 创建期读数：下拉框停在各自参数值
    QCOMPARE(sourceTypeCombo->currentIndex(), 0);
    QCOMPARE(fileModeCombo->currentIndex(), 1);       // isDirectory=true ⇒ findData(true) 命中"多文件(目录)"
    QCOMPARE(triggerModeCombo->currentIndex(), 0);
    QCOMPARE(pixelFormatCombo->currentText(), QStringLiteral("默认"));

    // 造一次"面板已建好、参数随后被改"的常规场景
    const QString pathAfter = QStringLiteral("E:/vfp_u1/after.png");
    node->setParam(QStringLiteral("filePath"), pathAfter);
    node->setParam(QStringLiteral("isDirectory"), false);     // 多文件(目录) → 单文件
    node->setParam(QStringLiteral("exposureTime"), 4321.0);
    node->setParam(QStringLiteral("gain"), 7.5);
    node->setParam(QStringLiteral("frameRate"), 60.0);
    node->setParam(QStringLiteral("triggerMode"), 1);         // 硬件触发
    node->setParam(QStringLiteral("pixelFormat"), QStringLiteral("Mono8"));

    const int sourceTypeIndexBefore = sourceTypeCombo->currentIndex();
    // 契约③探针：程序化刷新不该触发变更信号（触发即经面板 lambda 回写参数、并把输入框标"脏"）。
    // 文件路径框未修复态会被别的字段串写 ⇒ 本探针自身也红；曝光时间框未修复态没被写过，只作"撤 QSignalBlocker"的探针。
    QSignalSpy pathChangedSpy(edits.at(0), &QLineEdit::textChanged);
    QSignalSpy exposureChangedSpy(edits.at(1), &QLineEdit::textChanged);
    node->updateParamPanel(panel);

    // 契约①：每个字段写回自己的控件
    QCOMPARE(edits.at(0)->text(), pathAfter);
    QCOMPARE(edits.at(1)->text(), QString::number(4321.0));
    QCOMPARE(edits.at(2)->text(), QString::number(7.5));
    QCOMPARE(edits.at(3)->text(), QString::number(60.0));
    QCOMPARE(fileModeCombo->currentIndex(), 0);
    QCOMPARE(triggerModeCombo->currentIndex(), 1);
    QCOMPARE(pixelFormatCombo->currentText(), QStringLiteral("Mono8"));

    // 契约②：刷新面板不得改动别的参数（无名查找会把后写进来的值串到别的字段上）
    QCOMPARE(node->getParam(QStringLiteral("sourceType")).toInt(), 0);
    QCOMPARE(sourceTypeCombo->currentIndex(), sourceTypeIndexBefore);
    QCOMPARE(node->getParam(QStringLiteral("filePath")).toString(), pathAfter);

    // 契约③：刷新只改控件显示，不触发变更信号（不回流参数表、不标脏）
    QCOMPARE((int)pathChangedSpy.count(), 0);
    QCOMPARE((int)exposureChangedSpy.count(), 0);

    delete panel;
    delete node;
}

// ── T4 契约②独立成例：刷新面板不得改动参数表 ──
// T3 里显示断言先中止 ⇒ "参数被写脏"那半句（T3 末尾的 getParam 断言）从未跑到；本例不看任何控件，
// 只在 updateParamPanel 前后读 getParam ⇒ 未修复态"写错控件→控件 lambda 回写 m_params"直接落在这里。
void ParamPanelBindingTest::testImageSourceRefreshKeepsParamTable()
{
    auto *node = new HalconImageSourceNode();
    node->setParam(QStringLiteral("sourceType"), 0);
    node->setParam(QStringLiteral("filePath"), QStringLiteral("E:/vfp_u1/before.png"));
    node->setParam(QStringLiteral("isDirectory"), true);
    node->setParam(QStringLiteral("exposureTime"), 1234.0);
    node->setParam(QStringLiteral("gain"), 5.0);
    node->setParam(QStringLiteral("frameRate"), 24.0);
    node->setParam(QStringLiteral("triggerMode"), 0);
    node->setParam(QStringLiteral("pixelFormat"), QStringLiteral("默认"));

    QWidget *panel = node->createParamPanel();
    QVERIFY2(panel != nullptr, "createParamPanel 返回空");

    const QString pathAfter = QStringLiteral("E:/vfp_u1/after.png");
    node->setParam(QStringLiteral("filePath"), pathAfter);
    node->setParam(QStringLiteral("isDirectory"), false);
    node->setParam(QStringLiteral("exposureTime"), 4321.0);
    node->setParam(QStringLiteral("gain"), 7.5);
    node->setParam(QStringLiteral("frameRate"), 60.0);
    node->setParam(QStringLiteral("triggerMode"), 1);
    node->setParam(QStringLiteral("pixelFormat"), QStringLiteral("Mono8"));

    node->updateParamPanel(panel);

    // 刷新只做"参数 → 控件"的单向推送 ⇒ 八个参数逐条等于刷新前那一刻的值
    QCOMPARE(node->getParam(QStringLiteral("sourceType")).toInt(), 0);
    QCOMPARE(node->getParam(QStringLiteral("filePath")).toString(), pathAfter);
    QCOMPARE(node->getParam(QStringLiteral("isDirectory")).toBool(), false);
    QCOMPARE(node->getParam(QStringLiteral("exposureTime")).toDouble(), 4321.0);
    QCOMPARE(node->getParam(QStringLiteral("gain")).toDouble(), 7.5);
    QCOMPARE(node->getParam(QStringLiteral("frameRate")).toDouble(), 60.0);
    QCOMPARE(node->getParam(QStringLiteral("triggerMode")).toInt(), 1);
    QCOMPARE(node->getParam(QStringLiteral("pixelFormat")).toString(), QStringLiteral("Mono8"));

    delete panel;
    delete node;
}

// ── U-4 全表闸（T5／T6 共享一次扫描口径）──
namespace {

struct SweepResult {
    int nodesWithSpecs = 0;   // 有 paramSpecs 的算子数
    int specs = 0;            // 参数声明总数
    int lookups = 0;          // 面板查找次数（Point／Rect 一次贡献 2／4 次）
    QStringList misses;       // 刷新时按 (名字+类型) 取不到控件 —— 本闸的判红项
    QStringList threw;        // createParamPanel 抛异常（本条不判"为什么抛"，只记"没扫到"）
    QStringList dupNames;     // 同一算子里重复声明的参数名（本闸判红项之二）
    QStringList noSpecIds;    // paramSpecs 为空的算子 id（informational：本闸对它们无从判定）
    int pointRectSpecs = 0;   // Point／Rect 声明条数：本仓若为 0，则复合控件那两条口径本轮无从实测
    int namedWrongClass = 0;  // misses 的子集：面板里确有同名控件，但类型不是刷新代码要的那个

    int okLookups() const { return lookups - misses.size(); }
};

QByteArray typeTag(ParamType t)
{
    switch (t) {
    case ParamType::Int: return "Int";
    case ParamType::Double: return "Double";
    case ParamType::Bool: return "Bool";
    case ParamType::String: return "String";
    case ParamType::Enum: return "Enum";
    case ParamType::FilePath: return "FilePath";
    case ParamType::Point: return "Point";
    case ParamType::Rect: return "Rect";
    case ParamType::MultiLine: return "MultiLine";
    case ParamType::VariantList: return "VariantList";
    }
    return "Unknown";
}

// findings 全部用 ASCII：QtTest 日志经 cp936 控制台会把中文打成乱码（推进计划 §3.9 表 3 记过），
// 而本闸的产出正是"逐条可照抄的明细"，读不了的明细等于没取证。

// 单个算子：参数声明 → 面板控件的逐条核对。调用方负责 init() 与 delete。
// 拆出来是为了让 T7 能用一个合成节点**单独喂**进同一套判定来验闸的牙齿，不必改产品代码。
void sweepNodePanel(const QString &idTag, HalconNode *node, SweepResult &r)
{
    const ParamSpecList specs = node->paramSpecs();
    if (specs.isEmpty()) {
        r.noSpecIds << idTag;
        return;
    }
    ++r.nodesWithSpecs;
    r.specs += specs.size();

    QHash<QString, int> declared;
    for (const ParamSpec &s : specs) {
        if (s.type == ParamType::Point || s.type == ParamType::Rect) ++r.pointRectSpecs;
        declared.insert(s.name, declared.value(s.name) + 1);
    }
    // 同名参数被声明两次：registerParam 会把默认值写进同一个 m_params 键两遍，自动面板 then
    // 给两个控件同一个 objectName ⇒ 刷新时只有第一个拿得到值，第二个永远显示旧值（F-2 同族）。
    // （"两个不同参数名命中同一个控件实例"这里不查：一个控件只有一个 objectName，精确匹配下不可达。）
    for (auto it = declared.constBegin(); it != declared.constEnd(); ++it) {
        if (it.value() > 1)
            r.dupNames << QStringLiteral("%1 :: param=%2 declared %3 times")
                              .arg(idTag, it.key()).arg(it.value());
    }

    QWidget *panel = nullptr;
    try {
        panel = node->createParamPanel();
    } catch (...) {
        r.threw << QStringLiteral("%1 :: createParamPanel threw").arg(idTag);
        return;
    }
    if (!panel) {
        r.misses << QStringLiteral("%1 :: createParamPanel returned nullptr").arg(idTag);
        return;
    }

    for (const ParamSpec &s : specs) {
        const QList<NamedControl> wants = controlsTheRefresherLooksFor(s);
        for (const NamedControl &c : wants) {
            ++r.lookups;
            QWidget *w = findChildByNameAndClass(panel, c.cls, c.name);
            if (!w && c.altCls)
                w = findChildByNameAndClass(panel, c.altCls, c.name);
            if (w) continue;
            QWidget *anyName = panel->findChild<QWidget *>(c.name);
            QString detail;
            if (anyName) {
                ++r.namedWrongClass;
                detail = QStringLiteral(" ; a widget with this name exists but it is %1")
                             .arg(QString::fromLatin1(anyName->metaObject()->className()));
            }
            r.misses << QStringLiteral("%1 :: param=%2 type=%3 -> updateAutoParamPanel looks for "
                                       "objectName=\"%4\" class=%5, not found%6")
                            .arg(idTag, s.name, typeTag(s.type), c.name, c.cls, detail);
        }
    }
    if (!panel->parent()) delete panel;   // 自动面板返回未挂父的顶层控件
}

SweepResult sweepRegisteredParamPanels(QObject *parent)
{
    SweepResult r;
    const QList<NodeRegistration> regs = NodeRegistry::instance().all();
    for (const NodeRegistration &reg : regs) {
        HalconNode *node = qobject_cast<HalconNode *>(NodeRegistry::instance().createById(reg.id, parent));
        if (!node) {
            r.misses << QStringLiteral("%1 :: createById returned null or non-HalconNode").arg(reg.id);
            continue;
        }
        node->init();   // 参数在 init() 里注册（与 FlowScene::createNode 同一条路径）
        sweepNodePanel(reg.id, node, r);
        delete node;
    }
    return r;
}

void dumpSweep(const char *caseTag, const SweepResult &r)
{
    qWarning().noquote() << QStringLiteral("[U4-SWEEP %1] nodesWithSpecs=%2 specs=%3 lookups=%4 ok=%5 "
                                           "misses=%6 (namedWrongClass=%7) threw=%8 dupNames=%9 noSpecs=%10 "
                                           "pointRectSpecs=%11")
                                .arg(caseTag).arg(r.nodesWithSpecs).arg(r.specs).arg(r.lookups)
                                .arg(r.okLookups()).arg(r.misses.size()).arg(r.namedWrongClass)
                                .arg(r.threw.size()).arg(r.dupNames.size()).arg(r.noSpecIds.size())
                                .arg(r.pointRectSpecs);
    for (const QString &line : r.misses)   qWarning().noquote() << "  MISS   " << line;
    for (const QString &line : r.threw)    qWarning().noquote() << "  THREW  " << line;
    for (const QString &line : r.dupNames) qWarning().noquote() << "  DUP    " << line;
    qWarning().noquote() << "  NOSPECS " << r.noSpecIds.join(QStringLiteral(","));
}

} // namespace

// ── T5（U-4）：每个参数声明都必须有"刷新代码取到的那个控件" ──
// 咬的正是 §3.7 登记的边界：T1～T4 只护住"有断言的字段"，名字拼错／控件根本没建在别的字段上
// 会静默通过。本条不依赖任何字段断言，直接按生产代码的查找口径扫全表。
void ParamPanelBindingTest::testEveryParamSpecHasControlTheRefresherLooksFor()
{
    registerAllNodes();
    QVERIFY2(NodeRegistry::instance().all().size() > 60,
             qPrintable(QStringLiteral("注册表规模异常：%1").arg(NodeRegistry::instance().all().size())));

    const SweepResult r = sweepRegisteredParamPanels(this);
    dumpSweep("T5", r);
    // 扫描本身不得是空转：否则"0 miss"只是因为什么都没扫（同 registryIsNotEmpty 那条教训）
    QVERIFY2(r.nodesWithSpecs > 40,
             qPrintable(QStringLiteral("本闸只扫到 %1 个带参数声明的算子，口径已失效").arg(r.nodesWithSpecs)));
    QVERIFY2(r.lookups > 200,
             qPrintable(QStringLiteral("本闸只核了 %1 次面板查找，口径已失效").arg(r.lookups)));

    QStringList problems = r.misses + r.threw;
    QVERIFY2(problems.isEmpty(),
             qPrintable(QStringLiteral("U4-INCOMPLETE: %1 条参数在面板里取不到刷新用控件"
                                        "（明细见上方 [U4-SWEEP T5]）\n%2")
                            .arg(problems.size()).arg(problems.join(QStringLiteral("\n")))));
}

// ── T6（U-4）：同一算子内不得重复声明同名参数 ──
// 重复声明时 registerParam 把默认值写进同一个 m_params 键两遍，自动面板又给两个控件同一个
// objectName ⇒ 刷新只有第一个控件拿得到值，第二个永远显示旧值（§3.6 F-2 同族，且不靠字段断言就可检）。
void ParamPanelBindingTest::testNoDuplicateParamDeclarations()
{
    registerAllNodes();
    const SweepResult r = sweepRegisteredParamPanels(this);
    dumpSweep("T6", r);
    QVERIFY2(r.nodesWithSpecs > 40,
             qPrintable(QStringLiteral("本闸只扫到 %1 个带参数声明的算子，口径已失效").arg(r.nodesWithSpecs)));

    QVERIFY2(r.dupNames.isEmpty(),
             qPrintable(QStringLiteral("U4-DUP: %1 个参数名在同一算子里被声明多次"
                                        "（明细见上方 [U4-SWEEP T6]）\n%2")
                            .arg(r.dupNames.size()).arg(r.dupNames.join(QStringLiteral("\n")))));
}

void ParamPanelBindingTest::testExplicitEnumDataDrivesAutoPanel()
{
    class EnumDataProbe final : public HalconNode {
    public:
        void init() override
        {
            HalconNode::init();
            registerParams({makeEnumDataParam(
                QStringLiteral("mode"), QStringLiteral("slow"),
                {QStringLiteral("慢速"), QStringLiteral("快速")},
                {QStringLiteral("slow"), QStringLiteral("fast")},
                QStringLiteral("模式"))});
        }
    };

    EnumDataProbe node;
    node.init();
    QWidget *panel = node.createParamPanel();
    QVERIFY(panel);
    auto *combo = panel->findChild<QComboBox *>(QStringLiteral("mode"));
    QVERIFY(combo);
    QCOMPARE(combo->count(), 2);
    QCOMPARE(combo->itemData(0).toString(), QStringLiteral("slow"));
    QCOMPARE(combo->itemData(1).toString(), QStringLiteral("fast"));
    QCOMPARE(combo->currentIndex(), 0);

    combo->setCurrentIndex(1);   // 用户选择必须写 itemData，而不是 int 索引
    QCOMPARE(node.getParam(QStringLiteral("mode")).toString(), QStringLiteral("fast"));

    node.setParam(QStringLiteral("mode"), QStringLiteral("slow"));
    node.updateParamPanel(panel);
    QCOMPARE(combo->currentIndex(), 0);
    node.setParam(QStringLiteral("mode"), 1);   // 旧索引输入兼容并规范化为显式值
    QCOMPARE(node.getParam(QStringLiteral("mode")).toString(), QStringLiteral("fast"));
    node.updateParamPanel(panel);
    QCOMPARE(combo->currentIndex(), 1);
    delete panel;
}

// U-22（EXEC-12）：列表型参数的通用契约。
// 背景：fieldDefs 原先靠 ProtocolParseNode 的专用 setParam 分支冒充“配置”，既没有类型声明，
// 也无法参与帮助/归一化。本轮把它收成 ParamType::VariantList：自动面板给 JSON 文本编辑器，
// 只接受 JSON 数组；非法文本不得改动参数表；刷新只改显示、不发写回信号；元素原样保留
// （非法/缺失 index 由执行期共享校验拒绝，面板不得提前改成 0）。
void ParamPanelBindingTest::testVariantListParamDrivesAutoPanel()
{
    class ListProbe final : public HalconNode {
    public:
        explicit ListProbe(const QVariantList &def) : m_def(def) {}
        void init() override
        {
            HalconNode::init();
            ParamSpec spec;
            spec.name = QStringLiteral("items");
            spec.type = ParamType::VariantList;
            spec.defaultValue = m_def;
            spec.label = QStringLiteral("列表");
            registerParams({spec});
        }
    private:
        QVariantList m_def;
    };

    const QVariantList defList = {
        QVariantMap{{QStringLiteral("name"), QStringLiteral("Field_0")},
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("index"), 0}}};
    ListProbe node(defList);
    node.init();
    const ParamSpecList specs = node.paramSpecs();
    QCOMPARE(specs.size(), 1);
    QCOMPARE(specs.constFirst().type, ParamType::VariantList);

    QWidget *panel = node.createParamPanel();
    QVERIFY(panel);
    auto *edit = panel->findChild<QPlainTextEdit *>(QStringLiteral("items"));
    QVERIFY(edit);
    QCOMPARE(QJsonDocument::fromJson(edit->toPlainText().toUtf8()).array().size(), 1);

    // 用户编辑合法 JSON 数组 ⇒ 参数表按列表存；配置版本恰好推进一次。
    const QVariantList twoFields = {
        QVariantMap{{QStringLiteral("name"), QStringLiteral("X")},
                    {QStringLiteral("type"), QStringLiteral("int")},
                    {QStringLiteral("index"), 0}},
        QVariantMap{{QStringLiteral("name"), QStringLiteral("Y")},
                    {QStringLiteral("type"), QStringLiteral("float")},
                    {QStringLiteral("index"), 1}}};
    const quint64 beforeEdit = ThreadSafeParams::configurationRevision(node.paramCore());
    edit->setPlainText(QString::fromUtf8(
        QJsonDocument(QJsonArray::fromVariantList(twoFields)).toJson(QJsonDocument::Compact)));
    QVERIFY(node.getParam(QStringLiteral("items")).toList() == twoFields);
    QCOMPARE(ThreadSafeParams::configurationRevision(node.paramCore()), beforeEdit + 1);

    // 非法 JSON / 非数组 JSON 不得改动参数表（夹具里也不能静默清空成默认值）。
    const QVariantList stored = node.getParam(QStringLiteral("items")).toList();
    edit->setPlainText(QStringLiteral("not-json"));
    QVERIFY(node.getParam(QStringLiteral("items")).toList() == stored);
    edit->setPlainText(QStringLiteral("{\"not\":\"array\"}"));
    QVERIFY(node.getParam(QStringLiteral("items")).toList() == stored);
    QCOMPARE(ThreadSafeParams::configurationRevision(node.paramCore()), beforeEdit + 1);

    // 刷新：只改显示，不发写回信号；列表元素（含非法 index）原样回读。
    QVariantList withBadIndex = stored;
    QVariantMap bad = withBadIndex.constFirst().toMap();
    bad.insert(QStringLiteral("index"), QStringLiteral("abc"));
    withBadIndex[0] = bad;
    node.setParam(QStringLiteral("items"), withBadIndex);
    const quint64 afterWrite = ThreadSafeParams::configurationRevision(node.paramCore());
    QCOMPARE(afterWrite, beforeEdit + 2);
    QSignalSpy spy(edit, &QPlainTextEdit::textChanged);
    node.updateParamPanel(panel);
    QCOMPARE(spy.count(), 0);
    QCOMPARE(ThreadSafeParams::configurationRevision(node.paramCore()), afterWrite);
    QCOMPARE(QJsonDocument::fromJson(edit->toPlainText().toUtf8()).array().size(), 2);
    QCOMPARE(node.getParam(QStringLiteral("items")).toList().first().toMap()
                 .value(QStringLiteral("index")).toString(),
             QStringLiteral("abc"));
    delete panel;
}

// ── T7（U-4）：本闸的牙齿自证——四个合成夹具各喂一种坏形态（或一种无人可检的口径）进同一套判定 ──
// 为什么用合成夹具而不是只改产品代码：产品面板 0 命中（T5／T6 当前全绿）时，"闸没报警"与
// "闸根本不会报警"在跑次里长得一样。四个臂各自钉一个桶的确切计数，空转的桶当场红。
namespace {

enum ProbeMode { OkProbe, DupNameProbe, MissingControlProbe, CompositeSpecProbe };

class U4ProbeNode : public HalconNode
{
public:
    explicit U4ProbeNode(ProbeMode mode) : m_mode(mode) {}

    void init() override
    {
        HalconNode::init();
        if (m_mode == CompositeSpecProbe) {
            // 本仓产品代码里 Point／Rect 声明条数为 0（T5 跑次的 pointRectSpecs），后缀口径
            // （_x／_y／_w／_h）没有产品目标可检 ⇒ 只能由本臂钉住，否则那条分支是空写的。
            ParamSpec pt;
            pt.name = QStringLiteral("center");
            pt.type = ParamType::Point;
            pt.defaultValue = QPointF(3.0, 4.0);
            pt.label = QStringLiteral("中心点");
            ParamSpec rc;
            rc.name = QStringLiteral("roi");
            rc.type = ParamType::Rect;
            rc.defaultValue = QRectF(1.0, 2.0, 30.0, 40.0);
            rc.label = QStringLiteral("区域");
            registerParams({pt, rc});
            return;
        }
        if (m_mode == DupNameProbe) {
            // 同一参数名声明两次（第二个本意是另一个字段）
            registerParams({makeDoubleParam(QStringLiteral("alpha"), 1.0, 0.0, 100.0,
                                            QStringLiteral("A")),
                            makeDoubleParam(QStringLiteral("alpha"), 2.0, 0.0, 100.0,
                                            QStringLiteral("B"))});
        } else {
            registerParams({makeDoubleParam(QStringLiteral("alpha"), 1.0, 0.0, 100.0,
                                            QStringLiteral("A")),
                            makeDoubleParam(QStringLiteral("beta"), 2.0, 0.0, 100.0,
                                            QStringLiteral("B"))});
        }
    }

    QWidget *createParamPanel() override
    {
        if (m_mode != MissingControlProbe) return createAutoParamPanel();
        // 坏形态：alpha 压根没建控件；beta 建了个**同名但类型不对**的裸 QWidget
        auto *panel = new QWidget();
        auto *wrongClass = new QWidget(panel);
        wrongClass->setObjectName(QStringLiteral("beta"));
        return panel;
    }

private:
    ProbeMode m_mode;
};

} // namespace

void ParamPanelBindingTest::testU4GateHasTeethOnSyntheticProbes()
{
    // 臂①对照：一切正常 ⇒ 任何桶都不许响（否则 T5／T6 的红可以是"闸见谁都咬"）
    {
        U4ProbeNode node(OkProbe);
        node.init();
        SweepResult r;
        sweepNodePanel(QStringLiteral("OkProbe"), &node, r);
        dumpSweep("T7-OK", r);
        QCOMPARE(r.nodesWithSpecs, 1);
        QCOMPARE(r.lookups, 2);
        QCOMPARE(r.misses.size(), 0);
        QCOMPARE(r.dupNames.size(), 0);
        QCOMPARE(r.threw.size(), 0);
    }
    // 臂②：重复声明由 registerParam 按名字去重，保留后声明并在描述表中只剩一条
    {
        U4ProbeNode node(DupNameProbe);
        node.init();
        SweepResult r;
        sweepNodePanel(QStringLiteral("DupNameProbe"), &node, r);
        dumpSweep("T7-DUP", r);
        QCOMPARE(r.dupNames.size(), 0);
        QCOMPARE(r.misses.size(), 0);
        QCOMPARE(node.paramSpecs().size(), 1);
        QCOMPARE(node.paramSpecs().constFirst().label, QStringLiteral("B"));
        QCOMPARE(node.paramSpecs().constFirst().defaultValue.toDouble(), 2.0);
    }
    // 臂③：控件缺失／同名不同类型 ⇒ misses 恰 2，其中 namedWrongClass 恰 1
    {
        U4ProbeNode node(MissingControlProbe);
        node.init();
        SweepResult r;
        sweepNodePanel(QStringLiteral("MissingControlProbe"), &node, r);
        dumpSweep("T7-MISS", r);
        QCOMPARE(r.misses.size(), 2);
        QCOMPARE(r.namedWrongClass, 1);
        QCOMPARE(r.dupNames.size(), 0);
    }
    // 臂④：Point／Rect 后缀口径（_x／_y 与 _x／_y／_w／_h）——一次声明贡献 2／4 次查找
    // 产品代码里这条口径 0 目标（T5 跑次 pointRectSpecs=0），只能由本臂钉住：计数不对或全 miss
    // 都当场红，免得那条分支在没人看的时候被改坏成空写。
    {
        U4ProbeNode node(CompositeSpecProbe);
        node.init();
        SweepResult r;
        sweepNodePanel(QStringLiteral("CompositeSpecProbe"), &node, r);
        dumpSweep("T7-COMPOSITE", r);
        QCOMPARE(r.specs, 2);
        QCOMPARE(r.pointRectSpecs, 2);
        QCOMPARE(r.lookups, 6);
        QCOMPARE(r.misses.size(), 0);
        QCOMPARE(r.namedWrongClass, 0);
    }
}

// ── T8（U-7）：刷新侧本身变成被检对象 ──
// §3.10 的 C4b／C4 实测过：只坏 updateAutoParamPanel 的查找名或写入值，T5～T7 全绿——因为那份
// (名字,类型) 清单是"闸单方面抄写"的。本条把抄写关系变成自检：仍只按同一份镜像清单
// controlsTheRefresherLooksFor 认出控件，然后走真实刷新路径（改参数表 → updateParamPanel）
// 回读**同一批控件实例**的显示值 ⇒ 刷新侧改查找名／换控件类型／写错值都当场红。
// 边界（不越界声明）：九臂是**合成夹具**、一次一个参数，不进 48 个真算子 ⇒ U-7 的②
// （真算子值级扫描）与手写面板仍归 §3.10 的 U-8／§3.7 表 1 那条路。
namespace {

enum U7Arm { ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath, ArmMultiLine,
             ArmEnum, ArmPoint, ArmRect };

const char *u7ArmTag(U7Arm arm)
{
    switch (arm) {
    case ArmInt: return "Int";
    case ArmDouble: return "Double";
    case ArmBool: return "Bool";
    case ArmString: return "String";
    case ArmFilePath: return "FilePath";
    case ArmMultiLine: return "MultiLine";
    case ArmEnum: return "Enum";
    case ArmPoint: return "Point";
    case ArmRect: return "Rect";
    }
    return "?";
}

QString u7BeforeText() { return QStringLiteral("u7before"); }
QString u7AfterText()  { return QStringLiteral("u7after"); }

ParamSpec u7Spec(const QString &name, ParamType type, const QVariant &def)
{
    ParamSpec s;
    s.name = name; s.type = type; s.defaultValue = def;
    s.label = QStringLiteral("U7");
    return s;
}

// 只认控件"显示的是什么"，按镜像清单点名的类各取一次
QString u7DisplayOf(QWidget *w)
{
    if (auto *x = qobject_cast<QSpinBox *>(w)) return QString::number(x->value());
    if (auto *x = qobject_cast<QDoubleSpinBox *>(w)) return QString::number(x->value(), 'f', 4);
    if (auto *x = qobject_cast<QCheckBox *>(w)) return x->isChecked() ? QStringLiteral("1") : QStringLiteral("0");
    if (auto *x = qobject_cast<QLineEdit *>(w)) return x->text();
    if (auto *x = qobject_cast<QPlainTextEdit *>(w)) return x->toPlainText();
    if (auto *x = qobject_cast<QComboBox *>(w)) return QString::number(x->currentIndex());
    if (auto *t = qobject_cast<QTableWidget *>(w)) {
        // 手写列表面板（ProtocolParseNode 的字段表）：按“名字|类型|索引”逐行回读，
        // 只用于 U14 手写桶的“两轮显示必须不同”弱断言。
        QStringList rows;
        for (int r = 0; r < t->rowCount(); ++r) {
            QStringList cells;
            cells << (t->item(r, 0) ? t->item(r, 0)->text() : QString());
            auto *combo = qobject_cast<QComboBox *>(t->cellWidget(r, 1));
            cells << (combo ? combo->currentText() : QString());
            cells << (t->item(r, 2) ? t->item(r, 2)->text() : QString());
            rows << cells.join(QLatin1Char('|'));
        }
        return rows.join(QLatin1Char('\n'));
    }
    return QStringLiteral("<unhandled class>");
}

// T9（U-15）用两件小工具，口径逐条抄自 src/HalconNode.cpp 的 createAutoParamPanel：
//   u9SpyOf   ＝「产品把这个控件的哪条信号接回 setParam」（§3.14 表 0 的 13 条写回线）
//   u9ProbeWrite＝直接写同一个控件一次，用来证明 spy 确实挂在"那个对象的那条信号"上
QSignalSpy *u9SpyOf(QWidget *w)
{
    if (auto *x = qobject_cast<QSpinBox *>(w))
        return new QSignalSpy(x, qOverload<int>(&QSpinBox::valueChanged));
    if (auto *x = qobject_cast<QDoubleSpinBox *>(w))
        return new QSignalSpy(x, qOverload<double>(&QDoubleSpinBox::valueChanged));
    if (auto *x = qobject_cast<QCheckBox *>(w))
        return new QSignalSpy(x, &QCheckBox::toggled);
    if (auto *x = qobject_cast<QPlainTextEdit *>(w))
        return new QSignalSpy(x, &QPlainTextEdit::textChanged);
    if (auto *x = qobject_cast<QLineEdit *>(w))
        return new QSignalSpy(x, &QLineEdit::textChanged);
    if (auto *x = qobject_cast<QComboBox *>(w))
        return new QSignalSpy(x, qOverload<int>(&QComboBox::currentIndexChanged));
    return nullptr;
}

bool u9ProbeWrite(QWidget *w)
{
    if (auto *x = qobject_cast<QSpinBox *>(w)) { x->setValue(x->value() + 7); return true; }
    if (auto *x = qobject_cast<QDoubleSpinBox *>(w)) { x->setValue(x->value() + 7.0); return true; }
    if (auto *x = qobject_cast<QCheckBox *>(w)) { x->toggle(); return true; }
    if (auto *x = qobject_cast<QPlainTextEdit *>(w)) { x->setPlainText(QStringLiteral("u9probe")); return true; }
    if (auto *x = qobject_cast<QLineEdit *>(w)) { x->setText(QStringLiteral("u9probe")); return true; }
    if (auto *x = qobject_cast<QComboBox *>(w)) {
        x->setCurrentIndex((x->currentIndex() + 1) % qMax(1, x->count()));
        return true;
    }
    return false;
}

// T10（U-16）用：把控件"当前显示的值"原样再写一次（不包 blocker）。覆盖的类与 u9SpyOf 一一对应。
// 这条不是推断：§3.14 把"播的初值等于表里的当前值 ⇒ 看不出来"当**前提**写着，本轮把它跑成读数
// （同值写回到底发不发射、发射了会不会改表／点定时器），逐臂记进 u16 的 dump 行。
bool u10SameValueWrite(QWidget *w)
{
    if (auto *x = qobject_cast<QSpinBox *>(w)) { x->setValue(x->value()); return true; }
    if (auto *x = qobject_cast<QDoubleSpinBox *>(w)) { x->setValue(x->value()); return true; }
    if (auto *x = qobject_cast<QCheckBox *>(w)) { x->setChecked(x->isChecked()); return true; }
    if (auto *x = qobject_cast<QPlainTextEdit *>(w)) { x->setPlainText(x->toPlainText()); return true; }
    if (auto *x = qobject_cast<QLineEdit *>(w)) { x->setText(x->text()); return true; }
    if (auto *x = qobject_cast<QComboBox *>(w)) { x->setCurrentIndex(x->currentIndex()); return true; }
    return false;
}

// 两份参数表快照的差异 → 一行可读文字（失败消息里必须看得见"哪个键从什么变成什么"）
QString u10TableDiffText(const QMap<QString, QVariant> &before, const QMap<QString, QVariant> &after)
{
    QStringList out;
    const QStringList keys = QMap<QString, QVariant>(before).keys() + QMap<QString, QVariant>(after).keys();
    QSet<QString> seen;
    for (const QString &k : keys) {
        if (seen.contains(k)) continue;
        seen.insert(k);
        const QVariant b = before.value(k), a = after.value(k);
        if (b == a && before.contains(k) == after.contains(k)) continue;
        QString bs, as;
        QDebug(&bs) << b;
        QDebug(&as) << a;
        out << QStringLiteral("%1: %2 -> %3").arg(k, bs, as);
    }
    return out.join(QStringLiteral(" ; "));
}

// T11 用：往上一路爬到「父件挂着 QFormLayout」的那一层 ⇒ 这一层的 widget 就是 form 的 field 槽位上
// 的东西，也正是 createAutoParamPanel 里的局部变量 editor。用它就能实测「:982 的
// qobject_cast<QLineEdit *>(editor) 到底能不能成立」，而不是靠读盘推。
QWidget *fieldOfWidget(QWidget *w)
{
    QWidget *cur = w;
    while (cur && cur->parentWidget()) {
        if (qobject_cast<QFormLayout *>(cur->parentWidget()->layout()))
            return cur;
        cur = cur->parentWidget();
    }
    return nullptr;
}

// T11 用：**不限类**按 objectName 找后代里第一个叫这个名字的 widget。
// findChildByNameAndClass 问的是"有没有该类且具名的控件"，这里问的是"面板里到底存不存在
// 一个叫参数名本身的对象"——两把尺子合起来才能把 :950（单值类型具名覆盖）与 :946～:948
// （复合／容器类型不覆盖）这两条口径分别钉住。
QWidget *widgetNamedAnywhere(QWidget *root, const QString &name)
{
    const QList<QWidget *> all = root->findChildren<QWidget *>();
    for (QWidget *w : all) {
        if (w->objectName() == name) return w;
    }
    return nullptr;
}


// 一个臂＝一种 ParamType，只声明一个参数，控件全部由产品的自动面板建出来
class U7TypeFixture : public HalconNode
{
public:
    explicit U7TypeFixture(U7Arm arm) : m_arm(arm) {}

    void init() override
    {
        HalconNode::init();
        const QString name = QStringLiteral("alpha");
        switch (m_arm) {
        case ArmInt:
            registerParams({makeIntParam(name, 10, 0, 100, QStringLiteral("U7"))});
            break;
        case ArmDouble:
            registerParams({makeDoubleParam(name, 1.5, 0.0, 100.0, QStringLiteral("U7"))});
            break;
        case ArmBool:
            registerParams({makeBoolParam(name, false, QStringLiteral("U7"))});
            break;
        case ArmString:
            registerParams({makeStringParam(name, u7BeforeText(), QStringLiteral("U7"))});
            break;
        case ArmFilePath:
            registerParams({makeFilePathParam(name, u7BeforeText(), QStringLiteral("U7"))});
            break;
        case ArmMultiLine:
            registerParams({u7Spec(name, ParamType::MultiLine, u7BeforeText())});
            break;
        case ArmEnum:
            registerParams({makeEnumParam(name, 0,
                                          {QStringLiteral("e0"), QStringLiteral("e1"),
                                           QStringLiteral("e2")}, QStringLiteral("U7"))});
            break;
        case ArmPoint:
            registerParams({u7Spec(name, ParamType::Point, QPointF(1.0, 2.0))});
            break;
        case ArmRect:
            registerParams({u7Spec(name, ParamType::Rect, QRectF(1.0, 2.0, 3.0, 4.0))});
            break;
        }
    }

    // 面板建好后只改参数表（不碰任何控件），制造"面板已存在、参数随后变了"的常规场景
    void applyAfterValues()
    {
        const QString name = QStringLiteral("alpha");
        switch (m_arm) {
        case ArmInt: setParam(name, 20); break;
        case ArmDouble: setParam(name, 2.5); break;
        case ArmBool: setParam(name, true); break;
        case ArmString: case ArmFilePath: case ArmMultiLine:
            setParam(name, u7AfterText()); break;
        case ArmEnum: setParam(name, 2); break;
        case ArmPoint: setParam(name, QPointF(5.0, 6.0)); break;
        case ArmRect: setParam(name, QRectF(7.0, 8.0, 9.0, 10.0)); break;
        }
    }

    QStringList beforeDisplays() const
    {
        switch (m_arm) {
        case ArmInt: return {QStringLiteral("10")};
        case ArmDouble: return {QStringLiteral("1.5000")};
        case ArmBool: return {QStringLiteral("0")};
        case ArmString: case ArmFilePath: case ArmMultiLine: return {u7BeforeText()};
        case ArmEnum: return {QStringLiteral("0")};
        case ArmPoint: return {QStringLiteral("1.0000"), QStringLiteral("2.0000")};
        case ArmRect: return {QStringLiteral("1.0000"), QStringLiteral("2.0000"),
                              QStringLiteral("3.0000"), QStringLiteral("4.0000")};
        }
        return {};
    }

    QStringList afterDisplays() const
    {
        switch (m_arm) {
        case ArmInt: return {QStringLiteral("20")};
        case ArmDouble: return {QStringLiteral("2.5000")};
        case ArmBool: return {QStringLiteral("1")};
        case ArmString: case ArmFilePath: case ArmMultiLine: return {u7AfterText()};
        case ArmEnum: return {QStringLiteral("2")};
        case ArmPoint: return {QStringLiteral("5.0000"), QStringLiteral("6.0000")};
        case ArmRect: return {QStringLiteral("7.0000"), QStringLiteral("8.0000"),
                              QStringLiteral("9.0000"), QStringLiteral("10.0000")};
        }
        return {};
    }

    // T9（U-15）用：把"刷新一旦发写回信号会造成什么"变成可观察量。
    // m_autoPreviewEnabled 默认 false（include/HalconNode.h:133），预览防抖定时器在构造函数里
    // 建好并设成 300ms 单次触发（src/HalconNode.cpp:39），所以"刷新有没有回头踩 setParam"
    // 就看这一步之后定时器是否又被点起来。
    bool previewTimerActive() const { return m_previewTimer && m_previewTimer->isActive(); }
    void stopPreviewTimer()
    {
        if (m_previewTimer)
            m_previewTimer->stop();
    }

    // T10（U-16）用：建面板期间「有没有人写回参数表」＝比较这两次快照
    QMap<QString, QVariant> tableSnapshot() const { return m_params.snapshot(); }
    // T11 用：绕开 setParam 的范围钳制直写表，造"表里本来就存着越界值"的现场
    //（生产上这条路真实存在：m_params 可被直接写下发／旧方案载入的值不会被 spec 夹住）
    void writeTableDirect(const QVariant &v) { setParamDirect(QStringLiteral("alpha"), v); }
    // 该臂能否做"越界读数"：给不出（无效 QVariant）的臂跳过这一条腿
    QVariant outOfRangeValue() const
    {
        switch (m_arm) {
        case ArmInt: return 300;            // spec 声明 0..100
        case ArmDouble: return 1234.5;      // spec 声明 0.0..100.0
        case ArmEnum: return 7;             // 只有 e0／e1／e2 三项
        default: return QVariant();
        }
    }
    // 越界表值在面板上会被夹成什么（运行期回读要等于它；参数表侧仍应留着越界值）
    QString outOfRangeDisplay() const
    {
        switch (m_arm) {
        case ArmInt: return QStringLiteral("100");
        case ArmDouble: return QStringLiteral("100.0000");
        case ArmEnum: return QStringLiteral("2");
        default: return QString();
        }
    }

private:
    U7Arm m_arm;
};

} // namespace

void ParamPanelBindingTest::testRefreshSideWritesIntoMirrorNamedControl()
{
    const QList<U7Arm> arms = {ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath,
                               ArmMultiLine, ArmEnum, ArmPoint, ArmRect};
    QStringList problems;
    int lookups = 0;
    for (U7Arm arm : arms) {
        const QString tag = QString::fromLatin1(u7ArmTag(arm));
        U7TypeFixture node(arm);
        node.init();
        QWidget *panel = node.createParamPanel();
        if (!panel) {
            problems << QStringLiteral("%1 :: createParamPanel returned null").arg(tag);
            continue;
        }

        const QStringList before = node.beforeDisplays();
        const QStringList after = node.afterDisplays();
        QList<QWidget *> mirrorControls;
        for (const ParamSpec &s : node.paramSpecs()) {
            for (const NamedControl &c : controlsTheRefresherLooksFor(s)) {
                ++lookups;
                QWidget *w = findChildByNameAndClass(panel, c.cls, c.name);
                if (!w) {
                    problems << QStringLiteral("%1 :: mirror control objectName=\"%2\" class=%3 not found")
                                    .arg(tag, c.name, QString::fromLatin1(c.cls));
                    continue;
                }
                mirrorControls << w;
            }
        }
        if (mirrorControls.size() != before.size()) {
            problems << QStringLiteral("%1 :: found %2 controls, expected %3")
                            .arg(tag).arg(mirrorControls.size()).arg(before.size());
            delete panel;
            continue;
        }

        // 识别前置：创建期读数必须等于该参数的当前值 ⇒ 认错控件先红在这里，
        // 不会把"闸点错了控件"伪装成"刷新没生效"。
        for (int i = 0; i < mirrorControls.size(); ++i) {
            const QString got = u7DisplayOf(mirrorControls.at(i));
            if (got != before.at(i))
                problems << QStringLiteral("%1 :: at-creation readback #%2 = \"%3\", expected \"%4\"")
                                .arg(tag).arg(i).arg(got, before.at(i));
        }

        node.applyAfterValues();
        node.updateParamPanel(panel);

        for (int i = 0; i < mirrorControls.size(); ++i) {
            const QString got = u7DisplayOf(mirrorControls.at(i));
            if (got != after.at(i))
                problems << QStringLiteral("%1 :: after-refresh readback #%2 = \"%3\", expected \"%4\""
                                           " (updateAutoParamPanel did not write this control)")
                                .arg(tag).arg(i).arg(got, after.at(i));
        }
        delete panel;
    }
    // 九臂应产生 13 次查找（Point 2／Rect 4／其余各 1）⇒ 摘掉任一臂当场红
    QCOMPARE(lookups, 13);
    QVERIFY2(problems.isEmpty(),
             qPrintable(QStringLiteral("U7-REFRESH: 刷新侧有 %1 处没写到镜像清单点名的控件（明细见上）\n%2")
                            .arg(problems.size()).arg(problems.join(QStringLiteral("\n")))));
}

// T9（推进计划 §3.14，U-15 收口）：刷新侧不得让"镜像清单点名的控件"发出**写回信号**。
// 为什么这是契约不是风格：createAutoParamPanel 把每个控件的变更信号都接回 setParam
// （§3.14 表 0 逐条核到 13 条线），所以刷新一旦发信号，就是"面板回填 → 反写参数表 →
// 重启预览防抖"的回路；宿主侧本来就承认这条契约——src/ModuleEditorDialog.cpp 在三处
// updateParamPanel 前后挂了 m_paramHookBusy，onParamWidgetEdited（:407）靠它早退，注释写着
// "程序化回填参数不应触发自动重算（否则会与用户操作形成回路）"。⇒ 产品里有第二层防呆，
//   但节点侧的 QSignalBlocker 撤掉后没有任何测试会红（§3.14 表 0 的三条负对照实测）。
// 每臂四步：① 创建期回读＝该参数当前值（认错控件先红在这里，不会伪装成"没发信号"）；
//          ② 只改参数表 → updateParamPanel → **回读显示**，证明刷新确实写过（否则第③步的
//             "零发射"是空转）；③ 13 个 spy 一条信号都不许收到，且预览防抖定时器没被重新点起来、
//             参数表没被写回信号反灌（③c 只在 Point／Rect 撤单个子件时才会红，另两腿逐臂都红）；
//          ④ 逐个直接写同一个控件（不包 blocker），spy 必须收到 ⇒ 排除"spy 挂错对象／信号"的假绿。
// 与 T8 的分工：T8 管"写没写到、写对没有"（值），T9 管"写的过程中有没有对外发声"（信号）。
void ParamPanelBindingTest::testRefreshSideEmitsNoWriteBackSignal()
{
    const QList<U7Arm> arms = {ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath,
                               ArmMultiLine, ArmEnum, ArmPoint, ArmRect};
    QStringList problems;
    int spies = 0;
    for (U7Arm arm : arms) {
        const QString tag = QString::fromLatin1(u7ArmTag(arm));
        U7TypeFixture node(arm);
        node.init();
        node.setAutoPreviewEnabled(true);   // 让"刷新→反写参数表"留下可观察痕迹
        QWidget *panel = node.createParamPanel();
        if (!panel) {
            problems << QStringLiteral("%1 :: createParamPanel returned null").arg(tag);
            continue;
        }

        const QStringList before = node.beforeDisplays();
        const QStringList after = node.afterDisplays();
        QList<QWidget *> controls;
        QList<QSignalSpy *> live;
        for (const ParamSpec &s : node.paramSpecs()) {
            for (const NamedControl &c : controlsTheRefresherLooksFor(s)) {
                QWidget *w = findChildByNameAndClass(panel, c.cls, c.name);
                if (!w) {
                    problems << QStringLiteral("%1 :: mirror control objectName=\"%2\" class=%3 not found")
                                    .arg(tag, c.name, QString::fromLatin1(c.cls));
                    continue;
                }
                QSignalSpy *spy = u9SpyOf(w);
                if (!spy) {
                    problems << QStringLiteral("%1 :: class=%2 has no write-back signal defined in u9SpyOf")
                                    .arg(tag, QString::fromLatin1(c.cls));
                    continue;
                }
                ++spies;
                controls << w;
                live << spy;
            }
        }

        if (controls.size() != before.size()) {
            problems << QStringLiteral("%1 :: found %2 controls, expected %3")
                            .arg(tag).arg(controls.size()).arg(before.size());
        } else {
            for (int i = 0; i < controls.size(); ++i) {
                const QString got = u7DisplayOf(controls.at(i));
                if (got != before.at(i))
                    problems << QStringLiteral("%1 :: at-creation readback #%2 = \"%3\", expected \"%4\"")
                                    .arg(tag).arg(i).arg(got, before.at(i));
            }

            node.applyAfterValues();     // 用户侧改参数（合法地会重启防抖定时器）
            node.stopPreviewTimer();     // 归零，令"定时器又跑起来"只能由刷新这一步造成
            const QString pname = node.paramSpecs().constFirst().name;
            const QVariant target = node.getParam(pname);   // 刷新期间参数表不该再变
            for (QSignalSpy *sp : live)
                sp->clear();

            node.updateParamPanel(panel);

            // ② 刷新必须真的写过值，否则下面的"零发射"毫无意义
            for (int i = 0; i < controls.size(); ++i) {
                const QString got = u7DisplayOf(controls.at(i));
                if (got != after.at(i))
                    problems << QStringLiteral("%1 :: after-refresh readback #%2 = \"%3\", expected \"%4\""
                                               " (刷新没写值 ⇒ 发射断言是空转)")
                                    .arg(tag).arg(i).arg(got, after.at(i));
            }
            // ③ 发射计数 ＋ 预览防抖定时器
            for (int i = 0; i < live.size(); ++i) {
                if (live.at(i)->count() != 0)
                    problems << QStringLiteral("%1 :: control #%2 (objectName=\"%3\") emitted its"
                                               " write-back signal %4 times during refresh")
                                    .arg(tag).arg(i)
                                    .arg(controls.at(i)->objectName())
                                    .arg(live.at(i)->count());
            }
            if (node.previewTimerActive())
                problems << QStringLiteral("%1 :: refresh restarted the preview debounce timer"
                                           "（刷新经写回信号反改了参数表）").arg(tag);
            // ③c 参数表不得被写回信号反改（Point／Rect 只撤一个子件 blocker 时会留下"半刷新"值）
            const QVariant now = node.getParam(pname);
            if (now != target) {
                QString from, to;
                QDebug(&from) << target;
                QDebug(&to) << now;
                problems << QStringLiteral("%1 :: param table changed during refresh: %2 -> %3"
                                           "（控件写回信号把面板值反灌进参数表）")
                                .arg(tag, from, to);
            }
            // ④ spy 自己得是活的：直接写同一个控件必须发信号
            for (int i = 0; i < live.size(); ++i) {
                const int before_count = live.at(i)->count();
                if (!u9ProbeWrite(controls.at(i))) {
                    problems << QStringLiteral("%1 :: control #%2 has no probe write defined")
                                    .arg(tag).arg(i);
                } else if (live.at(i)->count() == before_count) {
                    problems << QStringLiteral("%1 :: control #%2 (objectName=\"%3\") stayed silent"
                                               " on a direct write ⇒ spy 挂错了对象或信号")
                                    .arg(tag).arg(i).arg(controls.at(i)->objectName());
                }
            }
        }
        qDeleteAll(live);
        delete panel;
    }
    // 九臂应产生 13 个 spy（Point 2／Rect 4／其余各 1）⇒ 摘掉任一臂当场红
    QCOMPARE(spies, 13);
    QVERIFY2(problems.isEmpty(),
             qPrintable(QStringLiteral("U9-SILENCE: 刷新侧有 %1 处越界（明细逐条随附）\n%2")
                            .arg(problems.size()).arg(problems.join(QStringLiteral("\n")))));
}


// ── T10（U-16）：建面板这一步本身受检 ──
// §3.14 实测过：撤掉 createAutoParamPanel 播种段那 13 处 QSignalBlocker（:964～:1020）没有任何测试会红，
// 并把原因写成三条**前提**（spy 挂在建面板之后／创建时自动预览还没开／播的初值等于表值）。本条不复制
// T9 的口径（T9 管刷新），而是把「建面板期间不得留下对外写回痕迹」立成闸，两个场景各跑一遍：
//   S0 表值 == 控件默认值（新建节点，播种是"同值赋值"）
//   S1 表值 ≠ 控件默认值（先改参数表再开面板＝载入方案后操作工打开面板的真实顺序 ⇒ 播种是一次真值变化）
// 只有 S1 才有资格说"这里如果连着线就会出事"，所以两场景都要跑；空转由 ④ 的两条探针排除。
// 边界（不越界声明）：九臂是合成夹具、一次一个参数，走的仍是产品的 createAutoParamPanel；真算子与
//                    手写面板那两面照旧归 U-14／U-8。
void ParamPanelBindingTest::testCreationPhaseLeavesNoWriteBackTrace()
{
    const QList<U7Arm> arms = {ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath,
                               ArmMultiLine, ArmEnum, ArmPoint, ArmRect};
    QStringList problems;
    int readbacks = 0;      // 创建期回读次数（应 13 控件 × 2 场景 = 26）
    int sameWrites = 0;     // 同值写回探针次数（每臂每场景一次 = 18）
    int diffWrites = 0;     // 异值直写探针次数（同上 = 18）

    for (int scenario = 0; scenario < 2; ++scenario) {
        const QString stag = scenario == 0 ? QStringLiteral("S0") : QStringLiteral("S1");
        for (U7Arm arm : arms) {
            const QString tag = QStringLiteral("%1/%2").arg(stag, QString::fromLatin1(u7ArmTag(arm)));
            U7TypeFixture node(arm);
            node.init();
            node.setAutoPreviewEnabled(true);   // 让任何一次经 setParam 的写回都留下定时器痕迹
            const QStringList expected = scenario == 0 ? node.beforeDisplays() : node.afterDisplays();
            if (scenario == 1) {
                node.applyAfterValues();        // 合法改表（本身会点定时器）
                node.stopPreviewTimer();        // 归零 ⇒ 之后定时器再起来只能由建面板造成
            }
            if (node.previewTimerActive())
                problems << QStringLiteral("%1 :: 建面板之前定时器就没归零，计时器腿无从判定").arg(tag);

            const QMap<QString, QVariant> table0 = node.tableSnapshot();
            QWidget *panel = node.createParamPanel();
            if (!panel) {
                problems << QStringLiteral("%1 :: createParamPanel 返回空").arg(tag);
                continue;
            }

            // ① 先钉住"播种落到了镜像清单点名的那批控件上"——认错控件必须在这里红，
            //     不能伪装成下面②③的"零痕迹"
            QList<QWidget *> controls;
            for (const ParamSpec &s : node.paramSpecs()) {
                for (const NamedControl &c : controlsTheRefresherLooksFor(s)) {
                    QWidget *w = findChildByNameAndClass(panel, c.cls, c.name);
                    if (!w) {
                        problems << QStringLiteral("%1 :: 镜像清单点名的控件 objectName=\"%2\" class=%3 没建出来")
                                        .arg(tag, c.name, QString::fromLatin1(c.cls));
                        continue;
                    }
                    controls << w;
                }
            }
            if (controls.size() != expected.size()) {
                problems << QStringLiteral("%1 :: 找到 %2 个控件，应为 %3 个")
                                .arg(tag).arg(controls.size()).arg(expected.size());
            } else {
                for (int i = 0; i < controls.size(); ++i) {
                    const QString got = u7DisplayOf(controls.at(i));
                    if (got != expected.at(i))
                        problems << QStringLiteral("%1 :: 创建期回读 #%2 = \"%3\"，应为 \"%4\""
                                                   "（播种没落到这里 ⇒ ②③的零痕迹是空转）")
                                        .arg(tag).arg(i).arg(got, expected.at(i));
                    ++readbacks;
                }
            }

            // ② 建面板期间参数表逐键不得变
            const QString diff = u10TableDiffText(table0, node.tableSnapshot());
            if (!diff.isEmpty())
                problems << QStringLiteral("%1 :: 建面板期间参数表被改写：%2").arg(tag, diff);

            // ③ 建面板期间预览防抖定时器不得被点起来
            const bool timerAfter = node.previewTimerActive();
            if (timerAfter)
                problems << QStringLiteral("%1 :: 建面板期间预览防抖定时器被点起（创建期写回留下了痕迹）").arg(tag);

            qDebug().noquote() << QStringLiteral("u16|t10 arm=%1 scenario=%2 controls=%3"
                                                 " table_diff_empty=%4 timer_after_create=%5")
                                    .arg(QString::fromLatin1(u7ArmTag(arm)), stag)
                                    .arg(controls.size())
                                    .arg(diff.isEmpty() ? 1 : 0)
                                    .arg(timerAfter ? 1 : 0);

            if (controls.isEmpty()) {
                problems << QStringLiteral("%1 :: 一个控件都没找到，两条探针无从执行").arg(tag);
                delete panel;
                continue;
            }
            QWidget *w = controls.first();

            // ④a 同值写回的运行期语义（§3.14 把它当前提，这里跑成读数）：不改表是硬要求；
            //      定时器起没起按臂记录，不预设结论
            {
                const QMap<QString, QVariant> base = node.tableSnapshot();
                if (!u10SameValueWrite(w)) {
                    problems << QStringLiteral("%1 :: 同值写回探针没有覆盖该类控件").arg(tag);
                } else {
                    ++sameWrites;
                    const QString d = u10TableDiffText(base, node.tableSnapshot());
                    const bool t = node.previewTimerActive();
                    node.stopPreviewTimer();
                    qDebug().noquote() << QStringLiteral("u16|t10-same arm=%1 scenario=%2"
                                                         " changed_table=%3 started_timer=%4")
                                            .arg(QString::fromLatin1(u7ArmTag(arm)), stag)
                                            .arg(d.isEmpty() ? 0 : 1).arg(t ? 1 : 0);
                    if (!d.isEmpty())
                        problems << QStringLiteral("%1 :: 同值写回竟然改了参数表：%2").arg(tag, d);
                }
            }

            // ④b 异值直写必须留痕：否则 ②③ 的"零痕迹"是空转（写回线压根没接上）
            {
                const QMap<QString, QVariant> base = node.tableSnapshot();
                if (!u9ProbeWrite(w)) {
                    problems << QStringLiteral("%1 :: 异值直写探针没有覆盖该类控件").arg(tag);
                } else {
                    ++diffWrites;
                    const QString d = u10TableDiffText(base, node.tableSnapshot());
                    const bool t = node.previewTimerActive();
                    node.stopPreviewTimer();
                    qDebug().noquote() << QStringLiteral("u16|t10-probe arm=%1 scenario=%2"
                                                        " changed_table=%3 started_timer=%4")
                                            .arg(QString::fromLatin1(u7ArmTag(arm)), stag)
                                            .arg(d.isEmpty() ? 0 : 1).arg(t ? 1 : 0);
                    if (d.isEmpty())
                        problems << QStringLiteral("%1 :: 直写控件没改参数表 ⇒ ② 是空转"
                                                   "（写回线没接到 setParam）").arg(tag);
                    if (!t)
                        problems << QStringLiteral("%1 :: 直写控件没点起预览定时器 ⇒ ③ 是空转").arg(tag);
                }
            }
            delete panel;
        }
    }
    // 九臂 × 两场景：回读 26 次、两条探针各 18 次 ⇒ 少一臂或整个场景被跳过，当场红
    QCOMPARE(readbacks, 26);
    QCOMPARE(sameWrites, 18);
    QCOMPARE(diffWrites, 18);
    QVERIFY2(problems.isEmpty(),
             qPrintable(QStringLiteral("U16-CREATION: 创建期有 %1 处越界或空转（明细逐条随附）\n%2")
                            .arg(problems.size()).arg(problems.join(QStringLiteral("\n")))));
}

// ── T11（U-16 路线②）：播种到底落在哪条腿／哪个对象 ──
// §3.14 表 3 里"createAutoParamPanel 对 String／FilePath 走的是 else 分支（:987 findChild），
// :982～:984 那条腿连同它的 blocker 不可达"是**读盘推导**。本条把它换成运行期读数：
// 行内控件（QFormLayout 的 field）到底是不是 QLineEdit、参数名到底挂在容器还是子件上、
// Point／Rect 的"参数名"对象是否存在。外加越界表值的夹取读数（只夹显示、不回写、不报警）。
void ParamPanelBindingTest::testCreationSeedLandingLegIsPinned()
{
    const QList<U7Arm> arms = {ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath,
                               ArmMultiLine, ArmEnum, ArmPoint, ArmRect};
    QStringList problems;
    int legReadings = 0;
    int rangeReadings = 0;

    for (U7Arm arm : arms) {
        const QString tag = QString::fromLatin1(u7ArmTag(arm));
        U7TypeFixture node(arm);
        node.init();
        QWidget *panel = node.createParamPanel();
        if (!panel) {
            problems << QStringLiteral("%1 :: createParamPanel 返回空").arg(tag);
            continue;
        }
        const QString pname = node.paramSpecs().constFirst().name;
        QWidget *namedQLine = findChildByNameAndClass(panel, "QLineEdit", pname);   // :987 那条 findChild 的落点
        QWidget *namedAny = widgetNamedAnywhere(panel, pname);                       // :950 具名覆盖的落点
        const bool hasNamedLineEdit = namedQLine != nullptr;
        const bool hasNamedAny = namedAny != nullptr;

        // 播种落点的三类形态（逐类抄自 createAutoParamPanel 的 :946～:951 与 :961～:1023）：
        //  单值类型（Int/Double/Bool/MultiLine/Enum）：editor 自身被覆盖成参数名 ⇒ 直接命中该类的 editor
        //  String／FilePath：editor 是容器（不覆盖 objectName），参数名挂在**子件** QLineEdit 上
        //  Point／Rect：子件叫 "<名>_x" 等 ⇒ 叫"参数名"本身的对象根本不存在
        QList<QWidget *> controls;
        for (const ParamSpec &s : node.paramSpecs()) {
            for (const NamedControl &c : controlsTheRefresherLooksFor(s)) {
                QWidget *w = findChildByNameAndClass(panel, c.cls, c.name);
                if (!w) {
                    problems << QStringLiteral("%1 :: 镜像清单点名的控件 objectName=\"%2\" class=%3 没建出来")
                                    .arg(tag, c.name, QString::fromLatin1(c.cls));
                    continue;
                }
                controls << w;
            }
        }
        if (controls.isEmpty()) {
            problems << QStringLiteral("%1 :: 一个控件都没找到").arg(tag);
            delete panel;
            continue;
        }

        const bool composite = (arm == ArmPoint || arm == ArmRect);
        const bool lineFamily = (arm == ArmString || arm == ArmFilePath);
        QWidget *first = controls.first();
        QWidget *field = fieldOfWidget(first);
        if (!field) {
            problems << QStringLiteral("%1 :: 爬不到挂 QFormLayout 的那一层，落点无从判定").arg(tag);
            delete panel;
            continue;
        }
        const bool fieldEqualsControl = (field == first);
        const bool fieldIsLineEdit = (qobject_cast<QLineEdit *>(field) != nullptr);

        // 口径：单值类型的 field 就是控件本身（:950 把 editor 的 objectName 覆盖成参数名）；
        //       String／FilePath 与 Point／Rect 的 field 是容器 ⇒ 具名对象只能是容器里的子件
        if (!lineFamily && !composite) {
            if (!fieldEqualsControl)
                problems << QStringLiteral("%1 :: 单值类型的 field 竟然不是被点名的控件本身（field class=%2）")
                                .arg(tag, QString::fromLatin1(field->metaObject()->className()));
            if (!hasNamedAny)
                problems << QStringLiteral("%1 :: 没有任何对象的 objectName 等于参数名 ⇒ :950 的具名覆盖变了").arg(tag);
        }
        if (lineFamily) {
            // 这一条就是 :982～:984 那条腿不可达的运行期依据：field（＝产品代码里的 editor）
            // 不是 QLineEdit ⇒ 那个 qobject_cast 恒假 ⇒ 真正执行的是 :987 的 findChild 分支
            if (fieldIsLineEdit)
                problems << QStringLiteral("%1 :: field 本身就是 QLineEdit ⇒ :982 那条腿变成活腿"
                                           "（:983 的 blocker 不再是死代码）").arg(tag);
            if (!hasNamedLineEdit)
                problems << QStringLiteral("%1 :: 子件没挂上参数名 ⇒ :987 那条分支的落点变了").arg(tag);
        }
        if (composite) {
            if (fieldEqualsControl)
                problems << QStringLiteral("%1 :: 复合参数的 field 竟然直接就是被点名的子件").arg(tag);
            if (hasNamedAny)
                problems << QStringLiteral("%1 :: 复合参数不该存在一个叫参数名本身的对象（口径：只有带后缀的子件）").arg(tag);
        }
        ++legReadings;
        qDebug().noquote() << QStringLiteral("u16|t11 arm=%1 controls=%2 named_lineedit=%3 named_any=%4"
                                             " field_class=%5 field_equals_control=%6 field_is_lineedit=%7")
                                .arg(tag).arg(controls.size())
                                .arg(hasNamedLineEdit ? 1 : 0)
                                .arg(hasNamedAny ? 1 : 0)
                                .arg(QString::fromLatin1(field->metaObject()->className()))
                                .arg(fieldEqualsControl ? 1 : 0)
                                .arg(fieldIsLineEdit ? 1 : 0);

        // 越界表值读数：只夹显示，参数表原值不动（也没有任何人报警）
        const QVariant oor = node.outOfRangeValue();
        if (oor.isValid()) {
            node.writeTableDirect(oor);
            QWidget *panel2 = node.createParamPanel();
            if (!panel2) {
                problems << QStringLiteral("%1 :: 越界臂 createParamPanel 返回空").arg(tag);
            } else {
                QWidget *w2 = findChildByNameAndClass(panel2, controlsTheRefresherLooksFor(
                                          node.paramSpecs().constFirst()).constFirst().cls,
                                      pname);
                const QString shown = w2 ? u7DisplayOf(w2) : QStringLiteral("<not found>");
                const QVariant kept = node.getParam(pname);
                const QString want = node.outOfRangeDisplay();
                qDebug().noquote() << QStringLiteral("u16|t11-range arm=%1 table_value=%2"
                                                     " displayed=%3 expected_display=%4")
                                        .arg(tag).arg(kept.toString(), shown, want);
                if (shown != want)
                    problems << QStringLiteral("%1 :: 越界表值 %2 的显示夹取读数 = \"%3\"，应为 \"%4\"")
                                    .arg(tag).arg(oor.toString(), shown, want);
                if (kept != oor)
                    problems << QStringLiteral("%1 :: 创建期把越界值夹好后回写进了参数表（%2 -> %3）"
                                               "——与本用例钉住的口径相反")
                                    .arg(tag).arg(oor.toString(), kept.toString());
                ++rangeReadings;
                delete panel2;
            }
        }
        delete panel;
    }
    QCOMPARE(legReadings, 9);
    QCOMPARE(rangeReadings, 3);
    QVERIFY2(problems.isEmpty(),
             qPrintable(QStringLiteral("U16-LEGS: 播种落点有 %1 处与口径不符（明细逐条随附）\n%2")
                            .arg(problems.size()).arg(problems.join(QStringLiteral("\n")))));
}


// ── T12（U-14）：把九臂合成夹具换成 48 个真算子的值级扫描 ──
// T8／T9／T10 各自钉住的是**一种 ParamType 的分支本身**（合成夹具一次一个参数），文件头那两行
// 「仍未覆盖：48 个真算子的值级扫描」就是本条。四腿：
//   ① 创建期无痕（建面板不改参数表、不点预览定时器）＝T10 的口径搬到真算子；
//   ② 值级回读：只改参数表 → 真刷新（updateParamPanel）→ 回读控件显示，必须等于**表里的现值**
//      按自动面板口径显示出来的样子＝T8 的口径搬到真算子；
//   ③ 刷新不得发写回信号＝T9 搬到真算子；
//   ④ 刷新不得改参数表（＝§3.7 表 1 契约③的全表版，此前只护两个手写面板）。
// 分桶口径（不靠手抄名单）：一条参数按自动面板的（名字+类型）取不到控件 ⇒ 它走的是**手写面板**，
// ②只能退成"两轮显示必须不同"这条弱断言（显示不跟着变＝操作员看着旧数干活，仍判红）；
// 取到控件 ⇒ 必须过②的强断言。两桶条数之和必须等于总条数 ⇒ 谁从可核桶掉进"没归类"当场红。
// 造值口径：只用该参数**自己声明的范围之内**的两个不同值，免得把 setParam 的钳制（§3.16 的 U-17）
// 混进本条判词；范围不足两条的（枚举只有一项／区间退化成一点）如实计 nonDistinct，不当通过。
namespace {

struct U14Values {
    QVariant a;
    QVariant b;
    bool distinct = false;
};

U14Values u14Values(const ParamSpec &s)
{
    U14Values v;
    switch (s.type) {
    case ParamType::Int: {
        int lo = 0, hi = 99;                       // 未声明 hasRange 时 QSpinBox 的缺省区间
        if (s.hasRange) { lo = s.minValue.toInt(); hi = s.maxValue.toInt(); }
        if (hi - lo >= 1) { v.a = lo; v.b = lo + 1; v.distinct = true; }
        else { v.a = lo; v.b = lo; }
        break;
    }
    case ParamType::Double: {
        double lo = 0.0, hi = 99.0;
        if (s.hasRange) { lo = s.minValue.toDouble(); hi = s.maxValue.toDouble(); }
        double b = lo + 1.0;
        if (b > hi) b = hi;                        // 区间不足 1.0 ⇒ 退到上界，只要不等于下界就还能用
        if (b != lo) { v.a = lo; v.b = b; v.distinct = true; }
        else { v.a = lo; v.b = lo; }
        break;
    }
    case ParamType::Bool:
        v.a = false; v.b = true; v.distinct = true;
        break;
    case ParamType::String:
    case ParamType::FilePath:
    case ParamType::MultiLine:
        v.a = QStringLiteral("u14a"); v.b = QStringLiteral("u14b"); v.distinct = true;
        break;
    case ParamType::Enum:
        v.a = enumValueAtIndex(s, 0);
        if (s.enumValues.size() >= 2) { v.b = enumValueAtIndex(s, 1); v.distinct = true; }
        else { v.b = v.a; }
        break;
    case ParamType::Point:
        v.a = QPointF(1.5, 2.5); v.b = QPointF(3.5, 4.5); v.distinct = true;
        break;
    case ParamType::Rect:
        v.a = QRectF(1.5, 2.5, 3.5, 4.5); v.b = QRectF(5.5, 6.5, 7.5, 8.5); v.distinct = true;
        break;
    case ParamType::VariantList:
        v.a = QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("u14a")},
                                       {QStringLiteral("type"), QStringLiteral("string")},
                                       {QStringLiteral("index"), 0}}};
        v.b = QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("u14b")},
                                       {QStringLiteral("type"), QStringLiteral("int")},
                                       {QStringLiteral("index"), 1}}};
        v.distinct = true;
        break;
    }
    return v;
}

// 表里的现值 eff 按自动面板口径**应该**显示成什么样（idx＝复合参数的第几个子控件，单值为 0）
QString u14ExpectedDisplay(const ParamSpec &s, const QVariant &eff, int idx)
{
    switch (s.type) {
    case ParamType::Int:    return QString::number(eff.toInt());
    case ParamType::Double: return QString::number(eff.toDouble(), 'f', 4);
    case ParamType::Bool:   return eff.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    case ParamType::Enum:   return QString::number(enumDisplayIndexForValue(s, eff));
    case ParamType::String:
    case ParamType::FilePath:
    case ParamType::MultiLine: return eff.toString();
    case ParamType::Point: {
        const QPointF p = eff.toPointF();
        return QString::number(idx == 0 ? p.x() : p.y(), 'f', 4);
    }
    case ParamType::Rect: {
        const QRectF r = eff.toRectF();
        const double comp[4] = { r.x(), r.y(), r.width(), r.height() };
        return QString::number(comp[idx], 'f', 4);
    }
    case ParamType::VariantList:
        return QString::fromUtf8(QJsonDocument(
            QJsonArray::fromVariantList(eff.toList())).toJson(QJsonDocument::Compact));
    }
    return QString();
}

// 真算子没有 protected 成员可用 ⇒ 走公开访问器取整表快照（getAllParamNames 是 m_params.keys()）
QMap<QString, QVariant> u14Table(HalconNode *node)
{
    QMap<QString, QVariant> snap;
    const QList<QString> keys = node->getAllParamNames();
    for (const QString &k : keys)
        snap.insert(k, node->getParam(k));
    return snap;
}

// 预览防抖定时器的运行期识别：构造函数里它是"单次 + PREVIEW_DELAY_MS(300)"（src/HalconNode.cpp:37～:42）
// 恰好一把才认；多把或零把就明说"这一腿在本算子上无从判定"，不拿别的定时器冒充。
QList<QTimer *> u14PreviewTimers(QObject *node)
{
    QList<QTimer *> hits;
    const QList<QTimer *> all = node->findChildren<QTimer *>();
    for (QTimer *t : all) {
        if (t->isSingleShot() && t->interval() == 300)
            hits << t;
    }
    return hits;
}

} // namespace

void ParamPanelBindingTest::testRealOperatorsValueLevelPanelSweep()
{
    registerAllNodes();
    QStringList problems;

    int nodes = 0;                 // 带参数声明的真算子数（分母）
    int specs = 0;                 // 参数声明条数
    int autoBucketSpecs = 0;       // 按自动面板（名字+类型）取得到控件的条数 ⇒ 走②的强断言
    int handBucketSpecs = 0;       // 取不到 ⇒ 判为手写面板，只走②的弱断言
    int nonDistinctSpecs = 0;      // 造不出两个不同合法值的条数（只核等值，核不了变化）
    int clampedWrites = 0;         // setParam 没把我们写的值原样存进表的次数（＝U-17 那一族的入口读数）
    int readbacks = 0;             // 控件显示回读次数
    int spyChecks = 0;             // ③的 spy 计数次数
    int timerLegNodes = 0;         // ①的定时器腿真正执行的算子数
    int noObservableSpecs = 0;     // 手写面板桶里连一个可认控件都没有 ⇒ 本闸对它无可观察量（如实计数）
    QStringList timerSkipIds;      // 定时器不是恰好一把的算子 id（如实登记，不算通过）
    int multiSpecNodes = 0;        // 参数条数>=2 的算子数：「只刷第一条」这类错位只有在这里才有对象
    int sameClassPairs = 0;        // 同一算子内按控件类两两配对的条数：无名 findChild 会撞在一起的面

    const QList<NodeRegistration> regs = NodeRegistry::instance().all();
    for (const NodeRegistration &reg : regs) {
        HalconNode *node = qobject_cast<HalconNode *>(
            NodeRegistry::instance().createById(reg.id, this));
        if (!node) {
            problems << QStringLiteral("%1 :: createById null or not a HalconNode").arg(reg.id);
            continue;
        }
        node->init();
        const ParamSpecList list = node->paramSpecs();
        if (list.isEmpty()) {          // 25 个无 paramSpecs 的算子：本闸无从判定，归 U-8 那条
            delete node;
            continue;
        }
        ++nodes;
        specs += list.size();
        if (list.size() >= 2) ++multiSpecNodes;
        QMap<QString, int> perClass;
        for (const ParamSpec &s : list) {
            const QList<NamedControl> wants = controlsTheRefresherLooksFor(s);
            for (const NamedControl &c : wants)
                perClass.insert(c.cls, perClass.value(c.cls) + 1);
        }
        for (auto it = perClass.constBegin(); it != perClass.constEnd(); ++it)
            sameClassPairs += it.value() * (it.value() - 1) / 2;
        const QString tag = reg.id;

        node->setAutoPreviewEnabled(true);   // 让任何一次经 setParam 的写回都留下定时器痕迹

        // ── 腿①：创建期无痕 ──
        const QMap<QString, QVariant> t0 = u14Table(node);
        QWidget *panel = nullptr;
        try {
            panel = node->createParamPanel();
        } catch (...) {
            problems << QStringLiteral("%1 :: createParamPanel threw").arg(tag);
            delete node;
            continue;
        }
        if (!panel) {
            problems << QStringLiteral("%1 :: createParamPanel returned nullptr").arg(tag);
            delete node;
            continue;
        }
        const QString creationDiff = u10TableDiffText(t0, u14Table(node));
        if (!creationDiff.isEmpty())
            problems << QStringLiteral("%1 :: createParamPanel wrote back into the table: %2")
                            .arg(tag, creationDiff);
        const QList<QTimer *> timers = u14PreviewTimers(node);
        if (timers.size() == 1) {
            ++timerLegNodes;
            if (timers.first()->isActive())
                problems << QStringLiteral(
                    "%1 :: preview timer was started by createParamPanel (write-back trace)").arg(tag);
        } else {
            timerSkipIds << QStringLiteral("%1(%2)").arg(tag).arg(timers.size());
        }
        for (QTimer *t : timers) t->stop();

        // ── 认控件：按自动面板的（名字+类型）口径，取不到的判为手写面板 ──
        QList<QList<QWidget *>> ctrls;
        QList<bool> isAuto;
        for (const ParamSpec &s : list) {
            QList<QWidget *> got;
            const QList<NamedControl> wants = controlsTheRefresherLooksFor(s);
            bool all = true;
            bool usedAlt = false;
            for (const NamedControl &c : wants) {
                QWidget *w = findChildByNameAndClass(panel, c.cls, c.name);
                if (!w && c.altCls) {
                    w = findChildByNameAndClass(panel, c.altCls, c.name);
                    usedAlt = w != nullptr;
                }
                if (!w) { all = false; break; }
                got << w;
            }
            ctrls << (all ? got : QList<QWidget *>());
            isAuto << (all && !usedAlt);
            if (all && !usedAlt) ++autoBucketSpecs; else ++handBucketSpecs;
        }

        // ── 腿②③④：两轮"只改表 → 真刷新 → 回读" ──
        QList<U14Values> vals;
        for (const ParamSpec &s : list) {
            vals << u14Values(s);
            if (!vals.last().distinct) ++nonDistinctSpecs;
        }
        QList<QStringList> shownA, shownB;

        for (int round = 0; round < 2; ++round) {
            for (int i = 0; i < list.size(); ++i) {
                const ParamSpec &s = list.at(i);
                node->setParam(s.name, round == 0 ? vals.at(i).a : vals.at(i).b);
                const QVariant want = round == 0 ? vals.at(i).a : vals.at(i).b;
                if (node->getParam(s.name) != want) ++clampedWrites;
            }
            for (QTimer *t : timers) t->stop();

            QList<QSignalSpy *> live;
            for (int i = 0; i < ctrls.size(); ++i) {
                for (QWidget *w : ctrls.at(i)) {
                    QSignalSpy *spy = u9SpyOf(w);
                    if (!spy) {
                        // 手写面板的控件不一定是“写回参数表”的信号源（如字段表格只有
                        // 点“应用”才写参）；显示腿仍由下面的弱断言覆盖。
                        if (isAuto.at(i))
                            problems << QStringLiteral("%1 :: param=%2 control %3 has no known write-back signal")
                                            .arg(tag, list.at(i).name,
                                                 QString::fromLatin1(w->metaObject()->className()));
                        continue;
                    }
                    live << spy;
                }
            }

            const QMap<QString, QVariant> beforeRefresh = u14Table(node);
            try {
                node->updateParamPanel(panel);
            } catch (...) {
                problems << QStringLiteral("%1 :: updateParamPanel threw").arg(tag);
            }
            const QString refreshDiff = u10TableDiffText(beforeRefresh, u14Table(node));
            if (!refreshDiff.isEmpty())
                problems << QStringLiteral("%1 :: updateParamPanel changed the table: %2")
                                .arg(tag, refreshDiff);

            QList<QStringList> disp;
            for (int i = 0; i < ctrls.size(); ++i) {
                const ParamSpec &s = list.at(i);
                const QList<QWidget *> &ws = ctrls.at(i);
                QStringList per;
                for (int k = 0; k < ws.size(); ++k) {
                    const QString got = u7DisplayOf(ws.at(k));
                    per << got;
                    ++readbacks;
                    const QString want = u14ExpectedDisplay(s, node->getParam(s.name), k);
                    if (isAuto.at(i) && got != want)
                        problems << QStringLiteral(
                            "%1 :: param=%2 round=%3 control#%4 shows \"%5\" but the table value wants \"%6\"")
                                        .arg(tag, s.name).arg(round).arg(k).arg(got, want);
                }
                disp << per;
            }
            for (QSignalSpy *spy : live) {
                ++spyChecks;
                if (spy->count() > 0)
                    problems << QStringLiteral("%1 :: updateParamPanel emitted %2 write-back signal(s)")
                                    .arg(tag).arg(spy->count());
                delete spy;
            }
            if (round == 0) shownA = disp; else shownB = disp;
        }

        // 手写面板桶的弱断言：认得到控件的那些条，两轮显示必须不同（且只在该参数能造出两个不同
        // 合法值时才成立）；一个控件都认不到的如实计 noObservableSpecs ⇒ 本闸对它没有可观察量。
        for (int i = 0; i < list.size(); ++i) {
            if (isAuto.at(i)) continue;
            if (ctrls.at(i).isEmpty()) { ++noObservableSpecs; continue; }
            if (!vals.at(i).distinct) continue;
            bool changed = false;
            for (int k = 0; k < ctrls.at(i).size(); ++k) {
                if (shownA.at(i).at(k) != shownB.at(i).at(k)) { changed = true; break; }
            }
            if (!changed)
                problems << QStringLiteral("%1 :: param=%2 is refreshed by a hand-written panel and its "
                                           "display did not change between two different table values")
                                .arg(tag, list.at(i).name);
        }

        delete panel;
        delete node;
    }

    qWarning().noquote() << QStringLiteral(
        "[U14-SWEEP] nodes=%1 specs=%2 autoSpecs=%3 handSpecs=%4 noObservable=%5 readbacks=%6 spies=%7 "
        "nonDistinct=%8 clampedWrites=%9 timerLegNodes=%10 multiSpecNodes=%11 sameClassPairs=%12 "
        "timerSkip=%13")
        .arg(nodes).arg(specs).arg(autoBucketSpecs).arg(handBucketSpecs).arg(noObservableSpecs)
        .arg(readbacks).arg(spyChecks).arg(nonDistinctSpecs).arg(clampedWrites).arg(timerLegNodes)
        .arg(multiSpecNodes).arg(sameClassPairs)
        .arg(timerSkipIds.join(QStringLiteral(",")));

    // 判词太长会被 QtTest 截断打印（本轮实测：335 条只落盘 41 行）=> 每条腿另计一次数，
    // 计数口径＝上面各条判词的原文本子，不另立一套名字（needle 改一个字这里就少计一条）。
    auto legCount = [&problems](const QString &needle) {
        int n = 0;
        for (const QString &p : problems)
            if (p.contains(needle)) ++n;
        return n;
    };
    qWarning().noquote() << QStringLiteral(
        "[U14-LEGS] createNull=%1 createThrew=%2 createNullPanel=%3 leg1_table=%4 leg1_timer=%5 "
        "spyNoSignal=%6 refreshThrew=%7 leg4_table=%8 leg2_display=%9 leg3_emit=%10 hand_weak=%11")
        .arg(legCount(QStringLiteral("createById null")))
        .arg(legCount(QStringLiteral("createParamPanel threw")))
        .arg(legCount(QStringLiteral("createParamPanel returned nullptr")))
        .arg(legCount(QStringLiteral("wrote back into the table")))
        .arg(legCount(QStringLiteral("preview timer was started")))
        .arg(legCount(QStringLiteral("has no known write-back signal")))
        .arg(legCount(QStringLiteral("updateParamPanel threw")))
        .arg(legCount(QStringLiteral("changed the table")))
        .arg(legCount(QStringLiteral("but the table value wants")))
        .arg(legCount(QStringLiteral("write-back signal(s)")))
        .arg(legCount(QStringLiteral("did not change between two different table values")));

    // 空转闸：扫到东西才算扫（口径照 T5）
    QVERIFY2(nodes > 40,
             qPrintable(QStringLiteral("本闸只扫到 %1 个带参数声明的算子，口径已失效").arg(nodes)));
    QVERIFY2(specs > 200,
             qPrintable(QStringLiteral("本闸只扫到 %1 条参数声明，口径已失效").arg(specs)));
    // 分桶必须穷尽：每条参数要么走强断言要么走弱断言，掉出两桶当场红
    QCOMPARE(autoBucketSpecs + handBucketSpecs, specs);
    QVERIFY2(timerLegNodes > 0, "创建期定时器腿一次都没执行 ⇒ 腿①是空转");

    QVERIFY2(problems.isEmpty(),
             qPrintable(QStringLiteral("U14: 真算子面板值级扫描有 %1 处不符（明细逐条随附）\n%2")
                            .arg(problems.size()).arg(problems.join(QStringLiteral("\n")))));
}

// ── T13（U-17 本轮，推进计划 §3.21）：载入侧（fromJson）的钳制／回退立成闸 ──
// 契约（四条载入路径 src/FlowScene.cpp:206→:226／:206→:274、src/ProjectManager.cpp:460→:476、
//      src/FlowSnippet.cpp:41→:46 都先 init() 再 fromJson()，所以 fromJson 里 m_paramSpecs 已填充）：
//   ① 声明了区间的 Int／Double 参数：越界值必须被夹回**区间端点**；
//   ② 数值参数被塞进解析不出数的值：必须回退 **defaultValue**；
//   ③ Enum 的 index 越界：必须回退 **defaultValue**；界内：照抄 index；
//   ④ 没有任何 spec 的键（含那 25 个不发 paramSpecs 的算子的全部键）：原样直写，不夹也不回退；
//   ⑤ 写侧（程序化 setParam）越界：表值必须同样夹到 minValue／maxValue（与①同宽度，但是**另一段实现**）。
// 读数⑥（不判红）：写侧对解析不出的值**不**回退 defaultValue ⇒ 与载入侧②口径不一致，只报条数。
// ①～③ 与 ⑤ 的期望值一律由该参数自己的 minValue／maxValue／defaultValue 现算，不调用产线的判定路径。
void ParamPanelBindingTest::testLoadPathClampsOutOfRangeSpecValues()
{
    registerAllNodes();   // 本函数自己填注册表：把函数名当 exe 参数单跑时不依赖更早的 T5／T6

    QStringList problems;

    const QString probeKey = QStringLiteral("u17UndeclaredProbeKey");
    const double probeNumber = 12345.0;

    int specNodes = 0;       // 有 paramSpecs 的算子数（腿①～③的分母）
    int noSpecNodes = 0;     // 不发 paramSpecs 的算子数（本闸对它没有分母 ⇒ 只报数）
    int lowLeg = 0;          // 腿①下界：夹回 minValue 的参数条数
    int highLeg = 0;         // 腿①上界：夹回 maxValue 的参数条数
    int junkLeg = 0;         // 腿②：解析失败回退 defaultValue 的参数条数
    int enumBadLeg = 0;      // 腿③界外：回退 defaultValue 的 Enum 条数
    int enumGoodLeg = 0;     // 腿③界内：照抄 index 的 Enum 条数
    int rawLeg = 0;          // 腿④：未声明键原样直写的算子数
    int noSpecRaw = 0;       // 腿④在无 paramSpecs 桶里的那一半（＝越界键原样留在表里）
    int writeLowLeg = 0;     // 腿⑤写侧下界：setParam 越下界 ⇒ 表值 == minValue
    int writeHighLeg = 0;    // 腿⑤写侧上界：setParam 越上界 ⇒ 表值 == maxValue
    int writeJunkRaw = 0;    // 读数⑥（不判红）：写侧对解析不出的值**不**回退 defaultValue 的条数
    int skippedRange = 0;    // 端点造不出可信越界值（JSON 数字一律走 double）
    int threw = 0;           // fromJson 抛异常的算子数（如实登记，不算通过）
    QStringList shadowIds;   // 键进了参数表、但 getParam 读不回来的算子（影子存储，如实报数）

    const QList<NodeRegistration> regs = NodeRegistry::instance().all();
    for (const NodeRegistration &reg : regs) {
        HalconNode *node = qobject_cast<HalconNode *>(
            NodeRegistry::instance().createById(reg.id, this));
        if (!node) {
            problems << QStringLiteral("%1 :: createById null or not a HalconNode").arg(reg.id);
            continue;
        }
        node->init();   // 与四条载入路径同序：init() 里的 registerParams 先填 m_paramSpecs

        const ParamSpecList list = node->paramSpecs();
        if (list.isEmpty()) ++noSpecNodes;
        else ++specNodes;

        // 底 JSON 用算子自己的 toJson()，只改 params 里要探针的那几个键：
        // 38 个 fromJson override 里有一批还会读顶层兼容键并无条件 setParam
        // （如 src/ScriptNode.cpp:513～:519 的 language／scriptContent／scriptArgs），
        // 喂裸 JSON 会被它们把探针值再覆盖一次，读数就不再是"载入钳制"这一件事。
        auto loadWith = [&](const QJsonObject &overrides) -> bool {
            QJsonObject json = node->toJson();
            QJsonObject params = json.value(QStringLiteral("params")).toObject();
            for (auto it = overrides.constBegin(); it != overrides.constEnd(); ++it)
                params.insert(it.key(), it.value());
            json.insert(QStringLiteral("params"), params);
            try {
                node->fromJson(json);
            } catch (...) {
                ++threw;
                problems << QStringLiteral("%1 :: fromJson threw").arg(reg.id);
                return false;
            }
            return true;
        };

        auto tableText = [](const QVariant &v) {
            return v.isValid() ? v.toString() : QStringLiteral("<unset>");
        };

        // ── 腿①／②的分母：声明了区间、且端点能造出可信越界值的 Int／Double ──
        QVector<ParamSpec> ranged;
        QVector<double> lowFed, highFed, lowWant, highWant;
        for (const ParamSpec &s : list) {
            if (!s.hasRange || (s.type != ParamType::Int && s.type != ParamType::Double))
                continue;
            const double mn = s.minValue.toDouble();
            const double mx = s.maxValue.toDouble();
            if (!qIsFinite(mn) || !qIsFinite(mx)) {
                ++skippedRange;
                continue;
            }
            const double lo = mn - 1.0;
            const double hi = mx + 1.0;
            // JSON 的数字一律走 double，端点顶到 2^53 之外就造不出可信的越界值 ⇒ 如实跳过并计数
            if (!(lo < mn) || !(hi > mx) || qAbs(lo) > 9.0e15 || qAbs(hi) > 9.0e15) {
                ++skippedRange;
                continue;
            }
            ranged << s;
            lowFed << lo;
            highFed << hi;
            lowWant << mn;
            highWant << mx;
        }

        // ── 腿①（下界）＋腿④：越下界 ⇒ 表值必须等于 minValue；未声明键 ⇒ 原样 ──
        QJsonObject lowJson;
        for (int i = 0; i < ranged.size(); ++i)
            lowJson.insert(ranged.at(i).name, QJsonValue(lowFed.at(i)));
        lowJson.insert(probeKey, QJsonValue(probeNumber));
        if (loadWith(lowJson)) {
            for (int i = 0; i < ranged.size(); ++i) {
                bool okNum = false;
                const QVariant got = node->getParam(ranged.at(i).name);
                const double d = got.toDouble(&okNum);
                if (!okNum || d != lowWant.at(i))
                    problems << QStringLiteral("%1 :: [%2] 载入越下界 %3 ⇒ 表里是 %4，期望 minValue=%5")
                                    .arg(reg.id, ranged.at(i).name)
                                    .arg(lowFed.at(i)).arg(tableText(got)).arg(lowWant.at(i));
                else
                    ++lowLeg;
            }
            // 观察点用表级的 getAllParamNames()（基类实现＝m_params.keys()，src/HalconNode.h:32）：
            // MvsImageSourceNode 这类算子把配置存在成员里、getParam 不回读参数表
            // （src/MvsImageSourceNode.cpp:215～:242 只认 11 个自己的键，末尾 return QVariant()），
            // 拿 getParam 观察这次直写就会把它误判成"没写进表"。读不回来的如实进 shadowIds、不判红。
            if (!node->getAllParamNames().contains(probeKey))
                problems << QStringLiteral("%1 :: 未声明键 %2 没进参数表 ⇒ 基类 :396 的原样直写这条腿失效")
                                .arg(reg.id, probeKey);
            else {
                ++rawLeg;
                if (list.isEmpty()) ++noSpecRaw;
                bool okProbe = false;
                const QVariant probeGot = node->getParam(probeKey);
                const double probeD = probeGot.toDouble(&okProbe);
                if (!okProbe || probeD != probeNumber)
                    shadowIds << QStringLiteral("%1(表里有该键/getParam 回读=%2)")
                                     .arg(reg.id, probeGot.isValid() ? probeGot.toString()
                                                                    : QStringLiteral("<空 QVariant>"));
            }
        }

        // ── 腿①（上界）：越上界 ⇒ 表值必须等于 maxValue ──
        if (!ranged.isEmpty()) {
            QJsonObject highJson;
            for (int i = 0; i < ranged.size(); ++i)
                highJson.insert(ranged.at(i).name, QJsonValue(highFed.at(i)));
            if (loadWith(highJson)) {
                for (int i = 0; i < ranged.size(); ++i) {
                    bool okNum = false;
                    const QVariant got = node->getParam(ranged.at(i).name);
                    const double d = got.toDouble(&okNum);
                    if (!okNum || d != highWant.at(i))
                        problems << QStringLiteral("%1 :: [%2] 载入越上界 %3 ⇒ 表里是 %4，期望 maxValue=%5")
                                        .arg(reg.id, ranged.at(i).name)
                                        .arg(highFed.at(i)).arg(tableText(got)).arg(highWant.at(i));
                    else
                        ++highLeg;
                }
            }
        }

        // ── 腿②：数值参数被塞进解析不出数的字符串 ⇒ 回退 defaultValue ──
        if (!ranged.isEmpty()) {
            QJsonObject junkJson;
            for (const ParamSpec &s : ranged)
                junkJson.insert(s.name, QJsonValue(QStringLiteral("u17-not-a-number")));
            if (loadWith(junkJson)) {
                for (const ParamSpec &s : ranged) {
                    bool okNum = false;
                    const QVariant got = node->getParam(s.name);
                    const double d = got.toDouble(&okNum);
                    if (!okNum || d != s.defaultValue.toDouble())
                        problems << QStringLiteral("%1 :: [%2] 载入解析不出的值 ⇒ 表里是 %3，期望 defaultValue=%4")
                                        .arg(reg.id, s.name, tableText(got))
                                        .arg(s.defaultValue.toString());
                    else
                        ++junkLeg;
                }
            }
        }

        // ── 腿③：Enum 界外回退 defaultValue、界内照抄 index ──
        QJsonObject enumBadJson;
        QVector<ParamSpec> enumAll, enumOut;    // enumOut＝候选数 >=2，界内那条才有对象
        for (const ParamSpec &s : list) {
            if (s.type != ParamType::Enum)
                continue;
            enumAll << s;
            enumBadJson.insert(s.name, QJsonValue(double(s.enumValues.size())));
            if (s.enumValues.size() >= 2)
                enumOut << s;
        }
        if (!enumAll.isEmpty() && loadWith(enumBadJson)) {
            for (const ParamSpec &s : enumAll) {
                const QVariant got = node->getParam(s.name);
                const QVariant expected = enumValueAtIndex(
                    s, enumIndexForValue(s, s.defaultValue));
                if (got != expected)
                    problems << QStringLiteral("%1 :: Enum [%2] 载入界外 index=%3 ⇒ 表里是 %4，期望 defaultValue=%5")
                                    .arg(reg.id, s.name)
                                    .arg(s.enumValues.size()).arg(tableText(got))
                                    .arg(tableText(expected));
                else
                    ++enumBadLeg;
            }
        }
        if (!enumOut.isEmpty()) {
            QJsonObject enumGoodJson;
            for (const ParamSpec &s : enumOut)
                enumGoodJson.insert(s.name, QJsonValue(1.0));
            if (loadWith(enumGoodJson)) {
                for (const ParamSpec &s : enumOut) {
                    const QVariant got = node->getParam(s.name);
                    const QVariant expected = enumValueAtIndex(s, 1);
                    if (got != expected)
                        problems << QStringLiteral("%1 :: Enum [%2] 载入界内 index=1 ⇒ 表里是 %3，期望 %4")
                                        .arg(reg.id, s.name, tableText(got), tableText(expected));
                    else
                        ++enumGoodLeg;
                }
            }
        }

        // ── 腿⑤：写侧 setParam 的区间钳制（src/HalconNode.cpp:132～:147）──
        // 它和载入侧的 validateParamValue 是**两段各自独立的实现**（§3.21 表 1）：
        // 本轮之前这条只有 OpencvThresholdNode.minVal 一个松断言，此处钉成与腿①同宽度的闸。
        for (int i = 0; i < ranged.size(); ++i) {
            node->setParam(ranged.at(i).name, QVariant(lowFed.at(i)));
            bool okNum = false;
            const QVariant got = node->getParam(ranged.at(i).name);
            const double d = got.toDouble(&okNum);
            if (!okNum || d != lowWant.at(i))
                problems << QStringLiteral("%1 :: [%2] 写侧 setParam 越下界 %3 ⇒ 表里是 %4，期望 minValue=%5")
                                .arg(reg.id, ranged.at(i).name)
                                .arg(lowFed.at(i)).arg(tableText(got)).arg(lowWant.at(i));
            else
                ++writeLowLeg;

            node->setParam(ranged.at(i).name, QVariant(highFed.at(i)));
            bool okNum2 = false;
            const QVariant got2 = node->getParam(ranged.at(i).name);
            const double d2 = got2.toDouble(&okNum2);
            if (!okNum2 || d2 != highWant.at(i))
                problems << QStringLiteral("%1 :: [%2] 写侧 setParam 越上界 %3 ⇒ 表里是 %4，期望 maxValue=%5")
                                .arg(reg.id, ranged.at(i).name)
                                .arg(highFed.at(i)).arg(tableText(got2)).arg(highWant.at(i));
            else
                ++writeHighLeg;
        }

        // ── 读数⑥（不判红）：写侧对"解析不出的值"不回退 defaultValue ──
        // 载入侧腿② 回退（src/HalconNode.cpp:309／:318），写侧 :138／:143 是 `if (ok)` 才钳、
        // 不钳就原样写表 ⇒ 两段实现口径不一致。这里只把不一致的条数报出来：
        // 改成回退会动到所有程序化写参的现值语义（产品决策，同 §3.16 那格 U-17）。
        for (const ParamSpec &s : ranged) {
            node->setParam(s.name, QVariant(QStringLiteral("u17-not-a-number")));
            const QVariant got = node->getParam(s.name);
            if (got != s.defaultValue)
                ++writeJunkRaw;
        }

        delete node;
    }

    qWarning().noquote() << QStringLiteral(
        "[U17-LOAD] specNodes=%1 noSpecNodes=%2 lowLeg=%3 highLeg=%4 junkLeg=%5 enumBadLeg=%6 "
        "enumGoodLeg=%7 rawLeg=%8 noSpecRaw=%9 skippedRange=%10 threw=%11 shadowCount=%12 "
        "writeLowLeg=%13 writeHighLeg=%14 writeJunkRaw=%15")
        .arg(specNodes).arg(noSpecNodes).arg(lowLeg).arg(highLeg).arg(junkLeg).arg(enumBadLeg)
        .arg(enumGoodLeg).arg(rawLeg).arg(noSpecRaw).arg(skippedRange).arg(threw).arg(shadowIds.size())
        .arg(writeLowLeg).arg(writeHighLeg).arg(writeJunkRaw);
    if (!shadowIds.isEmpty())
        qWarning().noquote() << QStringLiteral("[U17-SHADOW] %1").arg(shadowIds.join(QStringLiteral(" | ")));

    // 判词在前、空转闸在后：改坏一条腿时先看到"哪几条参数没钳住"，
    // 而不是被下面的下限抢红（本轮 A1～A7 七臂实测过这个次序问题）。
    QVERIFY2(problems.isEmpty(),
             qPrintable(QStringLiteral("U17: 钳制口径有 %1 处不符（明细逐条随附）\n%2")
                            .arg(problems.size()).arg(problems.join(QStringLiteral("\n")))));

    // 空转闸：每条腿都得真扫到东西，否则"没红"不等于"拦得住"。
    // 下限取本轮实测（见上面 [U17-LOAD]）之下一档，不是随手数。
    QVERIFY2(specNodes > 40,
             qPrintable(QStringLiteral("本闸只扫到 %1 个带参数声明的算子，口径已失效").arg(specNodes)));
    QVERIFY2(lowLeg > 150,
             qPrintable(QStringLiteral("腿①下界只执行了 %1 条 ⇒ 区间参数口径已失效").arg(lowLeg)));
    QVERIFY2(highLeg > 150,
             qPrintable(QStringLiteral("腿①上界只执行了 %1 条 ⇒ 区间参数口径已失效").arg(highLeg)));
    QVERIFY2(junkLeg > 150,
             qPrintable(QStringLiteral("腿②只执行了 %1 条 ⇒ 解析回退口径已失效").arg(junkLeg)));
    QVERIFY2(enumBadLeg > 15,
             qPrintable(QStringLiteral("腿③界外只执行了 %1 条 ⇒ Enum 口径已失效").arg(enumBadLeg)));
    QVERIFY2(enumGoodLeg > 15,
             qPrintable(QStringLiteral("腿③界内只执行了 %1 条 ⇒ Enum 口径已失效").arg(enumGoodLeg)));
    QVERIFY2(rawLeg > 60,
             qPrintable(QStringLiteral("腿④只执行了 %1 条 ⇒ 未声明键那条腿已空转").arg(rawLeg)));
    QVERIFY2(writeLowLeg > 150,
             qPrintable(QStringLiteral("腿⑤写侧下界只执行了 %1 条 ⇒ setParam 钳制那条腿已空转").arg(writeLowLeg)));
    QVERIFY2(writeHighLeg > 150,
             qPrintable(QStringLiteral("腿⑤写侧上界只执行了 %1 条 ⇒ setParam 钳制那条腿已空转").arg(writeHighLeg)));
}

void ParamPanelBindingTest::testInvalidSpecValuesFallBackAcrossEntryPoints()
{
    class TestCalibrationNode : public CalibrationNode {
    public:
        using HalconNode::setParamDirect;
    };
    TestCalibrationNode node;
    node.init();

    const double defaultFocus = 16.0;
    ParamSpec unboundedDouble;
    unboundedDouble.name = QStringLiteral("unboundedDouble");
    unboundedDouble.type = ParamType::Double;
    unboundedDouble.defaultValue = 3.5;
    node.registerParam(unboundedDouble);
    ParamSpec declaredBool;
    declaredBool.name = QStringLiteral("declaredBool");
    declaredBool.type = ParamType::Bool;
    declaredBool.defaultValue = false;
    node.registerParam(declaredBool);

    ParamSpec duplicateDouble = unboundedDouble;
    duplicateDouble.defaultValue = 3.5;
    node.registerParam(duplicateDouble);
    int duplicateCount = 0;
    for (const ParamSpec &spec : node.paramSpecs()) {
        if (spec.name == QStringLiteral("unboundedDouble"))
            ++duplicateCount;
    }
    QCOMPARE(duplicateCount, 1);
    QCOMPARE(node.getParam(QStringLiteral("unboundedDouble")).toDouble(), 3.5);

    ParamSpec invalidDefault;
    invalidDefault.name = QStringLiteral("invalidDefault");
    invalidDefault.type = ParamType::Double;
    invalidDefault.defaultValue = std::numeric_limits<double>::infinity();
    node.registerParam(invalidDefault);
    QVERIFY(!node.hasParam(QStringLiteral("invalidDefault")));

    ParamSpec stringSpec;
    stringSpec.name = QStringLiteral("declaredString");
    stringSpec.type = ParamType::String;
    stringSpec.defaultValue = QStringLiteral("safe");
    node.registerParam(stringSpec);

    node.setParam(QStringLiteral("focus"),
                  std::numeric_limits<double>::infinity());
    QCOMPARE(node.getParam(QStringLiteral("focus")).toDouble(), defaultFocus);
    node.setParam(QStringLiteral("unboundedDouble"),
                   std::numeric_limits<double>::infinity());
    QCOMPARE(node.getParam(QStringLiteral("unboundedDouble")).toDouble(), 3.5);
    node.setParam(QStringLiteral("declaredBool"), true);
    QVERIFY(node.getParam(QStringLiteral("declaredBool")).toBool());
    node.setParam(QStringLiteral("declaredBool"), QStringLiteral("not-bool"));
    QVERIFY(!node.getParam(QStringLiteral("declaredBool")).toBool());

    const QJsonObject params{{QStringLiteral("focus"), QStringLiteral("NaN")},
                              {QStringLiteral("declaredBool"), QStringLiteral("not-bool")}};
    node.fromJson(QJsonObject{{QStringLiteral("params"), params}});
    QCOMPARE(node.getParam(QStringLiteral("focus")).toDouble(), defaultFocus);
    QVERIFY(!node.getParam(QStringLiteral("declaredBool")).toBool());

    node.setParamDirect(QStringLiteral("focus"),
                        std::numeric_limits<double>::quiet_NaN());
    node.setParamDirect(QStringLiteral("unboundedDouble"),
                        std::numeric_limits<double>::quiet_NaN());
    node.setParamDirect(QStringLiteral("declaredBool"), QStringLiteral("not-bool"));
    node.normalizeRuntimeParams();
    QCOMPARE(node.getParam(QStringLiteral("focus")).toDouble(), defaultFocus);
    QCOMPARE(node.getParam(QStringLiteral("unboundedDouble")).toDouble(), 3.5);
    QVERIFY(!node.getParam(QStringLiteral("declaredBool")).toBool());
}

void ParamPanelBindingTest::testNodeDescriptorExposesParamsResultsPortsAndThread()
{
    registerAllNodes();
    const NodeDescriptor descriptor =
        NodeRegistry::instance().describeById(QStringLiteral("OpencvThresholdNode"));

    QVERIFY(!descriptor.id.isEmpty());
    QCOMPARE(descriptor.id, QStringLiteral("OpencvThresholdNode"));
    QCOMPARE(descriptor.category, static_cast<int>(NodeBase::IMAGE_PROCESSING));
    QVERIFY(!descriptor.params.isEmpty());
    QVERIFY(!descriptor.results.isEmpty());
    QVERIFY(!descriptor.ports.isEmpty());
    QCOMPARE(descriptor.executionThread, NodeExecutionThread::WorkerThread);

    bool sawInput = false;
    bool sawOutput = false;
    bool sawTypedOutput = false;
    for (const NodePortDescriptor &port : descriptor.ports) {
        sawInput |= port.direction == NodePortDescriptor::Direction::Input
                    && port.name == QStringLiteral("输入图像")
                    && port.type == PortDataType::Image;
        sawOutput |= port.direction == NodePortDescriptor::Direction::Output
                     && port.name == QStringLiteral("输出");
        sawTypedOutput |= port.direction == NodePortDescriptor::Direction::Output
                          && port.name == QStringLiteral("输出")
                          && port.type == PortDataType::Image;
    }
    QVERIFY(sawInput);
    QVERIFY(sawOutput);
    QVERIFY2(sawTypedOutput, "输出端口必须带上自身类型，不能只写主端口类型或漏写");

    TcpCommNode communicationNode;
    communicationNode.init();
    const NodeDescriptor communication = communicationNode.descriptor();
    QCOMPARE(communication.executionThread, NodeExecutionThread::GuiThread);
}

// ── T14（U-8 本轮，推进计划 §3.22）：把「哪些算子一个参数声明都不发」立成显式名单闸 ──
// 契约：注册表里每个 HalconNode 走完 init() 之后 paramSpecs() 为空的**集合**，必须与下面这份
//      24 条名单**集合相等**（比的是集合，不比注册顺序；2026-11-08 因 HalconImageSourceNode
//      摘注册由 25 条减为 24 条）：
//   ① 名单外新冒出来的不发声明算子（＝新增算子忘了 registerParams，或故意只发一条都算没有）⇒ extra ⇒ 红；
//   ② 名单里的算子开始发声明了（口径变了 ⇒ 名单该由人改，不该由红悄悄吞掉）⇒ missing ⇒ 红；
//   ③ 名单自己写错／写漏被 ①② 双向覆盖，不另设第三判。
// 名单来源：本轮实跑 [U4-SWEEP T5] 与 [T6] 的 NOSPECS 行（两份逐位一致，读数在 build/u8_probe/），
//          不是读盘推断。⇒ 本闸只钉"这份名单不变"，不评价"这 25 个该不该有声明"（那是 U-17a／U-8 的后半）。
namespace {

// actual ＼ expected 与 expected ＼ actual，各自去重排序。
// 单独成函数是为了让"判定自己被改坏"能由下面的合成牙腿喂出来，不必动产品代码（同 T7 的口径）。
void rosterDiff(const QStringList &actual, const QStringList &expected,
                QStringList &extra, QStringList &missing)
{
    extra.clear();
    missing.clear();
    QSet<QString> actualSet;
    for (const QString &id : actual) actualSet.insert(id);
    QSet<QString> expectedSet;
    for (const QString &id : expected) expectedSet.insert(id);
    for (const QString &id : actualSet) {
        if (!expectedSet.contains(id)) extra << id;
    }
    for (const QString &id : expectedSet) {
        if (!actualSet.contains(id)) missing << id;
    }
    extra.sort();
    missing.sort();
}

} // namespace

void ParamPanelBindingTest::testOperatorsWithoutParamSpecsAreExactlyThisRoster()
{
    registerAllNodes();   // 注册表由这个调用填（不是静态自注册）⇒ 单跑本函数时必须自己填一次

    static const QStringList expected = {
        // ── 2026-12-16 逐项判定：以下 5 个是"判定后保持零 spec"，不是"还没迁" ──
        // ChannelMerge：通道是端口/逻辑槽，无配置参数；HistogramEqualize：无算法参数，
        //   ROI 是几何 ROI（同类 ROI 算子也只登记算法参数）；ImageInvert：纯图像变换。
        // OpencvPixelStats：灰度三项是运行结果，已在 resultDisplayFields() 声明，不是配置。
        // MvsImageSource：配置存成员、setParam/getParam 全覆写（相机寄存器缓存），
        //   单源化需硬件在环，见 include/MvsImageSourceNode.h 的刻意例外说明。
        QStringLiteral("ChannelMergeNode"),
        // ClassifyNode 的两个阈值和三个分类名已登记，手写面板控件名与参数名对齐。
        // CounterNode 的 conditionMode/threshold 与 SortNode 的 order 已登记。
        // ColorConversionNode 已于 2026-12-15 登记 conversionType 的 Enum spec（自定义面板不变），
        // 因为它改值必须推进配置版本；名册同步删除，否则 missing 判红。
        // DelayNode 已登记 delayMs 的 Int spec，并把手写 QSpinBox 对象名对齐为参数名。
        // DistanceNode 的四个坐标已登记 Double spec，并保留原手写面板。
        // FilterNode 的 operator/threshold 已登记，比较符使用显式字符串值映射。
        // FormatNode 的 template/outputSuffix 已登记并对齐纯文本控件。
        // FormulaNode.expression 已登记 MultiLine；求值与订阅原文语义保持不变。
        // HalconImageSourceNode 已于 2026-11-08 移除注册（采集统一走 MVS，HALCON 采集插件
    // 不在打包白名单里）⇒ 名册同步删掉，否则 missing 判红。类本身仍保留在代码里。
        QStringLiteral("HistogramEqualizeNode"), QStringLiteral("ImageInvertNode"),
        QStringLiteral("MvsImageSourceNode"),
        QStringLiteral("OpencvPixelStatsNode"),
        // ProtocolParse 的 delimiter 与 fieldDefs 均已登记（fieldDefs 走 ParamType::VariantList）。
        // RecordNode 的 flowName/nodeName/passed 已登记；passed 的既有配置语义未改。
        // ScriptNode 的 language/scriptContent 已登记；language 用带候选补全的 QLineEdit，
        // 未知语言原样保留，执行期由安全策略明确拒绝（不登记 Enum，避免静默改语义）。
        // SendDataNode/ReceiveDataNode 的 deviceName 已登记为 String，候选由
        // paramCandidates() 从运行时设备列表提供；未伪装成静态枚举。
        // SubFlowNode.subFlowName 已登记，名称解析与定义校验仍由执行器负责。
        // WriteFileNode 已登记 filePath，路径框对齐参数名；浏览按钮由 U5 单候选规则检查。
    };

    // 牙腿（先跑）：钉住"判定本身"有牙——名单一个字没改、判定被拆坏时也要红。
    // 输入是下面这份**合成小表**，刻意不用 `expected`：本轮实测过，一旦拿 `expected` 造合成输入，
    // "名单自己少一条／改一个字符"这类坏法会把两侧同时变成同一份 ⇒ 红在牙腿、且真名单腿连一行读数都没有
    // （改坏自证 F1／F4 的第一版就是这样，见 §3.22 表 2 末）。
    // 明细一律 ASCII：QtTest 的日志通道在 cp936 控制台下会把中文打成乱码（§3.9 表 3 同源）。
    {
        const QStringList base = { QStringLiteral("AlphaNode"), QStringLiteral("BetaNode"),
                                   QStringLiteral("GammaNode") };
        QStringList dropped = base;
        dropped.removeOne(QStringLiteral("BetaNode"));

        QStringList extra;
        QStringList missing;

        rosterDiff(base, dropped, extra, missing);
        QVERIFY2(extra.size() == 1 && missing.isEmpty(),
                 qPrintable(QStringLiteral("U8 TEETH-L1 (drop one from expected side): want extra=1(BetaNode)/missing=0, got extra=%1%2 missing=%3%4")
                                .arg(extra.size()).arg(extra.join(QLatin1Char(',')))
                                .arg(missing.size()).arg(missing.join(QLatin1Char(',')))));

        rosterDiff(dropped, base, extra, missing);
        QVERIFY2(extra.isEmpty() && missing.size() == 1,
                 qPrintable(QStringLiteral("U8 TEETH-L2 (drop one from actual side): want extra=0/missing=1(BetaNode), got extra=%1 missing=%2%3")
                                .arg(extra.size()).arg(missing.size())
                                .arg(missing.join(QLatin1Char(',')))));

        // 顺序不参与判定：转一位再比，两侧差异都必须是 0
        QStringList rotated = base;
        rotated.push_back(rotated.takeFirst());
        rosterDiff(rotated, base, extra, missing);
        QVERIFY2(extra.isEmpty() && missing.isEmpty(),
                 qPrintable(QStringLiteral("U8 TEETH-L3 (rotation only): want 0/0, got extra=%1 missing=%2")
                                .arg(extra.size()).arg(missing.size())));

        // 只差大小写都不许混过去（防止名单被"就近改成一个像的名字"顶掉，也防止比较被改成大小写不敏感）
        QStringList renamed = base;
        renamed.replace(renamed.indexOf(QStringLiteral("BetaNode")),
                        QStringLiteral("bETANode"));
        rosterDiff(renamed, base, extra, missing);
        QVERIFY2(extra.size() == 1 && missing.size() == 1,
                 qPrintable(QStringLiteral("U8 TEETH-L4 (case-only difference): want extra=1/missing=1, got extra=%1 missing=%2")
                                .arg(extra.size()).arg(missing.size())));

        // 去重口径：actual 侧重复出现同一个 id 不算多一条
        QStringList duplicated = base;
        duplicated << base;
        rosterDiff(duplicated, base, extra, missing);
        QVERIFY2(extra.isEmpty() && missing.isEmpty(),
                 qPrintable(QStringLiteral("U8 TEETH-L5 (duplicated ids on actual side): want 0/0, got extra=%1 missing=%2")
                                .arg(extra.size()).arg(missing.size())));
    }

    QStringList actual;
    QStringList badCreate;
    int registry = 0;
    int withSpecs = 0;

    const QList<NodeRegistration> regs = NodeRegistry::instance().all();
    for (const NodeRegistration &reg : regs) {
        ++registry;
        HalconNode *node = qobject_cast<HalconNode *>(
            NodeRegistry::instance().createById(reg.id, this));
        if (!node) {
            badCreate << QStringLiteral("%1 :: createById null or not a HalconNode").arg(reg.id);
            continue;
        }
        node->init();   // 参数在 init() 里注册，与四条载入路径同序（§3.21 表 0）
        if (node->paramSpecs().isEmpty()) actual << reg.id;
        else ++withSpecs;
        delete node;
    }

    QStringList extra;
    QStringList missing;
    rosterDiff(actual, expected, extra, missing);

    qWarning().noquote() << QStringLiteral(
        "[U8-ROSTER] registry=%1 withSpecs=%2 noSpecActual=%3 expected=%4 extra=%5 missing=%6 badCreate=%7")
        .arg(registry).arg(withSpecs).arg(actual.size()).arg(expected.size())
        .arg(extra.size()).arg(missing.size()).arg(badCreate.size());
    if (!extra.isEmpty())
        qWarning().noquote() << QStringLiteral("  EXTRA %1").arg(extra.join(QStringLiteral(",")));
    if (!missing.isEmpty())
        qWarning().noquote() << QStringLiteral("  MISSING %1").arg(missing.join(QStringLiteral(",")));
    if (!badCreate.isEmpty())
        qWarning().noquote() << QStringLiteral("  BADCREATE %1").arg(badCreate.join(QStringLiteral(" | ")));

    // 判词在前、空转闸在后（次序口径同 §3.21：改坏时要先看到"哪几条进出名单"）
    QVERIFY2(badCreate.isEmpty(),
             qPrintable(QStringLiteral("U8: %1 operator(s) could not be created as HalconNode")
                            .arg(badCreate.size())));
    QVERIFY2(extra.isEmpty(),
             qPrintable(QStringLiteral("U8: %1 operator(s) emit no paramSpecs but are not on the roster"
                                       " (see EXTRA line above)").arg(extra.size())));
    QVERIFY2(missing.isEmpty(),
             qPrintable(QStringLiteral("U8: %1 roster operator(s) now emit paramSpecs"
                                       " (see MISSING line above)").arg(missing.size())));

    // 空转闸：名单本身与分母都得对得上，否则"没红"不等于"拦得住"
    QVERIFY2(expected.size() == 5,    // SubFlow/ProtocolParse(delimiter)/Script/SendData/Record 等已迁移
             qPrintable(QStringLiteral("名单字面量自己变成 %1 条 ⇒ 本闸的基准已失效").arg(expected.size())));
    QVERIFY2(registry > 60,
             qPrintable(QStringLiteral("注册表只枚举到 %1 个算子 ⇒ 分母已失效").arg(registry)));
    QVERIFY2(withSpecs > 40,
             qPrintable(QStringLiteral("只扫到 %1 个发声明的算子 ⇒ 分母已失效").arg(withSpecs)));
    QVERIFY2(!actual.isEmpty(),
             qPrintable(QStringLiteral("实跑名单为空 ⇒ 本闸无从比较")));
    QVERIFY2(actual.size() + withSpecs == registry,
             qPrintable(QStringLiteral("denominator mismatch: noSpec=%1 withSpecs=%2 registry=%3")
                            .arg(actual.size()).arg(withSpecs).arg(registry)));
}

// ── T15（U-5）：两处无名 findChild 命中的到底是不是「唯一候选」——从读盘推断升级成运行期读数 ──
// 站点 1：src/HalconNode.cpp:1148 `editor->findChild<QPushButton *>()`（FilePath 浏览按钮，无名）
// 站点 2：src/VariablePanel.cpp:115  `target->findChild<QLineEdit *>()`（变量引用的内嵌腿，无名）
// §3.7 表 3 把这两处的「单候选」记成**读盘**级（人眼看代码"这里只建了一颗"）⇒ 本闸把它变成每次门禁
// 都重跑的读数：甲＝全注册表逐字段槽位的同类型候选数；乙＝每条 FilePath 声明逐条（无名那次命中必须
// 就是带 `_fileParamName`==参数名的那颗，且容器里只有一颗）；丙＝9 种 ParamType 合成夹具直接喂进
// 站点 2 那条腿，量返回值／文本落点／参数表回读。
// 默认路径**不开窗口、不起事件循环**：产品里有两处 `QTimer::singleShot(100, [=](){ 立刻解引用捕获的
// 行编辑 })`（src/ColorConversionNode.cpp:297 / src/HalconNode.cpp:642）在面板析构之后仍会触发（本轮
// 新登记 U-19）。实测：全注册表扫面之后只要再转一次事件循环就段错误（RC=139，见 §3.25 表 4），所以
// "谁真能成为 focusWidget"这条窗口态可达性只放在 VFP_U5_WINDOW_PROBE=1 的取证腿里跑，不进默认门禁。
void ParamPanelBindingTest::testUnnamedFindChildSitesAreSingleCandidate()
{
    registerAllNodes();

    // ── 丁（取证腿，默认不跑）：真显示窗口，量 NoFocus 容器能不能成为 QApplication::focusWidget ──
    if (qEnvironmentVariableIsSet("VFP_U5_WINDOW_PROBE")) {
        const QList<U7Arm> wArms = {ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath,
                                    ArmMultiLine, ArmEnum, ArmPoint, ArmRect};
        const QString wMarker = QStringLiteral("{9.probe}");
        QStringList wReadings;
        int wNotExposed = 0;
        for (U7Arm arm : wArms) {
            const QString tag = QString::fromLatin1(u7ArmTag(arm));
            U7TypeFixture node(arm);
            node.init();
            QWidget *panel = node.createParamPanel();
            QVERIFY2(panel, qPrintable(tag + QStringLiteral(":PANEL-NULL")));
            QWidget *window = new QWidget();
            auto *lay = new QVBoxLayout(window);
            lay->setContentsMargins(0, 0, 0, 0);
            lay->addWidget(panel);
            window->show();
            const bool exposed = QTest::qWaitForWindowExposed(window);
            if (!exposed) ++wNotExposed;
            window->activateWindow();
            QTest::qWait(30);

            const ParamSpec s = node.paramSpecs().constFirst();
            QWidget *named = nullptr;
            for (const NamedControl &c : controlsTheRefresherLooksFor(s)) {
                named = findChildByNameAndClass(window, c.cls, c.name);
                if (named) break;
            }
            QWidget *field = named ? fieldOfWidget(named) : nullptr;
            QVERIFY2(field, qPrintable(tag + QStringLiteral(":NO-FIELD")));

            // 沿**真实 Tab 键事件**走焦点链：Tab 要发给当前 focusWidget（Qt 的 focusNextPrevChild 在
            // 被聚焦控件的 keyPressEvent 里触发，发给顶层容器不走这条路；该函数本身是 protected）。
            QStringList chain;
            QSet<QWidget *> seen;
            field->setFocus();
            QWidget *cursor = QApplication::focusWidget();
            const QString seededFocus = cursor ? QString::fromLatin1(cursor->metaObject()->className())
                                               : QStringLiteral("(null)");
            for (int i = 0; i < 10 && cursor; ++i) {
                seen.insert(cursor);
                chain << QStringLiteral("%1#%2/edits=%3")
                             .arg(QString::fromLatin1(cursor->metaObject()->className()),
                                  cursor->objectName().isEmpty() ? QStringLiteral("<anon>") : cursor->objectName())
                             .arg(cursor->findChildren<QLineEdit *>().size());
                QTest::keyClick(cursor, Qt::Key_Tab);
                QWidget *next = QApplication::focusWidget();
                if (!next || next == cursor || seen.contains(next)) break;
                cursor = next;
            }
            const bool wInserted = VariablePanel::insertReferenceInto(field, wMarker);
            int wHits = 0;
            for (QLineEdit *e : window->findChildren<QLineEdit *>()) {
                if (e->text().contains(wMarker)) ++wHits;
            }
            const QString wValueAfter = node.getParam(s.name).toString();
            wReadings << QStringLiteral("ARM %1 exposed=%2 field=%3 fieldFocus=%4 "
                                        "setFocus->focusWidget=%5 tabChain=%6 "
                                        "| inserted=%7 hits=%8 valueAfter=%9")
                             .arg(tag)
                             .arg(exposed)
                             .arg(QString::fromLatin1(field->metaObject()->className()))
                             .arg(static_cast<int>(field->focusPolicy()))
                             .arg(seededFocus)
                             .arg(chain.isEmpty() ? QStringLiteral("(empty)") : chain.join(QStringLiteral(" > ")))
                             .arg(wInserted)
                             .arg(wHits)
                             .arg(wValueAfter);
            delete window;
        }
        qWarning().noquote() << "[U5-T15-D] window leg ONLY (VFP_U5_WINDOW_PROBE=1) - not part of the default gate";
        for (const QString &line : wReadings) qWarning().noquote() << "  " << line;
        QVERIFY2(wNotExposed == 0, "窗口未暴露，本腿读数无效");
        // 本腿实测钉住的一条前提：Qt::NoFocus 的容器字段（String／FilePath／Point／Rect）也能成为
        // QApplication::focusWidget ⇒ 站点 2 那条"target 不是行编辑"的兜底腿在生产里真的可达。
        return;
    }

    const QList<NodeRegistration> regs = NodeRegistry::instance().all();

    // ── 甲／乙：全注册表逐字段槽位 ──
    QStringList badSlots;      // 判红项：同一字段槽位里 QLineEdit／QPushButton 候选数 >1
    QStringList fpReadings;    // 每条 FilePath 声明的无名命中读数
    QStringList fpBad;         // 判红项：无名命中不是那颗带 _fileParamName 的按钮／容器里不止一颗
    QStringList panelFails;
    int panelsBuilt = 0;
    int fieldSlots = 0;
    for (const NodeRegistration &reg : regs) {
        HalconNode *node = qobject_cast<HalconNode *>(
            NodeRegistry::instance().createById(reg.id, this));
        if (!node) { panelFails << reg.id + ":create-null"; continue; }
        node->init();
        QWidget *panel = node->createParamPanel();
        if (!panel) { panelFails << reg.id + ":panel-null"; delete node; continue; }
        ++panelsBuilt;
        for (QWidget *w : panel->findChildren<QWidget *>()) {
            // 字段槽位＝在这个 QFormLayout 的 field 列上（Qt 6.11 没有 isField()，用公开的
            // labelForField() 反查：有配对标签的那个控件才是字段，标签自己不算进来，否则分母翻倍）。
            QWidget *host = w->parentWidget();
            QFormLayout *fl = host ? qobject_cast<QFormLayout *>(host->layout()) : nullptr;
            if (!fl || !fl->labelForField(w)) continue;
            ++fieldSlots;
            const int edits = w->findChildren<QLineEdit *>().size();
            const int btns = w->findChildren<QPushButton *>().size();
            if (edits > 1 || btns > 1) {
                badSlots << QStringLiteral("%1 obj=%2 cls=%3 lineEdits=%4 buttons=%5")
                                .arg(reg.id,
                                     w->objectName().isEmpty() ? QStringLiteral("<anon>") : w->objectName())
                                .arg(QString::fromLatin1(w->metaObject()->className()))
                                .arg(edits).arg(btns);
            }
        }
        for (const ParamSpec &spec : node->paramSpecs()) {
            if (spec.type != ParamType::FilePath) continue;
            QLineEdit *ed = panel->findChild<QLineEdit *>(spec.name);
            QWidget *editor = ed ? fieldOfWidget(ed) : nullptr;
            if (!editor) {
                fpBad << QStringLiteral("%1/%2 EDITOR-NOT-FOUND").arg(reg.id, spec.name);
                continue;
            }
            const int btnCount = editor->findChildren<QPushButton *>().size();
            QPushButton *unnamed = editor->findChild<QPushButton *>();
            const QString owner = unnamed ? unnamed->property("_fileParamName").toString()
                                          : QStringLiteral("(no-hit)");
            fpReadings << QStringLiteral("%1/%2 buttons=%3 owner=%4").arg(reg.id, spec.name)
                                                                .arg(btnCount).arg(owner);
            if (!unnamed) {
                fpBad << QStringLiteral("%1/%2 UNNAMED-NOT-HIT").arg(reg.id, spec.name);
            } else if (btnCount != 1) {
                fpBad << QStringLiteral("%1/%2 buttons=%3（无名 findChild 只会取第一个）").arg(reg.id, spec.name).arg(btnCount);
            } else if (owner != spec.name) {
                fpBad << QStringLiteral("%1/%2 owner=%3（无名命中的按钮挂在别的参数名上）").arg(reg.id, spec.name, owner);
            }
        }
        delete panel;
        delete node;
    }

    qWarning().noquote() << QStringLiteral("[U5-T15-AB] registry=%1 panelsBuilt=%2 fieldSlots=%3 "
                                           "multiCandidateSlots=%4 filePathSites=%5")
                                .arg(regs.size()).arg(panelsBuilt).arg(fieldSlots)
                                .arg(badSlots.size()).arg(fpReadings.size());
    for (const QString &line : fpReadings) qWarning().noquote() << "  FP      " << line;
    for (const QString &line : badSlots)   qWarning().noquote() << "  BADSLOT " << line;
    for (const QString &line : fpBad)      qWarning().noquote() << "  FPBAD   " << line;
    for (const QString &line : panelFails) qWarning().noquote() << "  PANELFAIL " << line;

    QVERIFY2(regs.size() > 60,
             qPrintable(QStringLiteral("注册表只枚举到 %1 个算子 ⇒ 分母已失效").arg(regs.size())));
    QVERIFY2(panelFails.isEmpty() && panelsBuilt == regs.size(),
             qPrintable(QStringLiteral("甲 的扫描不完整：panelsBuilt=%1 registry=%2，另有 %3 个建面板失败")
                            .arg(panelsBuilt).arg(regs.size()).arg(panelFails.size())));
    // 249 → 256 → 269（2026-10-28）：再加 ObjectCountingNode 的 dnnBackend/resetOnStart/yoloLayout（+2026-10-29 补登记的 scale/swapRB/mean）与 DnnDetectNode 的 dnnBackend/yoloLayout（原在 registerParams 之外，P1-8 修好后真正上面板）
    // 284 → 288（2026-11-02）：模板匹配对齐 VM 配置参数，新增
    // edgeThreshold / autoContrastThreshold / edgeAperture / coarseLongSide 四个字段
    // → 289：多模板同时匹配开关 matchAllTemplates
    // → 290：链长模式 minVisibleRatio（可见率门槛）
    // → 291：ROI 区域类型 roiType（0=图形 / 1=图像）
    // → 292：输出掩膜开关 outputMask
    // → 293：ROI 创建来源 roiSource（0=绘制 / 1=继承上游）
    // → 294：尺度模式 scaleMode（0=手动 / 1=自动）
    // → 298：结果显示四层显隐（showSearchRegion/MatchResult/MatchPoint/FeaturePoints）
    // → 299：最小链长 minChainLength + 链长模式 chainMode（VM 口径替换我发明的可见率）
    // → 305：运行参数补齐 6 项（阈值类型/手动阈值/排序类型/最大重叠率/延拓阈值/超时控制）
    // → 310：尺度范围 XY（scaleRangeType + scaleMinX/MaxX/MinY/MaxY）
    // → 334（2026-11-03）：Blob 参数加深 +16（阈值类型/极性/低高阈值、外接宽高/圆度/连通性/孔洞填充、
    //        输出个数/排序特征/排序方式/检测框显隐）；卡尺参数加深 +8（边缘模式/边对间距/投影方式/
    //        投影宽度/亚像素/最大结果数/排序/边对连线显隐）
    // → 350（2026-11-03 P1 下一批）：角度 +2（角度范围/线段显隐）、N点标定 +2（标定模型/最大RMS误差）、
    //        相机标定 +6（检测方式/亚像素窗口/最大重投影误差/固定主点/切向置零/固定K3）、
    //        TesseractOCR +3（版面模式/字符白名单/最低置信度）、DeepOCR +3（最短词长/最多词数/词间分隔符）
    // → 351（2026-11-04）：模板匹配检测区域独立输出掩膜 outputSearchMask（VM「输出掩膜（把此区域…）」）
    // → 349（2026-11-05）：不再兼容旧方案：删除模板匹配 roiRow/roiCol 旧左上角参数
    //   （几何唯一表示 = roiCenterCol/Row + roiWidth/Height + roiAngle）；autoEdgeThreshold 更名 autoContrastThreshold
    // → 362（2026-11-05）：二值化按 VM IMVSBinaryModu 补齐运行参数 15 项
    //   （ROI外处理/二值化类型/高低阈值/均值核/高斯核与标准差/比较类型/偏移/Sauvola 五项），
    //   旧 mode+minVal 两项删除（净 +13）
    // → 364（2026-11-05）：形态学按 VM IMVSImageMorphModu 改为 5 项
    //   （形态学类型/形态学形状/迭代次数/核宽/核高），旧 op+kernelSize+iterations 三项删除（净 +2）
    // → 365（2026-11-05）：模糊改为 VM 滤波「高斯」类型（gaussKernelSize 1 项进自动面板）；
    //   中值滤波改为核宽/核高 2 项（旧 radius+maskType 两项删除，净 0）
    // → 366（2026-11-05）：对比度改为 VM 图像增强「对比度」类型（contrastFactor 1 项进自动面板）；
    //   锐化改为 VM「锐化」2 项（sharpenStrength/sharpenKernelSize，旧 weight/maskSize 两项删除，净 0）；
    //   直方图均衡无参数（净 +1）
    // → 369（2026-11-05）：灰度拉伸改为 VM「均值标准差归一化」2 项（meanVal/stdVal，净 +2）；
    //   图像缩放改为 VM 输出宽高+插值+抗混叠 4 项（旧 scaleX/scaleY/interpolation 3 项删除，净 +1）
    // → 376（2026-11-05）：几何变换按 VM 仿射字段对齐：平移 2→6（+4）、旋转 2→5（+3）、镜像 1→1（净 0）
    // → 383（2026-11-05）：Blob 阈值批：阈值方式 6 档 + 软阈值 7 项（净 +7）
    // → 408（2026-11-05）：Blob 形状批：11 组筛选（面积/外接宽高/周长/长短轴/圆形度/矩形度/
    //   质心偏移/轴比/box 角度）统一为 enable+min+max（净 +25）
    // → 418（2026-11-05）：Blob 结果批：13 种排序特征 + 不排序 + 结果判断 10 项（净 +10）
    // → 423（2026-11-05）：Blob 输出批：像素超界使能/最大超界像素、最大内接矩形输出数量、
    //   轮廓输出使能、Blob 图像输出（净 +5）；inscribedRects 是结果串、不上面板故不计
    // → 425（2026-11-05）：卡尺工具批：滤波尺寸、边缘1极性（净 +2）
    // → 436（2026-11-05）：卡尺评分批：边缘对宽度 + 4 计分开关 + 曲线类型/x0/xc/x1/y0/y1（净 +11）；
    //   edgeScores / avgScore 是结果字段、不上面板故不计
    // → 441（2026-11-05）：卡尺位置批：位置/相对位置/归一位置/归一相对位置/灰度 5 个计分开关（净 +5）；
    //   elapsedMs / edgePolarities / edgePositions / edgeGrays 是结果字段故不计
    // → 442（2026-11-05）：卡尺投影方向批：projectionDirection（净 +1）
    // → 443（2026-11-05）：卡尺模糊边缘批：blurEdge（净 +1）
    // → 444（2026-11-05）：卡尺结果显示批：showCaliperEdge（净 +1）；
    //   polarity / edge1Polarity 由 Int 改 Enum（槽位数不变），edgePoints / pairLines / roi* 是结果串故不计
    // → 450（2026-11-05）：卡尺计分曲线批：双边计分（相对间距差）右曲线 6 项
    //   curveTypeH/curveX0H/curveX1H/curveXCH/curveY0H/curveY1H（净 +6）；
    //   curveXc 改名 curveXC、Y计分范围改 0~100 均不改变槽位数
    // → 451（2026-11-05）：卡尺默认值对齐批：拆出 scorePairContrast（边缘对对比度，净 +1）；
    //   edgeMode/maxCount/expectedPairWidth 默认值调整不改变槽位数
    // → 499（2026-11-06）：卡尺每项独立曲线批：9 个计分项各 6 项（净 +54）、
    //   相对间距差右曲线已有 6 项，旧共享左曲线 6 项删除 ⇒ 451 - 12 + 60 = 499
    // → 517（2026-11-06）：卡尺结果判断批：数量/宽度/边缘点0X/0Y/边缘点1X/1Y
    //   各 Enable+Low+High 共 18 项（净 +18）
    // → 516（2026-11-06）：卡尺清理批：删除官方没有的 pairWidth 硬上限（净 -1）
    // → 518（2026-11-08）：模板匹配横切角度范围批：crossAngleMin/crossAngleMax（净 +2）
    // → 520（2026-11-08）：模板匹配轮廓开关批：getContour/outputContour（净 +2）
    // → 521（2026-11-08）：模板匹配多模板合并批：multiTemplateOverlap（净 +1）
    // → 522（2026-11-08）：模板匹配噪点批：considerNoise（净 +1）
    // → 530（2026-11-08）：模板匹配 ROI 继承/屏蔽区批：roiInheritMode + roiInheritX/Y/Width/
    //   Height/Angle（净 +6）、maskSource + maskRegionPolygon（净 +2）
    // → 537（2026-11-08）：模板匹配位置修正批：positionCorrectMode + positionFixtureName +
    //   positionRunX/Y/Angle/ScaleX/ScaleY（净 +7）
    // → 538（2026-11-11）：新增 ChannelSplitNode：colorSpace（净 +1）
    // → 547（2026-11-11）：拟合稳健参数批：直线拟合 weightFunc/maxIterations/rejectPoints/
    //   rejectDistance/angleConstrained/expectedAngle/angleTolerance（净 +7）、
    //   圆拟合 rejectPoints/rejectDistance（净 +2）
    // → 549（2026-11-11）：拟合点集订阅/初始化类型批：直线拟合 + 圆拟合各新增 initType（净 +2）
    // → 551（2026-11-11）：拟合输入方式批：直线拟合 + 圆拟合各新增 inputMode（净 +2）
    // → 561（2026-11-11）：新增 LineLineMeasureNode：sourceMode + 8 个坐标 + angleRange（净 +10）
    // → 569（2026-11-11）：新增 LineCircleMeasureNode：sourceMode + 4 个直线坐标 + 3 个圆参数（净 +8）
    // → 576（2026-11-11）：新增 CircleCircleMeasureNode：sourceMode + 6 个圆心/半径（净 +7）
    // → 577（2026-11-11）：LineLineMeasureNode 补 lineInputMode（净 +1）
    // → 578（2026-11-11）：LineCircleMeasureNode 补 lineInputMode（净 +1）
    // → 579（2026-11-17）：DistanceMeasureNode 补官方「点点测量」angleRange（净 +1）
    // → 583（2026-11-18）：新增 OutputImageNode：saveDir/namePattern/format/overwrite（净 +4）
    // → 584（2026-11-27）：X1 多相机标定隔离，OpencvCalibNode 补 calibKey（净 +1）
    // → 586（2026-11-27）：X3 去畸变补标定分辨率核对宽/高（净 +2）
    // → 587（2026-12-16）：WriteFileNode 的 filePath 改为标准表单字段容器（净 +1）
    QVERIFY2(fieldSlots == 587,
             qPrintable(QStringLiteral("字段槽位分母从 587 变成 %1 ⇒ 本闸口径已漂移，"
                                       "先核对面板改动再把基准一起改").arg(fieldSlots)));
    QVERIFY2(badSlots.isEmpty(),
             qPrintable(QStringLiteral("U5-MULTI: %1 个字段槽位里同类型候选不止一个 ⇒ 站点 1 的无名 "
                                        "findChild 会取到错控件（明细见上方 [U5-T15-AB]）\n%2")
                            .arg(badSlots.size()).arg(badSlots.join(QStringLiteral("\n")))));
    QVERIFY2(fpReadings.size() == 17,
             qPrintable(QStringLiteral("FilePath 声明从 17 条变成 %1 条 ⇒ 乙 的分母已漂移").arg(fpReadings.size())));
    QVERIFY2(fpBad.isEmpty(),
             qPrintable(QStringLiteral("U5-FPSITE: %1 条 FilePath 站点的无名 findChild 命中的不是该参数"
                                        "自己的浏览按钮（明细见上方 [U5-T15-AB]）\n%2")
                            .arg(fpBad.size()).arg(fpBad.join(QStringLiteral("\n")))));

    // ── 丙：9 种 ParamType 直接喂进站点 2 那条无名腿 ──
    // 期望表钉的是**现状**不是**应然**：数值／复合形态下 inserted==true 而参数表没变，等于"已插入引用"
    // 的假成功（本轮登记 U-20）；Point／Rect 容器里候选数是 2／4 ⇒ 无名那次取第一个（本轮登记 U-21）。
    // 谁将来修这两条，本闸会红——那是要求他把这段期望表一起改，不是让他回退。
    // ⚠️ 就地更正（2026-09-29，U-21 结案轮 · 上面四行原文照抄保留）：
    //   ① 编号写反了。台账的实际编号是 U-20＝悬空 singleShot（§3.25 顺带登记、§3.26 结案）、
    //      **U-21＝插引用假成功**、**U-22＝Point/Rect 容器多候选 2／4**（见 §3.25「登记未修」三条）。
    //   ② 上面那句"谁将来修这两条，本闸会红"已经兑现：U-21 本轮修掉 ⇒ Int／Double／Point／Rect
    //      四格的期望从 inserted=true 改成 false（改在下面的 expInserted 处）。这张表不是被口头翻绿的：
    //      同一文件里的 **T17** 独立量「返回值 ⇔ 串真的落在被写过的那个控件里」，它不看这张期望表，
    //      两者必须同时绿才算数——只改这张表会让 T17 红，只改产线代码会让这张表红。
    const QList<U7Arm> arms = {ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath,
                               ArmMultiLine, ArmEnum, ArmPoint, ArmRect};
    const QString marker = QStringLiteral("{9.t15}");
    QStringList armReadings;
    QStringList armBad;
    QStringList multiCandidateArms;
    for (U7Arm arm : arms) {
        const QString tag = QString::fromLatin1(u7ArmTag(arm));
        U7TypeFixture node(arm);
        node.init();
        QWidget *panel = node.createParamPanel();
        if (!panel) { armBad << tag + QStringLiteral(":PANEL-NULL"); continue; }
        const ParamSpec s = node.paramSpecs().constFirst();
        QWidget *named = nullptr;
        for (const NamedControl &c : controlsTheRefresherLooksFor(s)) {
            named = findChildByNameAndClass(panel, c.cls, c.name);
            if (named) break;
        }
        QWidget *field = named ? fieldOfWidget(named) : nullptr;
        if (!field) { armBad << tag + QStringLiteral(":NO-FIELD"); delete panel; continue; }

        const int candidates = field->findChildren<QLineEdit *>().size();
        if (candidates > 1) multiCandidateArms << QStringLiteral("%1 candidates=%2").arg(tag).arg(candidates);
        for (QLineEdit *e : panel->findChildren<QLineEdit *>()) e->clear();
        const QString valueBefore = node.getParam(s.name).toString();

        const bool inserted = VariablePanel::insertReferenceInto(field, marker);

        int hits = 0;
        for (QLineEdit *e : panel->findChildren<QLineEdit *>()) {
            if (e->text().contains(marker)) ++hits;
        }
        const QString valueAfter = node.getParam(s.name).toString();

        bool expInserted = false;
        int expHits = 0;
        bool expChanged = false;
        if (arm == ArmString || arm == ArmFilePath) { expInserted = true; expHits = 1; expChanged = true; }
        else if (arm == ArmMultiLine) {
            // 本轮才接通：自动面板的 MultiLine 造的是 QPlainTextEdit，而本函数以前只认 QTextEdit ⇒ 静默 false。
            // hits 这里**照旧是 0**——它量的是面板里的 QLineEdit 子控件，MultiLine 不是 QLineEdit；
            // 「串到底落没落」这一格由 T17 的 landedIn 判据直接读那个控件本身。
            expInserted = true;
            expChanged = true;
        }
        // 数值型与容器型（Int／Double／Point／Rect）：落不住就返回 false
        //（期望表为什么可以从 inserted=true 翻成 false，见上面「丙」段首那段 U-21 就地更正）

        armReadings << QStringLiteral("%1 field=%2 focusPolicy=%3 candidates=%4 "
                                      "inserted=%5 hits=%6 valueBefore=[%7] valueAfter=[%8]")
                           .arg(tag)
                           .arg(QString::fromLatin1(field->metaObject()->className()))
                           .arg(static_cast<int>(field->focusPolicy()))
                           .arg(candidates)
                           .arg(inserted)
                           .arg(hits)
                           .arg(valueBefore, valueAfter);
        if (inserted != expInserted) {
            armBad << QStringLiteral("%1 inserted=%2（期望 %3）").arg(tag).arg(inserted).arg(expInserted);
        }
        if (hits != expHits) armBad << QStringLiteral("%1 hits=%2（期望 %3）").arg(tag).arg(hits).arg(expHits);
        const bool changed = valueAfter != valueBefore;
        if (changed != expChanged) {
            armBad << QStringLiteral("%1 参数表 changed=%2（期望 %3）").arg(tag).arg(changed).arg(expChanged);
        }
        delete panel;
    }

    qWarning().noquote() << QStringLiteral("[U5-T15-C] arms=%1 multiCandidate=%2 bad=%3")
                                .arg(armReadings.size()).arg(multiCandidateArms.size())
                                .arg(armBad.size());
    for (const QString &line : armReadings) qWarning().noquote() << "  ARM " << line;
    for (const QString &line : armBad) qWarning().noquote() << "  ARMBAD " << line;

    QVERIFY2(armReadings.size() == 9,
             qPrintable(QStringLiteral("丙 只跑成 %1 条臂（应 9 条）⇒ 分母已失效").arg(armReadings.size())));
    QVERIFY2(multiCandidateArms.size() == 2
                 && multiCandidateArms.join(QStringLiteral(",")) == QStringLiteral("Point candidates=2,Rect candidates=4"),
             qPrintable(QStringLiteral("候选数 >1 的臂从「Point(2)／Rect(4)」变成 %1 ⇒ U-21 的登记面变了"
                                        "（明细见上方 [U5-T15-C]）")
                            .arg(multiCandidateArms.join(QStringLiteral(",")))));
    QVERIFY2(armBad.isEmpty(),
             qPrintable(QStringLiteral("U5-INSERTLEG: %1 条臂的运行期读数与期望表不符（明细见上方 [U5-T15-C]）\n%2")
                            .arg(armBad.size()).arg(armBad.join(QStringLiteral("\n")))));

}


// ── T16（U-20）：把「面板／节点已销毁，它挂出去的延迟 lambda 还在事件循环里等」变成默认门禁 ──
// 七条腿，顺序是设计过的（进程一崩后面包不住，所以顺序与标记就是归因手段）：
//   M  机制对照——不碰产线代码，只钉 Qt 那条「带上下文对象的 singleShot 会随接收者销毁而取消」成不成立；
//   ccPanel / ccNode     站点 src/ColorConversionNode.cpp:297 的两种销毁先后；
//   basePanel / baseNode 站点 src/HalconNode.cpp:642（四个走基类面板的算子）的两种销毁先后；
//   imgStaleConnect      站点 src/ImageReadNode.cpp:515/:524：面板先死、信号后发（连接没断就会拿着已释放的布局）；
//   sweep                全注册表面读数：哪些面板真排了这条定时器（名单闸）＋ 删完之后转一次事件循环。
// 「先删谁」是两条独立的腿：删面板留节点＝生产里 ModuleEditorDialog 的生命周期；删节点留面板＝
// FlowScene::removeNode 在编辑窗开着时删掉该节点。两处站点各自都实测到过崩，所以各自都立一条腿。
void ParamPanelBindingTest::testPendingSingleShotIsNotDetonatedByNextEventLoop()
{
    registerAllNodes();
    const QList<NodeRegistration> regs = NodeRegistry::instance().all();
    QVERIFY2(regs.size() > 60,
             qPrintable(QStringLiteral("注册表只枚举到 %1 个算子 ⇒ 分母已失效").arg(regs.size())));

    QStringList legProblems;
    auto buildOne = [&](const QString &id) -> QPair<HalconNode *, QWidget *> {
        HalconNode *node = qobject_cast<HalconNode *>(NodeRegistry::instance().createById(id, this));
        if (!node) { legProblems << QStringLiteral("%1:create-null").arg(id); return {}; }
        node->init();
        QWidget *panel = node->createParamPanel();
        if (!panel) { legProblems << QStringLiteral("%1:panel-null").arg(id); delete node; return {}; }
        return qMakePair(node, panel);
    };
    // 一条腿：建 ids 里的面板 → 只杀一侧 → 转 200 ms 事件循环 → 活着回来；崩在这里就停在标记之间
    auto runLeg = [&](const char *leg, const QStringList &ids, bool killPanel, bool emitAfterPanelDeath) {
        QList<QPair<HalconNode *, QWidget *>> alive;
        for (const QString &id : ids) {
            const auto np = buildOne(id);
            if (np.first) alive.append(np);
        }
        qWarning().noquote() << QStringLiteral("[U20-T16-L] leg=%1 built=%2 killing=%3 emitAfter=%4 spinning")
                                    .arg(QString::fromLatin1(leg))
                                    .arg(alive.size())
                                    .arg(killPanel ? QStringLiteral("PANEL(node kept)") : QStringLiteral("NODE(panel kept)"))
                                    .arg(emitAfterPanelDeath);
        if (killPanel) {
            for (const auto &p : alive) delete p.second;
            if (emitAfterPanelDeath) {
                for (const auto &p : alive) {
                    MvsImageSourceNode *mvs = qobject_cast<MvsImageSourceNode *>(p.first);
                    if (!mvs) { legProblems << QStringLiteral("%1:not-MvsImageSourceNode").arg(p.first->name()); continue; }
                    QMetaObject::invokeMethod(mvs, "thumbnailUpdated", Qt::DirectConnection);
                }
            }
            QTest::qWait(200);
            qWarning().noquote() << QStringLiteral("[U20-T16-L] leg=%1 survived").arg(QString::fromLatin1(leg));
            for (const auto &p : alive) delete p.first;
        } else {
            for (const auto &p : alive) delete p.first;
            QTest::qWait(200);
            qWarning().noquote() << QStringLiteral("[U20-T16-L] leg=%1 survived").arg(QString::fromLatin1(leg));
            for (const auto &p : alive) delete p.second;   // 定时器已在上面那次转循环里跑过，这里收掉不留跨腿污染
        }
    };

    // ── M 机制对照：两条各咬一侧，都不碰产线代码 ──
    {
        bool firedWithCtx = false;
        QWidget *ctx = new QWidget();
        QTimer::singleShot(30, ctx, [&firedWithCtx]() { firedWithCtx = true; });
        delete ctx;                       // 接收者先死
        QTest::qWait(150);
        QVERIFY2(!firedWithCtx,
                 "M1：带上下文对象的 singleShot 在接收者销毁后仍然触发 ⇒ 本轮修法所依赖的机制本身不成立");
        // M2 是 M1 的负对照：同一尺寸／同一等待时长，只是**不传**上下文对象 ⇒ 必须照跑。
        // 这条不随修复翻转（它量的就是缺陷来源），所以它红的时候 M1 那条绿也一起失去解释力。
        bool firedNoCtx = false;
        QTimer::singleShot(30, [&firedNoCtx]() { firedNoCtx = true; });
        QTest::qWait(150);
        QVERIFY2(firedNoCtx,
                 "M2：不带上下文对象的定时器竟然没触发 ⇒ 对照的前提变了，M1 的绿不再算证据");
        qWarning().noquote() << "[U20-T16-M] M1 cancelled-with-receiver=1 M2 fired-without-context=1";
    }

    const QStringList ccIds = {QStringLiteral("ColorConversionNode")};
    const QStringList baseIds = {QStringLiteral("HistogramEqualizeNode"),
                                 QStringLiteral("ContrastStretchNode"),
                                 QStringLiteral("GrayStretchNode"),
                                 QStringLiteral("ImageInvertNode")};
    runLeg("ccPanel", ccIds, true, false);
    runLeg("ccNode", ccIds, false, false);
    runLeg("basePanel", baseIds, true, false);
    runLeg("baseNode", baseIds, false, false);
    // P10：ImageReadNode 已摘除注册，其面板销毁竞态腿随之退役（MVS 面板无同类定时器）

    // ── sweep 面读数：哪些面板里真有那颗 inputImageCombo（＝真排了这条 100 ms 定时器）──
    // 判据用 objectName：全仓只有两处站点 setObjectName("inputImageCombo")（src/HalconNode.cpp:618、
    // src/ColorConversionNode.cpp:262，U-1 具名化那轮的产物），所以"有这颗下拉"＝"走了这两处站点之一"。
    // ⚠️ 预测口径不能只用「有没有 paramSpecs」：本轮实跑 no-spec 的算子有 25 个，而真排这条定时器的只有
    //    5 个——另外 20 个自己写了面板（不走基类那份）。名单因此钉成运行期读数＋显式名单，两向都要相等。
    QStringList scheduled;
    QStringList panelFails;
    int panelsBuilt = 0;
    for (const NodeRegistration &reg : regs) {
        const auto np = buildOne(reg.id);
        if (!np.first) { panelFails << reg.id; continue; }
        ++panelsBuilt;
        if (np.second->findChild<QComboBox *>(QStringLiteral("inputImageCombo")) != nullptr)
            scheduled << QStringLiteral("%1/%2").arg(reg.id,
                                                     QString::fromLatin1(np.first->metaObject()->className()));
        delete np.second;
        delete np.first;
    }
    QStringList expected = {QStringLiteral("ColorConversionNode/ColorConversionNode"),
                            QStringLiteral("HistogramEqualizeNode/HistogramEqualizeNode"),
                            QStringLiteral("ImageInvertNode/ImageInvertNode")};
    QStringList sortedActual = scheduled, sortedExpected = expected;
    sortedActual.sort();
    sortedExpected.sort();
    qWarning().noquote() << QStringLiteral("[U20-T16-S] registry=%1 panelsBuilt=%2 scheduled=%3 panelFails=%4")
                                .arg(regs.size()).arg(panelsBuilt).arg(scheduled.size()).arg(panelFails.size());
    for (const QString &l : sortedActual) qWarning().noquote() << "  SCHED " << l;
    if (!panelFails.isEmpty()) qWarning().noquote() << "  PANELFAIL " << panelFails.join(QStringLiteral(","));

    QVERIFY2(legProblems.isEmpty() && panelFails.isEmpty() && panelsBuilt == regs.size(),
             qPrintable(QStringLiteral("sweep 不完整：panelsBuilt=%1 registry=%2，问题：%3 / %4")
                            .arg(panelsBuilt).arg(regs.size())
                            .arg(legProblems.join(QStringLiteral(",")), panelFails.join(QStringLiteral(",")))));
    QVERIFY2(sortedActual == sortedExpected,
             qPrintable(QStringLiteral("U20-ROSTER: 排了这条定时器的面板名单与本文件里钉的名单不符"
                                        "（实际 %1 个）\n实际：%2\n期望：%3")
                            .arg(scheduled.size())
                            .arg(sortedActual.join(QStringLiteral(",")), sortedExpected.join(QStringLiteral(",")))));

    // 末次转一次事件循环：sweep 刚把全表面板删完 ⇒ 这就是上一轮 env VFP_U20_PROBE 那条复现腿的默认版。
    qWarning().noquote() << "[U20-T16-S] sweep panels deleted, spinning 200ms";
    QTest::qWait(200);
    qWarning().noquote() << "[U20-T16-S] survived - no pending singleShot detonated";
}

// ── T17（U-21）：把「返回值 ⇔ 引用串真的落进了被写过的那个控件」立成闸 ──
// 上一轮（§3.25）量到的现状是：Int／Double／Point／Rect 四臂 inserted=1、hits=0、参数表不变——
// 操作员点「{} 插入参数引用」，界面按"已插入引用"给提示，实际一个字符都没落进去。
// 本轮修法把返回值改成与落点一致（src/VariablePanel.cpp 的 referenceLanded）。这道闸**不看**
// T15 那张期望表（那张表本轮也跟着改了，两张表同时绿才算数；那段就地更正用内容锚定位——在本文件
// 里搜「就地更正（2026-09-29，U-21 结案轮」，不写行号：行号会随该文件上方的注释增删而漂移），
// 它自己量的是一条不变量：
//     inserted == （该控件的文本载体确实变了） 且 （变完之后确实含有这串）
// 四腿：甲 九种 ParamType（产品自动面板真建出来的控件）；乙 合成正路径（证明回读没把真能用的
// 腿误杀成 false）；丙 前置态（面板里事先不许有该串，否则"含有"是脏读数）；
// 丁 机制臂（只读 QLineEdit 里**事先就有**该串 ⇒ 文本没变 ⇒ 必须 false，专打"只看 contains"
// 那种半截修法）。
namespace {

/// target 自己内部的文本载体快照：它自己的 QLineEdit 后代（含 QSpinBox 族内嵌的
/// qt_spinbox_lineedit）＋ 它自己若是 QTextEdit／QPlainTextEdit 时的整段文本。
/// target **之外**的一律不算——把整个面板扫一遍正是那种会被 丁 打红的写法。
QStringList t17Carriers(QWidget *target)
{
    QStringList out;
    if (!target) return out;
    if (auto *edit = qobject_cast<QLineEdit *>(target)) {
        out << edit->text();
        return out;
    }
    if (auto *text = qobject_cast<QTextEdit *>(target)) {
        out << text->toPlainText();
        return out;
    }
    if (auto *plain = qobject_cast<QPlainTextEdit *>(target)) {
        out << plain->toPlainText();
        return out;
    }
    const QList<QLineEdit *> kids = target->findChildren<QLineEdit *>();
    for (QLineEdit *e : kids) out << e->text();
    if (auto *box = qobject_cast<QComboBox *>(target))
        out << box->currentText();   // 非可编辑时这格永远不变，量出来是给读数用
    return out;
}

bool t17Holds(const QStringList &carriers, const QString &ref)
{
    for (const QString &c : carriers) {
        if (c.contains(ref)) return true;
    }
    return false;
}

} // namespace

void ParamPanelBindingTest::testReferenceInsertReturnsTrueOnlyWhenTheTextLanded()
{
    const QString marker = QStringLiteral("{7.t17}");
    QStringList readings;
    QStringList bad;

    // ── 甲：九种 ParamType，走产品自动面板建出来的真控件 ──
    const QList<U7Arm> arms = {ArmInt, ArmDouble, ArmBool, ArmString, ArmFilePath,
                               ArmMultiLine, ArmEnum, ArmPoint, ArmRect};
    QStringList landedArms;
    for (U7Arm arm : arms) {
        const QString tag = QString::fromLatin1(u7ArmTag(arm));
        U7TypeFixture node(arm);
        node.init();
        QWidget *panel = node.createParamPanel();
        if (!panel) { bad << QStringLiteral("%1:PANEL-NULL").arg(tag); continue; }
        const ParamSpec spec = node.paramSpecs().constFirst();
        QWidget *named = nullptr;
        for (const NamedControl &c : controlsTheRefresherLooksFor(spec)) {
            named = findChildByNameAndClass(panel, c.cls, c.name);
            if (named) break;
        }
        QWidget *field = named ? fieldOfWidget(named) : nullptr;
        if (!field) { bad << QStringLiteral("%1:NO-FIELD").arg(tag); delete panel; continue; }

        // 丙：前置态——本面板里任何文本载体都不许事先含有该串
        QStringList preCarriers = t17Carriers(field);
        const QList<QLineEdit *> panelEdits = panel->findChildren<QLineEdit *>();
        bool panelPreHolds = false;
        for (QLineEdit *e : panelEdits) {
            if (e->text().contains(marker)) panelPreHolds = true;
        }
        if (t17Holds(preCarriers, marker) || panelPreHolds) {
            bad << QStringLiteral("%1:PRE-MARKER-POLLUTED").arg(tag);
            delete panel;
            continue;
        }

        const QString valueBefore = node.getParam(spec.name).toString();
        const bool inserted = VariablePanel::insertReferenceInto(field, marker);
        const QStringList postCarriers = t17Carriers(field);
        const QString valueAfter = node.getParam(spec.name).toString();

        const bool changed = postCarriers != preCarriers;
        const bool holds = t17Holds(postCarriers, marker);
        const bool paramChanged = valueAfter != valueBefore;

        readings << QStringLiteral("arm=%1 field=%2 carriers=%3 inserted=%4 changed=%5 holds=%6 "
                                   "paramChanged=%7 paramAfter=[%8]")
                        .arg(tag)
                        .arg(QString::fromLatin1(field->metaObject()->className()))
                        .arg(preCarriers.size())
                        .arg(inserted ? 1 : 0)
                        .arg(changed ? 1 : 0)
                        .arg(holds ? 1 : 0)
                        .arg(paramChanged ? 1 : 0)
                        .arg(valueAfter);

        if (inserted != (changed && holds)) {
            bad << QStringLiteral("%1: inserted=%2 但 (changed=%3 && holds=%4)=%5")
                       .arg(tag).arg(inserted ? 1 : 0).arg(changed ? 1 : 0).arg(holds ? 1 : 0)
                       .arg((changed && holds) ? 1 : 0);
        }
        if (inserted) landedArms << tag;

        // 文本型参数那一格的成功必须连**参数表**一起落地，否则假成功只是换了个地方
        if (inserted && (arm == ArmString || arm == ArmFilePath || arm == ArmMultiLine)) {
            if (!paramChanged || !valueAfter.contains(marker)) {
                bad << QStringLiteral("%1: 控件落了但参数表没跟上（paramAfter=[%2]）")
                           .arg(tag).arg(valueAfter);
            }
        }
        delete panel;
    }

    // ── 乙：合成正路径——真能收引用的三类控件必须仍然是 true（回读不得误杀）──
    QStringList synthBad;
    {
        QLineEdit bare;
        bare.setText(QStringLiteral("abc"));
        bare.setCursorPosition(0);
        const bool okBare = VariablePanel::insertReferenceInto(&bare, marker);
        const bool landedBare = bare.text().contains(marker) && bare.text().contains(QStringLiteral("abc"));
        if (okBare != landedBare) synthBad << QStringLiteral("bareLineEdit ok=%1 landed=%2").arg(okBare).arg(landedBare);

        QTextEdit rich;
        const bool okRich = VariablePanel::insertReferenceInto(&rich, marker);
        if (okRich != rich.toPlainText().contains(marker)) {
            synthBad << QStringLiteral("textEdit ok=%1 holds=%2").arg(okRich)
                            .arg(rich.toPlainText().contains(marker) ? 1 : 0);
        }

        QPlainTextEdit plain;
        plain.setPlainText(QStringLiteral("line1"));
        const bool okPlain = VariablePanel::insertReferenceInto(&plain, marker);
        if (okPlain != plain.toPlainText().contains(marker)) {
            synthBad << QStringLiteral("plainTextEdit ok=%1 holds=%2").arg(okPlain)
                            .arg(plain.toPlainText().contains(marker) ? 1 : 0);
        }
        readings << QStringLiteral("synth bare=%1 rich=%2 plain=%3")
                        .arg(okBare ? 1 : 0).arg(okRich ? 1 : 0).arg(okPlain ? 1 : 0);
        // 这三条腿本来就应当是 true（它们是引用该落进去的地方）
        if (!okBare || !okRich || !okPlain) synthBad << QStringLiteral("positive-path-lost");
    }
    bad << synthBad;

    // ── 丁：机制臂——串**事先就在**、这次插入一个字符都没改进去 ⇒ 必须 false ──
    // 第一版这里用 setReadOnly(true)，实测**前提不成立**：只读只挡用户输入，不挡程序侧的
    // QLineEdit::insert（改前读数＝readonly inserted=1 changed=1 holds=1，红在臂自己不是红在产线）。
    // 换成 max-length 截断：文本已经等于该串、长度已到上限 ⇒ 这次 insert 是真正的空操作。
    {
        QLineEdit capped;
        capped.setText(marker);
        capped.setMaxLength(marker.length());
        const bool okCapped = VariablePanel::insertReferenceInto(&capped, marker);
        const bool changedCapped = capped.text() != marker;
        const bool holdsCapped = capped.text().contains(marker);
        readings << QStringLiteral("capped inserted=%1 changed=%2 holds=%3 text=[%4]")
                        .arg(okCapped ? 1 : 0).arg(changedCapped ? 1 : 0)
                        .arg(holdsCapped ? 1 : 0).arg(capped.text());
        if (okCapped) {
            bad << QStringLiteral("capped: 什么都没改进去（changed=0）而串本来就在（holds=1），"
                                  "却返回 true（＝只看 contains 的那半截修法）");
        }
        if (changedCapped || !holdsCapped) {
            bad << QStringLiteral("capped 臂的前置没造出来：changed=%1 holds=%2（期望 0／1）")
                       .arg(changedCapped ? 1 : 0).arg(holdsCapped ? 1 : 0);
        }
    }

    qWarning().noquote() << QStringLiteral("[U21-T17] arms=%1 landed=%2 bad=%3")
                                .arg(arms.size()).arg(landedArms.size()).arg(bad.size());
    for (const QString &line : readings) qWarning().noquote() << "  T17 " << line;
    for (const QString &line : bad) qWarning().noquote() << "  T17BAD " << line;

    QVERIFY2(landedArms == QStringList({QStringLiteral("String"), QStringLiteral("FilePath"),
                                         QStringLiteral("MultiLine")}),
             qPrintable(QStringLiteral("U21-LANDINGSET: 插得进去的 ParamType 从「String／FilePath／MultiLine」"
                                       "变成 %1 ⇒ 修法的作用域变了（明细见上方 [U21-T17]）")
                            .arg(landedArms.join(QStringLiteral(",")))));
    QVERIFY2(bad.isEmpty(),
             qPrintable(QStringLiteral("U21-INSERTHONESTY: %1 条读数违反「返回值 ⇔ 串真的落进被写过的控件」\n%2")
                            .arg(bad.size()).arg(bad.join(QStringLiteral("\n")))));
}

// ── 动态候选（设备名）契约：候选来自节点，不是静态枚举，也不是合法值白名单 ──
void ParamPanelBindingTest::testDynamicParamCandidatesDriveCompletion()
{
    class CandidateProbe final : public HalconNode
    {
    public:
        QStringList candidates;

        void init() override
        {
            HalconNode::init();
            registerParam(makeStringParam(QStringLiteral("device"), QString(),
                                          QStringLiteral("设备")));
        }

        QStringList paramCandidates(const QString &name) const override
        {
            return name == QStringLiteral("device") ? candidates : QStringList();
        }
    };

    CandidateProbe probe;
    probe.candidates = {QStringLiteral("alpha"), QStringLiteral("beta")};
    probe.init();
    QWidget *panel = probe.createParamPanel();
    QVERIFY(panel);
    auto *edit = panel->findChild<QLineEdit *>(QStringLiteral("device"));
    QVERIFY(edit);
    QVERIFY2(edit->completer(), "带动态候选的 String 参数必须挂补全器");
    auto *model = qobject_cast<QStringListModel *>(edit->completer()->model());
    QVERIFY(model);
    QCOMPARE(model->stringList(), probe.candidates);

    probe.candidates = {QStringLiteral("gamma")};
    probe.updateParamPanel(panel);
    QCOMPARE(model->stringList(), probe.candidates);

    // 候选为空/当前值不在候选内：参数值原样保留，只清补全表（空候选不是非法值）。
    probe.setParam(QStringLiteral("device"), QStringLiteral("manual-device"));
    probe.candidates.clear();
    probe.updateParamPanel(panel);
    QCOMPARE(edit->text(), QStringLiteral("manual-device"));
    QCOMPARE(model->stringList(), QStringList());

    const quint64 before = ThreadSafeParams::configurationRevision(probe.paramCore());
    probe.setParam(QStringLiteral("device"), QStringLiteral("manual-device"));
    QCOMPARE(ThreadSafeParams::configurationRevision(probe.paramCore()), before);
    probe.setParam(QStringLiteral("device"), QStringLiteral("other-device"));
    QCOMPARE(ThreadSafeParams::configurationRevision(probe.paramCore()), before + 1);

    delete panel;
}

// ── 真实收发节点：deviceName 进入配置契约，但候选仍由运行时设备列表提供 ──
void ParamPanelBindingTest::testDeviceBindingUsesDynamicCandidatesAndConfigRevision()
{
    SendDataNode send;
    send.init();
    QCOMPARE(send.paramCandidates(QStringLiteral("deviceName")),
             CommunicationManager::instance()->deviceNames());

    // 设备当前不在列表里也必须原样显示；旧下拉框刷新会把它换成第一个设备或空串。
    send.setParam(QStringLiteral("deviceName"), QStringLiteral("not-installed-device"));
    QWidget *sendPanel = send.createParamPanel();
    QVERIFY(sendPanel);
    auto *sendEdit = sendPanel->findChild<QLineEdit *>(QStringLiteral("deviceName"));
    QVERIFY2(sendEdit, "deviceName 必须由具名 QLineEdit 承载（String 契约）");
    QCOMPARE(sendEdit->text(), QStringLiteral("not-installed-device"));
    send.updateParamPanel(sendPanel);
    QCOMPARE(sendEdit->text(), QStringLiteral("not-installed-device"));

    const quint64 sendStart = ThreadSafeParams::configurationRevision(send.paramCore());
    send.setParam(QStringLiteral("deviceName"), QStringLiteral("not-installed-device"));
    QCOMPARE(ThreadSafeParams::configurationRevision(send.paramCore()), sendStart);
    send.setParam(QStringLiteral("deviceName"), QStringLiteral("plc-2"));
    QCOMPARE(ThreadSafeParams::configurationRevision(send.paramCore()), sendStart + 1);
    send.setParam(QStringLiteral("suffix"), QStringLiteral("\n"));
    QCOMPARE(ThreadSafeParams::configurationRevision(send.paramCore()), sendStart + 2);
    delete sendPanel;

    ReceiveDataNode receive;
    receive.init();
    QCOMPARE(receive.paramCandidates(QStringLiteral("deviceName")),
             CommunicationManager::instance()->deviceNames());
    receive.setParam(QStringLiteral("deviceName"), QStringLiteral("tcp-not-installed"));
    receive.setParam(QStringLiteral("filterPattern"), QStringLiteral("PFX"));
    QWidget *receivePanel = receive.createParamPanel();
    QVERIFY(receivePanel);
    auto *receiveEdit = receivePanel->findChild<QLineEdit *>(QStringLiteral("deviceName"));
    auto *filterEdit = receivePanel->findChild<QLineEdit *>(QStringLiteral("filterPattern"));
    QVERIFY(receiveEdit);
    QVERIFY(filterEdit);
    QCOMPARE(receiveEdit->text(), QStringLiteral("tcp-not-installed"));
    QCOMPARE(filterEdit->text(), QStringLiteral("PFX"));
    receive.updateParamPanel(receivePanel);
    QCOMPARE(receiveEdit->text(), QStringLiteral("tcp-not-installed"));
    QCOMPARE(filterEdit->text(), QStringLiteral("PFX"));

    const quint64 receiveStart = ThreadSafeParams::configurationRevision(receive.paramCore());
    receive.setParam(QStringLiteral("filterPattern"), QStringLiteral("PFX"));
    QCOMPARE(ThreadSafeParams::configurationRevision(receive.paramCore()), receiveStart);
    receive.setParam(QStringLiteral("filterPattern"), QStringLiteral("PFX2"));
    QCOMPARE(ThreadSafeParams::configurationRevision(receive.paramCore()), receiveStart + 1);
    // 运行期报文快照不是配置：写回不得推进配置版本。
    receive.setParam(QStringLiteral("lastData"), QStringLiteral("runtime-only"));
    QCOMPARE(ThreadSafeParams::configurationRevision(receive.paramCore()), receiveStart + 1);
    delete receivePanel;
}

QTEST_MAIN(ParamPanelBindingTest)

// 源文件内定义 Q_OBJECT 类时，AUTOMOC 要求显式包含生成的 moc
#include "param_panel_binding_test.moc"
