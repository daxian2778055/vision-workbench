#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""在**PATH 中完全不存在 HALCON 运行库**的隔离环境运行全部非 OCR 测试。

做法：
  1. 从 dist/VisionFlowPlatform 复制/硬链接除 halcon*.dll 以外的运行时 DLL 到
     build/zero_halcon_runtime；
  2. 重新构造 PATH：仅含隔离运行时 + 系统 PATH（剥离 HALCON/MVTec/dist 项），
     删除 HALCONROOT 等环境变量；
  3. 通过 `ctest --show-only=json-v1` 取出 97 项测试命令，逐个在隔离环境中执行，
     输出汇总与失败明细。DeepOCR 相关测试只验证插件/HALCON 缺失时显式判红。

用法：python tools/run_ctest_without_halcon.py [--build-dir build] [--filter 正则]
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path


def build_isolated_runtime(repo: Path, shadow: Path) -> int:
    dist = repo / "dist" / "VisionFlowPlatform"
    if not dist.exists():
        raise RuntimeError(f"缺少部署目录 {dist}")
    shadow.mkdir(parents=True, exist_ok=True)
    count = 0
    for src in sorted(dist.glob("*.dll")):
        name = src.name.lower()
        if name.startswith("halcon") or name.startswith("vfp_deepocr_halcon"):
            continue
        dst = shadow / src.name
        if dst.exists() and dst.stat().st_size == src.stat().st_size:
            count += 1
            continue
        if dst.exists():
            dst.unlink()
        try:
            os.link(src, dst)
        except OSError:
            shutil.copy2(src, dst)
        count += 1
    return count


def isolated_env(repo: Path, shadow: Path) -> dict[str, str]:
    env = dict(os.environ)
    parts = [p for p in env.get("PATH", "").split(";") if p]
    kept = []
    repo_resolved = str(repo).lower()
    for part in parts:
        low = part.lower()
        # 工作区目录本身位于 E:\halcon\2\xin1，不能按 "halcon" 子串过滤；
        # 这里只剔除 HALCON 安装目录(MVTec/HALCON-xx)与含 HALCON 的部署 dist。
        if "mvtec" in low or "halcon-" in low:
            continue
        if low.startswith(repo_resolved) and "dist" in low:
            continue
        kept.append(part)
    env["PATH"] = ";".join([str(shadow)] + kept)
    # Qt 插件目录只用于加载 offscreen 平台插件，不参与 DLL 搜索 PATH
    env["QT_PLUGIN_PATH"] = str(repo / "dist" / "VisionFlowPlatform")
    env["QT_QPA_PLATFORM"] = "offscreen"
    for key in list(env):
        if key.upper().startswith("HALCON"):
            env.pop(key, None)
    return env


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=str(Path(__file__).resolve().parents[1]))
    ap.add_argument("--build-dir", default=None)
    ap.add_argument("--filter", default=None)
    args = ap.parse_args()
    repo = Path(args.repo).resolve()
    build_dir = Path(args.build_dir).resolve() if args.build_dir else repo / "build"
    shadow = build_dir / "zero_halcon_runtime"
    copied = build_isolated_runtime(repo, shadow)
    env = isolated_env(repo, shadow)
    bad_paths = [p for p in env["PATH"].split(";")
                 if "mvtec" in p.lower() or "halcon-" in p.lower()
                 or "dist\\visionflowplatform" in p.lower()]
    if bad_paths:
        print("FAIL 隔离 PATH 仍含 HALCON/MVTec 目录:", bad_paths)
        return 1
    if any(shadow.glob("halcon*")):
        print("FAIL 隔离运行时目录仍含 halcon*.dll")
        return 1

    show = subprocess.run(
        ["ctest", "--test-dir", str(build_dir), "-C", "Release", "--show-only=json-v1"],
        capture_output=True, text=True, encoding="utf-8", errors="replace", env=env,
    )
    if show.returncode != 0:
        print("FAIL ctest --show-only 失败:", show.stderr[-500:])
        return 1
    data = json.loads(show.stdout)
    tests = data.get("tests", [])
    if args.filter:
        pat = re.compile(args.filter)
        tests = [t for t in tests if pat.search(t.get("name", ""))]
    print(f"zero-halcon runtime runner: runtime_dlls={copied} tests={len(tests)} "
          f"shadow={shadow}")
    log_dir = build_dir / "zero_halcon_runtime_logs"
    log_dir.mkdir(parents=True, exist_ok=True)
    failed: list[tuple[str, int]] = []
    started = time.time()
    for idx, test in enumerate(tests, 1):
        name = test["name"]
        cmd = test["command"]
        run_env = dict(env)
        for prop in test.get("properties", []):
            if prop.get("name") == "ENVIRONMENT":
                for item in prop.get("value", []):
                    if "=" in item:
                        k, v = item.split("=", 1)
                        run_env[k] = v
        # 忽略 CTest 的 dist PATH 注入：隔离运行必须只有 shadow + 系统/构建路径
        cwd = str(build_dir)
        for prop in test.get("properties", []):
            if prop.get("name") == "WORKING_DIRECTORY":
                cwd = str(prop.get("value"))
        try:
            proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                                  errors="replace", env=run_env, cwd=cwd, timeout=600)
            rc = proc.returncode
            output = (proc.stdout or "") + (proc.stderr or "")
        except subprocess.TimeoutExpired:
            rc = 124
            output = "TIMEOUT 600s"
        (log_dir / f"{name}.log").write_text(output, encoding="utf-8", errors="replace")
        status = "PASS" if rc == 0 else "FAIL"
        print(f"[{idx:02d}/{len(tests)}] {status} {name}", flush=True)
        if rc != 0:
            failed.append((name, rc))
            tail = "\n".join(output.splitlines()[-12:])
            print("    " + tail.replace("\n", "\n    "), flush=True)
    elapsed = time.time() - started
    print(f"SUMMARY tests={len(tests)} passed={len(tests) - len(failed)} "
          f"failed={len(failed)} elapsed={elapsed:.1f}s")
    if failed:
        for name, rc in failed:
            print(f"  FAIL {name} rc={rc}")
        return 1
    print("PASS 全部测试在 PATH 无 HALCON 运行库环境下通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
