#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ADR-20261223 零 HALCON 非 OCR 门禁。

静态：
  1. 仅允许 DeepOcr 可选插件源文件出现 HALCON 头文件/类型/API；
     CMake 当前参与构建的核心/主程序/测试源文件（src/include/tests 清单）零 HALCON 符号；
  2. 核心/主程序/测试 CMake 目标不得包含 HALCON 头文件或链接 HALCON 库；
     仅 vfp_deepocr_halcon 插件目标允许 ${HALCON_INCLUDE_DIRS}。
二进制：
  3. 主程序与非 OCR 测试可执行文件的 PE 导入表不得出现 halcon*.dll。
用法：
  python tools/zero_halcon_runtime_gate.py [--repo .] [--build-dir build] [--skip-binary]
"""
from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

RETIRED_HALCON_NODES = {
    "ThresholdNode", "DilateNode", "ErodeNode", "OpenNode", "CloseNode",
    "TopHatNode", "BottomHatNode", "RotateImageNode", "OtsuThresholdNode",
    "ImageAddNode", "ImageMulNode", "DynThresholdNode", "CropNode", "PixelStatsNode",
    "EdgePointsNode", "CaliperMeasureNode", "FindLineNode", "FindCircleNode",
    "AngleMeasureNode", "DataCode2DNode", "CalibrationBoardNode", "BlobAnalysisNode",
    "EdgeDetectionNode", "AreaNode", "TemplateMatchNode", "CalibrationNode",
    "OcrNode", "BarcodeNode", "FitLineNode", "FitCircleNode", "HalconImageSourceNode",
    "ToolboxOperatorNode",
}

PLUGIN_SOURCE = "src/DeepOcrHalconPlugin.cpp"

FORBIDDEN_SOURCE_PATTERNS = [
    ("HALCON 头文件", re.compile(r'#\s*include\s*[<"][^>"]*(?:halconcpp/HalconCpp\.h|HalconCpp\.h)[>"]')),
    ("HALCON C++ 类型", re.compile(r"\b(?:HalconCpp|HImage|HObject|HTuple|HDict|HException|HRegion|HXLDCont|HXLD|HWindow|HOperatorException)\b")),
    ("HALCON 算法 API", re.compile(r"\b(?:GenImage1|GenImage3|GenImageConst|CreateDeepOcr|ApplyDeepOcr|SetDeepOcrParam|GetImagePointer1|GetImagePointer3|GetImageSize|AccessChannel|ReadImage|WriteImage|PaintRegion|GenRectangle1|GetGrayval|AreaCenter)\b")),
    ("退役旧节点头", re.compile(r'#\s*include\s*"(' + "|".join(sorted(RETIRED_HALCON_NODES)) + r')\.h"')),
]


def strip_cpp_comments(text: str) -> str:
    """移除 // 与 /* */ 注释（保留字符串/字符字面量与换行，避免误报注释里的历史说明）。"""
    out: list[str] = []
    i = 0
    n = len(text)
    state = "code"
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if c == "/" and nxt == "/":
                state = "line"
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block"
                i += 2
                continue
            out.append(c)
            if c == '"':
                state = "string"
            elif c == "'":
                state = "char"
            i += 1
        elif state == "line":
            if c == "\n":
                out.append(c)
                state = "code"
            i += 1
        elif state == "block":
            if c == "*" and nxt == "/":
                state = "code"
                i += 2
                continue
            if c == "\n":
                out.append(c)
            i += 1
        elif state == "string":
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if c == '"':
                state = "code"
            i += 1
        elif state == "char":
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if c == "'":
                state = "code"
            i += 1
    return "".join(out)


def cmake_built_paths(cmake_text: str) -> list[str]:
    paths = set(re.findall(r"(?<![\w/.-])((?:src|include|tests)/[A-Za-z0-9_]+\.(?:cpp|h))(?![\w/.-])", cmake_text))
    return sorted(paths)


def check_cmake_targets(cmake_text: str) -> list[str]:
    errors: list[str] = []
    # 逐个 target_* 块检查：仅插件目标允许 HALCON。
    pat = re.compile(r"((?:target_link_libraries|target_include_directories)\s*\(\s*([A-Za-z0-9_]+)[^)]*\))", re.S)
    for m in pat.finditer(cmake_text):
        block, target = m.group(1), m.group(2)
        if target == "vfp_deepocr_halcon":
            continue
        if re.search(r"HALCON|halcon", block, re.I):
            errors.append(f"CMake 目标 {target} 含 HALCON 依赖:\n{block}")
    return errors


def check_sources(repo: Path, cmake_text: str) -> tuple[int, list[str]]:
    errors: list[str] = []
    checked = 0
    for rel in cmake_built_paths(cmake_text):
        if rel == PLUGIN_SOURCE:
            continue
        path = repo / rel
        if not path.exists():
            continue
        checked += 1
        raw = path.read_text(encoding="utf-8", errors="replace")
        code = strip_cpp_comments(raw)
        for label, pattern in FORBIDDEN_SOURCE_PATTERNS:
            m = pattern.search(code)
            if m:
                line = raw[: m.start()].count("\n") + 1
                errors.append(f"{rel}:{line}: 禁止的 {label}: {m.group(0)!r}")
        # 退役旧节点头检查对注释也生效？包含指令不在注释中，code 足够。
    # 确认插件源仍被独立目标引用，避免误删 OCR 功能
    if PLUGIN_SOURCE not in cmake_text:
        errors.append(f"CMakeLists.txt 未引用 {PLUGIN_SOURCE}（DeepOCR 插件目标缺失）")
    # 确认 HALCON 变量只出现在插件区与顶部路径定义（不参与核心链接）
    # 允许出现位置：顶部 HALCON_ROOT/路径变量定义、插件目标块、注释/文案。
    plugin_block = re.search(r"add_library\(vfp_deepocr_halcon.*?\nendif\(\)", cmake_text, re.S)
    plugin_text = plugin_block.group(0) if plugin_block else ""
    non_plugin_cmake = cmake_text.replace(plugin_text, "")
    for i, line in enumerate(non_plugin_cmake.splitlines(), 1):
        code = line.split("#", 1)[0]
        if re.search(r"\$\{HALCON_(?:LIBRARIES|INCLUDE_DIRS)\}", code):
            errors.append(f"CMakeLists.txt 非插件行含 HALCON 变量: {line.strip()}")
    return checked, errors


def pe_imports(path: Path) -> list[str]:
    """纯 Python 解析 PE32/PE32+ 导入表 DLL 名列表。"""
    data = path.read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError("not MZ")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\x00\x00":
        raise ValueError("not PE")
    coff = pe_off + 4
    machine, num_sections, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, coff)
    opt_off = coff + 20
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == 0x20B:      # PE32+
        dd_off = opt_off + 112
    elif magic == 0x10B:    # PE32
        dd_off = opt_off + 96
    else:
        raise ValueError("unknown optional header magic")
    import_rva, import_size = struct.unpack_from("<II", data, dd_off + 8)
    if import_rva == 0 or import_size == 0:
        return []
    sec_off = opt_off + opt_size
    sections = []
    for i in range(num_sections):
        off = sec_off + i * 40
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, off + 8)
        sections.append((vaddr, max(vsize, raw_size), raw_ptr))

    def rva_to_off(rva: int) -> int | None:
        for vaddr, size, raw_ptr in sections:
            if vaddr <= rva < vaddr + size:
                return raw_ptr + (rva - vaddr)
        return None

    imp_off = rva_to_off(import_rva)
    if imp_off is None:
        return []
    names: list[str] = []
    while True:
        if imp_off + 20 > len(data):
            break
        oft, ts, fwd, name_rva, first_thunk = struct.unpack_from("<IIIII", data, imp_off)
        if oft == 0 and name_rva == 0 and first_thunk == 0:
            break
        name_off = rva_to_off(name_rva)
        if name_off is not None:
            end = data.find(b"\x00", name_off)
            if end > name_off:
                names.append(data[name_off:end].decode("ascii", errors="replace"))
        imp_off += 20
    return names


def check_binaries(repo: Path, build_dir: Path) -> tuple[int, list[str]]:
    errors: list[str] = []
    checked = 0
    bin_dir = build_dir / "bin" / "Release"
    if not bin_dir.exists():
        bin_dir = build_dir / "bin"
    candidates: list[Path] = []
    seen: set[Path] = set()
    main_exe = bin_dir / "VisionFlowPlatform.exe"
    if main_exe.exists():
        candidates.append(main_exe)
        seen.add(main_exe.resolve())
    # 优先读取 CTestTestfile 中当前实际注册的测试可执行文件（忽略历史遗留探测 exe）
    ctest_file = build_dir / "CTestTestfile.cmake"
    if ctest_file.exists():
        text = ctest_file.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r'-DVFP_EXE=([^"\r\n]+?\.exe)', text):
            exe = Path(m.group(1).replace("\\\\", "/"))
            if not exe.is_absolute():
                exe = repo / exe
            if exe.exists() and exe.resolve() not in seen:
                candidates.append(exe)
                seen.add(exe.resolve())
    else:
        for exe in sorted(bin_dir.glob("*.exe")):
            if exe == main_exe or exe.name.lower().startswith("halcon"):
                continue
            candidates.append(exe)
            seen.add(exe.resolve())
    if not candidates:
        errors.append(f"未在 {bin_dir} 找到可检查的 exe（请先构建）")
        return 0, errors
    for exe in candidates:
        checked += 1
        try:
            imports = pe_imports(exe)
        except Exception as exc:  # noqa: BLE001
            errors.append(f"{exe.name}: PE 导入表解析失败: {exc}")
            continue
        bad = [dll for dll in imports if dll.lower().startswith("halcon")]
        if bad:
            errors.append(f"{exe.name}: 导入 HALCON 运行库: {', '.join(bad)}")
    return checked, errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=str(Path(__file__).resolve().parents[1]))
    ap.add_argument("--build-dir", default=None)
    ap.add_argument("--skip-binary", action="store_true")
    args = ap.parse_args()
    repo = Path(args.repo).resolve()
    build_dir = Path(args.build_dir).resolve() if args.build_dir else repo / "build"
    cmake_path = repo / "CMakeLists.txt"
    if not cmake_path.exists():
        print(f"FAIL 找不到 {cmake_path}")
        return 1
    cmake_text = cmake_path.read_text(encoding="utf-8", errors="replace")

    errors: list[str] = []
    errors.extend(check_cmake_targets(cmake_text))
    src_count, src_errors = check_sources(repo, cmake_text)
    errors.extend(src_errors)
    bin_count = 0
    if not args.skip_binary:
        bin_count, bin_errors = check_binaries(repo, build_dir)
        errors.extend(bin_errors)

    print(f"zero-halcon gate: scanned_sources={src_count} checked_binaries={bin_count} "
          f"plugin={PLUGIN_SOURCE}")
    if errors:
        print("FAIL")
        for err in errors[:80]:
            print("  - " + err)
        if len(errors) > 80:
            print(f"  ... 其余 {len(errors) - 80} 项省略")
        return 1
    print("PASS 非 OCR 核心/主程序/测试零 HALCON 源码与二进制依赖")
    return 0


if __name__ == "__main__":
    sys.exit(main())
