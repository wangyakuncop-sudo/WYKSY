#!/usr/bin/env python3
"""user.mo 的读写协议（与 C++ 的 userdict/store.cpp 一致）。

为什么单独一个模块：
    voice_to_dict.py / mine_usage.py 原来各自抄了一份 read_user_mo /
    write_user_mo，两边都只保留权重、把 flags 全写成 1。结果任何脚本跑
    一次，user.mo 里 flags=2（只是被学习加过权、不是用户自造）的条目
    都会变成 user=true，从此白拿 +9 的用户词加分 —— 排序被静默带偏。

这里统一保证：
    · flags 两个位都保留：bit0=user，bit1=touched；
    · 读损坏文件抛 ValueError（脚本必须中止，绝不把它当空库覆盖掉）；
    · 写盘是临时文件 + fsync + 原子替换（可保留 .bak）；
    · 锁文件 user.mo.lock 的第 0 字节，与 C++ LockFileEx 互斥。
"""

import contextlib
import os
import shutil
import struct
import time

MAGIC = b"MOLX"
VERSION = 1


class Entry:
    """一条用户词。weight 是当前总权重（已经包含历史增量）。"""

    __slots__ = ("word", "py", "weight", "user", "touched")

    def __init__(self, word, py, weight, user=False, touched=False):
        self.word = word
        self.py = tuple(py)
        self.weight = float(weight)
        self.user = bool(user)
        self.touched = bool(touched)

    def key(self):
        return (self.word, self.py)


def _parse(data):
    if len(data) < 12 or data[:4] != MAGIC:
        raise ValueError("不是 MOLX v1 文件")
    ver, n = struct.unpack_from("<II", data, 4)
    if ver != VERSION:
        raise ValueError("不支持的 MOLX 版本 %d" % ver)
    off = 12
    out = {}
    for _ in range(n):
        if off + 4 > len(data):
            raise ValueError("词条被截断")
        (wl,) = struct.unpack_from("<I", data, off)
        off += 4
        if wl > 512 or off + wl > len(data):
            raise ValueError("词长越界")
        word = data[off:off + wl].decode("utf-8", "replace")
        off += wl
        if off + 4 > len(data):
            raise ValueError("词条被截断")
        (pn,) = struct.unpack_from("<I", data, off)
        off += 4
        if pn > 64:
            raise ValueError("拼音数越界")
        pys = []
        for _ in range(pn):
            if off + 4 > len(data):
                raise ValueError("拼音被截断")
            (sl,) = struct.unpack_from("<I", data, off)
            off += 4
            if sl > 64 or off + sl > len(data):
                raise ValueError("拼音长度越界")
            pys.append(data[off:off + sl].decode("utf-8", "replace"))
            off += sl
        if off + 9 > len(data):
            raise ValueError("权重/标志被截断")
        (weight,) = struct.unpack_from("<d", data, off)
        off += 8
        flags = data[off]
        off += 1
        out[(word, tuple(pys))] = Entry(word, pys, weight, flags & 1, flags & 2)
    if off != len(data):
        raise ValueError("文件尾部有无法解析的字节")
    return out


def read_user_mo(path):
    """读 user.mo，返回 {(word, py_tuple): Entry}。不存在返回空；损坏抛 ValueError。"""
    if not os.path.exists(path):
        return {}
    with open(path, "rb") as f:
        data = f.read()
    return _parse(data)


def serialize(entries):
    buf = bytearray()
    buf += MAGIC
    buf += struct.pack("<II", VERSION, len(entries))
    for (word, pys), e in entries.items():
        wb = word.encode("utf-8")
        buf += struct.pack("<I", len(wb))
        buf += wb
        buf += struct.pack("<I", len(pys))
        for py in pys:
            pb = py.encode("utf-8")
            buf += struct.pack("<I", len(pb))
            buf += pb
        buf += struct.pack("<d", float(e.weight))
        flags = (1 if e.user else 0) | (2 if e.touched else 0)
        buf += struct.pack("<B", flags)
    return bytes(buf)


def write_user_mo(path, entries, backup=True):
    """原子写回。调用方必须已经持有 lock_user_mo() 的锁。"""
    d = os.path.dirname(os.path.abspath(path))
    if d:
        os.makedirs(d, exist_ok=True)
    data = serialize(entries)
    tmp = "%s.tmp.%d.%d" % (path, os.getpid(), int(time.time() * 1000))
    with open(tmp, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    if backup and os.path.exists(path):
        try:
            shutil.copy2(path, path + ".bak")
        except OSError:
            pass
    last = None
    for _ in range(30):
        try:
            os.replace(tmp, path)
            return
        except OSError as e:      # 被别的进程短暂占用（杀毒/编辑器）
            last = e
            time.sleep(0.02)
    try:
        os.unlink(tmp)
    except OSError:
        pass
    raise last


@contextlib.contextmanager
def lock_user_mo(path, timeout_ms=8000):
    """锁住 user.mo 对应的 .lock 文件第 0 字节。

    和 C++ 的 LockFileEx 锁同一个字节；Windows 用 msvcrt.locking 的
    LK_LOCK（内部自动重试），非 Windows 退化为 fcntl.flock（测试用）。
    """
    lock_path = path + ".lock"
    d = os.path.dirname(os.path.abspath(lock_path))
    if d:
        os.makedirs(d, exist_ok=True)
    f = open(lock_path, "a+b")
    try:
        f.seek(0, os.SEEK_END)
        if f.tell() == 0:
            f.write(b"\0")
            f.flush()
        f.seek(0)
        if os.name == "nt":
            import msvcrt
            msvcrt.locking(f.fileno(), msvcrt.LK_LOCK, 1)
        else:
            import fcntl
            fcntl.flock(f.fileno(), fcntl.LOCK_EX)
        try:
            yield
        finally:
            try:
                f.seek(0)
                if os.name == "nt":
                    import msvcrt
                    msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(f.fileno(), fcntl.LOCK_UN)
            except OSError:
                pass
    finally:
        f.close()


@contextlib.contextmanager
def locked_entries(path, backup=True):
    """锁 + 读 + 修改 + 原子写回。异常时不写盘（保留磁盘原样）。"""
    with lock_user_mo(path):
        entries = read_user_mo(path)
        yield entries
        write_user_mo(path, entries, backup=backup)


def atomic_write_text(path, text):
    """状态文件原子写（不需要加锁，调用方在 user.mo 锁内调用）。"""
    d = os.path.dirname(os.path.abspath(path))
    if d:
        os.makedirs(d, exist_ok=True)
    tmp = "%s.tmp.%d.%d" % (path, os.getpid(), int(time.time() * 1000))
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def read_text(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""