#include "ronin.h"
#include "core/chunk.h"
#include "core/collision_grid.h"
#include "core/log.h"
#include "core/level.h"
#include "core/threads.h"
#include "graphics/render.h"
#include "graphics/hud.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846f
#define CAMERA_NEAR_PLANE 0.1f

struct RoninModel
{
    OBJMesh *object;
    Mesh geometry;
    Vec3 vertices[8];
    Face faces[12];
    struct RoninModel *next;
};

struct RoninTexture
{
    Texture image;
    struct RoninTexture *next;
};

struct RoninLevel
{
    LevelData data;
    char *world_path;
    struct RoninLevel *next;
};

struct RoninEngine
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *presentation_texture;
    uint32_t *framebuffer;
    float *zbuffer;
    Mat4 projection;
    float field_of_view;
    Scene scene;
    RoninModel *models;
    RoninTexture *textures;
    RoninLevel *levels;
    Camera camera;
    OBJMesh world_mesh;
    CollisionGrid collision_grid;
    ChunkGrid chunk_grid;
    RenderLighting lighting;
    RoninShadingMode shading_mode;
    RenderStats statistics;
    Font default_font;
    uint64_t previous_frame_counter;
    uint64_t counter_frequency;
    float frame_delta_time;
    float smoothed_fps;
    bool keys_down[SDL_NUM_SCANCODES];
    bool keys_pressed[SDL_NUM_SCANCODES];
    bool keys_released[SDL_NUM_SCANCODES];
    uint32_t mouse_down, mouse_pressed, mouse_released;
    int mouse_x, mouse_y;
    int mouse_delta_x, mouse_delta_y;
    float wheel_x, wheel_y;
    bool frame_started;
    bool window_open;
    bool frustum_culling;
    bool backface_culling;
    bool wireframe;
    bool vertical_sync;
    bool has_rendered_frame;
};

static RoninEngine *s_active_engine;
static uint64_t s_last_light_id;

RoninEngineConfiguration roninGetDefaultEngineConfiguration(void)
{
    return (RoninEngineConfiguration){
        .windowTitle = "Ronin",
        .windowWidth = 800,
        .windowHeight = 600,
        .renderWidth = DEFAULT_RENDER_WIDTH,
        .renderHeight = DEFAULT_RENDER_HEIGHT,
        .verticalSyncEnabled = true,
        .workerThreadCount = 0};
}

static bool calculate_projection(float field_of_view, int width, int height, Mat4 *projection)
{
    if (!(field_of_view > 0.0f && field_of_view < PI))
        return false;

    Mat4 candidate = mat4_perspective(field_of_view, (float)width / height, CAMERA_NEAR_PLANE, 10000.0f);
    if (!isfinite(candidate.m[0][0]) || !isfinite(candidate.m[1][1]))
        return false;

    *projection = candidate;
    return true;
}

static bool resize_render_targets(RoninEngine *engine, int width, int height)
{
    size_t pixels = render_resolution_pixels(width, height);
    if (pixels == 0)
    {
        LOG_ERROR("Invalid render resolution: %dx%d", width, height);
        return false;
    }
    if (engine->presentation_texture && width == RENDER_WIDTH && height == RENDER_HEIGHT)
        return true;

    Mat4 projection;
    if (!calculate_projection(engine->field_of_view, width, height, &projection))
    {
        LOG_ERROR("Camera field of view is incompatible with resolution %dx%d", width, height);
        return false;
    }

    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(engine->renderer, &info) == 0 &&
        ((info.max_texture_width > 0 && width > info.max_texture_width) ||
         (info.max_texture_height > 0 && height > info.max_texture_height)))
    {
        LOG_ERROR("Render resolution %dx%d exceeds SDL renderer limits", width, height);
        return false;
    }

    SDL_Texture *texture = SDL_CreateTexture(engine->renderer, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_STREAMING, width, height);
    if (!texture)
    {
        LOG_ERROR("SDL_CreateTexture failed for %dx%d: %s", width, height, SDL_GetError());
        return false;
    }

    uint32_t *framebuffer = malloc(pixels * sizeof(*framebuffer));
    float *zbuffer = malloc(pixels * sizeof(*zbuffer));
    if (!framebuffer || !zbuffer)
    {
        LOG_ERROR("Failed to allocate render buffers for %dx%d", width, height);
        free(framebuffer);
        free(zbuffer);
        SDL_DestroyTexture(texture);
        return false;
    }

    free(engine->framebuffer);
    free(engine->zbuffer);
    if (engine->presentation_texture)
        SDL_DestroyTexture(engine->presentation_texture);
    engine->framebuffer = framebuffer;
    engine->zbuffer = zbuffer;
    engine->presentation_texture = texture;
    render_set_resolution(width, height);
    render_set_framebuffer(framebuffer);
    render_set_zbuffer(zbuffer);
    engine->projection = projection;
    engine->has_rendered_frame = false;
    return true;
}

RoninEngine *roninCreateEngine(const RoninEngineConfiguration *configuration)
{
    RoninEngineConfiguration defaults = roninGetDefaultEngineConfiguration();
    if (!configuration)
        configuration = &defaults;

    if (s_active_engine || configuration->windowWidth <= 0 || configuration->windowHeight <= 0 ||
        render_resolution_pixels(configuration->renderWidth, configuration->renderHeight) == 0 ||
        configuration->workerThreadCount < 0 || configuration->workerThreadCount > MAX_WORKER_THREADS)
    {
        LOG_ERROR("Invalid engine configuration or another engine is already active");
        return NULL;
    }

    if (s_last_light_id == UINT64_MAX)
    {
        LOG_ERROR("Ran out of light identifiers");
        return NULL;
    }

    RoninEngine *engine = calloc(1, sizeof(*engine));
    if (!engine)
    {
        LOG_ERROR("Failed to allocate engine state");
        return NULL;
    }
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0)
    {
        LOG_ERROR("SDL video initialization failed: %s", SDL_GetError());
        free(engine);
        return NULL;
    }
    s_active_engine = engine;

    engine->window = SDL_CreateWindow(configuration->windowTitle ? configuration->windowTitle : defaults.windowTitle,
                                      SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                      configuration->windowWidth, configuration->windowHeight, SDL_WINDOW_RESIZABLE);
    if (!engine->window)
        goto sdl_failure;

    Uint32 flags = configuration->verticalSyncEnabled ? SDL_RENDERER_PRESENTVSYNC : 0;
    engine->renderer = SDL_CreateRenderer(engine->window, -1, flags);
    if (!engine->renderer)
        goto sdl_failure;

    engine->field_of_view = PI / 3.0f;
    if (!resize_render_targets(engine, configuration->renderWidth, configuration->renderHeight))
    {
        roninDestroyEngine(engine);
        return NULL;
    }

    if (hud_font_init(&engine->default_font) != 0)
    {
        roninDestroyEngine(engine);
        return NULL;
    }

    int workers = configuration->workerThreadCount;
    if (workers == 0)
        workers = SDL_GetCPUCount();
    threadpool_init(workers > 0 ? workers : 4);
    render_set_threaded(false);
    render_set_simd(false);
    render_set_fog(false, 10.0f, 50.0f, 0xFF818181);
    render_set_skybox(0xFF0000AA, 0xFF808080);
    scene_init(&engine->scene);
    camera_init(&engine->camera, (Vec3){0}, 0, 0);

    engine->lighting.ambient_color = RENDER_DEFAULT_LIGHT_COLOR;
    engine->lighting.ambient_intensity = RENDER_DEFAULT_AMBIENT;
    engine->lighting.lights[0] = (RenderLight){
        .id = ++s_last_light_id, .type = RENDER_LIGHT_DIRECTIONAL, .enabled = true,
        .direction = vec3_normalize((Vec3){-0.5f, -1.0f, 0.5f}),
        .color = RENDER_DEFAULT_LIGHT_COLOR, .intensity = RENDER_DEFAULT_DIRECTIONAL_INTENSITY,
    };
    engine->shading_mode = RONIN_SHADING_FLAT;
    engine->frustum_culling = true;
    engine->backface_culling = true;
    engine->counter_frequency = SDL_GetPerformanceFrequency();
    engine->vertical_sync = configuration->verticalSyncEnabled;
    engine->window_open = true;
    engine->smoothed_fps = -1.0f;
    SDL_GetMouseState(&engine->mouse_x, &engine->mouse_y);
    return engine;

sdl_failure:
    LOG_ERROR("Failed to create SDL window or renderer: %s", SDL_GetError());
    roninDestroyEngine(engine);
    return NULL;
}

static void free_model(RoninModel *model)
{
    if (model->object)
    {
        obj_mesh_free(model->object);
        free(model->object);
    }
    free(model);
}

static void free_level(RoninLevel *level)
{
    free(level->world_path);
    free(level);
}

void roninDestroyEngine(RoninEngine *engine)
{
    if (!engine || engine != s_active_engine)
        return;

    threadpool_shutdown();
    render_shutdown();
    hud_font_free(&engine->default_font);
    roninUnloadWorldGeometry(engine);
    while (engine->models)
    {
        RoninModel *model = engine->models;
        engine->models = model->next;
        free_model(model);
    }
    while (engine->textures)
    {
        RoninTexture *texture = engine->textures;
        engine->textures = texture->next;
        texture_free(&texture->image);
        free(texture);
    }
    while (engine->levels)
    {
        RoninLevel *level = engine->levels;
        engine->levels = level->next;
        free_level(level);
    }
    if (engine->framebuffer)
    {
        render_set_framebuffer(NULL);
        render_set_zbuffer(NULL);
    }
    free(engine->framebuffer);
    free(engine->zbuffer);
    if (engine->presentation_texture)
        SDL_DestroyTexture(engine->presentation_texture);
    if (engine->renderer)
        SDL_DestroyRenderer(engine->renderer);
    if (engine->window)
        SDL_DestroyWindow(engine->window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    s_active_engine = NULL;
    free(engine);
}

SDL_Window *roninGetSDLWindow(RoninEngine *engine)
{
    return engine->window;
}

SDL_Renderer *roninGetSDLRenderer(RoninEngine *engine)
{
    return engine->renderer;
}

bool roninIsWindowOpen(const RoninEngine *engine)
{
    return engine && engine->window_open;
}

void roninRequestWindowClose(RoninEngine *engine)
{
    engine->window_open = false;
}

bool roninIsWindowFocused(const RoninEngine *engine)
{
    return SDL_GetKeyboardFocus() == engine->window;
}

void roninGetWindowSize(const RoninEngine *engine, int *width, int *height)
{
    SDL_GetWindowSize(engine->window, width, height);
}

void roninBeginFrame(RoninEngine *engine)
{
    uint64_t now = SDL_GetPerformanceCounter();
    engine->frame_delta_time = engine->frame_started && engine->counter_frequency ?
        (float)((double)(now - engine->previous_frame_counter) / (double)engine->counter_frequency) : 0.0f;
    engine->previous_frame_counter = now;
    engine->frame_started = true;
    memset(engine->keys_pressed, 0, sizeof(engine->keys_pressed));
    memset(engine->keys_released, 0, sizeof(engine->keys_released));
    engine->mouse_pressed = 0;
    engine->mouse_released = 0;
    engine->mouse_delta_x = 0;
    engine->mouse_delta_y = 0;
    engine->wheel_x = 0.0f;
    engine->wheel_y = 0.0f;
}

float roninGetFrameDeltaTime(const RoninEngine *engine)
{
    return engine->frame_delta_time;
}

static bool valid_scancode(SDL_Scancode key)
{
    return key > SDL_SCANCODE_UNKNOWN && (unsigned)key < SDL_NUM_SCANCODES;
}

static uint32_t mouse_button_mask(uint8_t button)
{
    return button > 0 && button <= 32 ? (uint32_t)1 << (button - 1) : 0;
}

static int clamp_to_int(int64_t value)
{
    if (value > INT_MAX)
        return INT_MAX;
    if (value < INT_MIN)
        return INT_MIN;
    return (int)value;
}

static void release_held_input(RoninEngine *engine)
{
    for (int i = 0; i < SDL_NUM_SCANCODES; i++)
    {
        engine->keys_released[i] |= engine->keys_down[i];
        engine->keys_down[i] = false;
    }
    engine->mouse_released |= engine->mouse_down;
    engine->mouse_down = 0;
}

bool roninPollInputEvent(RoninEngine *engine, SDL_Event *event)
{
    if (!event || !SDL_PollEvent(event))
        return false;

    Uint32 window_id = SDL_GetWindowID(engine->window);
    switch (event->type)
    {
    case SDL_QUIT:
        engine->window_open = false;
        break;
    case SDL_WINDOWEVENT:
        if (event->window.windowID == window_id)
        {
            if (event->window.event == SDL_WINDOWEVENT_CLOSE)
                engine->window_open = false;
            if (event->window.event == SDL_WINDOWEVENT_FOCUS_LOST)
                release_held_input(engine);
        }
        break;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
        if (event->key.windowID == window_id && valid_scancode(event->key.keysym.scancode))
        {
            SDL_Scancode key = event->key.keysym.scancode;
            bool down = event->type == SDL_KEYDOWN;
            if (down && !engine->keys_down[key] && !event->key.repeat)
                engine->keys_pressed[key] = true;
            if (!down && engine->keys_down[key])
                engine->keys_released[key] = true;
            engine->keys_down[key] = down;
        }
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        if (event->button.windowID == window_id)
        {
            uint32_t bit = mouse_button_mask(event->button.button);
            if (event->type == SDL_MOUSEBUTTONDOWN)
            {
                engine->mouse_pressed |= bit & ~engine->mouse_down;
                engine->mouse_down |= bit;
            }
            else
            {
                engine->mouse_released |= bit & engine->mouse_down;
                engine->mouse_down &= ~bit;
            }
            engine->mouse_x = event->button.x;
            engine->mouse_y = event->button.y;
        }
        break;
    case SDL_MOUSEMOTION:
        if (event->motion.windowID == window_id)
        {
            engine->mouse_x = event->motion.x;
            engine->mouse_y = event->motion.y;
            engine->mouse_delta_x = clamp_to_int((int64_t)engine->mouse_delta_x + event->motion.xrel);
            engine->mouse_delta_y = clamp_to_int((int64_t)engine->mouse_delta_y + event->motion.yrel);
        }
        break;
    case SDL_MOUSEWHEEL:
        if (event->wheel.windowID == window_id)
        {
            // Integer values also support SDL events supplied without precise deltas.
            float x = event->wheel.preciseX != 0.0f ? event->wheel.preciseX : (float)event->wheel.x;
            float y = event->wheel.preciseY != 0.0f ? event->wheel.preciseY : (float)event->wheel.y;
            float direction = event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
            engine->wheel_x += x * direction;
            engine->wheel_y += y * direction;
        }
        break;
    }
    return true;
}

void roninPollInputEvents(RoninEngine *engine)
{
    SDL_Event event;
    while (roninPollInputEvent(engine, &event))
    {
        if (event.type == SDL_DROPFILE || event.type == SDL_DROPTEXT)
            SDL_free(event.drop.file);
#if SDL_VERSION_ATLEAST(2, 0, 22)
        if (event.type == SDL_TEXTEDITING_EXT)
            SDL_free(event.editExt.text);
#endif
    }
}

bool roninIsKeyDown(const RoninEngine *engine, SDL_Scancode key)
{
    return valid_scancode(key) && engine->keys_down[key];
}

bool roninIsKeyUp(const RoninEngine *engine, SDL_Scancode key)
{
    return valid_scancode(key) && !engine->keys_down[key];
}

bool roninIsKeyPressed(const RoninEngine *engine, SDL_Scancode key)
{
    return valid_scancode(key) && engine->keys_pressed[key];
}

bool roninIsKeyReleased(const RoninEngine *engine, SDL_Scancode key)
{
    return valid_scancode(key) && engine->keys_released[key];
}

bool roninIsMouseButtonDown(const RoninEngine *engine, uint8_t button)
{
    return (engine->mouse_down & mouse_button_mask(button)) != 0;
}

bool roninIsMouseButtonUp(const RoninEngine *engine, uint8_t button)
{
    uint32_t mask = mouse_button_mask(button);
    return mask != 0 && (engine->mouse_down & mask) == 0;
}

bool roninIsMouseButtonPressed(const RoninEngine *engine, uint8_t button)
{
    return (engine->mouse_pressed & mouse_button_mask(button)) != 0;
}

bool roninIsMouseButtonReleased(const RoninEngine *engine, uint8_t button)
{
    return (engine->mouse_released & mouse_button_mask(button)) != 0;
}

void roninGetMousePosition(const RoninEngine *engine, int *x, int *y)
{
    if (x)
        *x = engine->mouse_x;
    if (y)
        *y = engine->mouse_y;
}

void roninGetMouseDelta(const RoninEngine *engine, int *x, int *y)
{
    if (x)
        *x = engine->mouse_delta_x;
    if (y)
        *y = engine->mouse_delta_y;
}

void roninGetMouseWheelDelta(const RoninEngine *engine, float *x, float *y)
{
    if (x)
        *x = engine->wheel_x;
    if (y)
        *y = engine->wheel_y;
}

void roninGetMouseRenderPosition(const RoninEngine *engine, int *x, int *y)
{
    int width, height;
    roninGetWindowSize(engine, &width, &height);
    if (x)
        *x = width > 0 ? clamp_to_int((int64_t)engine->mouse_x * RENDER_WIDTH / width) : 0;
    if (y)
        *y = height > 0 ? clamp_to_int((int64_t)engine->mouse_y * RENDER_HEIGHT / height) : 0;
}

bool roninSetRelativeMouseModeEnabled(RoninEngine *engine, bool enabled)
{
    (void)engine;
    if (SDL_SetRelativeMouseMode(enabled ? SDL_TRUE : SDL_FALSE) == 0)
        return true;
    LOG_ERROR("Failed to change relative mouse mode: %s", SDL_GetError());
    return false;
}

static RoninModel *allocate_model(void)
{
    RoninModel *model = calloc(1, sizeof(*model));
    if (!model)
        LOG_ERROR("Failed to allocate model");
    return model;
}

static RoninModel *register_model(RoninEngine *engine, RoninModel *model)
{
    model->next = engine->models;
    engine->models = model;
    return model;
}

RoninModel *roninLoadModelFromFile(RoninEngine *engine, const char *path)
{
    if (!path || !*path)
    {
        LOG_ERROR("A model path is required");
        return NULL;
    }

    RoninModel *model = allocate_model();
    if (!model)
        return NULL;
    model->object = malloc(sizeof(*model->object));
    if (!model->object)
    {
        LOG_ERROR("Failed to allocate OBJ model");
        free_model(model);
        return NULL;
    }
    if (obj_load(model->object, path) != 0)
    {
        free_model(model);
        return NULL;
    }
    if (model->object->face_count == 0)
    {
        LOG_ERROR("Model has no faces: %s", path);
        free_model(model);
        return NULL;
    }
    return register_model(engine, model);
}

RoninModel *roninCreateCubeModel(RoninEngine *engine, float sideLength)
{
    static const Vec2UV face_uvs[36] = {
        {0,0}, {0,1}, {1,1}, {0,0}, {1,1}, {1,0},
        {0,0}, {1,1}, {1,0}, {0,0}, {0,1}, {1,1},
        {0,0}, {1,1}, {1,0}, {0,0}, {0,1}, {1,1},
        {0,0}, {0,1}, {1,1}, {0,0}, {1,1}, {1,0},
        {0,0}, {0,1}, {1,1}, {0,0}, {1,1}, {1,0},
        {0,0}, {0,1}, {1,1}, {0,0}, {1,1}, {1,0}};

    float half = sideLength / 2.0f;
    if (!(half > 0.0f) || !isfinite(half))
        return NULL;

    RoninModel *model = allocate_model();
    if (!model)
        return NULL;
    Mesh cube = mesh_cube();
    for (int i = 0; i < cube.vertex_count; i++)
        model->vertices[i] = vec3_mul(cube.vertices[i], half);
    for (int i = 0; i < cube.face_count; i++)
        model->faces[i] = cube.faces[i];
    cube.vertices = model->vertices;
    cube.faces = model->faces;
    cube.bounds = aabb_from_vertices(cube.vertices, cube.vertex_count);
    cube.radius *= half;
    cube.face_uvs = face_uvs;
    model->geometry = cube;
    return register_model(engine, model);
}

RoninModel *roninCreatePlaneModel(RoninEngine *engine, float width, float depth)
{
    if (!(width / 2.0f > 0.0f && depth / 2.0f > 0.0f) || !isfinite(width) || !isfinite(depth))
        return NULL;

    RoninModel *model = allocate_model();
    if (!model)
        return NULL;
    model->geometry = mesh_plane(model->vertices, model->faces, 0, 0, width, depth, 0xFFFFFFFF);
    static const Vec2UV face_uvs[] = {{0, 0}, {0, 1}, {1, 1}, {0, 0}, {1, 1}, {1, 0}};
    model->geometry.face_uvs = face_uvs;
    model->geometry.radius = hypotf(width / 2.0f, depth / 2.0f);
    return register_model(engine, model);
}

bool roninUnloadModel(RoninEngine *engine, RoninModel *model)
{
    RoninModel **link = &engine->models;
    while (*link && *link != model)
        link = &(*link)->next;
    if (!*link)
        return false;

    for (int i = 0; i < engine->scene.count; i++)
    {
        const Entity *entity = &engine->scene.entities[i];
        if (entity->active &&
            (model->object ? entity->type == ENTITY_OBJ_MESH && entity->obj_mesh == model->object
                           : entity->type == ENTITY_MESH && entity->mesh == &model->geometry))
            return false;
    }
    for (int i = 0; i < engine->scene.count; i++)
    {
        Entity *entity = &engine->scene.entities[i];
        if (entity->active)
            continue;
        if (model->object && entity->type == ENTITY_OBJ_MESH && entity->obj_mesh == model->object)
            entity->obj_mesh = NULL;
        if (!model->object && entity->type == ENTITY_MESH && entity->mesh == &model->geometry)
            entity->mesh = NULL;
    }

    *link = model->next;
    free_model(model);
    return true;
}

RoninTexture *roninLoadTextureFromFile(RoninEngine *engine, const char *path)
{
    if (!path || !*path)
    {
        LOG_ERROR("A texture path is required");
        return NULL;
    }

    RoninTexture *texture = malloc(sizeof(*texture));
    if (!texture)
    {
        LOG_ERROR("Failed to allocate texture");
        return NULL;
    }
    if (texture_load(&texture->image, path) != 0)
    {
        free(texture);
        return NULL;
    }
    texture->next = engine->textures;
    engine->textures = texture;
    return texture;
}

RoninTexture *roninCreateCheckerboardTexture(RoninEngine *engine, int size, int tileSize,
                                              uint32_t firstColor, uint32_t secondColor)
{
    RoninTexture *texture = malloc(sizeof(*texture));
    if (!texture)
    {
        LOG_ERROR("Failed to allocate texture");
        return NULL;
    }
    if (texture_create_checker(&texture->image, size, tileSize, firstColor, secondColor) != 0)
    {
        free(texture);
        return NULL;
    }
    texture->next = engine->textures;
    engine->textures = texture;
    return texture;
}

static RoninTexture *find_texture(const RoninEngine *engine, const RoninTexture *texture)
{
    RoninTexture *owned = engine->textures;
    while (owned && owned != texture)
        owned = owned->next;
    return owned;
}

bool roninUnloadTexture(RoninEngine *engine, RoninTexture *texture)
{
    RoninTexture **link = &engine->textures;
    while (*link && *link != texture)
        link = &(*link)->next;
    if (!*link)
        return false;

    for (int i = 0; i < engine->scene.count; i++)
    {
        const Entity *entity = &engine->scene.entities[i];
        if (entity->active && entity->texture == &texture->image)
            return false;
    }
    for (int i = 0; i < engine->scene.count; i++)
    {
        Entity *entity = &engine->scene.entities[i];
        if (!entity->active && entity->texture == &texture->image)
            entity->texture = NULL;
    }

    *link = texture->next;
    texture_free(&texture->image);
    free(texture);
    return true;
}

static int entity_index(const Scene *scene, RoninEntityId id)
{
    if (id != RONIN_INVALID_ENTITY_ID)
    {
        for (int i = 0; i < scene->count; i++)
        {
            if (scene->entities[i].active && scene->entities[i].id == id)
                return i;
        }
    }
    return -1;
}

static bool finite_vector(Vec3 v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

RoninEntityId roninCreateEntityFromModel(RoninEngine *engine, const RoninModel *model, Vec3 position, float scale)
{
    if (!finite_vector(position) || !isfinite(scale) || scale <= 0.0f)
        return RONIN_INVALID_ENTITY_ID;

    RoninModel *owned = engine->models;
    while (owned && owned != model)
        owned = owned->next;
    if (!owned)
        return RONIN_INVALID_ENTITY_ID;

    int index = owned->object ? scene_add_obj(&engine->scene, owned->object, position, scale)
                              : scene_add_mesh(&engine->scene, &owned->geometry, position, scale);
    return index < 0 ? RONIN_INVALID_ENTITY_ID : engine->scene.entities[index].id;
}

bool roninDestroyEntity(RoninEngine *engine, RoninEntityId entity)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0)
        return false;

    engine->scene.entities[index] = (Entity){0};
    return true;
}

bool roninIsEntityValid(const RoninEngine *engine, RoninEntityId entity)
{
    return entity_index(&engine->scene, entity) >= 0;
}

int roninGetEntityCount(const RoninEngine *engine)
{
    int count = 0;
    for (int i = 0; i < engine->scene.count; i++)
    {
        if (engine->scene.entities[i].active)
            count++;
    }
    return count;
}

RoninEntityId roninGetEntityIdAtIndex(const RoninEngine *engine, int index)
{
    if (index >= 0)
    {
        for (int i = 0; i < engine->scene.count; i++)
        {
            const Entity *entity = &engine->scene.entities[i];
            if (entity->active && index-- == 0)
                return entity->id;
        }
    }
    return RONIN_INVALID_ENTITY_ID;
}

bool roninGetEntityPosition(const RoninEngine *engine, RoninEntityId entity, Vec3 *position)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !position)
        return false;

    *position = engine->scene.entities[index].position;
    return true;
}

bool roninSetEntityPosition(RoninEngine *engine, RoninEntityId entity, Vec3 position)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !finite_vector(position))
        return false;

    engine->scene.entities[index].position = position;
    return true;
}

bool roninMoveEntity(RoninEngine *engine, RoninEntityId entity, Vec3 displacement)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !finite_vector(displacement))
        return false;

    Entity *target = &engine->scene.entities[index];
    Vec3 result = vec3_add(target->position, displacement);
    if (!finite_vector(result))
        return false;

    target->position = result;
    return true;
}

bool roninGetEntityRotation(const RoninEngine *engine, RoninEntityId entity, Vec3 *radians)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !radians)
        return false;

    *radians = engine->scene.entities[index].rotation;
    return true;
}

bool roninSetEntityRotation(RoninEngine *engine, RoninEntityId entity, Vec3 radians)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !finite_vector(radians))
        return false;

    engine->scene.entities[index].rotation = radians;
    return true;
}

bool roninRotateEntity(RoninEngine *engine, RoninEntityId entity, Vec3 radians)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !finite_vector(radians))
        return false;

    Entity *target = &engine->scene.entities[index];
    Vec3 result = vec3_add(target->rotation, radians);
    if (!finite_vector(result))
        return false;

    target->rotation = result;
    return true;
}

bool roninGetEntityRotationSpeed(const RoninEngine *engine, RoninEntityId entity, Vec3 *radiansPerSecond)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !radiansPerSecond)
        return false;

    *radiansPerSecond = engine->scene.entities[index].rotation_speed;
    return true;
}

bool roninSetEntityRotationSpeed(RoninEngine *engine, RoninEntityId entity, Vec3 radiansPerSecond)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !finite_vector(radiansPerSecond))
        return false;

    scene_set_rotation_speed(&engine->scene, index, radiansPerSecond);
    return true;
}

bool roninGetEntityScale(const RoninEngine *engine, RoninEntityId entity, float *scale)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !scale)
        return false;

    *scale = engine->scene.entities[index].scale;
    return true;
}

bool roninSetEntityScale(RoninEngine *engine, RoninEntityId entity, float scale)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !isfinite(scale) || scale <= 0.0f)
        return false;

    engine->scene.entities[index].scale = scale;
    return true;
}

bool roninGetEntityBounds(const RoninEngine *engine, RoninEntityId entity, AABB *bounds)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !bounds)
        return false;

    *bounds = entity_get_world_aabb(&engine->scene.entities[index]);
    return true;
}

bool roninIsEntityPickable(const RoninEngine *engine, RoninEntityId entity)
{
    int index = entity_index(&engine->scene, entity);
    return index >= 0 && engine->scene.entities[index].pickable;
}

bool roninSetEntityPickable(RoninEngine *engine, RoninEntityId entity, bool pickable)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0)
        return false;

    engine->scene.entities[index].pickable = pickable;
    return true;
}

bool roninSetEntityTexture(RoninEngine *engine, RoninEntityId entity, const RoninTexture *texture,
                           float textureCoordinateScale)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0)
        return false;

    if (!texture)
    {
        scene_set_texture(&engine->scene, index, NULL, 1.0f);
        return true;
    }
    if (!isfinite(textureCoordinateScale))
        return false;

    RoninTexture *owned = find_texture(engine, texture);
    if (!owned)
        return false;

    scene_set_texture(&engine->scene, index, &owned->image, textureCoordinateScale);
    return true;
}

bool roninIsEntityWorldSpaceTextureEnabled(const RoninEngine *engine, RoninEntityId entity)
{
    int index = entity_index(&engine->scene, entity);
    return index >= 0 && engine->scene.entities[index].type == ENTITY_MESH &&
           engine->scene.entities[index].world_space_texture;
}

bool roninSetEntityWorldSpaceTextureEnabled(RoninEngine *engine, RoninEntityId entity, bool enabled)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || engine->scene.entities[index].type != ENTITY_MESH)
        return false;

    engine->scene.entities[index].world_space_texture = enabled;
    return true;
}

Vec3 roninGetCameraPosition(const RoninEngine *engine)
{
    return engine->camera.position;
}

Vec3 roninGetCameraForwardDirection(const RoninEngine *engine)
{
    return engine->camera.direction;
}

Vec3 roninGetCameraRightDirection(const RoninEngine *engine)
{
    return engine->camera.right;
}

Vec3 roninGetCameraUpDirection(const RoninEngine *engine)
{
    return vec3_normalize(vec3_cross(engine->camera.direction, engine->camera.right));
}

void roninGetCameraOrientation(const RoninEngine *engine, float *yaw, float *pitch)
{
    if (yaw)
        *yaw = engine->camera.yaw;
    if (pitch)
        *pitch = engine->camera.pitch;
}

float roninGetCameraFieldOfView(const RoninEngine *engine)
{
    return engine->field_of_view;
}

bool roninSetCameraPosition(RoninEngine *engine, Vec3 position)
{
    if (!finite_vector(position))
        return false;

    engine->camera.position = position;
    return true;
}

bool roninSetCameraOrientation(RoninEngine *engine, float yaw, float pitch)
{
    if (!isfinite(yaw) || !isfinite(pitch))
        return false;

    engine->camera.yaw = yaw;
    engine->camera.pitch = pitch;
    camera_rotate(&engine->camera, 0.0f, 0.0f);
    return true;
}

bool roninSetCameraTarget(RoninEngine *engine, Vec3 target)
{
    if (!finite_vector(target))
        return false;

    Vec3 position = engine->camera.position;
    double x = (double)target.x - position.x;
    double y = (double)target.y - position.y;
    double z = (double)target.z - position.z;
    double horizontal = hypot(x, z);
    if (horizontal == 0.0 && y == 0.0)
        return false;

    float yaw = horizontal == 0.0 ? engine->camera.yaw : (float)atan2(x, z);
    return roninSetCameraOrientation(engine, yaw, (float)atan2(y, horizontal));
}

bool roninRotateCamera(RoninEngine *engine, float deltaYaw, float deltaPitch)
{
    return roninSetCameraOrientation(engine, engine->camera.yaw + deltaYaw, engine->camera.pitch + deltaPitch);
}

bool roninSetCameraFieldOfView(RoninEngine *engine, float verticalRadians)
{
    Mat4 projection;
    if (!calculate_projection(verticalRadians, RENDER_WIDTH, RENDER_HEIGHT, &projection))
        return false;

    engine->field_of_view = verticalRadians;
    engine->projection = projection;
    return true;
}

bool roninMoveCamera(RoninEngine *engine, Vec3 displacement)
{
    return finite_vector(vec3_add(engine->camera.position, displacement)) &&
           camera_try_move(&engine->camera, displacement);
}

bool roninMoveCameraForward(RoninEngine *engine, float distance)
{
    return roninMoveCamera(engine, vec3_mul(engine->camera.direction, distance));
}

bool roninMoveCameraRight(RoninEngine *engine, float distance)
{
    return roninMoveCamera(engine, vec3_mul(engine->camera.right, distance));
}

bool roninMoveCameraUp(RoninEngine *engine, float distance)
{
    return engine->camera.fly_mode && roninMoveCamera(engine, (Vec3){0, distance, 0});
}

bool roninMoveCameraWithCollision(RoninEngine *engine, Vec3 displacement)
{
    return roninMoveCamera(engine, displacement);
}

bool roninIsCameraCollisionEnabled(const RoninEngine *engine)
{
    return !engine->camera.fly_mode;
}

void roninSetCameraCollisionEnabled(RoninEngine *engine, bool enabled)
{
    engine->camera.fly_mode = !enabled;
}

float roninGetCameraFlySpeed(const RoninEngine *engine)
{
    return engine->camera.fly_speed;
}

bool roninSetCameraFlySpeed(RoninEngine *engine, float speed)
{
    if (!isfinite(speed) || speed <= 0.0f)
        return false;

    engine->camera.fly_speed = speed;
    return true;
}

bool roninAddCameraCollider(RoninEngine *engine, AABB bounds)
{
    if (!finite_vector(bounds.min) || !finite_vector(bounds.max) ||
        bounds.min.x > bounds.max.x || bounds.min.y > bounds.max.y || bounds.min.z > bounds.max.z ||
        engine->camera.collider_count >= MAX_COLLIDERS)
        return false;

    camera_add_collider(&engine->camera, bounds);
    return true;
}

bool roninAddCameraColliderFromEntity(RoninEngine *engine, RoninEntityId entity)
{
    AABB bounds;
    return roninGetEntityBounds(engine, entity, &bounds) && roninAddCameraCollider(engine, bounds);
}

void roninClearCameraColliders(RoninEngine *engine)
{
    engine->camera.collider_count = 0;
}

int roninGetCameraColliderCount(const RoninEngine *engine)
{
    return engine->camera.collider_count;
}

bool roninGetCameraColliderBounds(const RoninEngine *engine, int index, AABB *bounds)
{
    if (!bounds || index < 0 || index >= engine->camera.collider_count)
        return false;

    *bounds = engine->camera.colliders[index];
    return true;
}

bool roninApplyGravityToCamera(RoninEngine *engine, float deltaTime)
{
    if (!isfinite(deltaTime) || deltaTime < 0.0f ||
        (double)fabsf(engine->camera.position.y) +
            (double)fmaxf(30.0f, fabsf(engine->camera.velocity_y)) * deltaTime > FLT_MAX)
        return false;

    camera_apply_gravity(&engine->camera, deltaTime);
    return true;
}

bool roninMakeCameraJump(RoninEngine *engine)
{
    if (!roninIsCameraGrounded(engine))
        return false;

    camera_jump(&engine->camera);
    return true;
}

bool roninIsCameraGrounded(const RoninEngine *engine)
{
    return !engine->camera.fly_mode && engine->camera.grounded;
}

Camera *roninGetCamera(RoninEngine *engine)
{
    return &engine->camera;
}

Scene *roninGetScene(RoninEngine *engine)
{
    return &engine->scene;
}

Mat4 roninGetViewProjectionMatrix(RoninEngine *engine)
{
    return mat4_mul(engine->projection, camera_get_view_matrix(&engine->camera));
}

Ray roninGetCameraCenterRay(RoninEngine *engine)
{
    int x, y;
    roninGetRenderCenter(engine, &x, &y);
    return roninGetScreenRay(engine, x, y);
}

bool roninProjectWorldPositionToScreen(RoninEngine *engine, Vec3 position, Vec2 *screenPosition)
{
    if (!screenPosition || !finite_vector(position))
        return false;

    Vec4 clip = mat4_mul_vec4(roninGetViewProjectionMatrix(engine), vec4_from_vec3(position, 1.0f));
    if (!isfinite(clip.w) || clip.w <= CAMERA_NEAR_PLANE)
        return false;

    Vec2 screen = render_project_vertex(clip).screen;
    if (!isfinite(screen.x) || !isfinite(screen.y))
        return false;

    *screenPosition = screen;
    return true;
}

Ray roninGetScreenRay(RoninEngine *engine, int x, int y)
{
    Mat4 view = camera_get_view_matrix(&engine->camera);
    return ray_from_screen(x, y, RENDER_WIDTH, RENDER_HEIGHT, mat4_inverse(engine->projection),
                           mat4_inverse(view), engine->camera.position);
}

RoninEntityId roninCastRay(const RoninEngine *engine, Ray ray, float *distance)
{
    float length = vec3_length(ray.direction);
    if (!finite_vector(ray.origin) || !isfinite(length) || length <= 0.0f)
        return RONIN_INVALID_ENTITY_ID;

    ray.direction = vec3_mul(ray.direction, 1.0f / length);
    float hit_distance;
    int index = scene_ray_pick(&engine->scene, ray, &hit_distance);
    if (index < 0)
        return RONIN_INVALID_ENTITY_ID;
    if (distance)
        *distance = hit_distance;
    return engine->scene.entities[index].id;
}

static bool readable_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;

    fclose(file);
    return true;
}

static char *resolve_level_mesh_path(const char *level_path, const char *mesh_path)
{
    size_t directory_length = 0;
    if (mesh_path[0] != '/' && mesh_path[0] != '\\' && mesh_path[1] != ':')
    {
        const char *slash = strrchr(level_path, '/');
        const char *backslash = strrchr(level_path, '\\');
        if (backslash && (!slash || backslash > slash))
            slash = backslash;
        if (slash)
            directory_length = (size_t)(slash - level_path) + 1;
    }

    size_t mesh_length = strlen(mesh_path);
    if (mesh_length >= SIZE_MAX - directory_length)
        return NULL;

    char *resolved = malloc(directory_length + mesh_length + 1);
    if (!resolved)
        return NULL;

    memcpy(resolved, level_path, directory_length);
    memcpy(resolved + directory_length, mesh_path, mesh_length + 1);
    if (directory_length > 0 && !readable_file(resolved) && readable_file(mesh_path))
        memcpy(resolved, mesh_path, mesh_length + 1);
    return resolved;
}

RoninLevel *roninLoadLevelFromFile(RoninEngine *engine, const char *path)
{
    if (!path || !*path)
    {
        LOG_ERROR("A level path is required");
        return NULL;
    }

    RoninLevel *level = calloc(1, sizeof(*level));
    if (!level)
    {
        LOG_ERROR("Failed to allocate level data");
        return NULL;
    }
    if (level_parse(path, &level->data) != 0)
    {
        free_level(level);
        return NULL;
    }
    if (level->data.has_mesh)
    {
        level->world_path = resolve_level_mesh_path(path, level->data.mesh_path);
        if (!level->world_path)
        {
            LOG_ERROR("Failed to resolve the geometry path for level %s", path);
            free_level(level);
            return NULL;
        }
    }

    level->next = engine->levels;
    engine->levels = level;
    return level;
}

bool roninUnloadLevel(RoninEngine *engine, RoninLevel *level)
{
    RoninLevel **link = &engine->levels;
    while (*link && *link != level)
        link = &(*link)->next;
    if (!*link)
        return false;

    *link = level->next;
    free_level(level);
    return true;
}

static bool owns_level(const RoninEngine *engine, const RoninLevel *level)
{
    const RoninLevel *owned = engine->levels;
    while (owned && owned != level)
        owned = owned->next;
    return owned != NULL;
}

const char *roninGetLevelWorldGeometryPath(const RoninEngine *engine, const RoninLevel *level)
{
    return owns_level(engine, level) ? level->world_path : NULL;
}

int roninGetLevelEntityCount(const RoninEngine *engine, const RoninLevel *level)
{
    if (!owns_level(engine, level))
        return 0;

    int count = 0;
    for (int i = 0; i < level->data.entity_count; i++)
    {
        if (strcmp(level->data.entities[i].type, "player_start") != 0)
            count++;
    }
    return count;
}

bool roninGetLevelEntityDefinition(const RoninEngine *engine, const RoninLevel *level,
                                   int index, RoninLevelEntityDefinition *definition)
{
    if (!definition || index < 0 || !owns_level(engine, level))
        return false;

    for (int i = 0; i < level->data.entity_count; i++)
    {
        const EntityDef *entity = &level->data.entities[i];
        if (strcmp(entity->type, "player_start") != 0 && index-- == 0)
        {
            *definition = (RoninLevelEntityDefinition){
                .type = entity->type,
                .position = {entity->x, entity->y, entity->z},
                .yaw = entity->rot_y * (PI / 180.0f),
                .hasProperties = entity->has_properties,
                .rotation = {entity->rot_x * (PI / 180.0f), entity->rot_y * (PI / 180.0f),
                             entity->rot_z * (PI / 180.0f)},
                .rotationSpeed = {entity->speed_x, entity->speed_y, entity->speed_z},
                .scale = entity->scale,
                .specularStrength = entity->specular,
                .shininess = entity->shininess,
                .pickable = entity->pickable,
                .worldSpaceTexture = entity->world_texture,
            };
            return true;
        }
    }
    return false;
}

bool roninGetLevelPlayerStart(const RoninEngine *engine, const RoninLevel *level, Vec3 *position, float *yaw)
{
    if (!owns_level(engine, level))
        return false;

    for (int i = level->data.entity_count - 1; i >= 0; i--)
    {
        const EntityDef *entity = &level->data.entities[i];
        if (strcmp(entity->type, "player_start") == 0)
        {
            if (position)
                *position = (Vec3){entity->x, entity->y, entity->z};
            if (yaw)
                *yaw = entity->rot_y * (PI / 180.0f);
            return true;
        }
    }
    return false;
}

bool roninLoadWorldGeometryFromFile(RoninEngine *engine, const char *path)
{
    if (!path || !*path)
    {
        LOG_ERROR("A world geometry path is required");
        return false;
    }

    OBJMesh mesh;
    if (obj_load(&mesh, path) != 0)
        return false;
    ChunkGrid chunks = {0};
    CollisionGrid collision = {0};
    if (chunk_grid_build(&chunks, &mesh, CHUNK_SIZE) != 0 ||
        grid_build(&collision, &mesh, GRID_CELL_SIZE) != 0)
    {
        LOG_ERROR("Failed to build world geometry grids for %s", path);
        grid_free(&collision);
        chunk_grid_free(&chunks);
        obj_mesh_free(&mesh);
        return false;
    }

    roninUnloadWorldGeometry(engine);
    engine->world_mesh = mesh;
    engine->chunk_grid = chunks;
    engine->collision_grid = collision;
    engine->collision_grid.mesh = &engine->world_mesh;
    engine->camera.map_grid = &engine->collision_grid;
    return true;
}

bool roninGetWorldGeometryStatistics(const RoninEngine *engine, RoninWorldGeometryStatistics *statistics)
{
    if (!statistics || !engine->camera.map_grid)
        return false;
    const OBJMesh *mesh = &engine->world_mesh;
    const ChunkGrid *chunks = &engine->chunk_grid;
    const CollisionGrid *collision = &engine->collision_grid;
    *statistics = (RoninWorldGeometryStatistics){
        .vertices = mesh->position_count, .triangles = mesh->face_count,
        .materials = mesh->material_count, .textures = mesh->texture_count,
        .chunks = chunks->count, .bounds = mesh->bounds, .chunkSize = chunks->cell_size,
        .chunkColumns = chunks->nx, .chunkRows = chunks->ny, .chunkLayers = chunks->nz,
        .collisionColumns = collision->nx, .collisionRows = collision->ny,
        .collisionLayers = collision->nz, .collisionCellSize = collision->cell_size,
    };
    return true;
}

void roninUnloadWorldGeometry(RoninEngine *engine)
{
    engine->camera.map_grid = NULL;
    grid_free(&engine->collision_grid);
    engine->collision_grid = (CollisionGrid){0};
    chunk_grid_free(&engine->chunk_grid);
    obj_mesh_free(&engine->world_mesh);
}

void roninUpdateScene(RoninEngine *engine, float deltaTime)
{
    if (isfinite(deltaTime) && deltaTime >= 0)
        scene_update(&engine->scene, deltaTime);
}

bool roninSetRenderResolution(RoninEngine *engine, int width, int height)
{
    return resize_render_targets(engine, width, height);
}

void roninGetRenderResolution(const RoninEngine *engine, int *width, int *height)
{
    (void)engine;
    if (width)
        *width = RENDER_WIDTH;
    if (height)
        *height = RENDER_HEIGHT;
}

bool roninSetVerticalSyncEnabled(RoninEngine *engine, bool enabled)
{
    if (SDL_RenderSetVSync(engine->renderer, enabled ? 1 : 0) != 0)
    {
        LOG_ERROR("Failed to change VSync: %s", SDL_GetError());
        return false;
    }

    engine->vertical_sync = enabled;
    return true;
}

bool roninIsVerticalSyncEnabled(const RoninEngine *engine)
{
    return engine->vertical_sync;
}

void roninSetFrustumCullingEnabled(RoninEngine *engine, bool enabled)
{
    engine->frustum_culling = enabled;
}

bool roninIsFrustumCullingEnabled(const RoninEngine *engine)
{
    return engine->frustum_culling;
}

void roninSetBackfaceCullingEnabled(RoninEngine *engine, bool enabled)
{
    engine->backface_culling = enabled;
}

bool roninIsBackfaceCullingEnabled(const RoninEngine *engine)
{
    return engine->backface_culling;
}

void roninSetWireframeEnabled(RoninEngine *engine, bool enabled)
{
    engine->wireframe = enabled;
}

bool roninIsWireframeEnabled(const RoninEngine *engine)
{
    return engine->wireframe;
}

bool roninSetShadingMode(RoninEngine *engine, RoninShadingMode mode)
{
    if (mode < RONIN_SHADING_UNLIT || mode > RONIN_SHADING_PHONG)
        return false;
    engine->shading_mode = mode;
    return true;
}

RoninShadingMode roninGetShadingMode(const RoninEngine *engine)
{
    return engine->shading_mode;
}

static bool valid_light_intensity(float intensity)
{
    return isfinite(intensity) && intensity >= 0.0f && intensity <= RENDER_MAX_LIGHT_INTENSITY;
}

void roninSetAmbientLightColor(RoninEngine *engine, uint32_t color)
{
    engine->lighting.ambient_color = color;
}

uint32_t roninGetAmbientLightColor(const RoninEngine *engine)
{
    return engine->lighting.ambient_color;
}

bool roninSetAmbientLightIntensity(RoninEngine *engine, float intensity)
{
    if (!valid_light_intensity(intensity))
        return false;
    engine->lighting.ambient_intensity = intensity;
    return true;
}

float roninGetAmbientLightIntensity(const RoninEngine *engine)
{
    return engine->lighting.ambient_intensity;
}

RoninLightId roninGetDefaultDirectionalLight(const RoninEngine *engine)
{
    return engine->lighting.lights[0].id;
}

static bool normalize_light_direction(Vec3 *direction)
{
    if (!finite_vector(*direction))
        return false;

    float length = vec3_length(*direction);
    if (isfinite(length) && length >= sqrtf(FLT_MIN))
        *direction = vec3_mul(*direction, 1.0f / length);
    else
    {
        double x = direction->x, y = direction->y, z = direction->z;
        double precise_length = sqrt(x * x + y * y + z * z);
        if (precise_length == 0.0)
            return false;
        *direction = (Vec3){(float)(x / precise_length), (float)(y / precise_length),
                            (float)(z / precise_length)};
    }
    return true;
}

static RoninLightId create_light(RoninEngine *engine, RenderLightType type,
                                 Vec3 position, Vec3 direction)
{
    for (int i = 1; i < RENDER_MAX_LIGHTS; i++)
    {
        RenderLight *light = &engine->lighting.lights[i];
        if (light->id != RONIN_INVALID_LIGHT_ID)
            continue;
        if (s_last_light_id == UINT64_MAX)
            break;

        *light = (RenderLight){
            .id = ++s_last_light_id, .type = type, .position = position, .direction = direction,
            .color = RENDER_DEFAULT_LIGHT_COLOR, .intensity = 1.0f, .range = 10.0f,
            .inner_angle = PI / 6.0f, .outer_angle = PI / 4.0f, .enabled = true,
        };
        return light->id;
    }
    return RONIN_INVALID_LIGHT_ID;
}

RoninLightId roninCreateDirectionalLight(RoninEngine *engine, Vec3 direction)
{
    if (!normalize_light_direction(&direction))
        return RONIN_INVALID_LIGHT_ID;
    return create_light(engine, RENDER_LIGHT_DIRECTIONAL, (Vec3){0}, direction);
}

RoninLightId roninCreatePointLight(RoninEngine *engine, Vec3 position)
{
    if (!finite_vector(position))
        return RONIN_INVALID_LIGHT_ID;
    return create_light(engine, RENDER_LIGHT_POINT, position, (Vec3){0});
}

RoninLightId roninCreateSpotLight(RoninEngine *engine, Vec3 position, Vec3 direction)
{
    if (!finite_vector(position) || !normalize_light_direction(&direction))
        return RONIN_INVALID_LIGHT_ID;
    return create_light(engine, RENDER_LIGHT_SPOT, position, direction);
}

static int light_index(const RoninEngine *engine, RoninLightId light)
{
    if (light != RONIN_INVALID_LIGHT_ID)
        for (int i = 0; i < RENDER_MAX_LIGHTS; i++)
            if (engine->lighting.lights[i].id == light)
                return i;
    return -1;
}

bool roninSetLightPosition(RoninEngine *engine, RoninLightId light, Vec3 position)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type == RENDER_LIGHT_DIRECTIONAL || !finite_vector(position))
        return false;
    engine->lighting.lights[index].position = position;
    return true;
}

bool roninGetLightPosition(const RoninEngine *engine, RoninLightId light, Vec3 *position)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type == RENDER_LIGHT_DIRECTIONAL || !position)
        return false;
    *position = engine->lighting.lights[index].position;
    return true;
}

bool roninMoveLight(RoninEngine *engine, RoninLightId light, Vec3 displacement)
{
    Vec3 position;
    return finite_vector(displacement) && roninGetLightPosition(engine, light, &position) &&
           roninSetLightPosition(engine, light, vec3_add(position, displacement));
}

bool roninSetLightSourceDirection(RoninEngine *engine, RoninLightId light, Vec3 direction)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type == RENDER_LIGHT_POINT ||
        !normalize_light_direction(&direction))
        return false;
    engine->lighting.lights[index].direction = direction;
    return true;
}

bool roninGetLightSourceDirection(const RoninEngine *engine, RoninLightId light, Vec3 *direction)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type == RENDER_LIGHT_POINT || !direction)
        return false;
    *direction = engine->lighting.lights[index].direction;
    return true;
}

bool roninSetLightColor(RoninEngine *engine, RoninLightId light, uint32_t color)
{
    int index = light_index(engine, light);
    if (index < 0)
        return false;
    engine->lighting.lights[index].color = color;
    return true;
}

bool roninGetLightColor(const RoninEngine *engine, RoninLightId light, uint32_t *color)
{
    int index = light_index(engine, light);
    if (index < 0 || !color)
        return false;
    *color = engine->lighting.lights[index].color;
    return true;
}

bool roninSetLightIntensity(RoninEngine *engine, RoninLightId light, float intensity)
{
    int index = light_index(engine, light);
    if (index < 0 || !valid_light_intensity(intensity))
        return false;
    engine->lighting.lights[index].intensity = intensity;
    return true;
}

bool roninGetLightIntensity(const RoninEngine *engine, RoninLightId light, float *intensity)
{
    int index = light_index(engine, light);
    if (index < 0 || !intensity)
        return false;
    *intensity = engine->lighting.lights[index].intensity;
    return true;
}

bool roninSetLightRange(RoninEngine *engine, RoninLightId light, float range)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type == RENDER_LIGHT_DIRECTIONAL ||
        !isfinite(range) || range <= 0.0f)
        return false;
    engine->lighting.lights[index].range = range;
    return true;
}

bool roninGetLightRange(const RoninEngine *engine, RoninLightId light, float *range)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type == RENDER_LIGHT_DIRECTIONAL || !range)
        return false;
    *range = engine->lighting.lights[index].range;
    return true;
}

bool roninSetSpotLightConeAngles(RoninEngine *engine, RoninLightId light, float inner, float outer)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type != RENDER_LIGHT_SPOT ||
        !isfinite(inner) || !isfinite(outer) || inner < 0.0f || inner >= outer ||
        outer > PI * 0.5f || cosf(inner) <= cosf(outer))
        return false;

    engine->lighting.lights[index].inner_angle = inner;
    engine->lighting.lights[index].outer_angle = outer;
    return true;
}

bool roninGetSpotLightConeAngles(const RoninEngine *engine, RoninLightId light, float *inner, float *outer)
{
    int index = light_index(engine, light);
    if (index < 0 || engine->lighting.lights[index].type != RENDER_LIGHT_SPOT || !inner || !outer)
        return false;

    *inner = engine->lighting.lights[index].inner_angle;
    *outer = engine->lighting.lights[index].outer_angle;
    return true;
}

bool roninSetLightEnabled(RoninEngine *engine, RoninLightId light, bool enabled)
{
    int index = light_index(engine, light);
    if (index < 0)
        return false;
    engine->lighting.lights[index].enabled = enabled;
    return true;
}

bool roninIsLightEnabled(const RoninEngine *engine, RoninLightId light)
{
    int index = light_index(engine, light);
    return index >= 0 && engine->lighting.lights[index].enabled;
}

bool roninIsLightValid(const RoninEngine *engine, RoninLightId light)
{
    return light_index(engine, light) >= 0;
}

bool roninGetLightType(const RoninEngine *engine, RoninLightId light, RoninLightType *type)
{
    int index = light_index(engine, light);
    if (index < 0 || !type)
        return false;

    switch (engine->lighting.lights[index].type)
    {
    case RENDER_LIGHT_DIRECTIONAL: *type = RONIN_LIGHT_DIRECTIONAL; break;
    case RENDER_LIGHT_POINT: *type = RONIN_LIGHT_POINT; break;
    case RENDER_LIGHT_SPOT: *type = RONIN_LIGHT_SPOT; break;
    default: return false;
    }
    return true;
}

int roninGetLightCount(const RoninEngine *engine)
{
    int count = 0;
    for (int i = 0; i < RENDER_MAX_LIGHTS; i++)
        if (engine->lighting.lights[i].id != RONIN_INVALID_LIGHT_ID)
            count++;
    return count;
}

RoninLightId roninGetLightIdAtIndex(const RoninEngine *engine, int index)
{
    if (index < 0)
        return RONIN_INVALID_LIGHT_ID;

    for (int i = 0; i < RENDER_MAX_LIGHTS; i++)
    {
        RoninLightId light = engine->lighting.lights[i].id;
        if (light != RONIN_INVALID_LIGHT_ID && index-- == 0)
            return light;
    }
    return RONIN_INVALID_LIGHT_ID;
}

bool roninDestroyLight(RoninEngine *engine, RoninLightId light)
{
    int index = light_index(engine, light);
    if (index <= 0)
        return false;
    engine->lighting.lights[index] = (RenderLight){0};
    return true;
}

bool roninSetEntitySpecularStrength(RoninEngine *engine, RoninEntityId entity, float strength)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !isfinite(strength) || strength < 0.0f || strength > 1.0f)
        return false;

    Entity *target = &engine->scene.entities[index];
    target->specular_strength = strength;
    target->overrides_specular = true;
    return true;
}

bool roninGetEntitySpecularStrength(const RoninEngine *engine, RoninEntityId entity, float *strength)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !strength || !engine->scene.entities[index].overrides_specular)
        return false;

    *strength = engine->scene.entities[index].specular_strength;
    return true;
}

bool roninSetEntityShininess(RoninEngine *engine, RoninEntityId entity, float shininess)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !isfinite(shininess) || shininess < 0.0f || shininess > RENDER_MAX_SHININESS)
        return false;

    Entity *target = &engine->scene.entities[index];
    target->shininess = shininess;
    target->overrides_shininess = true;
    return true;
}

bool roninGetEntityShininess(const RoninEngine *engine, RoninEntityId entity, float *shininess)
{
    int index = entity_index(&engine->scene, entity);
    if (index < 0 || !shininess || !engine->scene.entities[index].overrides_shininess)
        return false;

    *shininess = engine->scene.entities[index].shininess;
    return true;
}

bool roninSetLightDirection(RoninEngine *engine, Vec3 direction)
{
    return roninSetLightSourceDirection(engine, roninGetDefaultDirectionalLight(engine),
                                        vec3_mul(direction, -1.0f));
}

bool roninSetSIMDEnabled(RoninEngine *engine, bool enabled)
{
    (void)engine;
#ifndef USE_SIMD
    if (enabled)
        return false;
#endif
    render_set_simd(enabled);
    return true;
}

bool roninIsSIMDEnabled(const RoninEngine *engine)
{
    (void)engine;
    return render_get_simd();
}

bool roninSetMultithreadingEnabled(RoninEngine *engine, bool enabled)
{
    (void)engine;
    if (enabled && !threadpool_is_active())
        return false;

    render_set_threaded(enabled);
    return true;
}

bool roninIsMultithreadingEnabled(const RoninEngine *engine)
{
    (void)engine;
    return render_get_threaded() && threadpool_is_active();
}

bool roninSetWorkerThreadCount(RoninEngine *engine, int count)
{
    (void)engine;
    if (count < 1 || count > MAX_WORKER_THREADS)
        return false;
    if (count != threadpool_get_count())
    {
        threadpool_shutdown();
        threadpool_init(count);
    }
    return threadpool_get_count() == count;
}

int roninGetWorkerThreadCount(const RoninEngine *engine)
{
    (void)engine;
    return threadpool_get_count();
}

bool roninSetFogConfiguration(RoninEngine *engine, RoninFogConfiguration configuration)
{
    (void)engine;
    if (!isfinite(configuration.startDistance) || !isfinite(configuration.endDistance) ||
        configuration.endDistance <= configuration.startDistance)
        return false;

    render_set_fog(configuration.enabled, configuration.startDistance, configuration.endDistance,
                   configuration.color);
    return true;
}

RoninFogConfiguration roninGetFogConfiguration(const RoninEngine *engine)
{
    (void)engine;
    RoninFogConfiguration fog;
    render_get_fog(&fog.enabled, &fog.startDistance, &fog.endDistance, &fog.color);
    return fog;
}

void roninSetSkyboxColors(RoninEngine *engine, uint32_t topColor, uint32_t bottomColor)
{
    (void)engine;
    render_set_skybox(topColor, bottomColor);
}

void roninRenderScene(RoninEngine *engine)
{
    Mat4 vp = roninGetViewProjectionMatrix(engine);
    Frustum planes = frustum_extract(vp);
    const Frustum *frustum = engine->frustum_culling ? &planes : NULL;
    Vec3 camera_position = engine->camera.position;
    Vec3 light_direction = vec3_mul(engine->lighting.lights[0].direction, -1.0f);
    bool backface_culling = engine->backface_culling;
    bool threaded = render_get_threaded() && threadpool_is_active();
    RenderStats stats = {0};

    RenderShadingMode shading = RENDER_SHADING_FLAT;
    switch (engine->shading_mode)
    {
    case RONIN_SHADING_UNLIT: shading = RENDER_SHADING_UNLIT; break;
    case RONIN_SHADING_FLAT: break;
    case RONIN_SHADING_GOURAUD: shading = RENDER_SHADING_GOURAUD; break;
    case RONIN_SHADING_PHONG: shading = RENDER_SHADING_PHONG; break;
    }
    render_prepare_lighting(shading, &engine->lighting, camera_position);

    render_clear_gradient();
    render_clear_zbuffer();
    if (threaded)
        render_begin_commands();

    if (engine->chunk_grid.count > 0)
    {
        stats.chunks_total = engine->chunk_grid.count;
        if (engine->wireframe)
            chunk_grid_render_wireframe(&engine->chunk_grid, vp, camera_position, frustum,
                                        backface_culling, &stats);
        else
            chunk_grid_render(&engine->chunk_grid, vp, camera_position, light_direction, frustum,
                              backface_culling, &stats);
        stats.chunks_culled = stats.entities_culled;
        stats.entities_culled = 0;
    }

    if (engine->wireframe)
        scene_render_wireframe(&engine->scene, vp, camera_position, frustum, backface_culling, &stats);
    else
        scene_render(&engine->scene, vp, camera_position, light_direction, frustum, backface_culling, &stats);

    if (threaded)
        render_flush_commands();
    engine->statistics = stats;
    engine->has_rendered_frame = true;
}

bool roninPresentFrame(RoninEngine *engine)
{
    if (!engine->has_rendered_frame)
    {
        LOG_ERROR("Render a scene before presenting the framebuffer");
        return false;
    }
    if (SDL_UpdateTexture(engine->presentation_texture, NULL, engine->framebuffer,
                          RENDER_WIDTH * (int)sizeof(*engine->framebuffer)) != 0 ||
        SDL_RenderClear(engine->renderer) != 0 ||
        SDL_RenderCopy(engine->renderer, engine->presentation_texture, NULL, NULL) != 0)
    {
        LOG_ERROR("Failed to present frame: %s", SDL_GetError());
        return false;
    }
    SDL_RenderPresent(engine->renderer);
    return true;
}

bool roninRenderFrame(RoninEngine *engine)
{
    roninRenderScene(engine);
    return roninPresentFrame(engine);
}

RenderStats roninGetRenderingStatistics(const RoninEngine *engine)
{
    return engine->statistics;
}

void roninDrawPixel(RoninEngine *engine, int x, int y, uint32_t color)
{
    if (engine->has_rendered_frame)
        render_set_pixel(x, y, color);
}

void roninDrawLine(RoninEngine *engine, int x1, int y1, int x2, int y2, uint32_t color)
{
    if (engine->has_rendered_frame)
        render_draw_line(x1, y1, x2, y2, color);
}

void roninDrawRectangle(RoninEngine *engine, int x, int y, int width, int height, uint32_t color)
{
    if (!engine->has_rendered_frame || width <= 0 || height <= 0)
        return;

    int right = clamp_to_int((int64_t)x + width - 1);
    int bottom = clamp_to_int((int64_t)y + height - 1);
    render_draw_line(x, y, right, y, color);
    render_draw_line(right, y, right, bottom, color);
    render_draw_line(right, bottom, x, bottom, color);
    render_draw_line(x, bottom, x, y, color);
}

void roninDrawFilledRectangle(RoninEngine *engine, int x, int y, int width, int height, uint32_t color)
{
    if (engine->has_rendered_frame && width > 0 && height > 0)
        hud_blit_rect(x, y, width, height, color);
}

void roninDrawText(RoninEngine *engine, const char *text, int x, int y, uint32_t color)
{
    if (engine->has_rendered_frame)
        hud_draw_text(&engine->default_font, x, y, text, color);
}

void roninDrawTextClipped(RoninEngine *engine, const char *text, int x, int y,
                          int clipX, int clipY, int clipWidth, int clipHeight, uint32_t color)
{
    if (engine->has_rendered_frame)
        hud_draw_text_clipped(&engine->default_font, x, y, text,
                              clipX, clipY, clipWidth, clipHeight, color);
}

void roninMeasureText(const RoninEngine *engine, const char *text, int *width, int *height)
{
    (void)engine;
    size_t length = text ? strlen(text) : 0;
    if (width)
        *width = length > INT_MAX / FONT_GLYPH_W ? INT_MAX : (int)length * FONT_GLYPH_W;
    if (height)
        *height = length > 0 ? FONT_GLYPH_H : 0;
}

bool roninDrawTexture(RoninEngine *engine, const RoninTexture *texture, int x, int y, int width, int height)
{
    if (!engine->has_rendered_frame || width <= 0 || height <= 0)
        return false;

    const RoninTexture *owned = find_texture(engine, texture);
    if (!owned)
        return false;

    const Texture *image = &owned->image;
    int64_t right = (int64_t)x + width;
    int64_t bottom = (int64_t)y + height;
    if (right > RENDER_WIDTH)
        right = RENDER_WIDTH;
    if (bottom > RENDER_HEIGHT)
        bottom = RENDER_HEIGHT;

    int left = x < 0 ? 0 : x;
    int top = y < 0 ? 0 : y;
    if (right <= left || bottom <= top)
        return true;

    for (int py = top; py < bottom; py++)
    {
        size_t source_y = ((int64_t)py - y) * image->height / height;
        for (int px = left; px < right; px++)
        {
            size_t source_x = ((int64_t)px - x) * image->width / width;
            uint32_t color = image->pixels[source_y * image->width + source_x];
            if (color >> 24)
                render_set_pixel(px, py, color);
        }
    }
    return true;
}

void roninDrawCrosshair(RoninEngine *engine, uint32_t color)
{
    if (engine->has_rendered_frame)
        hud_draw_crosshair(color);
}

void roninGetRenderCenter(const RoninEngine *engine, int *x, int *y)
{
    (void)engine;
    if (x)
        *x = RENDER_WIDTH / 2;
    if (y)
        *y = RENDER_HEIGHT / 2;
}

void roninDraw3DLine(RoninEngine *engine, Vec3 start, Vec3 end, uint32_t color)
{
    if (engine->has_rendered_frame && finite_vector(start) && finite_vector(end))
        render_draw_3d_line(start, end, roninGetViewProjectionMatrix(engine), color);
}

void roninDrawBoundingBox(RoninEngine *engine, AABB bounds, uint32_t color)
{
    if (engine->has_rendered_frame && finite_vector(bounds.min) && finite_vector(bounds.max))
        render_draw_aabb(bounds, roninGetViewProjectionMatrix(engine), color);
}


void roninDrawEntityBoundingBox(RoninEngine *engine, RoninEntityId entity, uint32_t color)
{
    AABB bounds;
    if (roninGetEntityBounds(engine, entity, &bounds))
        roninDrawBoundingBox(engine, bounds, color);
}

void roninDrawWorkerTiles(RoninEngine *engine)
{
    if (engine->has_rendered_frame && roninIsMultithreadingEnabled(engine))
        render_draw_tile_debug();
}

static void draw_light_line(Mat4 vp, Vec3 start, Vec3 end, uint32_t color)
{
    if (finite_vector(start) && finite_vector(end))
        render_draw_3d_line(start, end, vp, color);
}

static void draw_light_ring(Mat4 vp, Vec3 center, Vec3 axis_a, Vec3 axis_b, uint32_t color)
{
    const int segments = 24;
    Vec3 first = vec3_add(center, axis_a);
    Vec3 previous = first;
    for (int i = 1; i < segments; i++)
    {
        float angle = (2.0f * PI / segments) * i;
        Vec3 point = vec3_add(center, vec3_add(vec3_mul(axis_a, cosf(angle)),
                                              vec3_mul(axis_b, sinf(angle))));
        draw_light_line(vp, previous, point, color);
        previous = point;
    }
    draw_light_line(vp, previous, first, color);
}

void roninDrawLightSources(RoninEngine *engine)
{
    if (!engine->has_rendered_frame)
        return;

    Mat4 vp = roninGetViewProjectionMatrix(engine);
    Vec3 camera = roninGetCameraPosition(engine);
    Vec3 right = roninGetCameraRightDirection(engine);
    Vec3 origin = vec3_add(vec3_add(camera, vec3_mul(roninGetCameraForwardDirection(engine), 5.0f)),
                           vec3_mul(roninGetCameraUpDirection(engine), 0.75f));
    int directional_count = 0;

    for (int i = 0; i < RENDER_MAX_LIGHTS; i++)
    {
        const RenderLight *light = &engine->lighting.lights[i];
        if (!light->id)
            continue;
        uint32_t rgb = light->color & 0xFFFFFFu;
        uint32_t color = light->enabled && rgb ? 0xFF000000u | rgb : 0xFF888888u;
        Vec3 direction = light->direction;
        Vec3 side = vec3_normalize(vec3_cross(direction, fabsf(direction.y) < 0.9f ?
                                              (Vec3){0, 1, 0} : (Vec3){1, 0, 0}));

        if (light->type == RENDER_LIGHT_DIRECTIONAL)
        {
            Vec3 start = vec3_add(origin, vec3_mul(right, 0.6f + 0.65f * directional_count++));
            Vec3 end = vec3_add(start, vec3_mul(direction, 1.5f));
            Vec3 base = vec3_sub(end, vec3_mul(direction, 0.3f));
            Vec3 wing = vec3_mul(side, 0.15f);
            draw_light_line(vp, start, end, color);
            draw_light_line(vp, end, vec3_add(base, wing), color);
            draw_light_line(vp, end, vec3_sub(base, wing), color);
            continue;
        }

        Vec3 position = light->position;
        for (int axis = 0; axis < 3; axis++)
        {
            Vec3 offset = {axis == 0 ? 0.15f : 0, axis == 1 ? 0.15f : 0, axis == 2 ? 0.15f : 0};
            draw_light_line(vp, vec3_sub(position, offset), vec3_add(position, offset), color);
        }

        float range = light->range;
        if (light->type == RENDER_LIGHT_POINT)
        {
            Vec3 x = {range, 0, 0}, y = {0, range, 0}, z = {0, 0, range};
            draw_light_ring(vp, position, x, y, color);
            draw_light_ring(vp, position, x, z, color);
            draw_light_ring(vp, position, y, z, color);
        }
        else
        {
            float radius = range * sinf(light->outer_angle);
            Vec3 center = vec3_add(position, vec3_mul(direction, range * cosf(light->outer_angle)));
            Vec3 x = vec3_mul(side, radius);
            Vec3 y = vec3_mul(vec3_cross(direction, side), radius);
            draw_light_line(vp, position, vec3_add(position, vec3_mul(direction, range)), color);
            draw_light_ring(vp, center, x, y, color);
            draw_light_line(vp, position, vec3_add(center, x), color);
            draw_light_line(vp, position, vec3_sub(center, x), color);
            draw_light_line(vp, position, vec3_add(center, y), color);
            draw_light_line(vp, position, vec3_sub(center, y), color);
        }
    }
}

void roninDrawFramesPerSecond(RoninEngine *engine)
{
    if (!engine->has_rendered_frame)
        return;

    float delta_time = roninGetFrameDeltaTime(engine);
    float fps = delta_time > 0.0001f ? 1.0f / delta_time : 0.0f;
    engine->smoothed_fps = engine->smoothed_fps < 0.0f ?
        fps : engine->smoothed_fps * 0.95f + fps * 0.05f;

    char label[16];
    snprintf(label, sizeof(label), "FPS:%4.0f", engine->smoothed_fps);
    int width;
    roninMeasureText(engine, label, &width, NULL);
    roninDrawFilledRectangle(engine, 2, 2, width + 4, FONT_GLYPH_H + 4, 0xFF0A0A0A);
    roninDrawText(engine, label, 5, 5, 0xFF000000);
    roninDrawText(engine, label, 4, 4, 0xFF00FF00);
}

void roninDrawRenderingStatistics(RoninEngine *engine, int totalEntities)
{
    if (!engine->has_rendered_frame || totalEntities < 0)
        return;

    const RenderStats *stats = &engine->statistics;
    char labels[4][32];
    int rows = stats->chunks_total > 0 ? 4 : 3;
    snprintf(labels[0], sizeof(labels[0]), "ENT:%d/%d", totalEntities - stats->entities_culled, totalEntities);
    snprintf(labels[1], sizeof(labels[1]), "TRI:%d BF:%d", stats->triangles_drawn, stats->backface_culled);
    snprintf(labels[2], sizeof(labels[2]), "CL:%d skip", stats->clip_trivial);
    if (rows == 4)
        snprintf(labels[3], sizeof(labels[3]), "CHK:%d/%d", stats->chunks_total - stats->chunks_culled,
                 stats->chunks_total);

    int text_width = 0;
    for (int row = 0; row < rows; row++)
    {
        int width;
        roninMeasureText(engine, labels[row], &width, NULL);
        if (width > text_width)
            text_width = width;
    }

    int x = RENDER_WIDTH - text_width - 6;
    int row_height = FONT_GLYPH_H + 2;
    roninDrawFilledRectangle(engine, x - 2, 2, text_width + 4, row_height * rows + 4, 0xFF0A0A0A);
    for (int row = 0; row < rows; row++)
    {
        int y = 4 + row * row_height;
        roninDrawText(engine, labels[row], x + 1, y + 1, 0xFF000000);
        roninDrawText(engine, labels[row], x, y, row == 3 ? 0xFF88FF88 : 0xFF00CCFF);
    }
}
