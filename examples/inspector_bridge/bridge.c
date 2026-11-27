#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "bridge.h"
#include "core/log.h"
#include "core/threads.h"
#include "cJSON.h"

#include <errno.h>
#include <fcntl.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

enum { PROTOCOL_VERSION = 1, HISTORY_SIZE = 240, LOG_LIMIT = 128, INPUT_LIMIT = 8192,
       OUTPUT_LIMIT = 256 * 1024, MAX_REQUESTS = 8 };
#define RAD (3.14159265358979323846 / 180.0)

static struct
{
    int listener, client, lock;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    char in[INPUT_LIMIT], out[OUTPUT_LIMIT];
    size_t in_used, out_used, out_sent;
    double frame[HISTORY_SIZE], update, render, present;
    size_t history_next, history_count;
    uint64_t last_snapshot;
    bool snapshot_now;
} bridge = {.listener = -1, .client = -1, .lock = -1};

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct { char text[512]; const char *source; } logs[LOG_LIMIT];
static uint64_t log_next, log_cursor;

static void record_log(const char *source, const char *text)
{
    if (pthread_mutex_trylock(&log_mutex) != 0)
        return;
    size_t index = log_next++ % LOG_LIMIT;
    logs[index].source = source;
    snprintf(logs[index].text, sizeof(logs[index].text), "%s", text);
    pthread_mutex_unlock(&log_mutex);
}

static void engine_log(LogLevel level, const char *text)
{
    record_log(level == LOG_LEVEL_ERROR ? "error" : level == LOG_LEVEL_WARN ? "warning" : "info", text);
}

static void console_line(const char *text)
{
    record_log("console", text);
}

static void disconnect(void)
{
    if (bridge.client >= 0)
        close(bridge.client);
    bridge.client = -1;
    bridge.in_used = bridge.out_sent = bridge.out_used = 0;
}

void inspector_start(Console *console)
{
    char directory[64], lock_path[96];
    snprintf(directory, sizeof(directory), "/tmp/ronin-inspector-%ju", (uintmax_t)getuid());
    if (mkdir(directory, 0700) < 0 && errno != EEXIST)
        goto failure;

    struct stat st;
    if (lstat(directory, &st) != 0)
        goto failure;
    if (!S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077))
    {
        errno = EACCES;
        goto failure;
    }

    snprintf(lock_path, sizeof(lock_path), "%s/demo.lock", directory);
    bridge.lock = open(lock_path, O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_RDWR, 0600);
    if (bridge.lock < 0 || flock(bridge.lock, LOCK_EX | LOCK_NB) != 0)
        goto failure;

    struct sockaddr_un address = {.sun_family = AF_UNIX};
    snprintf(address.sun_path, sizeof(address.sun_path), "%s/demo.sock", directory);
    bridge.listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (bridge.listener < 0)
        goto failure;

    unlink(address.sun_path); // The lock excludes another server using this path.
    if (bind(bridge.listener, (struct sockaddr *)&address, sizeof(address)) != 0)
        goto failure;
    strcpy(bridge.path, address.sun_path);
    if (chmod(bridge.path, 0600) != 0 || listen(bridge.listener, 4) != 0)
        goto failure;

    console->log_sink = console_line;
    for (int i = 0; i < console->log_count; i++)
        console_line(console->log[i]);
    log_set_sink(engine_log);
    LOG_INFO("Inspector listening at %s", bridge.path);
    return;

failure:
    LOG_WARN("Inspector bridge unavailable: %s", strerror(errno));
    inspector_stop(console);
}

void inspector_stop(Console *console)
{
    console->log_sink = NULL;
    log_set_sink(NULL);
    disconnect();
    if (bridge.listener >= 0)
        close(bridge.listener);
    if (*bridge.path)
        unlink(bridge.path);
    if (bridge.lock >= 0)
        close(bridge.lock);
    bridge.listener = bridge.lock = -1;
    bridge.path[0] = 0;
}

void inspector_frame(double frame_ms, double update_ms, double render_ms, double present_ms)
{
    if (!isfinite(frame_ms) || frame_ms <= 0)
        return;
    bridge.frame[bridge.history_next] = frame_ms;
    bridge.history_next = (bridge.history_next + 1) % HISTORY_SIZE;
    if (bridge.history_count < HISTORY_SIZE)
        bridge.history_count++;
    bridge.update = update_ms;
    bridge.render = render_ms;
    bridge.present = present_ms;
}

static cJSON *message(const char *type)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "v", PROTOCOL_VERSION);
    cJSON_AddStringToObject(root, "type", type);
    return root;
}

static const cJSON *get(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

static const char *string(const cJSON *obj, const char *key)
{
    return cJSON_GetStringValue(get(obj, key));
}

static void number(cJSON *obj, const char *key, double value)
{
    cJSON_AddNumberToObject(obj, key, value);
}

static void flag(cJSON *obj, const char *key, bool value)
{
    cJSON_AddBoolToObject(obj, key, value);
}

static void text(cJSON *obj, const char *key, const char *value)
{
    cJSON_AddStringToObject(obj, key, value ? value : "");
}

static void id_value(cJSON *obj, const char *key, uint64_t id)
{
    char buffer[24];
    snprintf(buffer, sizeof(buffer), "%" PRIu64, id);
    text(obj, key, buffer);
}

static cJSON *triple(double x, double y, double z)
{
    double values[] = {x, y, z};
    return cJSON_CreateDoubleArray(values, 3);
}

static void vector(cJSON *obj, const char *key, Vec3 value, double factor)
{
    cJSON_AddItemToObject(obj, key, triple(value.x * factor, value.y * factor, value.z * factor));
}

static void color(cJSON *obj, const char *key, uint32_t value)
{
    cJSON_AddItemToObject(obj, key, triple((value >> 16) & 255, (value >> 8) & 255, value & 255));
}

static void bounds(cJSON *obj, AABB value)
{
    vector(obj, "min", value.min, 1);
    vector(obj, "max", value.max, 1);
}

static void snapshot_camera(cJSON *root, RoninEngine *engine)
{
    cJSON *camera = cJSON_AddObjectToObject(root, "camera");
    float yaw, pitch;
    roninGetCameraOrientation(engine, &yaw, &pitch);
    vector(camera, "position", roninGetCameraPosition(engine), 1);
    number(camera, "yaw", yaw / RAD);
    number(camera, "pitch", pitch / RAD);
    number(camera, "fov", roninGetCameraFieldOfView(engine) / RAD);
    vector(camera, "forward", roninGetCameraForwardDirection(engine), 1);
    vector(camera, "right", roninGetCameraRightDirection(engine), 1);
    vector(camera, "up", roninGetCameraUpDirection(engine), 1);
    number(camera, "speed", roninGetCameraFlySpeed(engine));
    flag(camera, "collision", roninIsCameraCollisionEnabled(engine));
    flag(camera, "grounded", roninIsCameraGrounded(engine));
    number(camera, "colliders", roninGetCameraColliderCount(engine));
}

static const Entity *find_scene_entity(RoninEngine *engine, RoninEntityId id)
{
    const Scene *scene = roninGetScene(engine);
    for (int i = 0; i < scene->count; i++)
        if (scene->entities[i].active && scene->entities[i].id == id)
            return &scene->entities[i];
    return NULL;
}

static void snapshot_entities(cJSON *root, const CommandContext *ctx)
{
    RoninEngine *engine = ctx->engine;
    cJSON *list = cJSON_AddArrayToObject(root, "entities");
    id_value(root, "selection", roninIsEntityValid(engine, ctx->selected_entity) ? ctx->selected_entity : 0);
    int count = roninGetEntityCount(engine);
    for (int i = 0; i < count; i++)
    {
        RoninEntityId id = roninGetEntityIdAtIndex(engine, i);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddItemToArray(list, item);
        id_value(item, "id", id);
        int slot = demo_get_entity_slot(ctx, id);
        const Entity *entity = find_scene_entity(engine, id);
        number(item, "slot", slot);
        text(item, "name", slot >= 0 && ctx->entities[slot].level_type ? ctx->entities[slot].level_type :
             entity && entity->type == ENTITY_OBJ_MESH ? "OBJ model" : "Mesh");
        Vec3 value;
        if (roninGetEntityPosition(engine, id, &value))
            vector(item, "position", value, 1);
        if (roninGetEntityRotation(engine, id, &value))
            vector(item, "rotation", value, 1 / RAD);
        if (roninGetEntityRotationSpeed(engine, id, &value))
            vector(item, "rotationSpeed", value, 1 / RAD);
        float scalar;
        if (roninGetEntityScale(engine, id, &scalar))
            number(item, "scale", scalar);
        if (roninGetEntitySpecularStrength(engine, id, &scalar))
            number(item, "specular", scalar);
        if (roninGetEntityShininess(engine, id, &scalar))
            number(item, "shininess", scalar);
        flag(item, "pickable", roninIsEntityPickable(engine, id));
        if (entity && entity->type == ENTITY_MESH)
            flag(item, "worldTexture", entity->world_space_texture);
        AABB box;
        if (roninGetEntityBounds(engine, id, &box))
            bounds(item, box);
    }
}

static void snapshot_lights(cJSON *root, RoninEngine *engine)
{
    cJSON *ambient = cJSON_AddObjectToObject(root, "ambient");
    color(ambient, "color", roninGetAmbientLightColor(engine));
    number(ambient, "intensity", roninGetAmbientLightIntensity(engine));
    cJSON *list = cJSON_AddArrayToObject(root, "lights");
    int count = roninGetLightCount(engine);
    for (int i = 0; i < count; i++)
    {
        RoninLightId id = roninGetLightIdAtIndex(engine, i);
        RoninLightType type;
        if (!roninGetLightType(engine, id, &type))
            continue;
        cJSON *item = cJSON_CreateObject();
        cJSON_AddItemToArray(list, item);
        id_value(item, "id", id);
        text(item, "name", type == RONIN_LIGHT_POINT ? "Point" :
             type == RONIN_LIGHT_SPOT ? "Spot" : "Directional");
        flag(item, "default", id == roninGetDefaultDirectionalLight(engine));
        flag(item, "enabled", roninIsLightEnabled(engine, id));
        uint32_t rgb;
        if (roninGetLightColor(engine, id, &rgb))
            color(item, "color", rgb);
        Vec3 value;
        if (roninGetLightPosition(engine, id, &value))
            vector(item, "position", value, 1);
        if (roninGetLightSourceDirection(engine, id, &value))
            vector(item, "direction", value, 1);
        float scalar, inner, outer;
        if (roninGetLightIntensity(engine, id, &scalar))
            number(item, "intensity", scalar);
        if (roninGetLightRange(engine, id, &scalar))
            number(item, "range", scalar);
        if (roninGetSpotLightConeAngles(engine, id, &inner, &outer))
        {
            double angles[] = {inner / RAD, outer / RAD};
            cJSON_AddItemToObject(item, "cone", cJSON_CreateDoubleArray(angles, 2));
        }
    }
}

static void snapshot_renderer(cJSON *root, const Console *con, const CommandContext *ctx)
{
    RoninEngine *engine = ctx->engine;
    cJSON *renderer = cJSON_AddObjectToObject(root, "renderer");
    int width, height;
    roninGetRenderResolution(engine, &width, &height);
    int resolution[] = {width, height};
    cJSON_AddItemToObject(renderer, "resolution", cJSON_CreateIntArray(resolution, 2));
    number(renderer, "shading", roninGetShadingMode(engine));
    flag(renderer, "simd", roninIsSIMDEnabled(engine));
    flag(renderer, "threads", roninIsMultithreadingEnabled(engine));
    number(renderer, "workers", roninGetWorkerThreadCount(engine));
    flag(renderer, "vsync", roninIsVerticalSyncEnabled(engine));
    flag(renderer, "frustum", roninIsFrustumCullingEnabled(engine));
    flag(renderer, "backface", roninIsBackfaceCullingEnabled(engine));
    flag(renderer, "wireframe", roninIsWireframeEnabled(engine));
    RoninFogConfiguration fog = roninGetFogConfiguration(engine);
    flag(renderer, "fog", fog.enabled);
    double distances[] = {fog.startDistance, fog.endDistance};
    cJSON_AddItemToObject(renderer, "fogDistance", cJSON_CreateDoubleArray(distances, 2));
    color(renderer, "fogColor", fog.color);
    uint32_t top, bottom;
    render_get_skybox(&top, &bottom);
    color(renderer, "skyTop", top);
    color(renderer, "skyBottom", bottom);
    flag(renderer, "aabb", ctx->debug_aabb && *ctx->debug_aabb);
    flag(renderer, "rays", con->debug_rays);
    flag(renderer, "hud", con->show_debug);
    flag(renderer, "tiles", con->debug_tiles);
    flag(renderer, "lights", con->debug_lights);
}

static void snapshot_map(cJSON *root, const CommandContext *ctx)
{
    RoninEngine *engine = ctx->engine;
    cJSON *map = cJSON_AddObjectToObject(root, "map");
    text(map, "obj", ctx->current_map_path);
    text(map, "level", ctx->current_level_path);
    number(map, "entities", roninGetEntityCount(engine));
    number(map, "colliders", roninGetCameraColliderCount(engine));
    RoninWorldGeometryStatistics stats;
    if (roninGetWorldGeometryStatistics(engine, &stats))
    {
        number(map, "vertices", stats.vertices);
        number(map, "triangles", stats.triangles);
        number(map, "materials", stats.materials);
        number(map, "textures", stats.textures);
        number(map, "chunks", stats.chunks);
        number(map, "chunkSize", stats.chunkSize);
        number(map, "collisionCellSize", stats.collisionCellSize);
        cJSON_AddItemToObject(map, "chunkGrid", triple(stats.chunkColumns, stats.chunkRows, stats.chunkLayers));
        cJSON_AddItemToObject(map, "collisionGrid", triple(stats.collisionColumns, stats.collisionRows, stats.collisionLayers));
        bounds(map, stats.bounds);
    }

    if (ctx->current_level)
    {
        Vec3 position;
        float yaw;
        if (roninGetLevelPlayerStart(engine, ctx->current_level, &position, &yaw))
        {
            vector(map, "start", position, 1);
            number(map, "startYaw", yaw / RAD);
        }
        cJSON *list = cJSON_AddArrayToObject(map, "definitions");
        int count = roninGetLevelEntityCount(engine, ctx->current_level);
        for (int i = 0; i < count; i++)
        {
            RoninLevelEntityDefinition def;
            if (!roninGetLevelEntityDefinition(engine, ctx->current_level, i, &def))
                continue;
            cJSON *item = cJSON_CreateObject();
            cJSON_AddItemToArray(list, item);
            text(item, "name", def.type);
            vector(item, "position", def.position, 1);
            number(item, "yaw", def.yaw / RAD);
        }
    }
}

static void snapshot_performance(cJSON *root, RoninEngine *engine)
{
    cJSON *perf = cJSON_AddObjectToObject(root, "performance");
    RenderStats stats = roninGetRenderingStatistics(engine);
    number(perf, "entities", roninGetEntityCount(engine));
    number(perf, "culledEntities", stats.entities_culled);
    number(perf, "chunks", stats.chunks_total);
    number(perf, "culledChunks", stats.chunks_culled);
    number(perf, "triangles", stats.triangles_drawn);
    number(perf, "backfaces", stats.backface_culled);
    number(perf, "trivialClips", stats.clip_trivial);
    number(perf, "update", bridge.update);
    number(perf, "render", bridge.render);
    number(perf, "present", bridge.present);
    cJSON *history = cJSON_AddArrayToObject(perf, "history");
    for (size_t i = 0; i < bridge.history_count; i++)
    {
        size_t index = (bridge.history_next + HISTORY_SIZE - bridge.history_count + i) % HISTORY_SIZE;
        cJSON_AddItemToArray(history, cJSON_CreateNumber(bridge.frame[index]));
    }
}

static bool enqueue(cJSON *root)
{
    char *line = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!line)
        return false;

    size_t size = strlen(line);
    size_t pending = bridge.out_used - bridge.out_sent;
    bool fits = size < OUTPUT_LIMIT - pending;
    if (fits)
    {
        if (bridge.out_sent > 0 && size >= OUTPUT_LIMIT - bridge.out_used)
        {
            memmove(bridge.out, bridge.out + bridge.out_sent, pending);
            bridge.out_sent = 0;
            bridge.out_used = pending;
        }
        memcpy(bridge.out + bridge.out_used, line, size);
        bridge.out_used += size;
        bridge.out[bridge.out_used++] = '\n';
    }
    cJSON_free(line);
    return fits;
}

static bool read_number(const cJSON *value, float *out)
{
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) ||
        fabs(value->valuedouble) > FLT_MAX)
        return false;
    *out = (float)value->valuedouble;
    return true;
}

static bool read_tuple(const cJSON *value, int size, float *out)
{
    if (!cJSON_IsArray(value) || cJSON_GetArraySize(value) != size)
        return false;
    for (int i = 0; i < size; i++)
        if (!read_number(cJSON_GetArrayItem(value, i), &out[i]))
            return false;
    return true;
}

static bool read_rgb(const cJSON *value, uint32_t *out)
{
    float rgb[3];
    if (!read_tuple(value, 3, rgb))
        return false;
    for (int i = 0; i < 3; i++)
        if (rgb[i] < 0 || rgb[i] > 255 || truncf(rgb[i]) != rgb[i])
            return false;
    *out = 0xFF000000u | (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | (uint32_t)rgb[2];
    return true;
}

static bool read_id(const cJSON *request, uint64_t *id)
{
    const char *s = string(request, "id");
    if (!s || *s < '0' || *s > '9')
        return false;
    char *end;
    errno = 0;
    uintmax_t parsed = strtoumax(s, &end, 10);
    if (errno || *end || parsed > UINT64_MAX)
        return false;
    *id = (uint64_t)parsed;
    return true;
}

static bool set_camera(RoninEngine *engine, const char *key, const cJSON *v)
{
    float value, xyz[3];
    if (strcmp(key, "position") == 0)
        return read_tuple(v, 3, xyz) && roninSetCameraPosition(engine, (Vec3){xyz[0], xyz[1], xyz[2]});
    if (strcmp(key, "collision") == 0 && cJSON_IsBool(v))
    {
        roninSetCameraCollisionEnabled(engine, cJSON_IsTrue(v));
        return true;
    }
    if (!read_number(v, &value))
        return false;
    if (strcmp(key, "fov") == 0)
        return roninSetCameraFieldOfView(engine, (float)(value * RAD));
    if (strcmp(key, "speed") == 0)
        return roninSetCameraFlySpeed(engine, value);

    float yaw, pitch;
    roninGetCameraOrientation(engine, &yaw, &pitch);
    if (strcmp(key, "yaw") == 0)
        yaw = (float)(value * RAD);
    else if (strcmp(key, "pitch") == 0)
        pitch = (float)(value * RAD);
    else
        return false;
    return roninSetCameraOrientation(engine, yaw, pitch);
}

static bool set_entity(CommandContext *ctx, RoninEntityId id, const char *key, const cJSON *v)
{
    RoninEngine *engine = ctx->engine;
    if (!roninIsEntityValid(engine, id))
        return false;
    if (strcmp(key, "pickable") == 0 && cJSON_IsBool(v))
        return roninSetEntityPickable(engine, id, cJSON_IsTrue(v));
    if (strcmp(key, "worldTexture") == 0 && cJSON_IsBool(v))
        return roninSetEntityWorldSpaceTextureEnabled(engine, id, cJSON_IsTrue(v));

    float value, xyz[3];
    bool applied = false;
    if (read_number(v, &value))
    {
        if (strcmp(key, "specular") == 0)
            return roninSetEntitySpecularStrength(engine, id, value);
        if (strcmp(key, "shininess") == 0)
            return roninSetEntityShininess(engine, id, value);
        if (strcmp(key, "scale") == 0)
            applied = roninSetEntityScale(engine, id, value);
    }
    else if (read_tuple(v, 3, xyz))
    {
        Vec3 vector = {xyz[0], xyz[1], xyz[2]};
        if (strcmp(key, "position") == 0)
            applied = roninSetEntityPosition(engine, id, vector);
        if (strcmp(key, "rotation") == 0)
            applied = roninSetEntityRotation(engine, id, vec3_mul(vector, (float)RAD));
        if (strcmp(key, "rotationSpeed") == 0)
            return roninSetEntityRotationSpeed(engine, id, vec3_mul(vector, (float)RAD));
    }
    if (applied)
        demo_refresh_entity_collider(ctx, id);
    return applied;
}

static bool set_light(RoninEngine *engine, RoninLightId id, const char *key, const cJSON *v)
{
    float value, tuple[3];
    uint32_t rgb;
    if (strcmp(key, "enabled") == 0 && cJSON_IsBool(v))
        return roninSetLightEnabled(engine, id, cJSON_IsTrue(v));
    if (strcmp(key, "color") == 0 && read_rgb(v, &rgb))
        return roninSetLightColor(engine, id, rgb);
    if (strcmp(key, "cone") == 0 && read_tuple(v, 2, tuple))
        return roninSetSpotLightConeAngles(engine, id, (float)(tuple[0] * RAD), (float)(tuple[1] * RAD));
    if (read_tuple(v, 3, tuple))
    {
        Vec3 vector = {tuple[0], tuple[1], tuple[2]};
        if (strcmp(key, "position") == 0)
            return roninSetLightPosition(engine, id, vector);
        if (strcmp(key, "direction") == 0)
            return roninSetLightSourceDirection(engine, id, vector);
    }
    if (read_number(v, &value))
    {
        if (strcmp(key, "intensity") == 0)
            return roninSetLightIntensity(engine, id, value);
        if (strcmp(key, "range") == 0)
            return roninSetLightRange(engine, id, value);
    }
    return false;
}

static bool set_renderer(Console *con, RoninEngine *engine, bool *frustum, const char *key, const cJSON *v)
{
    if (cJSON_IsBool(v))
    {
        bool enabled = cJSON_IsTrue(v);
        if (strcmp(key, "simd") == 0)
            return roninSetSIMDEnabled(engine, enabled);
        if (strcmp(key, "threads") == 0)
            return roninSetMultithreadingEnabled(engine, enabled);
        if (strcmp(key, "vsync") == 0)
            return roninSetVerticalSyncEnabled(engine, enabled);
        if (strcmp(key, "frustum") == 0)
            roninSetFrustumCullingEnabled(engine, *frustum = enabled);
        else if (strcmp(key, "backface") == 0)
            roninSetBackfaceCullingEnabled(engine, con->backface_cull = enabled);
        else if (strcmp(key, "wireframe") == 0)
            roninSetWireframeEnabled(engine, con->wireframe = enabled);
        else if (strcmp(key, "rays") == 0)
            con->debug_rays = enabled;
        else if (strcmp(key, "hud") == 0)
            con->show_debug = enabled;
        else if (strcmp(key, "tiles") == 0)
            con->debug_tiles = enabled;
        else if (strcmp(key, "lights") == 0)
            con->debug_lights = enabled;
        else if (strcmp(key, "fog") == 0)
        {
            RoninFogConfiguration fog = roninGetFogConfiguration(engine);
            fog.enabled = enabled;
            return roninSetFogConfiguration(engine, fog);
        }
        else
            return false;
        return true;
    }

    float value, pair[2];
    uint32_t rgb;
    if (read_number(v, &value) && value == truncf(value))
    {
        if (strcmp(key, "workers") == 0 && value >= 1 && value <= MAX_WORKER_THREADS)
            return roninSetWorkerThreadCount(engine, (int)value);
        if (strcmp(key, "shading") == 0 && value >= RONIN_SHADING_UNLIT && value <= RONIN_SHADING_PHONG)
            return roninSetShadingMode(engine, (RoninShadingMode)value);
    }
    if (read_tuple(v, 2, pair))
    {
        if (strcmp(key, "resolution") == 0 && pair[0] == truncf(pair[0]) && pair[1] == truncf(pair[1]) &&
            pair[0] > 0 && pair[1] > 0 && pair[0] <= 65535 && pair[1] <= 65535)
            return roninSetRenderResolution(engine, (int)pair[0], (int)pair[1]);
        if (strcmp(key, "fogDistance") == 0)
        {
            RoninFogConfiguration fog = roninGetFogConfiguration(engine);
            fog.startDistance = pair[0];
            fog.endDistance = pair[1];
            return roninSetFogConfiguration(engine, fog);
        }
    }
    if (!read_rgb(v, &rgb))
        return false;
    if (strcmp(key, "fogColor") == 0)
    {
        RoninFogConfiguration fog = roninGetFogConfiguration(engine);
        fog.color = rgb;
        return roninSetFogConfiguration(engine, fog);
    }
    uint32_t top, bottom;
    render_get_skybox(&top, &bottom);
    if (strcmp(key, "skyTop") == 0)
        top = rgb;
    else if (strcmp(key, "skyBottom") == 0)
        bottom = rgb;
    else
        return false;
    roninSetSkyboxColors(engine, top, bottom);
    return true;
}

static bool request_operation(const cJSON *request, Console *con, CommandContext *ctx, bool *frustum)
{
    const char *op = string(request, "op");
    RoninEngine *engine = ctx->engine;
    uint64_t id;
    if (!op)
        return false;
    if (strcmp(op, "console") == 0)
    {
        const char *command = string(request, "command");
        if (!command || !*command || strlen(command) >= CONSOLE_INPUT_MAX || strpbrk(command, "\r\n"))
            return false;
        console_execute_command(con, ctx, command);
        return true;
    }
    if (strcmp(op, "select") == 0 && read_id(request, &id))
    {
        if (id && !roninIsEntityValid(engine, id))
            return false;
        ctx->selected_entity = id;
        return true;
    }
    if (strcmp(op, "removeEntity") == 0 && read_id(request, &id))
        return demo_remove_entity(ctx, id);
    if (strcmp(op, "removeLight") == 0 && read_id(request, &id))
        return roninDestroyLight(engine, id);
    if (strcmp(op, "spawn") == 0)
    {
        const char *model = string(request, "model");
        if (!model || (strcmp(model, "teapot") && strcmp(model, "cube")))
            return false;
        bool teapot = strcmp(model, "teapot") == 0;
        Vec3 position = vec3_add(roninGetCameraPosition(engine),
                                 vec3_mul(roninGetCameraForwardDirection(engine), 5));
        RoninEntityId entity = spawn_demo_entity(ctx, teapot ? ctx->teapot : ctx->cube, position,
                                                 teapot ? 0.4f : 1, teapot ? "teapot" : "cube");
        if (!entity)
            return false;
        ctx->selected_entity = entity;
        return true;
    }
    if (strcmp(op, "map") == 0)
    {
        const char *path = string(request, "path");
        const char *action = string(request, "action");
        if (!path || !*path || strlen(path) >= 1024 || !action)
            return false;
        if (strcmp(action, "loadMap") == 0)
            return load_demo_map(path, ctx) == 0;
        if (strcmp(action, "loadLevel") == 0)
            return load_demo_level(path, ctx) == 0;
        if (strcmp(action, "saveLevel") == 0)
            return save_demo_level(path, ctx) == 0;
        return false;
    }

    const char *group = string(request, "group");
    const char *key = string(request, "key");
    const cJSON *value = get(request, "value");
    if (strcmp(op, "set") != 0 || !group || !key || !value)
        return false;
    if (strcmp(group, "camera") == 0)
        return set_camera(engine, key, value);
    if (strcmp(group, "entity") == 0)
        return read_id(request, &id) && set_entity(ctx, id, key, value);
    if (strcmp(group, "light") == 0)
        return read_id(request, &id) && set_light(engine, id, key, value);
    if (strcmp(group, "renderer") == 0)
    {
        if (strcmp(key, "aabb") == 0 && ctx->debug_aabb && cJSON_IsBool(value))
        {
            *ctx->debug_aabb = cJSON_IsTrue(value);
            return true;
        }
        return set_renderer(con, engine, frustum, key, value);
    }
    if (strcmp(group, "ambient") == 0)
    {
        uint32_t rgb;
        float intensity;
        if (strcmp(key, "color") == 0 && read_rgb(value, &rgb))
        {
            roninSetAmbientLightColor(engine, rgb);
            return true;
        }
        return strcmp(key, "intensity") == 0 && read_number(value, &intensity) &&
               roninSetAmbientLightIntensity(engine, intensity);
    }
    return false;
}

static void handle_line(const char *line, size_t size, Console *con, CommandContext *ctx, bool *frustum)
{
    const char *end;
    cJSON *request = memchr(line, 0, size) ? NULL : cJSON_ParseWithLengthOpts(line, size + 1, &end, true);
    cJSON *reply = message("reply");
    const cJSON *sequence = get(request, "seq");
    if (cJSON_IsNumber(sequence))
        number(reply, "seq", sequence->valuedouble);
    const cJSON *version = get(request, "v");
    bool valid = cJSON_IsNumber(version) && version->valuedouble == PROTOCOL_VERSION;
    bool ok = valid && request_operation(request, con, ctx, frustum);
    flag(reply, "ok", ok);
    if (!ok)
        text(reply, "error", valid ? "Invalid operation or engine rejected the change" : "Malformed request or unsupported protocol");
    cJSON_Delete(request);
    if (!enqueue(reply))
        disconnect();
}

static void send_logs(void)
{
    if (pthread_mutex_trylock(&log_mutex) != 0)
        return;
    if (log_next - log_cursor > LOG_LIMIT)
        log_cursor = log_next - LOG_LIMIT;
    for (int sent = 0; sent < 24 && log_cursor < log_next; sent++, log_cursor++)
    {
        size_t index = log_cursor % LOG_LIMIT;
        cJSON *line = message("log");
        text(line, "source", logs[index].source);
        text(line, "text", logs[index].text);
        if (!enqueue(line))
            break;
    }
    pthread_mutex_unlock(&log_mutex);
}

static void flush(void)
{
    if (bridge.out_sent == bridge.out_used)
    {
        bridge.out_sent = bridge.out_used = 0;
        return;
    }
    ssize_t sent = send(bridge.client, bridge.out + bridge.out_sent,
                        bridge.out_used - bridge.out_sent, MSG_NOSIGNAL);
    if (sent > 0)
        bridge.out_sent += (size_t)sent;
    else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        disconnect();
}

void inspector_poll(Console *con, CommandContext *ctx, bool *frustum)
{
    if (bridge.listener < 0)
        return;
    if (bridge.client < 0)
    {
        bridge.client = accept4(bridge.listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (bridge.client < 0)
            return;
        bridge.snapshot_now = true;
        log_cursor = 0;
    }

    flush();
    if (bridge.client < 0)
        return;
    if (bridge.in_used < sizeof(bridge.in))
    {
        ssize_t received = recv(bridge.client, bridge.in + bridge.in_used,
                                sizeof(bridge.in) - bridge.in_used, 0);
        if (received > 0)
            bridge.in_used += (size_t)received;
        else if (!received || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
        {
            disconnect();
            return;
        }
    }

    size_t consumed = 0;
    for (int i = 0; i < MAX_REQUESTS && consumed < bridge.in_used; i++)
    {
        char *line = bridge.in + consumed;
        char *end = memchr(line, '\n', bridge.in_used - consumed);
        if (!end)
            break;
        *end = 0;
        handle_line(line, (size_t)(end - line), con, ctx, frustum);
        if (bridge.client < 0)
            return;
        consumed = (size_t)(end + 1 - bridge.in);
    }
    if (consumed)
    {
        bridge.in_used -= consumed;
        memmove(bridge.in, bridge.in + consumed, bridge.in_used);
    }
    if (bridge.in_used == sizeof(bridge.in) && !memchr(bridge.in, '\n', bridge.in_used))
    {
        disconnect();
        return;
    }

    send_logs();
    uint64_t now = SDL_GetTicks64();
    if ((bridge.snapshot_now || now - bridge.last_snapshot >= 50) &&
        bridge.out_used - bridge.out_sent < OUTPUT_LIMIT / 4)
    {
        cJSON *root = message("snapshot");
        snapshot_camera(root, ctx->engine);
        snapshot_entities(root, ctx);
        snapshot_lights(root, ctx->engine);
        snapshot_renderer(root, con, ctx);
        snapshot_map(root, ctx);
        snapshot_performance(root, ctx->engine);
        if (enqueue(root))
        {
            bridge.last_snapshot = now;
            bridge.snapshot_now = false;
        }
    }
    flush();
}
