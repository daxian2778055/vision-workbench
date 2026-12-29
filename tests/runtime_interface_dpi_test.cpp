// OP-064：运行界面多分辨率/DPI 缩放契约（画布等比缩放、固定栏 1:1、最小尺寸夹持、内层 Tab 让位、高 DPI 逻辑坐标不变）。
#include <QtTest>
#include <QApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScreen>
#include <QTextStream>

#include "RuntimeInterface.h"
#include "RuntimeInterfaceView.h"

namespace {

constexpr int kDesignW = 1200;
constexpr int kDesignH = 760;
constexpr int kTopBar = 60;
constexpr int kLeftBar = 100;

RuntimeInterface makeLayout(int designW, int designH, int topBar, int leftBar,
                            int bottomBar = 0, int rightBar = 0,
                            const QStringList &innerTabs = QStringList(), int innerTabH = 0)
{
    RuntimeInterface layout;
    layout.ensurePage();
    layout.canvas.width = designW;
    layout.canvas.height = designH;
    RuntimeInterfacePage *pg = layout.page(0);
    pg->topBarHeight = topBar;
    pg->leftBarWidth = leftBar;
    pg->bottomBarHeight = bottomBar;
    pg->rightBarWidth = rightBar;
    pg->innerTabNames = innerTabs;
    pg->innerTabHeight = innerTabH;

    RuntimeControl canvasCtrl;
    canvasCtrl.type = RuntimeControlType::TextLabel;
    canvasCtrl.title = QStringLiteral("画布控件");
    canvasCtrl.zone = RuntimeZone::Canvas;
    canvasCtrl.geometry = QRect(100, 100, 200, 100);
    pg->controls.append(canvasCtrl);

    RuntimeControl top;
    top.type = RuntimeControlType::Button;
    top.title = QStringLiteral("顶栏");
    top.zone = RuntimeZone::TopBar;
    top.geometry = QRect(10, 10, 80, 40);
    pg->controls.append(top);

    RuntimeControl left;
    left.type = RuntimeControlType::Button;
    left.title = QStringLiteral("左栏");
    left.zone = RuntimeZone::LeftBar;
    left.geometry = QRect(5, 5, 60, 30);
    pg->controls.append(left);

    RuntimeControl bottom;
    bottom.type = RuntimeControlType::Button;
    bottom.title = QStringLiteral("底栏");
    bottom.zone = RuntimeZone::BottomBar;
    bottom.geometry = QRect(12, 6, 70, 28);
    pg->controls.append(bottom);

    RuntimeControl right;
    right.type = RuntimeControlType::Button;
    right.title = QStringLiteral("右栏");
    right.zone = RuntimeZone::RightBar;
    right.geometry = QRect(8, 14, 64, 32);
    pg->controls.append(right);

    return layout;
}

// 与 RuntimeInterfaceView::controlGeometry 同一契约的独立算式：画布区扣掉四向固定栏与内层标签条后等比缩放，
// 宽高下限 40×24；固定栏 1:1 相对该栏左上角摆放。
QRect expectedCanvasGeometry(const QSize &viewSize, const QSize &designSize,
                             int topBar, int leftBar, int bottomBar, int rightBar,
                             const QRect &g, int innerTabH = 0)
{
    const int canvasW = qMax(1, viewSize.width() - leftBar - rightBar);
    const int canvasH = qMax(1, viewSize.height() - topBar - bottomBar);
    const int designW = qMax(1, designSize.width() - leftBar - rightBar);
    const int designH = qMax(1, designSize.height() - topBar - bottomBar - innerTabH);
    const int contentH = qMax(1, canvasH - innerTabH);
    const double sx = double(canvasW) / designW;
    const double sy = double(contentH) / designH;
    return QRect(leftBar + qRound(g.x() * sx), topBar + innerTabH + qRound(g.y() * sy),
                 qMax(40, qRound(g.width() * sx)), qMax(24, qRound(g.height() * sy)));
}

int runDpiProbe()
{
    const RuntimeInterface layout = makeLayout(kDesignW, kDesignH, kTopBar, kLeftBar);
    RuntimeInterfaceView view;
    view.resize(1920, 1080);
    view.setInterface(layout);
    const QRect g = view.controlGeometry(layout.pages[0].controls[0]);
    QTextStream out(stdout);
    out << "SCREEN_DPR=" << QString::number(QGuiApplication::primaryScreen()->devicePixelRatio(), 'f', 3) << "\n";
    out << "WIDGET_DPR=" << QString::number(view.devicePixelRatioF(), 'f', 3) << "\n";
    out << "GEOM=" << g.x() << "," << g.y() << "," << g.width() << "," << g.height() << "\n";
    return 0;
}

} // namespace

class RuntimeInterfaceDpiTest : public QObject
{
    Q_OBJECT

private slots:
    void canvasScalesAcrossResolutions();
    void fixedBarsStayUnscaledAcrossResolutions();
    void tinyViewClampsMinimumSize();
    void designCanvasDrivesScale();
    void innerTabShrinksCanvasArea();
    void highDpiScaleFactorKeepsLogicalGeometry();
};

void RuntimeInterfaceDpiTest::canvasScalesAcrossResolutions()
{
    const RuntimeInterface layout = makeLayout(kDesignW, kDesignH, kTopBar, kLeftBar);
    const RuntimeControl ctrl = layout.pages[0].controls[0];
    const QList<QSize> resolutions = {
        QSize(1280, 720), QSize(1366, 768), QSize(1600, 900),
        QSize(1920, 1080), QSize(2560, 1440), QSize(3840, 2160),
    };
    int prevW = 0;
    int prevH = 0;
    for (const QSize &res : resolutions) {
        RuntimeInterfaceView view;
        view.resize(res);
        view.setInterface(layout);
        const QRect g = view.controlGeometry(ctrl);
        const QRect exp = expectedCanvasGeometry(res, QSize(kDesignW, kDesignH),
                                                 kTopBar, kLeftBar, 0, 0, ctrl.geometry);
        QVERIFY2(g == exp,
                 qPrintable(QStringLiteral("%1×%2 实得 (%3,%4 %5×%6) 期望 (%7,%8 %9×%10)")
                                .arg(res.width()).arg(res.height())
                                .arg(g.x()).arg(g.y()).arg(g.width()).arg(g.height())
                                .arg(exp.x()).arg(exp.y()).arg(exp.width()).arg(exp.height())));
        // 设计几何在画布范围内 → 缩放后必须仍落在画布区内，不越出视图
        QVERIFY2(g.left() >= kLeftBar && g.top() >= kTopBar,
                 qPrintable(QStringLiteral("%1×%2 越出画布区左上角").arg(res.width()).arg(res.height())));
        QVERIFY2(g.right() < res.width() && g.bottom() < res.height(),
                 qPrintable(QStringLiteral("%1×%2 越出视图右下角").arg(res.width()).arg(res.height())));
        // 分辨率越大控件不缩小（单调不减）
        QVERIFY2(g.width() >= prevW && g.height() >= prevH,
                 qPrintable(QStringLiteral("%1×%2 控件比低分辨率更小").arg(res.width()).arg(res.height())));
        prevW = g.width();
        prevH = g.height();
    }
    QVERIFY2(prevW > 200 && prevH > 100, "4K 下画布控件应明显大于设计尺寸");
}

void RuntimeInterfaceDpiTest::fixedBarsStayUnscaledAcrossResolutions()
{
    const int botBar = 40;
    const int rightBar = 80;
    const RuntimeInterface layout = makeLayout(kDesignW, kDesignH, kTopBar, kLeftBar,
                                               botBar, rightBar);
    const QList<QSize> resolutions = {QSize(1280, 720), QSize(1920, 1080), QSize(3840, 2160)};
    for (const QSize &res : resolutions) {
        RuntimeInterfaceView view;
        view.resize(res);
        view.setInterface(layout);
        const QRect top = view.controlGeometry(layout.pages[0].controls[1]);
        const QRect left = view.controlGeometry(layout.pages[0].controls[2]);
        const QRect bottom = view.controlGeometry(layout.pages[0].controls[3]);
        const QRect right = view.controlGeometry(layout.pages[0].controls[4]);
        QCOMPARE(top, QRect(10, 10, 80, 40));
        QCOMPARE(left, QRect(5, kTopBar + 5, 60, 30));
        QCOMPARE(bottom, QRect(12, res.height() - botBar + 6, 70, 28));
        QCOMPARE(right, QRect(res.width() - rightBar + 8, kTopBar + 14, 64, 32));
    }
}

void RuntimeInterfaceDpiTest::tinyViewClampsMinimumSize()
{
    const RuntimeInterface layout = makeLayout(kDesignW, kDesignH, kTopBar, kLeftBar);
    const RuntimeControl ctrl = layout.pages[0].controls[0];
    RuntimeInterfaceView view;
    view.resize(200, 150);
    view.setInterface(layout);
    const QRect small = view.controlGeometry(ctrl);
    QVERIFY2(small.width() >= 40, qPrintable(QString::number(small.width())));
    QVERIFY2(small.height() >= 24, qPrintable(QString::number(small.height())));
    // 极端 1×1 视图：不得出现负尺寸或除零
    view.resize(1, 1);
    const QRect tiny = view.controlGeometry(ctrl);
    QVERIFY2(tiny.width() >= 40 && tiny.height() >= 24,
             qPrintable(QStringLiteral("%1×%2").arg(tiny.width()).arg(tiny.height())));
}

void RuntimeInterfaceDpiTest::designCanvasDrivesScale()
{
    // 设计画布 2400×1520 放进 1200×760 视图：画布区约缩到一半（固定栏不参与缩放）
    const RuntimeInterface big = makeLayout(2400, 1520, kTopBar, kLeftBar);
    RuntimeInterfaceView view;
    view.resize(1200, 760);
    view.setInterface(big);
    const QRect gBig = view.controlGeometry(big.pages[0].controls[0]);
    QCOMPARE(gBig, expectedCanvasGeometry(QSize(1200, 760), QSize(2400, 1520),
                                          kTopBar, kLeftBar, 0, 0, QRect(100, 100, 200, 100)));
    QVERIFY2(gBig.width() < 200, "设计画布大于视图时画布控件应缩小");

    // 设计画布 600×380 放进 1200×760 视图：画布区放大（控件超过设计尺寸）
    const RuntimeInterface small = makeLayout(600, 380, kTopBar, kLeftBar);
    view.setInterface(small);
    const QRect gSmall = view.controlGeometry(small.pages[0].controls[0]);
    QCOMPARE(gSmall, expectedCanvasGeometry(QSize(1200, 760), QSize(600, 380),
                                            kTopBar, kLeftBar, 0, 0, QRect(100, 100, 200, 100)));
    QVERIFY2(gSmall.width() > 200, "设计画布小于视图时画布控件应放大");
}

void RuntimeInterfaceDpiTest::innerTabShrinksCanvasArea()
{
    const RuntimeInterface layout = makeLayout(800, 600, kTopBar, kLeftBar, 0, 0,
                                               QStringList{QStringLiteral("页签一"), QStringLiteral("页签二")}, 40);
    RuntimeInterfaceView view;
    view.resize(800, 600);
    view.setInterface(layout);
    const QRect g = view.controlGeometry(layout.pages[0].controls[0]);
    // 1:1 时 y = 顶栏 60 + 标签条 40 + 画布内偏移 100
    QCOMPARE(g, QRect(200, 200, 200, 100));
    QCOMPARE(g, expectedCanvasGeometry(QSize(800, 600), QSize(800, 600),
                                       kTopBar, kLeftBar, 0, 0, QRect(100, 100, 200, 100), 40));
}

void RuntimeInterfaceDpiTest::highDpiScaleFactorKeepsLogicalGeometry()
{
    const RuntimeInterface layout = makeLayout(kDesignW, kDesignH, kTopBar, kLeftBar);
    RuntimeInterfaceView view;
    view.resize(1920, 1080);
    view.setInterface(layout);
    const QRect baseline = view.controlGeometry(layout.pages[0].controls[0]);

    for (double factor : {1.5, 2.0}) {
        QProcess proc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("QT_SCALE_FACTOR"), QString::number(factor));
        proc.setProcessEnvironment(env);
        proc.start(QCoreApplication::applicationFilePath(), QStringList{QStringLiteral("--dpi-probe")});
        QVERIFY2(proc.waitForFinished(30000), qPrintable(proc.errorString()));
        const QString out = QString::fromUtf8(proc.readAllStandardOutput());
        QVERIFY2(proc.exitCode() == 0,
                 qPrintable(QStringLiteral("DPI 探针退出码 %1：%2").arg(proc.exitCode()).arg(out)));
        double screenDpr = 0.0;
        QRect geom;
        for (const QString &line : out.split(QLatin1Char('\n'))) {
            if (line.startsWith(QStringLiteral("SCREEN_DPR=")))
                screenDpr = line.mid(11).trimmed().toDouble();
            else if (line.startsWith(QStringLiteral("GEOM="))) {
                const QStringList parts = line.mid(5).trimmed().split(QLatin1Char(','));
                if (parts.size() == 4)
                    geom = QRect(parts[0].toInt(), parts[1].toInt(), parts[2].toInt(), parts[3].toInt());
            }
        }
        QVERIFY2(qAbs(screenDpr - factor) < 0.01,
                 qPrintable(QStringLiteral("QT_SCALE_FACTOR=%1 时屏幕 DPR 实得 %2（输出：%3）")
                                .arg(factor).arg(screenDpr).arg(out)));
        QVERIFY2(geom.isValid(), qPrintable(QStringLiteral("探针未输出 GEOM：%1").arg(out)));
        // 高 DPI 下控件几何按逻辑像素计算，与 100% 缩放时逐像素一致（物理像素由 Qt 放大）
        QCOMPARE(geom, baseline);
    }
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--dpi-probe")))
        return runDpiProbe();
    RuntimeInterfaceDpiTest tc;
    return QTest::qExec(&tc, argc, argv);
}
#include "runtime_interface_dpi_test.moc"
