#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""端到端流水线性能基线与相对回归门禁（AG1）。

判据刻意不是绝对毫秒：同一台机器冻结基线，只拦显著退化，避免不同机型/负载误判。
只有"读数缺失、零轮次、失败轮、CPU 未采样"和"相对基线显著退化"才判红；
性能数字一律打印并可选落 JSON 供人复核。

用法：
  python tools/measure_pipeline_bench.py                     # 跑两臂并对照冻结基线
  python tools/measure_pipeline_bench.py --json out.json
  python tools/measure_pipeline_bench.py --selfcheck         # 自证每条闸能单独变红
  python tools/measure_pipeline_bench.py --emit-baseline     # 显式重冻（需人工审阅）
  python tools/measure_pipeline_bench.py --ui-profile build/ui_profile.json
                                                             # 校验 UI 画像导出结构并输出摘要
  python tools/measure_pipeline_bench.py --fixture color_5mp --scenario save
  python tools/measure_pipeline_bench.py --fixture color_5mp --scenario multi_flow --flows 2
                                                             # WS-25：500 万像素三场景

退出码：0=GREEN，1=RED，2=工具自身异常。
"""
import argparse
import copy
import json
import math
import os
import re
import subprocess
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINE_RE = re.compile(r"BENCH-RESULT\s+(.*\S)\s*$", re.MULTILINE)
FIXTURE_RE = re.compile(r"BENCH-FIXTURE\s+fixture=(\S+)\s*$", re.MULTILINE)
KV_RE = re.compile(r"(\w+)=(-?\d+(?:\.\d+)?)")
FIELDS = ("db", "seconds", "window_ms", "rounds", "failed", "rounds_per_s",
          "ms_per_round", "cpu_ms", "cpu_ms_per_round", "cpu_core_pct",
          "handles", "working_set_mb")
DEFAULT_FIXTURE = "gray_640x480"
# 夹具名 -> SoakTest 的 VFP_BENCH_5MP 环境值（None 表示不设置）。
FIXTURES = {
    "gray_640x480": None,
    "color_5mp": "1",
}
# WS-25：场景名 -> SoakTest 的 VFP_BENCH_SCENARIO 值；默认流程数按场景固定。
DEFAULT_SCENARIO = "no_save"
SCENARIOS = ("no_save", "save", "multi_flow")
SCENARIO_DEFAULT_FLOWS = {"no_save": 1, "save": 1, "multi_flow": 2}
MAX_FLOWS = 16
SCENARIO_RE = re.compile(r"BENCH-SCENARIO\s+scenario=(\S+)\s+flows=(\d+)\s*$", re.MULTILINE)
NODE_RE = re.compile(
    r"BENCH-NODE\s+name=(\S+)\s+runs=(\d+)\s+mean_ms=(-?\d+(?:\.\d+)?)\s+max_ms=(-?\d+)\s*$",
    re.MULTILINE)
# WS-23：节拍波动行（每轮耗时样本 p50/p95/p99/max/mean/std + 各流程轮次）。
CADENCE_RE = re.compile(r"BENCH-CADENCE\s+(.*\S)\s*$", re.MULTILINE)
CADENCE_FIELDS = ("samples", "p50_ms", "p95_ms", "p99_ms", "max_ms", "mean_ms", "std_ms")
MAX_ROUND_SAMPLES = 200000

# Re-frozen 2026-12-28 WS-23：Blob 提速（二阶矩按行整数累计/工作缓冲复用/按需掩膜/标记图
# 直接写）与按活动流程数分配 OpenCV 线程数落地后重冻（灰度两臂 + 5MP 三场景两臂，同机同
# 口径：预热 1s、窗口 8s、无画像，每臂两轮实测均值）。两轮期间主机负载 24-48%（非完全空闲），
# 5MP 三场景两轮相差 1-10%（multi_flow arm1 118.9/106.6）；WS-20 旧值（灰度 5.178/4.912、
# no_save 118.152/118.757、save 119.665/120.262、multi_flow 130.311/129.717）见
# docs/performance_baseline.md 第 3 节历史表。重冻必须人工审阅并保持日期/原因注释。
BASELINE = {
    "date": "2026-12-28",
    "reason": "WS-23 重冻：Blob 提速 + 按活动流程数分配 OpenCV 线程数（灰度与 5MP 三场景两轮 8 秒实测均值，主机负载 24-48% 窗口），只拦相对回归",
    "arms": {
        "0": {"rounds_per_s": 174.595, "ms_per_round": 5.192,
              "cpu_ms_per_round": 10.690},
        "1": {"rounds_per_s": 178.25, "ms_per_round": 5.062,
              "cpu_ms_per_round": 11.439},
    },
    # WS-25：500 万像素全链路三场景（无存图/存图/多流程），同机同口径冻结。
    # 每场景两臂各取两轮 8 秒实测（无画像）均值；重冻必须人工审阅并保持日期/原因注释。
    "scenarios": {
        "color_5mp": {
            "date": "2026-12-28",
            "reason": "WS-23 重冻：500 万像素全链路三场景（无存图/存图/多流程），两轮 8 秒实测均值（主机负载 24-48% 窗口），只拦相对回归",
            "no_save": {
                "0": {"rounds_per_s": 9.625, "ms_per_round": 102.929,
                      "cpu_ms_per_round": 180.267},
                "1": {"rounds_per_s": 9.78, "ms_per_round": 101.480,
                      "cpu_ms_per_round": 174.344},
            },
            "save": {
                "0": {"rounds_per_s": 9.315, "ms_per_round": 106.237,
                      "cpu_ms_per_round": 201.502},
                "1": {"rounds_per_s": 9.4, "ms_per_round": 105.720,
                      "cpu_ms_per_round": 193.921},
            },
            "multi_flow": {
                "0": {"rounds_per_s": 16.655, "ms_per_round": 119.790,
                      "cpu_ms_per_round": 176.034},
                "1": {"rounds_per_s": 17.685, "ms_per_round": 112.749,
                      "cpu_ms_per_round": 176.952},
            },
        },
    },
}

# 相对回归容差：机器负载波动留足余量，只抓量级明显的退化
MAX_MS_PER_ROUND_RATIO = 1.30
MIN_ROUNDS_PER_S_RATIO = 0.75
MAX_CPU_PER_ROUND_RATIO = 1.50


def say(line):
    sys.stdout.write(line + "\n")
    sys.stdout.flush()


def parse_reading(text):
    hits = LINE_RE.findall(text)
    if not hits:
        return None
    kv = {k: (float(v) if "." in v else int(v)) for k, v in KV_RE.findall(hits[-1])}
    if not all(f in kv for f in FIELDS):
        return None
    return kv


def parse_fixture(text):
    hits = FIXTURE_RE.findall(text)
    return hits[-1] if hits else None


def fixture_line_problem(text, expected_fixture):
    actual = parse_fixture(text)
    if actual is None:
        return "BENCH-FIXTURE missing"
    if actual != expected_fixture:
        return "fixture mismatch: requested %s, got %s" % (expected_fixture, actual)
    return ""


def parse_scenario(text):
    hits = SCENARIO_RE.findall(text)
    if not hits:
        return None
    scenario, flows = hits[-1]
    return scenario, int(flows)


def scenario_line_problem(text, expected_scenario, expected_flows):
    actual = parse_scenario(text)
    if actual is None:
        return "BENCH-SCENARIO missing"
    scenario, flows = actual
    if scenario != expected_scenario:
        return "scenario mismatch: requested %s, got %s" % (expected_scenario, scenario)
    if flows != expected_flows:
        return "flows mismatch: requested %d, got %d" % (expected_flows, flows)
    return ""


def parse_cadence(text):
    """解析 BENCH-CADENCE 行；缺字段/格式不对返回 None（不拿默认值补）。"""
    hits = CADENCE_RE.findall(text)
    if not hits:
        return None
    line = hits[-1]
    m = re.search(r"flows_rounds=(\d+(?:/\d+)*)\s*$", line)
    if not m:
        return None
    body = line[:m.start()]
    kv = {k: (float(v) if "." in v else int(v)) for k, v in KV_RE.findall(body)}
    if not all(f in kv for f in CADENCE_FIELDS):
        return None
    kv["flows_rounds"] = [int(x) for x in m.group(1).split("/")]
    return kv


def cadence_line_problem(text, expected_rounds, expected_flows):
    """WS-23：节拍行必须存在、样本数与轮数一致、分位有序、各流程轮次之和等于总轮数。"""
    cadence = parse_cadence(text)
    if cadence is None:
        return "BENCH-CADENCE missing/incomplete"
    samples = cadence["samples"]
    if not _is_nonnegative_int(samples):
        return "BENCH-CADENCE samples invalid"
    if samples != expected_rounds and samples < MAX_ROUND_SAMPLES:
        return "BENCH-CADENCE samples %d != rounds %d" % (samples, expected_rounds)
    if not (0 <= cadence["p50_ms"] <= cadence["p95_ms"] <= cadence["p99_ms"]
            <= cadence["max_ms"]):
        return "BENCH-CADENCE percentile order broken"
    if cadence["mean_ms"] < 0 or cadence["std_ms"] < 0:
        return "BENCH-CADENCE mean/std negative"
    flows_rounds = cadence["flows_rounds"]
    if len(flows_rounds) != expected_flows:
        return "BENCH-CADENCE flows_rounds count %d != flows %d" % (
            len(flows_rounds), expected_flows)
    if sum(flows_rounds) != expected_rounds:
        return "BENCH-CADENCE flows_rounds sum %d != rounds %d" % (
            sum(flows_rounds), expected_rounds)
    return ""


def parse_nodes(text):
    """解析 BENCH-NODE 行；缺字段的行忽略（不拿默认值补）。"""
    nodes = {}
    for name, runs, mean_ms, max_ms in NODE_RE.findall(text):
        nodes[name] = {"runs": int(runs), "mean_ms": float(mean_ms), "max_ms": int(max_ms)}
    return nodes


BASELINE_FIELDS = ("rounds_per_s", "ms_per_round", "cpu_ms_per_round")


def _valid_baseline_arms(arms):
    """两臂基线必须齐全且为正数；空/缺字段返回 False，不能当成“已对照”。"""
    if not isinstance(arms, dict) or not arms:
        return False
    for arm in ("0", "1"):
        entry = arms.get(arm)
        if not isinstance(entry, dict):
            return False
        for field in BASELINE_FIELDS:
            value = entry.get(field)
            if not _is_finite_number(value) or value <= 0:
                return False
    return True


def baseline_arms(fixture, scenario, flows):
    """返回该夹具/场景/流程数对应的冻结基线两臂；未冻结或口径不同返回 None。"""
    if fixture == DEFAULT_FIXTURE:
        if scenario == DEFAULT_SCENARIO and flows == SCENARIO_DEFAULT_FLOWS[DEFAULT_SCENARIO]:
            arms = BASELINE["arms"]
            return arms if _valid_baseline_arms(arms) else None
        return None
    entry = BASELINE.get("scenarios", {}).get(fixture)
    if not isinstance(entry, dict):
        return None
    if flows != SCENARIO_DEFAULT_FLOWS.get(scenario):
        return None
    arms = entry.get(scenario)
    return arms if _valid_baseline_arms(arms) else None


def run_arm(exe, seconds, with_db, log_dir, phases=False, warmup_ms=1000, plan_driven=False,
            fixture=DEFAULT_FIXTURE, scenario=DEFAULT_SCENARIO, flows=None):
    if fixture not in FIXTURES:
        return None, "unknown fixture: %s (db=%d)" % (fixture, with_db)
    if scenario not in SCENARIOS:
        return None, "unknown scenario: %s (db=%d)" % (scenario, with_db)
    if flows is None:
        flows = SCENARIO_DEFAULT_FLOWS[scenario]
    tag = "db%d" % with_db if scenario == DEFAULT_SCENARIO else "%s_db%d" % (scenario, with_db)
    os.makedirs(log_dir, exist_ok=True)
    report = os.path.join(log_dir, "pipeline_bench_%s.txt" % tag)
    env = os.environ.copy()
    env["VFP_BENCH_SECONDS"] = str(seconds)
    env["VFP_BENCH_DB"] = "1" if with_db else "0"
    env["VFP_BENCH_SCENARIO"] = scenario
    env["VFP_BENCH_FLOWS"] = str(flows)
    # 旧报告文件必须先删：本次二进制若未写入报告却退出 0，不能把上次读数/夹具记到本次臂上。
    try:
        os.remove(report)
    except FileNotFoundError:
        pass
    env["VFP_BENCH_REPORT"] = report
    if FIXTURES[fixture] is None:
        env.pop("VFP_BENCH_5MP", None)
    else:
        env["VFP_BENCH_5MP"] = FIXTURES[fixture]
    # OP-070 冷热态：0=冷态（启动首轮即采集），默认 1000=热态（预热后采集）
    env["VFP_BENCH_WARMUP_MS"] = str(warmup_ms)
    if plan_driven:
        env["VFP_BENCH_PLAN_DRIVEN"] = "1"
    else:
        env.pop("VFP_BENCH_PLAN_DRIVEN", None)
    phase_json = os.path.join(log_dir, "phase_profile_%s.json" % tag)
    if phases:
        # 旧画像文件必须先删：被测二进制若不认识 VFP_BENCH_PHASE_JSON 却仍退出 0，
        # 读取会命中上一次的 JSON，把旧画像记到本次臂上。
        try:
            os.remove(phase_json)
        except FileNotFoundError:
            pass
        env["VFP_BENCH_PHASES"] = "1"
        env["VFP_BENCH_PHASE_JSON"] = phase_json
    else:
        env.pop("VFP_BENCH_PHASES", None)
        env.pop("VFP_BENCH_PHASE_JSON", None)
    env["QT_ASSUME_STDERR_HAS_CONSOLE"] = "1"
    deploy = os.path.join(REPO, "dist", "VisionFlowPlatform")
    opencv = os.path.join(REPO, "thirdparty", "opencv", "build", "x64", "vc16", "bin")
    env["QT_PLUGIN_PATH"] = deploy
    env["PATH"] = os.pathsep.join([deploy, opencv,
                                   os.path.dirname(os.path.abspath(exe)), env.get("PATH", "")])
    out = os.path.join(log_dir, "pipeline_bench_%s.log" % tag)
    cmd = [exe, "-maxwarnings", "10000", "-o", out + ",txt", "testPipelineBench"]
    try:
        p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=seconds * 4 + 240)
    except FileNotFoundError:
        return None, "bench exe not found: %s" % exe
    except subprocess.TimeoutExpired:
        return None, "bench timed out (db=%d)" % with_db
    text = p.stdout.decode("utf-8", "replace")
    report_text = ""
    if os.path.isfile(report):
        with open(report, "r", encoding="utf-8", errors="replace") as fh:
            report_text = fh.read()
        text += "\n" + report_text
    if p.returncode != 0:
        return None, "bench exit %d (db=%d)" % (p.returncode, with_db)
    row = parse_reading(text)
    if row is None:
        return None, "BENCH-RESULT missing/incomplete (db=%d)" % with_db
    fixture_problem = fixture_line_problem(text, fixture)
    if fixture_problem:
        return None, "%s (db=%d)" % (fixture_problem, with_db)
    scenario_problem = scenario_line_problem(text, scenario, flows)
    if scenario_problem:
        return None, "%s (db=%d)" % (scenario_problem, with_db)
    cadence_problem = cadence_line_problem(text, row["rounds"], flows)
    if cadence_problem:
        return None, "%s (db=%d)" % (cadence_problem, with_db)
    row["cadence"] = parse_cadence(text)
    row["fixture"] = parse_fixture(text)
    row["scenario"] = scenario
    row["flows"] = flows
    # 报告文件按 UTF-8 写入；QTest 的 stdout 在 Windows 走本地代码页，中文节点名会乱码，
    # 所以优先从报告文件解析 BENCH-NODE，报告缺失时才退回 stdout。
    row["nodes"] = parse_nodes(report_text if NODE_RE.search(report_text) else text)
    if phases:
        if not os.path.isfile(phase_json):
            return None, "phase profile JSON missing (db=%d)" % with_db
        try:
            with open(phase_json, "r", encoding="utf-8") as fh:
                row["phase_profile"] = json.load(fh)
        except (OSError, ValueError) as exc:
            return None, "phase profile unreadable (db=%d): %r" % (with_db, exc)
    return row, ""


def check(row, baseline, scenario=DEFAULT_SCENARIO, flows=1):
    findings = []
    if row is None:
        return ["reading_missing"]
    if row["rounds"] < 3:
        findings.append("rounds_too_few")
    if row["failed"] != 0:
        findings.append("failed_rounds")
    if row["cpu_ms"] <= 0 or row["cpu_ms_per_round"] <= 0:
        findings.append("cpu_not_sampled")
    nodes = row.get("nodes")
    if not isinstance(nodes, dict) or not nodes:
        findings.append("nodes_missing")
    else:
        # 每个节点每轮执行一次（本链无分支）；窗口边界可能有一轮在途，允许少 flows 次。
        min_runs = max(1, int(row["rounds"]) - int(flows))
        if any(node["runs"] < min_runs for node in nodes.values()):
            findings.append("node_runs_below_rounds")
        if scenario == "save" and "输出图像" not in nodes:
            findings.append("save_node_missing")
    if baseline:
        if row["ms_per_round"] > baseline["ms_per_round"] * MAX_MS_PER_ROUND_RATIO:
            findings.append("ms_per_round_regressed")
        if row["rounds_per_s"] < baseline["rounds_per_s"] * MIN_ROUNDS_PER_S_RATIO:
            findings.append("throughput_regressed")
        if row["cpu_ms_per_round"] > baseline["cpu_ms_per_round"] * MAX_CPU_PER_ROUND_RATIO:
            findings.append("cpu_per_round_regressed")
    return findings


# WS-20：image_to_mat_copy 是整图深拷贝（只读链应为 0），image_to_mat_view 是零拷贝只读视图（calls 记调用次数）。
COPY_STAGES = ("image_to_mat_copy", "image_to_mat_view")
COPY_FIELDS = ("allocations", "allocated_bytes", "copied_bytes", "calls")
UI_PROFILE_SCHEMA = "vfp-ui-profile-v1"
UI_PROFILE_KINDS = (
    "nodeExecuted",
    "nodeOutputsUpdated",
    "imageAvailable",
    "imageReady",
    "nodeExecutionTime",
    "executionError",
)
UI_PROFILE_STAGE_VALUE_FIELDS = ("total_us", "mean_us", "p50_us", "p95_us", "p99_us", "max_us")


def _is_finite_number(value):
    if isinstance(value, bool):
        return False
    if isinstance(value, int):
        try:
            return math.isfinite(float(value))
        except OverflowError:
            return False
    return isinstance(value, float) and math.isfinite(value)


def _is_nonnegative_int(value):
    if not _is_finite_number(value):
        return False
    if isinstance(value, int):
        return value >= 0
    return value >= 0 and value.is_integer()


def _ui_stage_problems(kind, stage_name, stage):
    """校验单个 latency/handle 阶段对象；返回问题列表（空=完整且自洽）。"""
    prefix = "%s.%s" % (kind, stage_name)
    if not isinstance(stage, dict):
        return ["not_object_" + prefix]
    problems = []
    if stage.get("phase") != kind:
        problems.append("phase_mismatch_" + prefix)
    calls_ok = "calls" in stage and _is_nonnegative_int(stage.get("calls"))
    if "calls" not in stage:
        problems.append("missing_%s.calls" % prefix)
    elif not calls_ok:
        problems.append("not_nonnegative_int_%s.calls" % prefix)
    values_ok = True
    for field in UI_PROFILE_STAGE_VALUE_FIELDS:
        if field not in stage:
            problems.append("missing_%s.%s" % (prefix, field))
            values_ok = False
            continue
        value = stage[field]
        if not _is_finite_number(value):
            problems.append("not_number_%s.%s" % (prefix, field))
            values_ok = False
        elif value < 0:
            problems.append("negative_%s.%s" % (prefix, field))
            values_ok = False
    if "samples_truncated" not in stage:
        problems.append("missing_%s.samples_truncated" % prefix)
    elif not isinstance(stage["samples_truncated"], bool):
        problems.append("not_bool_%s.samples_truncated" % prefix)
    if calls_ok and values_ok:
        calls = int(stage["calls"])
        total = stage["total_us"]
        mean = stage["mean_us"]
        p50 = stage["p50_us"]
        p95 = stage["p95_us"]
        p99 = stage["p99_us"]
        max_us = stage["max_us"]
        if calls == 0:
            if any(v != 0 for v in (total, mean, p50, p95, p99, max_us)):
                problems.append("zero_calls_nonzero_values_" + prefix)
        else:
            if abs(mean * calls - total) > max(0.05, abs(float(total)) * 1e-6):
                problems.append("mean_total_mismatch_" + prefix)
            if not (0 <= p50 <= p95 <= p99 <= max_us):
                problems.append("percentile_order_" + prefix)
    return problems


def ui_profile_problems(doc):
    """校验 vfp-ui-profile-v1 导出 JSON；缺失字段或计数不自洽均返回问题，不以 0 兜底。"""
    if not isinstance(doc, dict):
        return ["profile_not_object"]
    problems = []
    if "schema" not in doc:
        problems.append("missing_schema")
    elif doc["schema"] != UI_PROFILE_SCHEMA:
        problems.append("schema_mismatch")
    if "dropped_pending" not in doc:
        problems.append("missing_dropped_pending")
    elif not _is_nonnegative_int(doc["dropped_pending"]):
        problems.append("not_nonnegative_int_dropped_pending")
    kinds = doc.get("kinds")
    if not isinstance(kinds, dict):
        problems.append("missing_kinds" if "kinds" not in doc else "kinds_not_object")
        return problems
    for kind in UI_PROFILE_KINDS:
        if kind not in kinds:
            problems.append("missing_kind_" + kind)
            continue
        entry = kinds[kind]
        if not isinstance(entry, dict):
            problems.append("not_object_kind_" + kind)
            continue
        for stage_name in ("latency", "handle"):
            if stage_name not in entry:
                problems.append("missing_%s.%s" % (kind, stage_name))
            else:
                problems.extend(_ui_stage_problems(kind, stage_name, entry[stage_name]))
        for field in ("orphans", "pending"):
            if field not in entry:
                problems.append("missing_%s.%s" % (kind, field))
            elif not _is_nonnegative_int(entry[field]):
                problems.append("not_nonnegative_int_%s.%s" % (kind, field))
        latency = entry.get("latency")
        handle = entry.get("handle")
        if (isinstance(latency, dict) and isinstance(handle, dict)
                and _is_nonnegative_int(latency.get("calls"))
                and _is_nonnegative_int(handle.get("calls"))
                and _is_nonnegative_int(entry.get("orphans"))
                and int(handle["calls"]) > int(latency["calls"]) + int(entry["orphans"])):
            problems.append("handle_exceeds_latency_and_orphans_" + kind)
    for name in sorted(kinds):
        if name not in UI_PROFILE_KINDS:
            problems.append("unknown_kind_" + name)
    return problems


def report_ui_profile(path):
    """校验并通过时打印各 kind 摘要；结构问题逐条打印为 finding。"""
    try:
        with open(path, "r", encoding="utf-8") as fh:
            doc = json.load(fh)
    except (OSError, ValueError) as exc:
        say("[UI-PROFILE] error=unreadable path=%s detail=%r" % (path, exc))
        say("[UI-PROFILE-INV] findings=1 verdict=RED")
        return 1
    problems = ui_profile_problems(doc)
    kinds = doc.get("kinds") if isinstance(doc, dict) else None
    if isinstance(kinds, dict):
        for kind in UI_PROFILE_KINDS:
            entry = kinds.get(kind)
            if not isinstance(entry, dict):
                continue
            latency = entry.get("latency") if isinstance(entry.get("latency"), dict) else {}
            handle = entry.get("handle") if isinstance(entry.get("handle"), dict) else {}
            say("[UI-PROFILE] kind=%s latency_calls=%s handle_calls=%s "
                "latency_mean_us=%s handle_mean_us=%s orphans=%s pending=%s"
                % (kind, latency.get("calls", "?"), handle.get("calls", "?"),
                   latency.get("mean_us", "?"), handle.get("mean_us", "?"),
                   entry.get("orphans", "?"), entry.get("pending", "?")))
    for problem in problems:
        say("[UI-PROFILE] finding=%s" % problem)
    say("[UI-PROFILE-INV] findings=%d verdict=%s"
        % (len(problems), "RED" if problems else "GREEN"))
    return 1 if problems else 0


def _valid_copy_stage(acc):
    if not isinstance(acc, dict):
        return False
    for field in COPY_FIELDS:
        if field not in acc or not _is_nonnegative_int(acc[field]):
            return False
    return True


def phase_profile_problems(phase_profile, expected_fixture=None):
    """校验本工具消费的 phase profile 字段；返回问题列表（空=完整）。

    缺失字段必须报问题，不能像旧实现那样用 .get(..., 0) 把“未采集”打印成 0。
    """
    if not isinstance(phase_profile, dict):
        return ["profile_not_object"]
    problems = []
    fixture = phase_profile.get("fixture")
    if not isinstance(fixture, str) or not fixture:
        problems.append("missing_fixture")
    elif fixture not in FIXTURES:
        problems.append("unknown_fixture")
    elif expected_fixture is not None and fixture != expected_fixture:
        problems.append("fixture_mismatch")
    if not isinstance(phase_profile.get("phases"), list):
        problems.append("missing_phases")
    copy = phase_profile.get("conversion_copy")
    if not isinstance(copy, dict):
        problems.append("missing_conversion_copy")
        return problems
    for stage in COPY_STAGES:
        if stage not in copy:
            problems.append("missing_" + stage)
            continue
        acc = copy[stage]
        if not isinstance(acc, dict):
            problems.append("not_object_" + stage)
            continue
        for field in COPY_FIELDS:
            if field not in acc:
                problems.append("missing_%s.%s" % (stage, field))
                continue
            v = acc[field]
            if not _is_finite_number(v):
                problems.append("not_number_%s.%s" % (stage, field))
            elif not _is_nonnegative_int(v):
                problems.append("not_nonnegative_int_%s.%s" % (stage, field))
    return problems


def selfcheck():
    good_nodes = {"读取图像": {"runs": 100, "mean_ms": 1.0, "max_ms": 5},
                  "延时": {"runs": 100, "mean_ms": 0.0, "max_ms": 0}}
    good = {"rounds": 100, "failed": 0, "cpu_ms": 1000, "cpu_ms_per_round": 10,
            "ms_per_round": 6.0, "rounds_per_s": 150.0, "nodes": good_nodes}
    base = BASELINE["arms"]["0"]
    problems = []
    if check(good, base):
        problems.append("healthy_set_red")
    cases = [
        ("reading_missing", None, base),
        ("rounds_too_few", dict(good, rounds=1), base),
        ("failed_rounds", dict(good, failed=1), base),
        ("cpu_not_sampled", dict(good, cpu_ms=0, cpu_ms_per_round=0), base),
        ("nodes_missing", dict(good, nodes={}), base),
        ("node_runs_below_rounds", dict(good, nodes={
            "读取图像": {"runs": 50, "mean_ms": 1.0, "max_ms": 5}}), base),
        ("ms_per_round_regressed", dict(good, ms_per_round=base["ms_per_round"] * 2), base),
        ("throughput_regressed", dict(good, rounds_per_s=base["rounds_per_s"] * 0.5), base),
        ("cpu_per_round_regressed", dict(good, cpu_ms_per_round=base["cpu_ms_per_round"] * 2), base),
    ]
    for name, row, baseline in cases:
        if name not in check(row, baseline):
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (gate did not fire)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    save_good = dict(good, nodes={"输出图像": {"runs": 100, "mean_ms": 2.0, "max_ms": 9}})
    if check(save_good, None, scenario="save", flows=1):
        problems.append("save_node_present_red")
        say("[SELFCHECK] case=save_node_present FAIL (unexpected verdict)")
    else:
        say("[SELFCHECK] case=save_node_present ok")
    if "save_node_missing" not in check(good, None, scenario="save", flows=1):
        problems.append("save_node_missing_dead")
        say("[SELFCHECK] case=save_node_missing FAIL (gate did not fire)")
    else:
        say("[SELFCHECK] case=save_node_missing ok")
    multi_good = dict(good, rounds=200, nodes={
        "延时": {"runs": 200, "mean_ms": 0.0, "max_ms": 0}})
    if check(multi_good, None, scenario="multi_flow", flows=2):
        problems.append("multi_flow_good_red")
        say("[SELFCHECK] case=multi_flow_good FAIL (unexpected verdict)")
    else:
        say("[SELFCHECK] case=multi_flow_good ok")
    if "node_runs_below_rounds" not in check(
            dict(good, rounds=200, nodes={"延时": {"runs": 100, "mean_ms": 0.0, "max_ms": 0}}),
            None, scenario="multi_flow", flows=2):
        problems.append("multi_flow_runs_dead")
        say("[SELFCHECK] case=multi_flow_runs FAIL (gate did not fire)")
    else:
        say("[SELFCHECK] case=multi_flow_runs ok")
    good_copy = {"phases": [], "fixture": DEFAULT_FIXTURE,
                 "conversion_copy": {stage: {"allocations": 2, "allocated_bytes": 100,
                                             "copied_bytes": 100, "calls": 2}
                                     for stage in COPY_STAGES}}
    copy_cases = [
        ("copy_complete", good_copy, False),
        ("copy_missing_object", {"phases": []}, True),
        ("copy_missing_stage", {"phases": [], "conversion_copy": {
            stage: {"allocations": 1, "allocated_bytes": 1, "copied_bytes": 1, "calls": 1}
            for stage in COPY_STAGES[1:]}}, True),
        ("copy_missing_field", {"phases": [], "conversion_copy": dict(
            good_copy["conversion_copy"],
            image_to_mat_copy={"allocations": 1, "allocated_bytes": 1})}, True),
        ("copy_negative", {"phases": [], "conversion_copy": dict(
            good_copy["conversion_copy"],
            image_to_mat_copy={"allocations": -1, "allocated_bytes": 1, "copied_bytes": 1})}, True),
        ("copy_float_count", {"phases": [], "conversion_copy": dict(
            good_copy["conversion_copy"],
            image_to_mat_copy={"allocations": 1.5, "allocated_bytes": 1, "copied_bytes": 1})}, True),
        ("copy_huge_int", {"phases": [], "conversion_copy": dict(
            good_copy["conversion_copy"],
            image_to_mat_copy={"allocations": 1, "allocated_bytes": 10 ** 400, "copied_bytes": 1})}, True),
    ]
    for name, profile, want_problem in copy_cases:
        if bool(phase_profile_problems(profile)) != want_problem:
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (unexpected verdict)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    fixture_only = {"phases": [], "conversion_copy": good_copy["conversion_copy"]}
    fixture_cases = [
        ("fixture_missing", fixture_only, None, True),
        ("fixture_unknown", dict(good_copy, fixture="color_4mp"), None, True),
        ("fixture_mismatch", good_copy, "color_5mp", True),
        ("fixture_match", good_copy, DEFAULT_FIXTURE, False),
    ]
    for name, profile, expected_fixture, want_problem in fixture_cases:
        if bool(phase_profile_problems(profile, expected_fixture)) != want_problem:
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (unexpected verdict)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    fixture_line_cases = [
        ("fixture_line_missing", "BENCH-RESULT rounds=1\n", DEFAULT_FIXTURE, True),
        ("fixture_line_mismatch",
         "BENCH-RESULT rounds=1\nBENCH-FIXTURE fixture=gray_640x480\n",
         "color_5mp", True),
        ("fixture_line_match",
         "BENCH-RESULT rounds=1\nBENCH-FIXTURE fixture=color_5mp\n",
         "color_5mp", False),
    ]
    for name, text, expected_fixture, want_problem in fixture_line_cases:
        if bool(fixture_line_problem(text, expected_fixture)) != want_problem:
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (unexpected verdict)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    scenario_line_cases = [
        ("scenario_line_missing", "BENCH-RESULT rounds=1\n", "save", 1, True),
        ("scenario_line_mismatch",
         "BENCH-RESULT rounds=1\nBENCH-SCENARIO scenario=no_save flows=1\n",
         "save", 1, True),
        ("scenario_line_flows_mismatch",
         "BENCH-RESULT rounds=1\nBENCH-SCENARIO scenario=multi_flow flows=2\n",
         "multi_flow", 3, True),
        ("scenario_line_match",
         "BENCH-RESULT rounds=1\nBENCH-SCENARIO scenario=multi_flow flows=2\n",
         "multi_flow", 2, False),
    ]
    for name, text, expected_scenario, expected_flows, want_problem in scenario_line_cases:
        if bool(scenario_line_problem(text, expected_scenario, expected_flows)) != want_problem:
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (unexpected verdict)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    cadence_good = ("BENCH-CADENCE samples=100 p50_ms=120 p95_ms=150 p99_ms=180 max_ms=210 "
                    "mean_ms=125.500 std_ms=12.300 flows_rounds=50/50\n")
    cadence_cases = [
        ("cadence_missing", "BENCH-RESULT rounds=100\n", 100, 2, True),
        ("cadence_incomplete",
         "BENCH-CADENCE samples=100 p50_ms=120 p95_ms=150 p99_ms=180 max_ms=210\n",
         100, 2, True),
        ("cadence_samples_mismatch",
         cadence_good.replace("samples=100", "samples=99"), 100, 2, True),
        ("cadence_order_broken",
         cadence_good.replace("p95_ms=150", "p95_ms=190"), 100, 2, True),
        ("cadence_flows_count",
         cadence_good.replace("flows_rounds=50/50", "flows_rounds=100"), 100, 2, True),
        ("cadence_flows_sum",
         cadence_good.replace("flows_rounds=50/50", "flows_rounds=50/49"), 100, 2, True),
        ("cadence_good", cadence_good, 100, 2, False),
    ]
    for name, text, rounds, flows, want_problem in cadence_cases:
        if bool(cadence_line_problem(text, rounds, flows)) != want_problem:
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (unexpected verdict)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    node_text = ("BENCH-NODE name=Blob分析 runs=12 mean_ms=74.50 max_ms=84\n"
                 "BENCH-NODE name=延时 runs=12 mean_ms=0.00 max_ms=0\n")
    if parse_nodes(node_text) != {
            "Blob分析": {"runs": 12, "mean_ms": 74.5, "max_ms": 84},
            "延时": {"runs": 12, "mean_ms": 0.0, "max_ms": 0}}:
        problems.append("node_parse_mismatch")
        say("[SELFCHECK] case=node_parse FAIL (unexpected parse result)")
    else:
        say("[SELFCHECK] case=node_parse ok")
    if parse_nodes("BENCH-NODE name=Blob分析 runs=12 mean_ms=74.50\n"):
        problems.append("node_parse_incomplete_accepted")
        say("[SELFCHECK] case=node_parse_incomplete FAIL (incomplete line accepted)")
    else:
        say("[SELFCHECK] case=node_parse_incomplete ok")
    baseline_cases = [
        ("baseline_gray_default", "gray_640x480", "no_save", 1, True),
        ("baseline_gray_save_none", "gray_640x480", "save", 1, False),
        ("baseline_5mp_no_save", "color_5mp", "no_save", 1, True),
        ("baseline_5mp_save", "color_5mp", "save", 1, True),
        ("baseline_5mp_multi_flow", "color_5mp", "multi_flow", 2, True),
        ("baseline_5mp_multi_flow_wrong_flows", "color_5mp", "multi_flow", 3, False),
        ("baseline_5mp_no_save_wrong_flows", "color_5mp", "no_save", 2, False),
    ]
    for name, fixture, scenario, flows, want in baseline_cases:
        if (baseline_arms(fixture, scenario, flows) is not None) != want:
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (unexpected baseline selection)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    def ui_stage(kind, calls=0, total_us=0, mean_us=0.0, p50_us=0, p95_us=0,
                 p99_us=0, max_us=0, truncated=False):
        return {"phase": kind, "calls": calls, "total_us": total_us,
                "mean_us": mean_us, "p50_us": p50_us, "p95_us": p95_us,
                "p99_us": p99_us, "max_us": max_us,
                "samples_truncated": truncated}

    ui_good = {
        "schema": UI_PROFILE_SCHEMA,
        "dropped_pending": 0,
        "kinds": {
            kind: {"latency": ui_stage(kind), "handle": ui_stage(kind),
                   "orphans": 0, "pending": 0}
            for kind in UI_PROFILE_KINDS
        },
    }
    ui_good["kinds"]["nodeExecuted"] = {
        "latency": ui_stage("nodeExecuted", 2, 100, 50.0, 40, 90, 90, 90),
        "handle": ui_stage("nodeExecuted", 1, 20, 20.0, 20, 20, 20, 20),
        "orphans": 1,
        "pending": 0,
    }

    def ui_bad(mutate):
        doc = copy.deepcopy(ui_good)
        mutate(doc)
        return doc

    ui_cases = [
        ("ui_profile_good", ui_good, False),
        ("ui_schema_missing", ui_bad(lambda d: d.pop("schema")), True),
        ("ui_schema_mismatch", ui_bad(lambda d: d.update({"schema": "v0"})), True),
        ("ui_missing_kind", ui_bad(lambda d: d["kinds"].pop("imageReady")), True),
        ("ui_unknown_kind", ui_bad(lambda d: d["kinds"].update(
            {"nodeExecutionStarted": {}})), True),
        ("ui_missing_stage", ui_bad(lambda d: d["kinds"]["nodeExecuted"].pop("handle")), True),
        ("ui_missing_field", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"]["latency"].pop("p95_us")), True),
        ("ui_negative_count", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"].update({"pending": -1})), True),
        ("ui_float_count", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"].update({"orphans": 1.5})), True),
        ("ui_bool_count", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"].update({"pending": True})), True),
        ("ui_nan_value", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"]["latency"].update(
                {"mean_us": float("nan")})), True),
        ("ui_mean_mismatch", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"]["latency"].update({"mean_us": 99.0})), True),
        ("ui_percentile_order", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"]["latency"].update({"p95_us": 100})), True),
        ("ui_empty_nonzero", ui_bad(
            lambda d: d["kinds"]["imageReady"]["latency"].update({"max_us": 3})), True),
        ("ui_handle_exceeds", ui_bad(lambda d: d["kinds"]["nodeExecuted"].update({
            "latency": ui_stage("nodeExecuted", 2, 100, 50.0, 40, 90, 90, 90),
            "handle": ui_stage("nodeExecuted", 3, 60, 20.0, 20, 20, 20, 20),
            "orphans": 0,
        })), True),
        ("ui_huge_int", ui_bad(
            lambda d: d["kinds"]["nodeExecuted"]["latency"].update({"calls": 10 ** 400})), True),
    ]
    for name, profile, want_problem in ui_cases:
        if bool(ui_profile_problems(profile)) != want_problem:
            problems.append(name + "_dead")
            say("[SELFCHECK] case=%s FAIL (unexpected verdict)" % name)
        else:
            say("[SELFCHECK] case=%s ok" % name)
    say("[SELFCHECK-INV] problems=%d verdict=%s" % (len(problems), "RED" if problems else "GREEN"))
    return 1 if problems else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=8)
    ap.add_argument("--exe", default=os.path.join(REPO, "build", "bin", "Release", "soak_test.exe"))
    ap.add_argument("--log-dir", default=os.path.join(REPO, "build", "u44_probe", "pipeline_bench"))
    ap.add_argument("--json", default="")
    ap.add_argument("--selfcheck", action="store_true")
    ap.add_argument("--ui-profile", default="", metavar="PATH",
                    help="校验 MainWindowPlanUiTest 导出的 vfp-ui-profile-v1 JSON 并输出各 kind 摘要；"
                         "不运行流水线基准")
    ap.add_argument("--emit-baseline", action="store_true")
    ap.add_argument("--phases", action="store_true",
                    help="采集 OP-070 分段耗时并写入每臂 phase_profile_db*.json")
    ap.add_argument("--warmup-ms", type=int, default=1000,
                    help="OP-070 冷热态：预热毫秒数（默认 1000=热态；0=冷态，首轮懒初始化也采集）；"
                         "非默认值不套用冻结热态基线，仅做结构校验与画像读数")
    ap.add_argument("--plan-driven", action="store_true",
                    help="OP-070：开启计划模式执行（量出 plan_compile 每轮编译开销）；"
                         "与默认冻结基线不可比，只做结构校验与画像读数")
    ap.add_argument("--fixture", choices=sorted(FIXTURES), default=DEFAULT_FIXTURE,
                    help="OP-070：基准夹具（默认 gray_640x480 对应冻结基线；color_5mp 为 "
                         "2448x2048 三通道全链路，WS-25 三场景各自有冻结基线）")
    ap.add_argument("--scenario", choices=list(SCENARIOS), default=DEFAULT_SCENARIO,
                    help="WS-25：基准场景（no_save 无存图 / save 存图 / multi_flow 多流程；"
                         "默认 no_save 对应既有冻结基线）")
    ap.add_argument("--flows", type=int, default=None,
                    help="WS-25：并发流程数（multi_flow 默认 2，其余场景固定 1；"
                         "非默认流程数不套用冻结基线）")
    args = ap.parse_args()

    if args.selfcheck:
        return selfcheck()
    if args.ui_profile:
        return report_ui_profile(args.ui_profile)
    if args.emit_baseline:
        say("[PB] --emit-baseline is intentional: edit BASELINE in this file with a dated reason.")
        return 2

    flows = args.flows if args.flows is not None else SCENARIO_DEFAULT_FLOWS[args.scenario]
    if flows < 1 or flows > MAX_FLOWS:
        say("[PB] invalid --flows %d (must be 1..%d)" % (flows, MAX_FLOWS))
        return 2
    if args.scenario == "multi_flow" and flows < 2:
        say("[PB] invalid --flows %d for scenario multi_flow (must be >= 2)" % flows)
        return 2
    if args.scenario != "multi_flow" and flows != 1:
        say("[PB] invalid --flows %d for scenario %s (must be 1)" % (flows, args.scenario))
        return 2

    all_findings = []
    rows = {}
    arms_baseline = baseline_arms(args.fixture, args.scenario, flows)
    use_baseline = (args.warmup_ms == 1000 and not args.plan_driven
                    and arms_baseline is not None)
    if not use_baseline:
        say("[PB] fixture=%s scenario=%s flows=%d warmup_ms=%d plan_driven=%d: 跳过冻结热态基线对照，"
            "仅采集画像与结构校验"
            % (args.fixture, args.scenario, flows, args.warmup_ms,
               1 if args.plan_driven else 0))
    for arm in ("0", "1"):
        row, err = run_arm(args.exe, args.seconds, arm == "1", args.log_dir,
                           phases=args.phases, warmup_ms=args.warmup_ms,
                           plan_driven=args.plan_driven, fixture=args.fixture,
                           scenario=args.scenario, flows=flows)
        if err:
            say("[PB] arm=%s error=%s" % (arm, err))
        if row:
            rows[arm] = row
            say("[PB] arm=%s db=%s fixture=%s scenario=%s flows=%d warmup_ms=%d plan_driven=%d rounds=%d "
                "rounds_per_s=%.2f ms_per_round=%.3f cpu_ms_per_round=%.3f"
                % (arm, row["db"], row["fixture"], row["scenario"], row["flows"],
                   args.warmup_ms, 1 if args.plan_driven else 0,
                   row["rounds"], row["rounds_per_s"], row["ms_per_round"],
                   row["cpu_ms_per_round"]))
            for name in sorted(row.get("nodes") or {}):
                node = row["nodes"][name]
                say("[NODE] db=%s %-12s runs=%d mean_ms=%.2f max_ms=%d"
                    % (arm, name, node["runs"], node["mean_ms"], node["max_ms"]))
            cadence = row.get("cadence")
            if cadence:
                say("[CADENCE] db=%s samples=%d p50_ms=%d p95_ms=%d p99_ms=%d max_ms=%d "
                    "mean_ms=%.3f std_ms=%.3f flows_rounds=%s"
                    % (arm, cadence["samples"], cadence["p50_ms"], cadence["p95_ms"],
                       cadence["p99_ms"], cadence["max_ms"], cadence["mean_ms"],
                       cadence["std_ms"],
                       "/".join(str(x) for x in cadence["flows_rounds"])))
            if args.phases and "phase_profile" in row:
                profile = row["phase_profile"]
                for problem in phase_profile_problems(profile, args.fixture):
                    say("[PROFILE] db=%s INVALID %s" % (arm, problem))
                    all_findings.append("db%s:phase_profile_%s" % (arm, problem))
                phases = profile.get("phases") if isinstance(profile, dict) else None
                for phase in phases if isinstance(phases, list) else []:
                    if not isinstance(phase, dict):
                        continue
                    if not all(k in phase for k in ("phase", "calls", "mean_us", "p50_us",
                                                    "p95_us", "p99_us", "max_us",
                                                    "samples_truncated")):
                        continue
                    say("[PHASE] db=%s %-18s calls=%d mean=%.0fus p50=%dus p95=%dus "
                        "p99=%dus max=%dus truncated=%s"
                        % (arm, phase["phase"], phase["calls"], phase["mean_us"],
                           phase["p50_us"], phase["p95_us"], phase["p99_us"],
                           phase["max_us"], phase["samples_truncated"]))
                copy_accounting = profile.get("conversion_copy") if isinstance(profile, dict) else None
                for name in sorted(copy_accounting) if isinstance(copy_accounting, dict) else []:
                    acc = copy_accounting[name]
                    if not _valid_copy_stage(acc):
                        continue
                    say("[COPY]  db=%s %-22s allocations=%d allocated_bytes=%d copied_bytes=%d calls=%d"
                        % (arm, name, int(acc["allocations"]),
                           int(acc["allocated_bytes"]), int(acc["copied_bytes"]),
                           int(acc["calls"])))
        baseline = arms_baseline.get(arm) if use_baseline else None
        findings = check(row, baseline, scenario=args.scenario, flows=flows)
        for f in findings:
            all_findings.append("db%s:%s" % (arm, f))
            say("[PB] finding=db%s:%s" % (arm, f))

    if args.json:
        with open(args.json, "w", encoding="utf-8") as fh:
            json.dump({"baseline": BASELINE, "fixture": args.fixture,
                       "scenario": args.scenario, "flows": flows,
                       "warmup_ms": args.warmup_ms,
                       "plan_driven": bool(args.plan_driven),
                       "baseline_applied": bool(use_baseline),
                       "rows": rows, "findings": all_findings},
                      fh, ensure_ascii=False, indent=2)

    say("[PB-INV] findings=%d verdict=%s" % (len(all_findings), "RED" if all_findings else "GREEN"))
    return 1 if all_findings else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        say("[PB] tool error: %r" % exc)
        sys.exit(2)
