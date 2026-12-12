/*
 * harness.exe —— 动态验证代理 libcef.dll 的钩子逻辑。
 *
 * 用伪造的 CEF 对象（client / browser / browser_host / keyboard_handler）
 * 代替真实 Chromium，验证：
 *   1. 代理 DLL 能加载，且全部导出可解析（含按序号）
 *   2. cef_browser_host_create_browser 被转发到 libcef_org.dll（魔数返回值）
 *   3. client 没有 keyboard handler 时，代理会安装自己的 handler
 *   4. client 已有 handler 时，代理会包裹它，原回调仍被调用
 *   5. F12 / Ctrl+Shift+I 触发 show_dev_tools，其余按键不触发
 *   6. 同一窗口 500ms 内重复触发会被去重
 *
 * 编译（在容器里）：
 *   i686-w64-mingw32-gcc -I<仓库根> -I<生成目录> -o harness.exe harness.c
 * 运行：
 *   wine harness.exe
 */

#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "include/capi/cef_client_capi.h"
#include "include/capi/cef_browser_capi.h"
#include "include/capi/cef_keyboard_handler_capi.h"

#include "export_names.h"  /* 由 verify/scripts/gen_exports.py 生成 */

static int g_fails = 0;

static void check(int cond, const char* msg) {
  printf("[%s] %s\n", cond ? "PASS" : "FAIL", msg);
  if (!cond) g_fails++;
}

#define CHECK(cond, msg) check((cond) ? 1 : 0, (msg))

/* ------------------------------------------------------------------ */
/* 伪造的 CEF 对象                                                      */
/* ------------------------------------------------------------------ */

static int g_show_calls;
static int g_orig_key_calls;
static int g_orig_pre_calls;

static cef_browser_host_t g_host;
static cef_browser_t g_browser;
static cef_client_t g_client;
static cef_keyboard_handler_t g_orig_kh;

static void CEF_CALLBACK FakeShowDevTools(
    cef_browser_host_t* self, const cef_window_info_t* window_info,
    cef_client_t* client, const cef_browser_settings_t* settings,
    const cef_point_t* inspect_element_at) {
  (void)self; (void)window_info; (void)client; (void)settings;
  (void)inspect_element_at;
  g_show_calls++;
}

static cef_browser_host_t* CEF_CALLBACK FakeGetHost(cef_browser_t* self) {
  (void)self;
  return &g_host;
}

static int CEF_CALLBACK FakeOrigPreKey(cef_keyboard_handler_t* self,
                                       cef_browser_t* browser,
                                       const cef_key_event_t* event,
                                       cef_event_handle_t os_event,
                                       int* is_keyboard_shortcut) {
  (void)self; (void)browser; (void)event; (void)os_event;
  (void)is_keyboard_shortcut;
  g_orig_pre_calls++;
  return 0;
}

static int CEF_CALLBACK FakeOrigKey(cef_keyboard_handler_t* self,
                                    cef_browser_t* browser,
                                    const cef_key_event_t* event,
                                    cef_event_handle_t os_event) {
  (void)self; (void)browser; (void)event; (void)os_event;
  g_orig_key_calls++;
  return 1;
}

/* 模拟应用没有 keyboard handler 的情况 */
static cef_keyboard_handler_t* CEF_CALLBACK FakeGetKhNone(cef_client_t* self) {
  (void)self;
  return NULL;
}

/* 模拟应用自带 keyboard handler 的情况 */
static cef_keyboard_handler_t* CEF_CALLBACK FakeGetKhOrig(cef_client_t* self) {
  (void)self;
  return &g_orig_kh;
}

static void setup_fakes(void) {
  memset(&g_host, 0, sizeof(g_host));
  g_host.show_dev_tools = FakeShowDevTools;

  memset(&g_browser, 0, sizeof(g_browser));
  g_browser.get_host = FakeGetHost;

  memset(&g_orig_kh, 0, sizeof(g_orig_kh));
  g_orig_kh.on_pre_key_event = FakeOrigPreKey;
  g_orig_kh.on_key_event = FakeOrigKey;
}

static void fire_key(cef_keyboard_handler_t* kh, int vk, uint32 modifiers) {
  cef_key_event_t ev;
  memset(&ev, 0, sizeof(ev));
  ev.type = KEYEVENT_RAWKEYDOWN;
  ev.windows_key_code = vk;
  ev.native_key_code = vk;
  ev.modifiers = modifiers;
  kh->on_key_event(kh, &g_browser, &ev, 0);
}

/* ------------------------------------------------------------------ */
/* 导出函数原型（与 CEF 92 头部声明一致）                                */
/* ------------------------------------------------------------------ */

typedef int (*create_browser_fn)(
    const cef_window_info_t* window_info, cef_client_t* client,
    const cef_string_t* url, const cef_browser_settings_t* settings,
    cef_dictionary_value_t* extra_info, cef_request_context_t* request_context);

typedef cef_browser_t* (*create_browser_sync_fn)(
    const cef_window_info_t* window_info, cef_client_t* client,
    const cef_string_t* url, const cef_browser_settings_t* settings,
    cef_dictionary_value_t* extra_info, cef_request_context_t* request_context);

int main(void) {
  int i;
  int missing = 0;
  HMODULE mod;
  create_browser_fn create_browser;
  create_browser_sync_fn create_browser_sync;

  setup_fakes();
  printf("[INFO] 架构：%s，期望导出数：%d\n", VERIFY_ARCH,
         EXPECTED_EXPORT_COUNT);

  /* 1. 加载代理 DLL（DllMain 里会预加载同目录的 libcef_org.dll） */
  mod = LoadLibraryA("libcef.dll");
  CHECK(mod != NULL, "LoadLibrary(libcef.dll) 成功");
  if (!mod) {
    printf("[INFO] GetLastError=%lu\n", (unsigned long)GetLastError());
    printf("[RESULT] 无法加载代理 DLL，后续测试跳过\n");
    return 1;
  }

  /* 2. 导出完整性：逐个按名字解析 */
  for (i = 0; i < EXPECTED_EXPORT_COUNT; i++) {
    if (!GetProcAddress(mod, kExportNames[i])) {
      if (missing < 10) {
        printf("[FAIL] 缺少导出：%s\n", kExportNames[i]);
      }
      missing++;
    }
  }
  if (missing >= 10) {
    printf("[INFO] 共缺少 %d 个导出\n", missing);
  }
  CHECK(missing == 0, "全部导出可按名字解析（转发到 libcef_org.dll）");

  /* 3. 按序号解析两个自实现导出 */
  {
    FARPROC by_ord = GetProcAddress(
        mod, MAKEINTRESOURCEA(ORD_CREATE_BROWSER));
    FARPROC by_name = GetProcAddress(mod,
                                     "cef_browser_host_create_browser");
    CHECK(by_ord != NULL, "按序号可取到 cef_browser_host_create_browser");
    CHECK(by_ord == by_name, "按序号与按名字取到同一地址");

    by_ord = GetProcAddress(mod, MAKEINTRESOURCEA(ORD_CREATE_BROWSER_SYNC));
    by_name = GetProcAddress(mod,
                             "cef_browser_host_create_browser_sync");
    CHECK(by_ord != NULL, "按序号可取到 cef_browser_host_create_browser_sync");
    CHECK(by_ord == by_name, "按序号与按名字取到同一地址（sync）");
  }

  create_browser =
      (create_browser_fn)GetProcAddress(mod,
                                        "cef_browser_host_create_browser");
  create_browser_sync =
      (create_browser_sync_fn)GetProcAddress(
          mod, "cef_browser_host_create_browser_sync");
  CHECK(create_browser != NULL, "取到 create_browser 函数指针");
  CHECK(create_browser_sync != NULL, "取到 create_browser_sync 函数指针");
  if (!create_browser || !create_browser_sync) {
    return 1;
  }

  /* 4. 路径 A：应用没有 keyboard handler */
  memset(&g_client, 0, sizeof(g_client));
  g_client.get_keyboard_handler = FakeGetKhNone;

  {
    int rv = create_browser(NULL, &g_client, NULL, NULL, NULL, NULL);
    CHECK(rv == STUB_CREATE_BROWSER_RV,
          "create_browser 转发到 libcef_org.dll（返回魔数 999）");

    {
      cef_keyboard_handler_t* kh = g_client.get_keyboard_handler(&g_client);
      CHECK(kh != NULL, "应用无 handler 时，代理装上了自己的 keyboard handler");
      CHECK(kh != &g_orig_kh, "装上的不是伪造的原始 handler");

      if (kh) {
        fire_key(kh, VK_F12, 0);
        CHECK(g_show_calls == 1, "F12 触发 show_dev_tools（第 1 次）");

        fire_key(kh, VK_F12, 0);
        CHECK(g_show_calls == 1, "500ms 内重复 F12 被去重");

        Sleep(600);
        fire_key(kh, VK_F12, 0);
        CHECK(g_show_calls == 2, "超过 500ms 后 F12 再次触发");
      }
    }
  }

  /* 5. 路径 B：应用自带 keyboard handler，应被包裹且原回调仍生效 */
  Sleep(600);
  memset(&g_client, 0, sizeof(g_client));
  g_client.get_keyboard_handler = FakeGetKhOrig;
  {
    int rv = create_browser(NULL, &g_client, NULL, NULL, NULL, NULL);
    CHECK(rv == STUB_CREATE_BROWSER_RV, "路径 B：create_browser 同样被转发");

    {
      cef_keyboard_handler_t* kh = g_client.get_keyboard_handler(&g_client);
      CHECK(kh == &g_orig_kh, "应用自带的 handler 仍被返回（未替换对象）");

      fire_key(kh, VK_F12, 0);
      CHECK(g_show_calls == 3, "包裹后 F12 仍触发 show_dev_tools");
      CHECK(g_orig_key_calls == 1, "原 on_key_event 仍被调用（未丢失应用逻辑）");

      fire_key(kh, 'A', 0);
      CHECK(g_show_calls == 3, "普通按键不触发 DevTools");
      CHECK(g_orig_key_calls == 2, "普通按键照常传给原回调");

      Sleep(600);
      fire_key(kh, 'I', EVENTFLAG_CONTROL_DOWN | EVENTFLAG_SHIFT_DOWN);
      CHECK(g_show_calls == 4, "Ctrl+Shift+I 触发 show_dev_tools");
      CHECK(g_orig_key_calls == 3, "Ctrl+Shift+I 也转发给原回调");
    }
  }

  /* 6. sync 导出同样转发 */
  {
    cef_browser_t* rv = create_browser_sync(NULL, &g_client, NULL, NULL,
                                            NULL, NULL);
    CHECK(rv == (cef_browser_t*)STUB_CREATE_BROWSER_SYNC_RV,
          "create_browser_sync 转发到 libcef_org.dll（返回魔数 888）");
  }

  printf("\n");
  if (g_fails) {
    printf("[RESULT] FAIL（%d 项不通过）\n", g_fails);
    return 1;
  }
  printf("[RESULT] PASS\n");
  return 0;
}
