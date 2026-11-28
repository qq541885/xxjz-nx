/* canvas.h -- Canvas 2D 光栅化实现（纯软件，无 GPU 依赖）
 *
 * 设计取舍：
 *   像素格式统一 ARGB8888，一个 canvas 就是一块 uint32 缓冲。
 *   全部用扫描线填充，不做抗锯齿（游戏是矢量色块风格，AA 收益低、
 *   开销却是数倍）。曲线按固定段数折线化，视觉上够用。
 *
 *   这样每次 fill 就是一次多边形光栅化，720p 下几千个三角形
 *   在 A57 上是微秒级，帧预算完全够。
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#define CANVAS_MAX_STACK   32
#define CANVAS_MAX_SUBPATH 256
#define CANVAS_MAX_STOPS   16

typedef struct { float r, g, b, a; } CVColor;

typedef struct {
  int   used;
  float pos;
  CVColor color;
} CVStop;

typedef struct {
  int      kind;        /* 0 = 纯色, 1 = 线性, 2 = 径向 */
  CVColor  color;       /* kind 0 */
  CVStop   stops[CANVAS_MAX_STOPS];
  int      nstops;
  /* 线性: (x0,y0)-(x1,y1)；径向: (x0,y0) r0, (x1,y1) r1 */
  float    x0, y0, x1, y1, r0, r1;
} CVStyle;

typedef struct { float x, y; } CVPoint;

typedef struct {
  CVPoint pts[CANVAS_MAX_SUBPATH];
  int     n;
  int     closed;
} CVSubPath;

typedef struct {
  CVSubPath sub[CANVAS_MAX_SUBPATH];
  int       nsub;
} CVPath;

typedef struct {
  float m[6];           /* a b c d e f */
  float clip_x0, clip_y0, clip_x1, clip_y1;
  CVStyle fill, stroke;
  float  global_alpha;
  float  line_width;
  int    line_cap, line_join;
  int    composite;     /* 0 source-over, 1 source-atop, 2 lighter, ... */
  float  shadow_blur;
  CVColor shadow_color;
  int    has_shadow;
} CVState;

typedef struct Canvas {
  int       w, h;
  uint32_t *px;          /* ARGB8888 */
  int       owns_px;

  CVState   st;
  CVState   stack[CANVAS_MAX_STACK];
  int       sp;

  CVPath    path;

  /* 变换后的当前点 */
  float     cur_x, cur_y;
  float     start_x, start_y;

  int       has_clip;
  int       clip_rect[4];

  /* 字体 */
  void     *font;        /* TTF_Font* */
  int       font_px;
  char      font_name[128];
  int       text_align;  /* 0 left 1 center 2 right */
  int       text_baseline;
} Canvas;

/* 生命周期 */
Canvas  *canvas_new(int w, int h);
void     canvas_free(Canvas *c);
void     canvas_resize(Canvas *c, int w, int h);
void     canvas_clear(Canvas *c);

/* 状态 */
void     canvas_save(Canvas *c);
void     canvas_restore(Canvas *c);

/* 变换 */
void     canvas_translate(Canvas *c, float x, float y);
void     canvas_scale(Canvas *c, float x, float y);
void     canvas_rotate(Canvas *c, float rad);
void     canvas_transform(Canvas *c, float a, float b, float cc, float d, float e, float f);
void     canvas_setTransform(Canvas *c, float a, float b, float cc, float d, float e, float f);
void     canvas_resetTransform(Canvas *c);

/* 路径 */
void     canvas_beginPath(Canvas *c);
void     canvas_closePath(Canvas *c);
void     canvas_moveTo(Canvas *c, float x, float y);
void     canvas_lineTo(Canvas *c, float x, float y);
void     canvas_quadraticCurveTo(Canvas *c, float cx, float cy, float x, float y);
void     canvas_bezierCurveTo(Canvas *c, float c1x, float c1y, float c2x, float c2y, float x, float y);
void     canvas_arc(Canvas *c, float x, float y, float r, float a0, float a1, int ccw);
void     canvas_ellipse(Canvas *c, float x, float y, float rx, float ry, float rot,
                        float a0, float a1, int ccw);
void     canvas_rect(Canvas *c, float x, float y, float w, float h);
void     canvas_arcTo(Canvas *c, float x1, float y1, float x2, float y2, float r);

/* 填充与描边 */
void     canvas_fill(Canvas *c);
void     canvas_stroke(Canvas *c);
void     canvas_fillRect(Canvas *c, float x, float y, float w, float h);
void     canvas_strokeRect(Canvas *c, float x, float y, float w, float h);
void     canvas_clearRect(Canvas *c, float x, float y, float w, float h);
void     canvas_clip(Canvas *c);

/* 样式 */
void     canvas_setFillColor(Canvas *c, CVColor col);
void     canvas_setStrokeColor(Canvas *c, CVColor col);
void     canvas_setFillGradient(Canvas *c, const CVStyle *g);
void     canvas_setStrokeGradient(Canvas *c, const CVStyle *g);

/* 图像 */
void     canvas_drawImage(Canvas *c, const Canvas *src, float dx, float dy);
void     canvas_drawImageScaled(Canvas *c, const Canvas *src,
                                float dx, float dy, float dw, float dh);
void     canvas_drawImageSub(Canvas *c, const Canvas *src,
                             float sx, float sy, float sw, float sh,
                             float dx, float dy, float dw, float dh);

/* 文本 */
int      canvas_setFont(Canvas *c, const char *spec);   /* "24px sans" */
float    canvas_measureText(Canvas *c, const char *utf8);
void     canvas_fillText(Canvas *c, const char *utf8, float x, float y);

/* 字体：main 把系统 SharedFont 内存交进来 */
void     canvas_set_font_memory(void *data, size_t len);

/* 输出 */
void     canvas_present(Canvas *c);      /* 推到 SDL 屏幕 */
const uint32_t *canvas_pixels(Canvas *c);
