#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdbool.h>
#include "ronin.h"

typedef enum
{
    GAME_STATE_PLAYING,
    GAME_STATE_PAUSED,
    GAME_STATE_CONSOLE
} GameState;

#define CONSOLE_INPUT_MAX 128
#define CONSOLE_LOG_LINES 128
#define CONSOLE_LOG_LINE_LEN 64

typedef struct
{
    char input[CONSOLE_INPUT_MAX];
    int cursor;

    char log[CONSOLE_LOG_LINES][CONSOLE_LOG_LINE_LEN];
    int log_count;
    void (*log_sink)(const char *line);
    int scroll_offset; // 0 = standard (bottom), > 0 = lines scrolled up

    bool wireframe;
    bool debug_rays;
    bool backface_cull;
    bool show_debug;
    bool debug_tiles;
    bool debug_lights;
} Console;

void console_init(Console *con);
void console_clear_input(Console *con);
void console_push_char(Console *con, char c);
void console_pop_char(Console *con);
void console_log(Console *con, const char *fmt, ...);
void console_scroll(Console *con, int delta);
void console_draw(RoninEngine *engine, const Console *con);

// Numeric console slots preserve the demo's existing command syntax.
#define DEMO_ENTITY_SLOT_LIMIT 128

typedef struct
{
    RoninEntityId id;
    const char *level_type;
    float hit_timer;
    int collider_index;
} DemoEntity;

typedef struct
{
    RoninEngine *engine;
    const RoninModel *teapot;
    const RoninModel *cube;
    const RoninModel *floor_tile;
    const RoninTexture *floor_texture;
    DemoEntity entities[DEMO_ENTITY_SLOT_LIMIT];
    int entity_slot_count;
    int first_entity_slot;
    char *current_map_path;
    char *current_level_path;
    RoninLevel *current_level;
    RoninLightId level_sun;
    RoninLightId level_lights[RENDER_MAX_LIGHTS - 1];
    GameState *state;
    RoninEntityId selected_entity;
    bool *debug_aabb;
} CommandContext;

bool demo_track_entity(CommandContext *ctx, RoninEntityId entity, const char *level_type);
int demo_get_entity_slot(const CommandContext *ctx, RoninEntityId entity);
bool console_report_entity(Console *con, const CommandContext *ctx, RoninEntityId entity,
                           const char *action, const Vec3 *projectile_position);
void demo_add_entity_collider(CommandContext *ctx, RoninEntityId entity);
void demo_refresh_entity_collider(CommandContext *ctx, RoninEntityId entity);
bool demo_remove_entity(CommandContext *ctx, RoninEntityId entity);
RoninEntityId spawn_demo_entity(CommandContext *ctx, const RoninModel *model, Vec3 position,
                       float scale, const char *level_type);
int load_demo_map(const char *path, CommandContext *ctx);
int load_demo_level(const char *path, CommandContext *ctx);
int save_demo_level(const char *path, const CommandContext *ctx);
void console_execute_command(Console *con, CommandContext *ctx, const char *command);
void console_execute(Console *con, CommandContext *ctx);

#endif
