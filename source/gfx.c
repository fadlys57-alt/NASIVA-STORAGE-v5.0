#include "gfx.h"
#include "fs_ops.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <malloc.h>
#include <unistd.h>
#include <rsx/rsx.h>
#include <sysutil/video.h>

#ifdef USE_STB_TRUETYPE
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#endif

#ifdef USE_STB_IMAGE
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_SIMD
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"
#endif

#define HOST_SIZE (1024 * 1024)
#define CMD_SIZE  (0x10000)

static gcmContextData *g_ctx = NULL;
static uint32_t *g_fb[2] = {NULL, NULL};
static uint32_t  g_fb_offset[2] = {0, 0};
static int       g_cur_buf = 0;
static uint32_t  g_fb_w = SCREEN_W;
static uint32_t  g_fb_h = SCREEN_H;
static uint32_t  g_pitch = SCREEN_W * 4;
static int       g_needs_scale = 0;

/*
 * FIX UTAMA DELAY / BERAT + MULTI-RESOLUSI (480p / 576p / 720p / 1080p):
 * Semua gambar & teks dirender ke kanvas virtual 1280x720 di RAM CPU ter-cache (g_backbuf).
 * Saat gfx_flip(), jika TV 720p langsung memcpy; jika 1080p/480p/576p otomatis di-scale penuh
 * layar (bilinear SWAR cepat) agar tidak kecil di 1080p dan tidak terpotong di 480p/576p!
 */
static uint32_t *g_backbuf   = NULL;
static uint32_t *g_bg_cache  = NULL;
static uint32_t  g_app_logo[48 * 48];
static int       g_app_logo_loaded = 0;
static uint32_t *g_scale_buf = NULL;
static uint16_t *g_sx0 = NULL, *g_sx1 = NULL, *g_wx = NULL;
static uint16_t *g_sy0 = NULL, *g_sy1 = NULL, *g_wy = NULL;

#ifdef USE_STB_TRUETYPE
static unsigned char *g_ttf_buf[2] = {NULL, NULL};
static stbtt_fontinfo g_ttf_info[2];
static int            g_ttf_loaded[2] = {0, 0};

typedef struct {
    int            valid;
    int            bold;
    int            px;
    int            ch;
    int            w, h, xoff, yoff, adv;
    unsigned char *bmp;
} GlyphEntry;

#define GLYPH_CACHE_SIZE 1024
static GlyphEntry g_gcache[GLYPH_CACHE_SIZE];
#endif

/* Cache Cover Art ISO (42x42 ARGB) agar scroll tetap 60 FPS */
#define COVER_SIZE       42
#define COVER_CACHE_MAX  128
typedef struct {
    int      used;
    int      found;
    char     key[256];
    uint32_t pixels[COVER_SIZE * COVER_SIZE];
} CoverEntry;
static CoverEntry g_covers[COVER_CACHE_MAX];
static int        g_cover_next = 0;

static void wait_flip(void) {
    while (gcmGetFlipStatus() != 0) usleep(100);
    gcmResetFlipStatus();
}

static inline uint32_t lerp_col(uint32_t c1, uint32_t c2, int num, int den) {
    if (den <= 0 || num <= 0) return c1;
    if (num >= den) return c2;
    int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    int r2 = (c2 >> 16) & 0xFF, g2 = (c2 >> 8) & 0xFF, b2 = c2 & 0xFF;
    int r = r1 + ((r2 - r1) * num) / den;
    int g = g1 + ((g2 - g1) * num) / den;
    int b = b1 + ((b2 - b1) * num) / den;
    return 0xFF000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline void blend_px(uint32_t *dst, uint32_t src, uint8_t a) {
    if (a == 0) return;
    if (a == 255) { *dst = src; return; }
    uint32_t d = *dst;
    uint32_t ia = 255 - a;
    uint32_t r = (((src >> 16) & 0xFF) * a + ((d >> 16) & 0xFF) * ia) >> 8;
    uint32_t g = (((src >> 8)  & 0xFF) * a + ((d >> 8)  & 0xFF) * ia) >> 8;
    uint32_t b = ((src & 0xFF)         * a + (d & 0xFF)         * ia) >> 8;
    *dst = 0xFF000000U | (r << 16) | (g << 8) | b;
}

static inline uint32_t lerp_px_fast(uint32_t c0, uint32_t c1, uint32_t w) {
    if (w == 0) return c0;
    if (w >= 256U) return c1;
    uint32_t iw = 256U - w;
    uint32_t rb = (((c0 & 0x00FF00FFU) * iw + (c1 & 0x00FF00FFU) * w) >> 8) & 0x00FF00FFU;
    uint32_t g  = (((c0 & 0x0000FF00U) * iw + (c1 & 0x0000FF00U) * w) >> 8) & 0x0000FF00U;
    return 0xFF000000U | rb | g;
}

static int init_scaler_lut(void) {
    g_scale_buf = (uint32_t *)memalign(64, g_fb_h * g_pitch);
    g_sx0 = (uint16_t *)malloc(g_fb_w * sizeof(uint16_t));
    g_sx1 = (uint16_t *)malloc(g_fb_w * sizeof(uint16_t));
    g_wx  = (uint16_t *)malloc(g_fb_w * sizeof(uint16_t));
    g_sy0 = (uint16_t *)malloc(g_fb_h * sizeof(uint16_t));
    g_sy1 = (uint16_t *)malloc(g_fb_h * sizeof(uint16_t));
    g_wy  = (uint16_t *)malloc(g_fb_h * sizeof(uint16_t));
    if (!g_scale_buf || !g_sx0 || !g_sx1 || !g_wx || !g_sy0 || !g_sy1 || !g_wy) return -1;

    for (uint32_t x = 0; x < g_fb_w; x++) {
        double fx = ((double)x + 0.5) * ((double)SCREEN_W / (double)g_fb_w) - 0.5;
        if (fx < 0.0) fx = 0.0;
        if (fx > (double)(SCREEN_W - 1)) fx = (double)(SCREEN_W - 1);
        int ix = (int)fx;
        int ix1 = (ix + 1 < SCREEN_W) ? (ix + 1) : (SCREEN_W - 1);
        int w = (int)((fx - (double)ix) * 256.0 + 0.5);
        if (w < 0) w = 0;
        if (w > 256) w = 256;
        g_sx0[x] = (uint16_t)ix;
        g_sx1[x] = (uint16_t)ix1;
        g_wx[x]  = (uint16_t)w;
    }
    for (uint32_t y = 0; y < g_fb_h; y++) {
        double fy = ((double)y + 0.5) * ((double)SCREEN_H / (double)g_fb_h) - 0.5;
        if (fy < 0.0) fy = 0.0;
        if (fy > (double)(SCREEN_H - 1)) fy = (double)(SCREEN_H - 1);
        int iy = (int)fy;
        int iy1 = (iy + 1 < SCREEN_H) ? (iy + 1) : (SCREEN_H - 1);
        int w = (int)((fy - (double)iy) * 256.0 + 0.5);
        if (w < 0) w = 0;
        if (w > 256) w = 256;
        g_sy0[y] = (uint16_t)iy;
        g_sy1[y] = (uint16_t)iy1;
        g_wy[y]  = (uint16_t)w;
    }
    return 0;
}

static void scale_backbuf_to_stage(void) {
    if (!g_scale_buf) return;
    for (uint32_t y = 0; y < g_fb_h; y++) {
        const uint32_t *row0 = g_backbuf + (uint32_t)g_sy0[y] * SCREEN_W;
        const uint32_t *row1 = g_backbuf + (uint32_t)g_sy1[y] * SCREEN_W;
        uint32_t *dst = g_scale_buf + y * g_fb_w;
        uint32_t wy = g_wy[y];
        if (wy == 0) {
            for (uint32_t x = 0; x < g_fb_w; x++) {
                dst[x] = lerp_px_fast(row0[g_sx0[x]], row0[g_sx1[x]], g_wx[x]);
            }
        } else {
            for (uint32_t x = 0; x < g_fb_w; x++) {
                uint32_t ix0 = g_sx0[x], ix1 = g_sx1[x], wx = g_wx[x];
                uint32_t top = lerp_px_fast(row0[ix0], row0[ix1], wx);
                uint32_t bot = lerp_px_fast(row1[ix0], row1[ix1], wx);
                dst[x] = lerp_px_fast(top, bot, wy);
            }
        }
    }
}

static void build_bg_cache(void) {
    g_bg_cache = (uint32_t *)memalign(64, SCREEN_W * SCREEN_H * 4);
    if (!g_bg_cache) return;
    for (int y = 0; y < SCREEN_H; y++) {
        uint32_t col = lerp_col(COL_BG_TOP, COL_BG_BOT, y, SCREEN_H - 1);
        uint32_t *row = g_bg_cache + y * SCREEN_W;
        for (int x = 0; x < SCREEN_W; x++) row[x] = col;
    }
}

int gfx_init(void) {
    void *host_addr = memalign(1024 * 1024, HOST_SIZE);
    if (!host_addr) return -1;
    if (rsxInit(&g_ctx, CMD_SIZE, HOST_SIZE, host_addr) != 0 || !g_ctx) return -2;

    videoState state;
    videoResolution res;
    memset(&state, 0, sizeof(state));
    memset(&res, 0, sizeof(res));
    videoGetState(0, 0, &state);
    videoGetResolution(state.displayMode.resolution, &res);

    g_fb_w  = (res.width  > 0) ? res.width  : SCREEN_W;
    g_fb_h  = (res.height > 0) ? res.height : SCREEN_H;
    g_pitch = g_fb_w * 4;
    g_needs_scale = (g_fb_w != SCREEN_W || g_fb_h != SCREEN_H) ? 1 : 0;

    videoConfiguration vconfig;
    memset(&vconfig, 0, sizeof(vconfig));
    vconfig.resolution = state.displayMode.resolution;
    vconfig.format     = VIDEO_BUFFER_FORMAT_XRGB;
    vconfig.aspect     = VIDEO_ASPECT_AUTO;
    vconfig.pitch      = g_pitch;
    videoConfigure(0, &vconfig, NULL, 0);

    do { usleep(10000); videoGetState(0, 0, &state); } while (state.state == 3);
    gcmSetFlipMode(GCM_FLIP_VSYNC);

    for (int i = 0; i < 2; i++) {
        g_fb[i] = (uint32_t *)rsxMemalign(64, g_fb_h * g_pitch);
        if (!g_fb[i]) return -3;
        memset(g_fb[i], 0, g_fb_h * g_pitch);
        rsxAddressToOffset(g_fb[i], &g_fb_offset[i]);
        gcmSetDisplayBuffer(i, g_fb_offset[i], g_pitch, g_fb_w, g_fb_h);
    }

    g_backbuf = (uint32_t *)memalign(64, SCREEN_W * SCREEN_H * 4);
    if (!g_backbuf) return -4;
    if (g_needs_scale && init_scaler_lut() != 0) return -5;
    build_bg_cache();

    gcmResetFlipStatus();
    g_cur_buf = 0;
    return 0;
}

void gfx_load_fonts(const char *regular_path, const char *bold_path) {
#ifdef USE_STB_TRUETYPE
    const char *paths[2] = {regular_path, bold_path};
    for (int i = 0; i < 2; i++) {
        if (!paths[i]) continue;
        FILE *f = fopen(paths[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 0) {
            g_ttf_buf[i] = (unsigned char *)malloc((size_t)sz);
            if (g_ttf_buf[i] && fread(g_ttf_buf[i], 1, (size_t)sz, f) == (size_t)sz) {
                if (stbtt_InitFont(&g_ttf_info[i], g_ttf_buf[i], 0)) g_ttf_loaded[i] = 1;
            }
        }
        fclose(f);
    }
#else
    (void)regular_path; (void)bold_path;
#endif
}

void gfx_shutdown(void) {
    if (g_scale_buf) { free(g_scale_buf); g_scale_buf = NULL; }
    if (g_sx0) { free(g_sx0); g_sx0 = NULL; }
    if (g_sx1) { free(g_sx1); g_sx1 = NULL; }
    if (g_wx)  { free(g_wx);  g_wx  = NULL; }
    if (g_sy0) { free(g_sy0); g_sy0 = NULL; }
    if (g_sy1) { free(g_sy1); g_sy1 = NULL; }
    if (g_wy)  { free(g_wy);  g_wy  = NULL; }
    if (g_bg_cache) { free(g_bg_cache); g_bg_cache = NULL; }
    if (g_backbuf)  { free(g_backbuf);  g_backbuf  = NULL; }
    if (g_ctx) { gcmSetWaitFlip(g_ctx); rsxFinish(g_ctx, 1); }
}

void gfx_load_branding(const char *bg_path, const char *logo_path) {
#ifdef USE_STB_IMAGE
    if (bg_path && bg_path[0] && g_bg_cache) {
        size_t flen = 0;
        unsigned char *raw = fs_read_small_file(bg_path, 2 * 1024 * 1024, &flen);
        if (raw && flen > 0) {
            int iw = 0, ih = 0, ch = 0;
            unsigned char *rgba = stbi_load_from_memory(raw, (int)flen, &iw, &ih, &ch, 4);
            free(raw);
            if (rgba && iw > 0 && ih > 0) {
                for (int y = 0; y < SCREEN_H; y++) {
                    int sy = (y * ih) / SCREEN_H;
                    uint32_t *dst = g_bg_cache + y * SCREEN_W;
                    const unsigned char *srow = rgba + (size_t)sy * (size_t)iw * 4;
                    for (int x = 0; x < SCREEN_W; x++) {
                        int sx = (x * iw) / SCREEN_W;
                        const unsigned char *p = srow + (size_t)sx * 4;
                        dst[x] = 0xFF000000U | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
                    }
                }
                stbi_image_free(rgba);
            } else if (rgba) {
                stbi_image_free(rgba);
            }
        } else if (raw) {
            free(raw);
        }
    }
    if (logo_path && logo_path[0]) {
        size_t flen = 0;
        unsigned char *raw = fs_read_small_file(logo_path, 512 * 1024, &flen);
        if (raw && flen > 0) {
            int iw = 0, ih = 0, ch = 0;
            unsigned char *rgba = stbi_load_from_memory(raw, (int)flen, &iw, &ih, &ch, 4);
            free(raw);
            if (rgba && iw > 0 && ih > 0) {
                for (int y = 0; y < 48; y++) {
                    int sy = (y * ih) / 48;
                    for (int x = 0; x < 48; x++) {
                        int sx = (x * iw) / 48;
                        const unsigned char *p = rgba + ((size_t)sy * (size_t)iw + (size_t)sx) * 4;
                        g_app_logo[y * 48 + x] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) |
                                                 ((uint32_t)p[1] << 8)  | (uint32_t)p[2];
                    }
                }
                g_app_logo_loaded = 1;
                stbi_image_free(rgba);
            } else if (rgba) {
                stbi_image_free(rgba);
            }
        } else if (raw) {
            free(raw);
        }
    }
#else
    (void)bg_path; (void)logo_path;
#endif
}

int gfx_draw_app_logo(int x, int y, int size) {
    if (!g_app_logo_loaded || size <= 0) return 0;
    for (int row = 0; row < size; row++) {
        int dy = y + row;
        if (dy < 0 || dy >= SCREEN_H) continue;
        int sy = (row * 48) / size;
        uint32_t *dst = g_backbuf + dy * SCREEN_W;
        for (int col = 0; col < size; col++) {
            int dx = x + col;
            if (dx < 0 || dx >= SCREEN_W) continue;
            int sx = (col * 48) / size;
            uint32_t px = g_app_logo[sy * 48 + sx];
            uint8_t a = (uint8_t)(px >> 24);
            if (a == 255) dst[dx] = 0xFF000000U | (px & 0x00FFFFFFU);
            else if (a > 0) blend_px(&dst[dx], px, a);
        }
    }
    return 1;
}

void gfx_draw_bg(void) {
    if (g_bg_cache) {
        memcpy(g_backbuf, g_bg_cache, SCREEN_W * SCREEN_H * 4);
    } else {
        memset(g_backbuf, 0x0C, SCREEN_W * SCREEN_H * 4);
    }
}

void gfx_rect(int x, int y, int w, int h, uint32_t color) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > SCREEN_W ? SCREEN_W : (x + w);
    int y1 = (y + h) > SCREEN_H ? SCREEN_H : (y + h);
    for (int row = y0; row < y1; row++) {
        uint32_t *line = g_backbuf + row * SCREEN_W;
        for (int col = x0; col < x1; col++) line[col] = color;
    }
}

void gfx_blend_rect(int x, int y, int w, int h, uint32_t color, uint8_t alpha) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > SCREEN_W ? SCREEN_W : (x + w);
    int y1 = (y + h) > SCREEN_H ? SCREEN_H : (y + h);
    for (int row = y0; row < y1; row++) {
        uint32_t *line = g_backbuf + row * SCREEN_W;
        for (int col = x0; col < x1; col++) blend_px(&line[col], color, alpha);
    }
}

void gfx_rounded_rect(int x, int y, int w, int h, int r, uint32_t fill, uint32_t border, int border_w) {
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    uint8_t fill_a = (uint8_t)((fill >> 24) & 0xFF);
    uint8_t bdr_a  = (uint8_t)((border >> 24) & 0xFF);
    int r2 = r * r;
    int ir = r - border_w;
    int ir2 = ir > 0 ? ir * ir : 0;

    for (int dy = 0; dy < h; dy++) {
        int py = y + dy;
        if (py < 0 || py >= SCREEN_H) continue;
        uint32_t *line = g_backbuf + py * SCREEN_W;

        /* Jalur cepat untuk baris tengah (tanpa cek sudut) */
        if (dy >= r && dy < h - r) {
            int sx = x;
            int ex = x + w;
            if (sx < 0) sx = 0;
            if (ex > SCREEN_W) ex = SCREEN_W;
            for (int px = sx; px < ex; px++) {
                int dx = px - x;
                if (border_w > 0 && (dx < border_w || dx >= w - border_w)) {
                    if (bdr_a == 255) line[px] = border; else blend_px(&line[px], border, bdr_a);
                } else {
                    if (fill_a == 255) line[px] = fill; else blend_px(&line[px], fill, fill_a);
                }
            }
            continue;
        }

        for (int dx = 0; dx < w; dx++) {
            int px = x + dx;
            if (px < 0 || px >= SCREEN_W) continue;
            int cx = 0, cy = 0, in_corner = 0;
            if (dx < r && dy < r)                     { cx = r - dx;             cy = r - dy;             in_corner = 1; }
            else if (dx >= w - r && dy < r)           { cx = dx - (w - r - 1);   cy = r - dy;             in_corner = 1; }
            else if (dx < r && dy >= h - r)           { cx = r - dx;             cy = dy - (h - r - 1);   in_corner = 1; }
            else if (dx >= w - r && dy >= h - r)      { cx = dx - (w - r - 1);   cy = dy - (h - r - 1);   in_corner = 1; }

            if (in_corner) {
                int dist2 = cx * cx + cy * cy;
                if (dist2 > r2) continue;
                if (border_w > 0 && dist2 >= ir2) blend_px(&line[px], border, bdr_a);
                else                              blend_px(&line[px], fill, fill_a);
            } else {
                int on_edge = (border_w > 0) && (dx < border_w || dx >= w - border_w || dy < border_w || dy >= h - border_w);
                if (on_edge) blend_px(&line[px], border, bdr_a);
                else         blend_px(&line[px], fill, fill_a);
            }
        }
    }
}

void gfx_circle(int cx, int cy, int radius, uint32_t fill) {
    uint8_t a = (uint8_t)((fill >> 24) & 0xFF);
    int r2 = radius * radius;
    for (int dy = -radius; dy <= radius; dy++) {
        int py = cy + dy;
        if (py < 0 || py >= SCREEN_H) continue;
        uint32_t *line = g_backbuf + py * SCREEN_W;
        for (int dx = -radius; dx <= radius; dx++) {
            if (dx * dx + dy * dy <= r2) {
                int px = cx + dx;
                if (px >= 0 && px < SCREEN_W) blend_px(&line[px], fill, a);
            }
        }
    }
}

void gfx_blit_rgba(int x, int y, int w, int h, const uint32_t *pixels) {
    if (!pixels) return;
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py < 0 || py >= SCREEN_H) continue;
        uint32_t *dst = g_backbuf + py * SCREEN_W;
        const uint32_t *src = pixels + row * w;
        for (int col = 0; col < w; col++) {
            int px = x + col;
            if (px >= 0 && px < SCREEN_W) dst[px] = src[col];
        }
    }
}

void gfx_draw_icon(int x, int y, int size, int icon_type, const char *badge_char, int inverted) {
    uint32_t fg = inverted ? COL_BLACK : COL_WHITE;
    uint32_t bg = inverted ? COL_WHITE : COL_DARK_GRAY;
    uint32_t mid = inverted ? COL_GRAY : COL_SILVER;

    if (icon_type == ICON_FOLDER) {
        gfx_rounded_rect(x, y + 3, size / 2, 8, 3, fg, 0, 0);
        gfx_rounded_rect(x, y + 7, size, size - 9, 5, fg, mid, 1);
    } else if (icon_type == ICON_ISO) {
        gfx_rounded_rect(x, y, size, size, 8, bg, fg, 2);
        gfx_circle(x + size / 2, y + size / 2, size / 3, fg);
        gfx_circle(x + size / 2, y + size / 2, size / 7, bg);
    } else if (icon_type == ICON_PKG) {
        gfx_rounded_rect(x, y, size, size, 8, bg, fg, 2);
        gfx_rect(x + 5, y + size / 2 - 1, size - 10, 3, fg);
        gfx_rect(x + size / 2 - 1, y + 5, 3, size - 10, fg);
    } else if (icon_type == ICON_SPLIT) {
        gfx_rounded_rect(x, y, size, size, 8, bg, mid, 2);
        if (badge_char) gfx_text_center(x + size / 2, y + size / 2 + 6, badge_char, 16.0f, fg, 1);
    } else if (icon_type == ICON_USB) {
        gfx_rounded_rect(x + 5, y + 2, size - 10, 7, 2, fg, 0, 0);
        gfx_rounded_rect(x + 2, y + 8, size - 4, size - 10, 5, fg, 0, 0);
    } else if (icon_type == ICON_HDD) {
        gfx_rounded_rect(x, y + 4, size, size - 8, 4, fg, 0, 0);
        gfx_rect(x + 4, y + size / 2, 6, 3, bg);
        gfx_circle(x + size - 6, y + size / 2 + 1, 2, bg);
    } else if (icon_type == ICON_DISC) {
        gfx_circle(x + size / 2, y + size / 2, size / 2 - 1, fg);
        gfx_circle(x + size / 2, y + size / 2, size / 5, bg);
    } else {
        gfx_rounded_rect(x + 3, y + 1, size - 6, size - 2, 4, bg, mid, 1);
    }
}

#ifdef USE_STB_TRUETYPE
static GlyphEntry *get_glyph(int bold, int px, int ch) {
    int fi = (bold && g_ttf_loaded[1]) ? 1 : 0;
    if (!g_ttf_loaded[fi]) return NULL;
    unsigned hash = (unsigned)((fi * 131 + px * 31 + ch * 17) % GLYPH_CACHE_SIZE);
    GlyphEntry *ge = &g_gcache[hash];
    if (ge->valid && ge->bold == fi && ge->px == px && ge->ch == ch) return ge;

    if (ge->bmp) { free(ge->bmp); ge->bmp = NULL; }
    float scale = stbtt_ScaleForPixelHeight(&g_ttf_info[fi], (float)px);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&g_ttf_info[fi], ch, &adv, &lsb);
    int w = 0, h = 0, xoff = 0, yoff = 0;
    unsigned char *bmp = stbtt_GetCodepointBitmap(&g_ttf_info[fi], 0, scale, ch, &w, &h, &xoff, &yoff);

    ge->valid = 1; ge->bold = fi; ge->px = px; ge->ch = ch;
    ge->w = w; ge->h = h; ge->xoff = xoff; ge->yoff = yoff;
    ge->adv = (int)(adv * scale + 0.5f); ge->bmp = bmp;
    return ge;
}
#endif

int gfx_text_width(const char *str, float px, int bold) {
    if (!str) return 0;
#ifdef USE_STB_TRUETYPE
    int fi = (bold && g_ttf_loaded[1]) ? 1 : 0;
    if (g_ttf_loaded[fi]) {
        int ipx = (int)(px + 0.5f), w = 0;
        while (*str) {
            unsigned char ch = (unsigned char)*str++;
            if (ch < 32 || ch > 126) continue;
            GlyphEntry *ge = get_glyph(bold, ipx, ch);
            if (ge) w += ge->adv;
        }
        return w;
    }
#else
    (void)bold;
#endif
    return (int)(strlen(str) * (px * 0.55f));
}

void gfx_text_ttf(int x, int y, const char *str, float px, uint32_t color, int bold) {
    if (!str) return;
#ifdef USE_STB_TRUETYPE
    int fi = (bold && g_ttf_loaded[1]) ? 1 : 0;
    if (g_ttf_loaded[fi]) {
        int ipx = (int)(px + 0.5f), cx = x;
        while (*str) {
            unsigned char ch = (unsigned char)*str++;
            if (ch < 32 || ch > 126) continue;
            GlyphEntry *ge = get_glyph(bold, ipx, ch);
            if (ge) {
                if (ge->bmp) {
                    for (int row = 0; row < ge->h; row++) {
                        int py = y + ge->yoff + row;
                        if (py < 0 || py >= SCREEN_H) continue;
                        uint32_t *line = g_backbuf + py * SCREEN_W;
                        for (int col = 0; col < ge->w; col++) {
                            uint8_t a = ge->bmp[row * ge->w + col];
                            if (a > 4) {
                                int px_i = cx + ge->xoff + col;
                                if (px_i >= 0 && px_i < SCREEN_W) blend_px(&line[px_i], color, a);
                            }
                        }
                    }
                }
                cx += ge->adv;
            }
        }
    }
#else
    (void)x; (void)y; (void)px; (void)color; (void)bold;
#endif
}

void gfx_text_right(int right_x, int y, const char *str, float px, uint32_t color, int bold) {
    gfx_text_ttf(right_x - gfx_text_width(str, px, bold), y, str, px, color, bold);
}

void gfx_text_center(int cx, int y, const char *str, float px, uint32_t color, int bold) {
    gfx_text_ttf(cx - gfx_text_width(str, px, bold) / 2, y, str, px, color, bold);
}

void gfx_tag_pill(int x, int y, int w, int h, uint32_t bg, uint32_t fg, const char *label) {
    gfx_rounded_rect(x, y, w, h, h / 2, bg, 0, 0);
    gfx_text_center(x + w / 2, y + h / 2 + 5, label, 13.0f, fg, 1);
}

void gfx_progress_bar(int x, int y, int w, int h, int percent, uint32_t fill_col) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    gfx_rounded_rect(x, y, w, h, h / 2, COL_DARK_GRAY, COL_CARD_BDR, 1);
    int inner_w = (w * percent) / 100;
    if (inner_w >= h) {
        gfx_rounded_rect(x, y, inner_w, h, h / 2, fill_col, 0, 0);
    } else if (inner_w > 4) {
        gfx_rounded_rect(x, y, inner_w, h, inner_w / 2, fill_col, 0, 0);
    }
}

void gfx_clear_cover_cache(void) {
    memset(g_covers, 0, sizeof(g_covers));
    g_cover_next = 0;
}

const uint32_t *gfx_peek_cover(const char *cache_key, int *is_cached_out) {
    if (is_cached_out) *is_cached_out = 0;
    if (!cache_key || !cache_key[0]) return NULL;
#ifdef USE_STB_IMAGE
    for (int i = 0; i < COVER_CACHE_MAX; i++) {
        if (g_covers[i].used && strcmp(g_covers[i].key, cache_key) == 0) {
            if (is_cached_out) *is_cached_out = 1;
            return g_covers[i].found ? g_covers[i].pixels : NULL;
        }
    }
#endif
    return NULL;
}

const uint32_t *gfx_load_cover_item(const char *cache_key, const char *item_path,
                                    const char *title_id, int is_dir) {
#ifdef USE_STB_IMAGE
    if (!cache_key || !cache_key[0] || !item_path || !item_path[0]) return NULL;

    for (int i = 0; i < COVER_CACHE_MAX; i++) {
        if (g_covers[i].used && strcmp(g_covers[i].key, cache_key) == 0) {
            return g_covers[i].found ? g_covers[i].pixels : NULL;
        }
    }

    CoverEntry *ce = &g_covers[g_cover_next];
    g_cover_next = (g_cover_next + 1) % COVER_CACHE_MAX;
    memset(ce, 0, sizeof(*ce));
    ce->used = 1;
    snprintf(ce->key, sizeof(ce->key), "%.250s", cache_key);

    char tid[16] = {0};
    int has_tid = 0;
    if (title_id && title_id[0]) {
        snprintf(tid, sizeof(tid), "%.15s", title_id);
        has_tid = 1;
    } else {
        const char *bn = strrchr(item_path, '/');
        bn = bn ? (bn + 1) : item_path;
        if (extract_ps3_title_id(bn, tid)) has_tid = 1;
    }

    char candidates[14][MAX_PATH_LEN];
    int ccnt = 0;

    if (is_dir) {
        size_t pl = strlen(item_path);
        const char *sep = (pl > 0 && item_path[pl - 1] == '/') ? "" : "/";
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s%sICON0.PNG", item_path, sep);
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s%sPS3_GAME/ICON0.PNG", item_path, sep);
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s%scover.jpg", item_path, sep);
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s%scover.png", item_path, sep);
        if (has_tid) {
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/tmp/wmtmp/%s.JPG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/tmp/wmtmp/%s.PNG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/BLES80608/USRDIR/covers/%s.JPG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/BLES80608/USRDIR/covers/%s.PNG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/NASIVA001/USRDIR/covers/%s.JPG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/NASIVA001/USRDIR/covers/%s.PNG", tid);
        }
    } else {
        char base_path[MAX_PATH_LEN];
        snprintf(base_path, sizeof(base_path), "%s", item_path);
        char *dot = strrchr(base_path, '.');
        char *sl  = strrchr(base_path, '/');
        if (dot && (!sl || dot > sl)) *dot = '\0';
        /* Untuk split ISO .iso.0, potong juga .iso */
        char *dot2 = strrchr(base_path, '.');
        if (dot2 && (!sl || dot2 > sl) &&
            (strcasecmp(dot2, ".iso") == 0 || strcasecmp(dot2, ".bin") == 0)) {
            *dot2 = '\0';
        }
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s.jpg", base_path);
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s.png", base_path);
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s.JPG", base_path);
        snprintf(candidates[ccnt++], MAX_PATH_LEN, "%s.PNG", base_path);
        if (has_tid) {
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/tmp/wmtmp/%s.JPG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/tmp/wmtmp/%s.PNG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/BLES80608/USRDIR/covers/%s.JPG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/BLES80608/USRDIR/covers/%s.PNG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/NASIVA001/USRDIR/covers/%s.JPG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/NASIVA001/USRDIR/covers/%s.PNG", tid);
            snprintf(candidates[ccnt++], MAX_PATH_LEN, "/dev_hdd0/game/%s/ICON0.PNG", tid);
        }
    }

    for (int i = 0; i < ccnt; i++) {
        size_t flen = 0;
        unsigned char *raw = fs_read_small_file(candidates[i], 512 * 1024, &flen);
        if (!raw) continue;

        int iw = 0, ih = 0, ch = 0;
        unsigned char *rgba = stbi_load_from_memory(raw, (int)flen, &iw, &ih, &ch, 4);
        free(raw);
        if (!rgba || iw <= 0 || ih <= 0) {
            if (rgba) stbi_image_free(rgba);
            continue;
        }

        /* Downscale cepat ke 42x42 ARGB (aspect-fit center crop agar ICON0 320x176 & cover box terlihat proporsional) */
        int crop_x = 0, crop_y = 0, crop_w = iw, crop_h = ih;
        if (iw > ih * 13 / 10) {
            /* ICON0 widescreen (320x176): ambil area tengah sedikit lebih lebar supaya tidak terlalu gepeng */
            crop_w = (ih * 13) / 10;
            if (crop_w > iw) crop_w = iw;
            crop_x = (iw - crop_w) / 2;
        }
        for (int y = 0; y < COVER_SIZE; y++) {
            int sy = crop_y + (y * crop_h) / COVER_SIZE;
            for (int x = 0; x < COVER_SIZE; x++) {
                int sx = crop_x + (x * crop_w) / COVER_SIZE;
                unsigned char *p = rgba + (sy * iw + sx) * 4;
                ce->pixels[y * COVER_SIZE + x] = 0xFF000000U | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            }
        }
        stbi_image_free(rgba);
        ce->found = 1;
        return ce->pixels;
    }
    return NULL;
#else
    (void)cache_key; (void)item_path; (void)title_id; (void)is_dir;
    return NULL;
#endif
}

const uint32_t *gfx_get_iso_cover(const char *dir_path, const char *filename) {
    if (!dir_path || !filename) return NULL;
    char full[MAX_PATH_LEN];
    size_t dl = strlen(dir_path);
    const char *sep = (dl > 0 && dir_path[dl - 1] == '/') ? "" : "/";
    snprintf(full, sizeof(full), "%s%s%s", dir_path, sep, filename);
    return gfx_load_cover_item(full, full, NULL, 0);
}

void gfx_flip(void) {
    /* Salin backbuffer RAM -> kedua RSX VRAM (otomatis scale penuh untuk 1080p / 480p / 576p) */
    const uint32_t *src_fb = g_backbuf;
    if (g_needs_scale && g_scale_buf) {
        scale_backbuf_to_stage();
        src_fb = g_scale_buf;
    }
    memcpy(g_fb[g_cur_buf], src_fb, g_fb_h * g_pitch);
    gcmResetFlipStatus();
    gcmSetFlip(g_ctx, g_cur_buf);
    rsxFlushBuffer(g_ctx);
    gcmSetWaitFlip(g_ctx);
    wait_flip();
    g_cur_buf ^= 1;
    memcpy(g_fb[g_cur_buf], src_fb, g_fb_h * g_pitch);
}

void gfx_flip_idle(void) {
    /* Flip ringan tanpa re-render agar menu tombol PS (In-Game XMB) selalu responsif & anti-hang */
    gcmResetFlipStatus();
    gcmSetFlip(g_ctx, g_cur_buf);
    rsxFlushBuffer(g_ctx);
    gcmSetWaitFlip(g_ctx);
    wait_flip();
    g_cur_buf ^= 1;
}


void gfx_ps_btn(int cx, int cy, int radius, int btn_type, uint32_t bg, uint32_t fg) {
    gfx_circle(cx, cy, radius, bg);
    if (btn_type == PS_BTN_SQUARE) {
        /* Gambar kotak persegi asli (outline 2px) */
        int s = radius - 5;
        if (s < 4) s = 4;
        int x0 = cx - s, y0 = cy - s, w = s * 2 + 1;
        gfx_rect(x0, y0, w, 2, fg);
        gfx_rect(x0, y0 + w - 2, w, 2, fg);
        gfx_rect(x0, y0, 2, w, fg);
        gfx_rect(x0 + w - 2, y0, 2, w, fg);
    } else if (btn_type == PS_BTN_TRIANGLE) {
        /* Gambar segitiga sama sisi asli (outline 2px) */
        int h = radius - 4;
        if (h < 5) h = 5;
        int top_y = cy - h + 1;
        int bot_y = cy + h - 2;
        int span  = bot_y - top_y;
        for (int row = 0; row <= span; row++) {
            int half = (row * h) / (span > 0 ? span : 1);
            int yy = top_y + row;
            if (row >= span - 1) {
                gfx_rect(cx - half, yy, half * 2 + 1, 2, fg);
            } else {
                gfx_rect(cx - half, yy, 2, 1, fg);
                gfx_rect(cx + half - 1, yy, 2, 1, fg);
            }
        }
    } else if (btn_type == PS_BTN_CIRCLE) {
        int r_out = radius - 4;
        int r_in  = r_out - 2;
        int r_out2 = r_out * r_out, r_in2 = r_in * r_in;
        for (int dy = -r_out; dy <= r_out; dy++) {
            for (int dx = -r_out; dx <= r_out; dx++) {
                int d2 = dx * dx + dy * dy;
                if (d2 <= r_out2 && d2 >= r_in2) {
                    gfx_rect(cx + dx, cy + dy, 1, 1, fg);
                }
            }
        }
    } else {
        /* PS_BTN_CROSS */
        int s = radius - 5;
        for (int i = -s; i <= s; i++) {
            gfx_rect(cx + i - 1, cy + i, 2, 2, fg);
            gfx_rect(cx + i - 1, cy - i, 2, 2, fg);
        }
    }
}
