#!/usr/bin/env python3
"""工具脚本的自测：flags 保留、幂等、损坏保护、--since。

用临时 APPDATA/LOCALAPPDATA 隔离，不碰用户真实词库。
每个用例都是独立临时目录；脚本通过子进程运行，验证 CLI 行为本身。
"""
import datetime
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

# 子进程/CI 捕获输出时 Windows 默认用控制台代码页（cp936），而 build.py 按
# UTF-8 解析汇总行。这里强制 UTF-8，让「N 项检查」能被正确读取。
for _stream in (sys.stdout, sys.stderr):
    try:
        _stream.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, OSError):
        pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import mo_dict_io  # noqa: E402


class DictIoTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="mo_dict_io_")
        self.path = os.path.join(self.dir, "user.mo")

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def test_flags_roundtrip(self):
        es = {
            ("甲", ("jia",)): mo_dict_io.Entry("甲", ("jia",), 100, False, True),
            ("乙", ("yi",)): mo_dict_io.Entry("乙", ("yi",), 200, True, False),
            ("丙", ("bing",)): mo_dict_io.Entry("丙", ("bing",), 300, True, True),
        }
        mo_dict_io.write_user_mo(self.path, es, backup=False)
        back = mo_dict_io.read_user_mo(self.path)
        self.assertEqual(len(back), 3)
        a = back[("甲", ("jia",))]
        self.assertFalse(a.user)
        self.assertTrue(a.touched)
        b = back[("乙", ("yi",))]
        self.assertTrue(b.user)
        self.assertFalse(b.touched)
        c = back[("丙", ("bing",))]
        self.assertTrue(c.user and c.touched)

    def test_corrupt_raises(self):
        with open(self.path, "wb") as f:
            f.write(b"NOTMOLX")
        with self.assertRaises(ValueError):
            mo_dict_io.read_user_mo(self.path)

    def test_missing_is_empty(self):
        self.assertEqual(mo_dict_io.read_user_mo(self.path + ".absent"), {})


class ScriptTests(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp(prefix="mo_voice_script_")
        self.env = dict(os.environ)
        self.env["APPDATA"] = self.root
        self.env["LOCALAPPDATA"] = self.root
        os.makedirs(os.path.join(self.root, "MoIME"), exist_ok=True)
        os.makedirs(os.path.join(self.root, "YY", "phrases"), exist_ok=True)
        self.user = os.path.join(self.root, "MoIME", "user.mo")
        # 两条 flags 不同的既有条目：脚本必须原样保留。
        es = {
            ("今天", ("jin", "tian")): mo_dict_io.Entry("今天", ("jin", "tian"), 1000, False, True),
            ("文件", ("wen", "jian")): mo_dict_io.Entry("文件", ("wen", "jian"), 1500, True, True),
        }
        mo_dict_io.write_user_mo(self.user, es, backup=False)
        self.cli = os.path.join(ROOT, "build", "mo_cli.exe")
        self.assert_something = True

    def tearDown(self):
        shutil.rmtree(self.root, ignore_errors=True)

    def run_script(self, name, args=()):
        return subprocess.run(
            [sys.executable, os.path.join(ROOT, "tools", name)] + list(args),
            cwd=ROOT, env=self.env, capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=120)

    def test_voice_idempotent_and_flags(self):
        if not os.path.exists(self.cli):
            self.skipTest("mo_cli.exe 未构建")
        day = datetime.date.today().isoformat()
        p = os.path.join(self.root, "YY", "phrases", day + ".txt")
        with open(p, "w", encoding="utf-8") as f:
            f.write("10:00:00\t我们明天下午三点开会\t1\tapp\n")
            f.write("10:01:00\t我们明天下午三点开会\t1\tapp\n")
            f.write("10:02:00\t完全无关\t1\tapp\n")
        r1 = self.run_script("voice_to_dict.py", ["--since", "1d"])
        self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
        first = mo_dict_io.read_user_mo(self.user)
        # 既有条目 flags 不变
        self.assertFalse(first[("今天", ("jin", "tian"))].user)
        self.assertTrue(first[("今天", ("jin", "tian"))].touched)
        self.assertTrue(first[("文件", ("wen", "jian"))].user)
        self.assertTrue(first[("文件", ("wen", "jian"))].touched)
        w_after_first = {k: e.weight for k, e in first.items()}
        # 新词按 1200 + 600 建条
        new_entries = [e for e in first.values()
                       if e.word in ("我们", "明天", "下午三点", "下午", "三点", "开会")]
        self.assertEqual({e.word for e in new_entries}, {"我们", "明天", "下午三点", "开会"})
        for e in new_entries:
            self.assertTrue(e.user)
            self.assertAlmostEqual(e.weight, 1248.0, places=3)

        r2 = self.run_script("voice_to_dict.py", ["--since", "1d"])
        self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
        second = mo_dict_io.read_user_mo(self.user)
        self.assertEqual({k: e.weight for k, e in second.items()}, w_after_first,
                         "重复运行不能重复加权")

        # --since 只处理最近：把短语文件日期改到 10 天前，结果应为 0 增量。
        old = "2020-01-01.txt"
        os.rename(p, os.path.join(os.path.dirname(p), old))
        r3 = self.run_script("voice_to_dict.py", ["--since", "1d"])
        self.assertEqual(r3.returncode, 0, r3.stdout + r3.stderr)
        third = mo_dict_io.read_user_mo(self.user)
        self.assertEqual({k: e.weight for k, e in third.items()}, w_after_first)

    def test_python_and_native_share_lock(self):
        exe = os.path.join(ROOT, "build", "mo_dict_sync.exe")
        if not os.path.exists(exe):
            self.skipTest("mo_dict_sync.exe 未构建")
        day = datetime.date.today().isoformat()
        with open(os.path.join(self.root, "YY", "phrases", day + ".txt"), "w",
                  encoding="utf-8") as f:
            f.write("10:00:00\t我们明天下午三点开会\t1\tapp\n")
            f.write("10:01:00\t我们明天下午三点开会\t1\tapp\n")
        holder = subprocess.Popen(
            [sys.executable, "-c",
             "import sys,time;sys.path.insert(0," + repr(os.path.join(ROOT, "tools")) + ");"
             "import mo_dict_io\n"
             "with mo_dict_io.lock_user_mo(" + repr(self.user) + "):\n"
             "    print('locked',flush=True);time.sleep(0.8)\n"],
            stdout=subprocess.PIPE, text=True)
        self.assertEqual(holder.stdout.readline().strip(), "locked")
        t0 = time.time()
        r = subprocess.run(
            [exe, "--phrases-dir", os.path.join(self.root, "YY", "phrases"),
             "--user-mo", self.user, "--dict-dir", os.path.join(ROOT, "build"),
             "--state", os.path.join(self.root, "MoIME", "voice_sync.state"), "--json"],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        elapsed = time.time() - t0
        holder.wait()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertGreaterEqual(elapsed, 0.6, "原生同步必须等 Python 侧释放 user.mo 锁")

    def test_native_journal_recovers_state(self):
        exe = os.path.join(ROOT, "build", "mo_dict_sync.exe")
        if not os.path.exists(exe):
            self.skipTest("mo_dict_sync.exe 未构建")
        day = datetime.date.today().isoformat()
        with open(os.path.join(self.root, "YY", "phrases", day + ".txt"), "w",
                  encoding="utf-8") as f:
            f.write("10:00:00\t我们明天下午三点开会\t1\tapp\n")
            f.write("10:01:00\t我们明天下午三点开会\t1\tapp\n")
        state = os.path.join(self.root, "MoIME", "voice_sync.state")
        args = [exe, "--phrases-dir", os.path.join(self.root, "YY", "phrases"),
                "--user-mo", self.user, "--state", state,
                "--dict-dir", os.path.join(ROOT, "build"), "--json"]
        r1 = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
        first = mo_dict_io.read_user_mo(self.user)
        weights1 = {k: e.weight for k, e in first.items()}
        new_state = open(state, "rb").read()

        # 模拟：user.mo 已写、状态还没写就被杀。事务文件带着新状态。
        os.remove(state)
        with open(self.user + ".txn", "wb") as f:
            f.write(open(self.user, "rb").read())
        with open(state + ".txn", "wb") as f:
            f.write(new_state)

        r2 = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
        j2 = json.loads(r2.stdout)
        self.assertFalse(j2["changed"], "已写入 user.mo 的增量不能在恢复后再算一次")
        second = mo_dict_io.read_user_mo(self.user)
        self.assertEqual({k: e.weight for k, e in second.items()}, weights1)
        self.assertTrue(os.path.exists(state), "事务里的新状态应被补写")
        self.assertFalse(os.path.exists(self.user + ".txn"))
        self.assertFalse(os.path.exists(state + ".txn"))

    def test_native_pending_and_manual_add(self):
        exe = os.path.join(ROOT, "build", "mo_dict_sync.exe")
        if not os.path.exists(exe):
            self.skipTest("mo_dict_sync.exe 未构建")
        day = datetime.date.today().isoformat()
        with open(os.path.join(self.root, "YY", "phrases", day + ".txt"), "w",
                  encoding="utf-8") as f:
            f.write("10:00:00\t张四明天下午开会\t1\tapp\n")
            f.write("10:01:00\t张四明天下午开会\t1\tapp\n")
        state = os.path.join(self.root, "MoIME", "voice_sync.state")
        pending = state + ".pending"
        args = [exe, "--phrases-dir", os.path.join(self.root, "YY", "phrases"),
                "--user-mo", self.user, "--state", state,
                "--dict-dir", os.path.join(ROOT, "build"), "--json"]
        r1 = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
        j1 = json.loads(r1.stdout)
        self.assertGreaterEqual(j1["pending"], 1)
        self.assertIn("张四\tzhang si\t2", open(pending, encoding="utf-8").read(),
                      "词库外的新名字应进待确认列表，并给出可推导的拼音")
        # 只进待确认，不能直接改 user.mo
        self.assertNotIn("张四", {e.word for e in mo_dict_io.read_user_mo(self.user).values()})

        add_args = [exe, "--add", "张四", "--user-mo", self.user, "--state", state,
                    "--dict-dir", os.path.join(ROOT, "build"), "--json"]
        r2 = subprocess.run(add_args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
        j2 = json.loads(r2.stdout)
        self.assertTrue(j2["ok"])
        self.assertTrue(j2["changed"])
        ent = mo_dict_io.read_user_mo(self.user)[("张四", ("zhang", "si"))]
        self.assertTrue(ent.user)
        self.assertAlmostEqual(ent.weight, 2000.0, places=3)

        # 再次添加不改权重；多音字不能瞎猜，必须给 --pinyin。
        r3 = subprocess.run(add_args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r3.returncode, 0, r3.stdout + r3.stderr)
        self.assertFalse(json.loads(r3.stdout)["changed"])
        amb = [exe, "--add", "张重", "--user-mo", self.user, "--state", state,
               "--dict-dir", os.path.join(ROOT, "build"), "--json"]
        r4 = subprocess.run(amb, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertNotEqual(r4.returncode, 0, "多音字自动推导应失败并要求 --pinyin")
        self.assertFalse(json.loads(r4.stdout)["ok"])
        amb_py = [exe, "--add", "张重", "--pinyin", "zhang zhong", "--user-mo", self.user,
                  "--state", state, "--dict-dir", os.path.join(ROOT, "build"), "--json"]
        r5 = subprocess.run(amb_py, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r5.returncode, 0, r5.stdout + r5.stderr)
        self.assertIn(("张重", ("zhang", "zhong")), mo_dict_io.read_user_mo(self.user))

        # 词已进入词库：下一次同步应把它从待确认列表里清掉。
        r6 = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r6.returncode, 0, r6.stdout + r6.stderr)
        pending_text = open(pending, encoding="utf-8").read() if os.path.exists(pending) else ""
        self.assertNotIn("张四", pending_text)

    def test_native_sync_idempotent_flags_undo(self):
        exe = os.path.join(ROOT, "build", "mo_dict_sync.exe")
        if not os.path.exists(exe):
            self.skipTest("mo_dict_sync.exe 未构建")
        day = datetime.date.today().isoformat()
        with open(os.path.join(self.root, "YY", "phrases", day + ".txt"), "w",
                  encoding="utf-8") as f:
            f.write("10:00:00\t我们明天下午三点开会\t1\tapp\n")
            f.write("10:01:00\t我们明天下午三点开会\t1\tapp\n")
        state = os.path.join(self.root, "MoIME", "voice_sync.state")
        args = [exe, "--phrases-dir", os.path.join(self.root, "YY", "phrases"),
                "--user-mo", self.user, "--state", state,
                "--dict-dir", os.path.join(ROOT, "build"), "--json"]
        before_bytes = open(self.user, "rb").read()

        r1 = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
        j1 = json.loads(r1.stdout)
        self.assertTrue(j1["ok"])
        self.assertTrue(j1["changed"])
        first = mo_dict_io.read_user_mo(self.user)
        # 既有条目 flags 原样保留
        self.assertFalse(first[("今天", ("jin", "tian"))].user)
        self.assertTrue(first[("今天", ("jin", "tian"))].touched)
        self.assertTrue(first[("文件", ("wen", "jian"))].user)
        self.assertTrue(first[("文件", ("wen", "jian"))].touched)
        new_entries = [e for e in first.values()
                       if e.word in ("我们", "明天", "下午三点", "下午", "三点", "开会")]
        self.assertEqual({e.word for e in new_entries}, {"我们", "明天", "下午三点", "开会"})
        for e in new_entries:
            self.assertTrue(e.user)
            self.assertAlmostEqual(e.weight, 1248.0, places=3)

        r2 = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
        self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
        j2 = json.loads(r2.stdout)
        self.assertFalse(j2["changed"])
        second = mo_dict_io.read_user_mo(self.user)
        self.assertEqual({k: e.weight for k, e in second.items()},
                         {k: e.weight for k, e in first.items()}, "重复同步不能重复加权")

        # --status 应给出上次时间与结果，且可撤销
        r3 = subprocess.run([exe, "--state", state, "--user-mo", self.user, "--status", "--json"], capture_output=True,
                            text=True, encoding="utf-8", errors="replace", timeout=60)
        self.assertEqual(r3.returncode, 0, r3.stdout + r3.stderr)
        j3 = json.loads(r3.stdout)
        self.assertTrue(j3["ok"])
        self.assertEqual(j3["last_result"], "phrases=2,add=4,update=0,skip=0")
        self.assertTrue(j3["undo"])

        # 撤销后 user.mo 完全回到同步前
        r4 = subprocess.run([exe, "--user-mo", self.user, "--state", state, "--undo", "--json"],
                            capture_output=True, text=True, encoding="utf-8", errors="replace",
                            timeout=60)
        self.assertEqual(r4.returncode, 0, r4.stdout + r4.stderr)
        self.assertEqual(open(self.user, "rb").read(), before_bytes)
        r5 = subprocess.run([exe, "--user-mo", self.user, "--state", state, "--undo", "--json"],
                            capture_output=True, text=True, encoding="utf-8", errors="replace",
                            timeout=60)
        self.assertNotEqual(r5.returncode, 0, "第二次撤销应明确失败（没有可撤销的同步）")

    def test_voice_corrupt_file_not_overwritten(self):
        with open(self.user, "wb") as f:
            f.write(b"garbage")
        day = datetime.date.today().isoformat()
        with open(os.path.join(self.root, "YY", "phrases", day + ".txt"), "w",
                  encoding="utf-8") as f:
            f.write("10:00:00\t我们明天下午三点开会\t1\tapp\n")
            f.write("10:01:00\t我们明天下午三点开会\t1\tapp\n")
        r = self.run_script("voice_to_dict.py")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(open(self.user, "rb").read(), b"garbage", "损坏文件不能被覆盖")

    def test_mine_usage_flags_and_idempotent(self):
        if not os.path.exists(self.cli):
            self.skipTest("mo_cli.exe 未构建")
        usage = os.path.join(self.root, "MoIME", "usage.tsv")
        with open(usage, "w", encoding="utf-8") as f:
            f.write("time\tpinyin\ttext\trank\tpages\tcands\n")
            for _ in range(2):
                f.write("2026-12-19 10:00:00\tjintian\t今天\t2\t1\t2\n")
        r1 = self.run_script("mine_usage.py")
        self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
        e1 = mo_dict_io.read_user_mo(self.user)[("今天", ("jin", "tian"))]
        self.assertFalse(e1.user)          # 不能把 touched-only 变成 user
        self.assertTrue(e1.touched)
        self.assertAlmostEqual(e1.weight, 2800.0, places=3)  # 2000 + 400 * 2
        r2 = self.run_script("mine_usage.py")
        self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
        e2 = mo_dict_io.read_user_mo(self.user)[("今天", ("jin", "tian"))]
        self.assertAlmostEqual(e2.weight, e1.weight, places=3, msg="重复运行不能重复加权")
        self.assertEqual(e2.user, e1.user)
        self.assertEqual(e2.touched, e1.touched)


if __name__ == "__main__":
    suite = unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    total = result.testsRun
    failed = len(result.failures) + len(result.errors)
    print("\n%d 项检查, %d 项失败" % (total, failed))
    sys.exit(1 if failed else 0)