/* platform.h -- SDL 输出与 JS 绑定入口 */
#pragma once

#include "quickjs.h"
#include "canvas.h"

/* 创建 SDL 窗口/渲染器/纹理 */
int  platform_init_video(int w, int h);
void platform_shutdown_video(void);

/* 把 Canvas2D / document / window 挂到 JS 全局 */
void platform_register(JSContext *ctx);

/* 主画布（#cv） */
Canvas *platform_main_canvas(void);

/* 每帧把主画布推上屏（如果 JS 没自己调 present） */
void platform_present_if_needed(void);

/* 执行所有到期的 rAF / setTimeout / setInterval 回调 */
void platform_run_timers(JSContext *ctx);
