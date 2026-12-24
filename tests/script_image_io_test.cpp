// 脚本节点的图像 I/O 契约（2026-10-27 补齐）：脚本以独立进程运行，输入图经
// --vfp-image-in=… 传入，产出图写到 --vfp-image-out=…。这两条腿证明契约真通：
//   ① 脚本把输入图原样回传 → 输出图与输入图逐像素一致（不依赖任何第三方库，只用 shutil）；
//   ② 脚本不写输出文件 → 输出图=输入图（与旧版透传行为一致）。
#include "ScriptNode.h"
#include "DataObject.h"
#include "ScriptSecurityPolicy.h"
#include "OpencvUtil.h"

#include <opencv2/imgproc.hpp>
#include <QtTest/QtTest>
#include <vector>

class ScriptImageIoTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void scriptCanReturnAnImage();
    void noOutputFileFallsBackToPassthrough();
};

namespace {

ImageFrame patternImage(int w = 16, int h = 12)
{
    cv::Mat mat(h, w, CV_8UC1);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            mat.at<uchar>(y, x) = uchar((x * 7 + y * 11) % 251);
    return ImageFrame(mat);
}

} // namespace

void ScriptImageIoTest::initTestCase()
{
    // 自测里不弹确认框（与 --selftest-nodes 同口径）
    ScriptSecurityPolicy::instance().setRequireConfirmation(false);
    // 本套件验证脚本节点的图像 I/O 契约，需要脚本真的跑起来；测试进程可能以管理员身份运行
    // （CI/开发机常见），显式关闭"提权拒绝执行"这一策略项，避免测到策略而不是 I/O 契约。
    ScriptSecurityPolicy::instance().setBlockWhenElevated(false);
}

void ScriptImageIoTest::scriptCanReturnAnImage()
{
    const QString interp = ScriptSecurityPolicy::instance().interpreterPath(QStringLiteral("Python"));
    QVERIFY2(!interp.isEmpty(), "未解析到 Python 解释器：脚本节点本身也无法执行");

    ScriptNode node;
    node.init();
    node.setParam(QStringLiteral("language"), QStringLiteral("Python"));
    node.setParam(QStringLiteral("scriptContent"), QStringLiteral(
        "import shutil, sys\n"
        "inp = out = None\n"
        "for a in sys.argv[1:]:\n"
        "    if not a.startswith('--vfp-image-'): continue\n"
        "    k, _, v = a.partition('=')\n"
        "    if k == '--vfp-image-in': inp = v\n"
        "    if k == '--vfp-image-out': out = v\n"
        "assert inp and out, 'missing vfp image args'\n"
        "shutil.copyfile(inp, out)\n"
        "print('echo-back')\n"));
    node.setInputImage(patternImage());
    node.run(false);

    QVERIFY2(node.getParam(QStringLiteral("moduleStatus")).toBool(),
             qPrintable(node.getParam(QStringLiteral("lastOutput")).toString()));
    QVERIFY(node.getParam(QStringLiteral("lastOutput")).toString().contains(QStringLiteral("echo-back")));

    ImageFrame out(node.getOutputImage());
    QVERIFY2(out.IsInitialized(), "脚本回传的图没有成为输出图");
    cv::Mat a = OpencvUtil::imageToMat(patternImage());
    cv::Mat b = OpencvUtil::imageToMat(out);
    QCOMPARE(b.rows, a.rows);
    QCOMPARE(b.cols, a.cols);
    QVERIFY2(cv::countNonZero(a != b) == 0, "回传图与输入图不一致");
}

void ScriptImageIoTest::noOutputFileFallsBackToPassthrough()
{
    ScriptNode node;
    node.init();
    node.setParam(QStringLiteral("language"), QStringLiteral("Python"));
    node.setParam(QStringLiteral("scriptContent"),
                  QStringLiteral("import sys\nprint('no image', len(sys.argv))\n"));
    node.setInputImage(patternImage());
    node.run(false);

    QVERIFY(node.getParam(QStringLiteral("moduleStatus")).toBool());
    cv::Mat a = OpencvUtil::imageToMat(patternImage());
    cv::Mat b = OpencvUtil::imageToMat(ImageFrame(node.getOutputImage()));
    QCOMPARE(b.rows, a.rows);
    QCOMPARE(b.cols, a.cols);
    QVERIFY2(cv::countNonZero(a != b) == 0, "未产出图时应透传输入图");
}

QTEST_MAIN(ScriptImageIoTest)
#include "script_image_io_test.moc"
