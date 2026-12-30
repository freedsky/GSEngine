#!/usr/bin/env python3
"""SDK snapshot packer / boundary checker / registry writer.

Invoked by tools/export_sdk.ps1 (the single publish channel). Kept in Python so
file walking, SHA-256 hashing and include-boundary scanning stay deterministic
and easy to audit.

Subcommands:
  pack     --engine <dir> --stage <dir> --version <v> --configs Debug,Release
           --dirty true|false --commit <full> --branch <name> --toolset <text>
           --build-date <iso>
  register --registry <path> --sdk-dir <dir>
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import sys

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

# third_party include whitelist exported into include/third_party (plan §4.6)
THIRD_PARTY_EXPORT = ["glm", "nlohmann", "stb", "imgui", "SDL3"]
# Required public headers that MUST be exported into include/gs (milestone whitelist).
# M16.6/M17.5: World streaming + terrain public headers (foundation/Terrain,
# framework/Terrain/TerrainSystem.h) must be present in every snapshot and pass
# the include-boundary self-check.
REQUIRED_PUBLIC_HEADERS = (
    "scripting/gs_script_api.h",
    "scripting/IScriptHost.h",
    "scripting/ScriptComponent.h",
    "scripting/ScriptSystem.h",
    "scripting/ScriptHostFactory.h",
    "foundation/World/WorldLayout.h",
    "foundation/World/WorldIndex.h",
    "foundation/World/CellPackage.h",
    "foundation/World/CellIO.h",
    "foundation/World/StreamScheduler.h",
    "foundation/World/TerrainPatch.h",
    "framework/World/WorldHost.h",
    "foundation/Terrain/TerrainTile.h",
    "foundation/Terrain/TerrainCodec.h",
    "foundation/Terrain/TerrainLod.h",
    "framework/Terrain/TerrainSystem.h",
    "framework/Terrain/Terrain.h",
    "framework/Terrain/TerrainDataAsset.h",
)
# third_party dirs/headers that must NEVER be reachable from public headers
FORBIDDEN_PREFIXES = ("box2d/", "Jolt/", "vulkan/", "KHR/", "glad/", "vma/", "volk.h")
ENGINE_TOP_DIRS = ("app", "assets", "core", "foundation", "framework", "physics", "platform",
                   "render")
THIRD_PARTY_PREFIXES = ("glm/", "nlohmann/", "stb/", "imgui/", "imgui.h", "SDL3/",
                        "box2d/", "Jolt/", "vulkan/", "KHR/", "glad/", "vma/", "volk.h")
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(4 * 1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def copy_headers(engine: str, stage: str) -> int:
    src_root = os.path.join(engine, "src")
    dst_root = os.path.join(stage, "include", "gs")
    count = 0
    for dirpath, _, files in os.walk(src_root):
        for name in files:
            if not name.lower().endswith(".h"):
                continue
            src = os.path.join(dirpath, name)
            rel = os.path.relpath(src, src_root)
            dst = os.path.join(dst_root, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(src, dst)
            count += 1
    return count


def copy_third_party(engine: str, stage: str) -> list[str]:
    src_root = os.path.join(engine, "third_party", "include")
    dst_root = os.path.join(stage, "include", "third_party")
    copied = []
    for sub in THIRD_PARTY_EXPORT:
        src = os.path.join(src_root, sub)
        if not os.path.isdir(src):
            raise SystemExit(f"[sdk_pack] 白名单目录缺失: third_party/include/{sub}")
        shutil.copytree(src, os.path.join(dst_root, sub))
        copied.append(sub)
    return copied


def copy_binaries(engine: str, stage: str, configs: list[str], version: str) -> None:
    copied = []
    for cfg in configs:
        src = os.path.join(engine, "x64", cfg, "GSEngine.lib")
        if not os.path.isfile(src):
            raise SystemExit(f"[sdk_pack] 缺少引擎库 {src}（{cfg} 构建失败或未构建）")
        dst = os.path.join(stage, "lib", "x64", cfg, "GSEngine.lib")
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)
        copied.append(f"lib/x64/{cfg}/GSEngine.lib")
    sdl_lib = os.path.join(engine, "third_party", "lib", "x64", "SDL3.lib")
    sdl_dll = os.path.join(engine, "third_party", "bin", "SDL3.dll")
    if not os.path.isfile(sdl_lib) or not os.path.isfile(sdl_dll):
        raise SystemExit("[sdk_pack] 缺少 SDL3.lib / SDL3.dll")
    dst_lib = os.path.join(stage, "lib", "x64", "SDL3.lib")
    dst_dll = os.path.join(stage, "bin", "x64", "SDL3.dll")
    os.makedirs(os.path.dirname(dst_dll), exist_ok=True)
    shutil.copy2(sdl_lib, dst_lib)
    shutil.copy2(sdl_dll, dst_dll)
    copied += ["lib/x64/SDL3.lib", "bin/x64/SDL3.dll"]
    print(f"[sdk_pack] 拷贝二进制 {len(copied)} 个（{', '.join(configs)}）")


def parse_script_sdk_versions(engine: str) -> tuple[str, str]:
    """Read GS_SCRIPT_API_VERSION / GS_SCRIPT_SDK_VERSION from gs_script_api.h."""
    header = os.path.join(engine, "src", "scripting", "gs_script_api.h")
    if not os.path.isfile(header):
        raise SystemExit(f"[sdk_pack] 缺少脚本函数表头文件: {header}")
    text = open(header, "r", encoding="utf-8", errors="replace").read()
    api_match = re.search(r"#define\s+GS_SCRIPT_API_VERSION\s+([0-9]+)", text)
    sdk_match = re.search(r'#define\s+GS_SCRIPT_SDK_VERSION\s+"([^"]+)"', text)
    if not api_match or not sdk_match:
        raise SystemExit("[sdk_pack] gs_script_api.h 缺少 GS_SCRIPT_API_VERSION / GS_SCRIPT_SDK_VERSION")
    return api_match.group(1), sdk_match.group(1)


def copy_script_runtime(engine: str, stage: str, configs: list[str]) -> tuple[str, str]:
    """S4.1: copy GsScripting.dll (+ref) / gsscript.runtimeconfig.json / gs_script_api.h into snapshot."""
    runtime_config = os.path.join(engine, "assets", "scripting", "gsscript.runtimeconfig.json")
    api_header = os.path.join(engine, "src", "scripting", "gs_script_api.h")
    if not os.path.isfile(runtime_config):
        raise SystemExit(f"[sdk_pack] 缺少脚本运行时配置 {runtime_config}")
    if not os.path.isfile(api_header):
        raise SystemExit(f"[sdk_pack] 缺少脚本函数表头文件 {api_header}")
    managed_dir = os.path.join(stage, "managed")
    ref_dir = os.path.join(managed_dir, "ref")
    os.makedirs(ref_dir, exist_ok=True)
    shutil.copy2(runtime_config, os.path.join(managed_dir, "gsscript.runtimeconfig.json"))
    shutil.copy2(api_header, os.path.join(managed_dir, "gs_script_api.h"))
    copied = ["managed/gsscript.runtimeconfig.json", "managed/gs_script_api.h"]
    for cfg in configs:
        cfg_dir = os.path.join(engine, "x64", cfg)
        dll = os.path.join(cfg_dir, "GsScripting.dll")
        ref_dll = os.path.join(cfg_dir, "ref", "GsScripting.dll")
        if not os.path.isfile(dll) or not os.path.isfile(ref_dll):
            raise SystemExit(
                f"[sdk_pack] 缺少脚本运行时 {dll} / {ref_dll}（先运行 tools/build_scripts.ps1 -Config {cfg}）")
        shutil.copy2(dll, os.path.join(managed_dir, "GsScripting.dll"))
        shutil.copy2(ref_dll, os.path.join(ref_dir, "GsScripting.dll"))
        copied += ["managed/GsScripting.dll", "managed/ref/GsScripting.dll"]
        # 编辑器自带一份脚本运行时（双击可运行；项目脚本 DLL 在游戏/项目 build 目录）。
        bin_dir = os.path.join(stage, "bin", "x64", cfg)
        if os.path.isdir(bin_dir):
            shutil.copy2(dll, os.path.join(bin_dir, "GsScripting.dll"))
            shutil.copy2(runtime_config, os.path.join(bin_dir, "gsscript.runtimeconfig.json"))
            copied += [f"bin/x64/{cfg}/GsScripting.dll", f"bin/x64/{cfg}/gsscript.runtimeconfig.json"]
    api_version, sdk_version = parse_script_sdk_versions(engine)
    print(f"[sdk_pack] 拷贝脚本运行时 {len(copied)} 个文件（scriptSdk={sdk_version} apiVersion={api_version}）")
    return api_version, sdk_version


def copy_editors(engine: str, stage: str, configs: list[str]) -> None:
    """Copy GSEngineEditor.exe (+ SDL3.dll shadow copy) into bin/x64/<Cfg>/ of the snapshot.

    Windows DLL search only looks at the exe's own directory (not upward), so SDL3.dll is
    duplicated next to the editor to keep bin/x64/<Cfg>/ self-contained ("double-click runs").
    Missing exe is a hard failure: an incomplete editor binding is worse than no publish.
    """
    sdl_dll = os.path.join(engine, "third_party", "bin", "SDL3.dll")
    if not os.path.isfile(sdl_dll):
        raise SystemExit("[sdk_pack] 缺少 SDL3.dll（third_party/bin）")
    copied = []
    for cfg in configs:
        src = os.path.join(engine, "x64", cfg, "GSEngineEditor.exe")
        if not os.path.isfile(src):
            raise SystemExit(
                f"[sdk_pack] 缺少编辑器 {src}（{cfg} 构建失败/未构建；调试发布可用 -SkipEditor 显式排除编辑器）")
        dst_dir = os.path.join(stage, "bin", "x64", cfg)
        os.makedirs(dst_dir, exist_ok=True)
        shutil.copy2(src, os.path.join(dst_dir, "GSEngineEditor.exe"))
        shutil.copy2(sdl_dll, os.path.join(dst_dir, "SDL3.dll"))
        copied += [f"bin/x64/{cfg}/GSEngineEditor.exe", f"bin/x64/{cfg}/SDL3.dll"]
    print(f"[sdk_pack] 拷入编辑器 {len(copied)} 个文件（{', '.join(configs)}）")


def copy_assets(engine: str, stage: str) -> int:
    src = os.path.join(engine, "assets")
    dst = os.path.join(stage, "assets")
    shutil.copytree(src, dst)
    return sum(len(files) for _, _, files in os.walk(dst))


def check_boundary(stage: str) -> tuple[int, int, list[str]]:
    """Scan exported public headers (non-backend) for missing / forbidden includes.

    Returns (checked, skipped_backend, violations).
    """
    gs_root = os.path.join(stage, "include", "gs")
    tp_root = os.path.join(stage, "include", "third_party")
    checked = 0
    skipped = 0
    violations: list[str] = []

    for dirpath, _, files in os.walk(gs_root):
        for name in sorted(files):
            if not name.lower().endswith(".h"):
                continue
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, gs_root).replace("\\", "/")
            if "/backend/" in f"/{rel}":
                skipped += 1  # backend-private: physically blocked (missing third-party headers)
                continue
            checked += 1
            text = open(full, "r", encoding="utf-8", errors="replace").read()
            for inc in INCLUDE_RE.findall(text):
                inc_norm = inc.replace("\\", "/")
                if inc_norm in ("SDL.h", "SDL_main.h") or inc_norm.startswith("SDL3/"):
                    cand = os.path.join(tp_root, inc_norm)
                    if not os.path.exists(cand):
                        violations.append(f"{rel}: #include \"{inc}\" 在导出 third_party 中不存在")
                    continue
                if inc_norm.startswith(FORBIDDEN_PREFIXES):
                    violations.append(
                        f"{rel}: #include \"{inc}\" 命中未导出后端头（白名单外）")
                    continue
                cand_gs = os.path.join(gs_root, inc_norm)
                cand_tp = os.path.join(tp_root, inc_norm)
                cand_imgui = os.path.join(tp_root, "imgui", inc_norm)
                if os.path.exists(cand_gs) or os.path.exists(cand_tp) or os.path.exists(cand_imgui):
                    continue
                first = inc_norm.split("/", 1)[0]
                if first in ENGINE_TOP_DIRS:
                    violations.append(f"{rel}: #include \"{inc}\" 在导出 include/gs 中找不到")
                elif inc_norm.startswith(THIRD_PARTY_PREFIXES) or first in (
                        "glm", "nlohmann", "stb", "imgui", "SDL3"):
                    violations.append(
                        f"{rel}: #include \"{inc}\" 依赖未导出/缺失的 third_party 头")
                # otherwise: system header / stdlib — ignore
    return checked, skipped, violations


def cmd_pack(args: argparse.Namespace) -> int:
    engine = os.path.abspath(args.engine)
    stage = os.path.abspath(args.stage)
    configs = [c.strip() for c in args.configs.split(",") if c.strip()]
    if os.path.isdir(stage):
        shutil.rmtree(stage)
    os.makedirs(stage, exist_ok=True)

    n_headers = copy_headers(engine, stage)
    missing_required = [
        rel for rel in REQUIRED_PUBLIC_HEADERS
        if not os.path.isfile(os.path.join(stage, "include", "gs", rel))
    ]
    if missing_required:
        print("[sdk_pack] 必需公开头缺失（白名单校验失败）：" + ", ".join(missing_required))
        return 4
    print(f"[sdk_pack] 必需公开头白名单校验通过（{len(REQUIRED_PUBLIC_HEADERS)} 个，含 World 流送与地形）")
    tp = copy_third_party(engine, stage)
    copy_binaries(engine, stage, configs, args.version)
    script_api_version, script_sdk_version = parse_script_sdk_versions(engine)
    has_editor = not args.skip_editor
    if has_editor:
        copy_editors(engine, stage, configs)
    else:
        print("[sdk_pack] 警告：--skip-editor 生效，快照不含编辑器（hasEditor=false）")
    n_assets = copy_assets(engine, stage)
    script_api_version, script_sdk_version = copy_script_runtime(engine, stage, configs)
    print(f"[sdk_pack] 拷入公开头 {n_headers} 个、third_party {len(tp)} 组、assets {n_assets} 个文件")

    checked, skipped, violations = check_boundary(stage)
    if violations:
        print(f"[sdk_pack] 边界自检失败：扫描 {checked} 个公开头（跳过 {skipped} 个 backend 内部头），"
              f"发现 {len(violations)} 条违规：")
        for item in violations[:20]:
            print("  - " + item)
        if len(violations) > 20:
            print(f"  ... 其余 {len(violations) - 20} 条省略")
        return 3
    print(f"[sdk_pack] 边界自检通过：扫描 {checked} 个公开头（跳过 {skipped} 个 backend 内部头，"
          f"它们依赖未导出第三方向量头，属物理封死区）")

    files: dict[str, str] = {}
    total_bytes = 0
    for dirpath, _, names in os.walk(stage):
        for name in sorted(names):
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, stage).replace("\\", "/")
            if rel == "sdk.json":
                continue
            files[rel] = sha256_file(full)
            total_bytes += os.path.getsize(full)
    files = dict(sorted(files.items()))

    sdk_json = {
        "schema": 1,
        "version": args.version,
        "engineCommit": args.commit,
        "engineBranch": args.branch,
        "buildDate": args.build_date,
        "dirty": args.dirty.lower() == "true",
        "toolset": args.toolset,
        "configurations": configs,
        "hasEditor": has_editor,
        "scriptApiVersion": script_api_version,
        "scriptSdkVersion": script_sdk_version,
        "sizeBytes": total_bytes,
        "files": files,
    }
    with open(os.path.join(stage, "sdk.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(sdk_json, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"[sdk_pack] 已写入 sdk.json：{len(files)} 个文件，合计 {total_bytes / 1024 / 1024:.1f} MB，"
          f"dirty={sdk_json['dirty']} hasEditor={has_editor} toolset={args.toolset}")
    return 0


def cmd_register(args: argparse.Namespace) -> int:
    sdk_dir = os.path.abspath(args.sdk_dir)
    with open(os.path.join(sdk_dir, "sdk.json"), "r", encoding="utf-8") as f:
        meta = json.load(f)
    reg_path = os.path.abspath(args.registry)
    if os.path.isfile(reg_path):
        try:
            with open(reg_path, "r", encoding="utf-8") as f:
                reg = json.load(f)
        except Exception as exc:  # noqa: BLE001
            print(f"[sdk_pack] registry.json 解析失败，将重建: {exc}")
            reg = {"schema": 1, "versions": []}
    else:
        reg = {"schema": 1, "versions": []}
    if not isinstance(reg.get("versions"), list):
        reg["versions"] = []

    size = 0
    for dirpath, _, names in os.walk(sdk_dir):
        for name in names:
            size += os.path.getsize(os.path.join(dirpath, name))

    entry = {
        "version": meta.get("version", os.path.basename(sdk_dir)),
        "engineCommit": meta.get("engineCommit", ""),
        "engineBranch": meta.get("engineBranch", ""),
        "buildDate": meta.get("buildDate", ""),
        "dirty": bool(meta.get("dirty", False)),
        "toolset": meta.get("toolset", ""),
        "configurations": meta.get("configurations", []),
        "hasEditor": bool(meta.get("hasEditor", False)),
        "scriptApiVersion": meta.get("scriptApiVersion", ""),
        "scriptSdkVersion": meta.get("scriptSdkVersion", ""),
        "sizeBytes": size,
    }
    versions = [v for v in reg["versions"] if v.get("version") != entry["version"]]
    versions.insert(0, entry)
    reg["schema"] = 1
    reg["versions"] = versions
    with open(reg_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(reg, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"[sdk_pack] registry 已更新：{reg_path}（共 {len(versions)} 个版本，最新 {entry['version']}，"
          f"{size / 1024 / 1024:.1f} MB）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pack")
    p.add_argument("--engine", required=True)
    p.add_argument("--stage", required=True)
    p.add_argument("--version", required=True)
    p.add_argument("--configs", default="Debug,Release")
    p.add_argument("--dirty", default="false")
    p.add_argument("--commit", default="")
    p.add_argument("--branch", default="")
    p.add_argument("--toolset", default="")
    p.add_argument("--build-date", default="")
    p.add_argument("--skip-editor", action="store_true",
                   help="不把 GSEngineEditor.exe 放进快照（hasEditor=false，仅调试发布用）")
    p.set_defaults(func=cmd_pack)
    r = sub.add_parser("register")
    r.add_argument("--registry", required=True)
    r.add_argument("--sdk-dir", required=True)
    r.set_defaults(func=cmd_register)
    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
