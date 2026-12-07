#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ronin.h"
#include "core/log.h"
#include "core/console.h"
#ifdef RONIN_INSPECTABLE
#include "inspector_bridge/bridge.h"
#endif

#define COLOR_BLACK 0xFF000000
#define COLOR_WHITE 0xFFFFFFFF
#define COLOR_DEBUG_AABB 0xFF00FF00
#define COLOR_HOVER_AABB 0xFF00FF00
#define COLOR_SELECT_AABB 0xFF00CC00
#define COLOR_HIT_FLASH 0xFFFF0000
#define COLOR_PROJECTILE 0xFFFF4444
#define COLOR_DEBUG_RAY 0xFFFFFF00

#define FLOOR_GRID_SIZE 8
#define FLOOR_TILE_SIZE 2.5f
#define FLOOR_TOTAL_SIZE (FLOOR_GRID_SIZE * FLOOR_TILE_SIZE)
#define WALK_SPEED 5.0f
#define MOUSE_SENSITIVITY 0.002f
#define HUD_GLYPH_HEIGHT 8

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

typedef enum
{
    MENU_NO_ACTION,
    MENU_RESUME,
    MENU_OPEN_CONSOLE,
    MENU_QUIT,
} MenuAction;

typedef struct
{
    RoninEngine *engine;
#ifdef RONIN_INSPECTABLE
    uint64_t scene_render_ticks;
#endif
    Console console;
    CommandContext commands;
    GameState mode;
    MenuState menu;
    float menu_scroll;
    bool menu_input_blocked;
    int resolution_index;
    bool frustum_culling;
    bool debug_aabb;
    bool shoot_requested;
    bool select_requested;
    RoninEntityId hovered_entity;
    Projectile projectiles[MAX_PROJECTILES];
    Vec3 debug_ray_start;
    Vec3 debug_ray_end;
    float debug_ray_timer;
} DemoState;

static int measure_text_width(const RoninEngine *engine, const char *text)
{
    int width;
    roninMeasureText(engine, text, &width, NULL);
    return width;
}

static bool hud_button(RoninEngine *engine, int x, int y, int w, int h, const char *text, int mx, int my, bool clicked)
{
    bool hover = (mx >= x && mx < x + w && my >= y && my < y + h);
    uint32_t bg_color = hover ? 0xFF666666 : 0xFF333333;
    uint32_t text_col = hover ? 0xFFFFFFFF : 0xFFAAAAAA;
    uint32_t border_col = 0xFF888888;

    roninDrawFilledRectangle(engine, x, y, w, h, bg_color);

    roninDrawRectangle(engine, x, y, w, h, border_col);

    int tw = measure_text_width(engine, text);
    int tx = x + (w - tw) / 2;
    int ty = y + (h - HUD_GLYPH_HEIGHT) / 2;

    roninDrawText(engine, text, tx, ty, text_col);
    return hover && clicked;
}

// --- Clip-aware drawing for scrollable lists ---

static int g_clip_top = 0;
static int g_clip_bottom;

#define LIST_HEADER_H 16
#define LIST_TOGGLE_H 18
#define LIST_SLIDER_H 30
#define LIST_GAP 8

static void blit_clipped(RoninEngine *engine, int x, int y, int w, int h, uint32_t color)
{
    int y0 = y < g_clip_top ? g_clip_top : y;
    int y1 = (y + h) > g_clip_bottom ? g_clip_bottom : (y + h);
    roninDrawFilledRectangle(engine, x, y0, w, y1 - y0, color);
}

static void text_clipped(RoninEngine *engine, int x, int y, const char *text, uint32_t color)
{
    int width;
    roninGetRenderResolution(engine, &width, NULL);
    roninDrawTextClipped(engine, text, x, y, 0, g_clip_top, width, g_clip_bottom - g_clip_top, color);
}

static void draw_list_header(RoninEngine *engine, int x, int *y, int w, const char *text)
{
    int iy = *y;
    *y += LIST_HEADER_H;
    blit_clipped(engine, x, iy, w, LIST_HEADER_H, 0xFF181818);
    text_clipped(engine, x + 6, iy + 4, text, 0xFFDDAA00);
    blit_clipped(engine, x + 4, iy + LIST_HEADER_H - 1, w - 8, 1, 0xFF444444);
}

static void draw_list_toggle(RoninEngine *engine, int x, int *y, int w,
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

    blit_clipped(engine, x, iy, w, LIST_TOGGLE_H, hover ? 0xFF2A2A2A : 0xFF1E1E1E);

    // Checkbox
    int cb = 10;
    int cbx = x + 8;
    int cby = iy + (LIST_TOGGLE_H - cb) / 2;
    blit_clipped(engine, cbx, cby, cb, cb, 0xFF0A0A0A);
    blit_clipped(engine, cbx, cby, cb, 1, 0xFF555555);
    blit_clipped(engine, cbx, cby + cb - 1, cb, 1, 0xFF555555);
    blit_clipped(engine, cbx, cby, 1, cb, 0xFF555555);
    blit_clipped(engine, cbx + cb - 1, cby, 1, cb, 0xFF555555);
    if (*value)
        blit_clipped(engine, cbx + 2, cby + 2, cb - 4, cb - 4, 0xFF00CC00);

    uint32_t tc = hover ? 0xFFFFFFFF : 0xFFCCCCCC;
    text_clipped(engine, cbx + cb + 6, iy + (LIST_TOGGLE_H - HUD_GLYPH_HEIGHT) / 2, label, tc);
}

#define LIST_DROPDOWN_H 18

static void draw_list_dropdown(RoninEngine *engine, int x, int *y, int w,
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

    blit_clipped(engine, x, iy, w, LIST_DROPDOWN_H, hover ? 0xFF2A2A2A : 0xFF1E1E1E);

    uint32_t tc = hover ? 0xFFFFFFFF : 0xFFCCCCCC;
    text_clipped(engine, x + 8, iy + (LIST_DROPDOWN_H - HUD_GLYPH_HEIGHT) / 2, label, tc);

    // Draw current value right-aligned with arrow indicators
    const char *val = (*index >= 0 && *index < option_count) ? options[*index] : "???";
    char buf[32];
    snprintf(buf, sizeof(buf), "< %s >", val);
    int vw = measure_text_width(engine, buf);
    text_clipped(engine, x + w - vw - 8, iy + (LIST_DROPDOWN_H - HUD_GLYPH_HEIGHT) / 2,
                 buf, hover ? 0xFF00FF00 : 0xFF88CC88);
}

static bool draw_list_slider(RoninEngine *engine, int x, int *y, int w,
                             const char *label, float *value,
                             float vmin, float vmax, int precision,
                             int mx, int my, bool mouse_down)
{
    int iy = *y;
    *y += LIST_SLIDER_H;
    if (!value)
    {
        text_clipped(engine, x + 8, iy + 2, label, 0xFF888888);
        text_clipped(engine, x + 8, iy + 14, "Select an entity", 0xFF888888);
        return false;
    }

    bool vis = (iy + LIST_SLIDER_H > g_clip_top && iy < g_clip_bottom);
    bool hover = vis && (mx >= x && mx < x + w && my >= iy && my < iy + LIST_SLIDER_H);

    blit_clipped(engine, x, iy, w, LIST_SLIDER_H, hover ? 0xFF2A2A2A : 0xFF1E1E1E);

    uint32_t tc = hover ? 0xFFFFFFFF : 0xFFCCCCCC;
    text_clipped(engine, x + 8, iy + 2, label, tc);

    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), "%.*f", precision, *value);
    int vw = measure_text_width(engine, vbuf);
    text_clipped(engine, x + w - vw - 8, iy + 2, vbuf, tc);

    // Slider track
    int bar_x = x + 8;
    int bar_y = iy + 14;
    int bar_w = w - 16;
    int bar_h = 12;

    bool adjusting = mouse_down && vis && mx >= bar_x && mx < bar_x + bar_w &&
                     my >= iy && my < iy + LIST_SLIDER_H;
    if (adjusting)
    {
        float t = (float)(mx - bar_x) / (float)(bar_w - 1);
        *value = vmin + t * (vmax - vmin);
    }

    blit_clipped(engine, bar_x, bar_y + bar_h / 2 - 2, bar_w, 4, 0xFF333333);

    float norm = (*value - vmin) / (vmax - vmin);
    if (norm < 0.0f)
        norm = 0.0f;
    if (norm > 1.0f)
        norm = 1.0f;
    int fill_w = (int)(norm * bar_w);
    blit_clipped(engine, bar_x, bar_y + bar_h / 2 - 2, fill_w, 4, 0xFF44AA44);

    // Handle
    int hw = 6;
    int hx = bar_x + fill_w - hw / 2;
    if (hx < bar_x)
        hx = bar_x;
    if (hx > bar_x + bar_w - hw)
        hx = bar_x + bar_w - hw;
    blit_clipped(engine, hx, bar_y + 1, hw, bar_h - 2, hover ? 0xFFFFFFFF : 0xFFBBBBBB);
    return adjusting;
}

static void draw_lighting_settings(DemoState *demo, int x, int *y, int width,
                                   int mx, int my, bool clicked, bool mouse_down)
{
    RoninEngine *engine = demo->engine;
    bool inside = my >= g_clip_top && my < g_clip_bottom;
    draw_list_header(engine, x, y, width, "LIGHTING");

    static const char *shading_labels[] = {"Unlit", "Flat", "Gouraud", "Phong"};
    RoninShadingMode current = roninGetShadingMode(engine);
    int mode = (int)current;
    draw_list_dropdown(engine, x, y, width, "Shading", &mode, shading_labels, 4,
                       mx, my, clicked && inside);
    if (mode != (int)current)
        roninSetShadingMode(engine, (RoninShadingMode)mode);

    float ambient = roninGetAmbientLightIntensity(engine);
    if (draw_list_slider(engine, x, y, width, "Ambient Intensity", &ambient,
                         0.0f, 1.0f, 2, mx, my, mouse_down && inside))
        roninSetAmbientLightIntensity(engine, ambient);

    RoninEntityId target = demo->commands.selected_entity;
    const char *label = "Specular (selected)";
    if (!roninIsEntityValid(engine, target))
    {
        target = RONIN_INVALID_ENTITY_ID;
        label = "Specular Strength";
        for (int i = 0; i < demo->commands.entity_slot_count; i++)
        {
            const DemoEntity *entity = &demo->commands.entities[i];
            if (entity->level_type && strcmp(entity->level_type, "teapot") == 0 &&
                roninIsEntityValid(engine, entity->id))
            {
                target = entity->id;
                label = "Specular (teapot)";
                break;
            }
        }
    }

    float specular = 0.0f;
    roninGetEntitySpecularStrength(engine, target, &specular);
    if (draw_list_slider(engine, x, y, width, label, target ? &specular : NULL,
                         0.0f, 1.0f, 2, mx, my, mouse_down && inside))
        roninSetEntitySpecularStrength(engine, target, specular);

    draw_list_toggle(engine, x, y, width, "Show Light Sources", &demo->console.debug_lights,
                     mx, my, clicked && inside);
}

static MenuAction draw_pause_menu(DemoState *demo, int mx, int my, bool clicked,
                                  bool mouse_down, float scroll_delta, const MenuData *data)
{
    RoninEngine *engine = demo->engine;
    int width, height;
    roninGetRenderResolution(engine, &width, &height);
    // Preserve the stippled pause overlay.
    for (int py = 0; py < height; py++)
        for (int px = py % 2; px < width; px += 2)
            roninDrawPixel(engine, px, py, 0xFF000000);

    int cx, cy;
    roninGetRenderCenter(engine, &cx, &cy);
    int btn_w = 120;
    int btn_h = 20;
    int spacing = 6;

    if (demo->menu == MENU_MAIN)
    {
        roninDrawText(engine, "PAUSED", cx - measure_text_width(engine, "PAUSED") / 2,
                      cy - 60, 0xFFFFFFFF);
        int start_y = cy - 20;

        if (hud_button(engine, cx - btn_w / 2, start_y, btn_w, btn_h, "RESUME", mx, my, clicked))
            return MENU_RESUME;
        start_y += btn_h + spacing;

        if (hud_button(engine, cx - btn_w / 2, start_y, btn_w, btn_h, "SETTINGS", mx, my, clicked))
        {
            demo->menu = MENU_SETTINGS;
            demo->menu_scroll = 0.0f;
            demo->menu_input_blocked = true;
        }
        start_y += btn_h + spacing;

        if (hud_button(engine, cx - btn_w / 2, start_y, btn_w, btn_h, "CONSOLE", mx, my, clicked))
            return MENU_OPEN_CONSOLE;
        start_y += btn_h + spacing;

        if (hud_button(engine, cx - btn_w / 2, start_y, btn_w, btn_h, "QUIT", mx, my, clicked))
            return MENU_QUIT;
    }
    else if (demo->menu == MENU_SETTINGS)
    {
        if (demo->menu_input_blocked)
        {
            if (!mouse_down)
                demo->menu_input_blocked = false;
            clicked = false;
            mouse_down = false;
        }

        // --- Scrollable settings panel ---
        int panel_w = 230;
        int panel_h = 200;
        int panel_x = cx - panel_w / 2;
        int panel_y = cy - panel_h / 2;

        // Panel background + border
        roninDrawFilledRectangle(engine, panel_x, panel_y, panel_w, panel_h, 0xFF111111);
        roninDrawRectangle(engine, panel_x, panel_y, panel_w, panel_h, 0xFF444444);

        // Title
        const char *title = "SETTINGS";
        int tw = measure_text_width(engine, title);
        roninDrawText(engine, title, panel_x + (panel_w - tw) / 2, panel_y + 4, 0xFFFFFFFF);

        // Separator below title
        roninDrawFilledRectangle(engine, panel_x + 4, panel_y + 15, panel_w - 8, 1, 0xFF333333);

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
        int content_h = LIST_HEADER_H + 3 * LIST_TOGGLE_H + LIST_SLIDER_H + LIST_GAP
                      + LIST_HEADER_H + 2 * LIST_TOGGLE_H + LIST_DROPDOWN_H + LIST_GAP
                      + LIST_HEADER_H + LIST_DROPDOWN_H + 2 * LIST_SLIDER_H + LIST_TOGGLE_H + LIST_GAP
                      + LIST_HEADER_H + 4 * LIST_TOGGLE_H;

        float max_scroll = (float)(content_h - list_h);
        if (max_scroll < 0)
            max_scroll = 0;

        // Apply scroll input
        demo->menu_scroll -= scroll_delta * LIST_TOGGLE_H;
        if (demo->menu_scroll < 0)
            demo->menu_scroll = 0;
        if (demo->menu_scroll > max_scroll)
            demo->menu_scroll = max_scroll;

        // Set clip region
        g_clip_top = list_y;
        g_clip_bottom = list_y + list_h;

        // List background
        roninDrawFilledRectangle(engine, list_x, list_y, list_w, list_h, 0xFF161616);

        int iy = list_y - (int)demo->menu_scroll;

        // --- GRAPHICS ---
        draw_list_header(engine, list_x, &iy, list_w, "GRAPHICS");
        draw_list_toggle(engine, list_x, &iy, list_w, "Frustum Culling", data->frustum_cull, mx, my, clicked);
        draw_list_toggle(engine, list_x, &iy, list_w, "Backface Culling", data->backface_cull, mx, my, clicked);
        draw_list_toggle(engine, list_x, &iy, list_w, "Wireframe", data->wireframe, mx, my, clicked);
        if (data->fog_end)
            draw_list_slider(engine, list_x, &iy, list_w, "Fog Distance", data->fog_end, 50.0f, 1000.0f, 0, mx, my, mouse_down);
        iy += LIST_GAP;

        // --- VIDEO ---
        draw_list_header(engine, list_x, &iy, list_w, "VIDEO");
        draw_list_toggle(engine, list_x, &iy, list_w, "VSync", data->vsync, mx, my, clicked);
        draw_list_toggle(engine, list_x, &iy, list_w, "Multithreading", data->threaded, mx, my, clicked);
        {
            static const char *res_labels[] = {"320x240", "640x480", "800x600"};
            draw_list_dropdown(engine, list_x, &iy, list_w, "Resolution",
                               data->resolution_index, res_labels, 3, mx, my, clicked);
        }
        iy += LIST_GAP;

        draw_lighting_settings(demo, list_x, &iy, list_w, mx, my, clicked, mouse_down);
        iy += LIST_GAP;

        // --- DEBUG ---
        draw_list_header(engine, list_x, &iy, list_w, "DEBUG");
        draw_list_toggle(engine, list_x, &iy, list_w, "HUD Info", data->debug_info, mx, my, clicked);
        draw_list_toggle(engine, list_x, &iy, list_w, "Draw AABBs", data->draw_aabb, mx, my, clicked);
        draw_list_toggle(engine, list_x, &iy, list_w, "Debug Rays", data->debug_rays, mx, my, clicked);
        draw_list_toggle(engine, list_x, &iy, list_w, "Debug Tiles", data->debug_tiles, mx, my, clicked);

        // Reset clip
        g_clip_top = 0;
        g_clip_bottom = height;

        // --- Scrollbar ---
        if (content_h > list_h)
        {
            // Track
            roninDrawFilledRectangle(engine, sb_x, sb_y, sb_w, sb_h, 0xFF222222);

            // Thumb
            float thumb_ratio = (float)list_h / (float)content_h;
            int thumb_h = (int)(sb_h * thumb_ratio);
            if (thumb_h < 12)
                thumb_h = 12;

            float scroll_ratio = (max_scroll > 0) ? demo->menu_scroll / max_scroll : 0;
            int thumb_y = sb_y + (int)(scroll_ratio * (sb_h - thumb_h));

            bool sb_hover = (mx >= sb_x && mx < sb_x + sb_w &&
                             my >= sb_y && my < sb_y + sb_h);
            roninDrawFilledRectangle(engine, sb_x + 1, thumb_y + 1, sb_w - 2, thumb_h - 2,
                          sb_hover ? 0xFF999999 : 0xFF666666);

            // Click/drag on track
            if (mouse_down && sb_hover)
            {
                float click_pos = (float)(my - sb_y - thumb_h / 2) / (float)(sb_h - thumb_h);
                if (click_pos < 0)
                    click_pos = 0;
                if (click_pos > 1)
                    click_pos = 1;
                demo->menu_scroll = click_pos * max_scroll;
            }
        }

        // Separator above back button
        int back_y = panel_y + panel_h - 24;
        roninDrawFilledRectangle(engine, panel_x + 4, back_y - 4, panel_w - 8, 1, 0xFF333333);

        if (hud_button(engine, cx - btn_w / 2, back_y, btn_w, btn_h, "BACK", mx, my, clicked))
            demo->menu = MENU_MAIN;
    }

    return MENU_NO_ACTION;
}

static void set_demo_mode(DemoState *demo, GameState mode)
{
    demo->mode = mode;
    // Only the console needs compositor text input.
    if (mode == GAME_STATE_CONSOLE)
        SDL_StartTextInput();
    else
        SDL_StopTextInput();
}

static void resume_playing(DemoState *demo)
{
    set_demo_mode(demo, GAME_STATE_PLAYING);
    roninSetRelativeMouseModeEnabled(demo->engine, true);
    demo->menu = MENU_MAIN;
    LOG_INFO("Resumed");
}

static bool create_demo_scene(DemoState *demo)
{
    RoninEngine *engine = demo->engine;
    roninSetFogConfiguration(engine, (RoninFogConfiguration){
        .enabled = true, .startDistance = 50.0f, .endDistance = 500.0f, .color = 0xFF808080});
    roninSetSkyboxColors(engine, 0xFF202050, 0xFF808080);

    RoninModel *plane = roninCreatePlaneModel(engine, FLOOR_TILE_SIZE, FLOOR_TILE_SIZE);
    RoninModel *cube = roninCreateCubeModel(engine, 2.0f);
    RoninModel *teapot = roninLoadModelFromFile(engine, "assets/utah_teapot.obj");
    RoninTexture *floor_texture = roninCreateCheckerboardTexture(engine, 64, 8, 0xFFFF69B4, 0xFF808080);
    if (!plane || !cube || !teapot || !floor_texture)
        return false;

    demo->commands = (CommandContext){
        .engine = engine, .teapot = teapot, .cube = cube,
        .floor_tile = plane, .floor_texture = floor_texture,
        .state = &demo->mode, .debug_aabb = &demo->debug_aabb};

    float floor_half = FLOOR_TOTAL_SIZE / 2.0f;
    float light_offset = floor_half - 1.5f;
    RoninLightId red_light = roninCreatePointLight(engine, (Vec3){-light_offset, 3.0f, light_offset});
    RoninLightId blue_light = roninCreatePointLight(engine, (Vec3){light_offset, 3.0f, light_offset});
    if (!roninSetLightColor(engine, red_light, 0xFFFF3030) ||
        !roninSetLightColor(engine, blue_light, 0xFF3868FF) ||
        !roninSetLightIntensity(engine, red_light, 2.5f) ||
        !roninSetLightIntensity(engine, blue_light, 2.5f) ||
        !roninSetLightRange(engine, red_light, 12.0f) ||
        !roninSetLightRange(engine, blue_light, 12.0f))
    {
        LOG_ERROR("Failed to configure demo corner lights");
        return false;
    }

    float tile_center = FLOOR_TILE_SIZE / 2.0f;
    for (int row = 0; row < FLOOR_GRID_SIZE; row++)
    {
        for (int column = 0; column < FLOOR_GRID_SIZE; column++)
        {
            Vec3 position = {-floor_half + tile_center + column * FLOOR_TILE_SIZE, 0,
                             -floor_half + tile_center + row * FLOOR_TILE_SIZE};
            RoninEntityId tile = roninCreateEntityFromModel(engine, plane, position, 1.0f);
            if (!demo_track_entity(&demo->commands, tile, NULL))
                return false;

            roninSetEntityTexture(engine, tile, floor_texture, 0.5f);
            roninSetEntityWorldSpaceTextureEnabled(engine, tile, true);
            roninSetEntityPickable(engine, tile, false);
        }
    }

    float cube_offset = floor_half - 2.0f;
    float cube_y = 1.1f;
    Vec3 cube_positions[] = {
        {-cube_offset, cube_y, -cube_offset},
        {cube_offset, cube_y, -cube_offset},
        {-cube_offset, cube_y, cube_offset},
        {cube_offset, cube_y, cube_offset}};

    for (int i = 0; i < 4; i++)
    {
        RoninEntityId entity = roninCreateEntityFromModel(engine, cube, cube_positions[i], 1.0f);
        if (!demo_track_entity(&demo->commands, entity, "cube"))
            return false;

        roninSetEntityRotationSpeed(engine, entity, (Vec3){0, 0.8f, 0});
        demo_add_entity_collider(&demo->commands, entity);
    }

    RoninEntityId teapot_entity = roninCreateEntityFromModel(engine, teapot, (Vec3){3.0f, 0.0f, -3.0f}, 0.4f);
    if (!demo_track_entity(&demo->commands, teapot_entity, "teapot"))
        return false;

    roninSetEntityRotationSpeed(engine, teapot_entity, (Vec3){0, 0.8f, 0});
    roninSetCameraPosition(engine, (Vec3){0, 2, 0});

    float wall_thick = 0.5f;
    roninAddCameraCollider(engine, (AABB){
        .min = {-floor_half, -1, -floor_half - wall_thick}, .max = {floor_half, 10, -floor_half}});
    roninAddCameraCollider(engine, (AABB){
        .min = {-floor_half, -1, floor_half}, .max = {floor_half, 10, floor_half + wall_thick}});
    roninAddCameraCollider(engine, (AABB){
        .min = {-floor_half - wall_thick, -1, -floor_half}, .max = {-floor_half, 10, floor_half}});
    roninAddCameraCollider(engine, (AABB){
        .min = {floor_half, -1, -floor_half}, .max = {floor_half + wall_thick, 10, floor_half}});
    demo_add_entity_collider(&demo->commands, teapot_entity);

    LOG_INFO("Scene populated: %d entities", roninGetEntityCount(engine));
    LOG_INFO("Registered %d colliders", roninGetCameraColliderCount(engine));
    return true;
}

static void handle_console_event(DemoState *demo, const SDL_Event *event)
{
    if (event->type == SDL_TEXTINPUT)
    {
        char character = event->text.text[0];
        if (character != '`' && character != '~')
            console_push_char(&demo->console, character);
        return;
    }

    if (event->type != SDL_KEYDOWN)
        return;

    switch (event->key.keysym.sym)
    {
    case SDLK_BACKQUOTE:
        set_demo_mode(demo, GAME_STATE_PLAYING);
        roninSetRelativeMouseModeEnabled(demo->engine, true);
        LOG_INFO("Console closed");
        break;
    case SDLK_ESCAPE:
        set_demo_mode(demo, GAME_STATE_PAUSED);
        break;
    case SDLK_RETURN:
        console_execute(&demo->console, &demo->commands);
        set_demo_mode(demo, demo->mode);
        break;
    case SDLK_BACKSPACE:
        console_pop_char(&demo->console);
        break;
    case SDLK_PAGEUP:
    case SDLK_UP:
        console_scroll(&demo->console, 1);
        break;
    case SDLK_PAGEDOWN:
    case SDLK_DOWN:
        console_scroll(&demo->console, -1);
        break;
    }
}

static void handle_paused_event(DemoState *demo, const SDL_Event *event)
{
    if (event->type != SDL_KEYDOWN)
        return;

    switch (event->key.keysym.sym)
    {
    case SDLK_ESCAPE:
        if (demo->menu == MENU_MAIN)
            resume_playing(demo);
        else
            demo->menu = MENU_MAIN;
        break;
    case SDLK_BACKQUOTE:
        set_demo_mode(demo, GAME_STATE_CONSOLE);
        LOG_INFO("Console opened from pause");
        break;
    case SDLK_q:
        roninRequestWindowClose(demo->engine);
        break;
    }
}

static void handle_playing_event(DemoState *demo, const SDL_Event *event)
{
    RoninEngine *engine = demo->engine;
    switch (event->type)
    {
    case SDL_KEYDOWN:
        switch (event->key.keysym.sym)
        {
        case SDLK_ESCAPE:
            set_demo_mode(demo, GAME_STATE_PAUSED);
            roninSetRelativeMouseModeEnabled(engine, false);
            LOG_INFO("Paused");
            break;
        case SDLK_BACKQUOTE:
            set_demo_mode(demo, GAME_STATE_CONSOLE);
            roninSetRelativeMouseModeEnabled(engine, false);
            LOG_INFO("Console opened");
            break;
        case SDLK_b:
            demo->debug_aabb = !demo->debug_aabb;
            break;
        }
        break;
    case SDL_MOUSEMOTION:
        roninRotateCamera(engine, event->motion.xrel * MOUSE_SENSITIVITY,
                          -event->motion.yrel * MOUSE_SENSITIVITY);
        break;
    case SDL_MOUSEBUTTONDOWN:
        if (event->button.button == SDL_BUTTON_LEFT)
            demo->shoot_requested = true;
        else if (event->button.button == SDL_BUTTON_RIGHT)
            demo->select_requested = true;
        break;
    }
}

static void process_demo_input(DemoState *demo)
{
    SDL_Event event;
    while (roninPollInputEvent(demo->engine, &event))
    {
        if (!roninIsWindowOpen(demo->engine))
            break;

        if (event.type == SDL_DROPFILE || event.type == SDL_DROPTEXT)
            SDL_free(event.drop.file);
#if SDL_VERSION_ATLEAST(2, 0, 22)
        if (event.type == SDL_TEXTEDITING_EXT)
            SDL_free(event.editExt.text);
#endif

        switch (demo->mode)
        {
        case GAME_STATE_CONSOLE:
            handle_console_event(demo, &event);
            break;
        case GAME_STATE_PAUSED:
            handle_paused_event(demo, &event);
            break;
        case GAME_STATE_PLAYING:
            handle_playing_event(demo, &event);
            break;
        }
    }
}

static void update_player_movement(RoninEngine *engine, float delta_time)
{
    float speed = roninIsCameraCollisionEnabled(engine) ? WALK_SPEED : roninGetCameraFlySpeed(engine);
    if (roninIsKeyDown(engine, SDL_SCANCODE_LSHIFT) || roninIsKeyDown(engine, SDL_SCANCODE_RSHIFT))
        speed *= 2.0f;

    float distance = speed * delta_time;
    Vec3 forward = roninGetCameraForwardDirection(engine);
    Vec3 right = roninGetCameraRightDirection(engine);
    Vec3 displacement = {0};
    // Apply the combined displacement once so diagonal moves share one collision step.
    if (roninIsKeyDown(engine, SDL_SCANCODE_W))
        displacement = vec3_add(displacement, vec3_mul(forward, distance));
    if (roninIsKeyDown(engine, SDL_SCANCODE_S))
        displacement = vec3_add(displacement, vec3_mul(forward, -distance));
    if (roninIsKeyDown(engine, SDL_SCANCODE_A))
        displacement = vec3_sub(displacement, vec3_mul(right, distance));
    if (roninIsKeyDown(engine, SDL_SCANCODE_D))
        displacement = vec3_add(displacement, vec3_mul(right, distance));
    if (displacement.x != 0 || displacement.y != 0 || displacement.z != 0)
        roninMoveCamera(engine, displacement);

    roninApplyGravityToCamera(engine, delta_time);
    if (roninIsKeyDown(engine, SDL_SCANCODE_SPACE))
        roninMakeCameraJump(engine);
}

static AABB projectile_bounds(Vec3 position)
{
    Vec3 half_size = {PROJECTILE_HALF_SIZE, PROJECTILE_HALF_SIZE, PROJECTILE_HALF_SIZE};
    return aabb_from_center_size(position, half_size);
}

static void update_projectiles(DemoState *demo, float delta_time)
{
    for (int i = 0; i < demo->commands.entity_slot_count; i++)
    {
        DemoEntity *entity = &demo->commands.entities[i];
        if (entity->hit_timer > 0)
            entity->hit_timer -= delta_time;
    }

    for (int i = 0; i < MAX_PROJECTILES; i++)
    {
        Projectile *projectile = &demo->projectiles[i];
        if (!projectile->active)
            continue;

        projectile->lifetime -= delta_time;
        if (projectile->lifetime <= 0)
        {
            projectile->active = false;
            continue;
        }

        projectile->position = vec3_add(projectile->position,
                                        vec3_mul(projectile->direction, PROJECTILE_SPEED * delta_time));
        AABB box = projectile_bounds(projectile->position);
        for (int slot = 0; slot < demo->commands.entity_slot_count; slot++)
        {
            DemoEntity *entity = &demo->commands.entities[slot];
            AABB bounds;
            if (roninIsEntityPickable(demo->engine, entity->id) &&
                roninGetEntityBounds(demo->engine, entity->id, &bounds) && aabb_overlap(box, bounds))
            {
                projectile->active = false;
                entity->hit_timer = HIT_FLASH_DURATION;
                console_report_entity(&demo->console, &demo->commands, entity->id, "Hit", &projectile->position);
                break;
            }
        }
    }
}

static void show_interaction_ray(DemoState *demo, Ray ray)
{
    if (demo->console.debug_rays)
    {
        demo->debug_ray_start = ray.origin;
        demo->debug_ray_end = vec3_add(ray.origin, vec3_mul(ray.direction, 50.0f));
        demo->debug_ray_timer = 3.0f;
    }
}

static void fire_projectile(DemoState *demo, Ray ray)
{
    for (int i = 0; i < MAX_PROJECTILES; i++)
    {
        if (!demo->projectiles[i].active)
        {
            demo->projectiles[i] = (Projectile){
                .position = vec3_add(ray.origin, vec3_mul(ray.direction, 0.5f)),
                .direction = ray.direction,
                .lifetime = PROJECTILE_LIFETIME,
                .active = true};
            LOG_INFO("Projectile fired");
            break;
        }
    }

    show_interaction_ray(demo, ray);
    demo->shoot_requested = false;
}

static void update_entity_selection(DemoState *demo, Ray ray)
{
    if (!demo->select_requested)
        return;

    demo->commands.selected_entity = demo->hovered_entity;
    console_report_entity(&demo->console, &demo->commands, demo->hovered_entity, "Selected", NULL);

    show_interaction_ray(demo, ray);
    demo->select_requested = false;
}

static void update_demo(DemoState *demo, float delta_time)
{
    if (demo->mode != GAME_STATE_PLAYING)
    {
        demo->hovered_entity = RONIN_INVALID_ENTITY_ID;
        return;
    }

    update_player_movement(demo->engine, delta_time);
    roninUpdateScene(demo->engine, delta_time);
    update_projectiles(demo, delta_time);
    if (demo->debug_ray_timer > 0)
        demo->debug_ray_timer -= delta_time;

    Ray ray = roninGetCameraCenterRay(demo->engine);
    demo->hovered_entity = roninCastRay(demo->engine, ray, NULL);
    if (demo->shoot_requested)
        fire_projectile(demo, ray);
    update_entity_selection(demo, ray);
}

static void draw_projectiles(const DemoState *demo)
{
    RoninEngine *engine = demo->engine;
    int width, height;
    roninGetRenderResolution(engine, &width, &height);
    for (int i = 0; i < MAX_PROJECTILES; i++)
    {
        const Projectile *projectile = &demo->projectiles[i];
        if (!projectile->active)
            continue;

        roninDrawBoundingBox(engine, projectile_bounds(projectile->position), COLOR_PROJECTILE);

        // Keep the projectile visible at a distance with a small screen-space dot.
        Vec2 screen;
        if (roninProjectWorldPositionToScreen(engine, projectile->position, &screen) &&
            screen.x > -2.0f && screen.x < width + 1.0f &&
            screen.y > -2.0f && screen.y < height + 1.0f)
        {
            int x = (int)screen.x;
            int y = (int)screen.y;
            roninDrawFilledRectangle(engine, x - 1, y - 1, 3, 3, 0xFFFF0000);
        }
    }
}

static void draw_debug_overlays(const DemoState *demo)
{
    RoninEngine *engine = demo->engine;
    if (demo->console.debug_tiles)
        roninDrawWorkerTiles(engine);
    if (demo->console.debug_lights)
        roninDrawLightSources(engine);

    if (demo->debug_aabb)
    {
        int count = roninGetCameraColliderCount(engine);
        for (int i = 0; i < count; i++)
        {
            AABB bounds;
            if (roninGetCameraColliderBounds(engine, i, &bounds))
                roninDrawBoundingBox(engine, bounds, COLOR_DEBUG_AABB);
        }
    }

    roninDrawEntityBoundingBox(engine, demo->hovered_entity, COLOR_HOVER_AABB);
    if (demo->commands.selected_entity != demo->hovered_entity)
        roninDrawEntityBoundingBox(engine, demo->commands.selected_entity, COLOR_SELECT_AABB);

    for (int i = 0; i < demo->commands.entity_slot_count; i++)
    {
        const DemoEntity *entity = &demo->commands.entities[i];
        if (entity->hit_timer > 0)
            roninDrawEntityBoundingBox(engine, entity->id, COLOR_HIT_FLASH);
    }

    draw_projectiles(demo);
    if (demo->console.debug_rays && demo->debug_ray_timer > 0)
        roninDraw3DLine(engine, demo->debug_ray_start, demo->debug_ray_end, COLOR_DEBUG_RAY);
}

static void draw_application_interface(DemoState *demo)
{
    RoninEngine *engine = demo->engine;
    roninDrawCrosshair(engine, 0xFFFFFFFF);
    if (demo->console.show_debug)
    {
        roninDrawFramesPerSecond(engine);
        roninDrawRenderingStatistics(engine, demo->commands.entity_slot_count);
    }

    if (demo->mode == GAME_STATE_CONSOLE)
    {
        console_draw(engine, &demo->console);
        return;
    }
    if (demo->mode != GAME_STATE_PAUSED)
        return;

    int mouse_x, mouse_y;
    float wheel_delta;
    roninGetMouseRenderPosition(engine, &mouse_x, &mouse_y);
    roninGetMouseWheelDelta(engine, NULL, &wheel_delta);
    bool clicked = roninIsMouseButtonPressed(engine, SDL_BUTTON_LEFT);
    bool held = roninIsMouseButtonDown(engine, SDL_BUTTON_LEFT);

    RoninFogConfiguration fog = roninGetFogConfiguration(engine);
    bool old_vsync = roninIsVerticalSyncEnabled(engine);
    bool old_threaded = roninIsMultithreadingEnabled(engine);
    bool vsync_enabled = old_vsync;
    bool threaded_enabled = old_threaded;
    MenuData menu_data = {
        .backface_cull = &demo->console.backface_cull,
        .frustum_cull = &demo->frustum_culling,
        .wireframe = &demo->console.wireframe,
        .debug_info = &demo->console.show_debug,
        .draw_aabb = &demo->debug_aabb,
        .debug_rays = &demo->console.debug_rays,
        .debug_tiles = &demo->console.debug_tiles,
        .fog_end = &fog.endDistance,
        .vsync = &vsync_enabled,
        .threaded = &threaded_enabled,
        .resolution_index = &demo->resolution_index};

    MenuAction action = draw_pause_menu(demo, mouse_x, mouse_y, clicked, held, wheel_delta, &menu_data);
    if (old_vsync != vsync_enabled)
        roninSetVerticalSyncEnabled(engine, vsync_enabled);
    if (old_threaded != threaded_enabled)
        roninSetMultithreadingEnabled(engine, threaded_enabled);
    roninSetFogConfiguration(engine, fog);

    switch (action)
    {
    case MENU_RESUME:
        resume_playing(demo);
        break;
    case MENU_OPEN_CONSOLE:
        set_demo_mode(demo, GAME_STATE_CONSOLE);
        demo->menu = MENU_MAIN;
        LOG_INFO("Console opened from pause");
        break;
    case MENU_QUIT:
        roninRequestWindowClose(engine);
        break;
    case MENU_NO_ACTION:
        break;
    }
}

static void render_demo(DemoState *demo)
{
    RoninEngine *engine = demo->engine;
    roninSetFrustumCullingEnabled(engine, demo->frustum_culling);
    roninSetBackfaceCullingEnabled(engine, demo->console.backface_cull);
    roninSetWireframeEnabled(engine, demo->console.wireframe);
#ifdef RONIN_INSPECTABLE
    uint64_t render_start = SDL_GetPerformanceCounter();
#endif
    roninRenderScene(engine);
#ifdef RONIN_INSPECTABLE
    demo->scene_render_ticks = SDL_GetPerformanceCounter() - render_start;
#endif
    draw_debug_overlays(demo);
    draw_application_interface(demo);
}

static void apply_menu_resolution(DemoState *demo, int previous_index)
{
    if (demo->resolution_index == previous_index)
        return;

    static const int resolutions[][2] = {{320, 240}, {640, 480}, {800, 600}};
    const int *size = resolutions[demo->resolution_index];
    if (!roninSetRenderResolution(demo->engine, size[0], size[1]))
        demo->resolution_index = previous_index;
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

    DemoState demo = {.engine = engine, .resolution_index = 1, .frustum_culling = true};
    if (!create_demo_scene(&demo))
    {
        roninDestroyEngine(engine);
        return 1;
    }

    set_demo_mode(&demo, GAME_STATE_PLAYING);
    console_init(&demo.console);
    console_log(&demo.console, "Engine console ready. Type 'help'.");
    roninSetRelativeMouseModeEnabled(engine, true);
    LOG_INFO("Entering main loop (WASD + Mouse, ESC=Pause, ~=Console)");

#ifdef RONIN_INSPECTABLE
    inspector_start(&demo.console);
    double tick_ms = 1000.0 / SDL_GetPerformanceFrequency();
#endif
    int exit_status = 0;
    while (roninIsWindowOpen(engine))
    {
#ifdef RONIN_INSPECTABLE
        uint64_t frame_start = SDL_GetPerformanceCounter();
        GameState old_mode = demo.mode;
        inspector_poll(&demo.console, &demo.commands, &demo.frustum_culling);
        if (old_mode != demo.mode)
            set_demo_mode(&demo, demo.mode);
#endif
        roninBeginFrame(engine);
        process_demo_input(&demo);
        if (!roninIsWindowOpen(engine))
            break;

#ifdef RONIN_INSPECTABLE
        uint64_t update_start = SDL_GetPerformanceCounter();
#endif
        update_demo(&demo, roninGetFrameDeltaTime(engine));
#ifdef RONIN_INSPECTABLE
        uint64_t update_ticks = SDL_GetPerformanceCounter() - update_start;
#endif
        int previous_resolution = demo.resolution_index;
        render_demo(&demo);
#ifdef RONIN_INSPECTABLE
        uint64_t present_start = SDL_GetPerformanceCounter();
#endif
        if (!roninPresentFrame(engine))
        {
            exit_status = 1;
            break;
        }
#ifdef RONIN_INSPECTABLE
        uint64_t present_ticks = SDL_GetPerformanceCounter() - present_start;
#endif
        apply_menu_resolution(&demo, previous_resolution);
#ifdef RONIN_INSPECTABLE
        inspector_frame((SDL_GetPerformanceCounter() - frame_start) * tick_ms,
                        update_ticks * tick_ms, demo.scene_render_ticks * tick_ms,
                        present_ticks * tick_ms);
#endif
    }

    LOG_INFO("Shutting down...");
#ifdef RONIN_INSPECTABLE
    inspector_stop(&demo.console);
#endif
    free(demo.commands.current_map_path);
    free(demo.commands.current_level_path);
    roninDestroyEngine(engine);
    LOG_INFO("Goodbye!");
    return exit_status;
}
