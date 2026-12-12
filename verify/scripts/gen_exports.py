#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""根据 src/exports_pragma_*.h 与 src/exports_*.def 生成验证用产物：

1. export_names.h —— 给 harness 用的完整导出名单 + 序号 + 期望数量
2. stub_libcef_org.c —— 假 libcef_org.dll 的源码（每个导出一个函数）

用法：
    python3 gen_exports.py --arch x86 --root <仓库根> --outdir <输出目录>
"""

import argparse
import os
import re
import sys

# 匹配: #pragma comment(linker, "/EXPORT:name=libcef_org.name,@10")
PRAGMA_RE = re.compile(
    r'#pragma\s+comment\(\s*linker\s*,\s*"/EXPORT:([^=]+)=([^,]+),@(\d+)"\s*\)'
)
# 匹配 .def 中的: name @10 或 name=other.name @10
DEF_RE = re.compile(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?:=\s*\S+)?\s*@(\d+)\s*$')

STUB_CREATE_RV = 999
STUB_CREATE_SYNC_RV = 888


def parse_pragma(path):
    entries = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            m = PRAGMA_RE.search(line)
            if m:
                entries.append({"name": m.group(1).strip(),
                                "target": m.group(2).strip(),
                                "ordinal": int(m.group(3))})
    return entries


def parse_def(path):
    entries = []
    in_exports = False
    with open(path, encoding="utf-8") as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith(";"):
                continue
            if s.upper().startswith("LIBRARY"):
                continue
            if s.upper().startswith("EXPORTS"):
                in_exports = True
                continue
            if not in_exports:
                continue
            m = DEF_RE.match(s)
            if m:
                entries.append({"name": m.group(1), "ordinal": int(m.group(2)),
                                "self": "=" not in s})
    return entries


def gen_export_names_h(entries, arch, out_path):
    names = [e["name"] for e in sorted(entries, key=lambda x: x["ordinal"])]
    by_name = {e["name"]: e for e in entries}
    create = by_name["cef_browser_host_create_browser"]["ordinal"]
    sync = by_name["cef_browser_host_create_browser_sync"]["ordinal"]
    lines = [
        "/* 由 verify/scripts/gen_exports.py 自动生成，请勿手改 */",
        "#ifndef VERIFY_EXPORT_NAMES_H",
        "#define VERIFY_EXPORT_NAMES_H",
        "",
        '#define VERIFY_ARCH "%s"' % arch,
        "#define EXPECTED_EXPORT_COUNT %d" % len(names),
        "#define ORD_CREATE_BROWSER %d" % create,
        "#define ORD_CREATE_BROWSER_SYNC %d" % sync,
        "#define STUB_CREATE_BROWSER_RV %d" % STUB_CREATE_RV,
        "#define STUB_CREATE_BROWSER_SYNC_RV %d" % STUB_CREATE_SYNC_RV,
        "",
        "static const char* const kExportNames[] = {",
    ]
    lines += ['    "%s",' % n for n in names]
    lines += [
        "};",
        "",
        "#endif",
        "",
    ]
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))


STUB_HEADER = """\
/* 由 verify/scripts/gen_exports.py 自动生成，请勿手改。
 *
 * 假 libcef_org.dll：模拟被代理的原始 CEF DLL。
 * 只给两个 create 函数赋予可识别的魔数返回值，其余导出返回 0，
 * 用途仅为验证代理 DLL 的转发与钩子逻辑。
 */
#include <stddef.h>

#define STUB_CREATE_BROWSER_RV {rv}
#define STUB_CREATE_BROWSER_SYNC_RV ((void*){sync_rv})

__declspec(dllexport) int cef_browser_host_create_browser(
    void* a1, void* a2, void* a3, void* a4, void* a5, void* a6) {{
  (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
  return STUB_CREATE_BROWSER_RV;
}}

__declspec(dllexport) void* cef_browser_host_create_browser_sync(
    void* a1, void* a2, void* a3, void* a4, void* a5, void* a6) {{
  (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
  return STUB_CREATE_BROWSER_SYNC_RV;
}}

"""


def gen_stub_c(entries, out_path):
    skip = {"cef_browser_host_create_browser",
            "cef_browser_host_create_browser_sync"}
    parts = [STUB_HEADER.format(rv=STUB_CREATE_RV, sync_rv=STUB_CREATE_SYNC_RV)]
    for e in sorted(entries, key=lambda x: x["ordinal"]):
        if e["name"] in skip:
            continue
        parts.append(
            "__declspec(dllexport) int %s(void) { return 0; }\n" % e["name"])
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(parts))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--arch", required=True, choices=["x86", "x64"])
    ap.add_argument("--root", required=True, help="仓库根目录")
    ap.add_argument("--outdir", required=True, help="输出目录")
    args = ap.parse_args()

    src = os.path.join(args.root, "src")
    pragma = os.path.join(src, "exports_pragma_%s.h" % args.arch)
    deffile = os.path.join(src, "exports_%s.def" % args.arch)

    entries = parse_pragma(pragma) + parse_def(deffile)
    names = [e["name"] for e in entries]
    if len(names) != len(set(names)):
        print("[FAIL] 导出名单有重复项：%s" % pragma, file=sys.stderr)
        return 1

    os.makedirs(args.outdir, exist_ok=True)
    gen_export_names_h(entries, args.arch,
                       os.path.join(args.outdir, "export_names.h"))
    gen_stub_c(entries, os.path.join(args.outdir, "stub_libcef_org.c"))

    print("[INFO] %s: %d 个导出，已生成 export_names.h 与 stub_libcef_org.c"
          % (args.arch, len(entries)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
