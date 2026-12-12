# CEF 92 DevTools 强制开启代理 DLL

为目标程序自带的 **CEF 92 / chromium 92.0.4515.159** 打开开发者工具（F12 / Ctrl+Shift+I），
不需要修改宿主程序，也不需要本地编译——编译交给 GitHub Actions。

- 目标 libcef.dll 产品版本：`92.0.0-dev_windows_92.2398+ga3306ed+chromium-92.0.4515.159`
- 本工程的导出表取自官方 `cef_binary_92.0.27+chromium-92.0.4515.159`。两者是**同一个 Chromium
  分支（4515）**，C API 导出面一致；所有导出按**函数名**转发，不依赖具体构建号。

## 原理

编译产物就是一个叫 `libcef.dll` 的代理 DLL：

1. 宿主程序加载 `libcef.dll` 时，实际加载的是本代理；
2. 代理的导出表把 **除两个函数外** 的所有 CEF 导出转发给 `libcef_org.dll`
   （被重命名后的原始 libcef.dll）。转发通过 `#pragma comment(linker, "/EXPORT:...")`
   实现（`src/exports_pragma_x86.h` / `exports_pragma_x64.h`）——不用 `.def`
   转发器是因为 MSVC link.exe 有 bug：.def 转发项会报 LNK2001
   （StackOverflow 56408413）；
3. 只有 `cef_browser_host_create_browser` 和 `cef_browser_host_create_browser_sync`
   由本 DLL 自己实现：在调用原始函数前，包裹 `client` 的键盘处理器；
4. 捕获到 **F12** 或 **Ctrl+Shift+I** 时，调用
   `cef_browser_host_t::show_dev_tools` 弹出 DevTools 窗口，然后继续转发原按键逻辑。

目标程序完全没有 `CefKeyboardHandler` 时，代理会自己装一个，保证快捷键一定生效。
不需要 Detours，不需要注入，纯导出层代理。

## 目录

```
.
├─ .github/workflows/build.yml   # 云端编译（x86 + x64）
├─ include/                      # CEF 92 C API 头文件
├─ src/
│  ├─ worker.cpp                 # 代理实现
│  ├─ version.rc                 # 让 DLL 属性显示目标版本号
│  ├─ exports_x86.def            # 32 位自实现导出（2 项, 带 @序号）
│  ├─ exports_x64.def            # 64 位自实现导出（2 项, 带 @序号）
│  ├─ exports_pragma_x86.h       # 32 位转发导出（197 条 /EXPORT pragma）
│  └─ exports_pragma_x64.h       # 64 位转发导出（198 条 /EXPORT pragma）
├─ tools/
│  ├─ gen_def.py                 # 从任意 libcef.dll 生成完整导出 .def
│  └─ gen_pragmas.py             # 把 .def 转发项转成 pragma 头文件
└─ verify/                       # Docker 验证套件（Wine + MinGW，见 verify/README.md）
   ├─ Dockerfile
   ├─ run.sh                     # 静态导出表校验 + 动态钩子验证
   ├─ harness/harness.c          # 伪造 CEF 对象的测试程序
   └─ scripts/                   # 导出名单生成 / PE 导出表解析
```

## 一、云端编译

1. 在 GitHub 新建一个空仓库（私有即可）。
2. 把本目录推上去（`git init` → `git add .` → `git commit` → `git remote add` → `git push`）。
3. 打开仓库的 **Actions** 页，`build-libcef-devtool` 会自动运行，也可以手动
   `Run workflow`。
4. 运行结束后，在本次 run 的页面底部下载两个 artifact：
   - `libcef-devtool-x86` → 32 位 `libcef.dll`
   - `libcef-devtool-x64` → 64 位 `libcef.dll`

> workflow 使用 `windows-2022` runner + MSVC，静态链接 CRT（`/MT`），
> 产物不依赖 VC 运行库。

## 二、部署

以目标程序目录为例：

```text
YourApp\
  YourApp.exe
  libcef.dll        ← 原始文件
  ...
```

1. **备份** 原始 `libcef.dll`。
2. 把原始 `libcef.dll` 重命名为 **`libcef_org.dll`**（名字必须完全一致）。
3. 把对应架构（32/64 位）编译出的 `libcef.dll` 放到同一目录。
4. 启动程序，按 **F12** 或 **Ctrl+Shift+I**。

还原：删掉代理 `libcef.dll`，把 `libcef_org.dll` 改回 `libcef.dll`。

> 32 位程序用 x86 产物，64 位程序用 x64 产物，不能混用。
> 判断方法：任务管理器 → 详细信息 → 看进程是否带「(32 位)」。

## 三、验证是否生效

### 1. 部署前：Docker 自动化验证（推荐先跑）

不需要 Windows 机器，用 `verify/` 套件在 Linux + Docker 里验证两层：

- **静态**：解析代理 DLL 导出表，逐项比对名称、序号、转发目标；可与你真实的 `libcef.dll` 对比
- **动态**：Wine 下加载代理，用假 `libcef_org.dll` + 假 CEF 对象模拟按键，确认 F12 / Ctrl+Shift+I 真的调到 `show_dev_tools`

```bash
docker build -f verify/Dockerfile -t cef92-verify .
docker run --rm -v "$PWD":/work cef92-verify all
```

详细用法、文件放置和失败对照见 [verify/README.md](verify/README.md)。

### 2. 真机冒烟

- 按 F12 后应弹出独立 DevTools 窗口；
- 用 [DebugView](https://learn.microsoft.com/sysinternals/downloads/debugview) 可以看到：
  - `[cef_dev_tool] wrapped existing keyboard handler`
  - `[cef_dev_tool] installed own keyboard handler`
  - `[cef_dev_tool] show_dev_tools called`

## 四、常见问题

### 1. 按 F12 没反应

- 程序可能不是通过 `cef_browser_host_create_browser(_sync)` 创建浏览器
  （例如使用 CEF Views 的 `cef_browser_view_create`）。本代理只覆盖这两个最常用的入口。
- 先在 DebugView 里确认日志有没有出现，以区分「没触发」和「触发了但没弹窗」。

### 2. DevTools 窗口空白 / 打不开

CEF 需要 DevTools 前端资源。确认目标程序的资源目录里有与版本匹配的
`resources.pak`（多数程序自带）；如果仍然空白，把同版本 CEF 包 `Resources\`
里的 `devtools_resources.pak` 复制到程序资源目录再试。

### 3. 程序启动报「找不到入口点」/ 0xc0000139 / 0xc000007b

- `0xc000007b`：架构选错了（32 位程序用了 x64 DLL，或反之）。
- 「找不到入口点」：宿主导入了官方 92.0.27 里没有的导出。用**目标程序自己的**
  `libcef.dll` 重新生成导出表：

  ```bat
  dumpbin /exports libcef.dll > exports.txt
  ```

  或直接：

  ```bat
  python tools\gen_def.py libcef.dll src\exports_x86.def
  python tools\gen_pragmas.py src\exports_x86.def src\exports_pragma_x86.h
  ```

  （gen_def.py 生成含转发项的完整 .def，gen_pragmas.py 把转发项转成 pragma
  头文件，并把 .def 缩减为只剩自实现的 2 项。x64 同理。）

  重新提交后让 Actions 再编译一次。

### 4. 子进程

CEF 会启动渲染/GPU 子进程，它们同样加载这个 `libcef.dll`。代理只是转发导出，
子进程不受影响，也不会弹 DevTools。

### 5. 程序有签名 / 完整性校验

代理 DLL 是未签名文件，替换后可能被校验拦截。这类程序不建议继续尝试。

## 五、合规提醒

本工具仅用于调试你自己有权调试的程序。替换第三方程序的 DLL 可能违反其许可协议，
请自行确认使用场景。
