#include "core/level.h"
#include "core/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static void trim_line(char *line)
{
    size_t length = strlen(line);
    while (length > 0 && isspace((unsigned char)line[length - 1]))
        line[--length] = '\0';
}

int level_parse(const char *path, LevelData *data)
{
    FILE *fp = fopen(path, "r");
    if (!fp)
    {
        LOG_ERROR("Failed to open level file: %s", path);
        return 1;
    }

    memset(data, 0, sizeof(LevelData));
    char line[512];

    while (fgets(line, sizeof(line), fp))
    {
        trim_line(line);

        // Skip comments and empty lines
        if (line[0] == '#' || line[0] == '\0')
            continue;

        char keyword[32];
        if (sscanf(line, "%31s", keyword) != 1)
            continue;

        if (strcmp(keyword, "mesh") == 0)
        {
            if (sscanf(line, "mesh %255s", data->mesh_path) == 1)
            {
                data->has_mesh = true;
                LOG_INFO("Level mesh: %s", data->mesh_path);
            }
        }
        else if (strcmp(keyword, "entity") == 0)
        {
            if (data->entity_count >= MAX_ENTITY_DEFS)
            {
                LOG_WARN("Max entity definitions reached, skipping");
                continue;
            }

            EntityDef *def = &data->entities[data->entity_count];
            int n = sscanf(line, "entity %31s %f %f %f %f",
                           def->type, &def->x, &def->y, &def->z, &def->rot_y);
            if (n >= 4)
            {
                if (n == 4)
                    def->rot_y = 0.0f;
                data->entity_count++;
                LOG_INFO("Entity def: %s at (%.1f, %.1f, %.1f)",
                         def->type, def->x, def->y, def->z);
            }
        }
        else if (strcmp(keyword, "player_start") == 0)
        {
            // Handle player_start as a special entity without the "entity" prefix
            if (data->entity_count >= MAX_ENTITY_DEFS)
                continue;

            EntityDef *def = &data->entities[data->entity_count];
            strcpy(def->type, "player_start");
            int n = sscanf(line, "player_start %f %f %f %f",
                           &def->x, &def->y, &def->z, &def->rot_y);
            if (n >= 3)
            {
                if (n == 3)
                    def->rot_y = 0.0f;
                data->entity_count++;
                LOG_INFO("Player start: (%.1f, %.1f, %.1f) yaw=%.1f",
                         def->x, def->y, def->z, def->rot_y);
            }
        }
    }

    if (ferror(fp))
    {
        LOG_ERROR("Failed to read level file: %s", path);
        fclose(fp);
        return 1;
    }

    fclose(fp);
    LOG_INFO("Parsed level: %d entity definitions", data->entity_count);
    return 0;
}
