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
} DemoEntity;

typedef struct
{
    RoninEngine *engine;
    const RoninModel *teapot;
    const RoninModel *cube;
    DemoEntity entities[DEMO_ENTITY_SLOT_LIMIT];
    int entity_slot_count;
    char *current_map_path;
    RoninLightId level_sun;
    GameState *state;
    RoninEntityId selected_entity;
    bool *debug_aabb;
} CommandContext;

bool demo_track_entity(CommandContext *ctx, RoninEntityId entity, const char *level_type);
int demo_get_entity_slot(const CommandContext *ctx, RoninEntityId entity);
bool console_report_entity(Console *con, const CommandContext *ctx, RoninEntityId entity,
                           const char *action, const Vec3 *projectile_position);
void console_execute(Console *con, CommandContext *ctx);

#endif
