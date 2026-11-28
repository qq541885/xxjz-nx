/* platform.c -- SDL 输出 + FakeDOM + Canvas2D 的 JS 绑定
 *
 * 不注册 JS class：Canvas 和渐变的 C 指针都以整数句柄存在 JS 对象的
 * __cv / __gi 属性上，读写走 JS_NewInt64 / JS_ToInt64。
 * 这样不依赖 JS_NewClassID 的版本差异，代码也短。
 *
 * FakeDOM 的取舍：
 *   game.js 里 getElementById 出现 287 次，目标全是 UI 面板（标题、设置、
 *   暂停、排行）。它们只被用来设 style / 挂 class / 设 innerHTML，不参与
 *   游戏渲染，所以返回吸收所有操作的桩对象即可；画布单独走
 *   createElement('canvas') 那条真路径。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <switch.h>
#include <SDL2/SDL.h>
#include "quickjs.h"

#include "canvas.h"
#include "platform.h"

/* ------------------------------------------------------------------ */
/* SDL 输出                                                            */
/* ------------------------------------------------------------------ */

SDL_Renderer *g_sdl_renderer = NULL;
SDL_Texture  *g_sdl_texture  = NULL;
int           g_sdl_tex_w = 0, g_sdl_tex_h = 0;
static SDL_Window *g_sdl_window = NULL;

static Canvas *g_main_canvas = NULL;
static int     g_frame_dirty = 0;

int platform_init_video(int w, int h) {
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0)
    return -1;

  g_sdl_window = SDL_CreateWindow("xxjz", SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED, w, h, SDL_WINDOW_SHOWN);
  if (!g_sdl_window) return -1;

  g_sdl_renderer = SDL_CreateRenderer(g_sdl_window, -1,
                                      SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
  if (!g_sdl_renderer)
    g_sdl_renderer = SDL_CreateRenderer(g_sdl_window, -1, SDL_RENDERER_SOFTWARE);
  if (!g_sdl_renderer) return -1;

  g_sdl_texture = SDL_CreateTexture(g_sdl_renderer, SDL_PIXELFORMAT_ARGB8888,
                                    SDL_TEXTUREACCESS_STREAMING, w, h);
  if (!g_sdl_texture) return -1;
  g_sdl_tex_w = w; g_sdl_tex_h = h;
  SDL_SetTextureBlendMode(g_sdl_texture, SDL_BLENDMODE_NONE);
  return 0;
}

void platform_shutdown_video(void) {
  if (g_sdl_texture)  { SDL_DestroyTexture(g_sdl_texture);  g_sdl_texture = NULL; }
  if (g_sdl_renderer) { SDL_DestroyRenderer(g_sdl_renderer); g_sdl_renderer = NULL; }
  if (g_sdl_window)   { SDL_DestroyWindow(g_sdl_window);   g_sdl_window = NULL; }
  SDL_Quit();
}

Canvas *platform_main_canvas(void) { return g_main_canvas; }

/* canvas.c 通过这个把像素推上屏 */
int canvas_present_hook(Canvas *c) {
  if (!c || !g_sdl_texture) return -1;

  if (c->w == g_sdl_tex_w && c->h == g_sdl_tex_h) {
    SDL_UpdateTexture(g_sdl_texture, NULL, c->px, c->w * 4);
  } else {
    /* 尺寸不一致（离屏画布被当成主画布推）：重建纹理 */
    SDL_DestroyTexture(g_sdl_texture);
    g_sdl_texture = SDL_CreateTexture(g_sdl_renderer, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_STREAMING, c->w, c->h);
    if (!g_sdl_texture) return -1;
    g_sdl_tex_w = c->w; g_sdl_tex_h = c->h;
    SDL_SetTextureBlendMode(g_sdl_texture, SDL_BLENDMODE_NONE);
    SDL_UpdateTexture(g_sdl_texture, NULL, c->px, c->w * 4);
  }
  SDL_RenderClear(g_sdl_renderer);
  SDL_RenderCopy(g_sdl_renderer, g_sdl_texture, NULL, NULL);
  SDL_RenderPresent(g_sdl_renderer);
  g_frame_dirty = 0;
  return 0;
}

void platform_present_if_needed(void) {
  if (g_main_canvas) canvas_present_hook(g_main_canvas);
}

/* ------------------------------------------------------------------ */
/* 句柄工具                                                            */
/* ------------------------------------------------------------------ */

static inline Canvas *h2cv(int64_t h) { return (Canvas *)(uintptr_t)h; }
static inline int64_t cv2h(Canvas *c) { return (int64_t)(uintptr_t)c; }

#define MAX_GRADIENTS 128
static CVStyle g_grads[MAX_GRADIENTS];
static int     g_ngrads = 0;

/* ------------------------------------------------------------------ */
/* 桩对象                                                              */
/* ------------------------------------------------------------------ */

static JSValue js_noop(JSContext *ctx, JSValueConst this_val,
                       int argc, JSValueConst *argv) {
  (void)ctx; (void)this_val; (void)argc; (void)argv;
  return JS_UNDEFINED;
}

static JSValue js_ret0(JSContext *ctx, JSValueConst this_val,
                       int argc, JSValueConst *argv) {
  (void)this_val; (void)argc; (void)argv;
  return JS_NewInt32(ctx, 0);
}

static JSValue js_retfalse(JSContext *ctx, JSValueConst this_val,
                           int argc, JSValueConst *argv) {
  (void)this_val; (void)argc; (void)argv;
  return JS_FALSE;
}

/* 颜色解析 */
static CVColor parse_color(const char *s) {
  CVColor c = { 0, 0, 0, 1 };
  if (!s || !*s) return c;

  if (s[0] == '#') {
    unsigned r = 0, g = 0, b = 0, a = 255;
    size_t n = strlen(s + 1);
    if (n >= 6) sscanf(s + 1, "%02x%02x%02x", &r, &g, &b);
    else if (n >= 3) {
      unsigned rr, gg, bb;
      sscanf(s + 1, "%1x%1x%1x", &rr, &gg, &bb);
      r = rr * 17; g = gg * 17; b = bb * 17;
    }
    if (n == 8) sscanf(s + 7, "%02x", &a);
    c.r = r / 255.0f; c.g = g / 255.0f; c.b = b / 255.0f; c.a = a / 255.0f;
    return c;
  }
  if (strncmp(s, "rgb", 3) == 0) {
    int r = 0, g = 0, b = 0; float a = 1.0f;
    const char *p = strchr(s, '(');
    if (p) {
      if (strstr(s, "rgba")) sscanf(p + 1, "%d,%d,%d,%f", &r, &g, &b, &a);
      else                   sscanf(p + 1, "%d,%d,%d", &r, &g, &b);
    }
    c.r = r / 255.0f; c.g = g / 255.0f; c.b = b / 255.0f; c.a = a;
    return c;
  }
  if (!strcmp(s, "white"))  { c.r = c.g = c.b = 1; return c; }
  if (!strcmp(s, "black"))  { c.r = c.g = c.b = 0; return c; }
  if (!strcmp(s, "red"))    { c.r = 1; return c; }
  if (!strcmp(s, "green"))  { c.g = 0.5f; return c; }
  if (!strcmp(s, "blue"))   { c.b = 1; return c; }
  if (!strcmp(s, "gray") || !strcmp(s, "grey")) { c.r = c.g = c.b = 0.5f; return c; }
  if (!strcmp(s, "transparent")) { c.a = 0; return c; }
  return c;   /* 未知颜色按黑处理，避免整块消失 */
}

/* ------------------------------------------------------------------ */
/* 上下文：从 this.__cv 拿 Canvas*                                     */
/* ------------------------------------------------------------------ */

static Canvas *this_canvas(JSContext *ctx, JSValueConst this_val) {
  JSValue v = JS_GetPropertyStr(ctx, this_val, "__cv");
  int64_t h = 0;
  if (JS_ToInt64(ctx, &h, v) != 0) h = 0;
  JS_FreeValue(ctx, v);
  return h ? h2cv(h) : NULL;
}

/* ------------------------------------------------------------------ */
/* 渐变                                                                */
/* ------------------------------------------------------------------ */

static JSValue m_addColorStop(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  JSValue gv = JS_GetPropertyStr(ctx, t, "__gi");
  int32_t gi = -1;
  JS_ToInt32(ctx, &gi, gv);
  JS_FreeValue(ctx, gv);
  if (gi < 0 || gi >= g_ngrads || argc < 2) return JS_UNDEFINED;

  CVStyle *g = &g_grads[gi];
  double pos = 0; JS_ToFloat64(ctx, &pos, argv[0]);
  const char *s = JS_ToCString(ctx, argv[1]);
  if (s && g->nstops < CANVAS_MAX_STOPS) {
    g->stops[g->nstops].pos = (float)pos;
    g->stops[g->nstops].color = parse_color(s);
    g->nstops++;
  }
  if (s) JS_FreeCString(ctx, s);
  return JS_UNDEFINED;
}

static JSValue make_gradient(JSContext *ctx, int kind, float x0, float y0,
                             float x1, float y1, float r0, float r1) {
  if (g_ngrads >= MAX_GRADIENTS) g_ngrads = 0;   /* 简单轮回，够用 */
  int gi = g_ngrads++;
  CVStyle *g = &g_grads[gi];
  memset(g, 0, sizeof(*g));
  g->kind = kind;
  g->x0 = x0; g->y0 = y0; g->x1 = x1; g->y1 = y1;
  g->r0 = r0; g->r1 = r1;

  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "__gi", JS_NewInt32(ctx, gi));
  JS_SetPropertyStr(ctx, o, "addColorStop",
                    JS_NewCFunction(ctx, m_addColorStop, "addColorStop", 2));
  return o;
}

static double argn(JSContext *ctx, JSValueConst *argv, int i) {
  double d = 0;
  JS_ToFloat64(ctx, &d, argv[i]);
  return d;
}

static JSValue m_createLinearGradient(JSContext *ctx, JSValueConst t,
                                      int argc, JSValueConst *argv) {
  (void)t;
  if (argc < 4) return JS_NULL;
  return make_gradient(ctx, 1, argn(ctx,argv,0), argn(ctx,argv,1),
                       argn(ctx,argv,2), argn(ctx,argv,3), 0, 0);
}
static JSValue m_createRadialGradient(JSContext *ctx, JSValueConst t,
                                      int argc, JSValueConst *argv) {
  (void)t;
  if (argc < 6) return JS_NULL;
  return make_gradient(ctx, 2, argn(ctx,argv,0), argn(ctx,argv,1),
                       argn(ctx,argv,3), argn(ctx,argv,4),
                       argn(ctx,argv,2), argn(ctx,argv,5));
}

/* 从任意值填入样式（纯色或渐变） */
static void apply_style(JSContext *ctx, Canvas *c, JSValueConst val, int is_fill) {
  JSValue gv = JS_GetPropertyStr(ctx, val, "__gi");
  int32_t gi = -1;
  if (JS_IsNumber(gv)) JS_ToInt32(ctx, &gi, gv);
  JS_FreeValue(ctx, gv);

  if (gi >= 0 && gi < g_ngrads) {
    if (is_fill) canvas_setFillGradient(c, &g_grads[gi]);
    else         canvas_setStrokeGradient(c, &g_grads[gi]);
    return;
  }
  const char *s = JS_ToCString(ctx, val);
  CVColor col = parse_color(s);
  if (is_fill) canvas_setFillColor(c, col);
  else         canvas_setStrokeColor(c, col);
  if (s) JS_FreeCString(ctx, s);
}

/* ------------------------------------------------------------------ */
/* 属性 setter                                                         */
/* ------------------------------------------------------------------ */

static JSValue set_fillStyle(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  if (c) apply_style(ctx, c, val, 1);
  return JS_UNDEFINED;
}
static JSValue set_strokeStyle(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  if (c) apply_style(ctx, c, val, 0);
  return JS_UNDEFINED;
}
static JSValue set_globalAlpha(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  if (c) c->st.global_alpha = (float)argn(ctx, &val, 0);
  return JS_UNDEFINED;
}
static JSValue set_lineWidth(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  if (c) c->st.line_width = (float)argn(ctx, &val, 0);
  return JS_UNDEFINED;
}
static JSValue set_font(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  const char *s = JS_ToCString(ctx, val);
  if (c && s) canvas_setFont(c, s);
  if (s) JS_FreeCString(ctx, s);
  return JS_UNDEFINED;
}
static JSValue set_textAlign(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  const char *s = JS_ToCString(ctx, val);
  if (c && s) {
    if (!strcmp(s, "center")) c->text_align = 1;
    else if (!strcmp(s, "right") || !strcmp(s, "end")) c->text_align = 2;
    else c->text_align = 0;
  }
  if (s) JS_FreeCString(ctx, s);
  return JS_UNDEFINED;
}
static JSValue set_composite(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  const char *s = JS_ToCString(ctx, val);
  if (c && s) {
    if      (!strcmp(s, "lighter"))         c->st.composite = 2;
    else if (!strcmp(s, "destination-out")) c->st.composite = 3;
    else if (!strcmp(s, "source-atop"))     c->st.composite = 4;
    else                                    c->st.composite = 0;
  }
  if (s) JS_FreeCString(ctx, s);
  return JS_UNDEFINED;
}
static JSValue set_shadowBlur(JSContext *ctx, JSValueConst t, JSValueConst val) {
  Canvas *c = this_canvas(ctx, t);
  if (c) c->st.shadow_blur = (float)argn(ctx, &val, 0);
  return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* 方法                                                                */
/* ------------------------------------------------------------------ */

static JSValue m_fillRect(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c = this_canvas(ctx, t);
  if (c && ac >= 4) canvas_fillRect(c, argn(ctx,av,0), argn(ctx,av,1), argn(ctx,av,2), argn(ctx,av,3));
  return JS_UNDEFINED;
}
static JSValue m_strokeRect(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c = this_canvas(ctx, t);
  if (c && ac >= 4) canvas_strokeRect(c, argn(ctx,av,0), argn(ctx,av,1), argn(ctx,av,2), argn(ctx,av,3));
  return JS_UNDEFINED;
}
static JSValue m_clearRect(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c = this_canvas(ctx, t);
  if (c && ac >= 4) canvas_clearRect(c, argn(ctx,av,0), argn(ctx,av,1), argn(ctx,av,2), argn(ctx,av,3));
  return JS_UNDEFINED;
}
static JSValue m_beginPath(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_beginPath(c); return JS_UNDEFINED; }
static JSValue m_closePath(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_closePath(c); return JS_UNDEFINED; }
static JSValue m_moveTo(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t); if(c&&ac>=2) canvas_moveTo(c,argn(ctx,av,0),argn(ctx,av,1)); return JS_UNDEFINED; }
static JSValue m_lineTo(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t); if(c&&ac>=2) canvas_lineTo(c,argn(ctx,av,0),argn(ctx,av,1)); return JS_UNDEFINED; }
static JSValue m_quadraticCurveTo(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t);
  if(c&&ac>=4) canvas_quadraticCurveTo(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),argn(ctx,av,3));
  return JS_UNDEFINED; }
static JSValue m_bezierCurveTo(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t);
  if(c&&ac>=6) canvas_bezierCurveTo(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),
                                    argn(ctx,av,3),argn(ctx,av,4),argn(ctx,av,5));
  return JS_UNDEFINED; }
static JSValue m_arc(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t);
  if(c&&ac>=5){ int ccw = ac>=6 ? JS_ToBool(ctx,av[5]) : 0;
    canvas_arc(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),argn(ctx,av,3),argn(ctx,av,4),ccw); }
  return JS_UNDEFINED; }
static JSValue m_ellipse(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t);
  if(c&&ac>=7){ int ccw = ac>=9 ? JS_ToBool(ctx,av[8]) : 0;
    canvas_ellipse(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),argn(ctx,av,3),
                   argn(ctx,av,4),argn(ctx,av,5),argn(ctx,av,6),ccw); }
  return JS_UNDEFINED; }
static JSValue m_rect(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t); if(c&&ac>=4) canvas_rect(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),argn(ctx,av,3)); return JS_UNDEFINED; }
static JSValue m_arcTo(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t);
  if(c&&ac>=5) canvas_arcTo(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),argn(ctx,av,3),argn(ctx,av,4));
  return JS_UNDEFINED; }
static JSValue m_fill(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_fill(c); return JS_UNDEFINED; }
static JSValue m_stroke(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_stroke(c); return JS_UNDEFINED; }
static JSValue m_clip(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_clip(c); return JS_UNDEFINED; }
static JSValue m_save(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_save(c); return JS_UNDEFINED; }
static JSValue m_restore(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_restore(c); return JS_UNDEFINED; }
static JSValue m_translate(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t); if(c&&ac>=2) canvas_translate(c,argn(ctx,av,0),argn(ctx,av,1)); return JS_UNDEFINED; }
static JSValue m_scale(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t); if(c&&ac>=2) canvas_scale(c,argn(ctx,av,0),argn(ctx,av,1)); return JS_UNDEFINED; }
static JSValue m_rotate(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t); if(c&&ac>=1) canvas_rotate(c,argn(ctx,av,0)); return JS_UNDEFINED; }
static JSValue m_transform(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t);
  if(c&&ac>=6) canvas_transform(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),
                                argn(ctx,av,3),argn(ctx,av,4),argn(ctx,av,5));
  return JS_UNDEFINED; }
static JSValue m_setTransform(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c=this_canvas(ctx,t);
  if(c&&ac>=6) canvas_setTransform(c,argn(ctx,av,0),argn(ctx,av,1),argn(ctx,av,2),
                                   argn(ctx,av,3),argn(ctx,av,4),argn(ctx,av,5));
  return JS_UNDEFINED; }
static JSValue m_resetTransform(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)ac;(void)av; Canvas *c=this_canvas(ctx,t); if(c) canvas_resetTransform(c); return JS_UNDEFINED; }

static JSValue m_fillText(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c = this_canvas(ctx, t);
  if (c && ac >= 3) {
    const char *s = JS_ToCString(ctx, av[0]);
    if (s) { canvas_fillText(c, s, argn(ctx,av,1), argn(ctx,av,2)); JS_FreeCString(ctx, s); }
  }
  return JS_UNDEFINED;
}
static JSValue m_strokeText(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  return m_fillText(ctx, t, ac, av);
}

static JSValue m_measureText(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *c = this_canvas(ctx, t);
  float w = 0;
  if (c && ac >= 1) {
    const char *s = JS_ToCString(ctx, av[0]);
    if (s) { w = canvas_measureText(c, s); JS_FreeCString(ctx, s); }
  }
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "width", JS_NewFloat64(ctx, w));
  return o;
}

static JSValue m_drawImage(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  Canvas *dst = this_canvas(ctx, t);
  if (!dst || ac < 1) return JS_UNDEFINED;

  JSValue cv = JS_GetPropertyStr(ctx, av[0], "__cv");
  int64_t h = 0;
  if (JS_ToInt64(ctx, &h, cv) != 0) h = 0;
  JS_FreeValue(ctx, cv);
  if (!h) return JS_UNDEFINED;
  Canvas *src = h2cv(h);

  if (ac >= 9)
    canvas_drawImageSub(dst, src, argn(ctx,av,1), argn(ctx,av,2), argn(ctx,av,3), argn(ctx,av,4),
                        argn(ctx,av,5), argn(ctx,av,6), argn(ctx,av,7), argn(ctx,av,8));
  else if (ac >= 5)
    canvas_drawImageScaled(dst, src, argn(ctx,av,1), argn(ctx,av,2), argn(ctx,av,3), argn(ctx,av,4));
  else if (ac >= 3)
    canvas_drawImage(dst, src, argn(ctx,av,1), argn(ctx,av,2));
  return JS_UNDEFINED;
}

/* 无副作用的占位方法 */
static JSValue m_getImageData(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t; (void)ac; (void)av;
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "width",  JS_NewInt32(ctx, 1));
  JS_SetPropertyStr(ctx, o, "height", JS_NewInt32(ctx, 1));
  JS_SetPropertyStr(ctx, o, "data",   JS_NewObject(ctx));
  return o;
}
static JSValue m_createImageData(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  return m_getImageData(ctx, t, ac, av);
}

/* ------------------------------------------------------------------ */
/* 上下文对象构造                                                      */
/* ------------------------------------------------------------------ */

static const JSCFunctionListEntry ctx_funcs[] = {
  JS_CFUNC_DEF("fillRect", 4, m_fillRect),
  JS_CFUNC_DEF("strokeRect", 4, m_strokeRect),
  JS_CFUNC_DEF("clearRect", 4, m_clearRect),
  JS_CFUNC_DEF("beginPath", 0, m_beginPath),
  JS_CFUNC_DEF("closePath", 0, m_closePath),
  JS_CFUNC_DEF("moveTo", 2, m_moveTo),
  JS_CFUNC_DEF("lineTo", 2, m_lineTo),
  JS_CFUNC_DEF("quadraticCurveTo", 4, m_quadraticCurveTo),
  JS_CFUNC_DEF("bezierCurveTo", 6, m_bezierCurveTo),
  JS_CFUNC_DEF("arc", 5, m_arc),
  JS_CFUNC_DEF("ellipse", 7, m_ellipse),
  JS_CFUNC_DEF("rect", 4, m_rect),
  JS_CFUNC_DEF("arcTo", 5, m_arcTo),
  JS_CFUNC_DEF("fill", 0, m_fill),
  JS_CFUNC_DEF("stroke", 0, m_stroke),
  JS_CFUNC_DEF("clip", 0, m_clip),
  JS_CFUNC_DEF("save", 0, m_save),
  JS_CFUNC_DEF("restore", 0, m_restore),
  JS_CFUNC_DEF("translate", 2, m_translate),
  JS_CFUNC_DEF("scale", 2, m_scale),
  JS_CFUNC_DEF("rotate", 1, m_rotate),
  JS_CFUNC_DEF("transform", 6, m_transform),
  JS_CFUNC_DEF("setTransform", 6, m_setTransform),
  JS_CFUNC_DEF("resetTransform", 0, m_resetTransform),
  JS_CFUNC_DEF("fillText", 3, m_fillText),
  JS_CFUNC_DEF("strokeText", 3, m_strokeText),
  JS_CFUNC_DEF("measureText", 1, m_measureText),
  JS_CFUNC_DEF("drawImage", 3, m_drawImage),
  JS_CFUNC_DEF("createLinearGradient", 4, m_createLinearGradient),
  JS_CFUNC_DEF("createRadialGradient", 6, m_createRadialGradient),
  JS_CFUNC_DEF("getImageData", 4, m_getImageData),
  JS_CFUNC_DEF("createImageData", 2, m_createImageData),
  JS_CFUNC_DEF("putImageData", 3, js_noop),
  JS_CFUNC_DEF("setLineDash", 1, js_noop),
  JS_CFUNC_DEF("getLineDash", 0, js_ret0),
  JS_CFUNC_DEF("isPointInPath", 2, js_retfalse),
  JS_CGETSET_DEF("fillStyle", NULL, set_fillStyle),
  JS_CGETSET_DEF("strokeStyle", NULL, set_strokeStyle),
  JS_CGETSET_DEF("globalAlpha", NULL, set_globalAlpha),
  JS_CGETSET_DEF("lineWidth", NULL, set_lineWidth),
  JS_CGETSET_DEF("font", NULL, set_font),
  JS_CGETSET_DEF("textAlign", NULL, set_textAlign),
  JS_CGETSET_DEF("globalCompositeOperation", NULL, set_composite),
  JS_CGETSET_DEF("shadowBlur", NULL, set_shadowBlur),
};

static JSValue make_ctx(JSContext *ctx, Canvas *cv) {
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyFunctionList(ctx, o, ctx_funcs,
                             sizeof(ctx_funcs)/sizeof(ctx_funcs[0]));
  JS_SetPropertyStr(ctx, o, "__cv", JS_NewInt64(ctx, cv2h(cv)));
  /* 可随意读写的数值属性 */
  JS_SetPropertyStr(ctx, o, "lineCap",        JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, o, "lineJoin",       JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, o, "textBaseline",   JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, o, "shadowOffsetX",  JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, o, "shadowOffsetY",  JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, o, "shadowColor",    JS_NewString(ctx, "#000"));
  JS_SetPropertyStr(ctx, o, "filter",         JS_NewString(ctx, "none"));
  JS_SetPropertyStr(ctx, o, "imageSmoothingEnabled", JS_TRUE);
  return o;
}

/* ------------------------------------------------------------------ */
/* DOM 元素                                                            */
/* ------------------------------------------------------------------ */

/* 给 canvas 元素挂上 getContext */
static JSValue m_getContext(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  if (ac < 1) return JS_NULL;
  const char *kind = JS_ToCString(ctx, av[0]);
  int is2d = kind && (!strcmp(kind, "2d"));
  if (kind) JS_FreeCString(ctx, kind);
  if (!is2d) return JS_NULL;

  /* 缓存到 __ctx */
  JSValue cached = JS_GetPropertyStr(ctx, t, "__ctx");
  if (!JS_IsUndefined(cached) && !JS_IsNull(cached)) return cached;
  JS_FreeValue(ctx, cached);

  JSValue cvv = JS_GetPropertyStr(ctx, t, "__cv");
  int64_t h = 0;
  if (JS_ToInt64(ctx, &h, cvv) != 0) h = 0;
  JS_FreeValue(ctx, cvv);
  if (!h) return JS_NULL;

  JSValue c = make_ctx(ctx, h2cv(h));
  JS_SetPropertyStr(ctx, t, "__ctx", JS_DupValue(ctx, c));
  return c;
}

static JSValue make_canvas_element(JSContext *ctx, int w, int h, int is_main) {
  Canvas *cv = canvas_new(w, h);
  if (!cv) return JS_NULL;
  if (is_main) g_main_canvas = cv;

  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "__cv",      JS_NewInt64(ctx, cv2h(cv)));
  JS_SetPropertyStr(ctx, o, "width",     JS_NewInt32(ctx, w));
  JS_SetPropertyStr(ctx, o, "height",    JS_NewInt32(ctx, h));
  JS_SetPropertyStr(ctx, o, "tagName",   JS_NewString(ctx, "CANVAS"));
  JS_SetPropertyStr(ctx, o, "getContext", JS_NewCFunction(ctx, m_getContext, "getContext", 1));

  /* 其余 DOM 接口挂桩，避免 canvas 被当普通元素操作时抛错 */
  const char *stub[] = { "appendChild","addEventListener","removeEventListener",
                         "setAttribute","getBoundingClientRect","style","classList",
                         "toDataURL","focus","blur" };
  for (unsigned i = 0; i < sizeof(stub)/sizeof(stub[0]); i++)
    JS_SetPropertyStr(ctx, o, stub[i], JS_NewCFunction(ctx, js_noop, stub[i], 0));

  return o;
}

static JSValue make_stub_element(JSContext *ctx, const char *tag, const char *id) {
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "id",      JS_NewString(ctx, id ? id : ""));
  JS_SetPropertyStr(ctx, o, "tagName", JS_NewString(ctx, tag ? tag : "DIV"));

  JSValue style = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, style, "setProperty",    JS_NewCFunction(ctx, js_noop, "setProperty", 2));
  JS_SetPropertyStr(ctx, style, "removeProperty", JS_NewCFunction(ctx, js_noop, "removeProperty", 1));
  JS_SetPropertyStr(ctx, style, "getPropertyValue", JS_NewCFunction(ctx, js_ret0, "getPropertyValue", 1));
  JS_SetPropertyStr(ctx, o, "style", style);

  JSValue cl = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, cl, "add",    JS_NewCFunction(ctx, js_noop, "add", 1));
  JS_SetPropertyStr(ctx, cl, "remove", JS_NewCFunction(ctx, js_noop, "remove", 1));
  JS_SetPropertyStr(ctx, cl, "toggle", JS_NewCFunction(ctx, js_noop, "toggle", 1));
  JS_SetPropertyStr(ctx, cl, "contains", JS_NewCFunction(ctx, js_retfalse, "contains", 1));
  JS_SetPropertyStr(ctx, o, "classList", cl);

  const char *methods[] = {
    "appendChild","removeChild","insertBefore","replaceChild",
    "addEventListener","removeEventListener","dispatchEvent",
    "setAttribute","removeAttribute","getAttribute","click","focus","blur",
    "querySelector","querySelectorAll","getBoundingClientRect","scrollIntoView",
    "play","pause","load","requestFullscreen","setSelectionRange","select"
  };
  for (unsigned i = 0; i < sizeof(methods)/sizeof(methods[0]); i++)
    JS_SetPropertyStr(ctx, o, methods[i], JS_NewCFunction(ctx, js_noop, methods[i], 0));

  JS_SetPropertyStr(ctx, o, "innerHTML",   JS_NewString(ctx, ""));
  JS_SetPropertyStr(ctx, o, "innerText",   JS_NewString(ctx, ""));
  JS_SetPropertyStr(ctx, o, "textContent", JS_NewString(ctx, ""));
  JS_SetPropertyStr(ctx, o, "className",   JS_NewString(ctx, ""));
  JS_SetPropertyStr(ctx, o, "value",       JS_NewString(ctx, ""));
  JS_SetPropertyStr(ctx, o, "src",         JS_NewString(ctx, ""));
  JS_SetPropertyStr(ctx, o, "textContent", JS_NewString(ctx, ""));
  JS_SetPropertyStr(ctx, o, "width",       JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, o, "height",      JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, o, "checked",     JS_FALSE);
  JS_SetPropertyStr(ctx, o, "disabled",    JS_FALSE);
  return o;
}

/* ------------------------------------------------------------------ */
/* document / window                                                   */
/* ------------------------------------------------------------------ */

static JSValue js_createElement(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 1) return make_stub_element(ctx, "div", "");
  const char *tag = JS_ToCString(ctx, av[0]);
  JSValue r;
  if (tag && !strcasecmp(tag, "canvas"))
    r = make_canvas_element(ctx, 300, 150, 0);   /* HTML 默认画布尺寸 */
  else
    r = make_stub_element(ctx, tag ? tag : "div", "");
  if (tag) JS_FreeCString(ctx, tag);
  return r;
}

static JSValue js_getElementById(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 1) return JS_NULL;
  const char *id = JS_ToCString(ctx, av[0]);
  if (!id) return JS_NULL;

  /* 只有 #cv 是真画布，其余一律桩 */
  JSValue r;
  if (!strcmp(id, "cv")) {
    if (g_main_canvas) {
      /* 已经建过就把同一个对象返回（缓存在全局 __cvObj） */
      JSValue g = JS_GetGlobalObject(ctx);
      JSValue cached = JS_GetPropertyStr(ctx, g, "__cvObj");
      if (!JS_IsUndefined(cached) && !JS_IsNull(cached)) {
        JS_FreeValue(ctx, g);
        JS_FreeCString(ctx, id);
        return cached;
      }
      JS_FreeValue(ctx, cached);
      JS_FreeValue(ctx, g);
      r = JS_NULL;
    } else {
      int w = g_sdl_tex_w > 0 ? g_sdl_tex_w : 1280;
      int h = g_sdl_tex_h > 0 ? g_sdl_tex_h : 720;
      r = make_canvas_element(ctx, w, h, 1);
      JSValue g = JS_GetGlobalObject(ctx);
      JS_SetPropertyStr(ctx, g, "__cvObj", JS_DupValue(ctx, r));
      JS_FreeValue(ctx, g);
    }
  } else {
    r = make_stub_element(ctx, "div", id);
  }
  JS_FreeCString(ctx, id);
  return r;
}

/* ------------------------------------------------------------------ */
/* 定时器与动画帧                                                      */
/* ------------------------------------------------------------------ */

/* rAF / setTimeout 都登记到队列，由主循环统一驱动 */
#define MAX_TIMERS 256
typedef struct {
  int      used;
  int      is_raf;
  int      is_interval;
  double   due_ms;
  double   interval_ms;
  JSValue  fn;
} Timer;
static Timer g_timers[MAX_TIMERS];
static int   g_ntimers = 0;

static double now_ms(void) {
  return (double)SDL_GetTicks();
}

static JSValue js_raf(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 1) return JS_NewInt32(ctx, -1);
  for (int i = 0; i < MAX_TIMERS; i++) {
    if (!g_timers[i].used) {
      g_timers[i].used = 1;
      g_timers[i].is_raf = 1;
      g_timers[i].is_interval = 0;
      g_timers[i].due_ms = now_ms();
      g_timers[i].interval_ms = 0;
      g_timers[i].fn = JS_DupValue(ctx, av[0]);
      if (i >= g_ntimers) g_ntimers = i + 1;
      return JS_NewInt32(ctx, i);
    }
  }
  return JS_NewInt32(ctx, -1);
}

static JSValue js_setTimeout(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 1) return JS_NewInt32(ctx, -1);
  double delay = 0;
  if (ac >= 2) JS_ToFloat64(ctx, &delay, av[1]);
  for (int i = 0; i < MAX_TIMERS; i++) {
    if (!g_timers[i].used) {
      g_timers[i].used = 1;
      g_timers[i].is_raf = 0;
      g_timers[i].is_interval = 0;
      g_timers[i].due_ms = now_ms() + delay;
      g_timers[i].interval_ms = 0;
      g_timers[i].fn = JS_DupValue(ctx, av[0]);
      if (i >= g_ntimers) g_ntimers = i + 1;
      return JS_NewInt32(ctx, i);
    }
  }
  return JS_NewInt32(ctx, -1);
}

static JSValue js_setInterval(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 1) return JS_NewInt32(ctx, -1);
  double delay = 16;
  if (ac >= 2) JS_ToFloat64(ctx, &delay, av[1]);
  if (delay < 1) delay = 1;
  for (int i = 0; i < MAX_TIMERS; i++) {
    if (!g_timers[i].used) {
      g_timers[i].used = 1;
      g_timers[i].is_raf = 0;
      g_timers[i].is_interval = 1;
      g_timers[i].due_ms = now_ms() + delay;
      g_timers[i].interval_ms = delay;
      g_timers[i].fn = JS_DupValue(ctx, av[0]);
      if (i >= g_ntimers) g_ntimers = i + 1;
      return JS_NewInt32(ctx, i);
    }
  }
  return JS_NewInt32(ctx, -1);
}

static JSValue js_clearTimer(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 1) return JS_UNDEFINED;
  int32_t id = -1;
  JS_ToInt32(ctx, &id, av[0]);
  if (id >= 0 && id < MAX_TIMERS && g_timers[id].used) {
    JS_FreeValue(ctx, g_timers[id].fn);
    g_timers[id].used = 0;
  }
  return JS_UNDEFINED;
}

/* 主循环每次调用：执行所有到期的定时器 */
void platform_run_timers(JSContext *ctx) {
  double t = now_ms();
  for (int i = 0; i < g_ntimers; i++) {
    if (!g_timers[i].used) continue;
    if (g_timers[i].due_ms > t) continue;

    JSValue fn = g_timers[i].fn;
    if (g_timers[i].is_interval) {
      g_timers[i].due_ms = t + g_timers[i].interval_ms;
    } else {
      g_timers[i].used = 0;
    }

    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r)) {
      JSValue e = JS_GetException(ctx);
      const char *s = JS_ToCString(ctx, e);
      printf("[JS timer] %s\n", s ? s : "?");
      if (s) JS_FreeCString(ctx, s);
      JS_FreeValue(ctx, e);
      consoleUpdate(NULL);
    }
    JS_FreeValue(ctx, r);

    if (!g_timers[i].is_interval) JS_FreeValue(ctx, fn);
  }
}

/* ------------------------------------------------------------------ */
/* localStorage                                                        */
/* ------------------------------------------------------------------ */

static JSValue m_storage_get(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 1) return JS_NULL;
  const char *k = JS_ToCString(ctx, av[0]);
  char path[256];
  snprintf(path, sizeof(path), "sdmc:/switch/xxjz/storage/%s.bin", k ? k : "noname");
  if (k) JS_FreeCString(ctx, k);

  FILE *f = fopen(path, "rb");
  if (!f) return JS_NULL;
  char buf[4096];
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  buf[n] = 0;
  return JS_NewString(ctx, buf);
}
static JSValue m_storage_set(JSContext *ctx, JSValueConst t, int ac, JSValueConst *av) {
  (void)t;
  if (ac < 2) return JS_UNDEFINED;
  const char *k = JS_ToCString(ctx, av[0]);
  const char *v = JS_ToCString(ctx, av[1]);
  if (k && v) {
    char path[256];
    snprintf(path, sizeof(path), "sdmc:/switch/xxjz/storage/%s.bin", k);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(v, 1, strlen(v), f); fclose(f); }
  }
  if (k) JS_FreeCString(ctx, k);
  if (v) JS_FreeCString(ctx, v);
  return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* 注册                                                                */
/* ------------------------------------------------------------------ */

void platform_register(JSContext *ctx) {
  JSValue g = JS_GetGlobalObject(ctx);

  /* document */
  JSValue doc = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, doc, "getElementById",
                    JS_NewCFunction(ctx, js_getElementById, "getElementById", 1));
  JS_SetPropertyStr(ctx, doc, "createElement",
                    JS_NewCFunction(ctx, js_createElement, "createElement", 1));
  JS_SetPropertyStr(ctx, doc, "querySelector",    JS_NewCFunction(ctx, js_noop, "querySelector", 1));
  JS_SetPropertyStr(ctx, doc, "querySelectorAll", JS_NewCFunction(ctx, js_noop, "querySelectorAll", 1));
  JS_SetPropertyStr(ctx, doc, "addEventListener", JS_NewCFunction(ctx, js_noop, "addEventListener", 2));
  JS_SetPropertyStr(ctx, doc, "body",             make_stub_element(ctx, "body", "body"));
  JS_SetPropertyStr(ctx, doc, "documentElement",  make_stub_element(ctx, "html", "html"));
  JS_SetPropertyStr(ctx, doc, "hidden",           JS_FALSE);
  JS_SetPropertyStr(ctx, doc, "title",            JS_NewString(ctx, "xxjz"));
  JS_SetPropertyStr(ctx, g, "document", doc);

  /* window 级 */
  JS_SetPropertyStr(ctx, g, "addEventListener",    JS_NewCFunction(ctx, js_noop, "addEventListener", 2));
  JS_SetPropertyStr(ctx, g, "removeEventListener", JS_NewCFunction(ctx, js_noop, "removeEventListener", 2));
  JS_SetPropertyStr(ctx, g, "requestAnimationFrame", JS_NewCFunction(ctx, js_raf, "requestAnimationFrame", 1));
  JS_SetPropertyStr(ctx, g, "cancelAnimationFrame",  JS_NewCFunction(ctx, js_clearTimer, "cancelAnimationFrame", 1));
  JS_SetPropertyStr(ctx, g, "setTimeout",          JS_NewCFunction(ctx, js_setTimeout, "setTimeout", 2));
  JS_SetPropertyStr(ctx, g, "setInterval",         JS_NewCFunction(ctx, js_setInterval, "setInterval", 2));
  JS_SetPropertyStr(ctx, g, "clearTimeout",        JS_NewCFunction(ctx, js_clearTimer, "clearTimeout", 1));
  JS_SetPropertyStr(ctx, g, "clearInterval",       JS_NewCFunction(ctx, js_clearTimer, "clearInterval", 1));
  JS_SetPropertyStr(ctx, g, "innerWidth",          JS_NewInt32(ctx, g_sdl_tex_w > 0 ? g_sdl_tex_w : 1280));
  JS_SetPropertyStr(ctx, g, "innerHeight",         JS_NewInt32(ctx, g_sdl_tex_h > 0 ? g_sdl_tex_h : 720));
  JS_SetPropertyStr(ctx, g, "devicePixelRatio",    JS_NewInt32(ctx, 1));

  /* localStorage */
  JSValue ls = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, ls, "getItem",    JS_NewCFunction(ctx, m_storage_get, "getItem", 1));
  JS_SetPropertyStr(ctx, ls, "setItem",    JS_NewCFunction(ctx, m_storage_set, "setItem", 2));
  JS_SetPropertyStr(ctx, ls, "removeItem", JS_NewCFunction(ctx, js_noop, "removeItem", 1));
  JS_SetPropertyStr(ctx, ls, "clear",      JS_NewCFunction(ctx, js_noop, "clear", 0));
  JS_SetPropertyStr(ctx, g, "localStorage", ls);
  JS_SetPropertyStr(ctx, g, "sessionStorage", JS_DupValue(ctx, ls));

  /* Audio 桩：返回可调用的空对象 */
  JSValue audio_ctor = JS_NewCFunction(ctx, js_noop, "Audio", 1);
  JS_SetPropertyStr(ctx, g, "Audio", audio_ctor);

  /* Image：game.js 只 new 4 次，返回桩即可 */
  JS_SetPropertyStr(ctx, g, "Image", JS_NewCFunction(ctx, js_noop, "Image", 0));

  /* BiliJsBridge：登录桥，先给个空壳，阶段 4 再填实现 */
  JSValue bridge = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, bridge, "postMessage", JS_NewCFunction(ctx, js_noop, "postMessage", 1));
  JS_SetPropertyStr(ctx, bridge, "callbacks",   JS_NewArray(ctx));
  JS_SetPropertyStr(ctx, g, "BiliJsBridge", bridge);

  /* window 别名 */
  JS_SetPropertyStr(ctx, g, "window", JS_DupValue(ctx, g));

  JS_FreeValue(ctx, g);
}
