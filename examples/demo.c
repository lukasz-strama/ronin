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
