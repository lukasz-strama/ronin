#include "ronin.h"
#include "core/chunk.h"
#include "core/collision_grid.h"
#include "core/log.h"
#include "core/threads.h"
#include "graphics/render.h"

#include <stdlib.h>

#define PI 3.14159265358979323846f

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
    Camera camera;
    OBJMesh world_mesh;
    CollisionGrid collision_grid;
    ChunkGrid chunk_grid;
    Vec3 light_direction;
    RenderStats statistics;
    uint64_t previous_frame_counter;
    uint64_t counter_frequency;
    float frame_delta_time;
    bool frame_started;
    bool window_open;
    bool frustum_culling;
    bool backface_culling;
    bool wireframe;
};

static RoninEngine *s_active_engine;

RoninEngineConfiguration roninGetDefaultEngineConfiguration(void)
{
    return (RoninEngineConfiguration){
        .windowTitle = "Ronin",
        .windowWidth = 800,
        .windowHeight = 600,
        .renderWidth = DEFAULT_RENDER_WIDTH,
        .renderHeight = DEFAULT_RENDER_HEIGHT,
        .verticalSyncEnabled = true};
}

static void update_projection(RoninEngine *engine)
{
    float aspect = (float)RENDER_WIDTH / (float)RENDER_HEIGHT;
    engine->projection = mat4_perspective(engine->field_of_view, aspect, 0.1f, 10000.0f);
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
    update_projection(engine);
    return true;
}

RoninEngine *roninCreateEngine(const RoninEngineConfiguration *configuration)
{
    RoninEngineConfiguration defaults = roninGetDefaultEngineConfiguration();
    if (!configuration)
        configuration = &defaults;

    if (s_active_engine || configuration->windowWidth <= 0 || configuration->windowHeight <= 0 ||
        render_resolution_pixels(configuration->renderWidth, configuration->renderHeight) == 0)
    {
        LOG_ERROR("Cannot create engine with these dimensions or while an engine is active");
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

    int workers = SDL_GetCPUCount();
    threadpool_init(workers > 0 ? workers : 4);
    render_set_threaded(false);
    render_set_simd(false);
    render_set_fog(false, 10.0f, 50.0f, 0xFF818181);
    render_set_skybox(0xFF0000AA, 0xFF808080);
    scene_init(&engine->scene);
    camera_init(&engine->camera, (Vec3){0}, 0, 0);

    engine->light_direction = vec3_normalize((Vec3){0.5f, 1.0f, -0.5f});
    engine->frustum_culling = true;
    engine->backface_culling = true;
    engine->counter_frequency = SDL_GetPerformanceFrequency();
    engine->window_open = true;
    return engine;

sdl_failure:
    LOG_ERROR("Failed to create SDL window or renderer: %s", SDL_GetError());
    roninDestroyEngine(engine);
    return NULL;
}

void roninDestroyEngine(RoninEngine *engine)
{
    if (!engine || engine != s_active_engine)
        return;

    threadpool_shutdown();
    render_shutdown();
    chunk_grid_free(&engine->chunk_grid);
    grid_free(&engine->collision_grid);
    obj_mesh_free(&engine->world_mesh);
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

void roninBeginFrame(RoninEngine *engine)
{
    uint64_t now = SDL_GetPerformanceCounter();
    engine->frame_delta_time = engine->frame_started && engine->counter_frequency ?
        (float)((double)(now - engine->previous_frame_counter) / (double)engine->counter_frequency) : 0.0f;
    engine->previous_frame_counter = now;
    engine->frame_started = true;
}

float roninGetFrameDeltaTime(const RoninEngine *engine)
{
    return engine->frame_delta_time;
}

bool roninPollInputEvent(RoninEngine *engine, SDL_Event *event)
{
    if (!SDL_PollEvent(event))
        return false;

    if (event->type == SDL_QUIT ||
        (event->type == SDL_WINDOWEVENT && event->window.event == SDL_WINDOWEVENT_CLOSE &&
         event->window.windowID == SDL_GetWindowID(engine->window)))
        engine->window_open = false;
    return true;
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

Ray roninGetScreenRay(RoninEngine *engine, int x, int y)
{
    Mat4 view = camera_get_view_matrix(&engine->camera);
    return ray_from_screen(x, y, RENDER_WIDTH, RENDER_HEIGHT, mat4_inverse(engine->projection),
                           mat4_inverse(view), engine->camera.position);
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

    chunk_grid_free(&engine->chunk_grid);
    grid_free(&engine->collision_grid);
    obj_mesh_free(&engine->world_mesh);
    engine->world_mesh = mesh;
    engine->chunk_grid = chunks;
    engine->collision_grid = collision;
    engine->collision_grid.mesh = &engine->world_mesh;
    engine->camera.map_grid = &engine->collision_grid;
    return true;
}

void roninUpdateScene(RoninEngine *engine, float deltaTime)
{
    scene_update(&engine->scene, deltaTime);
}

bool roninSetRenderResolution(RoninEngine *engine, int width, int height)
{
    return resize_render_targets(engine, width, height);
}

void roninSetFrustumCullingEnabled(RoninEngine *engine, bool enabled)
{
    engine->frustum_culling = enabled;
}

void roninSetBackfaceCullingEnabled(RoninEngine *engine, bool enabled)
{
    engine->backface_culling = enabled;
}

void roninSetWireframeEnabled(RoninEngine *engine, bool enabled)
{
    engine->wireframe = enabled;
}

void roninRenderScene(RoninEngine *engine)
{
    Mat4 vp = roninGetViewProjectionMatrix(engine);
    Frustum planes = frustum_extract(vp);
    const Frustum *frustum = engine->frustum_culling ? &planes : NULL;
    Vec3 camera_position = engine->camera.position;
    Vec3 light_direction = engine->light_direction;
    bool backface_culling = engine->backface_culling;
    bool threaded = render_get_threaded() && threadpool_is_active();
    RenderStats stats = {0};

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
}

bool roninPresentFrame(RoninEngine *engine)
{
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

RenderStats roninGetRenderingStatistics(const RoninEngine *engine)
{
    return engine->statistics;
}
