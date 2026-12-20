#!/usr/bin/env python3
"""一键构建 + 校验 + 生成安装脚本。

为什么要有这个东西
------------------
之前吃过两次亏，都是流程问题不是代码问题：

1. 改了源码，切个新名字 -DMO_IME_OUT=mo_ime_v62 重新编译，CMake 只做增量
   链接，text_service.cpp.obj 还是旧的。DLL 生成时间新、内容旧，看起来
   成功了，实际那一版修复根本没进去。用户装上继续踩同一个 bug。

2. 说「双击 install_v63.bat」，但那个文件根本不存在 —— 脚本是手工 sed
   出来的，跳了版本就漏了。

这个脚本把三件事绑在一起，缺一不可：
  构建 → 校验 obj 比源码新 → 生成 install_vXX.bat

用法
----
    python build.py              # 版本号自动 +1，默认 Release 构建
    python build.py --ver 63     # 指定版本号
    python build.py --clean      # 先全量清理再编（慢，但最保险）
    python build.py --debug      # 用 Debug 构建（默认 Release）
    python build.py --no-install # 不生成安装脚本

自动版本号同时参考 build/mo_ime_vNN.dll 和根目录 install_vNN.bat，
干净克隆也不会从 v1 重来而覆盖已跟踪的安装脚本。

退出码非 0 表示有问题，调用方（人或 agent）必须当失败处理。
"""

import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(ROOT, "build")
DATA = os.path.join(ROOT, "data")

# 需要校验「obj 比源码新」的目标。这些是改动最频繁、出问题最多的文件。
# 不是全部源文件 —— 只盯那些改了却容易没编进去的。
WATCHED = [
    ("src/tsf/text_service.cpp", "mo_ime.dir"),
    ("src/engine/syllable.cpp", "mo_engine.dir"),
    ("src/engine/cand.cpp", "mo_engine.dir"),
    ("src/engine/lexicon.cpp", "mo_engine.dir"),
    ("src/engine/seed.cpp", "mo_engine.dir"),
    ("src/tsf/lang_bar.cpp", "mo_ime.dir"),
]

# 哈希记录文件：存「上次成功构建时每个源文件的内容哈希」。
# 这是抓「源码变了但 mtime 没变」的唯一可靠手段。
HASH_RECORD = "build/.src_hashes.json"


def log(msg):
    print(msg, flush=True)


def die(msg):
    print("\n" + "=" * 60)
    print("  失败: " + msg)
    print("=" * 60, flush=True)
    sys.exit(1)


# ---------------------------------------------------------------- 工具链

def find_vs():
    """找 MSVC 目录。版本号会变，所以用通配符而不是写死。"""
    pats = [
        r"C:/Program Files/Microsoft Visual Studio/*/*/VC/Tools/MSVC/*",
        r"C:/Program Files (x86)/Microsoft Visual Studio/*/*/VC/Tools/MSVC/*",
    ]
    for p in pats:
        hits = sorted(glob.glob(p))
        if hits:
            return hits[-1].replace("/", "\\")
    return None


def find_cmake():
    pats = [
        r"C:/Program Files/Microsoft Visual Studio/*/*/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe",
        r"C:/Program Files/CMake/bin/cmake.exe",
    ]
    for p in pats:
        hits = sorted(glob.glob(p))
        if hits:
            return hits[-1].replace("/", "\\")
    # PATH 里找
    hit = shutil.which("cmake")
    return hit


def find_sdk():
    pats = r"C:/Program Files (x86)/Windows Kits/10/Include/*"
    hits = sorted(glob.glob(pats))
    return hits[-1] if hits else None


def build_env():
    """拼 INCLUDE / LIB。MSVC 的 cl.exe 靠环境变量找头文件和库。"""
    vs = find_vs()
    sdk_inc = find_sdk()
    if not vs:
        die("找不到 MSVC（Visual Studio 的 VC/Tools/MSVC 目录）")
    if not sdk_inc:
        die("找不到 Windows SDK Include 目录")

    sdk_root = os.path.dirname(os.path.dirname(sdk_inc))   # .../Windows Kits/10
    ver = os.path.basename(os.path.normpath(sdk_inc))

    inc = [os.path.join(vs, "include")]
    for sub in sorted(os.listdir(sdk_inc)):
        d = os.path.join(sdk_inc, sub)
        if os.path.isdir(d):
            inc.append(d)

    lib = [
        os.path.join(vs, "lib", "x64"),
        os.path.join(sdk_root, "Lib", ver, "ucrt", "x64"),
        os.path.join(sdk_root, "Lib", ver, "um", "x64"),
    ]

    env = dict(os.environ)
    env["INCLUDE"] = ";".join(inc)
    env["LIB"] = ";".join(lib)

    # Ninja 在 VS 的 CommonExtensions 里，不在 PATH 上 —— 不补进去
    # cmake -G Ninja 会报 "CMAKE_MAKE_PROGRAM not found"
    # vs = .../Community/VC/Tools/MSVC/14.51.36231 → 上 4 层到 Community
    vs_ide = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(vs))))
    ninja_dir = os.path.join(vs_ide, "Common7", "IDE", "CommonExtensions",
                             "Microsoft", "CMake", "Ninja")
    if os.path.isdir(ninja_dir):
        env["PATH"] = ninja_dir + os.pathsep + env.get("PATH", "")
    log("  MSVC : %s" % vs)
    log("  SDK  : %s" % ver)
    return env


# ---------------------------------------------------------------- 版本号

def next_version():
    """扫描已有版本号（build/ 的 mo_ime_vNN.dll 与根目录 install_vNN.bat），取最大 +1。

    不能只看 build/：干净克隆没有构建产物，否则会从 v1 重新开始并覆盖
    已被版本库跟踪的 install_v1.bat。两个来源取最大可保证单调递增。
    """
    best = 0
    patterns = [
        (os.path.join(BUILD, "mo_ime_v*.dll"), r"mo_ime_v(\d+)\.dll$"),
        (os.path.join(ROOT, "install_v*.bat"), r"install_v(\d+)\.bat$"),
    ]
    for pattern, rx in patterns:
        for f in glob.glob(pattern):
            m = re.search(rx, os.path.basename(f))
            if m:
                best = max(best, int(m.group(1)))
    return best + 1


# ---------------------------------------------------------------- 构建

def run_build(cmake, env, out_name, clean, debug=False):
    # Ninja 生成器下 CMake 默认找不到 MSVC 的 cl.exe（它不在 PATH 上）。
    # 必须显式给出 cl.exe 路径 —— 值取自 MoIME 原来那份 CMakeCache。
    cl = os.path.join(find_vs(), "bin", "Hostx64", "x64", "cl.exe")
    # rc.exe / mt.exe 在 Windows SDK 的 bin/<ver>/x64 里，同样不在 PATH 上。
    sdk_inc = find_sdk()
    sdk_ver = os.path.basename(os.path.normpath(sdk_inc)) if sdk_inc else ""
    sdk_bin = os.path.join(os.path.dirname(os.path.dirname(sdk_inc)), "bin", sdk_ver, "x64")
    # 显式指定构建类型：CMakeCache 里的旧值（可能来自一次调试构建）不会
    # 被 CMakeLists 的 if(NOT CMAKE_BUILD_TYPE) 覆盖 —— 这会让默认发布版
    # 悄悄变成 20MB 的 Debug DLL，且编译优化全部关闭。
    build_type = "Debug" if debug else "Release"
    args = [cmake, "-S", ROOT, "-B", BUILD, "-G", "Ninja",
            "-DCMAKE_C_COMPILER=" + cl, "-DCMAKE_CXX_COMPILER=" + cl,
            "-DCMAKE_MT=" + os.path.join(sdk_bin, "mt.exe").replace("\\", "/"),
            "-DCMAKE_RC_COMPILER=" + os.path.join(sdk_bin, "rc.exe").replace("\\", "/"),
            "-DCMAKE_BUILD_TYPE=" + build_type,
            "-DMO_IME_OUT=" + out_name]
    log("\n[1/5] 配置 " + out_name)
    r = subprocess.run(args, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        print(r.stdout[-3000:])
        print(r.stderr[-3000:])
        die("CMake 配置失败")

    if clean:
        log("\n[2/5] 全量清理（--clean）")
        r = subprocess.run([cmake, "--build", BUILD, "--target", "clean"],
                           env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
        # clean 失败不致命，继续

    log("\n[2/5] 编译")
    t0 = time.time()
    r = subprocess.run([cmake, "--build", BUILD], env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    dt = time.time() - t0
    out = (r.stdout or "") + (r.stderr or "")
    if r.returncode != 0:
        print(out[-4000:])
        die("编译失败")

    # 打印编了几个文件，确认不是「只链接」
    compiled = len(re.findall(r"Building CXX object", out))
    linked = len(re.findall(r"Linking CXX (shared|executable)", out))
    log("  完成：编译 %d 个 .obj，链接 %d 个产物，耗时 %.1fs" % (compiled, linked, dt))
    return compiled


def snapshot_sources():
    """构建前快照：这一步是为「构建后能否证明确实重编了」做准备。

    为什么要两次快照：
    构建后只看「obj 比源码新」是不够的 —— 如果源码 mtime 被回拨（git
    checkout、解压覆盖、手工 touch -d），obj 一直「比源码新」，但内容是
    旧的。这时必须靠内容哈希。

    做法：构建前记下每个被监控源文件的 (hash, mtime, 对应obj的mtime)。
    构建后再记一次，逐项对比：
      - obj 的 mtime 必须变了（证明真的重编了）
      - 若源的 hash 变了，obj 的 mtime 必须变（证明这次编译吃到了新内容）
    """
    import hashlib

    snap = {}
    obj_dirs = [
        os.path.join(BUILD, "CMakeFiles", "mo_ime.dir"),
        os.path.join(BUILD, "CMakeFiles", "mo_engine.dir"),
    ]
    for rel_src, _ in WATCHED:
        src = os.path.join(ROOT, rel_src.replace("/", os.sep))
        if not os.path.exists(src):
            continue
        with open(src, "rb") as f:
            digest = hashlib.sha256(f.read()).hexdigest()
        obj = None
        for od in obj_dirs:
            cand = os.path.join(od, rel_src.replace("/", os.sep) + ".obj")
            if os.path.exists(cand):
                obj = cand
                break
        snap[rel_src] = {
            "hash": digest,
            "mtime": os.path.getmtime(src),
            "obj": obj,
            "obj_mtime": os.path.getmtime(obj) if obj and os.path.exists(obj) else 0,
        }
    return snap


def verify_objects(compiled, snap):
    """校验编译产物确实反映了当前源码。

    核心判据只有一条：**源码内容变了吗？变了就必须重编，重编了 obj
    mtime 就必须变。** 其余都是辅助。

    为什么不能只靠 mtime：源码 mtime 被回拨（git checkout、解压覆盖、
    touch -d）之后，obj 一直「比源码新」，时间戳判据完全失效 ——
    实测 seed.cpp 内容改了、mtime 拨到 2025，脚本照样报通过。

    所以引入持久化的内容哈希记录：
      - 每次成功构建后把各源文件的 sha256 写进 build/.src_hashes.json
      - 下次构建时对比：hash 变了 → 必须看到 obj mtime 变化
    """
    import hashlib
    import json

    log("\n[3/5] 校验编译产物")
    problems = []

    hash_path = os.path.join(ROOT, HASH_RECORD.replace("/", os.sep))
    prev_hashes = {}
    if os.path.exists(hash_path):
        try:
            with open(hash_path, "r", encoding="utf-8") as f:
                prev_hashes = json.load(f)
        except (ValueError, OSError):
            prev_hashes = {}

    cur_hashes = {}
    for rel_src, info in snap.items():
        obj = info["obj"]
        if not obj:
            problems.append("%s 找不到对应 .obj（没参与构建）" % rel_src)
            continue

        obj_m_now = os.path.getmtime(obj) if os.path.exists(obj) else 0
        src_m_now = info["mtime"]
        cur_hashes[rel_src] = info["hash"]

        # ① obj 不该比源码旧（常规情况）
        if obj_m_now + 1 < src_m_now:
            problems.append(
                "%s 的 .obj 比源码旧 %.0fs" % (rel_src, src_m_now - obj_m_now))
            continue

        # ② 源码内容变了 → obj 必须重编
        prev = prev_hashes.get(rel_src)
        if prev is not None and prev != info["hash"]:
            if obj_m_now == info["obj_mtime"]:
                # hash 变了但 obj 的 mtime 一动没动 = 没重编
                problems.append(
                    "%s 内容已变，但 .obj 没重新编译"
                    "（源码 %s，obj %s）"
                    % (rel_src,
                       time.strftime("%m-%d %H:%M", time.localtime(src_m_now)),
                       time.strftime("%m-%d %H:%M", time.localtime(obj_m_now))))
                continue
            log("  %s 内容变更 → 已重编" % rel_src)
            continue

        # ③ 首次构建（没有历史记录）时，只能靠时间戳兜底：
        #    obj 必须晚于源码。上面 ① 已经查过。
        if prev is None and compiled == 0 and obj_m_now + 60 < src_m_now:
            problems.append(
                "%s 首次构建但 obj 明显比源码旧，可能用了旧产物" % rel_src)

    if problems:
        for p in problems:
            log("  ✗ " + p)
        die("校验不通过：源码改了但没重新编译。\n"
            "     处理：python build.py --clean 全量重编")

    # 全部通过才写记录 —— 失败时保留旧记录，下次还能抓到
    dirty = {k: v for k, v in prev_hashes.items() if k not in cur_hashes}
    dirty.update(cur_hashes)
    os.makedirs(os.path.dirname(hash_path), exist_ok=True)
    with open(hash_path, "w", encoding="utf-8") as f:
        json.dump(dirty, f, indent=1, ensure_ascii=False)

    log("  %d 个关键源文件通过（本次编译 %d 个 obj）" % (len(cur_hashes), compiled))


def verify_dll(out_name):
    dll = os.path.join(BUILD, out_name + ".dll")
    log("\n[4/5] 校验 DLL")
    if not os.path.exists(dll):
        die("DLL 不存在: %s" % dll)

    # DLL 必须比所有关键 obj 新，否则是旧产物
    dll_m = os.path.getmtime(dll)
    for _, od in WATCHED:
        pass
    obj_dirs = [
        os.path.join(BUILD, "CMakeFiles", "mo_ime.dir"),
        os.path.join(BUILD, "CMakeFiles", "mo_engine.dir"),
    ]
    newest_obj = 0
    for od in obj_dirs:
        for root, _, files in os.walk(od):
            for f in files:
                if f.endswith(".obj"):
                    newest_obj = max(newest_obj, os.path.getmtime(os.path.join(root, f)))
    if newest_obj > dll_m + 1:
        die("DLL 比最新的 .obj 旧 —— 链接没跑或跑在编译之前")

    size = os.path.getsize(dll)
    log("  %s  %.1f KB  %s"
        % (os.path.basename(dll), size / 1024.0,
           time.strftime("%m-%d %H:%M:%S", time.localtime(dll_m))))
    return dll


# ---------------------------------------------------------------- 词库同步

def sync_dicts():
    """把 data/ 里的词库同步到 build/。

    🔴 TextService::load_lexicon() 从 dll_dir() 读，也就是 build/。
    以前这一步全靠手工拷 —— 重编词库后忘了拷，输入法就还在用旧词库，
    而且表面完全正常（词库能加载、候选能出，只是内容旧）。
    「süe 修好了但打出来还是错的」那种诡异现象，根源可能就是这里。

    比较 mtime 决定要不要拷，避免每次都写 19MB。
    """
    log("\n[4.5/5] 同步词库到 build/")
    pairs = [("mo.mo", os.path.join(BUILD, "mo.mo")),
             ("word.mo", os.path.join(BUILD, "word.mo"))]
    for name, dst in pairs:
        src = os.path.join(DATA, name)
        if not os.path.exists(src):
            log("  跳过 %s（data 里没有）" % name)
            continue
        if os.path.exists(dst) and os.path.getmtime(dst) >= os.path.getmtime(src):
            log("  %-8s 已是最新" % name)
            continue
        shutil.copy2(src, dst)
        log("  %-8s 已同步（%.1f MB）" % (name, os.path.getsize(dst) / 1048576.0))


# ---------------------------------------------------------------- 安装脚本

def gen_install(out_name, ver):
    """生成 install_vXX.bat。

    模板从已有的 install_v*.bat 取（保持 ASCII-only 那段注释和提权逻辑），
    只替换版本号。找不到模板才用内置的。
    """
    log("\n[5/5] 生成安装脚本")
    dst = os.path.join(ROOT, "install_v%d.bat" % ver)

    # 找一个现成模板
    tmpl = None
    for f in sorted(glob.glob(os.path.join(ROOT, "install_v*.bat")), reverse=True):
        if os.path.basename(f) == os.path.basename(dst):
            continue
        tmpl = f
        break

    if tmpl:
        with open(tmpl, "r", encoding="utf-8", errors="replace") as f:
            txt = f.read()
        txt = re.sub(r"mo_ime_v\d+", out_name, txt)
        txt = re.sub(r"install v\d+", "install v%d" % ver, txt)
        txt = re.sub(r"Mo IME install mo_ime_v\d+", "Mo IME install " + out_name, txt)
    else:
        # 内置兜底模板（ASCII only）
        txt = """@echo off
rem Mo IME install %s
setlocal
net session >nul 2>&1
if %%errorlevel%% neq 0 (
    powershell -NoProfile -WindowStyle Hidden -Command "Start-Process -FilePath '%%~f0' -Verb RunAs -WindowStyle Hidden"
    exit /b
)
set "BUILD=E:\\WYKSY\\build"
set "OUT=%s"
set "DLL=%%BUILD%%\\%%OUT%%.dll"
set "REG=%%BUILD%%\\mo_reg.exe"
echo Mo IME install %%OUT%%
if not exist "%%DLL%%" ( echo ERROR: %%DLL%% & pause & exit /b 1 )
"%%REG%%" unregister "%%DLL%%"
"%%REG%%" register "%%DLL%%"
"%%REG%%" list "%%OUT%%"
echo Done. Restart the apps listed above.
pause
""" % (out_name, out_name)

    with open(dst, "w", encoding="utf-8", newline="\r\n") as f:
        f.write(txt)

    # 双保险：确认文件里确实引用了新 DLL 名
    with open(dst, "r", encoding="utf-8", errors="replace") as f:
        body = f.read()
    if out_name not in body:
        die("生成的 %s 里没有 %s —— 模板替换失败" % (os.path.basename(dst), out_name))

    log("  " + dst)
    return dst


# ---------------------------------------------------------------- 测试

def run_tests(env):
    log("\n[测试]")
    total = fail = 0
    tests = ["mo_test", "mo_engine_test", "mo_userdict_test", "mo_selftest", "mo_key_safety",
             "mo_candwin_test", "mo_ai_test", "mo_lang_bar_test"]
    for t in tests:
        exe = os.path.join(BUILD, t + ".exe")
        if not os.path.exists(exe):
            continue
        try:
            r = subprocess.run([exe], env=env, capture_output=True, text=True, encoding="utf-8", errors="replace",
                               timeout=120, stdin=subprocess.DEVNULL, cwd=BUILD)
        except subprocess.TimeoutExpired:
            log("  %-18s 超时" % t)
            fail += 1
            continue
        out = (r.stdout or "") + (r.stderr or "")
        m = re.search(r"(\d+) (?:项检查|checks)", out)
        f = re.search(r"(\d+) (?:项失败|failed)", out)
        n = int(m.group(1)) if m else 0
        bad = int(f.group(1)) if f else 0
        total += n
        # 进程异常退出 / 没打出汇总行时 r.returncode != 0，必须算失败；
        # 否则测试崩了、正则没匹配到，合计 0 失败会被误报成全绿。
        fail += max(bad, 1 if r.returncode != 0 else 0)
        if r.returncode != 0:
            log("  %-18s 进程退出码 %d" % (t, r.returncode))
            if not m or bad == 0:
                log("  " + out[-800:].replace("\n", "\n  "))
        skip_lines = [line.strip() for line in out.splitlines() if "跳过" in line]
        summary = "  %-18s %3d 项  %d 失败" % (t, n, max(bad, 1 if r.returncode != 0 else 0))
        if skip_lines:
            summary += "（%d 处跳过）" % len(skip_lines)
        log(summary)
        for line in list(dict.fromkeys(skip_lines))[:5]:
            log("      " + line)

    # 工具脚本（Python）自测：flags 保留、幂等、损坏保护、--since。
    tool_test = os.path.join(ROOT, "tests", "test_tools.py")
    if os.path.exists(tool_test):
        try:
            r = subprocess.run([sys.executable, tool_test], env=env, capture_output=True, text=True,
                               encoding="utf-8", errors="replace", timeout=240, cwd=ROOT)
            out = (r.stdout or "") + (r.stderr or "")
            m = re.search(r"(\d+) 项检查", out)
            f = re.search(r"(\d+) 项失败", out)
            n = int(m.group(1)) if m else 0
            bad = int(f.group(1)) if f else 0
            total += n
            fail += max(bad, 1 if r.returncode != 0 else 0)
            log("  %-18s %3d 项  %d 失败" % ("tools", n, max(bad, 1 if r.returncode != 0 else 0)))
            if r.returncode != 0 and not bad:
                log("  " + out[-800:].replace("\n", "\n  "))
        except subprocess.TimeoutExpired:
            log("  %-18s 超时" % "tools")
            fail += 1

    if fail:
        die("测试失败 %d 项" % fail)
    log("  合计 %d 项全部通过" % total)


# ---------------------------------------------------------------- main

def main():
    # 子进程输出按 UTF-8 解码失败时会产生 U+FFFD；部分控制台是 GBK，
    # 直接 print 会抛 UnicodeEncodeError 把真正的编译错误盖住。这里只把
    # 编码错误降级成替换字符，不改变正常中文显示。
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, OSError):
            pass

    ap = argparse.ArgumentParser()
    ap.add_argument("--ver", type=int, default=None, help="版本号，默认自动 +1")
    ap.add_argument("--clean", action="store_true", help="先全量清理再编")
    ap.add_argument("--debug", action="store_true", help="使用 Debug 构建（默认 Release）")
    ap.add_argument("--no-install", action="store_true", help="不生成安装脚本")
    ap.add_argument("--skip-tests", action="store_true")
    args = ap.parse_args()

    ver = args.ver if args.ver is not None else next_version()
    out_name = "mo_ime_v%d" % ver

    log("=" * 60)
    log("  构建 %s" % out_name)
    log("=" * 60)

    cmake = find_cmake()
    if not cmake:
        die("找不到 cmake")
    env = build_env()

    # 关键：快照必须在编译前拍。obj 的 mtime 用来判断「这次有没有重编」，
    # 编译后再拍就永远等于当前值，判据失效。
    before = snapshot_sources()
    compiled = run_build(cmake, env, out_name, args.clean, debug=args.debug)
    verify_objects(compiled, before)
    verify_dll(out_name)

    sync_dicts()
    if not args.skip_tests:
        run_tests(env)

    if args.no_install:
        log("\n[5/5] 跳过安装脚本生成（--no-install）")
        dst = None
    else:
        dst = gen_install(out_name, ver)

    log("\n" + "=" * 60)
    log("  完成 %s" % out_name)
    if dst:
        log("  安装: %s" % dst)
    log("=" * 60)
    return 0


if __name__ == "__main__":
    sys.exit(main())