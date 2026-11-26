#ifndef HUD_H
#define HUD_H

#include <stdint.h>
#include "graphics/texture.h"

#define FONT_GLYPH_W 8
#define FONT_GLYPH_H 8
#define FONT_FIRST_CHAR 32
#define FONT_LAST_CHAR 126

typedef struct
{
    Texture atlas; // Font atlas texture (16 cols x 6 rows of 8x8 glyphs)
    int cols;      // Characters per row in atlas
} Font;

int hud_font_init(Font *font);
void hud_font_free(Font *font);
void hud_blit_rect(int x, int y, int w, int h, uint32_t color);
void hud_draw_char(const Font *font, int x, int y, char c, uint32_t color);
void hud_draw_text(const Font *font, int x, int y, const char *text, uint32_t color);
void hud_draw_text_clipped(const Font *font, int x, int y, const char *text,
                           int clip_x, int clip_y, int clip_width, int clip_height, uint32_t color);
void hud_draw_crosshair(uint32_t color);

#endif
