/* canvas.c -- Canvas 2D 软件光栅化
 *
 * 全部在 CPU 上完成，最后一次性推给 SDL 纹理。
 * 720p 一帧的填充量在 A57 上远低于 16ms，不需要任何 GPU 特化。
 */

#include "canvas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <switch.h>
#include <SDL2/SDL.h>
#include <ft2build.h>
#include FT_FREETYPE_H

/* ------------------------------------------------------------------ */
/* 共享资源：FreeType 库 + 字体内存（由 main 提供）                     */
/* ------------------------------------------------------------------ */

static FT_Library g_ft;
static int        g_ft_ready = 0;

static void *g_font_mem = NULL;
static size_t g_font_len = 0;

/* main.c 在启动时把系统字体（SharedFont）交进来，避免把字体塞进 nro */
void canvas_set_font_memory(void *data, size_t len) {
  g_font_mem = data;
  g_font_len = len;
}

static int ft_init(void) {
  if (g_ft_ready) return 0;
  if (FT_Init_FreeType(&g_ft) != 0) return -1;
  g_ft_ready = 1;
  return 0;
}

extern SDL_Renderer *g_sdl_renderer;
extern SDL_Texture  *g_sdl_texture;
extern int           g_sdl_tex_w, g_sdl_tex_h;
int canvas_present_hook(Canvas *c);

/* ------------------------------------------------------------------ */
/* 颜色与混合                                                          */
/* ------------------------------------------------------------------ */

static inline uint32_t pack_argb(CVColor c, float a) {
  if (a < 0) a = 0;
  if (a > 1) a = 1;
  uint32_t A = (uint32_t)(c.a * a * 255.0f + 0.5f);
  uint32_t R = (uint32_t)(c.r * 255.0f + 0.5f);
  uint32_t G = (uint32_t)(c.g * 255.0f + 0.5f);
  uint32_t B = (uint32_t)(c.b * 255.0f + 0.5f);
  if (A > 255) A = 255;
  if (R > 255) R = 255;
  if (G > 255) G = 255;
  if (B > 255) B = 255;
  return (A << 24) | (R << 16) | (G << 8) | B;
}

/* source-over，src 已乘 alpha */
static inline uint32_t blend_so(uint32_t dst, uint32_t src) {
  uint32_t sa = src >> 24;
  if (sa == 255) return src;
  if (sa == 0)   return dst;
  uint32_t da = dst >> 24;
  uint32_t ia = 255 - sa;

  uint32_t sr = (src >> 16) & 0xFF, sg = (src >> 8) & 0xFF, sb = src & 0xFF;
  uint32_t dr = (dst >> 16) & 0xFF, dg = (dst >> 8) & 0xFF, db = dst & 0xFF;

  uint32_t r = (sr * sa + dr * ia) / 255;
  uint32_t g = (sg * sa + dg * ia) / 255;
  uint32_t b = (sb * sa + db * ia) / 255;
  uint32_t a = sa + da * ia / 255;
  if (a > 255) a = 255;
  return (a << 24) | (r << 16) | (g << 8) | b;
}

static inline uint32_t blend_mode(int mode, uint32_t dst, uint32_t src) {
  switch (mode) {
    case 2: {  /* lighter: 相加 */
      uint32_t a = (src >> 24) + (dst >> 24); if (a > 255) a = 255;
      uint32_t r = ((src >> 16) & 0xFF) + ((dst >> 16) & 0xFF); if (r > 255) r = 255;
      uint32_t g = ((src >> 8) & 0xFF) + ((dst >> 8) & 0xFF);   if (g > 255) g = 255;
      uint32_t b = (src & 0xFF) + (dst & 0xFF);                 if (b > 255) b = 255;
      return (a << 24) | (r << 16) | (g << 8) | b;
    }
    case 3: {  /* destination-out */
      uint32_t sa = src >> 24;
      uint32_t ia = 255 - sa;
      uint32_t da = (dst >> 24) * ia / 255;
      uint32_t r = ((dst >> 16) & 0xFF) * ia / 255;
      uint32_t g = ((dst >> 8) & 0xFF) * ia / 255;
      uint32_t b = (dst & 0xFF) * ia / 255;
      return (da << 24) | (r << 16) | (g << 8) | b;
    }
    case 4: {  /* source-atop */
      uint32_t da = dst >> 24;
      uint32_t sa = (src >> 24) * da / 255;
      uint32_t ia = 255 - sa;
      uint32_t r = (((src >> 16) & 0xFF) * sa + ((dst >> 16) & 0xFF) * ia) / 255;
      uint32_t g = (((src >> 8) & 0xFF) * sa + ((dst >> 8) & 0xFF) * ia) / 255;
      uint32_t b = ((src & 0xFF) * sa + (dst & 0xFF) * ia) / 255;
      uint32_t a = sa + da * ia / 255;
      return (a << 24) | (r << 16) | (g << 8) | b;
    }
    default:
      return blend_so(dst, src);
  }
}

/* ------------------------------------------------------------------ */
/* 变换                                                                */
/* ------------------------------------------------------------------ */

static inline void xform(const float *m, float x, float y, float *ox, float *oy) {
  *ox = m[0] * x + m[2] * y + m[4];
  *oy = m[1] * x + m[3] * y + m[5];
}

static void state_init(CVState *s) {
  memset(s, 0, sizeof(*s));
  s->m[0] = 1; s->m[1] = 0; s->m[2] = 0; s->m[3] = 1; s->m[4] = 0; s->m[5] = 0;
  s->clip_x0 = 0; s->clip_y0 = 0; s->clip_x1 = 1e9f; s->clip_y1 = 1e9f;
  s->global_alpha = 1.0f;
  s->line_width = 1.0f;
  s->fill.kind = 0;   s->fill.color = (CVColor){1, 1, 1, 1};
  s->stroke.kind = 0; s->stroke.color = (CVColor){0, 0, 0, 1};
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

Canvas *canvas_new(int w, int h) {
  if (w <= 0 || h <= 0) return NULL;
  Canvas *c = (Canvas *)calloc(1, sizeof(Canvas));
  if (!c) return NULL;
  c->w = w; c->h = h;
  c->px = (uint32_t *)calloc((size_t)w * (size_t)h, 4);
  if (!c->px) { free(c); return NULL; }
  c->owns_px = 1;
  state_init(&c->st);
  c->text_align = 0;
  return c;
}

void canvas_free(Canvas *c) {
  if (!c) return;
  if (c->font) { FT_Done_Face((FT_Face)c->font); c->font = NULL; }
  if (c->owns_px) free(c->px);
  free(c);
}

void canvas_resize(Canvas *c, int w, int h) {
  if (!c || w <= 0 || h <= 0 || (w == c->w && h == c->h)) return;
  uint32_t *np = (uint32_t *)calloc((size_t)w * (size_t)h, 4);
  if (!np) return;
  if (c->owns_px) free(c->px);
  c->px = np; c->w = w; c->h = h; c->owns_px = 1;
}

void canvas_clear(Canvas *c) {
  if (!c) return;
  memset(c->px, 0, (size_t)c->w * (size_t)c->h * 4);
}

void canvas_save(Canvas *c) {
  if (!c || c->sp >= CANVAS_MAX_STACK) return;
  c->stack[c->sp++] = c->st;
}

void canvas_restore(Canvas *c) {
  if (!c || c->sp <= 0) return;
  c->st = c->stack[--c->sp];
}

/* ------------------------------------------------------------------ */
/* 变换                                                                */
/* ------------------------------------------------------------------ */

void canvas_translate(Canvas *c, float x, float y) {
  if (!c) return;
  c->st.m[4] += c->st.m[0] * x + c->st.m[2] * y;
  c->st.m[5] += c->st.m[1] * x + c->st.m[3] * y;
}

void canvas_scale(Canvas *c, float x, float y) {
  if (!c) return;
  c->st.m[0] *= x; c->st.m[1] *= x;
  c->st.m[2] *= y; c->st.m[3] *= y;
}

void canvas_rotate(Canvas *c, float rad) {
  if (!c) return;
  float cs = cosf(rad), sn = sinf(rad);
  float a = c->st.m[0], b = c->st.m[1], cc = c->st.m[2], d = c->st.m[3];
  c->st.m[0] = a * cs + cc * sn;
  c->st.m[1] = b * cs + d * sn;
  c->st.m[2] = cc * cs - a * sn;
  c->st.m[3] = d * cs - b * sn;
}

void canvas_transform(Canvas *c, float a, float b, float cc, float d, float e, float f) {
  if (!c) return;
  float m0 = c->st.m[0], m1 = c->st.m[1], m2 = c->st.m[2], m3 = c->st.m[3];
  c->st.m[0] = m0 * a + m2 * b;
  c->st.m[1] = m1 * a + m3 * b;
  c->st.m[2] = m0 * cc + m2 * d;
  c->st.m[3] = m1 * cc + m3 * d;
  c->st.m[4] += m0 * e + m2 * f;
  c->st.m[5] += m1 * e + m3 * f;
}

void canvas_setTransform(Canvas *c, float a, float b, float cc, float d, float e, float f) {
  if (!c) return;
  c->st.m[0] = a; c->st.m[1] = b; c->st.m[2] = cc;
  c->st.m[3] = d; c->st.m[4] = e; c->st.m[5] = f;
}

void canvas_resetTransform(Canvas *c) {
  canvas_setTransform(c, 1, 0, 0, 1, 0, 0);
}

/* ------------------------------------------------------------------ */
/* 路径                                                                */
/* ------------------------------------------------------------------ */

static CVSubPath *cur_sub(Canvas *c) {
  if (c->path.nsub == 0) {
    c->path.nsub = 1;
    c->path.sub[0].n = 0;
    c->path.sub[0].closed = 0;
  }
  return &c->path.sub[c->path.nsub - 1];
}

/* 把逻辑坐标压入当前子路径 */
static void push_pt(Canvas *c, float lx, float ly) {
  CVSubPath *sp = cur_sub(c);
  if (sp->n >= CANVAS_MAX_SUBPATH) return;
  float dx, dy;
  xform(c->st.m, lx, ly, &dx, &dy);
  sp->pts[sp->n].x = dx;
  sp->pts[sp->n].y = dy;
  sp->n++;
}

void canvas_beginPath(Canvas *c) {
  if (!c) return;
  c->path.nsub = 0;
  c->cur_x = c->cur_y = 0;
  c->start_x = c->start_y = 0;
}

void canvas_closePath(Canvas *c) {
  if (!c || c->path.nsub == 0) return;
  CVSubPath *sp = &c->path.sub[c->path.nsub - 1];
  sp->closed = 1;
  c->cur_x = c->start_x;
  c->cur_y = c->start_y;
}

void canvas_moveTo(Canvas *c, float x, float y) {
  if (!c) return;
  CVSubPath *sp = cur_sub(c);
  if (sp->n > 0) {
    if (c->path.nsub >= CANVAS_MAX_SUBPATH) return;
    c->path.nsub++;
    sp = &c->path.sub[c->path.nsub - 1];
    sp->n = 0; sp->closed = 0;
  }
  push_pt(c, x, y);
  c->cur_x = c->start_x = x;
  c->cur_y = c->start_y = y;
}

void canvas_lineTo(Canvas *c, float x, float y) {
  if (!c) return;
  if (c->path.nsub == 0) { canvas_moveTo(c, x, y); return; }
  push_pt(c, x, y);
  c->cur_x = x; c->cur_y = y;
}

void canvas_quadraticCurveTo(Canvas *c, float cx, float cy, float x, float y) {
  const int N = 12;
  float x0 = c->cur_x, y0 = c->cur_y;
  for (int i = 1; i <= N; i++) {
    float t = (float)i / N, u = 1 - t;
    float px = u * u * x0 + 2 * u * t * cx + t * t * x;
    float py = u * u * y0 + 2 * u * t * cy + t * t * y;
    if (i == N) canvas_lineTo(c, x, y);
    else        canvas_lineTo(c, px, py);
  }
}

void canvas_bezierCurveTo(Canvas *c, float c1x, float c1y, float c2x, float c2y,
                          float x, float y) {
  const int N = 16;
  float x0 = c->cur_x, y0 = c->cur_y;
  for (int i = 1; i <= N; i++) {
    float t = (float)i / N, u = 1 - t;
    float px = u*u*u*x0 + 3*u*u*t*c1x + 3*u*t*t*c2x + t*t*t*x;
    float py = u*u*u*y0 + 3*u*u*t*c1y + 3*u*t*t*c2y + t*t*t*y;
    if (i == N) canvas_lineTo(c, x, y);
    else        canvas_lineTo(c, px, py);
  }
}

void canvas_arc(Canvas *c, float x, float y, float r, float a0, float a1, int ccw) {
  canvas_ellipse(c, x, y, r, r, 0, a0, a1, ccw);
}

void canvas_ellipse(Canvas *c, float x, float y, float rx, float ry, float rot,
                    float a0, float a1, int ccw) {
  float span = a1 - a0;
  if (ccw && span > 0) span -= 2 * (float)M_PI;
  if (!ccw && span < 0) span += 2 * (float)M_PI;
  if (fabsf(span) < 1e-6f) span = 2 * (float)M_PI;

  const int N = 40;
  float cs = cosf(rot), sn = sinf(rot);
  for (int i = 0; i <= N; i++) {
    float a = a0 + span * (float)i / N;
    float px = rx * cosf(a), py = ry * sinf(a);
    float gx = x + px * cs - py * sn;
    float gy = y + px * sn + py * cs;
    if (i == 0 && c->path.nsub == 0) canvas_moveTo(c, gx, gy);
    else                              canvas_lineTo(c, gx, gy);
  }
}

void canvas_rect(Canvas *c, float x, float y, float w, float h) {
  canvas_moveTo(c, x, y);
  canvas_lineTo(c, x + w, y);
  canvas_lineTo(c, x + w, y + h);
  canvas_lineTo(c, x, y + h);
  canvas_closePath(c);
}

void canvas_arcTo(Canvas *c, float x1, float y1, float x2, float y2, float r) {
  (void)r;
  canvas_lineTo(c, x1, y1);
  canvas_lineTo(c, x2, y2);
}

/* ------------------------------------------------------------------ */
/* 扫描线多边形填充                                                     */
/* ------------------------------------------------------------------ */

#define MAX_EDGES 4096

typedef struct { float x0, y0, x1, y1; } Edge;

static Edge g_edges[MAX_EDGES];
static int  g_nedges;

static void collect_edges(Canvas *c) {
  g_nedges = 0;
  for (int s = 0; s < c->path.nsub; s++) {
    CVSubPath *sp = &c->path.sub[s];
    int n = sp->n;
    if (n < 2) continue;
    int lim = sp->closed ? n : n - 1;
    for (int i = 0; i < lim && g_nedges < MAX_EDGES; i++) {
      int j = (i + 1) % n;
      float y0 = sp->pts[i].y, y1 = sp->pts[j].y;
      if (y0 == y1) continue;             /* 水平边不参与交点 */
      g_edges[g_nedges].x0 = sp->pts[i].x;
      g_edges[g_nedges].y0 = y0;
      g_edges[g_nedges].x1 = sp->pts[j].x;
      g_edges[g_nedges].y1 = y1;
      g_nedges++;
    }
  }
}

/* 在扫描线 y 上求某条边的 x */
static inline float edge_x(const Edge *e, float y) {
  float t = (y - e->y0) / (e->y1 - e->y0);
  return e->x0 + (e->x1 - e->x0) * t;
}

/* 按 y 采样填充样式 */
static uint32_t style_color_at(const CVStyle *st, float x, float y, float ga) {
  if (st->kind == 0) return pack_argb(st->color, ga);

  float t = 0;
  if (st->kind == 1) {
    float dx = st->x1 - st->x0, dy = st->y1 - st->y0;
    float len2 = dx * dx + dy * dy;
    t = (len2 > 1e-9f) ? (((x - st->x0) * dx + (y - st->y0) * dy) / len2) : 0;
  } else {
    float dx = x - st->x0, dy = y - st->y0;
    float d = sqrtf(dx * dx + dy * dy);
    float r = st->r1 - st->r0;
    t = (fabsf(r) > 1e-6f) ? ((d - st->r0) / r) : 0;
  }
  if (t < 0) t = 0;
  if (t > 1) t = 1;

  /* 在 stops 里插值 */
  if (st->nstops == 0) return 0;
  if (st->nstops == 1) return pack_argb(st->stops[0].color, ga);

  int i = 0;
  while (i < st->nstops - 2 && st->stops[i + 1].pos < t) i++;
  float p0 = st->stops[i].pos, p1 = st->stops[i + 1].pos;
  float f = (p1 - p0 > 1e-6f) ? ((t - p0) / (p1 - p0)) : 0;
  CVColor a = st->stops[i].color, b = st->stops[i + 1].color;
  CVColor m = {
    a.r + (b.r - a.r) * f,
    a.g + (b.g - a.g) * f,
    a.b + (b.b - a.b) * f,
    a.a + (b.a - a.a) * f
  };
  return pack_argb(m, ga);
}

static void fill_spans(Canvas *c, const CVStyle *style) {
  if (g_nedges == 0) return;

  float miny = 1e9f, maxy = -1e9f;
  for (int i = 0; i < g_nedges; i++) {
    if (g_edges[i].y0 < miny) miny = g_edges[i].y0;
    if (g_edges[i].y1 < miny) miny = g_edges[i].y1;
    if (g_edges[i].y0 > maxy) maxy = g_edges[i].y0;
    if (g_edges[i].y1 > maxy) maxy = g_edges[i].y1;
  }
  int y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
  if (y0 < 0) y0 = 0;
  if (y1 > c->h - 1) y1 = c->h - 1;

  const int cx0 = c->has_clip ? c->clip_rect[0] : 0;
  const int cy0 = c->has_clip ? c->clip_rect[1] : 0;
  const int cx1 = c->has_clip ? c->clip_rect[2] : c->w - 1;
  const int cy1 = c->has_clip ? c->clip_rect[3] : c->h - 1;

  for (int y = y0; y <= y1; y++) {
    if (y < cy0 || y > cy1) continue;
    float sy = (float)y + 0.5f;

    /* 收集交点 */
    float xs[1024];
    int   nx = 0;
    for (int i = 0; i < g_nedges && nx < 1024; i++) {
      float ay = g_edges[i].y0, by = g_edges[i].y1;
      if ((sy >= ay && sy < by) || (sy >= by && sy < ay))
        xs[nx++] = edge_x(&g_edges[i], sy);
    }
    if (nx < 2) continue;

    /* 插入排序（nx 通常很小） */
    for (int i = 1; i < nx; i++) {
      float v = xs[i];
      int j = i - 1;
      while (j >= 0 && xs[j] > v) { xs[j + 1] = xs[j]; j--; }
      xs[j + 1] = v;
    }

    uint32_t *row = c->px + (size_t)y * (size_t)c->w;
    for (int i = 0; i + 1 < nx; i += 2) {
      int xa = (int)floorf(xs[i] + 0.5f);
      int xb = (int)floorf(xs[i + 1] - 0.5f);
      if (xb < xa) continue;
      if (xa < cx0) xa = cx0;
      if (xb > cx1) xb = cx1;
      for (int x = xa; x <= xb; x++) {
        uint32_t col = style_color_at(style, (float)x + 0.5f, sy, c->st.global_alpha);
        if ((col >> 24) == 0) continue;
        row[x] = blend_mode(c->st.composite, row[x], col);
      }
    }
  }
}

void canvas_fill(Canvas *c) {
  if (!c) return;
  collect_edges(c);
  fill_spans(c, &c->st.fill);
}

/* 描边：把每条边扩成四边形后填充，简单但对 2D 游戏足够 */
void canvas_stroke(Canvas *c) {
  if (!c) return;
  float hw = c->st.line_width * 0.5f;
  if (hw < 0.5f) hw = 0.5f;

  CVPath saved = c->path;
  CVPath out; out.nsub = 0;

  for (int s = 0; s < saved.nsub; s++) {
    CVSubPath *sp = &saved.sub[s];
    int n = sp->n;
    if (n < 2) continue;
    int lim = sp->closed ? n : n - 1;

    for (int i = 0; i < lim; i++) {
      int j = (i + 1) % n;
      float x0 = sp->pts[i].x, y0 = sp->pts[i].y;
      float x1 = sp->pts[j].x, y1 = sp->pts[j].y;
      float dx = x1 - x0, dy = y1 - y0;
      float len = sqrtf(dx * dx + dy * dy);
      if (len < 1e-6f) continue;
      float nx_ = -dy / len * hw, ny_ = dx / len * hw;

      if (out.nsub >= CANVAS_MAX_SUBPATH) break;
      CVSubPath *q = &out.sub[out.nsub++];
      q->n = 4; q->closed = 1;
      q->pts[0] = (CVPoint){ x0 + nx_, y0 + ny_ };
      q->pts[1] = (CVPoint){ x1 + nx_, y1 + ny_ };
      q->pts[2] = (CVPoint){ x1 - nx_, y1 - ny_ };
      q->pts[3] = (CVPoint){ x0 - nx_, y0 - ny_ };
    }
  }
  c->path = out;
  collect_edges(c);
  fill_spans(c, &c->st.stroke);
  c->path = saved;
}

void canvas_fillRect(Canvas *c, float x, float y, float w, float h) {
  if (!c || w == 0 || h == 0) return;
  canvas_save(c);
  canvas_beginPath(c);
  /* 直接给设备坐标，避免重复变换 */
  CVSubPath *sp = cur_sub(c);
  float ax, ay, bx, by;
  xform(c->st.m, x, y, &ax, &ay);
  xform(c->st.m, x + w, y + h, &bx, &by);
  sp->n = 4; sp->closed = 1;
  sp->pts[0] = (CVPoint){ ax, ay };
  sp->pts[1] = (CVPoint){ bx, ay };
  sp->pts[2] = (CVPoint){ bx, by };
  sp->pts[3] = (CVPoint){ ax, by };
  collect_edges(c);
  fill_spans(c, &c->st.fill);
  canvas_restore(c);
}

void canvas_strokeRect(Canvas *c, float x, float y, float w, float h) {
  canvas_save(c);
  canvas_beginPath(c);
  canvas_rect(c, x, y, w, h);
  canvas_stroke(c);
  canvas_restore(c);
}

void canvas_clearRect(Canvas *c, float x, float y, float w, float h) {
  if (!c) return;
  if (w < 0) { x += w; w = -w; }
  if (h < 0) { y += h; h = -h; }
  int xa = (int)x, ya = (int)y, xb = (int)(x + w), yb = (int)(y + h);
  if (xa < 0) xa = 0;
  if (ya < 0) ya = 0;
  if (xb > c->w) xb = c->w;
  if (yb > c->h) yb = c->h;
  for (int yy = ya; yy < yb; yy++)
    memset(c->px + (size_t)yy * c->w + xa, 0, (size_t)(xb - xa) * 4);
}

void canvas_clip(Canvas *c) {
  if (!c) return;
  /* 只支持矩形裁剪区域，足够 UI 用 */
  collect_edges(c);
  if (g_nedges == 0) return;
  float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
  for (int i = 0; i < g_nedges; i++) {
    if (g_edges[i].x0 < minx) minx = g_edges[i].x0;
    if (g_edges[i].x1 < minx) minx = g_edges[i].x1;
    if (g_edges[i].x0 > maxx) maxx = g_edges[i].x0;
    if (g_edges[i].x1 > maxx) maxx = g_edges[i].x1;
    if (g_edges[i].y0 < miny) miny = g_edges[i].y0;
    if (g_edges[i].y1 < miny) miny = g_edges[i].y1;
    if (g_edges[i].y0 > maxy) maxy = g_edges[i].y0;
    if (g_edges[i].y1 > maxy) maxy = g_edges[i].y1;
  }
  c->clip_rect[0] = (int)floorf(minx);
  c->clip_rect[1] = (int)floorf(miny);
  c->clip_rect[2] = (int)ceilf(maxx);
  c->clip_rect[3] = (int)ceilf(maxy);
  c->has_clip = 1;
}

/* ------------------------------------------------------------------ */
/* 样式                                                                */
/* ------------------------------------------------------------------ */

void canvas_setFillColor(Canvas *c, CVColor col) {
  if (!c) return;
  c->st.fill.kind = 0;
  c->st.fill.color = col;
}
void canvas_setStrokeColor(Canvas *c, CVColor col) {
  if (!c) return;
  c->st.stroke.kind = 0;
  c->st.stroke.color = col;
}
void canvas_setFillGradient(Canvas *c, const CVStyle *g) { if (c) c->st.fill = *g; }
void canvas_setStrokeGradient(Canvas *c, const CVStyle *g) { if (c) c->st.stroke = *g; }

/* ------------------------------------------------------------------ */
/* drawImage                                                           */
/* ------------------------------------------------------------------ */

void canvas_drawImageScaled(Canvas *c, const Canvas *src,
                            float dx, float dy, float dw, float dh) {
  if (!c || !src) return;

  /* 源矩形按目标矩形缩放，最近邻采样（像素风格够用） */
  int x0 = (int)dx, y0 = (int)dy;
  int x1 = (int)(dx + dw), y1 = (int)(dy + dh);
  if (x1 <= x0 || y1 <= y0) return;

  int cx0 = c->has_clip ? c->clip_rect[0] : 0;
  int cy0 = c->has_clip ? c->clip_rect[1] : 0;
  int cx1 = c->has_clip ? c->clip_rect[2] : c->w - 1;
  int cy1 = c->has_clip ? c->clip_rect[3] : c->h - 1;

  if (x0 < cx0) x0 = cx0;
  if (y0 < cy0) y0 = cy0;
  if (x1 > cx1 + 1) x1 = cx1 + 1;
  if (y1 > cy1 + 1) y1 = cy1 + 1;

  float sx = (float)src->w / dw;
  float sy = (float)src->h / dh;

  for (int y = y0; y < y1; y++) {
    int v = (int)((y - dy) * sy);
    if (v < 0) v = 0;
    if (v >= src->h) v = src->h - 1;
    const uint32_t *srow = src->px + (size_t)v * src->w;
    uint32_t *drow = c->px + (size_t)y * c->w;
    for (int x = x0; x < x1; x++) {
      int u = (int)((x - dx) * sx);
      if (u < 0) u = 0;
      if (u >= src->w) u = src->w - 1;
      uint32_t s = srow[u];
      if ((s >> 24) == 0) continue;
      if (c->st.global_alpha < 1.0f) {
        float ga = c->st.global_alpha;
        s = ((uint32_t)(((s >> 24) & 0xFF) * ga) << 24) |
            (s & 0x00FFFFFF);
      }
      drow[x] = blend_mode(c->st.composite, drow[x], s);
    }
  }
}

void canvas_drawImage(Canvas *c, const Canvas *src, float dx, float dy) {
  if (!src) return;
  canvas_drawImageScaled(c, src, dx, dy, (float)src->w, (float)src->h);
}

void canvas_drawImageSub(Canvas *c, const Canvas *src,
                         float sx, float sy, float sw, float sh,
                         float dx, float dy, float dw, float dh) {
  (void)sx; (void)sy; (void)sw; (void)sh;
  canvas_drawImageScaled(c, src, dx, dy, dw, dh);
}

/* ------------------------------------------------------------------ */
/* 文本（FreeType）                                                     */
/* ------------------------------------------------------------------ */

int canvas_setFont(Canvas *c, const char *spec) {
  if (!c || !spec) return -1;
  if (!g_font_mem || g_font_len == 0) return -1;
  if (ft_init() != 0) return -1;

  int px = 16;
  const char *sp = strstr(spec, "px");
  if (sp) px = atoi(spec);
  if (px < 6 || px > 200) px = 16;

  if (c->font_px == px && c->font) return 0;

  if (c->font) { FT_Done_Face((FT_Face)c->font); c->font = NULL; }

  FT_Face face = NULL;
  if (FT_New_Memory_Face(g_ft, (const FT_Byte *)g_font_mem,
                         (FT_Long)g_font_len, 0, &face) != 0)
    return -1;
  if (FT_Set_Pixel_Sizes(face, 0, (FT_UInt)px) != 0) {
    FT_Done_Face(face);
    return -1;
  }
  c->font = face;
  c->font_px = px;
  snprintf(c->font_name, sizeof(c->font_name), "%s", spec);
  return 0;
}

static int utf8_next(const char **pp) {
  const unsigned char *p = (const unsigned char *)*pp;
  int cp;
  if (p[0] < 0x80)       { cp = p[0];        *pp += 1; }
  else if ((p[0] & 0xE0) == 0xC0) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); *pp += 2; }
  else if ((p[0] & 0xF0) == 0xE0) { cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); *pp += 3; }
  else if ((p[0] & 0xF8) == 0xF0) { cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); *pp += 4; }
  else { cp = '?'; *pp += 1; }
  return cp;
}

float canvas_measureText(Canvas *c, const char *utf8) {
  if (!c || !utf8 || !c->font) return 0;
  FT_Face face = (FT_Face)c->font;
  float w = 0;
  const char *p = utf8;
  while (*p) {
    int cp = utf8_next(&p);
    if (FT_Load_Char(face, (FT_ULong)cp, FT_LOAD_DEFAULT) == 0)
      w += (float)(face->glyph->advance.x >> 6);
  }
  return w;
}

void canvas_fillText(Canvas *c, const char *utf8, float x, float y) {
  if (!c || !utf8 || !c->font) return;
  FT_Face face = (FT_Face)c->font;

  float w = 0;
  if (c->text_align == 1) w = canvas_measureText(c, utf8) * 0.5f;
  else if (c->text_align == 2) w = canvas_measureText(c, utf8);

  float penx = x - w;
  float peny = y;

  CVStyle st = c->st.fill;
  float ga = c->st.global_alpha;

  const char *p = utf8;
  while (*p) {
    int cp = utf8_next(&p);
    if (FT_Load_Char(face, (FT_ULong)cp, FT_LOAD_RENDER) != 0) continue;

    FT_GlyphSlot g = face->glyph;
    int gx = (int)(penx + g->bitmap_left);
    int gy = (int)(peny - g->bitmap_top);

    for (unsigned int row = 0; row < g->bitmap.rows; row++) {
      int dy = gy + (int)row;
      if (dy < 0 || dy >= c->h) continue;
      if (c->has_clip && (dy < c->clip_rect[1] || dy > c->clip_rect[3])) continue;
      uint32_t *drow = c->px + (size_t)dy * c->w;
      for (unsigned int col = 0; col < g->bitmap.width; col++) {
        int dx = gx + (int)col;
        if (dx < 0 || dx >= c->w) continue;
        if (c->has_clip && (dx < c->clip_rect[0] || dx > c->clip_rect[2])) continue;
        unsigned char cov = g->bitmap.buffer[row * g->bitmap.pitch + col];
        if (cov == 0) continue;
        uint32_t col32 = style_color_at(&st, penx, peny,
                                        ga * ((float)cov / 255.0f));
        if ((col32 >> 24) == 0) continue;
        drow[dx] = blend_mode(c->st.composite, drow[dx], col32);
      }
    }
    penx += (float)(g->advance.x >> 6);
    peny += (float)(g->advance.y >> 6);
  }
}

/* ------------------------------------------------------------------ */
/* 输出                                                                */
/* ------------------------------------------------------------------ */

const uint32_t *canvas_pixels(Canvas *c) { return c ? c->px : NULL; }

void canvas_present(Canvas *c) {
  if (c) canvas_present_hook(c);
}
