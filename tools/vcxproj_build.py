#!/usr/bin/env python3
"""Headless x64 build driver for GSEngine-style .vcxproj files (no MSBuild needed).

Why this exists:
  The repo's CI / sandbox builds compile with cl.exe directly (MSBuild is not
  always reachable). This script parses the same ClCompile / Link / Lib /
  PostBuildEvent fields MSBuild would use — including per-file metadata such as
  <LanguageStandard_C>, <CompileAs>, <SDLCheck>, <AdditionalOptions> and
  <PreprocessorDefinitions> — expands the MSBuild macros we rely on
  ($(ProjectDir), $(Configuration), $(Platform), $(OutDir), $(IntDir),
  $(TargetName), $(GSSDK_DIR), ...), then compiles every ClCompile item and
  links / archives the result into the project's OutDir.

Usage:
  python tools/vcxproj_build.py <path\\to\\Project.vcxproj> -c Debug|Release [-t x64] [--clean]
  python tools/vcxproj_build.py <path\\to\\Project.vcxproj> -c Release --define NAME=VALUE
  python tools/vcxproj_build.py <path\\to\\Project.vcxproj> --print-flags -c Release

Exit code 0 only when every compile + link/archive step succeeded and no
compiler warning was emitted (warnings are reported; the script returns 1 on
warnings so "0 warning" acceptance is machine-checkable).
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

WINDOWS_KITS_INCLUDE = r"C:\Program Files (x86)\Windows Kits\10\Include"
WINDOWS_KITS_LIB = r"C:\Program Files (x86)\Windows Kits\10\Lib"

TOOL_BIN: str = ""


def find_msvc() -> tuple[str, str, str]:
    """Return (bin_dir, include_dir, lib_dir) for the MSVC toolchain."""
    candidates: list[str] = []
    env_bin = os.environ.get("GS_MSVC_BIN")
    if env_bin:
        candidates.append(env_bin)
    for root in (r"D:\Program Files\VS\VC\Tools\MSVC",
                 r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC",
                 r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC",
                 r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Tools\MSVC"):
        if os.path.isdir(root):
            for name in sorted(os.listdir(root), reverse=True):
                candidates.append(os.path.join(root, name, "bin", "Hostx64", "x64"))
    for bin_dir in candidates:
        if os.path.isfile(os.path.join(bin_dir, "cl.exe")):
            msvc_root = os.path.dirname(os.path.dirname(os.path.dirname(bin_dir)))
            return bin_dir, os.path.join(msvc_root, "include"), os.path.join(msvc_root, "lib", "x64")
    raise SystemExit("[vcxproj_build] 找不到 cl.exe（可通过 GS_MSVC_BIN 指定 MSVC bin 目录）")


def find_windows_sdk() -> tuple[str, str]:
    versions = []
    if os.path.isdir(WINDOWS_KITS_INCLUDE):
        versions = [d for d in os.listdir(WINDOWS_KITS_INCLUDE)
                    if os.path.isdir(os.path.join(WINDOWS_KITS_INCLUDE, d))]
    if not versions:
        raise SystemExit("[vcxproj_build] 找不到 Windows SDK（Windows Kits\\10\\Include）")
    ver = sorted(versions)[-1]
    return os.path.join(WINDOWS_KITS_INCLUDE, ver), os.path.join(WINDOWS_KITS_LIB, ver)


def tool_env() -> dict:
    global TOOL_BIN
    bin_dir, msvc_inc, msvc_lib = find_msvc()
    TOOL_BIN = bin_dir
    sdk_inc, sdk_lib = find_windows_sdk()
    env = os.environ.copy()
    env["PATH"] = bin_dir + os.pathsep + env.get("PATH", "")
    env["INCLUDE"] = os.pathsep.join([
        msvc_inc,
        os.path.join(sdk_inc, "ucrt"), os.path.join(sdk_inc, "shared"), os.path.join(sdk_inc, "um"),
    ])
    env["LIB"] = os.pathsep.join([
        msvc_lib,
        os.path.join(sdk_lib, "ucrt", "x64"), os.path.join(sdk_lib, "um", "x64"),
    ])
    return env


def tag_of(el: ET.Element) -> str:
    return el.tag.split("}")[-1]


COND_RE = re.compile(r"'\$\(Configuration\)\|\$\(Platform\)'\s*==\s*'([^']+)'")


def cond_matches(el: ET.Element, config: str, platform: str) -> bool:
    cond = el.attrib.get("Condition")
    if not cond:
        return True
    m = COND_RE.search(cond)
    if m:
        return m.group(1).lower() == f"{config}|{platform}".lower()
    return True


def expand(text: str, props: dict[str, str], stack: tuple[str, ...] = ()) -> str:
    """Expand $(Name) macros from props; unknown macros are left untouched."""
    def repl(m: re.Match) -> str:
        name = m.group(1).lower()
        if name in stack:
            return m.group(0)
        if name in props and props[name] is not None:
            return expand(props[name], props, stack + (name,))
        return m.group(0)
    return re.sub(r"\$\(([A-Za-z_][A-Za-z0-9_]*)\)", repl, text or "")


def split_list(text: str) -> list[str]:
    items = []
    for raw in (text or "").split(";"):
        token = raw.strip()
        if token and "%(" not in token:
            items.append(token)
    return items


@dataclass
class ClOptions:
    includes: list[str] = field(default_factory=list)
    defines: list[str] = field(default_factory=list)
    disable_warnings: list[str] = field(default_factory=list)
    options: list[str] = field(default_factory=list)
    lang_std: str = "stdcpp20"
    warning_level: str = "Level3"
    treat_errors: list[str] = field(default_factory=list)
    conformance: bool = False
    sdl_check: bool = False


@dataclass
class SourceItem:
    path: str
    meta: dict[str, str] = field(default_factory=dict)


@dataclass
class Project:
    path: str
    project_dir: str
    config: str
    platform: str
    props: dict[str, str]
    cl: ClOptions
    link_dirs: list[str]
    link_deps: list[str]
    subsystem: str
    post_build: list[str]
    sources: list[SourceItem]


def parse_project(vcxproj: str, config: str, platform: str, _depth: int = 0) -> Project:
    vcxproj = os.path.abspath(vcxproj)
    project_dir = os.path.dirname(vcxproj) + os.sep
    props: dict[str, str] = {
        "projectdir": project_dir,
        "solutiondir": project_dir,
        "configuration": config,
        "platform": platform,
        "targetname": os.path.splitext(os.path.basename(vcxproj))[0],
        "targetext": ".exe",
        "outdir": os.path.join(project_dir, config) + os.sep,
        "intdir": os.path.join(project_dir, "obj", config) + os.sep,
        "gssdk_dir": "",
    }
    tree = ET.parse(vcxproj)
    root = tree.getroot()

    cl = ClOptions()
    link_dirs: list[str] = []
    link_deps: list[str] = []
    project_refs: list[str] = []
    subsystem = "Console"
    post_build: list[str] = []
    sources: list[SourceItem] = []
    config_type = "Application"

    for group in root:
        tag = tag_of(group)
        if not cond_matches(group, config, platform):
            continue
        if tag == "PropertyGroup":
            for child in group:
                name = tag_of(child).lower()
                props[name] = (child.text or "").strip()
        elif tag == "ItemDefinitionGroup":
            for tool in group:
                tname = tag_of(tool)
                if tname == "ClCompile":
                    for opt in tool:
                        oname = tag_of(opt)
                        val = (opt.text or "").strip()
                        if oname == "AdditionalIncludeDirectories":
                            cl.includes += split_list(val)
                        elif oname == "PreprocessorDefinitions":
                            cl.defines += split_list(val)
                        elif oname == "AdditionalOptions":
                            cl.options += [t for t in val.split() if "%(" not in t]
                        elif oname == "DisableSpecificWarnings":
                            cl.disable_warnings += split_list(val)
                        elif oname == "LanguageStandard":
                            cl.lang_std = val
                        elif oname == "WarningLevel":
                            cl.warning_level = val
                        elif oname == "TreatSpecificWarningsAsErrors":
                            cl.treat_errors += split_list(val)
                        elif oname == "ConformanceMode":
                            cl.conformance = val.lower() == "true"
                        elif oname == "SDLCheck":
                            cl.sdl_check = val.lower() == "true"
                elif tname == "Link":
                    for opt in tool:
                        oname = tag_of(opt)
                        val = (opt.text or "").strip()
                        if oname == "AdditionalLibraryDirectories":
                            link_dirs += split_list(val)
                        elif oname == "AdditionalDependencies":
                            link_deps += split_list(val)
                        elif oname == "SubSystem":
                            subsystem = val
                elif tname == "PostBuildEvent":
                    for opt in tool:
                        if tag_of(opt) == "Command":
                            post_build.append(opt.text or "")
        elif tag == "ItemGroup":
            for item in group:
                if tag_of(item) == "ClCompile" and "Include" in item.attrib:
                    meta: dict[str, str] = {}
                    for child in item:
                        if cond_matches(child, config, platform):
                            meta[tag_of(child).lower()] = (child.text or "").strip()
                    sources.append(SourceItem(item.attrib["Include"].replace("\\", os.sep), meta))
                elif tag_of(item) == "ProjectReference" and "Include" in item.attrib:
                    project_refs.append(item.attrib["Include"].replace("\\", os.sep))
        if tag == "PropertyGroup":
            ct = props.get("configurationtype", "")
            if ct:
                config_type = ct
    props["configurationtype"] = config_type
    if config_type.lower() == "staticlibrary":
        props["targetext"] = ".lib"

    def ex(s: str) -> str:
        return expand(s, props)

    cl.includes = [os.path.normpath(ex(p)) for p in cl.includes]
    cl.defines = [ex(d) for d in cl.defines]
    cl.options = [ex(o) for o in cl.options]
    link_dirs = [os.path.normpath(ex(p)) for p in link_dirs]
    link_deps = [ex(p) for p in link_deps]
    post_build = [ex(p) for p in post_build]
    props["outdir"] = os.path.normpath(ex(props["outdir"])) + os.sep
    props["intdir"] = os.path.normpath(ex(props["intdir"])) + os.sep
    props["targetname"] = ex(props["targetname"])
    # MSBuild 的 <ProjectReference> 会隐式链接被引用工程的输出库（如编辑器 → GSEngine.lib）；
    # 这里按同一套解析口径把它折算成 link_deps，避免调用方手工补库路径。
    if _depth < 3:
        for ref in project_refs:
            ref_path = os.path.normpath(os.path.join(project_dir, ref))
            if not os.path.isfile(ref_path):
                continue
            ref_project = parse_project(ref_path, config, platform, _depth + 1)
            lib_path = os.path.join(ref_project.props["outdir"],
                                    ref_project.props["targetname"] + ".lib")
            link_deps.append(os.path.normpath(lib_path))
    return Project(vcxproj, project_dir, config, platform, props, cl, link_dirs, link_deps,
                   subsystem, post_build, sources)


def compile_flags(project: Project, item: SourceItem | None = None) -> list[str]:
    cl = project.cl
    meta = item.meta if item is not None else {}
    is_c = item is not None and item.path.lower().endswith(".c")

    lang_std = cl.lang_std
    lang_std_c = ""
    warning_level = cl.warning_level
    treat_errors = list(cl.treat_errors)
    disable_warnings = list(cl.disable_warnings)
    defines = list(cl.defines)
    options = list(cl.options)
    sdl = cl.sdl_check
    conformance = cl.conformance
    ehsc = not is_c
    rtti = True
    compile_as = ""
    optimization = ""

    for key, val in meta.items():
        if key == "languagestandard":
            lang_std = val
        elif key == "languagestandard_c":
            lang_std_c = val
        elif key == "warninglevel":
            warning_level = val
        elif key == "treatspecificwarningsaserrors":
            treat_errors = split_list(val)
        elif key == "disablespecificwarnings":
            disable_warnings = split_list(val)
        elif key == "preprocessordefinitions":
            merged = val.replace("%(PreprocessorDefinitions)", ";".join(cl.defines))
            defines = split_list(merged)
        elif key == "additionaloptions":
            merged = val.replace("%(AdditionalOptions)", " ".join(cl.options))
            options = [t for t in merged.split() if "%(" not in t]
        elif key == "sdlcheck":
            sdl = val.lower() == "true"
        elif key == "conformancemode":
            conformance = val.lower() == "true"
        elif key == "exceptionhandling":
            ehsc = val.lower() != "false" and not is_c
        elif key == "runtimetypeinfo":
            rtti = val.lower() != "false"
        elif key == "compileas":
            compile_as = val.lower()
        elif key == "optimization":
            optimization = val.lower()

    flags = ["-nologo", "-c", "-Z7"]
    if ehsc:
        flags.append("-EHsc")
    if compile_as == "compileasc":
        flags.append("-TC")
    elif compile_as == "compileascpp":
        flags.append("-TP")
    if is_c:
        flags.append("-std:" + (lang_std_c.replace("stdc", "c") if lang_std_c else "c17"))
    else:
        if lang_std == "stdcpp20":
            flags.append("-std:c++20")
        elif lang_std:
            flags.append("-std:" + lang_std.replace("stdcpp", "c++"))
    # 优化/CRT 口径对 C 与 C++ 一致（MSBuild 的 RuntimeLibrary 默认对全部 ClCompile 生效）：
    # 混用 /MT 与 /MD 会触发 LNK4098 且在跨模块堆上埋雷。
    if optimization == "disabled" or project.config.lower() == "debug":
        flags.append("-Od")
    else:
        flags += ["-O2", "-Ob2"]
    if project.config.lower() == "debug":
        flags.append("-MDd")
        if not any(d.upper() == "_DEBUG" for d in defines):
            flags.append("-D_DEBUG")
    else:
        flags.append("-MD")
        if not any(d.upper() == "NDEBUG" for d in defines):
            flags.append("-DNDEBUG")
    if warning_level:
        flags.append("-" + warning_level.replace("Level", "W"))
    for w in treat_errors:
        flags.append("-we" + w)
    if conformance:
        flags.append("-permissive-")
    if sdl:
        flags.append("-sdl")
    if not rtti:
        flags.append("-GR-")
    for d in defines:
        flags.append("-D" + d)
    for d in disable_warnings:
        flags.append("-wd" + d)
    for inc in cl.includes:
        flags.append("-I" + inc)
    for opt in options:
        flags.append(opt.replace("/", "-", 1) if opt.startswith("/") else opt)
    return flags


def decode_tool_output(data: bytes) -> str:
    """MSVC 工具按本地代码页（中文 Windows 为 GBK）输出诊断；先按 UTF-8 尝试，失败回退 mbcs。"""
    if not data:
        return ""
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        try:
            return data.decode("mbcs", errors="replace")
        except Exception:
            return data.decode("utf-8", errors="replace")


def run_compile(project: Project, item: SourceItem, env: dict) -> tuple[str, int, str, str]:
    int_dir = project.props["intdir"]
    src = item.path
    obj_name = src.replace("\\", "_").replace("/", "_") + ".obj"
    obj = os.path.join(int_dir, obj_name)
    cmd = [os.path.join(TOOL_BIN, "cl.exe")] + compile_flags(project, item) + [f"-Fo{obj}", src]
    r = subprocess.run(cmd, cwd=project.project_dir, env=env, capture_output=True)
    text = decode_tool_output(r.stdout) + decode_tool_output(r.stderr)
    return src, r.returncode, text, obj


def link_executable(project: Project, objs: list[str], out_path: str, env: dict) -> tuple[int, str]:
    rsp_path = os.path.join(project.props["intdir"], "link.rsp")
    os.makedirs(project.props["intdir"], exist_ok=True)
    with open(rsp_path, "w", encoding="mbcs", newline="\r\n") as f:
        for obj in objs:
            f.write(f'"{obj}"\n')
    cmd = [os.path.join(TOOL_BIN, "link.exe"), "-NOLOGO", f"-OUT:{out_path}",
           f"-SUBSYSTEM:{project.subsystem}"]
    if project.config.lower() == "release":
        cmd.append("-OPT:REF")
    else:
        cmd += ["-OPT:NOREF", "-OPT:NOICF"]
    for d in project.link_dirs:
        cmd.append(f"-LIBPATH:{d}")
    cmd.append(f"@{rsp_path}")
    for dep in project.link_deps:
        dep_path = dep
        if not os.path.isabs(dep_path) and not any(sep in dep_path for sep in ("\\", "/")):
            for d in project.link_dirs:
                cand = os.path.join(d, dep_path)
                if os.path.isfile(cand):
                    dep_path = cand
                    break
                cand2 = os.path.join(d, dep_path + ".lib")
                if os.path.isfile(cand2):
                    dep_path = cand2
                    break
        cmd.append(dep_path)
    r = subprocess.run(cmd, cwd=project.project_dir, env=env, capture_output=True)
    return r.returncode, decode_tool_output(r.stdout) + decode_tool_output(r.stderr)


def archive_static(project: Project, objs: list[str], out_path: str, env: dict) -> tuple[int, str]:
    rsp_path = os.path.join(project.props["intdir"], "lib.rsp")
    os.makedirs(project.props["intdir"], exist_ok=True)
    with open(rsp_path, "w", encoding="mbcs", newline="\r\n") as f:
        for obj in objs:
            f.write(f'"{obj}"\n')
    cmd = [os.path.join(TOOL_BIN, "lib.exe"), "-NOLOGO", f"-OUT:{out_path}", f"@{rsp_path}"]
    r = subprocess.run(cmd, cwd=project.project_dir, env=env, capture_output=True)
    return r.returncode, decode_tool_output(r.stdout) + decode_tool_output(r.stderr)


COPY_RE = re.compile(r'copy\s+/[yY]\s+"([^"]+)"\s+"([^"]+)"', re.IGNORECASE)


class PostBuildError(RuntimeError):
    pass


def _same_file_content(a: str, b: str) -> bool:
    try:
        if os.path.getsize(a) != os.path.getsize(b):
            return False
        with open(a, "rb") as fa, open(b, "rb") as fb:
            while True:
                ca = fa.read(1 << 20)
                cb = fb.read(1 << 20)
                if ca != cb:
                    return False
                if not ca:
                    return True
    except OSError:
        return False


def run_post_build(project: Project, out_dir: str) -> list[str]:
    logs = []
    # MSBuild 执行 PostBuildEvent 时的 cwd 是项目目录；vcxproj 里 $(GSSDK_DIR) 等常展开为
    # 相对项目目录的路径（如游戏模板的 ..\..\..\..\gs-sdk\<ver>\），需按项目目录解析。
    base = project.project_dir
    for command in project.post_build:
        for m in COPY_RE.finditer(command):
            src, dst = m.group(1), m.group(2)
            if not os.path.isabs(src):
                src = os.path.normpath(os.path.join(base, src))
            if not os.path.isabs(dst):
                dst = os.path.normpath(os.path.join(base, dst))
            if dst.endswith(("\\", "/")) or os.path.isdir(dst):
                dst = os.path.join(dst, os.path.basename(src))
            if not os.path.isfile(src):
                logs.append(f"[post-build] 拷贝源不存在: {src}")
                continue
            # 对齐 vcxproj 的 `fc /b src dst || copy /Y ...` 语义：内容相同就不复制。
            # 正在运行的程序可能已加载目标 DLL（如管理器占着 x64/Debug/SDL3.dll），强制复制会报 WinError 32。
            if os.path.exists(dst) and _same_file_content(src, dst):
                logs.append(f"[post-build] unchanged {os.path.basename(src)} -> {dst}（跳过复制）")
                continue
            try:
                shutil.copy2(src, dst)
            except PermissionError as exc:
                raise PostBuildError(
                    f"无法覆盖 {dst}：{exc.strerror or exc}。该文件可能正被运行中的程序占用"
                    f"（例如 GSEngineEditor.exe / GSEngineManager.exe 加载了 SDL3.dll），请关闭后重试"
                ) from exc
            logs.append(f"[post-build] copy {os.path.basename(src)} -> {dst}")
    return logs


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("vcxproj")
    ap.add_argument("-c", "--config", default="Debug", choices=["Debug", "Release"])
    ap.add_argument("-t", "--platform", default="x64")
    ap.add_argument("--clean", action="store_true")
    ap.add_argument("--jobs", type=int, default=min(16, (os.cpu_count() or 4)))
    ap.add_argument("--define", action="append", default=[], metavar="NAME=VALUE",
                    help="inject extra preprocessor definition(s) (e.g. GS_ENGINE_COMMIT=abc1234)")
    ap.add_argument("--print-flags", action="store_true")
    args = ap.parse_args()

    project = parse_project(args.vcxproj, args.config, args.platform)
    # 工程里声明的 $(GsEngineCommit) 等外部宏在无 MSBuild 时无法展开：丢弃未展开项，改用 --define 注入。
    project.cl.defines = [d for d in project.cl.defines if "$(" not in d] + [d for d in args.define if d]
    if args.print_flags:
        print("PROJECT:", project.path)
        print("OUT:", project.props["outdir"] + project.props["targetname"] + project.props["targetext"])
        print("INT:", project.props["intdir"])
        print("INCLUDES:", project.cl.includes)
        print("DEFINES:", project.cl.defines)
        print("LDIRS:", project.link_dirs)
        print("LDEPS:", project.link_deps)
        print("SOURCES:", len(project.sources))
        print("FLAGS:", " ".join(compile_flags(project)))
        return 0

    for p in project.cl.includes:
        if "$(" in p:
            print(f"[vcxproj_build] 未展开的宏仍在包含路径里: {p}")
            return 2
    if "$(" in project.props["outdir"]:
        print(f"[vcxproj_build] 未展开的宏仍在 OutDir 里: {project.props['outdir']}")
        return 2

    env = tool_env()
    int_dir = project.props["intdir"]
    out_dir = project.props["outdir"]
    if args.clean and os.path.isdir(int_dir):
        shutil.rmtree(int_dir)
    os.makedirs(int_dir, exist_ok=True)
    os.makedirs(out_dir, exist_ok=True)

    if not project.sources:
        print("[vcxproj_build] 没有 ClCompile 项")
        return 2

    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futs = [pool.submit(run_compile, project, s, env) for s in project.sources]
        for f in concurrent.futures.as_completed(futs):
            results.append(f.result())

    failed = [(s, o) for s, rc, o, _ in results if rc != 0]
    warned = [(s, o) for s, rc, o, _ in results if rc == 0 and re.search(r"\bwarning\b", o, re.I)
              and "warning(s)" not in o.lower()]
    print(f"[vcxproj_build] {os.path.basename(project.path)} [{args.config}|{args.platform}] "
          f"sources={len(project.sources)} compiled={len(results) - len(failed)} "
          f"failed={len(failed)} warnings={len(warned)}")
    for s, o in failed[:10]:
        print(f"--- FAIL {s}\n{o[-2500:]}")
    for s, o in warned[:10]:
        print(f"--- WARN {s}\n{o[-800:]}")
    if failed:
        return 1
    if warned:
        return 1

    objs = sorted(obj for _, _, _, obj in results)
    target = os.path.join(out_dir, project.props["targetname"] + project.props["targetext"])
    config_type = project.props.get("configurationtype", "Application").lower()
    if config_type == "staticlibrary":
        rc, out = archive_static(project, objs, target, env)
        step = "lib"
    else:
        rc, out = link_executable(project, objs, target, env)
        step = "link"
    print(f"[vcxproj_build] {step} rc={rc} -> {target}")
    if out.strip():
        print(out.strip()[-1500:])
    if rc != 0:
        return rc
    if re.search(r"warning LNK\d+", out, re.IGNORECASE):
        print("[vcxproj_build] 链接阶段出现 warning LNK，按 0 warning 口径判失败")
        return 1
    try:
        for line in run_post_build(project, out_dir):
            print(line)
    except PostBuildError as exc:
        print(f"[vcxproj_build] post-build 失败: {exc}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
