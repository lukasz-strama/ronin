#include "core/level.h"
#include "core/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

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
    char line[8192];

    while (fgets(line, sizeof(line), fp))
    {
        trim_line(line);

        // Skip comments and empty lines
        if (line[0] == '#' || line[0] == '\0')
            continue;

        char keyword[32];
        int offset;
        if (sscanf(line, "%31s %n", keyword, &offset) != 1)
            continue;

        if (strcmp(keyword, "mesh") == 0)
        {
            const char *args = line + offset;
            const char *end = *args == '"' ? strchr(++args, '"') : args + strcspn(args, " \t");
            if (end && end > args && (size_t)(end - args) < sizeof(data->mesh_path))
            {
                memcpy(data->mesh_path, args, (size_t)(end - args));
                data->mesh_path[end - args] = '\0';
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
            *def = (EntityDef){0};
            int suffix = 0;
            int n = sscanf(line + offset, "%31s %f %f %f %f %n",
                           def->type, &def->x, &def->y, &def->z, &def->rot_y, &suffix);
            if (n >= 4 && isfinite(def->x) && isfinite(def->y) &&
                isfinite(def->z) && isfinite(def->rot_y))
            {
                if (suffix && strncmp(line + offset + suffix, "properties ", 11) == 0)
                {
                    char pickable, world_texture;
                    if (sscanf(line + offset + suffix + 11, "%f %f %f %f %f %f %c %c %f %f",
                               &def->rot_x, &def->rot_z, &def->speed_x, &def->speed_y,
                               &def->speed_z, &def->scale, &pickable, &world_texture,
                               &def->specular, &def->shininess) != 10 ||
                        !isfinite(def->rot_x) || !isfinite(def->rot_z) ||
                        !isfinite(def->speed_x) || !isfinite(def->speed_y) || !isfinite(def->speed_z) ||
                        !isfinite(def->scale) || def->scale <= 0 ||
                        !(def->specular == -1 || (def->specular >= 0 && def->specular <= 1)) ||
                        !(def->shininess == -1 || (def->shininess >= 0 && def->shininess <= 1000)) ||
                        (pickable != '0' && pickable != '1') || (world_texture != '0' && world_texture != '1'))
                    {
                        LOG_ERROR("Invalid entity properties in %s", path);
                        fclose(fp);
                        return 1;
                    }
                    def->has_properties = true;
                    def->pickable = pickable == '1';
                    def->world_texture = world_texture == '1';
                }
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
            *def = (EntityDef){.type = "player_start"};
            int n = sscanf(line + offset, "%f %f %f %f",
                           &def->x, &def->y, &def->z, &def->rot_y);
            if (n >= 3 && isfinite(def->x) && isfinite(def->y) &&
                isfinite(def->z) && isfinite(def->rot_y))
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
