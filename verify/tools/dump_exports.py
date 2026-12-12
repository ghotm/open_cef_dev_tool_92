#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""在 Windows 上「真实 DLL 到手即检」：比对代理与真实 libcef.dll 的导出表。

不依赖 Python：可用 pyinstaller 或直接用官方 python.org 安装的解释器运行。
若在没有 Python 的机器上，改用 verify/tools/dump_exports.ps1（纯 PowerShell 版）。

用法：
    python dump_exports.py --arch x64 --root . --ref <真实libcef.dll> --proxy <代理.dll>
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "scripts"))
from check_exports import parse_pe_exports  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--arch", required=True, choices=["x86", "x64"])
    ap.add_argument("--root", required=True)
    ap.add_argument("--ref", required=True, help="真实 libcef.dll")
    ap.add_argument("--proxy", required=True, help="代理 libcef.dll")
    args = ap.parse_args()

    ref = parse_pe_exports(args.ref)
    proxy = parse_pe_exports(args.proxy)
    print("[INFO] 真实 %s 导出 %d 项，代理导出 %d 项"
          % (args.arch, len(ref), len(proxy)))

    only_ref = sorted(set(ref) - set(proxy))
    only_proxy = sorted(set(proxy) - set(ref))
    mism = sorted(n for n in set(ref) & set(proxy)
                  if ref[n].ordinal != proxy[n].ordinal)

    ok = True
    if only_ref:
        ok = False
        print("[FAIL] 真实有而代理缺（部署后会报找不到入口点）：%s"
              % ", ".join(only_ref[:15]))
    if only_proxy:
        ok = False
        print("[FAIL] 代理有而真实没有（多余导出）：%s" % ", ".join(only_proxy[:15]))
    if mism:
        ok = False
        print("[FAIL] 序号不一致：%s" % ", ".join(mism[:15]))
    if ok:
        print("[PASS] 导出表与真实 libcef.dll 完全一致，可以部署")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
