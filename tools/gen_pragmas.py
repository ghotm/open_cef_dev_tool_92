#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把含转发器的 .def 转换为 #pragma comment(linker, "/EXPORT:...") 头文件。

为什么要转换:
    MSVC link.exe 有一个已知 bug (见 StackOverflow 56408413/75518773):
    通过 .def 文件创建转发导出时, 链接器仍然要求转发项的符号在链接期可见,
    导致每个转发项都报 LNK2001 unresolved external symbol。
    而 #pragma comment(linker, "/export:name=other.name,@ord") 不触发该检查。

用法:
    python gen_pragmas.py <in.def> <out_pragma.h>

行为:
    - .def 中带 = 的转发项 → 写入 out_pragma.h 的 #pragma 行
    - .def 中不带 = 的项(代理自己实现的导出) → 保留在 .def 中, 重写回原文件
"""
import io
import re
import sys


def main():
    argv = sys.argv[1:]
    if len(argv) != 2:
        raise SystemExit(__doc__)
    def_path, pragma_path = argv

    with io.open(def_path, "r", encoding="utf-8") as f:
        lines = f.read().splitlines()

    forwarded = []   # (entry, target, ordinal)
    kept = []        # 代理自己实现的导出, 保留在 .def
    header = []
    for ln in lines:
        s = ln.strip()
        if not s or s.startswith(";"):
            header.append(ln)
            continue
        if s.upper() in ("LIBRARY LIBCEF", "EXPORTS"):
            header.append(ln)
            continue
        m = re.match(r"^(\S+?)=([^@]+?)\s*@(\d+)\s*$", s)
        if m:
            forwarded.append((m.group(1), m.group(2).strip(), int(m.group(3))))
        else:
            kept.append(ln)

    with io.open(pragma_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("// 由 gen_pragmas.py 从 %s 生成\n" % def_path)
        f.write("// MSVC 的 .def 转发器会触发 LNK2001 (linker bug),\n")
        f.write("// 故转发导出一律改用 /EXPORT pragma。\n")
        for entry, target, ordinal in sorted(forwarded, key=lambda x: x[2]):
            f.write('#pragma comment(linker, "/EXPORT:%s=%s,@%d")\n'
                    % (entry, target, ordinal))

    with io.open(def_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(header + kept) + "\n")

    print("已生成 %s (%d 条转发 pragma); %s 只保留 %d 个自实现导出"
          % (pragma_path, len(forwarded), def_path, len(kept)))


if __name__ == "__main__":
    main()
