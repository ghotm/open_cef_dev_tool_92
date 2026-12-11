#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从任意 libcef.dll 生成代理导出表 (.def)。

用法:
    python gen_def.py <libcef.dll> <out.def> [--prefix libcef_org]

生成的 .def 中:
  - 所有导出都转发到 <prefix>.<函数名>
  - cef_browser_host_create_browser / _sync 由代理自己实现, 只导出不转发
  - 保留原始序号 (ordinal)
"""
import struct
import sys


def pe_exports(path):
    data = open(path, "rb").read()
    if data[:2] != b"MZ":
        raise SystemExit("不是有效的 PE 文件: %s" % path)
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        raise SystemExit("不是有效的 PE 文件: %s" % path)

    coff = e_lfanew + 4
    nsec = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    ddoff = opt + (112 if magic == 0x20B else 96)
    exp_rva, exp_size = struct.unpack_from("<II", data, ddoff)
    if not exp_rva:
        raise SystemExit("该 DLL 没有导出表")

    sec = opt + opt_size
    sections = []
    for i in range(nsec):
        b = sec + i * 40
        vsz, va, rsz, ra = struct.unpack_from("<IIII", data, b + 8)
        sections.append((va, vsz, ra, rsz))

    def rva2off(rva):
        for va, vsz, ra, rsz in sections:
            if va <= rva < va + max(vsz, rsz):
                return ra + (rva - va)
        raise ValueError("RVA 越界: 0x%x" % rva)

    d = rva2off(exp_rva)
    ordinal_base, nfunc, nname = struct.unpack_from("<III", data, d + 16)
    aon = rva2off(struct.unpack_from("<I", data, d + 32)[0])
    aoo = rva2off(struct.unpack_from("<I", data, d + 36)[0])

    result = {}
    for i in range(nname):
        nrva = struct.unpack_from("<I", data, aon + i * 4)[0]
        noff = rva2off(nrva)
        end = data.index(b"\0", noff)
        name = data[noff:end].decode("ascii", "replace")
        ord_index = struct.unpack_from("<H", data, aoo + i * 2)[0]
        result[name] = ordinal_base + ord_index
    return result


def main():
    argv = sys.argv[1:]
    if len(argv) < 2:
        raise SystemExit(__doc__)
    dll, out = argv[0], argv[1]
    prefix = "libcef_org"
    if "--prefix" in argv:
        prefix = argv[argv.index("--prefix") + 1]

    exports = pe_exports(dll)
    implemented = {
        "cef_browser_host_create_browser",
        "cef_browser_host_create_browser_sync",
    }

    lines = [
        "; 由 gen_def.py 从 %s 生成" % dll,
        "; 除 create_browser / _sync 外全部转发到 %s.dll" % prefix,
        "LIBRARY libcef",
        "EXPORTS",
    ]
    for name, ordinal in sorted(exports.items(), key=lambda kv: kv[1]):
        if name in implemented:
            lines.append("    %s @%d" % (name, ordinal))
        else:
            lines.append("    %s=%s.%s @%d" % (name, prefix, name, ordinal))

    with open(out, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")

    print("已生成 %s: %d 个导出" % (out, len(exports)))


if __name__ == "__main__":
    main()
