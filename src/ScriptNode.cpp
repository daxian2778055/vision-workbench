#include "ScriptNode.h"
#include "DataObject.h"
#include "AppLog.h"
#include "ScriptSecurityPolicy.h"
#include "SessionManager.h"
#include "OpencvUtil.h"
#include "PathSafety.h"
#include <QTemporaryDir>
#include <QFile>
#include <opencv2/imgcodecs.hpp>
#include "ImageFileIO.h"
#include "FlowExecutor.h"
#include <QWidget>
#include <QElapsedTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QCompleter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QProcess>
#include <QJsonObject>
#include <QJsonArray>
#include <QTemporaryFile>
#include <QTextStream>
#include <QSignalBlocker>
#include <QCheckBox>
#include <QMessageBox>

namespace {

// AG4d：脚本 stdout/stderr 主程序侧保留上限——子进程内存限制管不到父进程缓冲区，
// 高输出脚本必须持续排空并丢弃超额部分，否则主程序内存会被撑爆。
constexpr qint64 kMaxScriptOutputBytes = 8 * 1024 * 1024;

void appendCappedOutput(QByteArray &dst, const QByteArray &chunk)
{
    const qint64 room = kMaxScriptOutputBytes - dst.size();
    if (room > 0)
        dst.append(chunk.left(static_cast<int>(qMin<qint64>(room, chunk.size()))));
}

/// OP-083：脚本沙箱开关、沙箱强度与解释器路径是全局安全边界（持久化到 QSettings，
/// 不属于单个方案），不能靠参数面板绕过写闸或非可编辑角色。返回空串表示允许编辑。
QString scriptPolicyRefusal()
{
    SessionManager *sm = SessionManager::instance();
    const QString gate = sm->writeGateRefusal();
    if (!gate.isEmpty())
        return gate;
    if (sm->isLoggedIn() && !sm->canEditScheme())
        return QStringLiteral("脚本安全策略属于全局配置，当前角色无编辑权限");
    return QString();
}

/// 语言输入提供 Python/Lua 候选，但旧工程可能含未知值、空值。
/// 未知值必须原样显示并由执行期明确拒绝，不能因候选匹配失败而静默改成 Python。
void setLanguageEditValue(QLineEdit *edit, const QString &language)
{
    if (!edit)
        return;
    const QSignalBlocker blocker(edit);
    edit->setText(language);
}

} // namespace

ScriptNode::ScriptNode(QObject *parent)
    : HalconNode(parent)
{
    m_type = OUTPUT;
}

void ScriptNode::init()
{
    HalconNode::init();
    m_params[QStringLiteral("language")] = QStringLiteral("Python");
    // 图像走文件契约：输入图路径在 --vfp-image-in=…，要产出图就写到 --vfp-image-out=…
    // （2026-10-27 补齐：旧模板注释声称"输入变量 inputImage"，实际并未注入图像，纯属误导）
    m_params[QStringLiteral("scriptContent")] = QStringLiteral(
        "# 脚本以独立进程运行（沙箱/超时/审计）。\n"
        "#  - 参数: 你配置的 scriptArgs，以及两个保留参数:\n"
        "#        --vfp-image-in=<输入图 PNG>   --vfp-image-out=<输出图 PNG>\n"
        "#  - 结果: 标准输出进入 lastOutput；写出图像即可产出节点输出图\n"
        "#    （没写文件则输出图=输入图，行为与旧版一致）\n"
        "import shutil, sys\n"
        "inp = out = None\n"
        "for a in sys.argv[1:]:\n"
        "    if not a.startswith('--vfp-image-'):\n"
        "        continue\n"
        "    k, _, v = a.partition('=')\n"
        "    if k == '--vfp-image-in': inp = v\n"
        "    if k == '--vfp-image-out': out = v\n"
        "if inp and out:\n"
        "    shutil.copyfile(inp, out)   # 例: 原样回传；换成你的图像处理\n"
        "print('done')\n"
    );
    m_params[QStringLiteral("scriptArgs")] = QStringList();
    m_params[QStringLiteral("lastOutput")] = QString();

    // language 不登记为 Enum：旧工程可能含未知/已停用语言，枚举归一化若回退
    // Python 会改变实际执行语义。String 只描述配置和推进版本，执行期仍由
    // ScriptSecurityPolicy 与 Python/Lua 分派明确拒绝未知语言。
    registerParam(makeStringParam(QStringLiteral("language"), QStringLiteral("Python"),
                                  QStringLiteral("脚本语言")));
    ParamSpec contentSpec;
    contentSpec.name = QStringLiteral("scriptContent");
    contentSpec.type = ParamType::MultiLine;
    contentSpec.defaultValue = getParam(QStringLiteral("scriptContent")).toString();
    contentSpec.label = QStringLiteral("脚本内容");
    registerParam(contentSpec);
    setParamTooltip(QStringLiteral("language"),
                    QStringLiteral("脚本语言（Python 或 Lua），未知语言在执行前被安全策略拒绝"));
    setParamTooltip(QStringLiteral("scriptContent"),
                    QStringLiteral("脚本正文；以独立进程运行，受沙箱、超时与审计策略约束"));
}

void ScriptNode::run(bool /*autoSwitch*/)
{
    m_params[QStringLiteral("lastOutput")] = QString();
    m_params.remove(QStringLiteral("lastError"));
    setParamDirect(QStringLiteral("moduleStatus"), false);
    // 直接 run() 不走基类清场：先清掉上一轮输出端口，失败轮不得残留旧图。
    clearAllOutputData();
    m_lastRunFailed = false;

    QString script = m_params.value(QStringLiteral("scriptContent")).toString();
    if (script.isEmpty()) {
        m_params[QStringLiteral("lastOutput")] = QStringLiteral("\u811A\u672C\u5185\u5BB9\u4E3A\u7A7A");
        m_lastRunFailed = true;
        m_outputImage = m_inputImage;
        return;
    }

    QStringList args = m_params.value(QStringLiteral("scriptArgs")).toStringList();
    QString lang = m_params.value(QStringLiteral("language")).toString();

    // 图像 I/O 契约（2026-10-27）：把输入图导出成 PNG，路径以保留参数传给脚本；脚本把结果
    // 图写到输出路径，节点读回作为输出图。沙箱语义不变——脚本仍然只是读写两个文件。
    QTemporaryDir imageIoDir;
    QString imageInPath, imageOutPath;
    if (m_inputImage.IsInitialized() && imageIoDir.isValid()) {
        const cv::Mat inMat = OpencvUtil::imageToMatView(m_inputImage);
        if (!inMat.empty()) {
            imageInPath = imageIoDir.path() + QStringLiteral("/vfp_input.png");
            imageOutPath = imageIoDir.path() + QStringLiteral("/vfp_output.png");
            if (ImageFileIO::write(imageInPath, inMat)) {
                // 预创建输出文件（受限令牌未必能建新文件），并把两个交换文件的 DACL 放开：
                // 受限令牌要求 DACL 覆盖受限 SID，否则脚本一写就 Permission denied（实测）。
                QFile preset(imageOutPath);
                if (!preset.open(QIODevice::WriteOnly)) {
                    // 预创建失败必须留因（2026-10-27 P3-7）：否则脚本写不进来、节点静默透传输入图
                    // 判红（2026-10-28 复核 P3）：只写 lastError 时节点可能仍绿，原因键也不会推面板；
                    // 既然脚本拿不到输出文件，"能产出图像"这个承诺就不成立——按失败处理。
                    m_params[QStringLiteral("lastError")] =
                        QStringLiteral("图像交换文件创建失败（脚本将无法产出图像）：%1")
                            .arg(preset.errorString());
                    setParamDirect(QStringLiteral("moduleStatus"), false);
                    m_outputImage = m_inputImage;
                    if (m_outputImage.IsInitialized()) {
                        auto outObj = QSharedPointer<DataObject>::create();
                        outObj->setImage(m_outputImage);
                        setOutputData(0, outObj);
                    }
                    return;
                }
                preset.close();
                makeWorldWritable(imageInPath);
                makeWorldWritable(imageOutPath);
                args << QStringLiteral("--vfp-image-in=") + imageInPath;
                args << QStringLiteral("--vfp-image-out=") + imageOutPath;
            } else {
                imageInPath.clear();
                imageOutPath.clear();
            }
        }
    }

    {
        ScriptSecurityPolicy &policy = ScriptSecurityPolicy::instance();
        QString denyReason;
        if (!policy.evaluate(lang, script, denyReason)) {
            policy.audit(lang, script, false, denyReason);
            m_params[QStringLiteral("lastOutput")] = denyReason;
            m_lastRunFailed = true;
            m_outputImage = m_inputImage;
            return;
        }
        // W2：审批失败原因必须如实上报/审计，不能把 GUI 卡死或决策超时都写成"用户取消"
        QString confirmReason;
        if (!policy.requestConfirmation(lang, script, &confirmReason)) {
            if (confirmReason.isEmpty())
                confirmReason = QStringLiteral("脚本审批未获批准");
            policy.audit(lang, script, false, confirmReason);
            m_params[QStringLiteral("lastOutput")] = confirmReason;
            m_lastRunFailed = true;
            m_outputImage = m_inputImage;
            return;
        }
        policy.audit(lang, script, true, QString());
    }

    QString output;
    if (lang == QStringLiteral("Python")) {
        output = executePythonScript(script, args);
    } else if (lang == QStringLiteral("Lua")) {
        output = executeLuaScript(script, args);
    } else {
        output = QStringLiteral("\u4E0D\u652F\u6301\u7684\u811A\u672C\u8BED\u8A00: %1").arg(lang);
        m_lastRunFailed = true;
    }

    m_params[QStringLiteral("lastOutput")] = output;

    // 脚本产出了图就用产出图，否则保持旧行为：透传输入图
    bool produced = false;
    if (!imageOutPath.isEmpty()) {
        const cv::Mat outMat = ImageFileIO::read(imageOutPath, cv::IMREAD_UNCHANGED);
        if (!outMat.empty()) {
            ImageFrame out = OpencvUtil::matToImage(outMat);
            if (out.IsInitialized()) {
                m_outputImage = out;
                produced = true;
            }
        }
    }
    if (!produced)
        m_outputImage = m_inputImage;   // 未产出图：透传

    if (m_outputImage.IsInitialized()) {
        auto outObj = QSharedPointer<DataObject>::create();
        outObj->setImage(m_outputImage);
        setOutputData(0, outObj);
    }

    // 只有解释器正常执行完才算成功。此前 run() 从不置位 moduleStatus，
    // 导致本节点恒报失败，默认的“失败时停止”会把含脚本节点的流程误停（P1）
    setParamDirect(QStringLiteral("moduleStatus"), !m_lastRunFailed);
}

bool ScriptNode::waitCancellable(QProcess &process, int maxMs, QString &errOut)
{
    QElapsedTimer timer;
    timer.start();
    while (true) {
        const int remain = maxMs - timer.elapsed();
        const int chunk = remain > 0 ? qMin(remain, 200) : 100;
        if (process.waitForFinished(chunk))
            return true;
        if (timer.elapsed() >= maxMs) {
            process.kill();
            ScriptSecurityPolicy::instance().closeJob(&process);
            errOut = QStringLiteral("脚本执行超时");
            return false;
        }
        auto ctx = ownerContext();
        if (ctx && isHaltedExecutionState(ctx->state())) {
            process.kill();
            ScriptSecurityPolicy::instance().closeJob(&process);
            errOut = QStringLiteral("脚本执行被取消");
            return false;
        }
    }
}

QString ScriptNode::executePythonScript(const QString &script, const QStringList &args)
{
    QTemporaryFile tmpFile;
    if (!tmpFile.open()) {
        m_lastRunFailed = true;
        return QStringLiteral("\u65E0\u6CD5\u521B\u5EFA\u4E34\u65F6\u811A\u672C\u6587\u4EF6");
    }

    {
        // QTextStream 自带缓冲区：必须先 flush（或让流析构）再启动解释器，
        // 否则解释器读到的是空脚本文件（历史缺陷：脚本静默不执行）
        QTextStream out(&tmpFile);
        out << script;
        out.flush();
    }
    tmpFile.flush();

    auto &policy = ScriptSecurityPolicy::instance();

    // 解释器必须是可解析的**绝对路径**：解析不到直接 fail-closed。
    // （历史实现把裸名 "python" 交给启动接口——Windows 搜索序先看应用目录/当前目录，
    // 同目录放一个同名 exe 即可顶替解释器：确认过的可信脚本跑的是攻击者的程序。）
    const QString interpreter = policy.interpreterPath(QStringLiteral("Python"));
    if (interpreter.isEmpty()) {
        policy.audit(QStringLiteral("Python"), script, false,
                     QStringLiteral("解释器未解析到绝对路径（未配置全路径且 PATH 中找不到）"));
        m_lastRunFailed = true;
        return QStringLiteral("未找到 Python 解释器：请在「脚本安全」中配置 python.exe 全路径（已拒绝执行）");
    }

    // 沙箱开启：以「受限令牌」启动解释器（去特权）。Qt 6.11 起 QProcess 无法
    // 施加令牌，故走 CreateProcessAsUserW 路径；建立失败即拒绝执行（fail-closed）。
    if (policy.isSandboxEnabled()) {
        QStringList restrictedArgs = policy.interpreterFlags(QStringLiteral("Python"));
        restrictedArgs << tmpFile.fileName();
        restrictedArgs << args;
        QString stdOut;
        QString stdErr;
        QString runError;
        int exitCode = -1;
        const bool ok = policy.runWithRestrictedToken(
            interpreter, restrictedArgs, policy.maxExecutionMs(),
            [this]() {
                auto ctx = ownerContext();
                return ctx && isHaltedExecutionState(ctx->state());
            },
            stdOut, stdErr, runError, &exitCode);
        if (!ok) {
            m_lastRunFailed = true;
            return runError;
        }
        if (exitCode != 0) {
            m_lastRunFailed = true;
        }
        if (!stdErr.isEmpty()) {
            return QStringLiteral("STDERR: %1\nSTDOUT: %2").arg(stdErr.trimmed(), stdOut.trimmed());
        }
        return stdOut.trimmed();
    }

    // AH9f：缓冲必须先于 QProcess 构造——C++ 逆序析构，~QProcess 内部仍会排空管道，
    // 若缓冲先析构，readyRead 回调就会 append 到已释放的 QByteArray（kill 后的窗口）。
    QByteArray cappedOut;
    QByteArray cappedErr;
    QProcess process;
    // AG4d：边产出边排空并按上限保留，避免 Qt 内部缓冲无限增长
    QObject::connect(&process, &QProcess::readyReadStandardOutput,
                     [&]() { appendCappedOutput(cappedOut, process.readAllStandardOutput()); });
    QObject::connect(&process, &QProcess::readyReadStandardError,
                     [&]() { appendCappedOutput(cappedErr, process.readAllStandardError()); });
    QStringList processArgs;
    processArgs << policy.interpreterFlags(QStringLiteral("Python"));
    processArgs << tmpFile.fileName();
    processArgs << args;

    process.setProcessEnvironment(policy.buildEnvironment());
    policy.applyProcessSandbox(&process);
    process.start(interpreter, processArgs);
    if (!process.waitForStarted(5000)) {
        m_lastRunFailed = true;
        return QStringLiteral("Python 启动失败（解释器 %1 无法执行：检查权限/杀软拦截）").arg(interpreter);
    }

    // 注意：本路径只在沙箱**关闭**时到达——沙箱开启时上面已在受限令牌路径 return
    // （那条路径自身 fail-closed：令牌/Job 建立失败即拒绝执行）。历史上这里还留着
    // 一段 "isSandboxEnabled() && !attachJob → 拒绝执行"，因条件恒假而是**死代码**，
    // 却让审查者误以为 QProcess 路径也具备 fail-closed 语义。这里如实改为 best-effort：
    // 附加 Job 约束成功是加分项，失败仅记录（沙箱本就关闭，脚本以当前用户权限运行）。
    if (!policy.attachJob(&process)) {
        qWarning() << "Job Object 附加失败（沙箱关闭，best-effort）：脚本以当前用户权限运行";
    }

    QString waitErr;
    if (!waitCancellable(process, policy.maxExecutionMs(), waitErr)) {
        m_lastRunFailed = true;
        return waitErr;
    }
    policy.closeJob(&process);

    // 解释器非正常退出（语法错误/被终止等）视为执行失败
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        m_lastRunFailed = true;
    }

    QString stdOut = QString::fromLocal8Bit(cappedOut);
    QString stdErr = QString::fromLocal8Bit(cappedErr);

    if (!stdErr.isEmpty()) {
        return QStringLiteral("STDERR: %1\nSTDOUT: %2").arg(stdErr.trimmed(), stdOut.trimmed());
    }

    return stdOut.trimmed();
}

QString ScriptNode::executeLuaScript(const QString &script, const QStringList &args)
{
    QTemporaryFile tmpFile;
    if (!tmpFile.open()) {
        m_lastRunFailed = true;
        return QStringLiteral("\u65E0\u6CD5\u521B\u5EFA\u4E34\u65F6\u811A\u672C\u6587\u4EF6");
    }

    {
        // QTextStream 自带缓冲区：必须先 flush（或让流析构）再启动解释器，
        // 否则解释器读到的是空脚本文件（历史缺陷：脚本静默不执行）
        QTextStream out(&tmpFile);
        out << script;
        out.flush();
    }
    tmpFile.flush();

    auto &policy = ScriptSecurityPolicy::instance();

    // 解释器必须是可解析的**绝对路径**：解析不到直接 fail-closed（同 Python，见上方注释）
    const QString interpreter = policy.interpreterPath(QStringLiteral("Lua"));
    if (interpreter.isEmpty()) {
        policy.audit(QStringLiteral("Lua"), script, false,
                     QStringLiteral("解释器未解析到绝对路径（未配置全路径且 PATH 中找不到）"));
        m_lastRunFailed = true;
        return QStringLiteral("未找到 Lua 解释器：请在「脚本安全」中配置 lua.exe 全路径（已拒绝执行）");
    }

    // 沙箱开启：同 Python，以「受限令牌」启动 Lua 解释器；失败即拒绝执行（fail-closed）
    if (policy.isSandboxEnabled()) {
        QStringList restrictedArgs = policy.interpreterFlags(QStringLiteral("Lua"));
        restrictedArgs << tmpFile.fileName();
        restrictedArgs << args;
        QString stdOut;
        QString stdErr;
        QString runError;
        int exitCode = -1;
        const bool ok = policy.runWithRestrictedToken(
            interpreter, restrictedArgs, policy.maxExecutionMs(),
            [this]() {
                auto ctx = ownerContext();
                return ctx && isHaltedExecutionState(ctx->state());
            },
            stdOut, stdErr, runError, &exitCode);
        if (!ok) {
            m_lastRunFailed = true;
            return runError;
        }
        if (exitCode != 0) {
            m_lastRunFailed = true;
        }
        if (!stdErr.isEmpty()) {
            return QStringLiteral("STDERR: %1\nSTDOUT: %2").arg(stdErr.trimmed(), stdOut.trimmed());
        }
        return stdOut.trimmed();
    }

    // AH9f：缓冲必须先于 QProcess 构造——C++ 逆序析构，~QProcess 内部仍会排空管道，
    // 若缓冲先析构，readyRead 回调就会 append 到已释放的 QByteArray（kill 后的窗口）。
    QByteArray cappedOut;
    QByteArray cappedErr;
    QProcess process;
    // AG4d：边产出边排空并按上限保留，避免 Qt 内部缓冲无限增长
    QObject::connect(&process, &QProcess::readyReadStandardOutput,
                     [&]() { appendCappedOutput(cappedOut, process.readAllStandardOutput()); });
    QObject::connect(&process, &QProcess::readyReadStandardError,
                     [&]() { appendCappedOutput(cappedErr, process.readAllStandardError()); });
    QStringList processArgs;
    processArgs << tmpFile.fileName();
    processArgs << args;

    process.setProcessEnvironment(policy.buildEnvironment());
    policy.applyProcessSandbox(&process);
    process.start(interpreter, processArgs);
    if (!process.waitForStarted(5000)) {
        m_lastRunFailed = true;
        return QStringLiteral("Lua 启动失败（解释器 %1 无法执行：检查权限/杀软拦截）").arg(interpreter);
    }

    // 同 Python：本路径只在沙箱关闭时到达，Job 附加为 best-effort（详见上方注释）
    if (!policy.attachJob(&process)) {
        qWarning() << "Job Object 附加失败（沙箱关闭，best-effort）：脚本以当前用户权限运行";
    }

    QString waitErr;
    if (!waitCancellable(process, policy.maxExecutionMs(), waitErr)) {
        m_lastRunFailed = true;
        return waitErr;
    }
    policy.closeJob(&process);

    // 解释器非正常退出（语法错误/被终止等）视为执行失败
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        m_lastRunFailed = true;
    }

    QString stdOut = QString::fromLocal8Bit(cappedOut);
    QString stdErr = QString::fromLocal8Bit(cappedErr);

    if (!stdErr.isEmpty()) {
        return QStringLiteral("STDERR: %1\nSTDOUT: %2").arg(stdErr.trimmed(), stdOut.trimmed());
    }

    return stdOut.trimmed();
}

QWidget *ScriptNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->setSpacing(8);

    layout->addWidget(new QLabel(QStringLiteral("<b>\u811A\u672C\u6267\u884C</b>")));

    auto *warnLabel = new QLabel(QStringLiteral("⚠ 脚本以当前用户权限运行，存在任意代码执行风险，仅运行可信脚本。"));
    warnLabel->setWordWrap(true);
    warnLabel->setStyleSheet(QStringLiteral("QLabel { color: #b00020; font-size: 11px; }"));
    layout->addWidget(warnLabel);

    const QString initialPolicyRefusal = scriptPolicyRefusal();
    const bool policyEditable = initialPolicyRefusal.isEmpty();
    if (!policyEditable) {
        auto *lockLabel = new QLabel(initialPolicyRefusal);
        lockLabel->setWordWrap(true);
        lockLabel->setStyleSheet(QStringLiteral("QLabel { color: #b00020; font-size: 11px; }"));
        layout->addWidget(lockLabel);
    }

    auto *sandboxChk = new QCheckBox(QStringLiteral("进程隔离（Job Object 限制桌面/剪贴板/内存，父退出即终止脚本进程）"));
    sandboxChk->setToolTip(QStringLiteral("Windows 默认开启（受限令牌 / 低完整性 / Job Object 仅有 Windows 实现，"
                                          "非 Windows 平台默认关闭，否则脚本会因沙箱不可用被拒绝执行）。"
                                          "子进程以受限令牌启动（去除全部特权 + 低完整性 Low IL）：**无法写入用户目录**，"
                                          "临时文件只能写在本次执行专属的沙箱目录（执行结束即删除）；"
                                          "进程关入 Job Object 限制 UI/内存，父进程退出时整棵进程树被终止；"
                                          "同时保留解释器隔离（Python -I -E）与环境变量清理。"
                                          "未施加：管理员组 deny-only（实测任何子进程都会 0xC0000142，"
                                          "已定位为 Windows 自身 KERNELBASE 附加失败）。"
                                          "需要独立文件视图与网络隔离请改用下方「AppContainer 容器」。"));
    sandboxChk->setChecked(ScriptSecurityPolicy::instance().isSandboxEnabled());
    sandboxChk->setEnabled(policyEditable);
    connect(sandboxChk, &QCheckBox::toggled, this, [sandboxChk](bool on) {
        if (!scriptPolicyRefusal().isEmpty()) {
            const QSignalBlocker blocker(sandboxChk);
            sandboxChk->setChecked(ScriptSecurityPolicy::instance().isSandboxEnabled());
            return;
        }
        ScriptSecurityPolicy::instance().setSandboxEnabled(on);
    });
    layout->addWidget(sandboxChk);

    // 管理员身份运行时拒绝执行（默认开启）：提权进程执行任意脚本风险过高，需显式关闭才放行。
    auto *elevatedChk = new QCheckBox(QStringLiteral("管理员身份运行时拒绝执行脚本（推荐）"));
    elevatedChk->setToolTip(QStringLiteral("以管理员（提权）身份运行本程序时拒绝执行任意脚本；"
                                           "关闭后提权进程仍可执行脚本，仅建议在受控调试环境关闭。"));
    elevatedChk->setChecked(ScriptSecurityPolicy::instance().blockWhenElevated());
    elevatedChk->setEnabled(policyEditable);
    connect(elevatedChk, &QCheckBox::toggled, this, [elevatedChk](bool on) {
        if (!scriptPolicyRefusal().isEmpty()) {
            const QSignalBlocker blocker(elevatedChk);
            elevatedChk->setChecked(ScriptSecurityPolicy::instance().blockWhenElevated());
            return;
        }
        ScriptSecurityPolicy::instance().setBlockWhenElevated(on);
        ScriptSecurityPolicy::instance().save();
    });
    layout->addWidget(elevatedChk);

    // 沙箱强度：决定子进程以「受限令牌」还是「AppContainer 容器」启动。
    auto *modeCombo = new QComboBox();
    modeCombo->setObjectName(QStringLiteral("scriptSandboxMode"));
    modeCombo->addItem(QStringLiteral("去特权 + 低完整性（默认）"));
    modeCombo->addItem(QStringLiteral("AppContainer 容器（独立文件视图、无网络）"));
    modeCombo->setCurrentIndex(ScriptSecurityPolicy::instance().sandboxMode()
                                       == ScriptSecurityPolicy::SandboxMode::AppContainer
                                   ? 1
                                   : 0);
    modeCombo->setToolTip(QStringLiteral("AppContainer 模式下脚本进程运行在容器内："
                                         "只能访问显式授权的路径与自己的容器目录，**无网络能力**；"
                                         "写用户目录会被拒绝。首次使用需点下方按钮做一次性准备"
                                         "（创建容器配置 + 给解释器目录授权，需要管理员权限）。"
                                         "容器不可用时脚本会被**拒绝执行**（不会静默降级）。"));
    modeCombo->setEnabled(policyEditable);
    connect(modeCombo, &QComboBox::currentIndexChanged, this, [modeCombo](int index) {
        auto &policy = ScriptSecurityPolicy::instance();
        if (!scriptPolicyRefusal().isEmpty()) {
            const QSignalBlocker blocker(modeCombo);
            modeCombo->setCurrentIndex(policy.sandboxMode()
                                               == ScriptSecurityPolicy::SandboxMode::AppContainer
                                           ? 1
                                           : 0);
            return;
        }
        policy.setSandboxMode(index == 1 ? ScriptSecurityPolicy::SandboxMode::AppContainer
                                         : ScriptSecurityPolicy::SandboxMode::PrivilegeStripped);
        policy.save();
    });
    layout->addWidget(new QLabel(QStringLiteral("沙箱强度:")));
    layout->addWidget(modeCombo);

    // 一次性准备：创建 AppContainer 配置文件 + 给解释器目录授权（RX）。
    // 做成显式按钮而不是自动执行：这会改动机器状态（profile、解释器目录 ACL），
    // 必须由用户知情触发。
    auto *prepareBtn = new QPushButton(QStringLiteral("准备容器沙箱（一次性，需要管理员）"));
    prepareBtn->setToolTip(QStringLiteral("创建 AppContainer 配置文件，并为解释器所在目录追加「读取+执行」权限"
                                          "（只追加容器 SID 的条目，不改动其它权限）。"
                                          "解释器当前按 PATH 解析的命令名为 python。"));
    prepareBtn->setEnabled(policyEditable);
    connect(prepareBtn, &QPushButton::clicked, this, [prepareBtn]() {
        const QString refusal = scriptPolicyRefusal();
        if (!refusal.isEmpty()) {
            QMessageBox::warning(prepareBtn, QStringLiteral("准备容器沙箱被拒绝"), refusal);
            return;
        }
        auto &policy = ScriptSecurityPolicy::instance();
        Q_UNUSED(policy)
        QString error;
        if (!ScriptSecurityPolicy::ensureAppContainerProfile(&error)) {
            QMessageBox::warning(prepareBtn, QStringLiteral("准备容器沙箱失败"), error);
            return;
        }
        if (!ScriptSecurityPolicy::grantInterpreterAccess(policy.interpreterPath(QStringLiteral("Python")), &error)) {
            QMessageBox::warning(prepareBtn, QStringLiteral("准备容器沙箱失败"), error);
            return;
        }
        QMessageBox::information(
            prepareBtn, QStringLiteral("准备完成"),
            QStringLiteral("容器沙箱已就绪：\n  profile SID: %1\n  已为 python 所在目录授予读取+执行权限。\n\n"
                           "现在把「沙箱强度」切到 AppContainer 即可生效。\n\n"
                           "⚠ 注意：该授权会在解释器目录上留下容器 SID 条目，实测会使"
                           "「去特权 + 低完整性」模式下的解释器无法启动（0xC0000135）；"
                           "而只给文件授权又会让容器内解释器起不来（无法遍历目录）。"
                           "即两种强度在同一台机器上**互斥，需二选一**。"
                           "要切回「去特权 + 低完整性」，请先移除该授权：\n"
                           "  icacls \"<解释器目录>\" /reset")
                .arg(ScriptSecurityPolicy::appContainerSid()));
    });
    layout->addWidget(prepareBtn);

    // 解释器路径（全局设置，按语言）：现场多套 Python/venv（系统/虚拟环境/便携版）时显式指定，
    // 避免按 PATH 解析选错版本；留空 = 使用 PATH 中的 python（历史行为）。
    // 注意：容器授权的是"哪个解释器目录"，与这里启动的解释器必须同源——改完路径后
    // 建议重新点一次「准备容器沙箱」。
    auto *interpRow = new QHBoxLayout();
    auto *interpEdit = new QLineEdit();
    interpEdit->setObjectName(QStringLiteral("scriptInterpreterPath"));
    interpEdit->setPlaceholderText(QStringLiteral("留空 = 按 PATH 解析 python（解析不到将拒绝执行）"));
    interpEdit->setText(ScriptSecurityPolicy::instance().interpreterPath(QStringLiteral("Python")));
    interpEdit->setEnabled(policyEditable);
    interpEdit->setToolTip(QStringLiteral("解释器可执行文件全路径，例如 C:\\Python314\\python.exe。\n"
                                          "留空则按 PATH 解析 python。\n"
                                          "沙箱（含 AppContainer 授权）与启动都使用这里的值；\n"
                                          "改动后请重新点一次「准备容器沙箱」，让授权对象同步。"));
    interpRow->addWidget(interpEdit, 1);
    layout->addWidget(new QLabel(QStringLiteral("解释器路径:")));
    layout->addLayout(interpRow);
    connect(interpEdit, &QLineEdit::editingFinished, this, [interpEdit]() {
        auto &policy = ScriptSecurityPolicy::instance();
        if (!scriptPolicyRefusal().isEmpty()) {
            const QSignalBlocker blocker(interpEdit);
            interpEdit->setText(policy.interpreterPath(QStringLiteral("Python")));
            return;
        }
        policy.setInterpreterPath(QStringLiteral("Python"), interpEdit->text());
        policy.save();
    });

    // Language selection：String 参数的刷新器按契约查找 QLineEdit；
    // 候选只作为补全提示，未知语言仍必须原样保留（执行期由策略明确拒绝）。
    auto *langEdit = new QLineEdit();
    langEdit->setObjectName(QStringLiteral("language"));
    langEdit->setPlaceholderText(QStringLiteral("Python / Lua"));
    auto *langCompleter = new QCompleter(
        {QStringLiteral("Python"), QStringLiteral("Lua")}, langEdit);
    langCompleter->setCaseSensitivity(Qt::CaseInsensitive);
    langCompleter->setCompletionMode(QCompleter::PopupCompletion);
    langEdit->setCompleter(langCompleter);
    langEdit->setText(m_params.value(QStringLiteral("language")).toString());
    connect(langEdit, &QLineEdit::textChanged, this, [this](const QString &lang) {
        setParam(QStringLiteral("language"), lang);
    });
    layout->addWidget(new QLabel(QStringLiteral("\u8BED\u8A00:")));
    layout->addWidget(langEdit);

    // Script editor
    auto *scriptEdit = new QPlainTextEdit();
    scriptEdit->setObjectName(QStringLiteral("scriptContent"));
    scriptEdit->setPlaceholderText(QStringLiteral("\u8F93\u5165\u811A\u672C\u5185\u5BB9..."));
    scriptEdit->setPlainText(m_params.value(QStringLiteral("scriptContent")).toString());
    scriptEdit->setMinimumHeight(200);
    scriptEdit->setStyleSheet(
        "QPlainTextEdit { font-family: 'Consolas', 'Courier New', monospace; font-size: 12px; }"
    );
    connect(scriptEdit, &QPlainTextEdit::textChanged, this, [this, scriptEdit]() {
        setParam(QStringLiteral("scriptContent"), scriptEdit->toPlainText());
    });
    layout->addWidget(new QLabel(QStringLiteral("\u811A\u672C\u5185\u5BB9:")));
    layout->addWidget(scriptEdit);

    // Last output display
    auto *outputEdit = new QPlainTextEdit();
    outputEdit->setObjectName(QStringLiteral("scriptOutput"));
    outputEdit->setReadOnly(true);
    outputEdit->setMaximumHeight(80);
    outputEdit->setPlaceholderText(QStringLiteral("\u811A\u672C\u8F93\u51FA\u5C06\u663E\u793A\u5728\u8FD9\u91CC"));
    outputEdit->setPlainText(m_params.value(QStringLiteral("lastOutput")).toString());
    layout->addWidget(new QLabel(QStringLiteral("\u8F93\u51FA:")));
    layout->addWidget(outputEdit);

    layout->addStretch();
    return panel;
}

void ScriptNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;

    if (auto *w = panel->findChild<QLineEdit *>(QStringLiteral("language"))) {
        setLanguageEditValue(w, m_params.value(QStringLiteral("language")).toString());
    }
    if (auto *w = panel->findChild<QPlainTextEdit *>(QStringLiteral("scriptContent"))) {
        QSignalBlocker b(w);
        w->setPlainText(m_params.value(QStringLiteral("scriptContent")).toString());
    }
    if (auto *w = panel->findChild<QPlainTextEdit *>(QStringLiteral("scriptOutput"))) {
        QSignalBlocker b(w);
        w->setPlainText(m_params.value(QStringLiteral("lastOutput")).toString());
    }
}

QJsonObject ScriptNode::toJson() const
{
    QJsonObject json = HalconNode::toJson();
    json[QStringLiteral("language")] = m_params.value(QStringLiteral("language")).toString();
    json[QStringLiteral("scriptContent")] = m_params.value(QStringLiteral("scriptContent")).toString();
    QJsonArray args;
    for (const QString &arg : m_params.value(QStringLiteral("scriptArgs")).toStringList()) {
        args.append(arg);
    }
    json[QStringLiteral("scriptArgs")] = args;
    return json;
}

void ScriptNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // 新格式由 params 恢复 language/scriptContent/scriptArgs

    // 兼容更早的顶层键方案。旧实现无条件读取并在缺键时清空三个值；
    // 但只要存在 params 段，就必须以它为唯一来源，不能让同时写出的顶层
    // 兼容镜像覆盖 params 中的新值（与其它已迁移节点同一优先级）。
    if (json.contains(QStringLiteral("params")))
        return;

    setParam(QStringLiteral("language"), json[QStringLiteral("language")].toString());
    setParam(QStringLiteral("scriptContent"), json[QStringLiteral("scriptContent")].toString());
    QStringList args;
    for (const QJsonValue &v : json[QStringLiteral("scriptArgs")].toArray()) {
        args.append(v.toString());
    }
    setParam(QStringLiteral("scriptArgs"), args);
}
