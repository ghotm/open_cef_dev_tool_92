#!/usr/bin/env bash
# 代理 libcef.dll 的验证入口：静态导出表校验 + Wine 动态钩子验证
#
# 用法：
#   bash verify/run.sh            # 静态 + 动态（x86/x64 都跑）
#   bash verify/run.sh static     # 只跑静态校验（不需要 Wine）
#   bash verify/run.sh x86        # 只验证 x86
#   bash verify/run.sh x64        # 只验证 x64
#
# 前置：把 CI 产物放到 verify/artifacts/<arch>/libcef.dll；
#       可选把真实 libcef.dll 放到 verify/real/libcef_<arch>.dll 做逐项比对。

set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="$ROOT/verify/build"
LOGDIR="$BUILD/logs"
TARGET="${1:-all}"

mkdir -p "$BUILD" "$LOGDIR"

FAILS=0
fail() { FAILS=$((FAILS + 1)); }
info() { printf '\n========== %s ==========\n' "$*"; }

proxy_path() { echo "$ROOT/verify/artifacts/$1/libcef.dll"; }

run_static() {
  local arch="$1" dll ref
  dll="$(proxy_path "$arch")"
  if [ ! -f "$dll" ]; then
    echo "[SKIP] $arch 静态校验：缺少 $dll（请放 CI 产物）"
    return 0
  fi
  info "$arch 静态校验（导出表）"
  local args=(--arch "$arch" --root "$ROOT" --proxy "$dll")
  ref="$ROOT/verify/real/libcef_$arch.dll"
  if [ -f "$ref" ]; then
    args+=(--ref "$ref")
  else
    echo "[WARN] 未找到 $ref，跳过与真实 DLL 的比对"
  fi
  python3 "$ROOT/verify/scripts/check_exports.py" "${args[@]}" \
    2>&1 | tee "$LOGDIR/$arch-static.log"
  [ "${PIPESTATUS[0]}" -eq 0 ] || fail
}

run_dynamic() {
  local arch="$1" dll out cc
  dll="$(proxy_path "$arch")"
  if [ ! -f "$dll" ]; then
    echo "[SKIP] $arch 动态校验：缺少 $dll（请放 CI 产物）"
    return 0
  fi
  out="$BUILD/$arch"
  rm -rf "$out"
  mkdir -p "$out"

  if [ "$arch" = "x86" ]; then
    cc="i686-w64-mingw32-gcc"
    export WINEARCH=win32
  else
    cc="x86_64-w64-mingw32-gcc"
    export WINEARCH=win64
  fi
  if ! command -v "$cc" >/dev/null 2>&1; then
    echo "[FAIL] $arch 缺少交叉编译器 $cc（镜像里应安装 mingw-w64）"
    fail
    return 1
  fi

  info "$arch 动态校验（Wine + 假 libcef_org.dll + 假 CEF 对象）"

  # 生成导出名单 + stub 源码
  python3 "$ROOT/verify/scripts/gen_exports.py" --arch "$arch" \
    --root "$ROOT" --outdir "$out" || { fail; return 1; }

  # 假 libcef_org.dll（模拟被代理的原始 DLL）
  "$cc" -O1 -Wall -shared -o "$out/libcef_org.dll" \
    "$out/stub_libcef_org.c" || { fail; return 1; }

  # 测试 harness
  "$cc" -O1 -Wall -I"$ROOT" -I"$out" -o "$out/harness.exe" \
    "$ROOT/verify/harness/harness.c" || { fail; return 1; }

  # 代理 DLL 就以 libcef.dll 的名字放在 harness 旁边
  cp "$dll" "$out/libcef.dll"

  export WINEPREFIX="$BUILD/wineprefix-$arch"
  export WINEDEBUG=-all
  export WINEDLLOVERRIDES="mscoree,mshtml="
  timeout 180 wine "$out/harness.exe" 2>&1 | tee "$LOGDIR/$arch-dynamic.log"
  local rc="${PIPESTATUS[0]}"
  if [ "$rc" -eq 0 ]; then
    echo "[PASS] $arch 动态校验"
  else
    echo "[FAIL] $arch 动态校验（退出码 $rc，常见原因：缺少 wine32 / 导出缺失）"
    fail
  fi
}

case "$TARGET" in
  static)
    run_static x86
    run_static x64
    ;;
  x86|x64)
    run_static "$TARGET"
    run_dynamic "$TARGET"
    ;;
  all)
    run_static x86
    run_static x64
    run_dynamic x86
    run_dynamic x64
    ;;
  *)
    echo "用法：$0 [all|static|x86|x64]" >&2
    exit 2
    ;;
esac

printf '\n=================================\n'
if [ "$FAILS" -eq 0 ]; then
  echo "[RESULT] 全部通过"
  exit 0
fi
echo "[RESULT] 有 $FAILS 项失败"
exit 1
