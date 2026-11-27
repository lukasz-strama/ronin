#include "core/obj_loader.h"
#include "core/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <float.h>
#include <math.h>

#define OBJ_INITIAL_CAP 1024

// Read an entire file into a heap-allocated buffer.
// Returns NULL on failure. Caller must free() the result.
static char *obj_read_file(const char *path, long *out_size, bool *allocation_failed)
{
    *allocation_failed = false;
    FILE *fp = fopen(path, "r");
    if (!fp)
    {
        LOG_ERROR("Cannot open file: %s", path);
        return NULL;
    }

    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    if (size <= 0)
    {
        LOG_ERROR("File is empty or unreadable: %s", path);
        fclose(fp);
        return NULL;
    }

    char *buffer = NULL;
    if ((uintmax_t)size < SIZE_MAX)
        buffer = malloc((size_t)size + 1);
    if (!buffer)
    {
        *allocation_failed = true;
        LOG_ERROR("Failed to allocate %ld bytes for file: %s", size, path);
        fclose(fp);
        return NULL;
    }

    long bytes_read = (long)fread(buffer, 1, size, fp);
    fclose(fp);

    buffer[bytes_read] = '\0';
    if (out_size)
        *out_size = bytes_read;

    return buffer;
}

// Grow a dynamic array when capacity is reached
static void *obj_grow(void *ptr, int *cap, size_t elem_size)
{
    if (*cap > INT_MAX / 2 || (size_t)*cap > SIZE_MAX / elem_size / 2)
    {
        LOG_ERROR("OBJ buffer capacity overflow");
        return NULL;
    }
    int new_cap = (*cap) * 2;
    void *new_ptr = realloc(ptr, (size_t)new_cap * elem_size);
    if (!new_ptr)
    {
        LOG_ERROR("Failed to grow buffer from %d to %d elements", *cap, new_cap);
        return NULL;
    }
    *cap = new_cap;
    return new_ptr;
}

static int obj_parse_index(const char **token, int count)
{
    char *end;
    errno = 0;
    long index = strtol(*token, &end, 10);
    if (end == *token || errno == ERANGE || index == 0 || index > INT_MAX ||
        index < -(long)count || (*end != '\0' && *end != '/' && *end != '\r'))
        return -1;

    *token = end;
    return index < 0 ? count + (int)index : (int)index - 1;
}

// Convert absolute and relative OBJ face indices to zero-based indices.
// Missing components are set to -1.
static void obj_parse_face_index(const char *token, int positions, int texcoords, int normals,
                                 int *vi, int *ti, int *ni)
{
    *vi = obj_parse_index(&token, positions);
    *ti = -1;
    *ni = -1;

    if (*vi < 0 || *token != '/')
        return;

    token++;
    const char *normal = strchr(token, '/');
    *ti = obj_parse_index(&token, texcoords);
    if (normal)
    {
        normal++;
        *ni = obj_parse_index(&normal, normals);
    }
}

// Extract directory portion of a file path into dir_buf
static void obj_get_dir(const char *path, char *dir_buf, int buf_size)
{
    strncpy(dir_buf, path, buf_size - 1);
    dir_buf[buf_size - 1] = '\0';

    char *last_slash = strrchr(dir_buf, '/');
    if (last_slash)
        *(last_slash + 1) = '\0';
    else
        dir_buf[0] = '\0';
}

static bool mtl_read_rgb(const char *text, Vec3 *color)
{
    Vec3 rgb;
    if (sscanf(text, "%f %f %f", &rgb.x, &rgb.y, &rgb.z) != 3 ||
        !isfinite(rgb.x) || !isfinite(rgb.y) || !isfinite(rgb.z))
        return false;

    *color = (Vec3){fminf(1.0f, fmaxf(0.0f, rgb.x)),
                    fminf(1.0f, fmaxf(0.0f, rgb.y)),
                    fminf(1.0f, fmaxf(0.0f, rgb.z))};
    return true;
}

static uint32_t kd_to_argb(Vec3 color)
{
    uint32_t r = (uint32_t)(color.x * 255.0f);
    uint32_t g = (uint32_t)(color.y * 255.0f);
    uint32_t b = (uint32_t)(color.z * 255.0f);
    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

// Parse a .mtl file and populate materials in the mesh.
// dir is the directory prefix for relative texture paths.
static int obj_load_mtl(OBJMesh *mesh, const char *mtl_path, const char *dir)
{
    char full_path[512];
    snprintf(full_path, sizeof(full_path), "%s%s", dir, mtl_path);

    bool allocation_failed;
    char *mtl_data = obj_read_file(full_path, NULL, &allocation_failed);
    if (!mtl_data)
    {
        LOG_WARN("Cannot open MTL file: %s", full_path);
        return allocation_failed ? 1 : 0;
    }

    OBJMaterial *cur = NULL;
    char *line = mtl_data;
    while (line && *line)
    {
        char *eol = strchr(line, '\n');
        if (eol)
            *eol = '\0';

        while (*line == ' ' || *line == '\t')
            line++;

        // Remove trailing whitespace/carriage return
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = '\0';

        if (strncmp(line, "newmtl ", 7) == 0)
        {
            if (mesh->material_count >= OBJ_MAX_MATERIALS)
            {
                LOG_WARN("Max materials reached (%d)", OBJ_MAX_MATERIALS);
                cur = NULL;
            }
            else
            {
                cur = &mesh->materials[mesh->material_count++];
                memset(cur, 0, sizeof(OBJMaterial));
                cur->texture_id = -1;
                cur->color = 0xFFCCCCCC;
                cur->lighting.shininess = RENDER_DEFAULT_SHININESS;
                strncpy(cur->name, line + 7, OBJ_MTL_NAME_MAX - 1);
            }
        }
        else if (cur && strncmp(line, "map_Kd ", 7) == 0)
        {
            strncpy(cur->diffuse_path, line + 7, sizeof(cur->diffuse_path) - 1);
        }
        else if (cur && line[0] == 'K' && line[1] && (line[2] == ' ' || line[2] == '\t'))
        {
            Vec3 color;
            if (line[1] == 'd' && mtl_read_rgb(line + 3, &color))
                cur->color = kd_to_argb(color);
            else if (line[1] == 's')
                mtl_read_rgb(line + 3, &cur->lighting.specular);
        }
        else if (cur && (strncmp(line, "Ns ", 3) == 0 || strncmp(line, "Ns\t", 3) == 0))
        {
            float exponent;
            if (sscanf(line + 3, "%f", &exponent) == 1 && isfinite(exponent))
                cur->lighting.shininess = fminf(RENDER_MAX_SHININESS, fmaxf(0.0f, exponent));
        }

        line = eol ? eol + 1 : NULL;
    }

    free(mtl_data);
    LOG_INFO("MTL loaded: %s (%d materials)", full_path, mesh->material_count);
    return 0;
}

// Load all referenced textures from parsed materials.
// Sets texture_id on each material that has a valid diffuse map.
static int obj_load_textures(OBJMesh *mesh, const char *dir)
{
    // Count how many materials have a diffuse map
    int tex_needed = 0;
    for (int i = 0; i < mesh->material_count; i++)
    {
        if (mesh->materials[i].diffuse_path[0] != '\0')
            tex_needed++;
    }

    if (tex_needed == 0)
        return 0;

    mesh->textures = (Texture *)calloc(tex_needed, sizeof(Texture));
    if (!mesh->textures)
    {
        LOG_ERROR("Failed to allocate %d textures", tex_needed);
        return 1;
    }

    int loaded = 0;
    for (int i = 0; i < mesh->material_count; i++)
    {
        OBJMaterial *mat = &mesh->materials[i];
        if (mat->diffuse_path[0] == '\0')
            continue;

        char full_path[512];
        snprintf(full_path, sizeof(full_path), "%s%s", dir, mat->diffuse_path);

        if (texture_load(&mesh->textures[loaded], full_path) == 0)
        {
            mat->texture_id = loaded;
            loaded++;
        }
        else
        {
            LOG_WARN("Failed to load texture: %s", full_path);
        }
    }

    mesh->texture_count = loaded;
    LOG_INFO("Loaded %d/%d textures", loaded, tex_needed);
    return 0;
}

// Find material index by name, returns -1 if not found
static int obj_find_material(const OBJMesh *mesh, const char *name)
{
    for (int i = 0; i < mesh->material_count; i++)
    {
        if (strcmp(mesh->materials[i].name, name) == 0)
            return i;
    }
    return -1;
}

typedef struct
{
    unsigned long group;
    int position;
    int vertex;
    double x, y, z; // Area-weighted face normal.
} SmoothCorner;

static int compare_smooth_corners(const void *a, const void *b)
{
    const SmoothCorner *left = a;
    const SmoothCorner *right = b;
    if (left->group != right->group)
        return left->group < right->group ? -1 : 1;
    if (left->position != right->position)
        return left->position < right->position ? -1 : 1;
    return (left->vertex > right->vertex) - (left->vertex < right->vertex);
}

static Vec3 obj_unit_normal(double x, double y, double z)
{
    double length = sqrt(x * x + y * y + z * z);
    if (!isfinite(length) || length == 0.0)
        return (Vec3){0};
    return (Vec3){(float)(x / length), (float)(y / length), (float)(z / length)};
}

static bool obj_generate_missing_normals(OBJVertex *vertices, const OBJFace *faces, int count)
{
    size_t smooth_count = 0;
    bool needs_smoothing = false;
    for (int i = 0; i < count; i++)
    {
        if (!faces[i].smoothing_group)
            continue;
        smooth_count += 3;
        needs_smoothing |= vec3_dot(vertices[faces[i].a].normal, vertices[faces[i].a].normal) == 0 ||
                           vec3_dot(vertices[faces[i].b].normal, vertices[faces[i].b].normal) == 0 ||
                           vec3_dot(vertices[faces[i].c].normal, vertices[faces[i].c].normal) == 0;
    }

    SmoothCorner *corners = NULL;
    if (needs_smoothing)
    {
        if (smooth_count > SIZE_MAX / sizeof(*corners))
            return false;
        corners = malloc(smooth_count * sizeof(*corners));
        if (!corners)
            return false;
    }

    size_t next = 0;
    for (int i = 0; i < count; i++)
    {
        const OBJFace *face = &faces[i];
        Vec3 a = vertices[face->a].position;
        Vec3 b = vertices[face->b].position;
        Vec3 c = vertices[face->c].position;
        double bx = (double)b.x - a.x, by = (double)b.y - a.y, bz = (double)b.z - a.z;
        double cx = (double)c.x - a.x, cy = (double)c.y - a.y, cz = (double)c.z - a.z;
        double x = by * cz - bz * cy, y = bz * cx - bx * cz, z = bx * cy - by * cx;
        Vec3 flat = obj_unit_normal(x, y, z);

        int indices[3] = {face->a, face->b, face->c};
        for (int j = 0; j < 3; j++)
        {
            int index = indices[j];
            OBJVertex *vertex = &vertices[index];
            if (corners && face->smoothing_group)
                corners[next++] = (SmoothCorner){face->smoothing_group, vertex->pos_index, index, x, y, z};
            else if (vec3_dot(vertex->normal, vertex->normal) == 0)
                vertex->normal = flat;
        }
    }

    if (!corners)
        return true;

    qsort(corners, smooth_count, sizeof(*corners), compare_smooth_corners);
    for (size_t first = 0; first < smooth_count;)
    {
        size_t end = first;
        double x = 0, y = 0, z = 0;
        do
        {
            x += corners[end].x;
            y += corners[end].y;
            z += corners[end].z;
            end++;
        } while (end < smooth_count && corners[end].group == corners[first].group &&
                 corners[end].position == corners[first].position);

        Vec3 smooth = obj_unit_normal(x, y, z);
        for (size_t i = first; i < end; i++)
        {
            OBJVertex *vertex = &vertices[corners[i].vertex];
            if (vec3_dot(vertex->normal, vertex->normal) == 0)
                vertex->normal = vec3_dot(smooth, smooth) > 0 ? smooth :
                    obj_unit_normal(corners[i].x, corners[i].y, corners[i].z);
        }
        first = end;
    }
    free(corners);
    return true;
}

int obj_load(OBJMesh *mesh, const char *path)
{
    memset(mesh, 0, sizeof(*mesh));

    long file_size = 0;
    bool allocation_failed;
    char *file_data = obj_read_file(path, &file_size, &allocation_failed);
    if (!file_data)
        return 1;

    LOG_INFO("Parsing OBJ: %s (%ld bytes)", path, file_size);

    // Extract directory for resolving relative MTL/texture paths
    char obj_dir[256];
    obj_get_dir(path, obj_dir, sizeof(obj_dir));

    // Temporary arrays for raw OBJ data
    int v_cap = OBJ_INITIAL_CAP, v_count = 0;
    int vt_cap = OBJ_INITIAL_CAP, vt_count = 0;
    int vn_cap = OBJ_INITIAL_CAP, vn_count = 0;
    int f_cap = OBJ_INITIAL_CAP, f_count = 0;

    Vec3 *positions = (Vec3 *)malloc(v_cap * sizeof(Vec3));
    Vec3 *normals = (Vec3 *)malloc(vn_cap * sizeof(Vec3));
    float *texcoords = (float *)malloc(vt_cap * 2 * sizeof(float));

    // Unrolled output vertices (3 per triangle face)
    int out_cap = OBJ_INITIAL_CAP;
    OBJVertex *out_verts = (OBJVertex *)malloc(out_cap * sizeof(OBJVertex));
    OBJFace *out_faces = (OBJFace *)malloc(f_cap * sizeof(OBJFace));

    if (!positions || !normals || !texcoords || !out_verts || !out_faces)
    {
        LOG_ERROR("Failed to allocate OBJ parse buffers");
        goto fail;
    }

    int out_vert_count = 0;
    int current_material = -1; // Active material index
    unsigned long smoothing_group = 0;

    // First pass: load materials before parsing faces
    {
        char *scan = file_data;
        while (scan && *scan)
        {
            char *eol = strchr(scan, '\n');
            if (eol)
                *eol = '\0';

            while (*scan == ' ' || *scan == '\t')
                scan++;

            if (strncmp(scan, "mtllib ", 7) == 0)
            {
                char mtl_name[256];
                if (sscanf(scan + 7, "%255s", mtl_name) == 1 &&
                    obj_load_mtl(mesh, mtl_name, obj_dir) != 0)
                    goto fail;
            }

            if (eol)
            {
                *eol = '\n'; // Restore newline for second pass
                scan = eol + 1;
            }
            else
            {
                break;
            }
        }
    }
    if (obj_load_textures(mesh, obj_dir) != 0)
        goto fail;

    // Parse line by line
    char *line = file_data;
    while (line && *line)
    {
        // Find end of line
        char *eol = strchr(line, '\n');
        if (eol)
            *eol = '\0';

        // Skip leading whitespace
        while (*line == ' ' || *line == '\t')
            line++;

        if (line[0] == 'v' && (line[1] == ' ' || line[1] == '\t'))
        {
            // Vertex position
            Vec3 p = {0};
            sscanf(line + 2, "%f %f %f", &p.x, &p.y, &p.z);
            if (!isfinite(p.x) || !isfinite(p.y) || !isfinite(p.z))
            {
                LOG_ERROR("Non-finite OBJ vertex position: %s", path);
                goto fail;
            }
            if (v_count >= v_cap)
            {
                Vec3 *grown = obj_grow(positions, &v_cap, sizeof(*positions));
                if (!grown)
                    goto fail;
                positions = grown;
            }
            positions[v_count++] = p;
        }
        else if (strncmp(line, "vt ", 3) == 0 || strncmp(line, "vt\t", 3) == 0)
        {
            // Texture coordinate
            float u = 0, v = 0;
            sscanf(line + 3, "%f %f", &u, &v);
            if (vt_count >= vt_cap)
            {
                float *grown = obj_grow(texcoords, &vt_cap, 2 * sizeof(*texcoords));
                if (!grown)
                    goto fail;
                texcoords = grown;
            }
            texcoords[(size_t)vt_count * 2] = u;
            texcoords[(size_t)vt_count * 2 + 1] = v;
            vt_count++;
        }
        else if (strncmp(line, "vn ", 3) == 0 || strncmp(line, "vn\t", 3) == 0)
        {
            // Vertex normal
            Vec3 n = {0};
            if (sscanf(line + 3, "%f %f %f", &n.x, &n.y, &n.z) == 3)
                n = obj_unit_normal(n.x, n.y, n.z);
            else
                n = (Vec3){0};
            if (vn_count >= vn_cap)
            {
                Vec3 *grown = obj_grow(normals, &vn_cap, sizeof(*normals));
                if (!grown)
                    goto fail;
                normals = grown;
            }
            normals[vn_count++] = n;
        }
        else if (strncmp(line, "usemtl ", 7) == 0)
        {
            char mtl_name[OBJ_MTL_NAME_MAX];
            if (sscanf(line + 7, "%63s", mtl_name) == 1)
                current_material = obj_find_material(mesh, mtl_name);
        }
        else if (line[0] == 's' && (line[1] == ' ' || line[1] == '\t'))
        {
            char group[64];
            smoothing_group = 0;
            if (sscanf(line + 2, "%63s", group) == 1)
            {
                if (strcmp(group, "on") == 0)
                    smoothing_group = 1;
                else if (group[0] >= '0' && group[0] <= '9')
                {
                    char *end;
                    errno = 0;
                    unsigned long value = strtoul(group, &end, 10);
                    if (!errno && !*end)
                        smoothing_group = value;
                }
            }
        }
        else if (line[0] == 'f' && (line[1] == ' ' || line[1] == '\t'))
        {
            // Face: triangulate fan-style for polygons with >3 verts
            char *tokens[64];
            int token_count = 0;
            char *tok = line + 2;

            while (*tok && token_count < 64)
            {
                while (*tok == ' ' || *tok == '\t')
                    tok++;
                if (*tok == '\0' || *tok == '#')
                    break;
                tokens[token_count++] = tok;
                while (*tok && *tok != ' ' && *tok != '\t')
                    tok++;
                if (*tok)
                    *tok++ = '\0';
            }

            if (token_count < 3)
            {
                line = eol ? eol + 1 : NULL;
                continue;
            }

            // Determine face color and texture from current material
            uint32_t face_color = 0xFFCCCCCC;
            int face_tex_id = -1;
            RenderMaterial face_material = {.shininess = RENDER_DEFAULT_SHININESS};
            if (current_material >= 0 && current_material < mesh->material_count)
            {
                face_color = mesh->materials[current_material].color;
                face_tex_id = mesh->materials[current_material].texture_id;
                face_material = mesh->materials[current_material].lighting;
            }

            // Parse first vertex (pivot for fan triangulation)
            int vi0, ti0, ni0;
            obj_parse_face_index(tokens[0], v_count, vt_count, vn_count, &vi0, &ti0, &ni0);

            for (int i = 1; i < token_count - 1; i++)
            {
                int vi1, ti1, ni1;
                int vi2, ti2, ni2;
                obj_parse_face_index(tokens[i], v_count, vt_count, vn_count, &vi1, &ti1, &ni1);
                obj_parse_face_index(tokens[i + 1], v_count, vt_count, vn_count, &vi2, &ti2, &ni2);

                // Grow output arrays if needed
                if (out_cap - out_vert_count < 3)
                {
                    OBJVertex *grown = obj_grow(out_verts, &out_cap, sizeof(*out_verts));
                    if (!grown)
                        goto fail;
                    out_verts = grown;
                }
                if (f_count >= f_cap)
                {
                    OBJFace *grown = obj_grow(out_faces, &f_cap, sizeof(*out_faces));
                    if (!grown)
                        goto fail;
                    out_faces = grown;
                }

                // Unroll vertex 0
                int idx_base = out_vert_count;

                int indices[3] = {vi0, vi1, vi2};
                int tex_idx[3] = {ti0, ti1, ti2};
                int norm_idx[3] = {ni0, ni1, ni2};

                for (int k = 0; k < 3; k++)
                {
                    OBJVertex ov = {0};

                    if (norm_idx[k] >= 0 && norm_idx[k] < vn_count)
                        ov.normal = normals[norm_idx[k]];

                    if (tex_idx[k] >= 0 && tex_idx[k] < vt_count)
                    {
                        ov.u = texcoords[(size_t)tex_idx[k] * 2];
                        ov.v = texcoords[(size_t)tex_idx[k] * 2 + 1];
                    }

                    ov.pos_index = indices[k];

                    out_verts[out_vert_count++] = ov;
                }

                out_faces[f_count++] = (OBJFace){
                    .a = idx_base,
                    .b = idx_base + 1,
                    .c = idx_base + 2,
                    .color = face_color,
                    .texture_id = face_tex_id,
                    .smoothing_group = smoothing_group,
                    .material = face_material};
            }
        }

        line = eol ? eol + 1 : NULL;
    }

    // Resolve and validate position indices before exposing them to the cache.
    for (int i = 0; i < out_vert_count; i++)
    {
        int index = out_verts[i].pos_index;
        if (index < 0 || index >= v_count)
        {
            LOG_ERROR("Invalid OBJ position index in face %d: %s", i / 3 + 1, path);
            goto fail;
        }
        out_verts[i].position = positions[index];
    }

    if (!obj_generate_missing_normals(out_verts, out_faces, f_count))
    {
        LOG_ERROR("Failed to allocate OBJ smoothing data: %s", path);
        goto fail;
    }

    if (v_count > 0)
    {
        if ((size_t)v_count <= SIZE_MAX / sizeof(*mesh->cache))
            mesh->cache = calloc((size_t)v_count, sizeof(*mesh->cache));
        if (!mesh->cache)
        {
            LOG_ERROR("Failed to allocate OBJ transform cache");
            goto fail;
        }
    }

    // Shrinking is optional. Keep the original allocation if it fails.
    OBJVertex *shrunk_verts = out_vert_count > 0 ?
        realloc(out_verts, (size_t)out_vert_count * sizeof(*out_verts)) : NULL;
    OBJFace *shrunk_faces = f_count > 0 ?
        realloc(out_faces, (size_t)f_count * sizeof(*out_faces)) : NULL;

    mesh->vertices = shrunk_verts ? shrunk_verts : out_verts;
    mesh->faces = shrunk_faces ? shrunk_faces : out_faces;
    mesh->vertex_count = out_vert_count;
    mesh->face_count = f_count;
    mesh->position_count = v_count;

    // Compute AABB from all vertex positions
    mesh->bounds.min = (Vec3){FLT_MAX, FLT_MAX, FLT_MAX};
    mesh->bounds.max = (Vec3){-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (int i = 0; i < out_vert_count; i++)
    {
        Vec3 p = mesh->vertices[i].position;
        if (p.x < mesh->bounds.min.x)
            mesh->bounds.min.x = p.x;
        if (p.y < mesh->bounds.min.y)
            mesh->bounds.min.y = p.y;
        if (p.z < mesh->bounds.min.z)
            mesh->bounds.min.z = p.z;
        if (p.x > mesh->bounds.max.x)
            mesh->bounds.max.x = p.x;
        if (p.y > mesh->bounds.max.y)
            mesh->bounds.max.y = p.y;
        if (p.z > mesh->bounds.max.z)
            mesh->bounds.max.z = p.z;
    }

    LOG_INFO("OBJ AABB: min(%.2f, %.2f, %.2f) max(%.2f, %.2f, %.2f)",
             mesh->bounds.min.x, mesh->bounds.min.y, mesh->bounds.min.z,
             mesh->bounds.max.x, mesh->bounds.max.y, mesh->bounds.max.z);

    // Bounding sphere radius from AABB center to furthest vertex
    Vec3 center = vec3_mul(vec3_add(mesh->bounds.min, mesh->bounds.max), 0.5f);
    float max_dist_sq = 0.0f;
    for (int i = 0; i < out_vert_count; i++)
    {
        Vec3 d = vec3_sub(mesh->vertices[i].position, center);
        float dist_sq = vec3_dot(d, d);
        if (dist_sq > max_dist_sq)
            max_dist_sq = dist_sq;
    }
    mesh->radius = sqrtf(max_dist_sq);

    LOG_INFO("OBJ bounding radius: %.2f", mesh->radius);

    LOG_INFO("OBJ loaded: %d positions, %d texcoords, %d normals -> %d triangles (%d unrolled verts)",
             v_count, vt_count, vn_count, f_count, out_vert_count);

    free(positions);
    free(normals);
    free(texcoords);
    free(file_data);

    return 0;

fail:
    free(positions);
    free(normals);
    free(texcoords);
    free(out_verts);
    free(out_faces);
    free(file_data);
    obj_mesh_free(mesh);
    return 1;
}

void obj_mesh_free(OBJMesh *mesh)
{
    if (mesh->vertices)
    {
        free(mesh->vertices);
        mesh->vertices = NULL;
    }
    if (mesh->faces)
    {
        free(mesh->faces);
        mesh->faces = NULL;
    }
    if (mesh->cache)
    {
        free(mesh->cache);
        mesh->cache = NULL;
    }
    if (mesh->textures)
    {
        for (int i = 0; i < mesh->texture_count; i++)
            texture_free(&mesh->textures[i]);
        free(mesh->textures);
        mesh->textures = NULL;
    }
    mesh->vertex_count = 0;
    mesh->face_count = 0;
    mesh->position_count = 0;
    mesh->material_count = 0;
    mesh->texture_count = 0;
}
