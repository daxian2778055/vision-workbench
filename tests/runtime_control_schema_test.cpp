// OP-063：运行界面控件 schema 复核（枚举/名称/JSON 往返、设计器控件库覆盖与添加、运行视图逐类型建控件）。
#include <QtTest>
#include <QListWidget>
#include <QPushButton>

#include "RuntimeInterface.h"
#include "RuntimeInterfaceDesigner.h"
#include "RuntimeInterfaceView.h"

namespace {

constexpr int kLastControlType = int(RuntimeControlType::StatsBoard);

RuntimeInterface singleControlLayout(RuntimeControlType type)
{
    RuntimeInterface layout;
    RuntimeControl ctrl;
    ctrl.type = type;
    ctrl.title = QStringLiteral("控件");
    ctrl.geometry = QRect(20, 20, 320, 160);
    layout.pages[0].controls.append(ctrl);
    return layout;
}

} // namespace

class RuntimeControlSchemaTest : public QObject
{
    Q_OBJECT

private slots:
    void everyControlTypeHasNameAndJsonRoundTrip();
    void designerPaletteCoversEveryControlType();
    void designerAddsEveryPaletteControl();
    void viewCreatesWidgetForEveryControlType();
};

void RuntimeControlSchemaTest::everyControlTypeHasNameAndJsonRoundTrip()
{
    for (int i = 0; i <= kLastControlType; ++i) {
        const auto type = RuntimeControlType(i);
        const QString name = runtimeControlTypeName(type);
        QVERIFY2(!name.isEmpty(), qPrintable(QString::number(i)));
        RuntimeControlType back = RuntimeControlType::TextLabel;
        QVERIFY2(runtimeControlTypeFromName(name, back), qPrintable(name));
        QCOMPARE(int(back), i);

        RuntimeInterface layout = singleControlLayout(type);
        const QJsonObject json = layout.toJson();
        RuntimeInterface parsed;
        QVERIFY2(parsed.fromJson(json), qPrintable(name));
        QCOMPARE(parsed.pages.size(), 1);
        QCOMPARE(parsed.pages[0].controls.size(), 1);
        QCOMPARE(int(parsed.pages[0].controls[0].type), i);
        QCOMPARE(parsed.pages[0].controls[0].title, QStringLiteral("控件"));
        QCOMPARE(parsed.pages[0].controls[0].geometry, QRect(20, 20, 320, 160));
    }
}

void RuntimeControlSchemaTest::designerPaletteCoversEveryControlType()
{
    const QStringList noNodes;
    RuntimeInterfaceDesigner designer(noNodes);
    auto *palette = designer.findChild<QListWidget *>(QStringLiteral("designerPalette"));
    QVERIFY2(palette, "找不到控件库列表 designerPalette");
    QSet<int> present;
    for (int i = 0; i < palette->count(); ++i) {
        const QVariant v = palette->item(i)->data(Qt::UserRole);
        if (v.isValid())
            present.insert(v.toInt());
    }
    for (int i = 0; i <= kLastControlType; ++i) {
        QVERIFY2(present.contains(i),
                 qPrintable(QStringLiteral("控件库缺少类型 %1（%2）")
                                .arg(i).arg(runtimeControlTypeName(RuntimeControlType(i)))));
    }
}

void RuntimeControlSchemaTest::designerAddsEveryPaletteControl()
{
    const QStringList noNodes;
    RuntimeInterfaceDesigner designer(noNodes);
    auto *palette = designer.findChild<QListWidget *>(QStringLiteral("designerPalette"));
    auto *addBtn = designer.findChild<QPushButton *>(QStringLiteral("designerAddControlBtn"));
    QVERIFY(palette && addBtn);

    for (int row = 0; row < palette->count(); ++row) {
        const QVariant v = palette->item(row)->data(Qt::UserRole);
        if (!v.isValid())
            continue;   // 组标题
        const auto type = RuntimeControlType(v.toInt());
        if (type == RuntimeControlType::TabPage)
            continue;   // Tab页是页级能力（弹窗输入标签名），不创建控件对象
        const int before = designer.resultInterface().pages[0].controls.size();
        palette->setCurrentRow(row);
        addBtn->click();
        const int after = designer.resultInterface().pages[0].controls.size();
        QVERIFY2(after == before + 1,
                 qPrintable(QStringLiteral("控件库条目 %1（%2）点击添加后未新增控件")
                                .arg(row).arg(runtimeControlTypeName(type))));
        QCOMPARE(int(designer.resultInterface().pages[0].controls.last().type), int(type));
    }
}

void RuntimeControlSchemaTest::viewCreatesWidgetForEveryControlType()
{
    for (int i = 0; i <= kLastControlType; ++i) {
        const auto type = RuntimeControlType(i);
        if (type == RuntimeControlType::TabPage)
            continue;   // Tab页是页级能力（页内二级分组），不创建控件对象
        RuntimeInterfaceView view;
        view.setInterface(singleControlLayout(type));
        // 页容器 + 控件本体：每种类型都必须真的建出控件（缺 case 会只剩页容器）
        const int widgets = view.findChildren<QWidget *>().size();
        QVERIFY2(widgets >= 2,
                 qPrintable(QStringLiteral("类型 %1（%2）未建出控件（子控件数 %3）")
                                .arg(i).arg(runtimeControlTypeName(type)).arg(widgets)));
    }
}

QTEST_MAIN(RuntimeControlSchemaTest)
#include "runtime_control_schema_test.moc"
