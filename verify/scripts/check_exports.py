#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""静态校验代理 libcef.dll 的导出表（纯 Python 解析 PE，不依赖 pefile / Wine）。

检查项：
  1. 期望的每个导出都存在，且序号一致（序号集恰为 1..N）
  2. 转发项的目标是 libcef_org.<同名>
  3. 两个自实现项（create_browser / _sync）不是转发器，有真实代码地址
  4. 可选：与真实 libcef.dll（--ref）逐项比对名称与序号

用法：
    python3 check_exports.py --arch x86 --root <仓库根> \
        --proxy verify/artifacts/x86/libcef.dll \
        [--ref verify/real/libcef_x86.dll]
"""

import argparse
import os
import struct
import sys

from gen_exports import parse_pragma, parse_def


class PEExport:
    def __init__(self, name, ordinal, forwarder, rva):
        self.name = name
        self.ordinal = ordinal
        self.forwarder = forwarder  # None 或 "libcef_org.xxx"
        self.rva = rva


def parse_pe_exports(path):
    with open(path, "rb") as f:
        data = f.read()

    if data[:2] != b"MZ":
        raise ValueError("不是有效的 PE 文件（缺少 MZ 头）")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        raise ValueError("不是有效的 PE 文件（缺少 PE 签名）")

    coff = e_lfanew + 4
    num_sections = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic == 0x10B:
        dd_off = opt + 96          # PE32
    elif magic == 0x20B:
        dd_off = opt + 112         # PE32+
    else:
        raise ValueError("未知的 OptionalHeader magic: 0x%X" % magic)

    exp_rva, exp_size = struct.unpack_from("<II", data, dd_off)
    if exp_rva == 0 or exp_size == 0:
        raise ValueError("该 DLL 没有导出表")

    sec_off = opt + opt_size
    sections = []
    for i in range(num_sections):
        base = sec_off + i * 40
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, base + 8)
        sections.append((vaddr, max(vsize, rawsize), rawptr))

    def rva2off(rva):
        for vaddr, size, rawptr in sections:
            if vaddr <= rva < vaddr + size:
                return rva - vaddr + rawptr
        raise ValueError("RVA 0x%X 不在任何节内" % rva)

    d = rva2off(exp_rva)
    (_, _, _, _, name_rva, base, num_funcs, num_names,
     addr_funcs, addr_names, addr_ords) = struct.unpack_from("<IIHHIIIIIII", data, d)

    funcs = struct.unpack_from("<%dI" % num_funcs, data, rva2off(addr_funcs))
    name_rvas = struct.unpack_from("<%dI" % num_names, data, rva2off(addr_names))
    ords = struct.unpack_from("<%dH" % num_names, data, rva2off(addr_ords))

    result = {}
    for i, n_rva in enumerate(name_rvas):
        noff = rva2off(n_rva)
        end = data.index(b"\0", noff)
        name = data[noff:end].decode("ascii", "replace")
        idx = ords[i]
        ordinal = base + idx
        f_rva = funcs[idx]
        forwarder = None
        if exp_rva <= f_rva < exp_rva + exp_size:
            foff = rva2off(f_rva)
            fend = data.index(b"\0", foff)
            forwarder = data[foff:fend].decode("ascii", "replace")
        result[name] = PEExport(name, ordinal, forwarder, f_rva)
    return result


def load_expected(root, arch):
    src = os.path.join(root, "src")
    entries = (parse_pragma(os.path.join(src, "exports_pragma_%s.h" % arch))
               + parse_def(os.path.join(src, "exports_%s.def" % arch)))
    return {e["name"]: e for e in entries}


class Checker:
    def __init__(self):
        self.fails = 0

    def ok(self, msg):
        print("[PASS] %s" % msg)

    def fail(self, msg):
        self.fails += 1
        print("[FAIL] %s" % msg)

    def check(self, cond, msg):
        (self.ok if cond else self.fail)(msg)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--arch", required=True, choices=["x86", "x64"])
    ap.add_argument("--root", required=True)
    ap.add_argument("--proxy", required=True)
    ap.add_argument("--ref", default=None, help="可选：真实 libcef.dll 路径")
    args = ap.parse_args()

    c = Checker()
    expected = load_expected(args.root, args.arch)
    print("[INFO] %s 期望导出数：%d" % (args.arch, len(expected)))

    try:
        actual = parse_pe_exports(args.proxy)
    except Exception as e:  # noqa: BLE001
        c.fail("解析代理 DLL 失败：%s" % e)
        return 1

    print("[INFO] 代理 DLL 实际带名字的导出数：%d" % len(actual))

    # 1) 名称完整性
    missing = sorted(set(expected) - set(actual))
    if missing:
        c.fail("缺少 %d 个导出：%s" % (len(missing), ", ".join(missing[:10])))
    else:
        c.ok("全部 %d 个期望导出都存在" % len(expected))

    # 2) 序号与转发目标
    bad_ord = []
    bad_fwd = []
    own = {"cef_browser_host_create_browser",
           "cef_browser_host_create_browser_sync"}
    for name, exp in sorted(expected.items()):
        act = actual.get(name)
        if act is None:
            continue
        if act.ordinal != exp["ordinal"]:
            bad_ord.append("%s 期望 @%d 实际 @%d"
                           % (name, exp["ordinal"], act.ordinal))
        if name in own:
            if act.forwarder is not None:
                bad_fwd.append("%s 不应是转发器（实际转发到 %s）"
                               % (name, act.forwarder))
            elif act.rva == 0:
                bad_fwd.append("%s 地址为 0" % name)
        else:
            want = "libcef_org.%s" % name
            if act.forwarder != want:
                bad_fwd.append("%s 期望转发到 %s 实际 %s"
                               % (name, want, act.forwarder))
    c.check(not bad_ord, "序号全部匹配" if not bad_ord else
            "序号不匹配：%s" % "; ".join(bad_ord[:5]))
    c.check(not bad_fwd, "转发目标全部正确" if not bad_fwd else
            "转发目标错误：%s" % "; ".join(bad_fwd[:5]))

    ordinals = sorted(e.ordinal for e in actual.values())
    contiguous = ordinals == list(range(1, len(ordinals) + 1))
    c.check(contiguous, "序号连续（1..%d）" % len(ordinals) if contiguous
            else "序号不连续，存在空洞或起点不为 1")

    # 3) 与真实 libcef.dll 对比（部署目标可能非官方 92.0.27，务必以真实文件为准）
    if args.ref:
        try:
            ref = parse_pe_exports(args.ref)
        except Exception as e:  # noqa: BLE001
            c.fail("解析参考 DLL 失败：%s" % e)
            return 1 if c.fails else 0
        print("[INFO] 参考 DLL 导出数：%d" % len(ref))
        only_expected = sorted(set(expected) - set(ref))
        only_ref = sorted(set(ref) - set(expected))
        if only_expected:
            c.fail("参考 DLL 中不存在这些导出（代理多做了）：%s"
                   % ", ".join(only_expected[:10]))
        if only_ref:
            c.fail("参考 DLL 有而代理缺少的导出：%s"
                   % ", ".join(only_ref[:10]))
        mism = [n for n in set(expected) & set(ref)
                if expected[n]["ordinal"] != ref[n].ordinal]
        if mism:
            c.fail("与参考 DLL 序号不一致：%s" % ", ".join(sorted(mism)[:10]))
        if not (only_expected or only_ref or mism):
            c.ok("与参考 DLL 的名称/序号完全一致")
    else:
        print("[WARN] 未提供 --ref 真实 libcef.dll，跳过真实文件比对")

    print("")
    if c.fails:
        print("[RESULT] FAIL（%d 项不通过）" % c.fails)
        return 1
    print("[RESULT] PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
