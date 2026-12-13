#ifndef PS3FM_GFX_H
#define PS3FM_GFX_H

#include <stdint.h>

#define SCREEN_W 1280
#define SCREEN_H 720

/* Tema Minimalis Hitam Putih (Monochrome) + Aksen Status Kesehatan/Kecepatan */
#define COL_BG_TOP      0xFF09090B
#define COL_BG_BOT      0xFF16161A

#define COL_CARD_BG     0xFF121216
#define COL_CARD_BDR    0xFF34343D
#define COL_ROW_BG      0xFF19191F
#define COL_ROW_ALT     0xFF1E1E25
#define COL_ROW_SEL     0xFF2B2B34
#define COL_PATH_BG     0xFF0A0A0D

#define COL_WHITE       0xFFFFFFFF
#define COL_LIGHT       0xFFE4E4E7
#define COL_SILVER      0xFFA1A1AA
#define COL_GRAY        0xFF71717A
#define COL_DARK_GRAY   0xFF27272A
#define COL_BLACK       0xFF09090B

#define COL_GREEN       0xFF22C55E
#define COL_YELLOW      0xFFEAB308
#define COL_RED         0xFFEF4444
#define COL_GREEN_BG    0xFF102A1B
#define COL_YELLOW_BG   0xFF2D240B
#define COL_RED_BG      0xFF2E1215

#define ICON_USB    0
#define ICON_HDD    1
#define ICON_PKG    2
#define ICON_DISC   3
#define ICON_FOLDER 4
#define ICON_ISO    5
#define ICON_SPLIT  6
#define ICON_FILE   7

int  gfx_init(void);
void gfx_shutdown(void);
void gfx_load_fonts(const char *regular_path, const char *bold_path);
void gfx_load_branding(const char *bg_path, const char *logo_path);
int  gfx_draw_app_logo(int x, int y, int size);

void gfx_draw_bg(void);
void gfx_rect(int x, int y, int w, int h, uint32_t color);
void gfx_blend_rect(int x, int y, int w, int h, uint32_t color, uint8_t alpha);
void gfx_rounded_rect(int x, int y, int w, int h, int r, uint32_t fill, uint32_t border, int border_w);
void gfx_circle(int cx, int cy, int radius, uint32_t fill);
void gfx_ps_btn(int cx, int cy, int radius, int btn_type, uint32_t bg, uint32_t fg);
#define PS_BTN_CROSS    0
#define PS_BTN_CIRCLE   1
#define PS_BTN_SQUARE   2
#define PS_BTN_TRIANGLE 3
void gfx_draw_icon(int x, int y, int size, int icon_type, const char *badge_char, int inverted);
void gfx_blit_rgba(int x, int y, int w, int h, const uint32_t *pixels);

int  gfx_text_width(const char *str, float px, int bold);
void gfx_text_ttf(int x, int y, const char *str, float px, uint32_t color, int bold);
void gfx_text_right(int right_x, int y, const char *str, float px, uint32_t color, int bold);
void gfx_text_center(int cx, int y, const char *str, float px, uint32_t color, int bold);
void gfx_tag_pill(int x, int y, int w, int h, uint32_t bg, uint32_t fg, const char *label);
void gfx_progress_bar(int x, int y, int w, int h, int percent, uint32_t fill_col);
void gfx_flip(void);
void gfx_flip_idle(void);

/* Cache cover art Universal (ISO, Game Internal OFW/JB, HDD External -> 42x42 ARGB, zero-lag) */
const uint32_t *gfx_peek_cover(const char *cache_key, int *is_cached_out);
const uint32_t *gfx_load_cover_item(const char *cache_key, const char *item_path,
                                    const char *title_id, int is_dir);
const uint32_t *gfx_get_iso_cover(const char *dir_path, const char *filename);
void gfx_clear_cover_cache(void);

#endif /* PS3FM_GFX_H */
