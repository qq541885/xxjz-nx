/* main.c -- 新宿决战 Switch 移植
 *
 * 流程：
 *   1. console 显示启动诊断（出问题能看见，不黑屏）
 *   2. 拿系统字体（SharedFont）交给 canvas 的 FreeType
 *   3. 建 SDL 窗口 + QuickJS 运行时
 *   4. 注册 document / Canvas2D / localStorage / rAF
 *   5. 从 SD 卡读 game.js 并执行
 *   6. 主循环：跑定时器 → 推帧
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <switch.h>
#include <SDL2/SDL.h>
#include "quickjs.h"

#include "canvas.h"
#include "platform.h"

#define GAME_DIR   "sdmc:/switch/xxjz"
#define GAME_JS    GAME_DIR "/game.js"
#define STORY_JS   GAME_DIR "/huaiyu-story.js"

static const int SCR_W = 1280;
static const int SCR_H = 720;

/* ------------------------------------------------------------------ */
static void say(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);
  consoleUpdate(NULL);
}

/* 读整个文件到内存（末尾补 0） */
static char *read_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz <= 0) { fclose(f); return NULL; }
  if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }

  char *buf = (char *)malloc((size_t)sz + 1);
  if (!buf) { fclose(f); return NULL; }
  size_t got = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  buf[got] = 0;
  if (out_len) *out_len = got;
  return buf;
}

/* 系统字体交给 canvas */
static void load_system_font(void) {
  const u32 types = BIT(PlSharedFontType_Standard) |
                    BIT(PlSharedFontType_ChineseSimplified) |
                    BIT((PlSharedFontType)2);
  Result rc = plInitialize(types);
  if (R_FAILED(rc)) {
    say("plInitialize = 0x%08x\n", (unsigned)rc);
    return;
  }
  PlFontData fd;
  if (R_SUCCEEDED(plGetSharedFontByType(&fd, PlSharedFontType_ChineseSimplified)) ||
      R_SUCCEEDED(plGetSharedFontByType(&fd, PlSharedFontType_Standard))) {
    canvas_set_font_memory(fd.address, fd.size);
    say("font: %u bytes\n", (unsigned)fd.size);
  } else {
    say("plGetSharedFontByType failed\n");
  }
}

/* 把异常打到屏幕 */
static void dump_exception(JSContext *ctx, const char *where) {
  JSValue e = JS_GetException(ctx);
  const char *s = JS_ToCString(ctx, e);
  printf("\n[%s] %s\n", where, s ? s : "(null)");
  if (s) JS_FreeCString(ctx, s);

  /* stack 里通常带行号，对定位语法/运行时错误很关键 */
  JSValue stack = JS_GetPropertyStr(ctx, e, "stack");
  if (!JS_IsUndefined(stack)) {
    const char *ss = JS_ToCString(ctx, stack);
    if (ss) { printf("%s\n", ss); JS_FreeCString(ctx, ss); }
  }
  JS_FreeValue(ctx, stack);
  JS_FreeValue(ctx, e);
  consoleUpdate(NULL);
}

/* ------------------------------------------------------------------ */
int main(void) {
  consoleInit(NULL);
  printf("\x1b[2J\x1b[H");
  say("==============================\n");
  say(" 新宿决战 · Switch\n");
  say("==============================\n\n");

  /* 1. 系统字体 */
  load_system_font();

  /* 2. SDL */
  if (platform_init_video(SCR_W, SCR_H) != 0) {
    say("SDL video init failed: %s\n", SDL_GetError());
    goto wait_exit;
  }
  say("video: %dx%d\n", SCR_W, SCR_H);

  /* 3. QuickJS */
  JSRuntime *rt = JS_NewRuntime();
  if (!rt) { say("JS_NewRuntime failed\n"); goto wait_exit; }
  JS_SetMemoryLimit(rt, 512 * 1024 * 1024);
  JS_SetMaxStackSize(rt, 4 * 1024 * 1024);

  JSContext *ctx = JS_NewContext(rt);
  if (!ctx) { say("JS_NewContext failed\n"); JS_FreeRuntime(rt); goto wait_exit; }

  platform_register(ctx);
  say("js context ready\n");

  /* 4. 读 game.js */
  size_t js_len = 0;
  char *game_js = read_file(GAME_JS, &js_len);
  if (!game_js) {
    say("\n找不到 %s\n", GAME_JS);
    say("把 game.js / huaiyu-story.js 放到 %s/\n", GAME_DIR);
    goto cleanup_js;
  }
  say("game.js: %u bytes\n", (unsigned)js_len);

  /* 5. 执行 */
  say("evaluating...\n");
  {
    u64 t0 = svcGetSystemTick();
    JSValue r = JS_Eval(ctx, game_js, js_len, "game.js", JS_EVAL_TYPE_GLOBAL);
    u64 t1 = svcGetSystemTick();
    double ms = (double)(t1 - t0) * 1000.0 / (double)armGetSystemTickFreq();
    if (JS_IsException(r)) {
      dump_exception(ctx, "game.js");
      JS_FreeValue(ctx, r);
      free(game_js);
      goto cleanup_js;
    }
    JS_FreeValue(ctx, r);
    say("game.js ok in %.0f ms\n", ms);
  }
  free(game_js);

  /* 可选：剧情运行时（依赖 game.js 已定义的东西） */
  {
    size_t sl = 0;
    char *story = read_file(STORY_JS, &sl);
    if (story) {
      say("story.js: %u bytes\n", (unsigned)sl);
      JSValue r = JS_Eval(ctx, story, sl, "huaiyu-story.js", JS_EVAL_TYPE_GLOBAL);
      if (JS_IsException(r)) dump_exception(ctx, "story.js");
      JS_FreeValue(ctx, r);
      free(story);
    }
  }

  say("\n进入主循环，按 + 退出\n");

  /* 6. 主循环 */
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  PadState pad;
  padInitializeDefault(&pad);

  while (appletMainLoop()) {
    padUpdate(&pad);
    if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;

    /* 定时器驱动交给 JS 自己的 rAF */
    platform_run_timers(ctx);
    platform_present_if_needed();

    /* 处理 SDL 事件队列，避免窗口无响应 */
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      if (ev.type == SDL_QUIT) goto done;
    }

    SDL_Delay(1);
  }

done:
  JS_FreeContext(ctx);
  JS_FreeRuntime(rt);
  platform_shutdown_video();
  consoleExit(NULL);
  return 0;

cleanup_js:
  JS_FreeContext(ctx);
  JS_FreeRuntime(rt);
  platform_shutdown_video();

wait_exit:
  say("\n按 + 退出\n");
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  PadState p2;
  padInitializeDefault(&p2);
  while (appletMainLoop()) {
    padUpdate(&p2);
    if (padGetButtonsDown(&p2) & HidNpadButton_Plus) break;
    consoleUpdate(NULL);
  }
  consoleExit(NULL);
  return 1;
}
