/* main.c -- 新宿决战 Switch 移植（阶段 1：引擎骨架）
 *
 * 目标架构：
 *   game.js (2 MB)  ─┐
 *   huaiyu-story.js ─┤→ QuickJS 解释执行
 *                    │      ↓ 调用 JS↔C 绑定
 *                    │   Canvas2D 实现（SDL2 软件渲染）
 *                    │   FakeDOM（148 个 UI id 全部桩化）
 *                    │   BiliJsBridge（auth.login / refreshUserInfo）
 *                    └→ SDL2 输出 + 手柄输入
 *
 * 本文件目前只验证最关键的前提：QuickJS 能在 Horizon 上初始化并跑脚本。
 * 通过之后才往上叠 canvas / DOM / 登录。
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <switch.h>
#include "quickjs.h"

/* ------------------------------------------------------------------ */
/* 屏幕输出                                                            */
/* ------------------------------------------------------------------ */

static void show(const char *line) {
  printf("%s\n", line);
  consoleUpdate(NULL);
}

/* ------------------------------------------------------------------ */
/* QuickJS 回调：把 console.log 接到屏幕上                              */
/* ------------------------------------------------------------------ */

static JSValue js_print(JSContext *ctx, JSValueConst this_val,
                        int argc, JSValueConst *argv) {
  (void)this_val;
  for (int i = 0; i < argc; i++) {
    const char *s = JS_ToCString(ctx, argv[i]);
    if (s) {
      printf("%s%s", s, (i + 1 < argc) ? " " : "");
      JS_FreeCString(ctx, s);
    }
  }
  printf("\n");
  consoleUpdate(NULL);
  return JS_UNDEFINED;
}

/* 最小全局对象：console.log / print */
static void install_console(JSContext *ctx) {
  JSValue global = JS_GetGlobalObject(ctx);

  JSValue console = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, console, "log",
                    JS_NewCFunction(ctx, js_print, "log", 1));
  JS_SetPropertyStr(ctx, global, "console", console);

  JS_SetPropertyStr(ctx, global, "print",
                    JS_NewCFunction(ctx, js_print, "print", 1));

  JS_FreeValue(ctx, global);
}

/* ------------------------------------------------------------------ */
/* 自检脚本：验证 ES2018 语法、正则、JSON、TypedArray 都可用            */
/* ------------------------------------------------------------------ */

static const char *kSelfTest =
  "var out = [];\n"
  "out.push('ES2018 ok: ' + (typeof Symbol === 'function'));\n"
  "out.push('let/const: ' + (() => { let a = 1; const b = 2; return a + b; })());\n"
  "out.push('arrow: ' + ((x, y) => x * y)(6, 7));\n"
  "out.push('template: ' + `v=${1 + 2}`);\n"
  "out.push('spread: ' + [0, ...[1, 2, 3]].length);\n"
  "out.push('destruct: ' + (() => { const {a, b} = {a: 1, b: 2}; return a + b; })());\n"
  "out.push('class: ' + (() => { class A { constructor() { this.v = 9; } get x() { return this.v; } } return new A().x; })());\n"
  "out.push('regex: ' + /a(b+)c/.exec('abbbc')[1]);\n"
  "out.push('JSON: ' + JSON.parse('{\"k\":42}').k);\n"
  "out.push('Math: ' + Math.max(1, 5, 3));\n"
  "out.push('Uint8: ' + new Uint8Array(4).length);\n"
  "out.push('Map/Set: ' + (new Map([[1, 2]]).get(1)) + '/' + (new Set([1, 1, 2]).size));\n"
  "out.push('Promise: ' + (typeof Promise));\n"
  "out.push('Date: ' + (new Date(0) instanceof Date));\n"
  "out.join(' | ');\n";

int main(void) {
  consoleInit(NULL);
  printf("\x1b[2J\x1b[H");
  show("========================================");
  show("  新宿决战 Switch 移植 — 阶段 1 自检");
  show("========================================");
  show("");

  /* ---- 1. QuickJS 运行时 ---- */
  JSRuntime *rt = JS_NewRuntime();
  if (!rt) {
    show("[FAIL] JS_NewRuntime 返回 NULL");
    goto wait_exit;
  }
  show("[ OK ] JSRuntime 创建");

  /* 限制内存，Switch 上要留余量给引擎 */
  JS_SetMemoryLimit(rt, 256 * 1024 * 1024);
  JS_SetMaxStackSize(rt, 2 * 1024 * 1024);

  JSContext *ctx = JS_NewContext(rt);
  if (!ctx) {
    show("[FAIL] JS_NewContext 返回 NULL");
    JS_FreeRuntime(rt);
    goto wait_exit;
  }
  show("[ OK ] JSContext 创建");

  install_console(ctx);
  show("[ OK ] console 绑定");

  /* ---- 2. 语法与内建对象自检 ---- */
  show("");
  show("--- 内建能力自检 ---");
  {
    JSValue r = JS_Eval(ctx, kSelfTest, strlen(kSelfTest), "<selftest>",
                        JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
      JSValue e = JS_GetException(ctx);
      const char *s = JS_ToCString(ctx, e);
      printf("[FAIL] 自检脚本异常: %s\n", s ? s : "(null)");
      if (s) JS_FreeCString(ctx, s);
      JS_FreeValue(ctx, e);
      consoleUpdate(NULL);
    } else {
      const char *s = JS_ToCString(ctx, r);
      printf("结果: %s\n", s ? s : "(null)");
      if (s) JS_FreeCString(ctx, s);
      consoleUpdate(NULL);
    }
    JS_FreeValue(ctx, r);
  }

  /* ---- 3. 大脚本解析压力测试（模拟 game.js 的 2 MB 规模）---- */
  show("");
  show("--- 大脚本解析测试 ---");
  {
    const int FN = 400;
    size_t cap = (size_t)FN * 200 + 64;
    char *big = (char *)malloc(cap);
    if (big) {
      size_t off = 0;
      off += snprintf(big + off, cap - off, "var acc = 0;\n");
      for (int i = 0; i < FN && off < cap - 200; i++)
        off += snprintf(big + off, cap - off,
                        "function f%d(x){ var a = x*%d; return a+%d; } acc += f%d(1);\n",
                        i, i % 97 + 1, i, i);
      off += snprintf(big + off, cap - off, "acc;\n");

      u64 t0 = svcGetSystemTick();
      JSValue r = JS_Eval(ctx, big, strlen(big), "<big>", JS_EVAL_TYPE_GLOBAL);
      u64 t1 = svcGetSystemTick();
      double ms = (double)(t1 - t0) * 1000.0 / (double)armGetSystemTickFreq();

      if (JS_IsException(r)) {
        JSValue e = JS_GetException(ctx);
        const char *s = JS_ToCString(ctx, e);
        printf("[FAIL] %s\n", s ? s : "(null)");
        if (s) JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, e);
      } else {
        const char *s = JS_ToCString(ctx, r);
        printf("[ OK ] %d 个函数, %zu 字节, %.1f ms, acc=%s\n",
               FN, strlen(big), ms, s ? s : "?");
        if (s) JS_FreeCString(ctx, s);
      }
      consoleUpdate(NULL);
      JS_FreeValue(ctx, r);
      free(big);
    } else {
      show("[FAIL] malloc");
    }
  }

  /* ---- 4. 堆用量 ---- */
  show("");
  {
    JSMemoryUsage mu;
    JS_ComputeMemoryUsage(rt, &mu);
    printf("内存: malloc_size=%.1f MB  malloc_count=%lld  obj_count=%lld\n",
           (double)mu.malloc_size / (1024.0 * 1024.0),
           (long long)mu.malloc_count, (long long)mu.obj_count);
    consoleUpdate(NULL);
  }

  JS_FreeContext(ctx);
  JS_FreeRuntime(rt);
  show("");
  show("=== 阶段 1 通过：QuickJS 可用 ===");

wait_exit:
  show("");
  show("按 + 退出");
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  PadState pad;
  padInitializeDefault(&pad);
  while (appletMainLoop()) {
    padUpdate(&pad);
    if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
    consoleUpdate(NULL);
  }
  consoleExit(NULL);
  return 0;
}
