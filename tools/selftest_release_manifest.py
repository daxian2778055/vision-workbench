#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""release_manifest_check.py 的自测（ci.ps1 在跑正式校验前先跑它）。

为什么要自测：一道"永远 GREEN"的闸比没有闸更危险。这里用临时 git 仓库 + 临时包，
把每个判据分别做绿/做红（无 tag、缺 tag、md5 不符、字节不符、dirty>0、tag 不符、
提交不符、manifest 缺失），断言校验器真的会红、且 finding 码正确。

输出契约：
  [RSM] case=<name> ok|FAIL detail
  [RSM-INV] cases=N failed=M
  [RSM-VERDICT] GREEN|RED
退出码：0 = 自测通过；1 = 自测失败（此时正式校验不应被信任）。
"""

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

# Windows 控制台默认 GBK：manifest 键名与 git stderr 的替换字符（U+FFFD）会触发
# UnicodeEncodeError，把"断言失败"伪装成"harness 崩溃"。统一按 UTF-8 输出。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKER = os.path.join(HERE, "release_manifest_check.py")
EXE_NAME = "VisionFlowPlatform.exe"
MANIFEST_NAME = "版本说明.txt"


def out(line):
    sys.stdout.write(line + "\n")
    sys.stdout.flush()


def sh(cwd, *args):
    p = subprocess.run(list(args), cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if p.returncode != 0:
        raise RuntimeError("%s failed: %s" % (" ".join(args), p.stderr.decode("utf-8", "replace")))
    return p.stdout.decode("utf-8", "replace").strip()


def make_repo(root, tag=None):
    os.makedirs(root, exist_ok=True)
    sh(root, "git", "init", "-q")
    sh(root, "git", "config", "user.email", "selftest@example.invalid")
    sh(root, "git", "config", "user.name", "selftest")
    sh(root, "git", "config", "commit.gpgsign", "false")
    with open(os.path.join(root, "README.txt"), "w", encoding="utf-8") as fh:
        fh.write("selftest fixture\n")
    sh(root, "git", "add", "README.txt")
    sh(root, "git", "commit", "-q", "-m", "fixture")
    if tag:
        sh(root, "git", "tag", tag)
    return sh(root, "git", "rev-parse", "HEAD")


def write_registry(root, tag, commit, md5, size, with_bytes=True):
    """在临时仓库里写发版登记表（docs/release-registry.json）。"""
    docs = os.path.join(root, "docs")
    os.makedirs(docs, exist_ok=True)
    entry = {"tag": tag, "commit": commit, "exe_md5": md5}
    if with_bytes:
        entry["exe_bytes"] = size
    data = {"schema": 1, "releases": [entry]}
    with open(os.path.join(docs, "release-registry.json"), "w", encoding="utf-8") as fh:
        json.dump(data, fh, ensure_ascii=False, indent=2)


def make_package(root, commit, tag, dirty="0", md5_override=None, bytes_override=None,
                 manifest=True, pkg_subdir=None, embeds="yes", registry=True,
                 registry_tag="rc-selftest", qm=True):
    pkg = os.path.join(root, pkg_subdir or os.path.join("dist", "VisionFlowPlatform"))
    os.makedirs(pkg, exist_ok=True)
    exe = os.path.join(pkg, EXE_NAME)
    payload = b"selftest-exe-payload"
    with open(exe, "wb") as fh:
        fh.write(payload)
    real_md5 = hashlib.md5(payload).hexdigest()
    real_bytes = len(payload)
    qm_dir = os.path.join(pkg, "translations")
    if qm:
        os.makedirs(qm_dir, exist_ok=True)
        with open(os.path.join(qm_dir, "visionflow_en.qm"), "wb") as fh:
            fh.write(b"selftest-qm")
    else:
        try:
            os.remove(os.path.join(qm_dir, "visionflow_en.qm"))
        except FileNotFoundError:
            pass
    manifest_path = os.path.join(pkg, MANIFEST_NAME)
    if manifest:
        lines = [
            "VisionFlowPlatform 包内自识别（本文件由 tools/deploy.ps1 生成，请勿手改）",
            "打包时间     : 2026-10-23 12:00:00",
            "提交         : %s" % commit,
            "分支         : main",
            "该提交上的标签: %s" % tag,
            "工作树未提交改动条数: %s" % dirty,
        ]
        # embeds=None → 不写这一行（模拟 deploy.ps1 之前的旧包）；"yes"/"no" → 写对应值
        if embeds is not None:
            lines.append("exe 内嵌 HEAD 版本哈希: %s" % embeds)
        lines += [
            "VisionFlowPlatform.exe md5 : %s" % (md5_override or real_md5),
            "VisionFlowPlatform.exe 字节 : %s" % (bytes_override or real_bytes),
        ]
        with open(manifest_path, "w", encoding="utf-8-sig") as fh:
            fh.write("\n".join(lines) + "\n")
    else:
        # 夹具复位：上一个用例可能已经写过 manifest，不删会让"缺失"用例读到旧件
        try:
            os.remove(manifest_path)
        except FileNotFoundError:
            pass
    # 发版登记表：默认写入与包一致的一行（tag → commit → 实际 exe md5）。
    # registry=False 用于"诱饵包"（同一仓库另放一枚不该被校验的包）等场景。
    if registry:
        write_registry(root, registry_tag, commit, real_md5, real_bytes)
    return pkg


def run_checker(repo, extra=None):
    args = [sys.executable, CHECKER, "--repo", repo] + (extra or [])
    p = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    text = p.stdout.decode("utf-8", "replace")
    return p.returncode, text


def expect(case, repo, extra, want_rc, want_verdict, want_findings):
    rc, text = run_checker(repo, extra)
    ok = (rc == want_rc) and ("[RM-VERDICT] %s" % want_verdict) in text
    missing = [f for f in want_findings if ("[RM] finding=%s:" % f) not in text]
    if missing:
        ok = False
    detail = ""
    if not ok:
        detail = "rc=%d want=%d verdict=%s missing=%s" % (rc, want_rc, want_verdict, ",".join(missing))
        # 把被测输出打出来，避免只看到"FAIL"却不知为何
        for line in text.splitlines():
            if line.startswith("[RM]"):
                detail += " | " + line
    out("[RSM] case=%s %s%s" % (case, "ok" if ok else "FAIL", (" " + detail) if detail else ""))
    return ok


def main():
    tmp = tempfile.mkdtemp(prefix="vfp_rm_selftest_")
    results = []
    try:
        # 仓库 A：有 rc tag；仓库 B：无 tag
        repo_tagged = os.path.join(tmp, "repo_tagged")
        commit_tagged = make_repo(repo_tagged, tag="rc-selftest")
        repo_plain = os.path.join(tmp, "repo_plain")
        commit_plain = make_repo(repo_plain)

        # 1) 无 tag + auto → 明确 SKIP 且 GREEN
        make_package(repo_plain, commit_plain, "none")
        results.append(expect("no_tag_auto_skips", repo_plain, [], 0, "GREEN", []))

        # 1b) git 不可读 + auto + 无 tag → 已记录的 finding 不得被 SKIP 抹成 GREEN (AC1)
        repo_nogit = os.path.join(tmp, "repo_nogit")
        os.makedirs(repo_nogit, exist_ok=True)
        make_package(repo_nogit, "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef", "none")
        # 不能靠"目录里没有 .git"模拟 git 不可读：受控 TEMP 在仓库工作树内时，git -C
        # 会沿父目录命中真 HEAD。让子进程使用不存在的 git 可执行文件，稳定触发判红。
        saved_git = os.environ.get("VFP_RM_GIT_BIN")
        os.environ["VFP_RM_GIT_BIN"] = os.path.join(tmp, "no_such_git_binary")
        try:
            results.append(expect("git_unreadable_auto_red", repo_nogit, [], 1, "RED",
                                  ["git_head_unreadable"]))
        finally:
            if saved_git is None:
                os.environ.pop("VFP_RM_GIT_BIN", None)
            else:
                os.environ["VFP_RM_GIT_BIN"] = saved_git

        # 2) 无 tag + require → RED no_release_tag
        results.append(expect("no_tag_require_red", repo_plain, ["--mode", "require"], 1, "RED",
                              ["no_release_tag"]))

        # 以下用例的仓库 HEAD 带 rc tag，但包放在**无日期**目录——那是"开发构建"形态。
        # 带 tag 的 HEAD 默认只认带日期包（见 3c/3d），所以这些用例显式 --package 指到
        # 无日期目录，继续钉各判据本身。
        pkg_tagged_arg = ["--package", os.path.join(repo_tagged, "dist", "VisionFlowPlatform")]

        # 3) 有 tag + 全一致 → GREEN
        make_package(repo_tagged, commit_tagged, "rc-selftest")
        results.append(expect("coherent_green", repo_tagged, pkg_tagged_arg, 0, "GREEN", []))

        # 3-i) exe 内嵌 HEAD 版本哈希 = no（改了代码、增量重编但哈希陈旧就打包）→ RED。
        #      deploy 只告警、manifest 只记录都不够，这道闸必须能红（2026-10-23 复核 P1-1）。
        make_package(repo_tagged, commit_tagged, "rc-selftest", embeds="no")
        results.append(expect("exe_not_built_from_head_red", repo_tagged, pkg_tagged_arg, 1, "RED",
                              ["exe_not_built_from_head"]))

        # 3-ii) 旧包没有这一行 → 同样 RED：没写就不能声称它证明了自己的来源
        make_package(repo_tagged, commit_tagged, "rc-selftest", embeds=None)
        results.append(expect("exe_embeds_line_missing_red", repo_tagged, pkg_tagged_arg, 1, "RED",
                              ["manifest_key_missing"]))

        # 3b) 发版后 main 继续前进：包属于 tag，不属于"当前 HEAD"。
        #     显式 --expect-tag 时锚必须是 tag 的提交，否则每次发版后手工复核都会误红。
        #     同时必须配带日期包：解析出 tag 就没有"退回开发目录"这条退路（P1-2）。
        repo_moved = os.path.join(tmp, "repo_moved")
        commit_before = make_repo(repo_moved, tag="rc-selftest")
        make_package(repo_moved, commit_before, "rc-selftest",
                     pkg_subdir=os.path.join("dist", "VisionFlowPlatform-rc-selftest"))
        with open(os.path.join(repo_moved, "NEXT.txt"), "w", encoding="utf-8") as fh:
            fh.write("post-release commit\n")
        sh(repo_moved, "git", "add", "NEXT.txt")
        sh(repo_moved, "git", "commit", "-q", "-m", "post-release")
        results.append(expect("post_release_head_moved_green", repo_moved,
                              ["--expect-tag", "rc-selftest"], 0, "GREEN", []))

        # 3b-ii) 发版后 HEAD 前进、**没有**带日期包（旧包被搬走/只在别的机器上）：
        #        --expect-tag 必须 RED dated_package_missing，不许退回开发目录绿着报告
        #        一个不存在的发版件（2026-10-23 复核 P1-2）。
        repo_moved_no_pkg = os.path.join(tmp, "repo_moved_no_pkg")
        commit_mnp = make_repo(repo_moved_no_pkg, tag="rc-selftest")
        make_package(repo_moved_no_pkg, commit_mnp, "rc-selftest")   # 只在无日期目录
        with open(os.path.join(repo_moved_no_pkg, "NEXT.txt"), "w", encoding="utf-8") as fh:
            fh.write("post-release commit\n")
        sh(repo_moved_no_pkg, "git", "add", "NEXT.txt")
        sh(repo_moved_no_pkg, "git", "commit", "-q", "-m", "post-release")
        results.append(expect("expect_tag_without_dated_package_red", repo_moved_no_pkg,
                              ["--expect-tag", "rc-selftest"], 1, "RED",
                              ["dated_package_missing"]))

        # 3c) HEAD 带 tag：默认校验"带日期"的包（dist/VisionFlowPlatform-<tag> 或历史约定
        #     的 VisionFlowPlatform-<日期>），不是无日期目录——装机只认带日期的包，
        #     这是 2026-10-23 复核的核心结论之一。
        repo_dated = os.path.join(tmp, "repo_dated")
        commit_dated = make_repo(repo_dated, tag="rc-selftest")
        make_package(repo_dated, commit_dated, "rc-selftest",
                     pkg_subdir=os.path.join("dist", "VisionFlowPlatform-rc-selftest"))
        results.append(expect("dated_package_preferred_green", repo_dated, [], 0, "GREEN", []))

        # 3c-bis) 历史命名：VisionFlowPlatform-<去掉 rc- 的日期> 同样被认
        repo_dated_bare = os.path.join(tmp, "repo_dated_bare")
        commit_dated_bare = make_repo(repo_dated_bare, tag="rc-selftest")
        make_package(repo_dated_bare, commit_dated_bare, "rc-selftest",
                     pkg_subdir=os.path.join("dist", "VisionFlowPlatform-selftest"))
        results.append(expect("dated_package_bare_name_green", repo_dated_bare, [], 0, "GREEN", []))

        # 3d) 打了 tag 却没有带日期包 → RED，且不退回去校验无日期目录
        repo_dated_missing = os.path.join(tmp, "repo_dated_missing")
        make_repo(repo_dated_missing, tag="rc-selftest")
        results.append(expect("dated_package_missing_red", repo_dated_missing, [], 1, "RED",
                              ["dated_package_missing"]))

        # 3e) 发版后 HEAD 前进 + 存在带日期包：--expect-tag 应优先校验带日期包
        #     （否则手工复核会落到无日期开发目录上，得到与发版件无关的读数）
        repo_dated_moved = os.path.join(tmp, "repo_dated_moved")
        commit_dm = make_repo(repo_dated_moved, tag="rc-selftest")
        make_package(repo_dated_moved, commit_dm, "rc-selftest",
                     pkg_subdir=os.path.join("dist", "VisionFlowPlatform-rc-selftest"))
        # 诱饵：无日期目录里的包（提交是假的、且不该动登记表）
        make_package(repo_dated_moved, "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef", "none",
                     registry=False)
        with open(os.path.join(repo_dated_moved, "NEXT.txt"), "w", encoding="utf-8") as fh:
            fh.write("post-release commit\n")
        sh(repo_dated_moved, "git", "add", "NEXT.txt")
        sh(repo_dated_moved, "git", "commit", "-q", "-m", "post-release")
        results.append(expect("dated_package_wins_over_default", repo_dated_moved,
                              ["--expect-tag", "rc-selftest"], 0, "GREEN", []))

        # 3f) 发版登记：exe md5 只在包内 版本说明.txt（gitignore）里，重建不保证同字节，
        #     所以清包前必须在 docs/release-registry.json 登记；缺行/值不符都要判红
        #     （2026-10-24 复核 P2：此前"md5 都在 git 里"是说法强于实现）。
        repo_reg = os.path.join(tmp, "repo_reg")
        commit_reg = make_repo(repo_reg, tag="rc-selftest")
        dated_reg = os.path.join("dist", "VisionFlowPlatform-rc-selftest")
        real_md5 = hashlib.md5(b"selftest-exe-payload").hexdigest()

        make_package(repo_reg, commit_reg, "rc-selftest", pkg_subdir=dated_reg)
        os.remove(os.path.join(repo_reg, "docs", "release-registry.json"))
        results.append(expect("registry_missing_red", repo_reg, [], 1, "RED", ["registry_missing"]))

        make_package(repo_reg, commit_reg, "rc-selftest", pkg_subdir=dated_reg)
        write_registry(repo_reg, "rc-selftest", commit_reg, "0" * 32, 20)
        results.append(expect("registry_md5_mismatch_red", repo_reg, [], 1, "RED",
                              ["registry_md5_mismatch"]))

        make_package(repo_reg, commit_reg, "rc-selftest", pkg_subdir=dated_reg)
        write_registry(repo_reg, "rc-selftest",
                       "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef", real_md5, 20)
        results.append(expect("registry_commit_mismatch_red", repo_reg, [], 1, "RED",
                              ["registry_commit_mismatch"]))

        # 缺 exe_bytes（旧版只在"值是整数"时才比对，写错类型会静默跳过）
        make_package(repo_reg, commit_reg, "rc-selftest", pkg_subdir=dated_reg)
        write_registry(repo_reg, "rc-selftest", commit_reg, real_md5, 20, with_bytes=False)
        results.append(expect("registry_bytes_missing_red", repo_reg, [], 1, "RED",
                              ["registry_bytes_missing"]))

        # 4) md5 不符 → RED
        make_package(repo_tagged, commit_tagged, "rc-selftest", md5_override="0" * 32)
        results.append(expect("md5_mismatch_red", repo_tagged, pkg_tagged_arg, 1, "RED", ["exe_md5_mismatch"]))

        # 5) 字节数不符 → RED
        make_package(repo_tagged, commit_tagged, "rc-selftest", bytes_override="123")
        results.append(expect("bytes_mismatch_red", repo_tagged, pkg_tagged_arg, 1, "RED", ["exe_bytes_mismatch"]))

        # 6) dirty 非 0 → RED
        make_package(repo_tagged, commit_tagged, "rc-selftest", dirty="3")
        results.append(expect("dirty_red", repo_tagged, pkg_tagged_arg, 1, "RED", ["dirty_worktree"]))

        # 6b) dirty 读不出来（deploy.ps1 在 git 不可用时真会写 unknown）也须 RED
        make_package(repo_tagged, commit_tagged, "rc-selftest", dirty="unknown")
        results.append(expect("dirty_unknown_red", repo_tagged, pkg_tagged_arg, 1, "RED",
                              ["dirty_unparseable"]))
        make_package(repo_tagged, commit_tagged, "rc-selftest", dirty="abc")
        results.append(expect("dirty_abc_red", repo_tagged, pkg_tagged_arg, 1, "RED",
                              ["dirty_unparseable"]))

        # 6c) 缺 .qm 资源 → RED (AB2)
        make_package(repo_tagged, commit_tagged, "rc-selftest", qm=False)
        results.append(expect("resource_missing_red", repo_tagged, pkg_tagged_arg, 1, "RED",
                              ["resource_missing"]))
        # 7) manifest tag 与 HEAD 的 rc tag 不一致 → RED
        make_package(repo_tagged, commit_tagged, "rc-other")
        results.append(expect("tag_mismatch_red", repo_tagged, pkg_tagged_arg, 1, "RED", ["manifest_tag_mismatch"]))

        # 8) 提交号不符 → RED
        make_package(repo_tagged, "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef", "rc-selftest")
        results.append(expect("commit_mismatch_red", repo_tagged, pkg_tagged_arg, 1, "RED", ["commit_mismatch"]))

        # 9) manifest 缺失 → RED
        make_package(repo_tagged, commit_tagged, "rc-selftest", manifest=False)
        results.append(expect("manifest_missing_red", repo_tagged, pkg_tagged_arg, 1, "RED", ["manifest_missing"]))

        # 10) 包目录缺失 → RED
        shutil.rmtree(os.path.join(repo_tagged, "dist"), ignore_errors=True)
        results.append(expect("package_missing_red", repo_tagged, pkg_tagged_arg, 1, "RED", ["package_missing"]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    failed = len([r for r in results if not r])
    out("[RSM-INV] cases=%d failed=%d" % (len(results), failed))
    if failed:
        out("[RSM-VERDICT] RED")
        return 1
    out("[RSM-VERDICT] GREEN")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001
        out("[RSM] case=harness_error FAIL %s" % exc)
        out("[RSM-INV] cases=0 failed=1")
        out("[RSM-VERDICT] RED")
        sys.exit(1)
