# 代理 libcef.dll 验证套件

一套可移植的 Docker 验证环境，回答两个问题：

1. **导出表对不对**——代理 DLL 是否完整覆盖目标 `libcef.dll` 的导出，序号是否一致，转发目标是否都指向 `libcef_org.dll`
2. **钩子逻辑活不活**——代理 DLL 在 Windows 加载器下能否真实工作，F12 / Ctrl+Shift+I 是否真的调到 `show_dev_tools`

不需要安装 CEF、不需要 Chromium、不需要 Windows 机器：Linux + Docker + Wine 即可。

---

## 一、准备文件

| 路径 | 必需 | 说明 |
|------|------|------|
| `verify/artifacts/x86/libcef.dll` | 动态验证必需 | GitHub Actions 产物（x86） |
| `verify/artifacts/x64/libcef.dll` | 动态验证必需 | GitHub Actions 产物（x64） |
| `verify/real/libcef_x86.dll` | 强烈建议 | **你实际要劫持的那个** `libcef.dll`（第三方 92.0.0-dev 构建），用于逐项比对导出 |
| `verify/real/libcef_x64.dll` | 强烈建议 | 同上，64 位 |

> 真实 DLL 比对很关键：你的目标构建是第三方自编译的 `92.0.0-dev_windows_92.2398+...`，导出集可能与官方 92.0.27 不同。只比对官方包可能漏掉差异。

放好后 `verify/artifacts`、`verify/real` 下的 DLL 不会进 git（见 `.gitignore`）。

---


### 自动拉取 CI 产物（无需 token）

```bash
bash verify/fetch_artifacts.sh   # 走 nightly.link 公开代理，下载到 verify/artifacts/<arch>/
```

GitHub 官方 artifact 接口需要登录，公开仓库也一样；`fetch_artifacts.sh` 用 nightly.link 代理绕过，产物过期（90 天）或 workflow 未跑完时会报错。

## 二、构建与运行

```bash
# 构建镜像（首次约 1-2GB 下载：mingw + wine + wine32）
docker build -f verify/Dockerfile -t cef92-verify .

# 全部验证（静态 + 动态，x86 与 x64）
docker run --rm -v "$PWD":/work cef92-verify all

# 只跑某一种
docker run --rm -v "$PWD":/work cef92-verify static
docker run --rm -v "$PWD":/work cef92-verify x86
docker run --rm -v "$PWD":/work cef92-verify x64
```

用 compose 也可以：

```bash
docker compose -f verify/compose.yml build
docker compose -f verify/compose.yml run --rm verify all
```

结果日志写在 `verify/build/logs/<arch>-{static,dynamic}.log`，最后一行 `[RESULT] 全部通过` 或 `有 N 项失败`，退出码非 0 表示失败。

---

## 三、静态校验做了什么

`verify/scripts/check_exports.py`（纯 Python 自己解析 PE，不依赖 pefile）：

- 从代理 DLL 的导出表读出 `名称 → 序号 → 转发字符串`
- 与 `src/exports_pragma_*.h` + `src/exports_*.def` 的期望值逐项比对
- 检查序号是否为 `1..N` 连续（无空洞）
- 检查两个自实现项（`cef_browser_host_create_browser` / `_sync`）不是转发器、地址非 0
- 若提供 `--ref`，与真实 DLL 做名称集和序号的完全一致性比对

这一步能抓住实际部署中最常见的两个故障：**缺导出（程序启动报找不到入口点）** 和 **序号错位**。

## 四、动态校验做了什么

容器里用 MinGW 交叉编译出两个测试文件：

- `libcef_org.dll`（stub）：导出全部转发名，`create_browser` 返回魔数 `999`，`_sync` 返回 `(void*)888`，其余返回 0
- `harness.exe`：伪造 `cef_client_t` / `cef_browser_t` / `cef_browser_host_t` / `cef_keyboard_handler_t`，然后：

1. `LoadLibrary("libcef.dll")` 加载代理（DllMain 里会预加载同目录的 stub）
2. 逐个 `GetProcAddress` 全部导出，并用序号 `MAKEINTRESOURCEA(10/11)` 探测两个自实现项
3. 调用 `cef_browser_host_create_browser`，断言返回 `999`——证明**转发真到了 libcef_org.dll**
4. client 无 keyboard handler 时：断言代理装上了自己的 handler，F12 让 `show_dev_tools` 被调用
5. 500ms 内连按 F12：断言被去重；等 600ms 后再按：断言再次触发
6. client 自带 handler 时：断言原 handler 被包裹、F12 仍触发 DevTools、**原 `on_key_event` 仍被调用**、普通按键不触发 DevTools
7. `Ctrl+Shift+I` 同样触发
8. `cef_browser_host_create_browser_sync` 返回 `888`

在 Wine 下运行，所以 `__stdcall`/`__cdecl` 调用约定、DLL 预加载、导出转发这些**真实 Windows 加载器行为**都会被检验（x86 的栈平衡问题正是靠这一步抓）。

---

## 五、局限（必读）

这是**逻辑级验证**，不是端到端验证：

- `show_dev_tools` 是伪造的，只证明"调用被发起"，不证明 DevTools 窗口能渲染出界面
- 真实 CEF 里 DevTools 空白通常与 `devtools_resources.pak` / `resources.pak` 缺失有关，这属于运行时资源问题，本套件不覆盖
- 若目标程序走 `cef_browser_view_create`（Views 模式），本代理不覆盖该路径
- 最后一步仍需在真实 Windows 上做一次冒烟：替换 `libcef.dll`（原版改名 `libcef_org.dll`）→ 启动 → 按 F12

---

## 六、常见失败对照

| 现象 | 原因 |
|------|------|
| 静态：缺少 N 个导出 | 目标是第三方构建，导出集与官方 92.0.27 不同 → 用 `tools/gen_def.py` 从真实 DLL 重新生成，再 `gen_pragmas.py` |
| 静态：序号不匹配 | 同上，必须以真实 DLL 的序号为准 |
| 动态：`LoadLibrary` 失败 | 代理与 `libcef_org.dll` 位数不一致（32/64 混用 → 0xc000007b） |
| 动态：全部导出解析失败 | stub 未生成/未放到同目录，或代理 DllMain 预加载路径有问题 |
| 动态：`wine: Bad EXE format` | 镜像缺 wine32（x86 需要 `wine32:i386`） |
| 动态：F12 未触发 | keyboard handler 未被包裹（客户端重写了 `get_keyboard_handler` 且返回空/其他对象） |

---

## 七、真实 DLL 到手前 / 到手后

### 到手前：先用官方 92.0.27 当「降级参考」

你的目标 DLL（第三方 `92.0.0-dev_windows_92.2398+ga3306ed+...`）大概率基于同一批 Chromium 92 源码，导出表和官方 92.0.27 差异很小。手头没有时：

```bash
# 官方包下载地址（已验证可用）
https://cef-builds.spotifycdn.com/cef_binary_92.0.27+g274abcf+chromium-92.0.4515.159_windows32_minimal.tar.bz2
https://cef-builds.spotifycdn.com/cef_binary_92.0.27+g274abcf+chromium-92.0.4515.159_windows64_minimal.tar.bz2

# 解出 Release/libcef.dll，作为 verify/real/libcef_<arch>.dll 放进静态比对
```

这样能抓到「代理这边」的错（缺项、序号错、转发目标错），抓不到「第三方构建和官方差异」的错。C API 导出层在 92 内部非常稳定（这些导出是 cef_sandbox / cef_sandbox_win 等公共接口，与构建变体无关），风险主要在**序号**：第三方若换了编译器或编译参数，序号可能重排。

### 到手后：30 秒「即检」

在任意 Windows 机器（不需要 Python、不需要 dumpbin）：

```powershell
.\verify\tools\dump_exports.ps1 -Arch x64 -Ref <真实libcef.dll路径> -Proxy <代理.dll路径>
```

只比对导出表，输出 `[PASS] 可以部署` / `[FAIL] ...`。有 Python 的机器也可以用 `verify/tools/dump_exports.py`（Linux 也能跑）。

### 两者差异真的存在时

用仓库里的工具链一步重新生成（5 分钟）：

```bash
python3 tools/gen_def.py <真实libcef.dll> /tmp/full.def
python3 tools/gen_pragmas.py /tmp/full.def src/exports_pragma_x64.h
# x86 同理
```

提交、push、CI 重编，再跑一遍 `docker run --rm -v "$PWD":/work cef92-verify all`。
