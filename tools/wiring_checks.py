#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""接线守卫（2026-10-24 画布锁 / 2026-10-25 审计操作者）。

有些缺陷不在算法里，而在"接线"上——某个槽忘了调一句、某处写死了一个值。运行期用例钉不住
它们（用例驱动执行器/对话框的方式与生产路径不同），所以用源码形状的硬约束来守：

  INV1 画布锁（2026-10-24 现场：工具拖不进、双击入画布后不能动）
       每个执行状态槽的函数体里必须有 updateEditLockForCurrentScene；
       MainWindow::addNode（工具箱双击路径）必须有 isEditLocked 判据。
  INV2 审计操作者（2026-10-25 复核 P3-5：用户管理日志的操作者写死 "Admin"）
       src/ 下不得出现 logOperation(...,"Admin",...) 这类硬编码操作者——
       操作者必须取 SessionManager::currentUser()，否则审计日志里所有动作都记成同一个人。
  INV3 相机线程池任务的生命周期（2026-10-25 复核 P2-3：关相机与在飞任务抢句柄）
       CameraOperationTask 必须进出 CameraTaskLedger，且 closeCamera 拆句柄前必须
       waitDrained（先关闸再排空；超时跳过关闭），否则就是 use-after-free。
  INV6 M1 接口前置（OP-007/ADR-001/002/003/004）：候选 domain 头不得依赖 GUI；
       注册表稳定类型 ID 必须非空且唯一；schema 版本不得低于冻结的 W1 夹具；
       FlowRoundSnapshot 只带值字段，不得携带 NodeBase/QWidget 指针。

用法：python tools/wiring_checks.py [--repo .] [--selftest]
输出契约（ci.ps1 按前缀筛行）：
  [ELW] key=value
  [ELW] finding=<code>: <detail>
  [ELW-INV] findings=N
    for _f in findings:
        print('[ELW-INV-DETAIL] ' + _f)
  [ELW-VERDICT] GREEN|RED
退出码：0 = GREEN，1 = RED。
"""

import argparse
import glob
import json
import os
import re
import sys
import tempfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

MAINWINDOW_REL = os.path.join("src", "MainWindow.cpp")
LOCK_CALL = "updateEditLockForCurrentScene"

# 四个执行状态槽 + addNode 的入画布路径
REQUIRED_SLOTS = [
    ("onExecutionStarted", LOCK_CALL),
    ("onExecutionStopped", LOCK_CALL),
    ("onExecutionFinished", LOCK_CALL),
    ("onExecutionError", LOCK_CALL),
    ("addNode", "isEditLocked"),
]

# INV2：硬编码审计操作者（logOperation("Admin", ...) / logOperation(QStringLiteral("Admin"), ...)）
HARDCODED_OPERATOR_RX = re.compile(
    r'logOperation\(\s*(?:QStringLiteral\(\s*)?"Admin"')

# INV3：相机线程池任务的生命周期（P2-3）——任务自己进出在飞账，关相机前必须等排空
MVS_REL = os.path.join("src", "MvsImageSourceNode.cpp")
FLOW_EXECUTOR_REL = os.path.join("src", "FlowExecutor.cpp")
CAMERA_LEDGER_TOKENS = ["CameraTaskLedger::enter()", "CameraTaskLedger::leave()"]


def out(line):
    sys.stdout.write(line + "\n")
    sys.stdout.flush()


def body_of(lines, start_idx):
    """取函数体：从定义行起，到第一条**列 0 的 }** 为止（顶层函数定义都以它收尾）。"""
    out_lines = []
    started = False
    for i in range(start_idx, len(lines)):
        line = lines[i]
        out_lines.append(line)
        if not started:
            if "{" in line:
                started = True
            continue
        if line.startswith("}"):
            break
    return "\n".join(out_lines)


def find_definition(lines, name):
    """返回定义所在行号；找不到返回 -1。只认列 0 的 'MainWindow::name(' 定义。"""
    pat = re.compile(r"^\s*(?:void|bool|int|QString|QList|QVector|NodeBase|FlowScene)\s+MainWindow::"
                     + re.escape(name) + r"\s*\(")
    for i, line in enumerate(lines):
        if pat.match(line):
            return i
    return -1


def check(text, required=None):
    """返回 findings 列表。required 便于自测替换期望。"""
    findings = []
    lines = text.splitlines()
    for name, needle in (required if required is not None else REQUIRED_SLOTS):
        idx = find_definition(lines, name)
        if idx < 0:
            findings.append("slot_not_found:" + name)
            out("[ELW] slot=%s MISSING(definition not found)" % name)
            continue
        body = body_of(lines, idx)
        ok = needle in body
        out("[ELW] slot=%s %s" % (name, "ok" if ok else "MISSING(%s)" % needle))
        if not ok:
            findings.append("missing_%s_in_%s" % (needle, name))
    return findings


def selftest(repo):
    """两枚破坏臂：删掉错误槽的重算、删掉 addNode 的锁判据，都必须判红。"""
    src = os.path.join(repo, MAINWINDOW_REL)
    text = open(src, "rb").read().decode("utf-8", "replace")
    problems = []

    # 臂1：把 onExecutionError 里的重算行删掉
    arm1 = re.sub(r"(void MainWindow::onExecutionError\([^)]*\)\s*\{.*?)\n[^\n]*"
                  + LOCK_CALL + r"\(\);[^\n]*\n",
                  r"\1\n", text, count=1, flags=re.S)
    if arm1 == text:
        problems.append("arm1_setup_failed")
        out("[ELW] selftest_arm1=FAIL(未能构造：onExecutionError 里找不到重算行)")
    else:
        f1 = check(arm1)
        if any(x.startswith("missing_%s_in_onExecutionError" % LOCK_CALL) for x in f1):
            out("[ELW] selftest_arm1=ok(删掉 onExecutionError 的重算后判红)")
        else:
            problems.append("arm1_dead")
            out("[ELW] selftest_arm1=FAIL(删掉重算后仍判绿：这道闸是死的)")

    # 臂2：把 addNode 里的 isEditLocked 判据改成永假
    arm2 = re.sub(r"if\s*\(\s*scene->isEditLocked\(\)\s*\)",
                  "if (false)", text, count=1)
    if arm2 == text:
        problems.append("arm2_setup_failed")
        out("[ELW] selftest_arm2=FAIL(未能构造：addNode 里找不到 isEditLocked 判据)")
    else:
        f2 = check(arm2)
        if any("missing_isEditLocked_in_addNode" == x for x in f2):
            out("[ELW] selftest_arm2=ok(删掉 addNode 的锁判据后判红)")
        else:
            problems.append("arm2_dead")
            out("[ELW] selftest_arm2=FAIL(删掉锁判据后仍判绿：这道闸有盲点)")

    # 臂3：往 src/ 里塞一个硬编码审计操作者（模拟 P3-5 的回潮）
    #     在临时副本目录里做：真仓库一个字节都不碰。
    with tempfile.TemporaryDirectory(prefix="vfp_elw_st3_") as tmp:
        victim = os.path.join(tmp, "UserManagementDialog.cpp")
        with open(victim, "w", encoding="utf-8") as fh:
            fh.write('db->logOperation(QStringLiteral("Admin"), QStringLiteral("删除用户"), x);\n')
        hits = scan_hardcoded_operator([victim])
        if hits:
            out("[ELW] selftest_arm3=ok(塞入硬编码 Admin 操作者后判红)")
        else:
            problems.append("arm3_dead")
            out("[ELW] selftest_arm3=FAIL(塞入硬编码 Admin 操作者后仍判绿：这道闸有盲点)")

    # 臂4/5：相机生命周期（P2-3）——任务不再记在飞账 / closeCamera 不再等排空
    mvs_src = os.path.join(repo, MVS_REL)
    if not os.path.isfile(mvs_src):
        problems.append("arm4_setup_failed")
        out("[ELW] selftest_arm4=FAIL(找不到 %s)" % MVS_REL)
    else:
        base = open(mvs_src, "rb").read().decode("utf-8", "replace")
        with tempfile.TemporaryDirectory(prefix="vfp_elw_st45_") as tmp:
            # 臂4：摘掉 enter（任务不再进账）
            arm4_path = os.path.join(tmp, "arm4.cpp")
            with open(arm4_path, "w", encoding="utf-8") as fh:
                fh.write(base.replace("CameraTaskLedger::enter();", "", 1))
            if check_camera_lifecycle(arm4_path):
                out("[ELW] selftest_arm4=ok(任务不记在飞账后判红)")
            else:
                problems.append("arm4_dead")
                out("[ELW] selftest_arm4=FAIL(摘掉 enter 后仍判绿)")

            # 臂5：关相机不再等排空
            arm5_path = os.path.join(tmp, "arm5.cpp")
            arm5 = base.replace("if (!CameraTaskLedger::waitDrained(CameraTaskLedger::drainTimeoutMs()))",
                                "if (false)", 1)
            with open(arm5_path, "w", encoding="utf-8") as fh:
                fh.write(arm5)
            if arm5 == base:
                problems.append("arm5_setup_failed")
                out("[ELW] selftest_arm5=FAIL(未能构造：closeCamera 里找不到 waitDrained 判据)")
            elif check_camera_lifecycle(arm5_path):
                out("[ELW] selftest_arm5=ok(closeCamera 不等排空后判红)")
            else:
                problems.append("arm5_dead")
                out("[ELW] selftest_arm5=FAIL(关相机不等排空后仍判绿)")

    # 臂6/7：局部变量注册形态（2026-11-08 复核）——先收进变量再整表登记的两形必须判绿；
    # 变量建了但没流进 registerParams 必须判红（防止判据被放宽成“写过 make*Param 就算”）。
    good_node = """void XxxNode::init()
{
    ParamSpec spec = makeIntParam(QStringLiteral("scale"), 1, 1, 10, QStringLiteral("x"));
    registerParams({spec});

    ParamSpecList specs;
    auto addSpec = [&](ParamSpec s, const QString &tip) {
        s.tooltip = tip;
        specs.append(s);
    };
    addSpec(makeIntParam(QStringLiteral("offset"), 0, -10, 10, tip), QStringLiteral("t"));
    registerParams(specs);
}

void XxxNode::run(bool)
{
    const int a = m_params.value(QStringLiteral("scale"), 1).toInt();
    const int b = m_params.value(QStringLiteral("offset"), 0).toInt();
}
"""
    bad_node = """void YyyNode::init()
{
    ParamSpec spec = makeIntParam(QStringLiteral("orphan"), 1, 1, 10, QStringLiteral("x"));
    registerParams({});
}

void YyyNode::run(bool)
{
    const int o = m_params.value(QStringLiteral("orphan"), 1).toInt();
}
"""
    with tempfile.TemporaryDirectory(prefix="vfp_elw_st6_") as tmp:
        os.makedirs(os.path.join(tmp, "src"))
        with open(os.path.join(tmp, "src", "XxxNode.cpp"), "w", encoding="utf-8") as fh:
            fh.write(good_node)
        f6 = check_param_registration(tmp)
        if f6:
            problems.append("arm6_dead")
            out("[ELW] selftest_arm6=FAIL(局部变量注册的合法形态仍被判红: %s)" % f6)
        else:
            out("[ELW] selftest_arm6=ok(局部变量注册两形均判绿)")

    with tempfile.TemporaryDirectory(prefix="vfp_elw_st7_") as tmp:
        os.makedirs(os.path.join(tmp, "src"))
        with open(os.path.join(tmp, "src", "YyyNode.cpp"), "w", encoding="utf-8") as fh:
            fh.write(bad_node)
        f7 = check_param_registration(tmp)
        if any("YyyNode.cpp" in x and "orphan" in x for x in f7):
            out("[ELW] selftest_arm7=ok(局部 spec 未流入 registerParams 后判红)")
        else:
            problems.append("arm7_dead")
            out("[ELW] selftest_arm7=FAIL(未注册的局部 spec 仍判绿：判据被放得太宽)")

    def make_m1_repo(root, header_text, schema):
        os.makedirs(os.path.join(root, "include"), exist_ok=True)
        os.makedirs(os.path.join(root, "src"), exist_ok=True)
        os.makedirs(os.path.join(root, "tests", "fixtures", "w1"), exist_ok=True)
        with open(os.path.join(root, "include", "BytePackLayout.h"), "w", encoding="utf-8") as fh:
            fh.write(header_text)
        with open(os.path.join(root, "src", "NodeRegistry.cpp"), "w", encoding="utf-8") as fh:
            fh.write('VFP_REG(AlphaNode, "AlphaNode", "a", "A", 1, "g")\n')
        with open(os.path.join(root, "src", "ProjectManager.cpp"), "w", encoding="utf-8") as fh:
            fh.write("constexpr int kProjectSchemaVersion = %d;\n" % schema)
        with open(os.path.join(root, "tests", "fixtures", "w1", "project.vfp"), "w",
                  encoding="utf-8") as fh:
            fh.write('{"schemaVersion": 2}')
        with open(os.path.join(root, "include", "FlowExecutor.h"), "w", encoding="utf-8") as fh:
            fh.write("struct FlowRoundSnapshot { QString flowName; };\n")

    with tempfile.TemporaryDirectory(prefix="vfp_elw_st8_") as tmp:
        make_m1_repo(tmp, "#include <QtWidgets/QWidget>\n", 2)
        f8 = check_m1_contract(tmp)
        if any("m1_domain_gui_dependency" in x for x in f8):
            out("[ELW] selftest_arm8=ok(带命名空间前缀的 GUI include 判红)")
        else:
            problems.append("arm8_dead")
            out("[ELW] selftest_arm8=FAIL(带命名空间前缀的 GUI include 仍判绿)")

    with tempfile.TemporaryDirectory(prefix="vfp_elw_st9_") as tmp:
        make_m1_repo(tmp, "#pragma once\n", 1)
        f9 = check_m1_contract(tmp)
        if any("m1_schema_regressed" in x for x in f9):
            out("[ELW] selftest_arm9=ok(schema 版本回退判红)")
        else:
            problems.append("arm9_dead")
            out("[ELW] selftest_arm9=FAIL(schema 版本回退仍判绿)")

    return problems


def scan_hardcoded_operator(paths):
    """返回 [(文件, 行号, 行内容)]：硬编码 logOperation("Admin", ...) 的出现处。"""
    hits = []
    for path in paths:
        try:
            with open(path, "rb") as fh:
                lines = fh.read().decode("utf-8", "replace").splitlines()
        except OSError:
            continue
        for i, line in enumerate(lines, 1):
            if HARDCODED_OPERATOR_RX.search(line):
                hits.append((path, i, line.strip()))
    return hits


def check_audit_operator(repo):
    """INV2：src/ 下不得有硬编码审计操作者。"""
    findings = []
    files = sorted(glob.glob(os.path.join(repo, "src", "**", "*.cpp"), recursive=True))
    out("[ELW] audited_files=%d" % len(files))
    hits = scan_hardcoded_operator(files)
    for path, lineno, line in hits:
        rel = os.path.relpath(path, repo)
        findings.append("hardcoded_operator:%s:%d" % (rel, lineno))
        out("[ELW] finding=hardcoded_operator: %s:%d %s" % (rel, lineno, line[:100]))
    return findings


def check_camera_lifecycle(mvs_path):
    """INV3：任务进出在飞账 + closeCamera 拆句柄前等待排空。返回 findings。"""
    findings = []
    if not os.path.isfile(mvs_path):
        out("[ELW] finding=mvs_source_missing: %s" % mvs_path)
        return ["mvs_source_missing"]

    text = open(mvs_path, "rb").read().decode("utf-8", "replace")
    for tok in CAMERA_LEDGER_TOKENS:
        ok = tok in text
        out("[ELW] camera_ledger=%s %s" % (tok, "ok" if ok else "MISSING"))
        if not ok:
            findings.append("camera_ledger_missing:%s" % tok)

    lines = text.splitlines()
    idx = -1
    for i, line in enumerate(lines):
        if line.startswith("void MvsImageSourceNode::closeCamera("):
            idx = i
            break
    if idx < 0:
        out("[ELW] finding=closeCamera_not_found")
        findings.append("closeCamera_not_found")
    else:
        body = body_of(lines, idx)
        ok = "waitDrained" in body
        out("[ELW] closeCamera_waits=%s %s" % ("waitDrained", "ok" if ok else "MISSING"))
        if not ok:
            findings.append("missing_waitDrained_in_closeCamera")
    return findings


def check_round_start_hook(repo):
    """INV4：轮首必须调用 onRoundStart（2026-10-28）。

    流水线计数器这类"按批次累计"的节点靠这一行复位；删掉不会报错、界面也没有异常，
    只是累计值不再清零——最典型的"接线丢掉"型缺陷。
    """
    findings = []
    path = os.path.join(repo, FLOW_EXECUTOR_REL)
    if not os.path.isfile(path):
        findings.append("source_missing: %s" % path)
        return findings
    text = open(path, "rb").read().decode("utf-8", "replace")
    # 只看真实代码：注释里的同一串不算命中（2026-10-28 实测：注释掉调用仍被判绿）
    import re as _re
    code = _re.sub(r"/\*.*?\*/", "", text, flags=_re.S)
    code = _re.sub(r"//[^\n]*", "", code)
    if "onRoundStart();" not in code:
        findings.append("FlowExecutor no longer calls onRoundStart() -> per-batch nodes silently stop resetting")
    return findings


def check_param_registration(repo):
    """INV5：run() 里读的参数必须能说清来源（2026-10-29 r14 P1-7；r15 收紧）。

    DnnDetectNode / ObjectCountingNode 各踩过一次：读 scale 却从未登记，QVariant::toDouble()
    把缺省读成 0 —— blobFromImage 得到全零 blob，节点仍报 moduleStatus=true，现场表现是
    "流程成功、计数 0"。这类缺陷读代码看不出来，但"读了没登记"可以静态比出来。

    判据（r15 收紧）：run() 里出现的每个 m_params 键，必须满足其一 ——
      ① 出现在 registerParams({...}) 或 registerParam(make*Param("键", ...)) 的**实参**里，
         或经局部变量流入它们：`ParamSpec spec = make*Param("键", ...); registerParams({spec});`
         与 `addSpec(make*Param("键", ...)); registerParams(specs);`（收集器 append 进已登记的表）。
         光有 make*Param 文本不算：r15 实测过"写在 registerParams 的 }); 之外、返回值被丢掉"，
         那种写法编译通过、面板上没有，旧判据却算它已登记（P1-8）；
      ② init 里用 sp.name = "键" 声明，且同一函数里确实 registerParam(sp)
         （只认 sp.name 声明；正文里裸 make*Param 文本不算——P1-8 就栽在这条旁路上）；
      ③ 本文件里写过（运行期计算/缓存）；
      ④ 在 INJECTED 名单里（框架/上游注入的约定键，注释写明理由）。

    **已知盲区**（写在这里，别把它读成"所有读参都有登记"）：
      · 只看 ::run( 的正文——run 调出去的函数里读的键（doSend / openConnection）不在范围内；
      · 不看前处理几何（letterbox 与反算是否同一套 pad，那是 P1-7 的另一半）；
      · 「本文件写过」不要求进 paramSpecs：面板看不见但 init 里赋过值的键也会绿。
    """
    findings = []
    # 上游 ROI 注入：三个测量节点从 m_params 读 roi*（带 0 缺省），由 ROI/上游写入，
    # 不是面板参数 —— 属框架约定，具名豁免。
    INJECTED = {"roiCol", "roiRow", "roiWidth", "roiHeight",
                "lastInput"}   # ProtocolParseNode 的"上一条输入"缓存
    import re as _re

    # 统一的字面量片段：QStringLiteral("键") —— 括号必须在这里，否则两侧都匹配不到
    LIT = r'QStringLiteral\s*\(\s*"([A-Za-z][A-Za-z0-9_]*)"\s*\)'
    decl = _re.compile(r'(?:make\w+Param\s*\(\s*|sp\.name\s*=\s*)' + LIT)
    read1 = _re.compile(r'm_params\s*\[\s*' + LIT + r'\s*\]')
    read2 = _re.compile(r'm_params\.value\s*\(\s*' + LIT)
    wr1 = _re.compile(r'm_params\s*\[\s*' + LIT + r'\s*\]\s*=')
    wr2 = _re.compile(r'setParamDirect\s*\(\s*' + LIT)
    reg_call = _re.compile(r'registerParam(?:s)?\s*\(')

    def balanced(code, open_idx):
        """从 open_idx 处的 '(' 起做括号配对，返回块文本。"""
        depth = 0
        i = open_idx
        while i < len(code):
            if code[i] == "(":
                depth += 1
            elif code[i] == ")":
                depth -= 1
                if depth == 0:
                    return code[open_idx:i + 1]
            i += 1
        return code[open_idx:]

    def balanced_braces(code, open_idx):
        depth = 0
        i = open_idx
        while i < len(code):
            if code[i] == "{":
                depth += 1
            elif code[i] == "}":
                depth -= 1
                if depth == 0:
                    return code[open_idx:i + 1]
            i += 1
        return code[open_idx:]

    def registered_keys(code):
        keys = set()
        registered_ids = set()
        for m in reg_call.finditer(code):
            block = balanced(code, m.end() - 1)
            keys |= set(decl.findall(block))
            registered_ids |= set(_re.findall(r'[A-Za-z_]\w*', block))
        # 2026-11-08 复核：注册常写成「先收进局部变量再整表登记」的两形——
        #   A. ParamSpec spec = make*Param("键", ...);  registerParams({spec});
        #   B. ParamSpecList specs;
        #      auto addSpec = [&](ParamSpec spec, ...) { specs.append(spec); };
        #      addSpec(make*Param("键", ...), tip);  registerParams(specs);
        # 旧判据只在 registerParams(...) 的**实参文本**里找 make*Param，变量形全部漏掉，
        # 11 个 OpenCV 节点因此被误判。下面只承认真正流进 registerParams 的那个变量，
        # 仍不承认裸 make*Param 文本（P1-8 形态）。
        if registered_ids:
            id_alt = "|".join(_re.escape(x) for x in sorted(registered_ids))
            for m in _re.finditer(r'\b([A-Za-z_]\w*)\s*=\s*make\w+Param\s*\(\s*' + LIT, code):
                if m.group(1) in registered_ids:
                    keys.add(m.group(2))
            for lm in _re.finditer(r'\b([A-Za-z_]\w*)\s*=\s*\[[^\]]*\]\s*\([^)]*\)\s*\{', code):
                fn = lm.group(1)
                body_block = balanced_braces(code, lm.end() - 1)
                if not _re.search(r'\b(?:' + id_alt + r')\s*\.\s*(?:append|push_back)\s*\(',
                                  body_block):
                    continue
                for cm in _re.finditer(
                        r'\b' + _re.escape(fn) + r'\s*\(\s*make\w+Param\s*\(\s*' + LIT, code):
                    keys.add(cm.group(1))
        # registerParam(sp) 只兜住 "sp.name = \"键\"; registerParam(sp);" 这种形态。
        # 2026-10-29 r16：这里原先对**整个 init 正文**跑 decl，等于"正文里出现过
        # make*Param(\"键\") 就算已登记"——P1-8 的形状换个文件就能溜过去。
        if "registerParam(sp)" in code:
            spname = _re.compile(r'sp\.name\s*=\s*' + LIT)
            keys |= set(spname.findall(code))
        return keys

    def body(code, sig):
        i = code.find(sig)
        if i < 0:
            return ""
        j = code.find("\n}", i)
        return code[i: j if j > 0 else len(code)]

    src_dir = os.path.join(repo, "src")
    if not os.path.isdir(src_dir):
        return ["source_missing: %s" % src_dir]

    total_keys = [0]   # 全仓级"空跑"防护：正则退化时一个键都解析不出来
    for name in sorted(os.listdir(src_dir)):
        if not name.endswith(".cpp"):
            continue
        path = os.path.join(src_dir, name)
        text = open(path, "rb").read().decode("utf-8", "replace")
        code = _re.sub(r"/\*.*?\*/", "", text, flags=_re.S)
        code = _re.sub(r"//[^\n]*", "", code)
        init_b = body(code, "::init()")
        run_b = body(code, "::run(")
        if not init_b or not run_b:
            continue
        registered = registered_keys(init_b)
        written = set(wr1.findall(code)) | set(wr2.findall(code))
        read_keys = set(read1.findall(run_b)) | set(read2.findall(run_b))
        total_keys[0] += len(read_keys)
        missing = sorted(read_keys - registered - written - INJECTED)
        if missing:
            findings.append("%s run() reads but nothing registers/writes: %s"
                            % (name, ", ".join(missing)))
    if total_keys[0] == 0:
        findings.append("regex_degraded: 全仓未从 run() 解析出任何 m_params 键")
    return findings


M1_DOMAIN_HEADERS = [
    os.path.join("include", "FlowExecutionEnums.h"),
    os.path.join("include", "FlowRunContext.h"),
    os.path.join("include", "NodeStateBody.h"),
    os.path.join("include", "ParamSpec.h"),
    os.path.join("include", "NodeDescriptor.h"),
    os.path.join("include", "ProjectPaths.h"),
    os.path.join("include", "BytePackLayout.h"),
    os.path.join("include", "GraphDocument.h"),
    os.path.join("include", "ExecutionPlan.h"),
    os.path.join("include", "RoundResult.h"),
    os.path.join("include", "RoundCapturePort.h"),
    os.path.join("include", "RoundSummaryRecord.h"),
    os.path.join("include", "ProductionFrameQueue.h"),
    os.path.join("include", "ProductionCaptureAdapter.h"),
    os.path.join("include", "ProductionCapturePort.h"),
]
M1_GUI_INCLUDE_RX = re.compile(
    r'^\s*#include\s*[<"](?:[A-Za-z_][\w]*/)*(?:QWidget|QGraphicsScene|QGraphicsView|'
    r'QGraphicsItem|QGraphicsScene|MainWindow|HalconWindow|NodeBase)[>"]', re.M)
M1_VFP_REG_RX = re.compile(r'^\s*VFP_REG\(\s*\w+\s*,\s*"([^"]+)"', re.M)
M1_SCHEMA_RX = re.compile(r'kProjectSchemaVersion\s*=\s*(\d+)')
M1_FROZEN_SCHEMA_FIXTURE = os.path.join("tests", "fixtures", "w1", "project.vfp")
M1_SNAPSHOT_RX = re.compile(r'struct\s+FlowRoundSnapshot\s*\{(.*?)\};', re.S)


def check_m1_contract(repo):
    """INV6（OP-007）：把 ADR 的方向变成可执行的依赖/身份/版本/快照形状检查。"""
    findings = []

    def read_rel(rel):
        path = os.path.join(repo, rel)
        if not os.path.isfile(path):
            findings.append("m1_missing_file: %s" % rel)
            return ""
        with open(path, "rb") as fh:
            return fh.read().decode("utf-8", "replace")

    for rel in M1_DOMAIN_HEADERS:
        text = read_rel(rel)
        if text and M1_GUI_INCLUDE_RX.search(text):
            findings.append("m1_domain_gui_dependency: %s" % rel)

    reg = read_rel(os.path.join("src", "NodeRegistry.cpp"))
    ids = M1_VFP_REG_RX.findall(reg)
    if not ids:
        findings.append("m1_registry_unreadable: no active VFP_REG ids")
    else:
        seen = set()
        for type_id in ids:
            if type_id in seen:
                findings.append("m1_duplicate_type_id: %s" % type_id)
            seen.add(type_id)
            if not re.fullmatch(r"[A-Za-z_]\w*", type_id):
                findings.append("m1_invalid_type_id: %r" % type_id)

    pm = read_rel(os.path.join("src", "ProjectManager.cpp"))
    match = M1_SCHEMA_RX.search(pm)
    if not match:
        findings.append("m1_schema_version_unreadable")
    else:
        schema = int(match.group(1))
        try:
            # 版本域必须同源：对比工程 schema 版本，不能拿 W1 夹具合同版本（1）比。
            fixture = json.loads(read_rel(M1_FROZEN_SCHEMA_FIXTURE))
            frozen = int(fixture.get("schemaVersion", 0))
            if frozen <= 0:
                findings.append("m1_frozen_schema_unreadable")
            elif schema < frozen:
                findings.append("m1_schema_regressed: code=%d frozen_fixture=%d"
                                % (schema, frozen))
        except (ValueError, TypeError):
            findings.append("m1_frozen_fixture_unreadable")

    executor = read_rel(os.path.join("include", "FlowExecutor.h"))
    snapshot = M1_SNAPSHOT_RX.search(executor)
    if not snapshot:
        findings.append("m1_round_snapshot_missing")
    elif re.search(r"NodeBase\s*\*|QWidget", snapshot.group(1)):
        findings.append("m1_round_snapshot_carries_ui_or_node_pointer")
    return findings


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=".")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    repo = os.path.abspath(args.repo)
    src = os.path.join(repo, MAINWINDOW_REL)
    out("[ELW] source=%s" % src)
    if not os.path.isfile(src):
        out("[ELW] finding=source_missing: %s" % src)
        out("[ELW-INV] findings=1")
        out("[ELW-VERDICT] RED")
        return 1

    text = open(src, "rb").read().decode("utf-8", "replace")
    findings = []
    if args.selftest:
        findings += selftest(repo)
    findings += check(text)
    findings += check_audit_operator(repo)
    findings += check_camera_lifecycle(os.path.join(repo, MVS_REL))
    findings += check_round_start_hook(repo)
    findings += check_param_registration(repo)
    findings += check_m1_contract(repo)

    out("[ELW-INV] findings=%d" % len(findings))
    for _f in findings:
        out("[ELW-INV-DETAIL] " + _f)
    if findings:
        out("[ELW-VERDICT] RED")
        return 1
    out("[ELW-VERDICT] GREEN")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001 - 异常必须是 RED，不是静默
        out("[ELW] finding=internal_error: %s" % exc)
        out("[ELW-INV] findings=1")
        out("[ELW-VERDICT] RED")
        sys.exit(1)
