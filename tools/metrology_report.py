#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""真机计量记录分析（CAP-08 E3 / docs/真机计量方案-CAP08-E3.md §4-§5）。

读取按方案 §4 字段落盘的 CSV（每行一条测量），按实验项 M-1..M-11 计算偏差 / 重复性 /
线性 / 漂移 / 节拍分位，并按方案 §3 的建议判据给出 PASS / FAIL / INFO。

用法：
    python tools/metrology_report.py --csv metrology.csv [--pixel-size-um 5.0]
                                     [--tolerance-mm 0.05] [--cycle-ms 200]
                                     [--json report.json]
    python tools/metrology_report.py --selftest

退出码：0 = 全部有判据的实验项 PASS；1 = 有 FAIL；2 = 输入错误（缺列/空文件/解析失败）。

判据换算（方案 §3 的数字按 5 µm/px 写；这里按 --pixel-size-um 等比换算，不写死）：
    M-1 标定重投影   mean(residual_px) <= 0.15 px 且 max <= 0.3 px
    M-2 像素→mm 偏差 |bias| <= min(tolerance/10, 0.4 px × 像素尺寸)
    M-3 静态重复性   sigma <= 0.02 px × 像素尺寸
    M-4 再现性       组间均值 %GRR <= 10% 或 组间均值极差 <= 2×组内 sigma
    M-5 线性         |斜率-1| <= 0.005 且 最大残差 <= tolerance/10
    M-6 零漂         全程极差 <= tolerance/5
    M-7 畸变残差     9 区均值极差 <= 0.4 px × 像素尺寸
    M-8 圆/角度      sigma <= 0.05 px × 像素尺寸 且 |bias| <= (0.4+0.2) px × 像素尺寸
                     （0.2 px 为最小外接圆包络偏置的允许量，见离线基线 §5）
    M-9 模板位姿     sigma <= 0.1 px × 像素尺寸
    M-10 节拍        P99 <= 0.8 × --cycle-ms（未给 --cycle-ms 时只报读数 INFO）
    M-11 稳定性      0 条 fail
"""
from __future__ import annotations

import argparse
import csv
import json
import math
import os
import statistics
import sys
import tempfile

REQUIRED_COLUMNS = [
    "run_id", "experiment", "datetime", "operator", "scheme_version", "camera_sn",
    "lens_sn", "lighting", "temperature_c", "humidity_pct", "calibration_id",
    "workpiece_id", "nominal_mm", "measured_mm", "residual_px", "edge_count",
    "score", "elapsed_ms", "pass_fail", "note",
]

FAIL_WORDS = {"fail", "failed", "ng", "false", "0", "no"}


def _num(text):
    if text is None:
        return None
    text = str(text).strip()
    if text == "":
        return None
    try:
        value = float(text)
    except ValueError:
        return None
    if not math.isfinite(value):
        return None
    return value


def _percentile(values, p):
    """最近秩百分位（nearest-rank）：与离线基线/性能门同一口径，不插值。"""
    if not values:
        return None
    ordered = sorted(values)
    rank = int(math.ceil(p / 100.0 * len(ordered)))
    rank = max(1, min(len(ordered), rank))
    return ordered[rank - 1]


def _sigma(values):
    if len(values) < 2:
        return 0.0
    return statistics.stdev(values)


def _mean(values):
    return sum(values) / len(values) if values else 0.0


def _linear_fit(xs, ys):
    n = len(xs)
    if n < 2:
        return None
    sx = sum(xs)
    sy = sum(ys)
    sxx = sum(x * x for x in xs)
    sxy = sum(x * y for x, y in zip(xs, ys))
    denom = n * sxx - sx * sx
    if abs(denom) < 1e-15:
        return None
    slope = (n * sxy - sx * sy) / denom
    intercept = (sy - slope * sx) / n
    return slope, intercept


def analyze(rows, pixel_size_um=5.0, tolerance_mm=0.05, cycle_ms=None):
    """rows: list[dict]（CSV 行）。返回 (results, verdict)。"""
    px_mm = pixel_size_um / 1000.0
    by_exp = {}
    for row in rows:
        exp = (row.get("experiment") or "").strip().upper()
        if exp:
            by_exp.setdefault(exp, []).append(row)

    results = []

    def add(exp, name, reading, verdict, detail):
        results.append({"experiment": exp, "metric": name, "reading": reading,
                        "verdict": verdict, "detail": detail})

    def measured(exp_rows):
        return [v for v in (_num(r.get("measured_mm")) for r in exp_rows) if v is not None]

    def nominal(exp_rows):
        return [v for v in (_num(r.get("nominal_mm")) for r in exp_rows) if v is not None]

    # ---- M-1 标定重投影 -------------------------------------------------
    if "M-1" in by_exp:
        res = [v for v in (_num(r.get("residual_px")) for r in by_exp["M-1"]) if v is not None]
        if res:
            mean_v = _mean(res)
            max_v = max(res)
            ok = mean_v <= 0.15 and max_v <= 0.3
            add("M-1", "reprojection_px", {"mean": round(mean_v, 4), "max": round(max_v, 4), "n": len(res)},
                "PASS" if ok else "FAIL", "mean <= 0.15 px and max <= 0.3 px")

    # ---- M-2 像素→mm 偏差 ------------------------------------------------
    if "M-2" in by_exp:
        rows2 = by_exp["M-2"]
        diffs = []
        for r in rows2:
            m = _num(r.get("measured_mm"))
            n = _num(r.get("nominal_mm"))
            if m is not None and n is not None:
                diffs.append(m - n)
        if diffs:
            bias = _mean(diffs)
            limit = min(tolerance_mm / 10.0, 0.4 * px_mm)
            ok = abs(bias) <= limit
            add("M-2", "bias_mm", {"bias": round(bias, 6), "sigma": round(_sigma(diffs), 6),
                                   "max_abs": round(max(abs(d) for d in diffs), 6), "n": len(diffs)},
                "PASS" if ok else "FAIL", "|bias| <= %.6f mm (min(tol/10, 0.4 px))" % limit)

    # ---- M-3 静态重复性 --------------------------------------------------
    if "M-3" in by_exp:
        vals = measured(by_exp["M-3"])
        if len(vals) >= 2:
            sigma = _sigma(vals)
            limit = 0.02 * px_mm
            ok = sigma <= limit
            add("M-3", "sigma_mm", {"sigma": round(sigma, 6), "sigma_px": round(sigma / px_mm, 4),
                                    "n": len(vals)},
                "PASS" if ok else "FAIL", "sigma <= %.6f mm (0.02 px)" % limit)

    # ---- M-4 再现性（按 workpiece_id 分组；空则用 note） -------------------
    if "M-4" in by_exp:
        groups = {}
        for r in by_exp["M-4"]:
            m = _num(r.get("measured_mm"))
            if m is None:
                continue
            key = (r.get("workpiece_id") or "").strip() or (r.get("note") or "").strip() or "all"
            groups.setdefault(key, []).append(m)
        if len(groups) >= 2:
            means = [_mean(v) for v in groups.values()]
            within = [_sigma(v) for v in groups.values() if len(v) >= 2]
            sigma_within = _mean(within) if within else 0.0
            spread = max(means) - min(means)
            sigma_between = _sigma(means)
            grr_pct = 100.0 * sigma_between / tolerance_mm if tolerance_mm > 0 else float("inf")
            ok = grr_pct <= 10.0 or spread <= 2.0 * sigma_within
            add("M-4", "reproducibility", {"groups": len(groups), "spread_mm": round(spread, 6),
                                           "sigma_between_mm": round(sigma_between, 6),
                                           "sigma_within_mm": round(sigma_within, 6),
                                           "grr_pct": round(grr_pct, 2)},
                "PASS" if ok else "FAIL", "%GRR <= 10% or spread <= 2*sigma_within")

    # ---- M-5 线性 --------------------------------------------------------
    if "M-5" in by_exp:
        xs, ys = [], []
        for r in by_exp["M-5"]:
            n = _num(r.get("nominal_mm"))
            m = _num(r.get("measured_mm"))
            if n is not None and m is not None:
                xs.append(n)
                ys.append(m)
        fit = _linear_fit(xs, ys)
        if fit:
            slope, intercept = fit
            max_res = max(abs(y - (slope * x + intercept)) for x, y in zip(xs, ys))
            limit = tolerance_mm / 10.0
            ok = abs(slope - 1.0) <= 0.005 and max_res <= limit
            add("M-5", "linearity", {"slope": round(slope, 6), "intercept_mm": round(intercept, 6),
                                     "max_residual_mm": round(max_res, 6), "n": len(xs)},
                "PASS" if ok else "FAIL", "|slope-1| <= 0.005 and max residual <= %.6f mm" % limit)

    # ---- M-6 零漂 --------------------------------------------------------
    if "M-6" in by_exp:
        ordered = sorted(by_exp["M-6"], key=lambda r: (r.get("datetime") or ""))
        vals = [v for v in (_num(r.get("measured_mm")) for r in ordered) if v is not None]
        if len(vals) >= 2:
            drift = max(vals) - min(vals)
            limit = tolerance_mm / 5.0
            ok = drift <= limit
            add("M-6", "drift_mm", {"drift": round(drift, 6), "n": len(vals)},
                "PASS" if ok else "FAIL", "drift <= %.6f mm (tol/5)" % limit)

    # ---- M-7 畸变残差（按 note 或 workpiece_id 分区） ----------------------
    if "M-7" in by_exp:
        zones = {}
        for r in by_exp["M-7"]:
            m = _num(r.get("measured_mm"))
            if m is None:
                continue
            key = (r.get("note") or "").strip() or (r.get("workpiece_id") or "").strip() or "all"
            zones.setdefault(key, []).append(m)
        if len(zones) >= 2:
            means = [_mean(v) for v in zones.values()]
            spread = max(means) - min(means)
            limit = 0.4 * px_mm
            ok = spread <= limit
            add("M-7", "zone_spread_mm", {"zones": len(zones), "spread_mm": round(spread, 6)},
                "PASS" if ok else "FAIL", "zone spread <= %.6f mm (0.4 px)" % limit)

    # ---- M-8 圆/角度 -----------------------------------------------------
    if "M-8" in by_exp:
        rows8 = by_exp["M-8"]
        vals = measured(rows8)
        diffs = []
        for r in rows8:
            m = _num(r.get("measured_mm"))
            n = _num(r.get("nominal_mm"))
            if m is not None and n is not None:
                diffs.append(m - n)
        if len(vals) >= 2 and diffs:
            sigma = _sigma(vals)
            bias = _mean(diffs)
            sigma_limit = 0.05 * px_mm
            bias_limit = 0.6 * px_mm
            ok = sigma <= sigma_limit and abs(bias) <= bias_limit
            add("M-8", "circle_angle", {"sigma_mm": round(sigma, 6), "bias_mm": round(bias, 6),
                                        "n": len(vals)},
                "PASS" if ok else "FAIL",
                "sigma <= %.6f mm (0.05 px) and |bias| <= %.6f mm (0.6 px incl. envelope)" % (sigma_limit, bias_limit))

    # ---- M-9 模板位姿 ----------------------------------------------------
    if "M-9" in by_exp:
        vals = measured(by_exp["M-9"])
        if len(vals) >= 2:
            sigma = _sigma(vals)
            limit = 0.1 * px_mm
            ok = sigma <= limit
            add("M-9", "pose_sigma_mm", {"sigma_mm": round(sigma, 6), "sigma_px": round(sigma / px_mm, 4),
                                         "n": len(vals)},
                "PASS" if ok else "FAIL", "sigma <= %.6f mm (0.1 px)" % limit)

    # ---- M-10 节拍 -------------------------------------------------------
    if "M-10" in by_exp:
        ms = [v for v in (_num(r.get("elapsed_ms")) for r in by_exp["M-10"]) if v is not None]
        if ms:
            p50 = _percentile(ms, 50)
            p95 = _percentile(ms, 95)
            p99 = _percentile(ms, 99)
            reading = {"p50_ms": round(p50, 1), "p95_ms": round(p95, 1), "p99_ms": round(p99, 1),
                       "n": len(ms)}
            if cycle_ms is not None and cycle_ms > 0:
                ok = p99 <= 0.8 * cycle_ms
                add("M-10", "cycle_ms", reading, "PASS" if ok else "FAIL",
                    "P99 <= 0.8 x %.1f ms" % cycle_ms)
            else:
                add("M-10", "cycle_ms", reading, "INFO", "no --cycle-ms given; reading only")

    # ---- M-11 稳定性 -----------------------------------------------------
    if "M-11" in by_exp:
        rows11 = by_exp["M-11"]
        fails = sum(1 for r in rows11 if (r.get("pass_fail") or "").strip().lower() in FAIL_WORDS)
        ok = fails == 0 and len(rows11) > 0
        add("M-11", "stability", {"rows": len(rows11), "fail_rows": fails},
            "PASS" if ok else "FAIL", "0 fail rows")

    verdict = "PASS"
    if any(r["verdict"] == "FAIL" for r in results):
        verdict = "FAIL"
    elif not results:
        verdict = "EMPTY"
    return results, verdict


def load_csv(path):
    with open(path, "r", encoding="utf-8-sig", newline="") as handle:
        reader = csv.DictReader(handle)
        if reader.fieldnames is None:
            raise ValueError("empty csv")
        missing = [c for c in REQUIRED_COLUMNS if c not in reader.fieldnames]
        if missing:
            raise ValueError("missing columns: " + ", ".join(missing))
        return [dict(r) for r in reader]


def format_report(results, verdict):
    lines = []
    for r in results:
        lines.append("[%s] %s %s -> %s (%s)" % (
            r["experiment"], r["metric"], json.dumps(r["reading"], ensure_ascii=False),
            r["verdict"], r["detail"]))
    lines.append("METRO-REPORT experiments=%d pass=%d fail=%d info=%d verdict=%s" % (
        len({r["experiment"] for r in results}),
        sum(1 for r in results if r["verdict"] == "PASS"),
        sum(1 for r in results if r["verdict"] == "FAIL"),
        sum(1 for r in results if r["verdict"] == "INFO"),
        verdict))
    return "\n".join(lines)


def _row(exp, **kw):
    base = {c: "" for c in REQUIRED_COLUMNS}
    base["experiment"] = exp
    base["run_id"] = "selftest"
    base["pass_fail"] = "pass"
    base.update(kw)
    return base


def selftest():
    import random
    rng = random.Random(20261224)
    rows = []
    # M-1: 12 frames, residual 0.08..0.12
    for i in range(12):
        rows.append(_row("M-1", residual_px="%.3f" % (0.08 + 0.04 * i / 11.0)))
    # M-2: bias +0.001 mm, noise 0.0004
    for i in range(100):
        rows.append(_row("M-2", nominal_mm="10.0",
                         measured_mm="%.6f" % (10.001 + rng.gauss(0, 0.0004))))
    # M-3: sigma 0.00005 mm
    for i in range(100):
        rows.append(_row("M-3", nominal_mm="10.0",
                         measured_mm="%.6f" % (10.0 + rng.gauss(0, 0.00005))))
    # M-4: 5 groups, group means 10.0000..10.0006, within sigma 0.0002
    for g in range(5):
        for i in range(20):
            rows.append(_row("M-4", workpiece_id="g%d" % g, nominal_mm="10.0",
                             measured_mm="%.6f" % (10.0 + 0.00015 * g + rng.gauss(0, 0.0002))))
    # M-5: slope 1.0005, residual 0.0003
    for k in range(8):
        nom = 5.0 + 5.0 * k
        for i in range(20):
            rows.append(_row("M-5", nominal_mm="%.3f" % nom,
                             measured_mm="%.6f" % (nom * 1.0005 + 0.0002 + rng.gauss(0, 0.0003))))
    # M-6: drift 0.004 mm over 48 points
    for i in range(48):
        rows.append(_row("M-6", datetime="2026-12-24T%02d:%02d:00" % (8 + i // 6, (i % 6) * 10),
                         nominal_mm="10.0", measured_mm="%.6f" % (10.0 + 0.004 * i / 47.0)))
    # M-7: 9 zones, spread 0.0008 mm
    for z in range(9):
        for i in range(20):
            rows.append(_row("M-7", note="zone%d" % z, nominal_mm="10.0",
                             measured_mm="%.6f" % (10.0 + 0.0001 * z + rng.gauss(0, 0.0002))))
    # M-8: sigma 0.0001, bias 0.001
    for i in range(20):
        rows.append(_row("M-8", nominal_mm="5.0", measured_mm="%.6f" % (5.001 + rng.gauss(0, 0.0001))))
    # M-9: sigma 0.0002
    for i in range(20):
        rows.append(_row("M-9", nominal_mm="1.0", measured_mm="%.6f" % (1.0 + rng.gauss(0, 0.0002))))
    # M-10: elapsed 80..120
    for i in range(100):
        rows.append(_row("M-10", elapsed_ms="%.1f" % (80.0 + 40.0 * i / 99.0)))
    # M-11: 50 rows all pass
    for i in range(50):
        rows.append(_row("M-11", pass_fail="pass", elapsed_ms="100"))

    results, verdict = analyze(rows, pixel_size_um=5.0, tolerance_mm=0.05, cycle_ms=200.0)
    by = {(r["experiment"], r["metric"]): r for r in results}
    failures = []

    def check(cond, msg):
        if not cond:
            failures.append(msg)

    check(verdict == "PASS", "selftest verdict should be PASS, got %s" % verdict)
    check(by[("M-1", "reprojection_px")]["verdict"] == "PASS", "M-1 should pass")
    check(abs(by[("M-2", "bias_mm")]["reading"]["bias"] - 0.001) < 0.0003, "M-2 bias ~0.001")
    check(by[("M-3", "sigma_mm")]["verdict"] == "PASS", "M-3 should pass")
    check(by[("M-4", "reproducibility")]["verdict"] == "PASS", "M-4 should pass")
    check(abs(by[("M-5", "linearity")]["reading"]["slope"] - 1.0005) < 0.0005, "M-5 slope ~1.0005")
    check(abs(by[("M-6", "drift_mm")]["reading"]["drift"] - 0.004) < 1e-6, "M-6 drift 0.004")
    check(by[("M-7", "zone_spread_mm")]["verdict"] == "PASS", "M-7 should pass")
    check(by[("M-8", "circle_angle")]["verdict"] == "PASS", "M-8 should pass")
    check(by[("M-9", "pose_sigma_mm")]["verdict"] == "PASS", "M-9 should pass")
    check(abs(by[("M-10", "cycle_ms")]["reading"]["p99_ms"] - 119.6) < 0.2, "M-10 p99 ~119.6")
    check(by[("M-11", "stability")]["verdict"] == "PASS", "M-11 should pass")

    # negative: M-2 bias 0.01 mm must FAIL and flip the overall verdict
    bad = [dict(r) for r in rows]
    for r in bad:
        if r["experiment"] == "M-2":
            r["measured_mm"] = "%.6f" % (float(r["measured_mm"]) + 0.01)
    results_bad, verdict_bad = analyze(bad, pixel_size_um=5.0, tolerance_mm=0.05, cycle_ms=200.0)
    by_bad = {(r["experiment"], r["metric"]): r for r in results_bad}
    check(by_bad[("M-2", "bias_mm")]["verdict"] == "FAIL", "M-2 bias 0.011 should FAIL")
    check(verdict_bad == "FAIL", "overall verdict should flip to FAIL")

    # percentile nearest-rank check
    check(_percentile(list(range(1, 101)), 99) == 99, "p99 of 1..100 should be 99")
    check(_percentile(list(range(1, 101)), 50) == 50, "p50 of 1..100 should be 50")

    # CSV round-trip through a temp file
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "selftest.csv")
        with open(path, "w", encoding="utf-8", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=REQUIRED_COLUMNS)
            writer.writeheader()
            writer.writerows(rows)
        loaded = load_csv(path)
        check(len(loaded) == len(rows), "csv round-trip row count")
        r2, v2 = analyze(loaded, pixel_size_um=5.0, tolerance_mm=0.05, cycle_ms=200.0)
        check(v2 == "PASS", "csv round-trip verdict")

    if failures:
        for f in failures:
            print("SELFTEST-FAIL: " + f)
        return 1
    print("SELFTEST-OK experiments=11 verdict=PASS negative=FAIL")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description="Metrology CSV report (CAP-08 E3)")
    parser.add_argument("--csv", help="metrology CSV per docs/真机计量方案-CAP08-E3.md §4")
    parser.add_argument("--pixel-size-um", type=float, default=5.0)
    parser.add_argument("--tolerance-mm", type=float, default=0.05)
    parser.add_argument("--cycle-ms", type=float, default=None)
    parser.add_argument("--json", dest="json_out", default=None)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.csv:
        parser.error("--csv is required (or use --selftest)")
    try:
        rows = load_csv(args.csv)
    except (OSError, ValueError) as exc:
        print("METRO-REPORT error: %s" % exc)
        return 2
    if not rows:
        print("METRO-REPORT error: no data rows")
        return 2
    results, verdict = analyze(rows, pixel_size_um=args.pixel_size_um,
                               tolerance_mm=args.tolerance_mm, cycle_ms=args.cycle_ms)
    print(format_report(results, verdict))
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as handle:
            json.dump({"verdict": verdict, "results": results}, handle, ensure_ascii=False, indent=2)
    if verdict == "FAIL":
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
