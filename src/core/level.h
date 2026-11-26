#ifndef LEVEL_H
#define LEVEL_H

#include <stdbool.h>

#define ENTITY_TYPE_MAX_LEN 32
#define LEVEL_MESH_PATH_MAX 256
#define MAX_ENTITY_DEFS 64

typedef struct
{
    char type[ENTITY_TYPE_MAX_LEN];
    float x, y, z;
    float rot_y;
} EntityDef;

typedef struct
{
    char mesh_path[LEVEL_MESH_PATH_MAX];
    EntityDef entities[MAX_ENTITY_DEFS];
    int entity_count;
    bool has_mesh;
} LevelData;

int level_parse(const char *path, LevelData *data);

#endif
