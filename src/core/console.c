#include "core/console.h"
#include "core/log.h"
#include "core/level.h"
#include "core/threads.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <inttypes.h>
#include <math.h>

// Console overlay dimensions (in render-space pixels)
#define CON_MARGIN_X 6
#define CON_MARGIN_Y 6
#define CON_HEIGHT 120
#define CON_BG_COLOR 0xDD0A0A0A
#define CON_BORDER 0xFF333333
#define CON_TEXT_CLR 0xFF00FF00
#define CON_PROMPT 0xFFFFFF00
#define CON_LOG_CLR 0xFFAAAAAA
#define DEGREES_PER_RADIAN (180.0f / 3.14159265f)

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
    if (con->log_sink)
        con->log_sink(con->log[con->log_count]);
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
    int slot = ctx->entity_slot_count;
    if (slot >= DEMO_ENTITY_SLOT_LIMIT)
    {
        for (slot = ctx->first_entity_slot; slot < ctx->entity_slot_count; slot++)
            if (!ctx->entities[slot].id)
                break;
        if (slot == DEMO_ENTITY_SLOT_LIMIT)
        {
            roninDestroyEntity(ctx->engine, entity);
            return false;
        }
    }
    else
        ctx->entity_slot_count++;

    ctx->entities[slot] = (DemoEntity){.id = entity, .level_type = level_type, .collider_index = -1};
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

static void report_entity_line(Console *con, const char *format, ...)
{
    char line[CONSOLE_LOG_LINE_LEN];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);

    console_log(con, "%s", line);
    LOG_INFO("%s", line);
}

bool console_report_entity(Console *con, const CommandContext *ctx, RoninEntityId entity,
                           const char *action, const Vec3 *projectile_position)
{
    int slot = demo_get_entity_slot(ctx, entity);
    Vec3 position;
    if (slot < 0 || !roninGetEntityPosition(ctx->engine, entity, &position))
        return false;

    const char *type = ctx->entities[slot].level_type;
    report_entity_line(con, "%s entity #%d (%.16s, ID: %" PRIu64 ")",
                       action, slot, type ? type : "unknown", entity);
    if (projectile_position)
    {
        report_entity_line(con, "Entity position: (%.6g, %.6g, %.6g)", position.x, position.y, position.z);
        report_entity_line(con, "Projectile position: (%.6g, %.6g, %.6g)",
                           projectile_position->x, projectile_position->y, projectile_position->z);
    }
    else
    {
        report_entity_line(con, "Position: (%.6g, %.6g, %.6g)", position.x, position.y, position.z);
        Vec3 rotation;
        if (roninGetEntityRotation(ctx->engine, entity, &rotation))
            report_entity_line(con, "Rotation: (%.6g, %.6g, %.6g) deg",
                               (double)rotation.x * DEGREES_PER_RADIAN,
                               (double)rotation.y * DEGREES_PER_RADIAN,
                               (double)rotation.z * DEGREES_PER_RADIAN);
        float scale;
        if (roninGetEntityScale(ctx->engine, entity, &scale))
            report_entity_line(con, "Scale: %.6g", scale);
    }
    return true;
}

void demo_add_entity_collider(CommandContext *ctx, RoninEntityId entity)
{
    int slot = demo_get_entity_slot(ctx, entity);
    if (slot < 0)
        return;
    int index = roninGetCameraColliderCount(ctx->engine);
    if (roninAddCameraColliderFromEntity(ctx->engine, entity))
        ctx->entities[slot].collider_index = index;
}

static void update_demo_collider(CommandContext *ctx, int index, const AABB *replacement)
{
    AABB colliders[MAX_COLLIDERS];
    int count = roninGetCameraColliderCount(ctx->engine);
    if (index < 0 || index >= count)
        return;
    for (int i = 0; i < count; i++)
        roninGetCameraColliderBounds(ctx->engine, i, &colliders[i]);

    roninClearCameraColliders(ctx->engine);
    for (int i = 0; i < count; i++)
    {
        if (i != index)
            roninAddCameraCollider(ctx->engine, colliders[i]);
        else if (replacement)
            roninAddCameraCollider(ctx->engine, *replacement);
    }
    if (!replacement)
        for (int i = 0; i < ctx->entity_slot_count; i++)
            if (ctx->entities[i].collider_index > index)
                ctx->entities[i].collider_index--;
}

void demo_refresh_entity_collider(CommandContext *ctx, RoninEntityId entity)
{
    int slot = demo_get_entity_slot(ctx, entity);
    AABB bounds;
    if (slot >= 0 && ctx->entities[slot].collider_index >= 0 &&
        roninGetEntityBounds(ctx->engine, entity, &bounds))
    {
        bool finite = isfinite(bounds.min.x) && isfinite(bounds.min.y) && isfinite(bounds.min.z) &&
                      isfinite(bounds.max.x) && isfinite(bounds.max.y) && isfinite(bounds.max.z);
        update_demo_collider(ctx, ctx->entities[slot].collider_index, finite ? &bounds : NULL);
        if (!finite)
            ctx->entities[slot].collider_index = -1;
    }
}

bool demo_remove_entity(CommandContext *ctx, RoninEntityId entity)
{
    int slot = demo_get_entity_slot(ctx, entity);
    if (slot < 0 || !roninDestroyEntity(ctx->engine, entity))
        return false;

    update_demo_collider(ctx, ctx->entities[slot].collider_index, NULL);
    ctx->entities[slot] = (DemoEntity){.collider_index = -1};
    if (ctx->selected_entity == entity)
        ctx->selected_entity = RONIN_INVALID_ENTITY_ID;
    while (ctx->entity_slot_count > ctx->first_entity_slot &&
           !ctx->entities[ctx->entity_slot_count - 1].id)
        ctx->entity_slot_count--;
    return true;
}

static void clear_demo_level(CommandContext *ctx)
{
    if (ctx->current_level)
        roninUnloadLevel(ctx->engine, ctx->current_level);
    ctx->current_level = NULL;
    free(ctx->current_level_path);
    ctx->current_level_path = NULL;
}

static void clear_level_lights(CommandContext *ctx)
{
    roninDestroyLight(ctx->engine, ctx->level_sun);
    ctx->level_sun = RONIN_INVALID_LIGHT_ID;
    for (int i = 0; i < RENDER_MAX_LIGHTS - 1; i++)
    {
        roninDestroyLight(ctx->engine, ctx->level_lights[i]);
        ctx->level_lights[i] = RONIN_INVALID_LIGHT_ID;
    }
}

int load_demo_map(const char *path, CommandContext *ctx)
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

    clear_level_lights(ctx);
    clear_demo_level(ctx);
    RoninEntityId entity;
    while ((entity = roninGetEntityIdAtIndex(ctx->engine, 0)))
        roninDestroyEntity(ctx->engine, entity);

    // Slot zero is reserved for the world in the demo's numeric commands.
    memset(ctx->entities, 0, sizeof(ctx->entities));
    ctx->entity_slot_count = 1;
    ctx->first_entity_slot = 1;
    ctx->selected_entity = RONIN_INVALID_ENTITY_ID;
    roninClearCameraColliders(ctx->engine);
    roninSetCameraCollisionEnabled(ctx->engine, true);
    roninSetCameraPosition(ctx->engine, (Vec3){0, 2, -5});
    roninSetCameraOrientation(ctx->engine, 0, 0);
    free(ctx->current_map_path);
    ctx->current_map_path = saved_path;
    return 0;
}

RoninEntityId spawn_demo_entity(CommandContext *ctx, const RoninModel *model, Vec3 position,
                              float scale, const char *level_type)
{
    RoninEntityId entity = roninCreateEntityFromModel(ctx->engine, model, position, scale);
    if (!demo_track_entity(ctx, entity, level_type))
        return RONIN_INVALID_ENTITY_ID;

    roninSetEntityRotationSpeed(ctx->engine, entity, (Vec3){0, 0.8f, 0});
    demo_add_entity_collider(ctx, entity);
    return entity;
}

static void spawn_level_sun(CommandContext *ctx, Vec3 toward_sun)
{
    RoninEngine *engine = ctx->engine;
    if (roninIsLightValid(engine, ctx->level_sun))
        return;

    RoninLightId sun = roninCreateDirectionalLight(engine, vec3_mul(toward_sun, -1.0f));
    if (!roninSetLightColor(engine, sun, 0xFFFFE4B8u) ||
        !roninSetLightIntensity(engine, sun, 0.24f))
    {
        roninDestroyLight(engine, sun);
        LOG_WARN("Could not create level sun");
        return;
    }

    ctx->level_sun = sun;
}

typedef struct
{
    bool snapshot, has_camera, has_lighting, has_fog, has_sky;
    float pitch, fov, speed;
    unsigned collision, shading;
    uint32_t ambient_color, sky_top, sky_bottom;
    float ambient;
    RoninFogConfiguration fog;
    int light_count;
    RenderLight lights[RENDER_MAX_LIGHTS];
} DemoLevelSettings;

static bool read_demo_level_settings(const char *path, DemoLevelSettings *settings)
{
    FILE *file = fopen(path, "r");
    if (!file)
        return false;

    char line[8192], key[32], extra;
    bool valid = true;
    while (valid && fgets(line, sizeof(line), file))
    {
        int offset;
        if (sscanf(line, "%31s %n", key, &offset) != 1)
            continue;
        const char *args = line + offset;
        if (strcmp(key, "scene_snapshot") == 0)
        {
            char version;
            valid = sscanf(args, "%c %c", &version, &extra) == 1 && version == '1';
            settings->snapshot = valid;
        }
        else if (strcmp(key, "camera_settings") == 0)
        {
            valid = sscanf(args, "%f %f %f %1u %c", &settings->pitch, &settings->fov,
                           &settings->speed, &settings->collision, &extra) == 4 &&
                    isfinite(settings->pitch) && settings->fov > 0 && settings->fov < 3.14159265f &&
                    isfinite(settings->speed) && settings->speed > 0 && settings->collision <= 1;
            settings->has_camera = true;
        }
        else if (strcmp(key, "lighting") == 0)
        {
            valid = sscanf(args, "%1u %8" SCNx32 " %f %c", &settings->shading,
                           &settings->ambient_color, &settings->ambient, &extra) == 3 &&
                    settings->shading <= RONIN_SHADING_PHONG &&
                    settings->ambient >= 0 && settings->ambient <= RENDER_MAX_LIGHT_INTENSITY;
            settings->has_lighting = true;
        }
        else if (strcmp(key, "light_source") == 0)
        {
            if (settings->light_count == RENDER_MAX_LIGHTS)
            {
                valid = false;
                break;
            }
            RenderLight *light = &settings->lights[settings->light_count++];
            unsigned type, enabled;
            valid = sscanf(args, "%1u %1u %8" SCNx32 " %f %f %f %f %f %f %f %f %f %f %c",
                           &type, &enabled, &light->color, &light->intensity,
                           &light->position.x, &light->position.y, &light->position.z,
                           &light->direction.x, &light->direction.y, &light->direction.z,
                           &light->range, &light->inner_angle, &light->outer_angle, &extra) == 13 &&
                    type <= RONIN_LIGHT_SPOT && enabled <= 1 &&
                    light->intensity >= 0 && light->intensity <= RENDER_MAX_LIGHT_INTENSITY &&
                    isfinite(light->position.x) && isfinite(light->position.y) && isfinite(light->position.z) &&
                    isfinite(light->direction.x) && isfinite(light->direction.y) && isfinite(light->direction.z) &&
                    (type == RONIN_LIGHT_POINT || light->direction.x || light->direction.y || light->direction.z) &&
                    (type == RONIN_LIGHT_DIRECTIONAL || (isfinite(light->range) && light->range > 0)) &&
                    (type != RONIN_LIGHT_SPOT || (light->inner_angle >= 0 &&
                     light->inner_angle < light->outer_angle && light->outer_angle <= 3.14159265f / 2 &&
                     cosf(light->inner_angle) > cosf(light->outer_angle)));
            if (valid)
            {
                light->type = (RenderLightType)type;
                light->enabled = enabled != 0;
            }
        }
        else if (strcmp(key, "fog") == 0)
        {
            unsigned enabled;
            valid = sscanf(args, "%1u %f %f %8" SCNx32 " %c", &enabled, &settings->fog.startDistance,
                           &settings->fog.endDistance, &settings->fog.color, &extra) == 4 &&
                    enabled <= 1 && isfinite(settings->fog.startDistance) &&
                    isfinite(settings->fog.endDistance) &&
                    settings->fog.endDistance > settings->fog.startDistance;
            settings->fog.enabled = valid && enabled != 0;
            settings->has_fog = true;
        }
        else if (strcmp(key, "skybox") == 0)
        {
            valid = sscanf(args, "%8" SCNx32 " %8" SCNx32 " %c", &settings->sky_top,
                           &settings->sky_bottom, &extra) == 2;
            settings->has_sky = true;
        }
    }

    valid = valid && !ferror(file);
    fclose(file);
    if (settings->has_lighting)
        valid = valid && settings->light_count > 0 && settings->lights[0].type == RENDER_LIGHT_DIRECTIONAL;
    else
        valid = valid && settings->light_count == 0;
    if (!valid)
        LOG_ERROR("Invalid demo settings in level: %s", path);
    return valid;
}

static bool apply_demo_level_settings(CommandContext *ctx, const DemoLevelSettings *settings)
{
    RoninEngine *engine = ctx->engine;
    if (settings->has_camera)
    {
        float yaw;
        roninGetCameraOrientation(engine, &yaw, NULL);
        if (!roninSetCameraOrientation(engine, yaw, settings->pitch) ||
            !roninSetCameraFieldOfView(engine, settings->fov) ||
            !roninSetCameraFlySpeed(engine, settings->speed))
            return false;
        roninSetCameraCollisionEnabled(engine, settings->collision != 0);
    }
    if (settings->has_fog)
        roninSetFogConfiguration(engine, settings->fog);
    if (settings->has_sky)
        roninSetSkyboxColors(engine, settings->sky_top, settings->sky_bottom);
    if (!settings->has_lighting)
        return true;

    RoninLightId default_light = roninGetDefaultDirectionalLight(engine);
    while (roninGetLightCount(engine) > 1)
        if (!roninDestroyLight(engine, roninGetLightIdAtIndex(engine, 1)))
            return false;
    roninSetShadingMode(engine, (RoninShadingMode)settings->shading);
    roninSetAmbientLightColor(engine, settings->ambient_color);
    roninSetAmbientLightIntensity(engine, settings->ambient);
    for (int i = 0; i < settings->light_count; i++)
    {
        const RenderLight *light = &settings->lights[i];
        RoninLightId id = default_light;
        if (i > 0)
        {
            switch (light->type)
            {
            case RENDER_LIGHT_DIRECTIONAL:
                id = roninCreateDirectionalLight(engine, light->direction);
                break;
            case RENDER_LIGHT_POINT:
                id = roninCreatePointLight(engine, light->position);
                break;
            case RENDER_LIGHT_SPOT:
                id = roninCreateSpotLight(engine, light->position, light->direction);
                break;
            }
            ctx->level_lights[i - 1] = id;
        }
        if (!roninSetLightColor(engine, id, light->color) ||
            !roninSetLightIntensity(engine, id, light->intensity) ||
            !roninSetLightEnabled(engine, id, light->enabled) ||
            (i == 0 && !roninSetLightSourceDirection(engine, id, light->direction)) ||
            (light->type != RENDER_LIGHT_DIRECTIONAL && !roninSetLightRange(engine, id, light->range)) ||
            (light->type == RENDER_LIGHT_SPOT &&
             !roninSetSpotLightConeAngles(engine, id, light->inner_angle, light->outer_angle)))
            return false;
    }
    return true;
}

int load_demo_level(const char *path, CommandContext *ctx)
{
    RoninEngine *engine = ctx->engine;
    DemoLevelSettings settings = {0};
    if (!read_demo_level_settings(path, &settings))
        return 1;
    RoninLevel *level = roninLoadLevelFromFile(engine, path);
    if (!level)
        return 1;

    char *level_path = malloc(strlen(path) + 1);
    if (!level_path)
    {
        roninUnloadLevel(engine, level);
        return 1;
    }
    strcpy(level_path, path);

    const char *geometry = roninGetLevelWorldGeometryPath(engine, level);
    if (geometry)
    {
        if (load_demo_map(geometry, ctx) != 0)
        {
            roninUnloadLevel(engine, level);
            free(level_path);
            return 1;
        }
    }
    else
    {
        clear_level_lights(ctx);
        if (settings.snapshot && ctx->current_map_path)
        {
            roninUnloadWorldGeometry(engine);
            free(ctx->current_map_path);
            ctx->current_map_path = NULL;
            ctx->first_entity_slot = 0;
        }
        // Legacy files without a mesh retain the current static scenery.
        int slots = ctx->entity_slot_count;
        for (int i = 0; i < slots; i++)
        {
            RoninEntityId entity = ctx->entities[i].id;
            if (settings.snapshot || ctx->entities[i].level_type || roninIsEntityPickable(engine, entity))
                demo_remove_entity(ctx, entity);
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
        bool teapot = strcmp(definition.type, "teapot") == 0;
        bool floor_tile = strcmp(definition.type, "floor_tile") == 0;
        if (teapot || floor_tile || strcmp(definition.type, "cube") == 0)
        {
            float scale = definition.hasProperties ? definition.scale : teapot ? 0.4f : 1.0f;
            RoninEntityId entity;
            if (floor_tile)
            {
                entity = roninCreateEntityFromModel(engine, ctx->floor_tile, definition.position, scale);
                if (!demo_track_entity(ctx, entity, NULL))
                    entity = RONIN_INVALID_ENTITY_ID;
                if (entity)
                {
                    roninSetEntityTexture(engine, entity, ctx->floor_texture, 0.5f);
                    roninSetEntityWorldSpaceTextureEnabled(engine, entity, true);
                    roninSetEntityPickable(engine, entity, false);
                }
            }
            else
                entity = spawn_demo_entity(ctx, teapot ? ctx->teapot : ctx->cube, definition.position,
                                           scale, teapot ? "teapot" : "cube");
            if (!entity)
            {
                LOG_ERROR("Could not spawn level entity %s", definition.type);
                roninUnloadLevel(engine, level);
                free(level_path);
                return 1;
            }
            roninSetEntityRotation(engine, entity, definition.rotation);
            if (definition.hasProperties)
            {
                roninSetEntityRotationSpeed(engine, entity, definition.rotationSpeed);
                roninSetEntityPickable(engine, entity, definition.pickable);
                if (!teapot)
                    roninSetEntityWorldSpaceTextureEnabled(engine, entity, definition.worldSpaceTexture);
                if (definition.specularStrength >= 0)
                    roninSetEntitySpecularStrength(engine, entity, definition.specularStrength);
                if (definition.shininess >= 0)
                    roninSetEntityShininess(engine, entity, definition.shininess);
            }
            demo_refresh_entity_collider(ctx, entity);
        }
        else if (strcmp(definition.type, "light_sun") == 0)
        {
            if (!settings.has_lighting)
                spawn_level_sun(ctx, definition.position);
        }
        else if (strcmp(definition.type, "light_point") == 0)
        {
            if (!settings.has_lighting)
            {
                int slot = 0;
                while (slot < RENDER_MAX_LIGHTS - 1 && ctx->level_lights[slot])
                    slot++;
                if (slot < RENDER_MAX_LIGHTS - 1)
                    ctx->level_lights[slot] = roninCreatePointLight(engine, definition.position);
                if (slot == RENDER_MAX_LIGHTS - 1 || !ctx->level_lights[slot])
                    LOG_WARN("Could not create level point light");
            }
        }
        else
            LOG_WARN("Unknown entity type: %s", definition.type);
    }

    if (!apply_demo_level_settings(ctx, &settings))
    {
        LOG_ERROR("Could not apply demo settings from %s", path);
        roninUnloadLevel(engine, level);
        free(level_path);
        return 1;
    }

    clear_demo_level(ctx);
    ctx->current_level = level;
    ctx->current_level_path = level_path;
    LOG_INFO("Level loaded: %s", path);
    return 0;
}

int save_demo_level(const char *path, const CommandContext *ctx)
{
    char *map_path = ctx->current_map_path ? realpath(ctx->current_map_path, NULL) : NULL;
    if (ctx->current_map_path && (!map_path || strlen(map_path) >= LEVEL_MESH_PATH_MAX ||
                                  strpbrk(map_path, "\"\r\n")))
    {
        LOG_ERROR("Cannot save the current map path");
        free(map_path);
        return 1;
    }

    FILE *fp = fopen(path, "w");
    if (!fp)
    {
        LOG_ERROR("Failed to open file for writing: %s", path);
        free(map_path);
        return 1;
    }

    RoninEngine *engine = ctx->engine;
    fprintf(fp, "# Level saved by engine\nscene_snapshot 1\n\n");
    if (map_path)
        fprintf(fp, "mesh \"%s\"\n\n", map_path);
    free(map_path);

    Vec3 camera_position = roninGetCameraPosition(engine);
    float yaw, pitch;
    roninGetCameraOrientation(engine, &yaw, &pitch);
    fprintf(fp, "# Camera: player_start position and yaw (degrees), then pitch and FOV (radians), speed and collision\n");
    fprintf(fp, "player_start %.9g %.9g %.9g %.9g\n",
            camera_position.x, camera_position.y, camera_position.z, yaw * DEGREES_PER_RADIAN);
    fprintf(fp, "camera_settings %.9g %.9g %.9g %d\n\n", pitch,
            roninGetCameraFieldOfView(engine), roninGetCameraFlySpeed(engine),
            roninIsCameraCollisionEnabled(engine));
    fprintf(fp, "# Entity: type, position, yaw; properties: pitch, roll (degrees), angular speed (rad/s),\n"
                "# scale, pickable, world UVs, specular and shininess (-1 inherits the model material)\n");

    int saved = 0;
    for (int i = 0; i < ctx->entity_slot_count; i++)
    {
        const DemoEntity *entity = &ctx->entities[i];
        Vec3 position, rotation, speed;
        float scale, specular = -1, shininess = -1;
        if (!roninGetEntityPosition(engine, entity->id, &position) ||
            !roninGetEntityRotation(engine, entity->id, &rotation) ||
            !roninGetEntityRotationSpeed(engine, entity->id, &speed) ||
            !roninGetEntityScale(engine, entity->id, &scale))
            continue;

        roninGetEntitySpecularStrength(engine, entity->id, &specular);
        roninGetEntityShininess(engine, entity->id, &shininess);
        fprintf(fp, "entity %s %.9g %.9g %.9g %.9g properties %.9g %.9g %.9g %.9g %.9g %.9g %d %d %.9g %.9g\n",
                entity->level_type ? entity->level_type : "floor_tile",
                position.x, position.y, position.z, rotation.y * DEGREES_PER_RADIAN,
                rotation.x * DEGREES_PER_RADIAN, rotation.z * DEGREES_PER_RADIAN, speed.x, speed.y, speed.z,
                scale, roninIsEntityPickable(engine, entity->id),
                roninIsEntityWorldSpaceTextureEnabled(engine, entity->id), specular, shininess);
        saved++;
    }

    RoninFogConfiguration fog = roninGetFogConfiguration(engine);
    uint32_t top, bottom;
    render_get_skybox(&top, &bottom);
    fprintf(fp, "\nfog %d %.9g %.9g %08" PRIx32 "\nskybox %08" PRIx32 " %08" PRIx32 "\n",
            fog.enabled, fog.startDistance, fog.endDistance, fog.color, top, bottom);
    fprintf(fp, "\nlighting %u %08" PRIx32 " %.9g\n", (unsigned)roninGetShadingMode(engine),
            roninGetAmbientLightColor(engine), roninGetAmbientLightIntensity(engine));
    fprintf(fp, "# Light: type (directional=0 point=1 spot=2), enabled, ARGB, intensity, position,\n"
                "# ray direction, range, inner and outer cone half-angles (radians). Default light first.\n");
    int lights = roninGetLightCount(engine);
    for (int i = 0; i < lights; i++)
    {
        RoninLightId id = roninGetLightIdAtIndex(engine, i);
        RoninLightType type;
        uint32_t color;
        float intensity, range = 0, inner = 0, outer = 0;
        Vec3 position = {0}, direction = {0};
        roninGetLightType(engine, id, &type);
        roninGetLightColor(engine, id, &color);
        roninGetLightIntensity(engine, id, &intensity);
        roninGetLightPosition(engine, id, &position);
        roninGetLightSourceDirection(engine, id, &direction);
        roninGetLightRange(engine, id, &range);
        roninGetSpotLightConeAngles(engine, id, &inner, &outer);
        fprintf(fp, "light_source %u %d %08" PRIx32 " %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n",
                (unsigned)type, roninIsLightEnabled(engine, id), color, intensity,
                position.x, position.y, position.z, direction.x, direction.y, direction.z,
                range, inner, outer);
    }

    bool failed = ferror(fp);
    if (fclose(fp) != 0 || failed)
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

static bool parse_decimal(const char *token, uint64_t max, uint64_t *output)
{
    if (*token < '0' || *token > '9')
        return false;

    char *end;
    errno = 0;
    uintmax_t value = strtoumax(token, &end, 10);
    if (errno || *end || value > max)
        return false;

    *output = (uint64_t)value;
    return true;
}

static bool parse_finite_float(const char *token, float *output)
{
    char *end;
    errno = 0;
    float value = strtof(token, &end);
    if (end == token || *end || errno || !isfinite(value))
        return false;

    *output = value;
    return true;
}

static bool parse_vector(char *const *tokens, Vec3 *output)
{
    return parse_finite_float(tokens[0], &output->x) &&
           parse_finite_float(tokens[1], &output->y) &&
           parse_finite_float(tokens[2], &output->z);
}

static bool parse_light_direction(const RoninEngine *engine, int count, char *const *args, Vec3 *direction)
{
    if (count == 3)
        return parse_vector(args, direction);
    if (count != 1)
        return false;

    const char *name = args[0];
    if (strcmp(name, "forward") == 0)
        *direction = roninGetCameraForwardDirection(engine);
    else if (strcmp(name, "backward") == 0)
        *direction = vec3_mul(roninGetCameraForwardDirection(engine), -1.0f);
    else if (strcmp(name, "right") == 0)
        *direction = roninGetCameraRightDirection(engine);
    else if (strcmp(name, "left") == 0)
        *direction = vec3_mul(roninGetCameraRightDirection(engine), -1.0f);
    else if (strcmp(name, "up") == 0)
        *direction = roninGetCameraUpDirection(engine);
    else if (strcmp(name, "down") == 0)
        *direction = vec3_mul(roninGetCameraUpDirection(engine), -1.0f);
    else
        return false;
    return true;
}

static bool parse_light_position(const RoninEngine *engine, int count, char *const *args, Vec3 *position)
{
    if (count == 3)
        return parse_vector(args, position);
    if (count == 1 && strcmp(args[0], "here") == 0)
    {
        *position = roninGetCameraPosition(engine);
        return true;
    }

    float distance;
    if (count != 2 || !parse_finite_float(args[1], &distance) || distance < 0.0f)
        return false;

    Vec3 axis;
    if (strcmp(args[0], "ahead") == 0)
        axis = roninGetCameraForwardDirection(engine);
    else if (strcmp(args[0], "above") == 0)
        axis = (Vec3){0, 1, 0};
    else if (strcmp(args[0], "below") == 0)
        axis = (Vec3){0, -1, 0};
    else if ((strcmp(args[0], "right") != 0 && strcmp(args[0], "left") != 0) ||
             !parse_light_direction(engine, 1, args, &axis))
        return false;

    *position = vec3_add(roninGetCameraPosition(engine), vec3_mul(axis, distance));
    return isfinite(position->x) && isfinite(position->y) && isfinite(position->z);
}

static bool parse_rgb(char *const *tokens, uint32_t *output)
{
    uint64_t r, g, b;
    if (!parse_decimal(tokens[0], 255, &r) || !parse_decimal(tokens[1], 255, &g) ||
        !parse_decimal(tokens[2], 255, &b))
        return false;

    *output = 0xFF000000u | (uint32_t)(r << 16 | g << 8 | b);
    return true;
}

static void log_rgb(Console *con, uint32_t color)
{
    console_log(con, "Color RGB: %u %u %u", (unsigned)((color >> 16) & 255),
                (unsigned)((color >> 8) & 255), (unsigned)(color & 255));
}

static void command_camera(Console *con, const RoninEngine *engine, int count, char *const *args)
{
    if (count != 1 || strcmp(args[0], "info") != 0)
    {
        console_log(con, " camera info - show camera pose and collision state");
        return;
    }

    Vec3 position = roninGetCameraPosition(engine);
    Vec3 forward = roninGetCameraForwardDirection(engine);
    Vec3 right = roninGetCameraRightDirection(engine);
    Vec3 up = roninGetCameraUpDirection(engine);
    float yaw, pitch;
    roninGetCameraOrientation(engine, &yaw, &pitch);

    console_log(con, "Camera:");
    console_log(con, "  Position: (%.6g, %.6g, %.6g)", position.x, position.y, position.z);
    console_log(con, "  Yaw: %.2f deg", (double)yaw * DEGREES_PER_RADIAN);
    console_log(con, "  Pitch: %.2f deg", pitch * DEGREES_PER_RADIAN);
    console_log(con, "  Forward: (%.2f, %.2f, %.2f)", forward.x, forward.y, forward.z);
    console_log(con, "  Right: (%.2f, %.2f, %.2f)", right.x, right.y, right.z);
    console_log(con, "  Up: (%.2f, %.2f, %.2f)", up.x, up.y, up.z);
    console_log(con, "  FOV: %.2f deg", roninGetCameraFieldOfView(engine) * DEGREES_PER_RADIAN);
    console_log(con, "  Collision: %s", roninIsCameraCollisionEnabled(engine) ? "ON" : "OFF");
    console_log(con, "  Grounded: %s", roninIsCameraGrounded(engine) ? "YES" : "NO");
}

static const char *const shading_names[] = {"unlit", "flat", "gouraud", "phong"};

static void command_shading(Console *con, RoninEngine *engine, int count, char *const *args)
{
    if (count == 0)
    {
        console_log(con, "Shading: %s", shading_names[roninGetShadingMode(engine)]);
        return;
    }
    if (count == 1)
    {
        for (int mode = RONIN_SHADING_UNLIT; mode <= RONIN_SHADING_PHONG; mode++)
        {
            if (strcmp(args[0], shading_names[mode]) == 0)
            {
                roninSetShadingMode(engine, (RoninShadingMode)mode);
                console_log(con, "Shading: %s", shading_names[mode]);
                return;
            }
        }
    }
    console_log(con, "Usage: shading [unlit|flat|gouraud|phong]");
}

static void command_ambient(Console *con, RoninEngine *engine, int count, char *const *args)
{
    if (count == 0)
    {
        console_log(con, "Ambient intensity: %.4g", roninGetAmbientLightIntensity(engine));
        log_rgb(con, roninGetAmbientLightColor(engine));
    }
    else if (count == 2 && strcmp(args[0], "intensity") == 0)
    {
        float intensity;
        if (parse_finite_float(args[1], &intensity) && roninSetAmbientLightIntensity(engine, intensity))
            console_log(con, "Ambient intensity: %.4g", intensity);
        else
            console_log(con, "Ambient intensity must be in [0, 1000]");
    }
    else if (count == 4 && strcmp(args[0], "color") == 0)
    {
        uint32_t color;
        if (parse_rgb(args + 1, &color))
        {
            roninSetAmbientLightColor(engine, color);
            log_rgb(con, color);
        }
        else
            console_log(con, "RGB channels must be integers in [0, 255]");
    }
    else
        console_log(con, "Usage: ambient [intensity <value>|color <r> <g> <b>]");
}

static const char *light_type_name(RoninLightType type)
{
    switch (type)
    {
    case RONIN_LIGHT_DIRECTIONAL: return "directional";
    case RONIN_LIGHT_POINT: return "point";
    case RONIN_LIGHT_SPOT: return "spot";
    }
    return "unknown";
}

static void log_light_pose(Console *con, const RoninEngine *engine, RoninLightId id, bool show_position)
{
    Vec3 vector;
    if (show_position && roninGetLightPosition(engine, id, &vector))
        console_log(con, "Position: (%.6g, %.6g, %.6g)", vector.x, vector.y, vector.z);
    if (roninGetLightSourceDirection(engine, id, &vector))
        console_log(con, "Ray direction: (%.4g, %.4g, %.4g)", vector.x, vector.y, vector.z);
}

static void command_light_info(Console *con, const RoninEngine *engine, RoninLightId id)
{
    RoninLightType type;
    if (!roninGetLightType(engine, id, &type))
        return;

    console_log(con, "Light %" PRIu64 " %s (%s)", id, light_type_name(type),
                roninIsLightEnabled(engine, id) ? "enabled" : "disabled");
    uint32_t color;
    if (roninGetLightColor(engine, id, &color))
        log_rgb(con, color);
    float value;
    if (roninGetLightIntensity(engine, id, &value))
        console_log(con, "Intensity: %.4g", value);
    if (roninGetLightRange(engine, id, &value))
        console_log(con, "Range: %.4g world units", value);
    log_light_pose(con, engine, id, true);
    float inner, outer;
    if (roninGetSpotLightConeAngles(engine, id, &inner, &outer))
        console_log(con, "Inner/outer half-angles: %.4g / %.4g degrees",
                    inner * (180.0f / 3.14159265f), outer * (180.0f / 3.14159265f));
}

static void command_light_add(Console *con, RoninEngine *engine, int count, char *const *args)
{
    Vec3 position, direction;
    RoninLightId id = RONIN_INVALID_LIGHT_ID;

    if (count >= 3 && strcmp(args[1], "directional") == 0 &&
        (count == 5 || (count == 3 && strcmp(args[2], "forward") == 0)) &&
        parse_light_direction(engine, count - 2, args + 2, &direction))
        id = roninCreateDirectionalLight(engine, direction);
    else if (count >= 3 && strcmp(args[1], "point") == 0 &&
             parse_light_position(engine, count - 2, args + 2, &position))
        id = roninCreatePointLight(engine, position);
    else if (count == 8 && strcmp(args[1], "spot") == 0 && parse_vector(args + 2, &position) &&
             parse_vector(args + 5, &direction))
        id = roninCreateSpotLight(engine, position, direction);
    else if (count >= 3 && strcmp(args[1], "spot") == 0 &&
             ((count == 3 && strcmp(args[2], "here") == 0) ||
              (count == 4 && strcmp(args[2], "ahead") == 0)) &&
             parse_light_position(engine, count - 2, args + 2, &position))
        id = roninCreateSpotLight(engine, position, roninGetCameraForwardDirection(engine));
    else
    {
        console_log(con, "Usage: light add directional dx dy dz | point x y z");
        console_log(con, "       light add spot x y z dx dy dz");
        console_log(con, "See 'light' for camera-relative forms.");
        return;
    }

    if (id == RONIN_INVALID_LIGHT_ID)
        console_log(con, "Could not create light: invalid direction or pool full");
    else
    {
        console_log(con, "Created %s light %" PRIu64, args[1], id);
        log_light_pose(con, engine, id, true);
    }
}

static void command_light_clear(RoninEngine *engine, bool reset)
{
    RoninLightId default_light = roninGetDefaultDirectionalLight(engine);
    for (int i = roninGetLightCount(engine) - 1; i >= 0; i--)
    {
        RoninLightId id = roninGetLightIdAtIndex(engine, i);
        if (id != default_light)
            roninDestroyLight(engine, id);
    }

    roninSetLightEnabled(engine, default_light, reset);
    roninSetAmbientLightIntensity(engine, reset ? 0.15f : 0.0f);
    if (reset)
    {
        roninSetAmbientLightColor(engine, 0xFFFFFFFFu);
        roninSetLightColor(engine, default_light, 0xFFFFFFFFu);
        roninSetLightIntensity(engine, default_light, 0.85f);
        roninSetLightDirection(engine, (Vec3){0.5f, 1.0f, -0.5f});
        roninSetShadingMode(engine, RONIN_SHADING_FLAT);
    }
}

static bool command_light_change(RoninEngine *engine, RoninLightId id, int count, char *const *args)
{
    const char *operation = args[0];
    if (count == 5 && strcmp(operation, "color") == 0)
    {
        uint32_t color;
        return parse_rgb(args + 2, &color) && roninSetLightColor(engine, id, color);
    }

    Vec3 vector;
    if (strcmp(operation, "position") == 0)
        return parse_light_position(engine, count - 2, args + 2, &vector) &&
               roninSetLightPosition(engine, id, vector);
    if (strcmp(operation, "move") == 0)
        return count == 5 && parse_vector(args + 2, &vector) && roninMoveLight(engine, id, vector);
    if (strcmp(operation, "direction") == 0)
        return parse_light_direction(engine, count - 2, args + 2, &vector) &&
               roninSetLightSourceDirection(engine, id, vector);

    if (count == 3 && strcmp(operation, "enable") == 0)
    {
        uint64_t enabled;
        return parse_decimal(args[2], 1, &enabled) && roninSetLightEnabled(engine, id, enabled != 0);
    }

    float value;
    if (count == 3 && parse_finite_float(args[2], &value))
    {
        if (strcmp(operation, "intensity") == 0)
            return roninSetLightIntensity(engine, id, value);
        if (strcmp(operation, "range") == 0)
            return roninSetLightRange(engine, id, value);
    }

    float inner, outer;
    if (count == 4 && strcmp(operation, "cone") == 0 &&
        parse_finite_float(args[2], &inner) && parse_finite_float(args[3], &outer))
        return roninSetSpotLightConeAngles(engine, id, inner * (3.14159265f / 180.0f),
                                          outer * (3.14159265f / 180.0f));

    return false;
}

static void command_light_help(Console *con)
{
    console_log(con, " light add directional dx dy dz | point x y z");
    console_log(con, " light add spot x y z dx dy dz");
    console_log(con, " light position|move|direction <id> x y z");
    console_log(con, " light add point / light position <id>:");
    console_log(con, "   here | ahead|right|left|above|below <distance>");
    console_log(con, " light add spot here | ahead <distance>");
    console_log(con, " light add directional forward");
    console_log(con, " light direction <id> forward|backward|right|left|up|down");
    console_log(con, " light color <id> r g b");
    console_log(con, " light intensity|range <id> <value>");
    console_log(con, " light cone <id> <inner-deg> <outer-deg>");
    console_log(con, " light enable <id> <0|1>");
    console_log(con, " light list | info <id> | remove <id>");
    console_log(con, " light clear - remove added lights, sun/ambient off");
    console_log(con, " light reset - remove added lights, restore defaults");
    console_log(con, " light debug <0|1> - overlay light sources");
}

static void command_light(Console *con, RoninEngine *engine, int count, char *const *args)
{
    if (count == 0)
    {
        command_light_help(con);
        return;
    }

    const char *operation = args[0];
    if (strcmp(operation, "add") == 0)
    {
        command_light_add(con, engine, count, args);
        return;
    }
    if (count == 1 && strcmp(operation, "list") == 0)
    {
        for (int i = 0; i < roninGetLightCount(engine); i++)
        {
            RoninLightId id = roninGetLightIdAtIndex(engine, i);
            RoninLightType type;
            if (roninGetLightType(engine, id, &type))
                console_log(con, "%" PRIu64 " %s (%s)", id, light_type_name(type),
                            roninIsLightEnabled(engine, id) ? "enabled" : "disabled");
        }
        return;
    }
    if (count == 1 && (strcmp(operation, "clear") == 0 || strcmp(operation, "reset") == 0))
    {
        bool reset = strcmp(operation, "reset") == 0;
        command_light_clear(engine, reset);
        console_log(con, "%s", reset ? "Default lighting restored" : "Added lights removed, sun and ambient off");
        return;
    }

    if (strcmp(operation, "debug") == 0)
    {
        uint64_t enabled;
        if (count == 2 && parse_decimal(args[1], 1, &enabled))
        {
            con->debug_lights = enabled != 0;
            console_log(con, "Light overlay: %s", con->debug_lights ? "on" : "off");
        }
        else
            console_log(con, "Usage: light debug <0|1>");
        return;
    }

    RoninLightId id;
    if (count < 2 || !parse_decimal(args[1], UINT64_MAX, &id) || !roninIsLightValid(engine, id))
        console_log(con, "Invalid or missing light ID. See 'light' for usage.");
    else if (count == 2 && strcmp(operation, "info") == 0)
        command_light_info(con, engine, id);
    else if (count == 2 && strcmp(operation, "remove") == 0)
    {
        if (roninDestroyLight(engine, id))
            console_log(con, "Removed light %" PRIu64, id);
        else
            console_log(con, "Default light cannot be removed. Use light enable.");
    }
    else if (command_light_change(engine, id, count, args))
    {
        console_log(con, "Updated light %" PRIu64, id);
        if (strcmp(operation, "position") == 0 || strcmp(operation, "move") == 0)
            log_light_pose(con, engine, id, true);
        else if (strcmp(operation, "direction") == 0)
            log_light_pose(con, engine, id, false);
    }
    else
        console_log(con, "Invalid light arguments or unsupported property.");
}

static RoninEntityId resolve_entity_argument(const CommandContext *ctx, const char *argument)
{
    if (strcmp(argument, "sel") == 0 || strcmp(argument, "selected") == 0)
        return ctx->selected_entity;

    uint64_t slot;
    if (parse_decimal(argument, DEMO_ENTITY_SLOT_LIMIT - 1, &slot) &&
        slot < (uint64_t)ctx->entity_slot_count)
        return ctx->entities[slot].id;
    return RONIN_INVALID_ENTITY_ID;
}

static void command_entity(Console *con, const CommandContext *ctx, int count, char *const *args)
{
    if (count != 2 || strcmp(args[0], "info") != 0)
    {
        console_log(con, "Usage: entity info <slot|sel>");
        return;
    }

    RoninEntityId entity = resolve_entity_argument(ctx, args[1]);
    if (!console_report_entity(con, ctx, entity, "Inspecting", NULL))
        console_log(con, "Invalid entity slot or selection: %.24s", args[1]);
}

static void command_material(Console *con, const CommandContext *ctx, int count, char *const *args)
{
    bool info = count == 2 && strcmp(args[0], "info") == 0;
    bool specular = count == 3 && strcmp(args[0], "specular") == 0;
    bool shininess = count == 3 && strcmp(args[0], "shininess") == 0;
    if (!info && !specular && !shininess)
    {
        console_log(con, "Usage: material info <slot|sel>");
        console_log(con, "       material specular|shininess <slot|sel> <value>");
        return;
    }

    RoninEntityId entity = resolve_entity_argument(ctx, args[1]);

    RoninEngine *engine = ctx->engine;
    if (!roninIsEntityValid(engine, entity))
    {
        console_log(con, "Invalid entity slot or selection: %s", args[1]);
        return;
    }

    float value;
    if (info)
    {
        if (roninGetEntitySpecularStrength(engine, entity, &value))
            console_log(con, "Specular override: %.4g", value);
        else
            console_log(con, "Specular: model material (default 0)");
        if (roninGetEntityShininess(engine, entity, &value))
            console_log(con, "Shininess override: %.4g", value);
        else
            console_log(con, "Shininess: model material (default 32)");
    }
    else if (parse_finite_float(args[2], &value) &&
             (specular ? roninSetEntitySpecularStrength(engine, entity, value) :
                         roninSetEntityShininess(engine, entity, value)))
        console_log(con, "%s override set to %.4g", args[0], value);
    else
        console_log(con, "%s must be in [0, %d]", args[0], specular ? 1 : 1000);
}

// Tokenize input and dispatch commands
void console_execute_command(Console *con, CommandContext *ctx, const char *command)
{
    if (!*command)
        return;

    char cmd[CONSOLE_INPUT_MAX];
    snprintf(cmd, sizeof(cmd), "%s", command);

    // Echo command to log
    char echo[CONSOLE_LOG_LINE_LEN];
    snprintf(echo, sizeof(echo), "> %.60s", cmd);
    console_log(con, "%s", echo);

    LOG_INFO("Console command: %s", cmd);

    // Tokenize (space-separated)
    char *tokens[10] = {0};
    int ntokens = 0;
    char *tok = strtok(cmd, " \t");
    while (tok && ntokens < (int)(sizeof(tokens) / sizeof(tokens[0])))
    {
        tokens[ntokens++] = tok;
        tok = strtok(NULL, " \t");
    }

    if (ntokens == 0)
        return;

    // --- help ---
    if (strcmp(tokens[0], "help") == 0)
    {
        console_log(con, "Commands:");
        console_log(con, " help               - show this");
        console_log(con, " spawn teapot       - add teapot");
        console_log(con, " move <#|sel> x y z - move entity");
        console_log(con, " entity info <slot|sel> - inspect an entity");
        console_log(con, " deselect           - clear sel");
        console_log(con, " fly                - toggle fly");
        console_log(con, " fly_speed <N>      - fly speed");
        console_log(con, " camera info        - camera pose and collision state");
        console_log(con, " set speed <N>      - game speed");
        console_log(con, " fog <0|1>          - toggle fog");
        console_log(con, " fog_dist <st> <en> - fog distance");
        console_log(con, " fog_color <hex>    - fog color");
        console_log(con, " skybox <top> <bot> - skybox colors");
        console_log(con, " shading            - query/set shading mode");
        console_log(con, " ambient            - query/set ambient light");
        console_log(con, " light              - list lighting command usage");
        console_log(con, " material           - specular and shininess");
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
    else if (strcmp(tokens[0], "camera") == 0)
        command_camera(con, ctx->engine, ntokens - 1, tokens + 1);
    else if (strcmp(tokens[0], "entity") == 0)
        command_entity(con, ctx, ntokens - 1, tokens + 1);
    else if (strcmp(tokens[0], "shading") == 0)
        command_shading(con, ctx->engine, ntokens - 1, tokens + 1);
    else if (strcmp(tokens[0], "ambient") == 0)
        command_ambient(con, ctx->engine, ntokens - 1, tokens + 1);
    else if (strcmp(tokens[0], "light") == 0)
        command_light(con, ctx->engine, ntokens - 1, tokens + 1);
    else if (strcmp(tokens[0], "material") == 0)
        command_material(con, ctx, ntokens - 1, tokens + 1);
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
}

void console_execute(Console *con, CommandContext *ctx)
{
    if (con->cursor != 0)
        console_execute_command(con, ctx, con->input);
    console_clear_input(con);
}
