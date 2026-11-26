#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ronin.h"
#include "core/log.h"
#include "math/math.h"
#include "graphics/mesh.h"
#include "graphics/render.h"
#include "graphics/clip.h"
#include "graphics/hud.h"
#include "core/camera.h"
#include "core/entity.h"
#include "core/console.h"

#define COLOR_BLACK 0xFF000000
#define COLOR_WHITE 0xFFFFFFFF
#define COLOR_DEBUG_AABB 0xFF00FF00
#define COLOR_HOVER_AABB 0xFF00FF00
#define COLOR_SELECT_AABB 0xFF00CC00
#define COLOR_HIT_FLASH 0xFFFF0000
#define COLOR_PROJECTILE 0xFFFF4444
#define COLOR_DEBUG_RAY 0xFFFFFF00

#define MAX_PROJECTILES 32
#define PROJECTILE_SPEED 20.0f
#define PROJECTILE_LIFETIME 5.0f
#define PROJECTILE_HALF_SIZE 0.15f
#define HIT_FLASH_DURATION 0.5f

typedef struct
{
    Vec3 position;
    Vec3 direction;
    float lifetime;
    bool active;
} Projectile;

typedef enum
{
    MENU_MAIN = 0,
    MENU_SETTINGS,
} MenuState;

typedef struct
{
    bool *backface_cull;
    bool *frustum_cull;
    bool *wireframe;
    bool *debug_info;
    bool *draw_aabb;
    bool *debug_rays;
    bool *debug_tiles;
    float *fog_end;
    bool *vsync;
    bool *threaded;
    int *resolution_index;
} MenuData;

static void hud_draw_fps(const Font *font, float dt)
{
    static float smoothed_fps = -1.0f;

    float fps = (dt > 0.0001f) ? 1.0f / dt : 0.0f;
    if (smoothed_fps < 0.0f)
    {
        smoothed_fps = fps;
    }
    else
    {
        smoothed_fps = smoothed_fps * 0.95f + fps * 0.05f;
    }

    char buf[16];
    snprintf(buf, sizeof(buf), "FPS:%4.0f", smoothed_fps);

    int text_w = (int)strlen(buf) * FONT_GLYPH_W;

    // Dark background for readability
    hud_blit_rect(2, 2, text_w + 4, FONT_GLYPH_H + 4, 0xFF0A0A0A);

    // Drop shadow + text
    hud_draw_text(font, 5, 5, buf, 0xFF000000);
    hud_draw_text(font, 4, 4, buf, 0xFF00FF00);
}

static bool hud_button(const Font *font, int x, int y, int w, int h, const char *text, int mx, int my, bool clicked)
{
    bool hover = (mx >= x && mx < x + w && my >= y && my < y + h);
    uint32_t bg_color = hover ? 0xFF666666 : 0xFF333333;
    uint32_t text_col = hover ? 0xFFFFFFFF : 0xFFAAAAAA;
    uint32_t border_col = 0xFF888888;

    hud_blit_rect(x, y, w, h, bg_color);

    // Border
    for (int px = x; px < x + w; px++)
    {
        render_set_pixel(px, y, border_col);
        render_set_pixel(px, y + h - 1, border_col);
    }
    for (int py = y; py < y + h; py++)
    {
        render_set_pixel(x, py, border_col);
        render_set_pixel(x + w - 1, py, border_col);
    }

    int tw = (int)strlen(text) * FONT_GLYPH_W;
    int tx = x + (w - tw) / 2;
    int ty = y + (h - FONT_GLYPH_H) / 2;

    hud_draw_text(font, tx, ty, text, text_col);
    return hover && clicked;
}

// --- Clip-aware drawing for scrollable lists ---

static int g_clip_top = 0;
static int g_clip_bottom = DEFAULT_RENDER_HEIGHT;
static float settings_scroll = 0.0f;
static bool settings_input_blocked = false;

#define LIST_HEADER_H 16
#define LIST_TOGGLE_H 18
#define LIST_SLIDER_H 30
#define LIST_GAP 8

static void blit_clipped(int x, int y, int w, int h, uint32_t color)
{
    int y0 = y < g_clip_top ? g_clip_top : y;
    int y1 = (y + h) > g_clip_bottom ? g_clip_bottom : (y + h);
    for (int py = y0; py < y1; py++)
        for (int px = x; px < x + w; px++)
            render_set_pixel(px, py, color);
}

static void text_clipped(const Font *font, int x, int y, const char *text, uint32_t color)
{
    if (y + FONT_GLYPH_H <= g_clip_top || y >= g_clip_bottom)
        return;

    int cursor_x = x;
    for (int i = 0; text[i] != '\0'; i++)
    {
        char c = text[i];
        if (c < FONT_FIRST_CHAR || c > FONT_LAST_CHAR)
        {
            cursor_x += FONT_GLYPH_W;
            continue;
        }
        int index = c - FONT_FIRST_CHAR;
        int col = index % font->cols;
        int row = index / font->cols;
        int ox = col * FONT_GLYPH_W;
        int oy = row * FONT_GLYPH_H;

        for (int py = 0; py < FONT_GLYPH_H; py++)
        {
            if (y + py < g_clip_top || y + py >= g_clip_bottom)
                continue;
            for (int px = 0; px < FONT_GLYPH_W; px++)
            {
                uint32_t ap = font->atlas.pixels[(oy + py) * font->atlas.width + (ox + px)];
                if (ap & 0x00FFFFFF)
                    render_set_pixel(cursor_x + px, y + py, color);
            }
        }
        cursor_x += FONT_GLYPH_W;
    }
}

static void draw_list_header(const Font *font, int x, int *y, int w, const char *text)
{
    int iy = *y;
    *y += LIST_HEADER_H;
    blit_clipped(x, iy, w, LIST_HEADER_H, 0xFF181818);
    text_clipped(font, x + 6, iy + 4, text, 0xFFDDAA00);
    blit_clipped(x + 4, iy + LIST_HEADER_H - 1, w - 8, 1, 0xFF444444);
}

static void draw_list_toggle(const Font *font, int x, int *y, int w,
                             const char *label, bool *value,
                             int mx, int my, bool clicked)
{
    int iy = *y;
    *y += LIST_TOGGLE_H;
    if (!value)
        return;

    bool vis = (iy + LIST_TOGGLE_H > g_clip_top && iy < g_clip_bottom);
    bool hover = vis && (mx >= x && mx < x + w && my >= iy && my < iy + LIST_TOGGLE_H);

    if (hover && clicked)
        *value = !(*value);

    blit_clipped(x, iy, w, LIST_TOGGLE_H, hover ? 0xFF2A2A2A : 0xFF1E1E1E);

    // Checkbox
    int cb = 10;
    int cbx = x + 8;
    int cby = iy + (LIST_TOGGLE_H - cb) / 2;
    blit_clipped(cbx, cby, cb, cb, 0xFF0A0A0A);
    blit_clipped(cbx, cby, cb, 1, 0xFF555555);
    blit_clipped(cbx, cby + cb - 1, cb, 1, 0xFF555555);
    blit_clipped(cbx, cby, 1, cb, 0xFF555555);
    blit_clipped(cbx + cb - 1, cby, 1, cb, 0xFF555555);
    if (*value)
        blit_clipped(cbx + 2, cby + 2, cb - 4, cb - 4, 0xFF00CC00);

    uint32_t tc = hover ? 0xFFFFFFFF : 0xFFCCCCCC;
    text_clipped(font, cbx + cb + 6, iy + (LIST_TOGGLE_H - FONT_GLYPH_H) / 2, label, tc);
}

#define LIST_DROPDOWN_H 18

static void draw_list_dropdown(const Font *font, int x, int *y, int w,
                               const char *label, int *index,
                               const char **options, int option_count,
                               int mx, int my, bool clicked)
{
    int iy = *y;
    *y += LIST_DROPDOWN_H;
    if (!index)
        return;

    bool vis = (iy + LIST_DROPDOWN_H > g_clip_top && iy < g_clip_bottom);
    bool hover = vis && (mx >= x && mx < x + w && my >= iy && my < iy + LIST_DROPDOWN_H);

    if (hover && clicked)
    {
        *index = (*index + 1) % option_count;
    }

    blit_clipped(x, iy, w, LIST_DROPDOWN_H, hover ? 0xFF2A2A2A : 0xFF1E1E1E);

    uint32_t tc = hover ? 0xFFFFFFFF : 0xFFCCCCCC;
    text_clipped(font, x + 8, iy + (LIST_DROPDOWN_H - FONT_GLYPH_H) / 2, label, tc);

    // Draw current value right-aligned with arrow indicators
    const char *val = (*index >= 0 && *index < option_count) ? options[*index] : "???";
    char buf[32];
    snprintf(buf, sizeof(buf), "< %s >", val);
    int vw = (int)strlen(buf) * FONT_GLYPH_W;
    text_clipped(font, x + w - vw - 8, iy + (LIST_DROPDOWN_H - FONT_GLYPH_H) / 2,
                 buf, hover ? 0xFF00FF00 : 0xFF88CC88);
}

static void draw_list_slider(const Font *font, int x, int *y, int w,
                             const char *label, float *value,
                             float vmin, float vmax,
                             int mx, int my, bool mouse_down)
{
    int iy = *y;
    *y += LIST_SLIDER_H;
    if (!value)
        return;

    bool vis = (iy + LIST_SLIDER_H > g_clip_top && iy < g_clip_bottom);
    bool hover = vis && (mx >= x && mx < x + w && my >= iy && my < iy + LIST_SLIDER_H);

    blit_clipped(x, iy, w, LIST_SLIDER_H, hover ? 0xFF2A2A2A : 0xFF1E1E1E);

    uint32_t tc = hover ? 0xFFFFFFFF : 0xFFCCCCCC;
    text_clipped(font, x + 8, iy + 2, label, tc);

    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), "%.0f", *value);
    int vw = (int)strlen(vbuf) * FONT_GLYPH_W;
    text_clipped(font, x + w - vw - 8, iy + 2, vbuf, tc);

    // Slider track
    int bar_x = x + 8;
    int bar_y = iy + 14;
    int bar_w = w - 16;
    int bar_h = 12;

    if (mouse_down && vis && mx >= bar_x && mx < bar_x + bar_w &&
        my >= iy && my < iy + LIST_SLIDER_H)
    {
        float t = (float)(mx - bar_x) / (float)bar_w;
        if (t < 0)
            t = 0;
        if (t > 1)
            t = 1;
        *value = vmin + t * (vmax - vmin);
    }

    blit_clipped(bar_x, bar_y + bar_h / 2 - 2, bar_w, 4, 0xFF333333);

    float norm = (*value - vmin) / (vmax - vmin);
    int fill_w = (int)(norm * bar_w);
    blit_clipped(bar_x, bar_y + bar_h / 2 - 2, fill_w, 4, 0xFF44AA44);

    // Handle
    int hw = 6;
    int hx = bar_x + fill_w - hw / 2;
    if (hx < bar_x)
        hx = bar_x;
    if (hx > bar_x + bar_w - hw)
        hx = bar_x + bar_w - hw;
    blit_clipped(hx, bar_y + 1, hw, bar_h - 2, hover ? 0xFFFFFFFF : 0xFFBBBBBB);
}

static int hud_draw_pause_menu(const Font *font, int mx, int my, bool clicked, bool mouse_down, int scroll_delta, MenuState *state, MenuData *data)
{
    // Dim overlay
    for (int py = 0; py < RENDER_HEIGHT; py++)
        for (int px = 0; px < RENDER_WIDTH; px++)
            if ((px + py) % 2 == 0)
                render_set_pixel(px, py, 0xFF000000);

    int cx = RENDER_WIDTH / 2;
    int cy = RENDER_HEIGHT / 2;
    int btn_w = 120;
    int btn_h = 20;
    int spacing = 6;

    if (*state == MENU_MAIN)
    {
        hud_draw_text(font, cx - (6 * FONT_GLYPH_W) / 2, cy - 60, "PAUSED", 0xFFFFFFFF);
        int start_y = cy - 20;

        if (hud_button(font, cx - btn_w / 2, start_y, btn_w, btn_h, "RESUME", mx, my, clicked))
            return 1;
        start_y += btn_h + spacing;

        if (hud_button(font, cx - btn_w / 2, start_y, btn_w, btn_h, "SETTINGS", mx, my, clicked))
        {
            *state = MENU_SETTINGS;
            settings_scroll = 0.0f;
            settings_input_blocked = true;
        }
        start_y += btn_h + spacing;

        if (hud_button(font, cx - btn_w / 2, start_y, btn_w, btn_h, "CONSOLE", mx, my, clicked))
            return 2;
        start_y += btn_h + spacing;

        if (hud_button(font, cx - btn_w / 2, start_y, btn_w, btn_h, "QUIT", mx, my, clicked))
            return 3;
    }
    else if (*state == MENU_SETTINGS)
    {
        if (settings_input_blocked)
        {
            if (!mouse_down)
                settings_input_blocked = false;
            clicked = false;
            mouse_down = false;
        }

        // --- Scrollable settings panel ---
        int panel_w = 230;
        int panel_h = 200;
        int panel_x = cx - panel_w / 2;
        int panel_y = cy - panel_h / 2;

        // Panel background + border
        hud_blit_rect(panel_x, panel_y, panel_w, panel_h, 0xFF111111);
        uint32_t brd = 0xFF444444;
        for (int px = panel_x; px < panel_x + panel_w; px++)
        {
            render_set_pixel(px, panel_y, brd);
            render_set_pixel(px, panel_y + panel_h - 1, brd);
        }
        for (int py = panel_y; py < panel_y + panel_h; py++)
        {
            render_set_pixel(panel_x, py, brd);
            render_set_pixel(panel_x + panel_w - 1, py, brd);
        }

        // Title
        const char *title = "SETTINGS";
        int tw = (int)strlen(title) * FONT_GLYPH_W;
        hud_draw_text(font, panel_x + (panel_w - tw) / 2, panel_y + 4, title, 0xFFFFFFFF);

        // Separator below title
        hud_blit_rect(panel_x + 4, panel_y + 15, panel_w - 8, 1, 0xFF333333);

        // List area dimensions
        int sb_w = 8;
        int list_x = panel_x + 4;
        int list_y = panel_y + 18;
        int list_w = panel_w - 12 - sb_w;
        int list_h = panel_h - 46;

        // Scrollbar area
        int sb_x = panel_x + panel_w - sb_w - 4;
        int sb_y = list_y;
        int sb_h = list_h;

        // Calculate total content height
        int content_h = LIST_HEADER_H + LIST_TOGGLE_H * 3 + LIST_SLIDER_H + LIST_GAP + LIST_HEADER_H + LIST_TOGGLE_H * 2 + LIST_DROPDOWN_H + LIST_GAP + LIST_HEADER_H + LIST_TOGGLE_H * 4;

        float max_scroll = (float)(content_h - list_h);
        if (max_scroll < 0)
            max_scroll = 0;

        // Apply scroll input
        settings_scroll -= scroll_delta * LIST_TOGGLE_H;
        if (settings_scroll < 0)
            settings_scroll = 0;
        if (settings_scroll > max_scroll)
            settings_scroll = max_scroll;

        // Set clip region
        g_clip_top = list_y;
        g_clip_bottom = list_y + list_h;

        // List background
        hud_blit_rect(list_x, list_y, list_w, list_h, 0xFF161616);

        int iy = list_y - (int)settings_scroll;

        // --- GRAPHICS ---
        draw_list_header(font, list_x, &iy, list_w, "GRAPHICS");
        draw_list_toggle(font, list_x, &iy, list_w, "Frustum Culling", data->frustum_cull, mx, my, clicked);
        draw_list_toggle(font, list_x, &iy, list_w, "Backface Culling", data->backface_cull, mx, my, clicked);
        draw_list_toggle(font, list_x, &iy, list_w, "Wireframe", data->wireframe, mx, my, clicked);
        if (data->fog_end)
            draw_list_slider(font, list_x, &iy, list_w, "Fog Distance", data->fog_end, 50.0f, 1000.0f, mx, my, mouse_down);
        iy += LIST_GAP;

        // --- VIDEO ---
        draw_list_header(font, list_x, &iy, list_w, "VIDEO");
        draw_list_toggle(font, list_x, &iy, list_w, "VSync", data->vsync, mx, my, clicked);
        draw_list_toggle(font, list_x, &iy, list_w, "Multithreading", data->threaded, mx, my, clicked);
        {
            static const char *res_labels[] = {"320x240", "640x480", "800x600"};
            draw_list_dropdown(font, list_x, &iy, list_w, "Resolution",
                               data->resolution_index, res_labels, 3, mx, my, clicked);
        }
        iy += LIST_GAP;

        // --- DEBUG ---
        draw_list_header(font, list_x, &iy, list_w, "DEBUG");
        draw_list_toggle(font, list_x, &iy, list_w, "HUD Info", data->debug_info, mx, my, clicked);
        draw_list_toggle(font, list_x, &iy, list_w, "Draw AABBs", data->draw_aabb, mx, my, clicked);
        draw_list_toggle(font, list_x, &iy, list_w, "Debug Rays", data->debug_rays, mx, my, clicked);
        draw_list_toggle(font, list_x, &iy, list_w, "Debug Tiles", data->debug_tiles, mx, my, clicked);

        // Reset clip
        g_clip_top = 0;
        g_clip_bottom = RENDER_HEIGHT;

        // --- Scrollbar ---
        if (content_h > list_h)
        {
            // Track
            hud_blit_rect(sb_x, sb_y, sb_w, sb_h, 0xFF222222);

            // Thumb
            float thumb_ratio = (float)list_h / (float)content_h;
            int thumb_h = (int)(sb_h * thumb_ratio);
            if (thumb_h < 12)
                thumb_h = 12;

            float scroll_ratio = (max_scroll > 0) ? settings_scroll / max_scroll : 0;
            int thumb_y = sb_y + (int)(scroll_ratio * (sb_h - thumb_h));

            bool sb_hover = (mx >= sb_x && mx < sb_x + sb_w &&
                             my >= sb_y && my < sb_y + sb_h);
            hud_blit_rect(sb_x + 1, thumb_y + 1, sb_w - 2, thumb_h - 2,
                          sb_hover ? 0xFF999999 : 0xFF666666);

            // Click/drag on track
            if (mouse_down && sb_hover)
            {
                float click_pos = (float)(my - sb_y - thumb_h / 2) / (float)(sb_h - thumb_h);
                if (click_pos < 0)
                    click_pos = 0;
                if (click_pos > 1)
                    click_pos = 1;
                settings_scroll = click_pos * max_scroll;
            }
        }

        // Separator above back button
        int back_y = panel_y + panel_h - 24;
        hud_blit_rect(panel_x + 4, back_y - 4, panel_w - 8, 1, 0xFF333333);

        if (hud_button(font, cx - btn_w / 2, back_y, btn_w, btn_h, "BACK", mx, my, clicked))
            *state = MENU_MAIN;
    }

    return 0;
}

static void hud_draw_cull_stats(const Font *font, const RenderStats *stats, int total_entities)
{
    // Line 1: visible entities
    char buf1[32];
    int visible = total_entities - stats->entities_culled;
    snprintf(buf1, sizeof(buf1), "ENT:%d/%d", visible, total_entities);

    // Line 2: triangles drawn / backface-culled
    char buf2[32];
    snprintf(buf2, sizeof(buf2), "TRI:%d BF:%d", stats->triangles_drawn, stats->backface_culled);

    // Line 3: clip-skipped triangles (trivially accepted)
    char buf3[32];
    snprintf(buf3, sizeof(buf3), "CL:%d skip", stats->clip_trivial);

    // Line 4: chunk stats (only shown when chunks are active)
    char buf4[32];
    int num_lines = 3;
    if (stats->chunks_total > 0)
    {
        int ch_visible = stats->chunks_total - stats->chunks_culled;
        snprintf(buf4, sizeof(buf4), "CHK:%d/%d", ch_visible, stats->chunks_total);
        num_lines = 4;
    }

    int len1 = (int)strlen(buf1) * FONT_GLYPH_W;
    int len2 = (int)strlen(buf2) * FONT_GLYPH_W;
    int len3 = (int)strlen(buf3) * FONT_GLYPH_W;
    int text_w = len1 > len2 ? len1 : len2;
    if (len3 > text_w)
        text_w = len3;
    if (num_lines == 4)
    {
        int len4 = (int)strlen(buf4) * FONT_GLYPH_W;
        if (len4 > text_w)
            text_w = len4;
    }
    int x = RENDER_WIDTH - text_w - 6;
    int y = 2;
    int line_h = FONT_GLYPH_H + 2;

    hud_blit_rect(x - 2, y, text_w + 4, line_h * num_lines + 4, 0xFF0A0A0A);

    hud_draw_text(font, x + 1, y + 3, buf1, 0xFF000000);
    hud_draw_text(font, x, y + 2, buf1, 0xFF00CCFF);

    hud_draw_text(font, x + 1, y + 3 + line_h, buf2, 0xFF000000);
    hud_draw_text(font, x, y + 2 + line_h, buf2, 0xFF00CCFF);

    hud_draw_text(font, x + 1, y + 3 + line_h * 2, buf3, 0xFF000000);
    hud_draw_text(font, x, y + 2 + line_h * 2, buf3, 0xFF00CCFF);

    if (num_lines == 4)
    {
        hud_draw_text(font, x + 1, y + 3 + line_h * 3, buf4, 0xFF000000);
        hud_draw_text(font, x, y + 2 + line_h * 3, buf4, 0xFF88FF88);
    }
}

static void game_set_state(GameState *state, GameState next_state) {
    *state = next_state;
    // Text input enables compositor input methods; only the console needs it.
    if (next_state == GAME_STATE_CONSOLE) {
        SDL_StartTextInput();
    } else {
        SDL_StopTextInput();
    }
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    RoninEngineConfiguration config = roninGetDefaultEngineConfiguration();
    config.windowTitle = "Software Renderer";
    RoninEngine *engine = roninCreateEngine(&config);
    if (!engine)
        return 1;

    Scene *scene = roninGetScene(engine);
    Camera *camera = roninGetCamera(engine);

    roninSetFogConfiguration(engine, (RoninFogConfiguration){
        .enabled = true, .startDistance = 50.0f, .endDistance = 500.0f, .color = 0xFF808080});
    roninSetSkyboxColors(engine, 0xFF202050, 0xFF808080);

    // Floor tiles (textured, static - vertices in world space)
    Mesh floor_tiles[MAX_FLOOR_TILES];
    int floor_tile_count = mesh_generate_floor(floor_tiles);

    RoninTexture *floor_texture = roninCreateCheckerboardTexture(engine, 64, 8, 0xFFFF69B4, 0xFF808080);
    if (!floor_texture)
    {
        roninDestroyEngine(engine);
        return 1;
    }

    for (int i = 0; i < floor_tile_count; i++)
    {
        int idx = scene_add_mesh(scene, &floor_tiles[i], (Vec3){0, 0, 0}, 1.0f);
        if (idx < 0)
        {
            roninDestroyEngine(engine);
            return 1;
        }
        RoninEntityId tile = scene->entities[idx].id;
        roninSetEntityTexture(engine, tile, floor_texture, 0.5f);
        roninSetEntityPickable(engine, tile, false);
    }

    Mesh cube_mesh = mesh_cube();
    cube_mesh.bounds = aabb_from_vertices(cube_mesh.vertices, cube_mesh.vertex_count);

    float margin = 2.0f;
    float half_floor = FLOOR_TOTAL_SIZE / 2.0f - margin;
    float cube_y = 1.1f;

    Vec3 cube_positions[4] = {
        {-half_floor, cube_y, -half_floor},
        {half_floor, cube_y, -half_floor},
        {-half_floor, cube_y, half_floor},
        {half_floor, cube_y, half_floor}};

    RoninEntityId cubes[4];
    for (int i = 0; i < 4; i++)
    {
        int index = scene_add_mesh(scene, &cube_mesh, cube_positions[i], 1.0f);
        if (index < 0)
        {
            roninDestroyEngine(engine);
            return 1;
        }
        cubes[i] = scene->entities[index].id;
        roninSetEntityRotationSpeed(engine, cubes[i], (Vec3){0, 0.8f, 0});
    }

    // Teapot (loaded OBJ)
    Font hud_font;

    if (hud_font_init(&hud_font) != 0)
    {
        LOG_ERROR("Failed to initialize HUD font");
        roninDestroyEngine(engine);
        return 1;
    }

    RoninModel *teapot = roninLoadModelFromFile(engine, "assets/utah_teapot.obj");
    if (!teapot)
    {
        LOG_ERROR("Failed to load teapot model");
        hud_font_free(&hud_font);
        roninDestroyEngine(engine);
        return 1;
    }

    RoninEntityId teapot_entity = roninCreateEntityFromModel(engine, teapot, (Vec3){3.0f, 0.0f, -3.0f}, 0.4f);
    if (!teapot_entity)
    {
        hud_font_free(&hud_font);
        roninDestroyEngine(engine);
        return 1;
    }
    roninSetEntityRotationSpeed(engine, teapot_entity, (Vec3){0, 0.8f, 0});

    LOG_INFO("Scene populated: %d entities", scene->count);

    roninSetCameraPosition(engine, (Vec3){0, 2, 0});

    // Register cube colliders from entity AABBs
    for (int i = 0; i < 4; i++)
    {
        AABB bounds;
        if (roninGetEntityBounds(engine, cubes[i], &bounds))
            camera_add_collider(camera, bounds);
    }

    // Floor boundary walls
    float floor_half = FLOOR_TOTAL_SIZE / 2.0f;
    float wall_thick = 0.5f;
    camera_add_collider(camera, (AABB){
                                     .min = {-floor_half, -1, -floor_half - wall_thick},
                                     .max = {floor_half, 10, -floor_half}});
    camera_add_collider(camera, (AABB){
                                     .min = {-floor_half, -1, floor_half},
                                     .max = {floor_half, 10, floor_half + wall_thick}});
    camera_add_collider(camera, (AABB){
                                     .min = {-floor_half - wall_thick, -1, -floor_half},
                                     .max = {-floor_half, 10, floor_half}});
    camera_add_collider(camera, (AABB){
                                     .min = {floor_half, -1, -floor_half},
                                     .max = {floor_half + wall_thick, 10, floor_half}});

    // Teapot collider
    AABB teapot_bounds;
    if (roninGetEntityBounds(engine, teapot_entity, &teapot_bounds))
        camera_add_collider(camera, teapot_bounds);

    LOG_INFO("Registered %d colliders", camera->collider_count);

    // Game state machine
    GameState game_state;
    game_set_state(&game_state, GAME_STATE_PLAYING);
    Console console;
    console_init(&console);
    console_log(&console, "Engine console ready. Type 'help'.");

    int selected_entity = -1;
    static char current_map_path[256] = {0};

    bool debug_aabb = false;
    int resolution_index = 1; // 0=320x240, 1=640x480, 2=800x600

    float hit_timers[MAX_ENTITIES] = {0};
    CommandContext cmd_ctx;
    cmd_ctx.hit_timers = hit_timers;
    cmd_ctx.scene = scene;
    cmd_ctx.camera = camera;
    cmd_ctx.teapot = teapot;
    cmd_ctx.cube_mesh = &cube_mesh;
    cmd_ctx.engine = engine;
    cmd_ctx.current_map_path = current_map_path;
    cmd_ctx.state = &game_state;
    cmd_ctx.selected_entity = &selected_entity;
    cmd_ctx.debug_aabb = &debug_aabb;

    bool shoot_requested = false;
    bool select_requested = false;

    int hovered_entity = -1;

    Projectile projectiles[MAX_PROJECTILES] = {0};

    // Debug ray visualization
    Vec3 debug_ray_start = {0, 0, 0};
    Vec3 debug_ray_end = {0, 0, 0};
    float debug_ray_timer = 0;

    bool frustum_culling = true;
    MenuState menu_state = MENU_MAIN;
    bool mouse_down = false;
    int menu_scroll_delta = 0;

    roninSetRelativeMouseModeEnabled(engine, true);
    LOG_INFO("Entering main loop (WASD + Mouse, ESC=Pause, ~=Console)");

    while (roninIsWindowOpen(engine))
    {
        roninBeginFrame(engine);
        float dt = roninGetFrameDeltaTime(engine);

        bool menu_clicked = false;
        menu_scroll_delta = 0;
        SDL_Event event;
        while (roninPollInputEvent(engine, &event))
        {
            if (!roninIsWindowOpen(engine))
                break;

            if (event.type == SDL_DROPFILE || event.type == SDL_DROPTEXT)
                SDL_free(event.drop.file);
#if SDL_VERSION_ATLEAST(2, 0, 22)
            if (event.type == SDL_TEXTEDITING_EXT)
                SDL_free(event.editExt.text);
#endif

            // --- Console mode input ---
            if (game_state == GAME_STATE_CONSOLE)
            {
                if (event.type == SDL_KEYDOWN)
                {
                    SDL_Keycode key = event.key.keysym.sym;
                    if (key == SDLK_BACKQUOTE)
                    {
                        game_set_state(&game_state, GAME_STATE_PLAYING);
                        roninSetRelativeMouseModeEnabled(engine, true);
                        LOG_INFO("Console closed");
                    }
                    else if (key == SDLK_ESCAPE)
                    {
                        game_set_state(&game_state, GAME_STATE_PAUSED);
                    }
                    else if (key == SDLK_RETURN)
                    {
                        cmd_ctx.resolution_width = 0;
                        console_execute(&console, &cmd_ctx);
                        if (cmd_ctx.resolution_width > 0)
                        {
                            int w = cmd_ctx.resolution_width;
                            int h = cmd_ctx.resolution_height;
                            if (roninSetRenderResolution(engine, w, h))
                                console_log(&console, "Resolution: %dx%d", w, h);
                            else
                                console_log(&console, "Resolution change to %dx%d failed", w, h);
                        }
                        game_set_state(&game_state, game_state);
                    }
                    else if (key == SDLK_BACKSPACE)
                    {
                        console_pop_char(&console);
                    }
                    else if (key == SDLK_PAGEUP || key == SDLK_UP)
                    {
                        console_scroll(&console, 1);
                    }
                    else if (key == SDLK_PAGEDOWN || key == SDLK_DOWN)
                    {
                        console_scroll(&console, -1);
                    }
                }
                else if (event.type == SDL_TEXTINPUT)
                {
                    // Filter out backtick from text input
                    char c = event.text.text[0];
                    if (c != '`' && c != '~')
                    {
                        console_push_char(&console, c);
                    }
                }
                continue;
            }

            // --- Paused mode input ---
            if (game_state == GAME_STATE_PAUSED)
            {
                if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT)
                {
                    menu_clicked = true;
                    mouse_down = true;
                }
                else if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT)
                {
                    mouse_down = false;
                }
                else if (event.type == SDL_MOUSEWHEEL)
                {
                    menu_scroll_delta += event.wheel.y;
                }

                if (event.type == SDL_KEYDOWN)
                {
                    SDL_Keycode key = event.key.keysym.sym;
                    if (key == SDLK_ESCAPE)
                    {
                        if (menu_state == MENU_MAIN)
                        {
                            game_set_state(&game_state, GAME_STATE_PLAYING);
                            roninSetRelativeMouseModeEnabled(engine, true);
                            LOG_INFO("Resumed");
                        }
                        else
                        {
                            menu_state = MENU_MAIN;
                        }
                    }
                    else if (key == SDLK_BACKQUOTE)
                    {
                        game_set_state(&game_state, GAME_STATE_CONSOLE);
                        LOG_INFO("Console opened from pause");
                    }
                    else if (key == SDLK_q)
                    {
                        roninRequestWindowClose(engine);
                    }
                }
                continue;
            }

            // --- Playing mode input ---
            if (event.type == SDL_KEYDOWN)
            {
                switch (event.key.keysym.sym)
                {
                case SDLK_ESCAPE:
                    game_set_state(&game_state, GAME_STATE_PAUSED);
                    roninSetRelativeMouseModeEnabled(engine, false);
                    LOG_INFO("Paused");
                    break;
                case SDLK_BACKQUOTE:
                    game_set_state(&game_state, GAME_STATE_CONSOLE);
                    roninSetRelativeMouseModeEnabled(engine, false);
                    LOG_INFO("Console opened");
                    break;
                case SDLK_b:
                    debug_aabb = !debug_aabb;
                    break;
                }
            }
            if (event.type == SDL_MOUSEMOTION)
            {
                float delta_yaw = event.motion.xrel * CAMERA_SENSITIVITY;
                float delta_pitch = -event.motion.yrel * CAMERA_SENSITIVITY;
                roninRotateCamera(engine, delta_yaw, delta_pitch);
            }
            if (event.type == SDL_MOUSEBUTTONDOWN)
            {
                if (event.button.button == SDL_BUTTON_LEFT)
                    shoot_requested = true;
                else if (event.button.button == SDL_BUTTON_RIGHT)
                    select_requested = true;
            }
        }

        if (!roninIsWindowOpen(engine))
            break;

        // --- Update (only while playing) ---
        if (game_state == GAME_STATE_PLAYING)
        {
            // Poll held controls after events have updated SDL's keyboard state.
            float current_speed = camera->fly_mode ? camera->fly_speed : CAMERA_WALK_SPEED;
            if (roninIsKeyDown(engine, SDL_SCANCODE_LSHIFT) || roninIsKeyDown(engine, SDL_SCANCODE_RSHIFT))
                current_speed *= 2.0f;

            float move_speed = current_speed * dt;
            Vec3 move_delta = {0, 0, 0};
            if (roninIsKeyDown(engine, SDL_SCANCODE_W))
                move_delta = vec3_add(move_delta, vec3_mul(camera->direction, move_speed));
            if (roninIsKeyDown(engine, SDL_SCANCODE_S))
                move_delta = vec3_add(move_delta, vec3_mul(camera->direction, -move_speed));
            if (roninIsKeyDown(engine, SDL_SCANCODE_A))
                move_delta = vec3_sub(move_delta, vec3_mul(camera->right, move_speed));
            if (roninIsKeyDown(engine, SDL_SCANCODE_D))
                move_delta = vec3_add(move_delta, vec3_mul(camera->right, move_speed));

            if (move_delta.x != 0 || move_delta.y != 0 || move_delta.z != 0)
                roninMoveCameraWithCollision(engine, move_delta);

            // Apply gravity and handle jumping
            camera_apply_gravity(camera, dt);
            if (roninIsKeyDown(engine, SDL_SCANCODE_SPACE))
                camera_jump(camera);

            roninUpdateScene(engine, dt);
            for (int i = 0; i < scene->count; i++)
            {
                if (scene->entities[i].active && hit_timers[i] > 0)
                    hit_timers[i] -= dt;
            }

            // Projectile movement and collision
            for (int i = 0; i < MAX_PROJECTILES; i++)
            {
                Projectile *p = &projectiles[i];
                if (!p->active)
                    continue;

                p->lifetime -= dt;
                if (p->lifetime <= 0)
                {
                    p->active = false;
                    continue;
                }

                p->position = vec3_add(p->position,
                                       vec3_mul(p->direction, PROJECTILE_SPEED * dt));

                // Check collision against pickable entities
                AABB pbox = aabb_from_center_size(p->position,
                                                  (Vec3){PROJECTILE_HALF_SIZE, PROJECTILE_HALF_SIZE, PROJECTILE_HALF_SIZE});

                for (int j = 0; j < scene->count; j++)
                {
                    Entity *ent = &scene->entities[j];
                    if (!ent->active || !ent->pickable)
                        continue;

                    AABB ent_box = entity_get_world_aabb(ent);
                    if (aabb_overlap(pbox, ent_box))
                    {
                        p->active = false;
                        hit_timers[j] = HIT_FLASH_DURATION;
                        LOG_INFO("Projectile hit entity %d!", j);
                        console_log(&console, "Hit entity %d!", j);
                        break;
                    }
                }
            }

            if (debug_ray_timer > 0)
                debug_ray_timer -= dt;
        }

        // --- Render (always) ---
        Mat4 vp = roninGetViewProjectionMatrix(engine);
        int render_width, render_height;
        roninGetRenderResolution(engine, &render_width, &render_height);
        Ray center_ray = roninGetScreenRay(engine, render_width / 2, render_height / 2);

        // Hover detection and queued actions (only while playing)
        if (game_state == GAME_STATE_PLAYING)
        {
            // The demo console identifies entities by numeric scene slot.
            hovered_entity = scene_ray_pick(scene, center_ray, NULL);

            if (shoot_requested)
            {
                // Find a free projectile slot
                for (int i = 0; i < MAX_PROJECTILES; i++)
                {
                    if (!projectiles[i].active)
                    {
                        projectiles[i].position = vec3_add(camera->position,
                                                           vec3_mul(center_ray.direction, 0.5f));
                        projectiles[i].direction = center_ray.direction;
                        projectiles[i].lifetime = PROJECTILE_LIFETIME;
                        projectiles[i].active = true;
                        LOG_INFO("Projectile fired");
                        break;
                    }
                }

                if (console.debug_rays)
                {
                    debug_ray_start = camera->position;
                    debug_ray_end = vec3_add(camera->position,
                                             vec3_mul(center_ray.direction, 50.0f));
                    debug_ray_timer = 3.0f;
                }
                shoot_requested = false;
            }

            if (select_requested)
            {
                if (hovered_entity >= 0)
                {
                    selected_entity = hovered_entity;
                    LOG_INFO("Selected entity %d", hovered_entity);
                    console_log(&console, "Selected entity %d", hovered_entity);
                }
                else
                {
                    selected_entity = -1;
                }

                if (console.debug_rays)
                {
                    debug_ray_start = camera->position;
                    debug_ray_end = vec3_add(camera->position,
                                             vec3_mul(center_ray.direction, 50.0f));
                    debug_ray_timer = 3.0f;
                }
                select_requested = false;
            }
        }
        else
        {
            hovered_entity = -1;
        }

        roninSetFrustumCullingEnabled(engine, frustum_culling);
        roninSetBackfaceCullingEnabled(engine, console.backface_cull);
        roninSetWireframeEnabled(engine, console.wireframe);
        roninRenderScene(engine);
        RenderStats render_stats = roninGetRenderingStatistics(engine);
        if (roninIsMultithreadingEnabled(engine) && console.debug_tiles)
            render_draw_tile_debug();

        if (debug_aabb)
        {
            for (int i = 0; i < camera->collider_count; i++)
            {
                render_draw_aabb(camera->colliders[i], vp, COLOR_DEBUG_AABB);
            }
        }

        if (hovered_entity >= 0)
        {
            AABB box = entity_get_world_aabb(&scene->entities[hovered_entity]);
            render_draw_aabb(box, vp, COLOR_HOVER_AABB);
        }

        // Selection highlight (darker green, persistent until deselected)
        if (selected_entity >= 0 && selected_entity < scene->count &&
            selected_entity != hovered_entity)
        {
            AABB box = entity_get_world_aabb(&scene->entities[selected_entity]);
            render_draw_aabb(box, vp, COLOR_SELECT_AABB);
        }

        for (int i = 0; i < scene->count; i++)
        {
            if (scene->entities[i].active && hit_timers[i] > 0)
            {
                AABB box = entity_get_world_aabb(&scene->entities[i]);
                render_draw_aabb(box, vp, COLOR_HIT_FLASH);
            }
        }

        for (int i = 0; i < MAX_PROJECTILES; i++)
        {
            if (!projectiles[i].active)
                continue;

            AABB pbox = aabb_from_center_size(projectiles[i].position,
                                              (Vec3){PROJECTILE_HALF_SIZE, PROJECTILE_HALF_SIZE, PROJECTILE_HALF_SIZE});
            render_draw_aabb(pbox, vp, COLOR_PROJECTILE);

            // Draw a bright center dot for visibility at distance
            Vec4 cc = mat4_mul_vec4(vp,
                                    vec4_from_vec3(projectiles[i].position, 1.0f));
            if (cc.w > 0.1f)
            {
                ProjectedVertex pv = render_project_vertex(cc);
                int px = (int)pv.screen.x;
                int py = (int)pv.screen.y;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++)
                        render_set_pixel(px + dx, py + dy, 0xFFFF0000);
            }
        }

        // Debug ray visualization
        if (console.debug_rays && debug_ray_timer > 0)
        {
            render_draw_3d_line(debug_ray_start, debug_ray_end, vp, COLOR_DEBUG_RAY);
        }

        // --- HUD overlays ---
        hud_draw_crosshair(0xFFFFFFFF);
        if (console.show_debug)
        {
            hud_draw_fps(&hud_font, dt);
            hud_draw_cull_stats(&hud_font, &render_stats, scene->count);
        }

        int old_res_index = resolution_index;
        if (game_state == GAME_STATE_PAUSED)
        {
            int mx, my, window_width, window_height;
            roninGetMousePosition(engine, &mx, &my);
            roninGetWindowSize(engine, &window_width, &window_height);
            int rmx = window_width > 0 ? (int)(mx * ((float)render_width / window_width)) : 0;
            int rmy = window_height > 0 ? (int)(my * ((float)render_height / window_height)) : 0;

            RoninFogConfiguration fog = roninGetFogConfiguration(engine);
            bool vsync_enabled = roninIsVerticalSyncEnabled(engine);
            bool threaded_enabled = roninIsMultithreadingEnabled(engine);

            MenuData menu_data;
            menu_data.backface_cull = &console.backface_cull;
            menu_data.frustum_cull = &frustum_culling;
            menu_data.wireframe = &console.wireframe;
            menu_data.debug_info = &console.show_debug;
            menu_data.draw_aabb = &debug_aabb;
            menu_data.debug_rays = &console.debug_rays;
            menu_data.debug_tiles = &console.debug_tiles;
            menu_data.fog_end = &fog.endDistance;
            menu_data.vsync = &vsync_enabled;
            menu_data.threaded = &threaded_enabled;
            menu_data.resolution_index = &resolution_index;

            bool old_vsync = vsync_enabled;
            bool old_threaded = threaded_enabled;
            int action = hud_draw_pause_menu(&hud_font, rmx, rmy, menu_clicked, mouse_down, menu_scroll_delta, &menu_state, &menu_data);

            if (old_vsync != vsync_enabled)
                roninSetVerticalSyncEnabled(engine, vsync_enabled);
            if (old_threaded != threaded_enabled)
                roninSetMultithreadingEnabled(engine, threaded_enabled);
            roninSetFogConfiguration(engine, fog);

            if (action == 1) // Resume
            {
                game_set_state(&game_state, GAME_STATE_PLAYING);
                roninSetRelativeMouseModeEnabled(engine, true);
                menu_state = MENU_MAIN;
                LOG_INFO("Resumed");
            }
            else if (action == 2) // Console
            {
                game_set_state(&game_state, GAME_STATE_CONSOLE);
                menu_state = MENU_MAIN;
                LOG_INFO("Console opened from pause");
            }
            else if (action == 3) // Quit
            {
                roninRequestWindowClose(engine);
            }
        }
        else if (game_state == GAME_STATE_CONSOLE)
        {
            console_draw(&console, &hud_font);
        }

        roninPresentFrame(engine);

        if (old_res_index != resolution_index)
        {
            static const int res_table[][2] = {{320, 240}, {640, 480}, {800, 600}};
            if (!roninSetRenderResolution(engine,
                                       res_table[resolution_index][0],
                                       res_table[resolution_index][1]))
                resolution_index = old_res_index;
        }
    }

    LOG_INFO("Shutting down...");

    hud_font_free(&hud_font);
    roninDestroyEngine(engine);

    LOG_INFO("Goodbye!");
    return 0;
}
