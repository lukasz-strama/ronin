#include "core/console.h"
#include "core/level.h"
#include "core/log.h"
#include "core/threads.h"
#include "graphics/render.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>

// Console overlay dimensions (in render-space pixels)
#define CON_MARGIN_X 6
#define CON_MARGIN_Y 6
#define CON_WIDTH (RENDER_WIDTH - CON_MARGIN_X * 2)
#define CON_HEIGHT 120
#define CON_BG_COLOR 0xDD0A0A0A
#define CON_BORDER 0xFF333333
#define CON_TEXT_CLR 0xFF00FF00
#define CON_PROMPT 0xFFFFFF00
#define CON_LOG_CLR 0xFFAAAAAA

void console_init(Console *con)
{
    memset(con, 0, sizeof(Console));
    con->wireframe = false;
    con->debug_rays = false;
    con->backface_cull = true;
    con->show_debug = true;
    LOG_INFO("Console initialized");
}

void console_clear_input(Console *con)
{
    memset(con->input, 0, CONSOLE_INPUT_MAX);
    con->cursor = 0;
}

void console_push_char(Console *con, char c)
{
    if (con->cursor < CONSOLE_INPUT_MAX - 1)
    {
        con->input[con->cursor++] = c;
        con->input[con->cursor] = '\0';
    }
}

void console_pop_char(Console *con)
{
    if (con->cursor > 0)
    {
        con->cursor--;
        con->input[con->cursor] = '\0';
    }
}

void console_log(Console *con, const char *fmt, ...)
{
    // Shift lines up if full
    if (con->log_count >= CONSOLE_LOG_LINES)
    {
        for (int i = 0; i < CONSOLE_LOG_LINES - 1; i++)
        {
            memcpy(con->log[i], con->log[i + 1], CONSOLE_LOG_LINE_LEN);
        }
        con->log_count = CONSOLE_LOG_LINES - 1;
    }

    va_list args;
    va_start(args, fmt);
    vsnprintf(con->log[con->log_count], CONSOLE_LOG_LINE_LEN, fmt, args);
    va_end(args);
    con->log_count++;

    // Reset scroll when new input comes in
    con->scroll_offset = 0;
}

#define CON_PAD 4
#define CON_MAX_VISIBLE ((CON_HEIGHT - FONT_GLYPH_H - CON_PAD * 3) / (FONT_GLYPH_H + 1))

void console_scroll(Console *con, int delta)
{
    con->scroll_offset += delta;
    if (con->scroll_offset < 0)
        con->scroll_offset = 0;

    int min_visible = con->log_count < CON_MAX_VISIBLE ? con->log_count : CON_MAX_VISIBLE;
    int max_offset = con->log_count - min_visible;

    if (con->scroll_offset > max_offset)
        con->scroll_offset = max_offset;
}

void console_draw(const Console *con, const Font *font)
{
    int x0 = CON_MARGIN_X;
    int y0 = CON_MARGIN_Y;

    // Semi-transparent background
    for (int py = y0; py < y0 + CON_HEIGHT; py++)
    {
        for (int px = x0; px < x0 + CON_WIDTH; px++)
        {
            render_set_pixel(px, py, CON_BG_COLOR);
        }
    }

    for (int px = x0; px < x0 + CON_WIDTH; px++)
    {
        render_set_pixel(px, y0, CON_BORDER);
        render_set_pixel(px, y0 + CON_HEIGHT - 1, CON_BORDER);
    }

    for (int py = y0; py < y0 + CON_HEIGHT; py++)
    {
        render_set_pixel(x0, py, CON_BORDER);
        render_set_pixel(x0 + CON_WIDTH - 1, py, CON_BORDER);
    }

    int pad = CON_PAD;
    int text_y = y0 + pad;

    int max_visible = CON_MAX_VISIBLE;

    int end_index = con->log_count - con->scroll_offset;
    if (end_index > con->log_count)
        end_index = con->log_count;

    int start_index = end_index - max_visible;
    if (start_index < 0)
        start_index = 0;

    static int last_offset = -1;
    if (con->scroll_offset != last_offset)
    {
        last_offset = con->scroll_offset;
    }

    for (int i = start_index; i < end_index; i++)
    {
        hud_draw_text(font, x0 + pad, text_y, con->log[i], CON_LOG_CLR);
        text_y += FONT_GLYPH_H + 1;
    }

    // Separator line above input
    int input_y = y0 + CON_HEIGHT - FONT_GLYPH_H - pad - 2;
    for (int px = x0 + 1; px < x0 + CON_WIDTH - 1; px++)
    {
        render_set_pixel(px, input_y - 2, CON_BORDER);
    }

    hud_draw_text(font, x0 + pad, input_y, ">", CON_PROMPT);

    hud_draw_text(font, x0 + pad + FONT_GLYPH_W + 2, input_y,
                  con->input, CON_TEXT_CLR);

    static int blink = 0;
    blink++;
    if ((blink / 20) % 2 == 0)
    {
        int cx = x0 + pad + FONT_GLYPH_W + 2 + con->cursor * FONT_GLYPH_W;
        hud_blit_rect(cx, input_y, FONT_GLYPH_W, FONT_GLYPH_H, CON_TEXT_CLR);
    }
}

static int load_demo_map(const char *path, CommandContext *ctx)
{
    if (!roninLoadWorldGeometryFromFile(ctx->engine, path))
        return 1;

    // Keep slot zero reserved for the map in the demo's numeric entity commands.
    memset(ctx->scene->entities, 0, sizeof(ctx->scene->entities));
    ctx->scene->count = 1;
    ctx->scene->entities[0].chunked = true;
    memset(ctx->hit_timers, 0, MAX_ENTITIES * sizeof(*ctx->hit_timers));
    *ctx->selected_entity = -1;
    ctx->camera->collider_count = 0;
    roninSetCameraCollisionEnabled(ctx->engine, true);
    roninSetCameraPosition(ctx->engine, (Vec3){0, 2, -5});
    roninSetCameraOrientation(ctx->engine, 0, 0);
    snprintf(ctx->current_map_path, LEVEL_MESH_PATH_MAX, "%s", path);
    return 0;
}

static void register_demo_entity(CommandContext *ctx, RoninEntityId entity)
{
    AABB bounds;
    roninSetEntityRotationSpeed(ctx->engine, entity, (Vec3){0, 0.8f, 0});
    if (roninGetEntityBounds(ctx->engine, entity, &bounds))
        camera_add_collider(ctx->camera, bounds);
}

static int load_demo_level(const char *path, CommandContext *ctx)
{
    Scene *scene = ctx->scene;
    Camera *camera = ctx->camera;
    Mesh *cube_mesh = ctx->cube_mesh;
    LevelData data;
    if (level_parse(path, &data) != 0)
        return 1;

    if (data.has_mesh)
    {
        if (load_demo_map(data.mesh_path, ctx) != 0)
            return 1;
    }
    else
    {
        // Keep static scenery when a level supplies only entity definitions.
        for (int i = 0; i < scene->count; i++)
        {
            if (scene->entities[i].pickable)
                scene->entities[i].active = false;
        }
    }

    // Spawn entities from definitions
    for (int i = 0; i < data.entity_count; i++)
    {
        EntityDef *def = &data.entities[i];
        Vec3 pos = {def->x, def->y, def->z};

        if (strcmp(def->type, "player_start") == 0)
        {
            roninSetCameraPosition(ctx->engine, pos);
            roninSetCameraOrientation(ctx->engine, def->rot_y * (3.14159265f / 180.0f),
                                      camera->pitch);
            LOG_INFO("Player start at (%.1f, %.1f, %.1f)", pos.x, pos.y, pos.z);
        }
        else if (strcmp(def->type, "teapot") == 0)
        {
            RoninEntityId entity = roninCreateEntityFromModel(ctx->engine, ctx->teapot, pos, 0.4f);
            if (entity)
                register_demo_entity(ctx, entity);
        }
        else if (strcmp(def->type, "cube") == 0)
        {
            if (cube_mesh)
            {
                int idx = scene_add_mesh(scene, cube_mesh, pos, 1.0f);
                if (idx >= 0)
                    register_demo_entity(ctx, scene->entities[idx].id);
            }
        }
        else if (strcmp(def->type, "light_point") == 0)
        {
            LOG_INFO("Light point at (%.1f, %.1f, %.1f) - not implemented yet",
                     pos.x, pos.y, pos.z);
        }
        else
        {
            LOG_WARN("Unknown entity type: %s", def->type);
        }
    }

    LOG_INFO("Level loaded: %s", path);
    return 0;
}

static int save_demo_level(const char *path, const Scene *scene, const Camera *camera,
               const char *map_path)
{
    FILE *fp = fopen(path, "w");
    if (!fp)
    {
        LOG_ERROR("Failed to open file for writing: %s", path);
        return 1;
    }

    fprintf(fp, "# Level saved by engine\n\n");

    // Save map path if set
    if (map_path && map_path[0] != '\0')
    {
        fprintf(fp, "mesh %s\n\n", map_path);
    }

    // Save camera position and rotation
    if (camera)
    {
        fprintf(fp, "# Camera format: player_start <x> <y> <z> <yaw>\n");
        fprintf(fp, "player_start  %.2f  %.2f  %.2f   %.2f\n\n",
                camera->position.x, camera->position.y, camera->position.z,
                camera->yaw * (180.0f / 3.14159265f));
    }

    fprintf(fp, "# Entity format: entity <type> <x> <y> <z> <rot_y>\n");

    int saved = 0;
    for (int i = 0; i < scene->count; i++)
    {
        const Entity *ent = &scene->entities[i];
        if (!ent->active || !ent->pickable)
            continue;

        const char *type_str = NULL;
        if (ent->type == ENTITY_OBJ_MESH)
        {
            type_str = "teapot";
        }
        else if (ent->type == ENTITY_MESH && ent->render_mode == RENDER_FLAT_SHADED)
        {
            type_str = "cube";
        }

        if (type_str)
        {
            fprintf(fp, "entity %s  %.2f  %.2f  %.2f   %.1f\n",
                    type_str,
                    ent->position.x, ent->position.y, ent->position.z,
                    ent->rotation.y * (180.0f / 3.14159265f));
            saved++;
        }
    }

    fclose(fp);
    LOG_INFO("Level saved: %s (%d entities)", path, saved);
    return 0;
}

static bool parse_dimension(const char *token, int *dimension)
{
    char *end;
    errno = 0;
    long value = strtol(token, &end, 10);
    if (end == token || *end != '\0' || errno == ERANGE || value <= 0 || value > INT_MAX)
        return false;

    *dimension = (int)value;
    return true;
}

// Tokenize input and dispatch commands
void console_execute(Console *con, CommandContext *ctx)
{
    if (con->cursor == 0)
        return;

    char cmd[CONSOLE_INPUT_MAX];
    strncpy(cmd, con->input, CONSOLE_INPUT_MAX);
    cmd[CONSOLE_INPUT_MAX - 1] = '\0';

    // Echo command to log
    char echo[CONSOLE_LOG_LINE_LEN];
    snprintf(echo, sizeof(echo), "> %.60s", cmd);
    console_log(con, "%s", echo);

    LOG_INFO("Console command: %s", cmd);

    // Tokenize (space-separated)
    char *tokens[8] = {0};
    int ntokens = 0;
    char *tok = strtok(cmd, " \t");
    while (tok && ntokens < 8)
    {
        tokens[ntokens++] = tok;
        tok = strtok(NULL, " \t");
    }

    if (ntokens == 0)
    {
        console_clear_input(con);
        return;
    }

    // --- help ---
    if (strcmp(tokens[0], "help") == 0)
    {
        console_log(con, "Commands:");
        console_log(con, " help               - show this");
        console_log(con, " spawn teapot       - add teapot");
        console_log(con, " move <#|sel> x y z - move entity");
        console_log(con, " deselect           - clear sel");
        console_log(con, " fly                - toggle fly");
        console_log(con, " fly_speed <N>      - fly speed");
        console_log(con, " set speed <N>      - game speed");
        console_log(con, " fog <0|1>          - toggle fog");
        console_log(con, " fog_dist <st> <en> - fog distance");
        console_log(con, " fog_color <hex>    - fog color");
        console_log(con, " skybox <top> <bot> - skybox colors");
        console_log(con, " vsync <0/1>        - vsync");
        console_log(con, " simd <0/1>         - (experimental)");
        console_log(con, " threads <0/1>      - multithreading");
        console_log(con, " threads_count <N>  - set thread count");
        console_log(con, " resolution <W> <H> - render size");
        console_log(con, " toggle wireframe   - wireframe");
        console_log(con, " toggle backface    - backface cull");
        console_log(con, " toggle aabb        - bounding box");
        console_log(con, " toggle rays        - ray debug vis");
        console_log(con, " toggle debug       - toggle HUD");
        console_log(con, " toggle tiles       - tile debug vis");
        console_log(con, " load <file>        - load level/map");
        console_log(con, " save_level <file>  - save (.lvl)");
        console_log(con, " resume             - back to game");
        console_log(con, " quit               - exit");
    }
    // --- quit ---
    else if (strcmp(tokens[0], "quit") == 0 || strcmp(tokens[0], "exit") == 0)
    {
        roninRequestWindowClose(ctx->engine);
    }
    // --- resume ---
    else if (strcmp(tokens[0], "resume") == 0 || strcmp(tokens[0], "close") == 0)
    {
        *ctx->state = GAME_STATE_PLAYING;
    }
    // --- spawn teapot ---
    else if (strcmp(tokens[0], "spawn") == 0 && ntokens >= 2 &&
             strcmp(tokens[1], "teapot") == 0)
    {
        // Spawn at camera position + 5 units forward, at camera height
        Vec3 spawn_pos = vec3_add(roninGetCameraPosition(ctx->engine),
                                  vec3_mul(roninGetCameraForwardDirection(ctx->engine), 5.0f));
        spawn_pos.y -= 1.0f;

        RoninEntityId entity = roninCreateEntityFromModel(ctx->engine, ctx->teapot, spawn_pos, 0.4f);
        if (entity)
        {
            register_demo_entity(ctx, entity);
            console_log(con, "Spawned teapot at (%.1f, %.1f, %.1f)",
                        spawn_pos.x, spawn_pos.y, spawn_pos.z);
        }
        else
        {
            console_log(con, "ERROR: scene full");
        }
    }
    // --- set speed <N> ---
    else if (strcmp(tokens[0], "set") == 0 && ntokens >= 3 &&
             strcmp(tokens[1], "speed") == 0)
    {
        float spd = (float)atof(tokens[2]);
        for (int i = 0; i < ctx->scene->count; i++)
        {
            Entity *ent = &ctx->scene->entities[i];
            Vec3 rs = ent->rotation_speed;
            if (rs.x != 0 || rs.y != 0 || rs.z != 0)
            {
                float len = vec3_length(rs);
                if (len > 0.001f)
                {
                    Vec3 dir = vec3_normalize(rs);
                    ent->rotation_speed = vec3_mul(dir, spd);
                }
            }
        }
        console_log(con, "Rotation speed set to %.2f", spd);
    }
    // --- toggle wireframe ---
    else if (strcmp(tokens[0], "toggle") == 0 && ntokens >= 2 &&
             strcmp(tokens[1], "wireframe") == 0)
    {
        con->wireframe = !con->wireframe;
        console_log(con, "Wireframe: %s", con->wireframe ? "ON" : "OFF");
    }
    // --- toggle backface ---
    else if (strcmp(tokens[0], "toggle") == 0 && ntokens >= 2 &&
             strcmp(tokens[1], "backface") == 0)
    {
        con->backface_cull = !con->backface_cull;
        console_log(con, "Backface culling: %s", con->backface_cull ? "ON" : "OFF");
    }
    // --- toggle aabb ---
    else if (strcmp(tokens[0], "toggle") == 0 && ntokens >= 2 &&
             strcmp(tokens[1], "aabb") == 0)
    {
        if (ctx->debug_aabb)
        {
            *ctx->debug_aabb = !(*ctx->debug_aabb);
            console_log(con, "AABB debug: %s", *ctx->debug_aabb ? "ON" : "OFF");
        }
    }
    // --- toggle rays ---
    else if (strcmp(tokens[0], "toggle") == 0 && ntokens >= 2 &&
             strcmp(tokens[1], "rays") == 0)
    {
        con->debug_rays = !con->debug_rays;
        console_log(con, "Ray debug: %s", con->debug_rays ? "ON" : "OFF");
    }
    // --- toggle debug ---
    else if (strcmp(tokens[0], "toggle") == 0 && ntokens >= 2 &&
             strcmp(tokens[1], "debug") == 0)
    {
        con->show_debug = !con->show_debug;
        console_log(con, "Debug info: %s", con->show_debug ? "ON" : "OFF");
    }
    // --- toggle tiles ---
    else if (strcmp(tokens[0], "toggle") == 0 && ntokens >= 2 &&
             strcmp(tokens[1], "tiles") == 0)
    {
        con->debug_tiles = !con->debug_tiles;
        console_log(con, "Tile debug: %s", con->debug_tiles ? "ON" : "OFF");
    }
    // --- deselect ---
    else if (strcmp(tokens[0], "deselect") == 0)
    {
        if (ctx->selected_entity)
            *ctx->selected_entity = -1;
        console_log(con, "Selection cleared");
    }
    // --- load <filename> ---
    else if (strcmp(tokens[0], "load") == 0 && ntokens >= 2)
    {
        char *ext = strrchr(tokens[1], '.');
        if (ext && strcmp(ext, ".lvl") == 0)
        {
            if (load_demo_level(tokens[1], ctx) == 0)
                console_log(con, "Loaded level: %s", tokens[1]);
            else
                console_log(con, "ERROR loading level: %s", tokens[1]);
        }
        else if (ext && strcmp(ext, ".obj") == 0)
        {
            if (load_demo_map(tokens[1], ctx) == 0)
            {
                console_log(con, "Loaded map: %s", tokens[1]);
            }
            else
                console_log(con, "ERROR loading map: %s", tokens[1]);
        }
        else
        {
            console_log(con, "Unknown file type: %s (use .lvl or .obj)", tokens[1]);
        }
    }
    // --- load_level <filename> ---
    else if (strcmp(tokens[0], "load_level") == 0 && ntokens >= 2)
    {
        if (load_demo_level(tokens[1], ctx) == 0)
        {
            console_log(con, "Loaded: %s", tokens[1]);
        }
        else
        {
            console_log(con, "ERROR loading: %s", tokens[1]);
        }
    }
    // --- save_level <filename> ---
    else if (strcmp(tokens[0], "save_level") == 0 && ntokens >= 2)
    {
        if (save_demo_level(tokens[1], ctx->scene, ctx->camera,
                       ctx->current_map_path) == 0)
        {
            console_log(con, "Saved: %s", tokens[1]);
        }
        else
        {
            console_log(con, "ERROR saving: %s", tokens[1]);
        }
    }
    // --- load_map <obj_path> ---
    else if (strcmp(tokens[0], "load_map") == 0 && ntokens >= 2)
    {
        // Warn if loading .lvl with load_map
        char *ext = strrchr(tokens[1], '.');
        if (ext && strcmp(ext, ".lvl") == 0)
        {
            console_log(con, "ERROR: Use 'load_level' for .lvl files!");
        }
        else if (load_demo_map(tokens[1], ctx) == 0)
        {
            console_log(con, "Map loaded: %s", tokens[1]);
        }
        else
        {
            console_log(con, "ERROR loading map: %s", tokens[1]);
        }
    }
    // --- move <entity#|selected> <x> <y> <z> ---
    else if (strcmp(tokens[0], "move") == 0 && ntokens >= 4)
    {
        int ent_idx = -1;

        // Check if using selected entity or entity number
        if (strcmp(tokens[1], "selected") == 0 || strcmp(tokens[1], "sel") == 0)
        {
            ent_idx = *ctx->selected_entity;
        }
        else
        {
            ent_idx = atoi(tokens[1]);
        }

        if (ent_idx >= 0 && ent_idx < ctx->scene->count &&
            ctx->scene->entities[ent_idx].active)
        {
            float x = (float)atof(tokens[2]);
            float y = (float)atof(tokens[3]);
            float z = ntokens >= 5 ? (float)atof(tokens[4]) : 0.0f;
            if (!roninSetEntityPosition(ctx->engine, ctx->scene->entities[ent_idx].id, (Vec3){x, y, z}))
            {
                console_log(con, "ERROR: invalid entity position");
                console_clear_input(con);
                return;
            }
            console_log(con, "Entity %d -> (%.1f, %.1f, %.1f)", ent_idx, x, y, z);
        }
        else
        {
            console_log(con, "Invalid entity: %s", tokens[1]);
        }
    }
    // --- fly ---
    else if (strcmp(tokens[0], "fly") == 0)
    {
        roninSetCameraCollisionEnabled(ctx->engine, ctx->camera->fly_mode);
        console_log(con, "Fly mode: %s", ctx->camera->fly_mode ? "ON" : "OFF");
    }
    // --- fly_speed <N> ---
    else if (strcmp(tokens[0], "fly_speed") == 0 && ntokens >= 2)
    {
        float spd = (float)atof(tokens[1]);
        if (spd < 0.1f)
            spd = 0.1f;
        ctx->camera->fly_speed = spd;
        console_log(con, "Fly speed set to %.2f", spd);
    }
    // --- fog <0/1> ---
    else if (strcmp(tokens[0], "fog") == 0 && ntokens >= 2)
    {
        bool en = atoi(tokens[1]) != 0;
        RoninFogConfiguration fog = roninGetFogConfiguration(ctx->engine);
        fog.enabled = en;
        roninSetFogConfiguration(ctx->engine, fog);
        console_log(con, "Fog: %s", en ? "ON" : "OFF");
    }
    // --- fog_dist <start> <end> ---
    else if (strcmp(tokens[0], "fog_dist") == 0 && ntokens >= 3)
    {
        RoninFogConfiguration fog = roninGetFogConfiguration(ctx->engine);
        fog.startDistance = (float)atof(tokens[1]);
        fog.endDistance = (float)atof(tokens[2]);
        if (roninSetFogConfiguration(ctx->engine, fog))
            console_log(con, "Fog dist: %.1f - %.1f", fog.startDistance, fog.endDistance);
        else
            console_log(con, "ERROR: invalid fog distances");
    }
    // --- fog_color <hex> ---
    else if (strcmp(tokens[0], "fog_color") == 0 && ntokens >= 2)
    {
        uint32_t color = (uint32_t)strtoul(tokens[1], NULL, 16);
        // Ensure alpha is fully opaque if user didn't provide it
        if ((color & 0xFF000000) == 0)
            color |= 0xFF000000;

        RoninFogConfiguration fog = roninGetFogConfiguration(ctx->engine);
        fog.color = color;
        roninSetFogConfiguration(ctx->engine, fog);
        console_log(con, "Fog color: %08X", color);
    }
    // --- skybox <top_hex> <bottom_hex> ---
    else if (strcmp(tokens[0], "skybox") == 0 && ntokens >= 3)
    {
        uint32_t top = (uint32_t)strtoul(tokens[1], NULL, 16);
        uint32_t bottom = (uint32_t)strtoul(tokens[2], NULL, 16);
        if ((top & 0xFF000000) == 0)
            top |= 0xFF000000;
        if ((bottom & 0xFF000000) == 0)
            bottom |= 0xFF000000;

        roninSetSkyboxColors(ctx->engine, top, bottom);
        console_log(con, "Skybox set");
    }
    // --- vsync <0/1> ---
    else if (strcmp(tokens[0], "vsync") == 0 && ntokens >= 2)
    {
        int enable = atoi(tokens[1]);
        if (roninSetVerticalSyncEnabled(ctx->engine, enable != 0))
            console_log(con, "VSync set to %s", enable ? "ON" : "OFF");
        else
            console_log(con, "VSync error: %s", SDL_GetError());
    }
    // --- simd <0/1> ---
    else if (strcmp(tokens[0], "simd") == 0 && ntokens >= 2)
    {
        bool enable = atoi(tokens[1]) != 0;
        if (roninSetSIMDEnabled(ctx->engine, enable))
            console_log(con, "SIMD: %s", enable ? "ON" : "OFF");
        else
            console_log(con, "SIMD unavailable");
    }
    // --- threads <0/1> ---
    else if (strcmp(tokens[0], "threads") == 0 && ntokens >= 2)
    {
        bool enable = atoi(tokens[1]) != 0;
        if (roninSetMultithreadingEnabled(ctx->engine, enable))
            console_log(con, "Threaded rasterizer: %s (%d workers)",
                        enable ? "ON" : "OFF", roninGetWorkerThreadCount(ctx->engine));
        else
            console_log(con, "No render workers available");
    }
    // -- threads_count <N> ---
    else if (strcmp(tokens[0], "threads_count") == 0 && ntokens >= 2)
    {
        int count = atoi(tokens[1]);
        if (count < 1)
            count = 1;
        if (count > MAX_WORKER_THREADS)
            count = MAX_WORKER_THREADS;
        bool resized = roninSetWorkerThreadCount(ctx->engine, count);
        console_log(con, resized ? "Thread pool resized: %d workers" : "Worker resize incomplete: %d workers",
                    roninGetWorkerThreadCount(ctx->engine));
    } // --- resolution <w> <h> ---
    else if (strcmp(tokens[0], "resolution") == 0)
    {
        int w, h;
        if (ntokens != 3 || !parse_dimension(tokens[1], &w) ||
            !parse_dimension(tokens[2], &h) || render_resolution_pixels(w, h) == 0)
        {
            console_log(con, "Usage: resolution <W> <H> (minimum 80x60, within limits)");
        }
        else
        {
            ctx->resolution_width = w;
            ctx->resolution_height = h;
        }
    } // --- unknown command ---
    else
    {
        console_log(con, "Unknown command: %s", tokens[0]);
        console_log(con, "Type 'help' for commands.");
    }

    console_clear_input(con);
}
