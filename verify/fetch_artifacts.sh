#!/usr/bin/env bash
# 下载 GitHub Actions 最新产物到 verify/artifacts/<arch>/libcef.dll
#
# GitHub 的 artifact 下载接口需要 token，这里走 nightly.link 公开代理，
# 公开仓库无需任何凭据。产物过期（90 天）或动作还没跑完时会报错。
#
# 用法：
#   bash verify/fetch_artifacts.sh            # 下载 x86 + x64
#   REPO=owner/repo WF=build.yml bash verify/fetch_artifacts.sh

set -euo pipefail

REPO="${REPO:-ghotm/open_cef_dev_tool_92}"
WF="${WF:-build.yml}"
BRANCH="${BRANCH:-main}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

for arch in x86 x64; do
  url="https://nightly.link/$REPO/workflows/$WF/$BRANCH/libcef-devtool-$arch.zip"
  dest="$ROOT/verify/artifacts/$arch"
  echo "[INFO] 下载 $arch：$url"
  mkdir -p "$dest"
  if ! curl -fsSL --max-time 180 -o "$TMP/$arch.zip" "$url"; then
    echo "[FAIL] 下载失败（产物过期或 workflow 尚未完成？）" >&2
    exit 1
  fi
  if [ "$(head -c 2 "$TMP/$arch.zip")" != "PK" ]; then
    echo "[FAIL] 返回的不是 zip（nightly.link 可能返回了错误页）" >&2
    exit 1
  fi
  if command -v unzip >/dev/null 2>&1; then
    unzip -o -q "$TMP/$arch.zip" -d "$TMP/$arch"
  else
    python3 -m zipfile -e "$TMP/$arch.zip" "$TMP/$arch"
  fi
  cp "$TMP/$arch/libcef.dll" "$dest/libcef.dll"
  echo "[PASS] $arch -> $dest/libcef.dll ($(stat -c%s "$dest/libcef.dll") 字节)"
done

echo ""
echo "下一步：bash verify/run.sh all"
