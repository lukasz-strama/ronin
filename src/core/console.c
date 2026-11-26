#include "core/console.h"
#include "core/log.h"
#include "core/threads.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>

// Console overlay dimensions (in render-space pixels)
#define CON_MARGIN_X 6
#define CON_MARGIN_Y 6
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

#define CON_GLYPH_WIDTH 8
#define CON_GLYPH_HEIGHT 8
#define CON_PAD 4
#define CON_MAX_VISIBLE ((CON_HEIGHT - CON_GLYPH_HEIGHT - CON_PAD * 3) / (CON_GLYPH_HEIGHT + 1))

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

void console_draw(RoninEngine *engine, const Console *con)
{
    int render_width;
    roninGetRenderResolution(engine, &render_width, NULL);
    int width = render_width - CON_MARGIN_X * 2;
    int x0 = CON_MARGIN_X;
    int y0 = CON_MARGIN_Y;
    roninDrawFilledRectangle(engine, x0, y0, width, CON_HEIGHT, CON_BG_COLOR);
    roninDrawRectangle(engine, x0, y0, width, CON_HEIGHT, CON_BORDER);

    int text_y = y0 + CON_PAD;
    int end_index = con->log_count - con->scroll_offset;
    int start_index = end_index - CON_MAX_VISIBLE;
    if (start_index < 0)
        start_index = 0;

    for (int i = start_index; i < end_index; i++)
    {
        roninDrawText(engine, con->log[i], x0 + CON_PAD, text_y, CON_LOG_CLR);
        text_y += CON_GLYPH_HEIGHT + 1;
    }

    int input_y = y0 + CON_HEIGHT - CON_GLYPH_HEIGHT - CON_PAD - 2;
    roninDrawLine(engine, x0 + 1, input_y - 2, x0 + width - 2, input_y - 2, CON_BORDER);
    roninDrawText(engine, ">", x0 + CON_PAD, input_y, CON_PROMPT);
    int input_x = x0 + CON_PAD + CON_GLYPH_WIDTH + 2;
    roninDrawText(engine, con->input, input_x, input_y, CON_TEXT_CLR);

    static unsigned blink;
    blink++;
    if ((blink / 20) % 2 == 0)
        roninDrawFilledRectangle(engine, input_x + con->cursor * CON_GLYPH_WIDTH, input_y,
                                 CON_GLYPH_WIDTH, CON_GLYPH_HEIGHT, CON_TEXT_CLR);
}

bool demo_track_entity(CommandContext *ctx, RoninEntityId entity, const char *level_type)
{
    if (!entity)
        return false;
    if (ctx->entity_slot_count >= DEMO_ENTITY_SLOT_LIMIT)
    {
        roninDestroyEntity(ctx->engine, entity);
        return false;
    }

    ctx->entities[ctx->entity_slot_count++] = (DemoEntity){.id = entity, .level_type = level_type};
    return true;
}

int demo_get_entity_slot(const CommandContext *ctx, RoninEntityId entity)
{
    if (entity)
    {
        for (int i = 0; i < ctx->entity_slot_count; i++)
        {
            if (ctx->entities[i].id == entity)
                return i;
        }
    }
    return -1;
}

static int load_demo_map(const char *path, CommandContext *ctx)
{
    char *saved_path = malloc(strlen(path) + 1);
    if (!saved_path)
        return 1;
    strcpy(saved_path, path);

    if (!roninLoadWorldGeometryFromFile(ctx->engine, path))
    {
        free(saved_path);
        return 1;
    }

    RoninEntityId entity;
    while ((entity = roninGetEntityIdAtIndex(ctx->engine, 0)))
        roninDestroyEntity(ctx->engine, entity);

    // Slot zero is reserved for the world in the demo's numeric commands.
    memset(ctx->entities, 0, sizeof(ctx->entities));
    ctx->entity_slot_count = 1;
    ctx->selected_entity = RONIN_INVALID_ENTITY_ID;
    roninClearCameraColliders(ctx->engine);
    roninSetCameraCollisionEnabled(ctx->engine, true);
    roninSetCameraPosition(ctx->engine, (Vec3){0, 2, -5});
    roninSetCameraOrientation(ctx->engine, 0, 0);
    free(ctx->current_map_path);
    ctx->current_map_path = saved_path;
    return 0;
}

static bool spawn_demo_entity(CommandContext *ctx, const RoninModel *model, Vec3 position,
                              float scale, const char *level_type)
{
    RoninEntityId entity = roninCreateEntityFromModel(ctx->engine, model, position, scale);
    if (!demo_track_entity(ctx, entity, level_type))
        return false;

    AABB bounds;
    roninSetEntityRotationSpeed(ctx->engine, entity, (Vec3){0, 0.8f, 0});
    if (roninGetEntityBounds(ctx->engine, entity, &bounds))
        roninAddCameraCollider(ctx->engine, bounds);
    return true;
}

static int load_demo_level(const char *path, CommandContext *ctx)
{
    RoninEngine *engine = ctx->engine;
    RoninLevel *level = roninLoadLevelFromFile(engine, path);
    if (!level)
        return 1;

    const char *geometry = roninGetLevelWorldGeometryPath(engine, level);
    if (geometry)
    {
        if (load_demo_map(geometry, ctx) != 0)
        {
            roninUnloadLevel(engine, level);
            return 1;
        }
    }
    else
    {
        // Keep static scenery when the level supplies only entity definitions.
        for (int i = 0; i < ctx->entity_slot_count; i++)
        {
            RoninEntityId entity = ctx->entities[i].id;
            if (roninIsEntityPickable(engine, entity))
                roninDestroyEntity(engine, entity);
        }
        ctx->selected_entity = RONIN_INVALID_ENTITY_ID;
    }

    Vec3 position;
    float yaw, pitch;
    if (roninGetLevelPlayerStart(engine, level, &position, &yaw))
    {
        roninGetCameraOrientation(engine, NULL, &pitch);
        roninSetCameraPosition(engine, position);
        roninSetCameraOrientation(engine, yaw, pitch);
        LOG_INFO("Player start at (%.1f, %.1f, %.1f)", position.x, position.y, position.z);
    }

    int count = roninGetLevelEntityCount(engine, level);
    for (int i = 0; i < count; i++)
    {
        RoninLevelEntityDefinition definition;
        if (!roninGetLevelEntityDefinition(engine, level, i, &definition))
            continue;
        if (strcmp(definition.type, "teapot") == 0)
            spawn_demo_entity(ctx, ctx->teapot, definition.position, 0.4f, "teapot");
        else if (strcmp(definition.type, "cube") == 0)
            spawn_demo_entity(ctx, ctx->cube, definition.position, 1.0f, "cube");
        else if (strcmp(definition.type, "light_point") == 0)
            LOG_INFO("Light point at (%.1f, %.1f, %.1f) - not implemented yet",
                     definition.position.x, definition.position.y, definition.position.z);
        else
            LOG_WARN("Unknown entity type: %s", definition.type);
    }

    roninUnloadLevel(engine, level);
    LOG_INFO("Level loaded: %s", path);
    return 0;
}

static int save_demo_level(const char *path, const CommandContext *ctx)
{
    FILE *fp = fopen(path, "w");
    if (!fp)
    {
        LOG_ERROR("Failed to open file for writing: %s", path);
        return 1;
    }

    fprintf(fp, "# Level saved by engine\n\n");
    if (ctx->current_map_path)
        fprintf(fp, "mesh %s\n\n", ctx->current_map_path);

    Vec3 camera_position = roninGetCameraPosition(ctx->engine);
    float yaw;
    roninGetCameraOrientation(ctx->engine, &yaw, NULL);
    fprintf(fp, "# Camera format: player_start <x> <y> <z> <yaw>\n");
    fprintf(fp, "player_start  %.2f  %.2f  %.2f   %.2f\n\n",
            camera_position.x, camera_position.y, camera_position.z,
            yaw * (180.0f / 3.14159265f));
    fprintf(fp, "# Entity format: entity <type> <x> <y> <z> <rot_y>\n");

    int saved = 0;
    for (int i = 0; i < ctx->entity_slot_count; i++)
    {
        const DemoEntity *entity = &ctx->entities[i];
        Vec3 position, rotation;
        if (entity->level_type && roninIsEntityPickable(ctx->engine, entity->id) &&
            roninGetEntityPosition(ctx->engine, entity->id, &position) &&
            roninGetEntityRotation(ctx->engine, entity->id, &rotation))
        {
            fprintf(fp, "entity %s  %.2f  %.2f  %.2f   %.1f\n",
                    entity->level_type, position.x, position.y, position.z,
                    rotation.y * (180.0f / 3.14159265f));
            saved++;
        }
    }

    if (fclose(fp) != 0)
        return 1;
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

        if (spawn_demo_entity(ctx, ctx->teapot, spawn_pos, 0.4f, "teapot"))
        {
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
        int count = roninGetEntityCount(ctx->engine);
        for (int i = 0; i < count; i++)
        {
            RoninEntityId entity = roninGetEntityIdAtIndex(ctx->engine, i);
            Vec3 rotation_speed;
            if (roninGetEntityRotationSpeed(ctx->engine, entity, &rotation_speed) &&
                vec3_length(rotation_speed) > 0.001f)
                roninSetEntityRotationSpeed(ctx->engine, entity,
                                            vec3_mul(vec3_normalize(rotation_speed), spd));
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
        ctx->selected_entity = RONIN_INVALID_ENTITY_ID;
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
        if (save_demo_level(tokens[1], ctx) == 0)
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
            ent_idx = demo_get_entity_slot(ctx, ctx->selected_entity);
        }
        else
        {
            ent_idx = atoi(tokens[1]);
        }

        RoninEntityId entity = ent_idx >= 0 && ent_idx < ctx->entity_slot_count ?
            ctx->entities[ent_idx].id : RONIN_INVALID_ENTITY_ID;
        if (roninIsEntityValid(ctx->engine, entity))
        {
            float x = (float)atof(tokens[2]);
            float y = (float)atof(tokens[3]);
            float z = ntokens >= 5 ? (float)atof(tokens[4]) : 0.0f;
            if (!roninSetEntityPosition(ctx->engine, entity, (Vec3){x, y, z}))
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
        bool fly_mode = roninIsCameraCollisionEnabled(ctx->engine);
        roninSetCameraCollisionEnabled(ctx->engine, !fly_mode);
        console_log(con, "Fly mode: %s", fly_mode ? "ON" : "OFF");
    }
    // --- fly_speed <N> ---
    else if (strcmp(tokens[0], "fly_speed") == 0 && ntokens >= 2)
    {
        float spd = (float)atof(tokens[1]);
        if (spd < 0.1f)
            spd = 0.1f;
        if (roninSetCameraFlySpeed(ctx->engine, spd))
            console_log(con, "Fly speed set to %.2f", spd);
        else
            console_log(con, "ERROR: invalid fly speed");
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
            !parse_dimension(tokens[2], &h))
        {
            console_log(con, "Usage: resolution <W> <H> (minimum 80x60, within limits)");
        }
        else if (roninSetRenderResolution(ctx->engine, w, h))
        {
            console_log(con, "Resolution: %dx%d", w, h);
        }
        else
        {
            console_log(con, "Resolution change to %dx%d failed", w, h);
        }
    } // --- unknown command ---
    else
    {
        console_log(con, "Unknown command: %s", tokens[0]);
        console_log(con, "Type 'help' for commands.");
    }

    console_clear_input(con);
}
