// ---------------------------------------------------------------------------
// libcef devtools 强制开启代理 (CEF 92 / chromium 92.0.4515.159)
//
// 原理:
//   本 DLL 以 libcef.dll 的名字被目标程序加载, 所有导出通过 .def 转发到
//   libcef_org.dll (被重命名后的原始 libcef.dll)。只有
//   cef_browser_host_create_browser / _sync 由本 DLL 自己实现:
//   在调用真正的创建函数之前, 把 client 的键盘处理器替换/包裹成我们自己的,
//   拦截 F12 / Ctrl+Shift+I 并调用 cef_browser_host_t::show_dev_tools。
//
// 不需要 Detours, 不需要修改目标程序, 纯导出层代理。
// ---------------------------------------------------------------------------

#include <windows.h>
#include <stdint.h>
#include <wchar.h>
#include <string.h>

#include "include/capi/cef_base_capi.h"
#include "include/capi/cef_browser_capi.h"
#include "include/capi/cef_client_capi.h"
#include "include/capi/cef_keyboard_handler_capi.h"

// ---------------------------------------------------------------------------
// 转发导出 (pragma /EXPORT 方式)
// .def 转发器在 MSVC link.exe 下会报 LNK2001 (linker bug, 见
// StackOverflow 56408413), 故转发项统一放在 pragma 头文件里。
// ---------------------------------------------------------------------------
#if defined(_M_IX86)
#include "exports_pragma_x86.h"
#elif defined(_M_X64)
#include "exports_pragma_x64.h"
#else
#error "仅支持 x86/x64"
#endif

// ---------------------------------------------------------------------------
// 真正的 libcef.dll (被重命名为 libcef_org.dll) 的函数指针
// ---------------------------------------------------------------------------

// 注意: libcef 的顶层导出函数是 cdecl, 不能用 CEF_CALLBACK(__stdcall),
// 否则 x86 下经指针调用会栈不平衡。
typedef int(*cef_create_browser_fn)(
    const cef_window_info_t* windowInfo,
    cef_client_t* client,
    const cef_string_t* url,
    const cef_browser_settings_t* settings,
    cef_dictionary_value_t* extra_info,
    cef_request_context_t* request_context);

typedef cef_browser_t*(*cef_create_browser_sync_fn)(
    const cef_window_info_t* windowInfo,
    cef_client_t* client,
    const cef_string_t* url,
    const cef_browser_settings_t* settings,
    cef_dictionary_value_t* extra_info,
    cef_request_context_t* request_context);

static HMODULE g_real_module = NULL;
static cef_create_browser_fn g_real_create_browser = NULL;
static cef_create_browser_sync_fn g_real_create_browser_sync = NULL;

// 被包裹的原始键盘处理器 (通常是目标程序自己的 CefKeyboardHandler)。
// 支持多个 client/处理器, 避免全局单例串线。
struct WrappedKh {
  cef_keyboard_handler_t* self;
  int(CEF_CALLBACK* on_pre)(cef_keyboard_handler_t*, cef_browser_t*,
                            const cef_key_event_t*, cef_event_handle_t, int*);
  int(CEF_CALLBACK* on_key)(cef_keyboard_handler_t*, cef_browser_t*,
                            const cef_key_event_t*, cef_event_handle_t);
};

static WrappedKh g_wrapped[8];
static int g_wrapped_count = 0;

static WrappedKh* FindWrapped(cef_keyboard_handler_t* self) {
  for (int i = 0; i < g_wrapped_count; ++i) {
    if (g_wrapped[i].self == self)
      return &g_wrapped[i];
  }
  return NULL;
}

static DWORD g_last_show_tick = 0;

// ---------------------------------------------------------------------------
// 解析原始 libcef 导出
// ---------------------------------------------------------------------------

static void EnsureRealModule() {
  if (g_real_module && g_real_create_browser)
    return;

  if (!g_real_module) {
    // 正常情况下 DllMain 已按绝对路径预加载; 这里作为兜底。
    g_real_module = LoadLibraryA("libcef_org.dll");
  }
  if (!g_real_module)
    return;

  g_real_create_browser = (cef_create_browser_fn)GetProcAddress(
      g_real_module, "cef_browser_host_create_browser");
  g_real_create_browser_sync = (cef_create_browser_sync_fn)GetProcAddress(
      g_real_module, "cef_browser_host_create_browser_sync");
}

// 预加载同目录下的 libcef_org.dll。
// 这样即使宿主用完整路径从非 PATH 目录加载本代理, .def 里的转发器
// (libcef_org.xxx) 也能直接命中已加载模块, 不会因搜索路径失败。
static void PreloadRealModule(HMODULE self) {
  wchar_t path[MAX_PATH];
  DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
  if (n == 0 || n >= MAX_PATH)
    return;

  wchar_t* slash = wcsrchr(path, L'\\');
  if (!slash)
    return;

  const wchar_t* real_name = L"libcef_org.dll";
  size_t remain = MAX_PATH - (size_t)(slash - path + 1);
  if (wcslen(real_name) + 1 > remain)
    return;
  wcscpy_s(slash + 1, remain, real_name);

  g_real_module = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}

// ---------------------------------------------------------------------------
// 打开 DevTools
// ---------------------------------------------------------------------------

static void ShowDevToolsFor(cef_browser_t* browser) {
  if (!browser)
    return;

  // 500ms 内只开一次, 避免 pre/key 双重触发
  DWORD now = GetTickCount();
  if (now - g_last_show_tick < 500)
    return;
  g_last_show_tick = now;

  cef_browser_host_t* host = browser->get_host(browser);
  if (!host)
    return;

  cef_window_info_t window_info;
  memset(&window_info, 0, sizeof(window_info));
  window_info.style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN |
                      WS_CLIPSIBLINGS | WS_VISIBLE;
  window_info.parent_window = NULL;
  window_info.x = CW_USEDEFAULT;
  window_info.y = CW_USEDEFAULT;
  window_info.width = CW_USEDEFAULT;
  window_info.height = CW_USEDEFAULT;

  cef_browser_settings_t settings;
  memset(&settings, 0, sizeof(settings));
  settings.size = sizeof(settings);

  host->show_dev_tools(host, &window_info, NULL, &settings, NULL);
  OutputDebugStringA("[cef_dev_tool] show_dev_tools called\n");
}

static int IsDevToolsKey(const cef_key_event_t* event) {
  if (!event)
    return 0;

  if (event->type != KEYEVENT_RAWKEYDOWN)
    return 0;

  if (event->windows_key_code == VK_F12)
    return 1;

  // Ctrl+Shift+I
  if (event->windows_key_code == 'I' &&
      (event->modifiers & EVENTFLAG_CONTROL_DOWN) &&
      (event->modifiers & EVENTFLAG_SHIFT_DOWN))
    return 1;

  return 0;
}

// ---------------------------------------------------------------------------
// 我们自己的键盘处理器 (目标程序没有键盘处理器时使用)
// ---------------------------------------------------------------------------

static void CEF_CALLBACK KhAddRef(cef_base_ref_counted_t* self) {
  (void)self;
}
static int CEF_CALLBACK KhRelease(cef_base_ref_counted_t* self) {
  (void)self;
  return 1;
}
static int CEF_CALLBACK KhHasOneRef(cef_base_ref_counted_t* self) {
  (void)self;
  return 1;
}
static int CEF_CALLBACK KhHasAtLeastOneRef(cef_base_ref_counted_t* self) {
  (void)self;
  return 1;
}

static int CEF_CALLBACK HookedOnPreKeyEvent(
    cef_keyboard_handler_t* self, cef_browser_t* browser,
    const cef_key_event_t* event, cef_event_handle_t os_event,
    int* is_keyboard_shortcut);

static int CEF_CALLBACK HookedOnKeyEvent(cef_keyboard_handler_t* self,
                                        cef_browser_t* browser,
                                        const cef_key_event_t* event,
                                        cef_event_handle_t os_event);

static cef_keyboard_handler_t g_our_keyboard_handler;

static void InitOurKeyboardHandler() {
  memset(&g_our_keyboard_handler, 0, sizeof(g_our_keyboard_handler));
  g_our_keyboard_handler.base.size = sizeof(cef_keyboard_handler_t);
  g_our_keyboard_handler.base.add_ref = KhAddRef;
  g_our_keyboard_handler.base.release = KhRelease;
  g_our_keyboard_handler.base.has_one_ref = KhHasOneRef;
  g_our_keyboard_handler.base.has_at_least_one_ref = KhHasAtLeastOneRef;
  g_our_keyboard_handler.on_pre_key_event = HookedOnPreKeyEvent;
  g_our_keyboard_handler.on_key_event = HookedOnKeyEvent;
}

static cef_keyboard_handler_t* CEF_CALLBACK HookedGetKeyboardHandler(
    cef_client_t* self) {
  (void)self;
  return &g_our_keyboard_handler;
}

static int CEF_CALLBACK HookedOnPreKeyEvent(
    cef_keyboard_handler_t* self, cef_browser_t* browser,
    const cef_key_event_t* event, cef_event_handle_t os_event,
    int* is_keyboard_shortcut) {
  if (IsDevToolsKey(event)) {
    ShowDevToolsFor(browser);
    if (is_keyboard_shortcut)
      *is_keyboard_shortcut = 1;
    return 1;
  }

  WrappedKh* wrapped = FindWrapped(self);
  if (wrapped && wrapped->on_pre)
    return wrapped->on_pre(self, browser, event, os_event,
                           is_keyboard_shortcut);
  return 0;
}

static int CEF_CALLBACK HookedOnKeyEvent(cef_keyboard_handler_t* self,
                                         cef_browser_t* browser,
                                         const cef_key_event_t* event,
                                         cef_event_handle_t os_event) {
  if (IsDevToolsKey(event))
    ShowDevToolsFor(browser);

  WrappedKh* wrapped = FindWrapped(self);
  if (wrapped && wrapped->on_key)
    return wrapped->on_key(self, browser, event, os_event);
  return 0;
}

// 在调用真正 create_browser 之前, 包裹 client 的键盘处理器。
static void WrapKeyboardHandler(cef_client_t* client) {
  if (!client)
    return;

  InitOurKeyboardHandler();

  cef_keyboard_handler_t* kh = NULL;
  if (client->get_keyboard_handler)
    kh = client->get_keyboard_handler(client);

  if (kh) {
    if (FindWrapped(kh)) {
      // 已经包裹过, 避免重复包裹导致递归。
      return;
    }
    if (g_wrapped_count < (int)(sizeof(g_wrapped) / sizeof(g_wrapped[0]))) {
      g_wrapped[g_wrapped_count].self = kh;
      g_wrapped[g_wrapped_count].on_pre = kh->on_pre_key_event;
      g_wrapped[g_wrapped_count].on_key = kh->on_key_event;
      ++g_wrapped_count;
    }
    kh->on_pre_key_event = HookedOnPreKeyEvent;
    kh->on_key_event = HookedOnKeyEvent;
    OutputDebugStringA("[cef_dev_tool] wrapped existing keyboard handler\n");
  } else {
    // 目标程序没有键盘处理器: 直接返回我们自己的, 保证 F12 一定生效。
    client->get_keyboard_handler = HookedGetKeyboardHandler;
    OutputDebugStringA("[cef_dev_tool] installed own keyboard handler\n");
  }
}

// ---------------------------------------------------------------------------
// 覆盖 libcef 的两个创建浏览器入口
// ---------------------------------------------------------------------------

// 注意: 这两个是普通导出函数(非回调), 不能加 CEF_CALLBACK,
// 否则 x86 下与头文件声明(cdecl)冲突报 C2373。
extern "C" int cef_browser_host_create_browser(
    const cef_window_info_t* windowInfo, cef_client_t* client,
    const cef_string_t* url, const cef_browser_settings_t* settings,
    cef_dictionary_value_t* extra_info, cef_request_context_t* request_context) {
  EnsureRealModule();
  WrapKeyboardHandler(client);
  if (g_real_create_browser)
    return g_real_create_browser(windowInfo, client, url, settings, extra_info,
                                 request_context);
  return 0;
}

extern "C" cef_browser_t* cef_browser_host_create_browser_sync(
    const cef_window_info_t* windowInfo, cef_client_t* client,
    const cef_string_t* url, const cef_browser_settings_t* settings,
    cef_dictionary_value_t* extra_info, cef_request_context_t* request_context) {
  EnsureRealModule();
  WrapKeyboardHandler(client);
  if (g_real_create_browser_sync)
    return g_real_create_browser_sync(windowInfo, client, url, settings,
                                      extra_info, request_context);
  return NULL;
}

// ---------------------------------------------------------------------------
// DllMain
// ---------------------------------------------------------------------------

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(hModule);
    PreloadRealModule(hModule);
  }
  return TRUE;
}
