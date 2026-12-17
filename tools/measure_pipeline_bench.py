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

退出码：0=GREEN，1=RED，2=工具自身异常。
"""
import argparse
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

# Re-frozen 2026-11-27 AG1：同机同口径（640x480 合成图、6 节点链、满速、预热 1s、
# 窗口 8s），DB 两臂分别取一次实测。重冻必须人工审阅并保持日期/原因注释。
BASELINE = {
    "date": "2026-11-27",
    "reason": "AG1 首次冻结：端到端流水线基准（无相机/含 DB 两臂），只拦相对回归",
    "arms": {
        "0": {"rounds_per_s": 144.65, "ms_per_round": 6.390,
              "cpu_ms_per_round": 14.751},
        "1": {"rounds_per_s": 134.82, "ms_per_round": 6.891,
              "cpu_ms_per_round": 15.133},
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


def run_arm(exe, seconds, with_db, log_dir, phases=False, warmup_ms=1000, plan_driven=False,
            fixture=DEFAULT_FIXTURE):
    if fixture not in FIXTURES:
        return None, "unknown fixture: %s (db=%d)" % (fixture, with_db)
    os.makedirs(log_dir, exist_ok=True)
    report = os.path.join(log_dir, "pipeline_bench_db%d.txt" % with_db)
    env = os.environ.copy()
    env["VFP_BENCH_SECONDS"] = str(seconds)
    env["VFP_BENCH_DB"] = "1" if with_db else "0"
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
    phase_json = os.path.join(log_dir, "phase_profile_db%d.json" % with_db)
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
    out = os.path.join(log_dir, "pipeline_bench_db%d.log" % with_db)
    cmd = [exe, "-maxwarnings", "10000", "-o", out + ",txt", "testPipelineBench"]
    try:
        p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=seconds * 4 + 240)
    except FileNotFoundError:
        return None, "bench exe not found: %s" % exe
    except subprocess.TimeoutExpired:
        return None, "bench timed out (db=%d)" % with_db
    text = p.stdout.decode("utf-8", "replace")
    if os.path.isfile(report):
        with open(report, "r", encoding="utf-8", errors="replace") as fh:
            text += "\n" + fh.read()
    if p.returncode != 0:
        return None, "bench exit %d (db=%d)" % (p.returncode, with_db)
    row = parse_reading(text)
    if row is None:
        return None, "BENCH-RESULT missing/incomplete (db=%d)" % with_db
    fixture_problem = fixture_line_problem(text, fixture)
    if fixture_problem:
        return None, "%s (db=%d)" % (fixture_problem, with_db)
    row["fixture"] = parse_fixture(text)
    if phases:
        if not os.path.isfile(phase_json):
            return None, "phase profile JSON missing (db=%d)" % with_db
        try:
            with open(phase_json, "r", encoding="utf-8") as fh:
                row["phase_profile"] = json.load(fh)
        except (OSError, ValueError) as exc:
            return None, "phase profile unreadable (db=%d): %r" % (with_db, exc)
    return row, ""


def check(row, baseline):
    findings = []
    if row is None:
        return ["reading_missing"]
    if row["rounds"] < 3:
        findings.append("rounds_too_few")
    if row["failed"] != 0:
        findings.append("failed_rounds")
    if row["cpu_ms"] <= 0 or row["cpu_ms_per_round"] <= 0:
        findings.append("cpu_not_sampled")
    if baseline:
        if row["ms_per_round"] > baseline["ms_per_round"] * MAX_MS_PER_ROUND_RATIO:
            findings.append("ms_per_round_regressed")
        if row["rounds_per_s"] < baseline["rounds_per_s"] * MIN_ROUNDS_PER_S_RATIO:
            findings.append("throughput_regressed")
        if row["cpu_ms_per_round"] > baseline["cpu_ms_per_round"] * MAX_CPU_PER_ROUND_RATIO:
            findings.append("cpu_per_round_regressed")
    return findings


COPY_STAGES = ("himage_to_mat_copy", "mat_to_himage_split", "mat_to_himage_gen")
COPY_FIELDS = ("allocations", "allocated_bytes", "copied_bytes")


def _valid_copy_stage(acc):
    if not isinstance(acc, dict):
        return False
    for field in COPY_FIELDS:
        if field not in acc:
            return False
        v = acc[field]
        if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v):
            return False
        if float(v) != int(v) or v < 0:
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
            if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v):
                problems.append("not_number_%s.%s" % (stage, field))
            elif float(v) != int(v) or v < 0:
                problems.append("not_nonnegative_int_%s.%s" % (stage, field))
    return problems


def selfcheck():
    good = {"rounds": 100, "failed": 0, "cpu_ms": 1000, "cpu_ms_per_round": 10,
            "ms_per_round": 6.0, "rounds_per_s": 150.0}
    base = BASELINE["arms"]["0"]
    problems = []
    if check(good, base):
        problems.append("healthy_set_red")
    cases = [
        ("reading_missing", None, base),
        ("rounds_too_few", dict(good, rounds=1), base),
        ("failed_rounds", dict(good, failed=1), base),
        ("cpu_not_sampled", dict(good, cpu_ms=0, cpu_ms_per_round=0), base),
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
    good_copy = {"phases": [], "fixture": DEFAULT_FIXTURE,
                 "conversion_copy": {stage: {"allocations": 2, "allocated_bytes": 100,
                                             "copied_bytes": 100}
                                     for stage in COPY_STAGES}}
    copy_cases = [
        ("copy_complete", good_copy, False),
        ("copy_missing_object", {"phases": []}, True),
        ("copy_missing_stage", {"phases": [], "conversion_copy": {
            stage: {"allocations": 1, "allocated_bytes": 1, "copied_bytes": 1}
            for stage in COPY_STAGES[:2]}}, True),
        ("copy_missing_field", {"phases": [], "conversion_copy": dict(
            good_copy["conversion_copy"],
            himage_to_mat_copy={"allocations": 1, "allocated_bytes": 1})}, True),
        ("copy_negative", {"phases": [], "conversion_copy": dict(
            good_copy["conversion_copy"],
            himage_to_mat_copy={"allocations": -1, "allocated_bytes": 1, "copied_bytes": 1})}, True),
        ("copy_float_count", {"phases": [], "conversion_copy": dict(
            good_copy["conversion_copy"],
            himage_to_mat_copy={"allocations": 1.5, "allocated_bytes": 1, "copied_bytes": 1})}, True),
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
    say("[SELFCHECK-INV] problems=%d verdict=%s" % (len(problems), "RED" if problems else "GREEN"))
    return 1 if problems else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=8)
    ap.add_argument("--exe", default=os.path.join(REPO, "build", "bin", "Release", "soak_test.exe"))
    ap.add_argument("--log-dir", default=os.path.join(REPO, "build", "u44_probe", "pipeline_bench"))
    ap.add_argument("--json", default="")
    ap.add_argument("--selfcheck", action="store_true")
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
                         "2448x2048 三通道全链路，不套用冻结基线，仅做结构校验与画像读数）")
    args = ap.parse_args()

    if args.selfcheck:
        return selfcheck()
    if args.emit_baseline:
        say("[PB] --emit-baseline is intentional: edit BASELINE in this file with a dated reason.")
        return 2

    all_findings = []
    rows = {}
    use_baseline = (args.fixture == DEFAULT_FIXTURE and args.warmup_ms == 1000
                    and not args.plan_driven)
    if not use_baseline:
        say("[PB] fixture=%s warmup_ms=%d plan_driven=%d: 跳过冻结热态基线对照，"
            "仅采集画像与结构校验"
            % (args.fixture, args.warmup_ms, 1 if args.plan_driven else 0))
    for arm in ("0", "1"):
        row, err = run_arm(args.exe, args.seconds, arm == "1", args.log_dir,
                           phases=args.phases, warmup_ms=args.warmup_ms,
                           plan_driven=args.plan_driven, fixture=args.fixture)
        if err:
            say("[PB] arm=%s error=%s" % (arm, err))
        if row:
            rows[arm] = row
            say("[PB] arm=%s db=%s fixture=%s warmup_ms=%d plan_driven=%d rounds=%d "
                "rounds_per_s=%.2f ms_per_round=%.3f cpu_ms_per_round=%.3f"
                % (arm, row["db"], row["fixture"], args.warmup_ms, 1 if args.plan_driven else 0,
                   row["rounds"], row["rounds_per_s"], row["ms_per_round"],
                   row["cpu_ms_per_round"]))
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
                    say("[COPY]  db=%s %-22s allocations=%d allocated_bytes=%d copied_bytes=%d"
                        % (arm, name, int(acc["allocations"]),
                           int(acc["allocated_bytes"]), int(acc["copied_bytes"])))
        baseline = BASELINE["arms"].get(arm) if use_baseline else None
        findings = check(row, baseline)
        for f in findings:
            all_findings.append("db%s:%s" % (arm, f))
            say("[PB] finding=db%s:%s" % (arm, f))

    if args.json:
        with open(args.json, "w", encoding="utf-8") as fh:
            json.dump({"baseline": BASELINE, "fixture": args.fixture,
                       "warmup_ms": args.warmup_ms,
                       "plan_driven": bool(args.plan_driven),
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
