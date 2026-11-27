#include "graphics/render.h"
#include "core/log.h"
#include "core/threads.h"
#include <stdlib.h>
#include <stdbool.h>
#include <float.h>
#include <limits.h>
#include <math.h>

static uint32_t *g_framebuffer = NULL;
static float *g_zbuffer = NULL;

int g_render_width = DEFAULT_RENDER_WIDTH;
int g_render_height = DEFAULT_RENDER_HEIGHT;

void render_set_framebuffer(uint32_t *buffer)
{
    g_framebuffer = buffer;
    if (buffer)
        LOG_INFO("Framebuffer initialized (%dx%d)", RENDER_WIDTH, RENDER_HEIGHT);
}

void render_set_zbuffer(float *buffer)
{
    g_zbuffer = buffer;
    if (buffer)
        LOG_INFO("Z-buffer initialized");
}

size_t render_resolution_pixels(int width, int height)
{
    if (width < 80 || height < 60)
        return 0;

    // Keep the SDL pitch and renderer pixel indices representable as int.
    if ((size_t)width > INT_MAX / sizeof(uint32_t) || height > INT_MAX / width ||
        (size_t)height > SIZE_MAX / (size_t)width / sizeof(uint32_t) ||
        (size_t)height > SIZE_MAX / (size_t)width / sizeof(float))
        return 0;

    return (size_t)width * height;
}

void render_set_resolution(int width, int height)
{
    if (render_resolution_pixels(width, height) == 0)
    {
        LOG_ERROR("Invalid render resolution: %dx%d", width, height);
        return;
    }
    g_render_width = width;
    g_render_height = height;
    LOG_INFO("Render resolution set to %dx%d", width, height);
}

static bool g_fog_enabled = false;
static float g_fog_start = 10.0f;
static float g_fog_end = 50.0f;
static uint32_t g_fog_color = 0xFF818181; // Grey

static uint32_t g_skybox_top = 0xFF0000AA;    // Deep blue
static uint32_t g_skybox_bottom = 0xFF808080; // Grey

typedef struct
{
    RenderLightType type;
    Vec3 position, direction, color;
    double range_squared;
    float inner_cosine, outer_cosine;
} PreparedLight;

static RenderShadingMode g_shading = RENDER_SHADING_FLAT;
static struct
{
    PreparedLight lights[RENDER_MAX_LIGHTS];
    size_t count;
    Vec3 ambient, camera;
    bool legacy;
} g_lighting = {.legacy = true};

static Vec3 light_color(uint32_t color, float intensity)
{
    return vec3_mul((Vec3){(float)((color >> 16) & 255), (float)((color >> 8) & 255),
                           (float)(color & 255)}, intensity / 255.0f);
}

void render_prepare_lighting(RenderShadingMode mode, const RenderLighting *lighting, Vec3 camera)
{
    g_shading = mode;
    if (mode == RENDER_SHADING_UNLIT)
        return;

    const RenderLight *sun = &lighting->lights[0];
    g_lighting.legacy = lighting->ambient_color == RENDER_DEFAULT_LIGHT_COLOR &&
                        lighting->ambient_intensity == RENDER_DEFAULT_AMBIENT &&
                        sun->enabled && sun->color == RENDER_DEFAULT_LIGHT_COLOR &&
                        sun->intensity == RENDER_DEFAULT_DIRECTIONAL_INTENSITY;
    g_lighting.camera = camera;
    g_lighting.ambient = light_color(lighting->ambient_color, lighting->ambient_intensity);
    g_lighting.count = 0;

    for (size_t i = 0; i < RENDER_MAX_LIGHTS; i++)
    {
        const RenderLight *source = &lighting->lights[i];
        if (!source->id || !source->enabled || source->intensity == 0.0f ||
            (source->color & 0xFFFFFFu) == 0)
            continue;
        if (i != 0)
            g_lighting.legacy = false;

        PreparedLight *light = &g_lighting.lights[g_lighting.count++];
        *light = (PreparedLight){
            .type = source->type, .position = source->position, .direction = source->direction,
            .color = light_color(source->color, source->intensity),
            .range_squared = (double)source->range * source->range,
        };
        if (source->type == RENDER_LIGHT_SPOT)
        {
            light->inner_cosine = cosf(source->inner_angle);
            light->outer_cosine = cosf(source->outer_angle);
        }
    }
}

bool render_uses_vertex_normals(void)
{
    return g_shading == RENDER_SHADING_GOURAUD || g_shading == RENDER_SHADING_PHONG;
}

typedef struct
{
    int x0, y0, x1, y1, x2, y2;
    float z0, z1, z2;
    float w0, w1, w2;
    float u0, v0, u1, v1, u2, v2;
    const Texture *tex;
    float light;
    uint32_t color;
    bool textured;
    RenderShadingMode shading;
    // Diffuse/specular for Gouraud, world position/normal for Phong, divided by clip W.
    Vec3 primary[3], secondary[3];
    RenderMaterial material;
} RenderCmd;

static RenderCmd *g_cmd_buffer = NULL;
static size_t g_cmd_count = 0;
static size_t g_cmd_capacity = 0;
static bool g_threaded = false;

#define MAX_BINNED_TILES 4096
#define MAX_TILE_REFERENCES 1048576

typedef struct {
    int first;
    int count;
} TileBin;

static TileBin g_tile_bins[MAX_BINNED_TILES];
static size_t g_tile_commands[MAX_TILE_REFERENCES];
static bool g_tiles_binned = false;
static int g_bin_columns = 0;

static void draw_command(const RenderCmd *cmd, int x, int y, int w, int h);

static void submit_command(const RenderCmd *cmd)
{
    if (g_cmd_count == g_cmd_capacity)
    {
        size_t max_capacity = SIZE_MAX / sizeof(*g_cmd_buffer);
        size_t capacity = g_cmd_capacity > max_capacity / 2 ?
            max_capacity : g_cmd_capacity * 2;
        if (capacity == 0)
            capacity = 1024;

        RenderCmd *grown = NULL;
        if (capacity > g_cmd_capacity && capacity <= max_capacity)
            grown = realloc(g_cmd_buffer, capacity * sizeof(*g_cmd_buffer));
        if (grown)
        {
            g_cmd_buffer = grown;
            g_cmd_capacity = capacity;
        }
        else
        {
            // Drain older commands before reusing the buffer or drawing directly.
            LOG_WARN("Failed to grow render command buffer, drawing with available storage");
            render_flush_commands();
            g_cmd_count = 0;
            if (g_cmd_capacity == 0)
            {
                draw_command(cmd, 0, 0, RENDER_WIDTH, RENDER_HEIGHT);
                return;
            }
        }
    }
    g_cmd_buffer[g_cmd_count++] = *cmd;
}

void render_set_fog(bool enabled, float start, float end, uint32_t color)
{
    g_fog_enabled = enabled;
    g_fog_start = start;
    g_fog_end = end;
    g_fog_color = color;
}

void render_get_fog(bool *enabled, float *start, float *end, uint32_t *color)
{
    if (enabled)
        *enabled = g_fog_enabled;
    if (start)
        *start = g_fog_start;
    if (end)
        *end = g_fog_end;
    if (color)
        *color = g_fog_color;
}

void render_set_skybox(uint32_t top, uint32_t bottom)
{
    g_skybox_top = top;
    g_skybox_bottom = bottom;
}

void render_get_skybox(uint32_t *top, uint32_t *bottom)
{
    if (top)
        *top = g_skybox_top;
    if (bottom)
        *bottom = g_skybox_bottom;
}

static uint32_t blend_colors(uint32_t c1, uint32_t c2, float t)
{
    if (t < 0)
        t = 0;
    if (t > 1)
        t = 1;

    uint8_t r1 = (c1 >> 16) & 0xFF;
    uint8_t g1 = (c1 >> 8) & 0xFF;
    uint8_t b1 = c1 & 0xFF;

    uint8_t r2 = (c2 >> 16) & 0xFF;
    uint8_t g2 = (c2 >> 8) & 0xFF;
    uint8_t b2 = c2 & 0xFF;

    uint8_t r = (uint8_t)(r1 + (r2 - r1) * t);
    uint8_t g = (uint8_t)(g1 + (g2 - g1) * t);
    uint8_t b = (uint8_t)(b1 + (b2 - b1) * t);

    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

void render_clear_gradient(void)
{
    for (int y = 0; y < RENDER_HEIGHT; y++)
    {
        float t = (float)y / (float)RENDER_HEIGHT;
        uint32_t color = blend_colors(g_skybox_top, g_skybox_bottom, t);
        for (int x = 0; x < RENDER_WIDTH; x++)
        {
            g_framebuffer[y * RENDER_WIDTH + x] = color;
        }
    }
}

void render_clear_zbuffer(void)
{
    if (g_zbuffer)
    {
        for (int i = 0; i < RENDER_WIDTH * RENDER_HEIGHT; i++)
        {
            g_zbuffer[i] = FLT_MAX;
        }
    }
}

void render_set_pixel(int x, int y, uint32_t color)
{
    if (x >= 0 && x < RENDER_WIDTH && y >= 0 && y < RENDER_HEIGHT)
    {
        g_framebuffer[y * RENDER_WIDTH + x] = color;
    }
}

// Skip offscreen steps on the major axis while keeping Bresenham's error phase.
void render_draw_line(int x0, int y0, int x1, int y1, uint32_t color)
{
    int64_t dx = llabs((int64_t)x1 - x0);
    int64_t dy = llabs((int64_t)y1 - y0);
    if (dx == 0 && dy == 0)
    {
        render_set_pixel(x0, y0, color);
        return;
    }
    if ((x0 < 0 && x1 < 0) || (y0 < 0 && y1 < 0) ||
        (x0 >= RENDER_WIDTH && x1 >= RENDER_WIDTH) ||
        (y0 >= RENDER_HEIGHT && y1 >= RENDER_HEIGHT))
        return;

    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    bool x_major = dx >= dy;
    int64_t major = x_major ? dx : dy;
    int64_t minor = x_major ? dy : dx;
    int64_t start = x_major ? x0 : y0;
    int direction = x_major ? sx : sy;
    int limit = (x_major ? RENDER_WIDTH : RENDER_HEIGHT) - 1;
    int64_t first = direction > 0 ? -start : start - limit;
    int64_t last = direction > 0 ? limit - start : start;
    if (first < 0)
        first = 0;
    if (last > major)
        last = major;
    if (first > last)
        return;

    int64_t bias = (major - 1) / 2;
    uint64_t phase = (uint64_t)first * (uint64_t)minor + (uint64_t)bias;
    int64_t minor_steps = (int64_t)(phase / (uint64_t)major);
    int64_t residual = bias - (int64_t)(phase % (uint64_t)major);
    int64_t err = dx - dy + (x_major ? residual : -residual);
    int64_t x = x0 + sx * (x_major ? first : minor_steps);
    int64_t y = y0 + sy * (x_major ? minor_steps : first);

    for (int64_t step = first; step <= last; step++)
    {
        render_set_pixel((int)x, (int)y, color);
        int64_t e2 = 2 * err;
        if (e2 > -dy)
        {
            err -= dy;
            x += sx;
        }
        if (e2 < dx)
        {
            err += dx;
            y += sy;
        }
    }
}

void render_draw_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color)
{
    render_draw_line(x0, y0, x1, y1, color);
    render_draw_line(x1, y1, x2, y2, color);
    render_draw_line(x2, y2, x0, y0, color);
}

static void swap_int(int *a, int *b)
{
    int tmp = *a;
    *a = *b;
    *b = tmp;
}

static void draw_scanline(int y, int x_start, int x_end, uint32_t color)
{
    if (x_start > x_end)
    {
        swap_int(&x_start, &x_end);
    }
    for (int x = x_start; x <= x_end; x++)
    {
        render_set_pixel(x, y, color);
    }
}

static void fill_flat_bottom(int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color)
{
    float inv_slope1 = (float)(x1 - x0) / (float)(y1 - y0);
    float inv_slope2 = (float)(x2 - x0) / (float)(y2 - y0);

    float cur_x1 = (float)x0;
    float cur_x2 = (float)x0;

    for (int y = y0; y <= y1; y++)
    {
        draw_scanline(y, (int)cur_x1, (int)cur_x2, color);
        cur_x1 += inv_slope1;
        cur_x2 += inv_slope2;
    }
}

// Flat-top triangle: v0 and v1 at top (same y), v2 at bottom
static void fill_flat_top(int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color)
{
    float inv_slope1 = (float)(x2 - x0) / (float)(y2 - y0);
    float inv_slope2 = (float)(x2 - x1) / (float)(y2 - y1);

    float cur_x1 = (float)x2;
    float cur_x2 = (float)x2;

    for (int y = y2; y >= y0; y--)
    {
        draw_scanline(y, (int)cur_x1, (int)cur_x2, color);
        cur_x1 -= inv_slope1;
        cur_x2 -= inv_slope2;
    }
}

void render_fill_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color)
{
    // Sort vertices by y-coordinate (y0 <= y1 <= y2)
    if (y0 > y1)
    {
        swap_int(&x0, &x1);
        swap_int(&y0, &y1);
    }
    if (y1 > y2)
    {
        swap_int(&x1, &x2);
        swap_int(&y1, &y2);
    }
    if (y0 > y1)
    {
        swap_int(&x0, &x1);
        swap_int(&y0, &y1);
    }

    // Check for trivial cases
    if (y1 == y2)
    {
        fill_flat_bottom(x0, y0, x1, y1, x2, y2, color);
    }
    else if (y0 == y1)
    {
        fill_flat_top(x0, y0, x1, y1, x2, y2, color);
    }
    else
    {
        // Split into flat-bottom and flat-top triangles
        int x3 = x0 + (int)(((float)(y1 - y0) / (float)(y2 - y0)) * (float)(x2 - x0));
        int y3 = y1;

        fill_flat_bottom(x0, y0, x1, y1, x3, y3, color);
        fill_flat_top(x1, y1, x3, y3, x2, y2, color);
    }
}

static int min3(int a, int b, int c)
{
    int m = a;
    if (b < m)
        m = b;
    if (c < m)
        m = c;
    return m;
}

static int max3(int a, int b, int c)
{
    int m = a;
    if (b > m)
        m = b;
    if (c > m)
        m = c;
    return m;
}

static float edge_func(int ax, int ay, int bx, int by, int px, int py)
{
    return (float)((px - ax) * (by - ay) - (py - ay) * (bx - ax));
}

static uint32_t apply_fog(uint32_t color, float w)
{
    if (!g_fog_enabled)
        return color;

    float factor = (w - g_fog_start) / (g_fog_end - g_fog_start);
    return blend_colors(color, g_fog_color, factor);
}

void render_fill_triangle_z(
    int x0, int y0, float z0, float w0,
    int x1, int y1, float z1, float w1,
    int x2, int y2, float z2, float w2,
    uint32_t color)
{
    if (g_threaded && threadpool_is_active())
    {
        submit_command(&(RenderCmd){
            .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2,
            .z0 = z0, .z1 = z1, .z2 = z2, .w0 = w0, .w1 = w1, .w2 = w2,
            .color = color});
        return;
    }

    // Bounding box
    int min_x = min3(x0, x1, x2);
    int max_x = max3(x0, x1, x2);
    int min_y = min3(y0, y1, y2);
    int max_y = max3(y0, y1, y2);

    // Clip to screen
    if (min_x < 0)
        min_x = 0;
    if (min_y < 0)
        min_y = 0;
    if (max_x >= RENDER_WIDTH)
        max_x = RENDER_WIDTH - 1;
    if (max_y >= RENDER_HEIGHT)
        max_y = RENDER_HEIGHT - 1;

    float area = edge_func(x0, y0, x1, y1, x2, y2);
    if (area == 0)
        return;

    float inv_w0 = 1.0f / w0;
    float inv_w1 = 1.0f / w1;
    float inv_w2 = 1.0f / w2;

    for (int y = min_y; y <= max_y; y++)
    {
        for (int x = min_x; x <= max_x; x++)
        {
            float bary0 = edge_func(x1, y1, x2, y2, x, y);
            float bary1 = edge_func(x2, y2, x0, y0, x, y);
            float bary2 = edge_func(x0, y0, x1, y1, x, y);

            if ((bary0 >= 0 && bary1 >= 0 && bary2 >= 0) ||
                (bary0 <= 0 && bary1 <= 0 && bary2 <= 0))
            {
                bary0 /= area;
                bary1 /= area;
                bary2 /= area;

                // Early Z-rejection
                float z = bary0 * z0 + bary1 * z1 + bary2 * z2;
                int idx = y * RENDER_WIDTH + x;
                if (z >= g_zbuffer[idx])
                    continue;

                // Fog calculation
                float interp_inv_w = bary0 * inv_w0 + bary1 * inv_w1 + bary2 * inv_w2;
                float w = 1.0f / interp_inv_w;
                uint32_t final_color = apply_fog(color, w);

                g_zbuffer[idx] = z;
                g_framebuffer[idx] = final_color;
            }
        }
    }
}

#ifdef USE_SIMD
#include <immintrin.h>

static __m128 edge_lanes(int ax, int ay, int bx, int by, int x, int y)
{
    // Compute each edge in integer arithmetic before converting to float,
    // so coverage does not depend on the start of the clipped span.
    return _mm_set_ps(edge_func(ax, ay, bx, by, x + 3, y),
                      edge_func(ax, ay, bx, by, x + 2, y),
                      edge_func(ax, ay, bx, by, x + 1, y),
                      edge_func(ax, ay, bx, by, x, y));
}
#endif

// SIMD Flag (run-time toggle)
static bool g_simd_enabled = false;

void render_set_simd(bool enabled)
{
    g_simd_enabled = enabled;
    LOG_INFO("SIMD Rasterizer: %s", enabled ? "ON" : "OFF");
}

bool render_get_simd(void)
{
#ifdef USE_SIMD
    return g_simd_enabled;
#else
    return false;
#endif
}

static uint32_t shade_texel(const RenderCmd *cmd, float u, float v, float w)
{
    uint32_t color = texture_sample(cmd->tex, u, v);
    uint8_t r = (uint8_t)(((color >> 16) & 0xFF) * cmd->light);
    uint8_t g = (uint8_t)(((color >> 8) & 0xFF) * cmd->light);
    uint8_t b = (uint8_t)((color & 0xFF) * cmd->light);
    return apply_fog(0xFF000000 | (r << 16) | (g << 8) | b, w);
}

static bool material_is_glossy(RenderMaterial material)
{
    return material.specular.x > 0.0f || material.specular.y > 0.0f || material.specular.z > 0.0f;
}

static void evaluate_lighting(Vec3 position, Vec3 normal, RenderMaterial material,
                              Vec3 *diffuse, Vec3 *specular)
{
    *diffuse = g_lighting.ambient;
    *specular = (Vec3){0};

    bool glossy = material_is_glossy(material);
    Vec3 view = {0};
    if (glossy)
    {
        view = vec3_normalize(vec3_sub(g_lighting.camera, position));
        glossy = vec3_dot(normal, view) > 0.0f;
    }

    for (size_t i = 0; i < g_lighting.count; i++)
    {
        const PreparedLight *light = &g_lighting.lights[i];
        Vec3 to_light = vec3_mul(light->direction, -1.0f);
        float attenuation = 1.0f;
        if (light->type != RENDER_LIGHT_DIRECTIONAL)
        {
            double x = (double)light->position.x - position.x;
            double y = (double)light->position.y - position.y;
            double z = (double)light->position.z - position.z;
            double distance_squared = x * x + y * y + z * z;
            if (!(distance_squared > 0.0 && distance_squared < light->range_squared))
                continue;

            double inverse_distance = 1.0 / sqrt(distance_squared);
            to_light = (Vec3){(float)(x * inverse_distance), (float)(y * inverse_distance),
                              (float)(z * inverse_distance)};
            attenuation = (float)(1.0 - distance_squared / light->range_squared);
            attenuation *= attenuation;

            if (light->type == RENDER_LIGHT_SPOT)
            {
                float cosine = -vec3_dot(to_light, light->direction);
                if (cosine <= light->outer_cosine)
                    continue;
                if (cosine < light->inner_cosine)
                {
                    float t = (cosine - light->outer_cosine) /
                              (light->inner_cosine - light->outer_cosine);
                    attenuation *= t * t * (3.0f - 2.0f * t);
                }
            }
        }

        float lambert = vec3_dot(normal, to_light);
        if (!(lambert > 0.0f))
            continue;

        *diffuse = vec3_add(*diffuse, vec3_mul(light->color, attenuation * fminf(lambert, 1.0f)));
        if (glossy)
        {
            Vec3 halfway = vec3_normalize(vec3_add(view, to_light));
            float alignment = fminf(1.0f, vec3_dot(normal, halfway));
            if (alignment > 0.0f)
            {
                float strength = attenuation * powf(alignment, material.shininess);
                Vec3 tinted = {light->color.x * material.specular.x,
                               light->color.y * material.specular.y,
                               light->color.z * material.specular.z};
                *specular = vec3_add(*specular, vec3_mul(tinted, strength));
            }
        }
    }
}

static Vec3 interpolate_attribute(const Vec3 attribute[3], Vec3 barycentric, float w)
{
    Vec3 value = vec3_add(vec3_add(vec3_mul(attribute[0], barycentric.x),
                                  vec3_mul(attribute[1], barycentric.y)),
                         vec3_mul(attribute[2], barycentric.z));
    return vec3_mul(value, w);
}

static uint32_t apply_lighting(uint32_t base, Vec3 diffuse, Vec3 specular)
{
    uint32_t r = (uint32_t)fminf(255.0f, ((base >> 16) & 255) * diffuse.x + 255.0f * specular.x);
    uint32_t g = (uint32_t)fminf(255.0f, ((base >> 8) & 255) * diffuse.y + 255.0f * specular.y);
    uint32_t b = (uint32_t)fminf(255.0f, (base & 255) * diffuse.z + 255.0f * specular.z);
    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static uint32_t shade_fragment(const RenderCmd *cmd, float u, float v, float w, Vec3 barycentric)
{
    if (!cmd->shading)
        return shade_texel(cmd, u, v, w);

    uint32_t base = cmd->tex ? texture_sample(cmd->tex, u, v) : cmd->color;
    Vec3 diffuse;
    Vec3 specular = {0};
    if (cmd->shading == RENDER_SHADING_FLAT)
    {
        diffuse = cmd->primary[0];
        specular = cmd->secondary[0];
    }
    else if (cmd->shading == RENDER_SHADING_GOURAUD)
    {
        diffuse = interpolate_attribute(cmd->primary, barycentric, w);
        specular = interpolate_attribute(cmd->secondary, barycentric, w);
    }
    else
    {
        Vec3 position = interpolate_attribute(cmd->primary, barycentric, w);
        Vec3 normal = interpolate_attribute(cmd->secondary, barycentric, w);
        evaluate_lighting(position, vec3_normalize(normal), cmd->material, &diffuse, &specular);
    }
    return apply_fog(apply_lighting(base, diffuse, specular), w);
}

static void draw_textured(const RenderCmd *cmd,
                          int tx, int ty, int tw, int th)
{
    int min_x = min3(cmd->x0, cmd->x1, cmd->x2);
    int max_x = max3(cmd->x0, cmd->x1, cmd->x2);
    int min_y = min3(cmd->y0, cmd->y1, cmd->y2);
    int max_y = max3(cmd->y0, cmd->y1, cmd->y2);

    if (min_x < tx)
        min_x = tx;
    if (min_y < ty)
        min_y = ty;
    if (max_x > tx + tw - 1)
        max_x = tx + tw - 1;
    if (max_y > ty + th - 1)
        max_y = ty + th - 1;

    if (min_x > max_x || min_y > max_y)
        return;

    float area = edge_func(cmd->x0, cmd->y0, cmd->x1, cmd->y1, cmd->x2, cmd->y2);
    if (area == 0)
        return;

    float inv_w0 = 1.0f / cmd->w0;
    float inv_w1 = 1.0f / cmd->w1;
    float inv_w2 = 1.0f / cmd->w2;

    float u0_over_w = cmd->u0 * inv_w0;
    float v0_over_w = cmd->v0 * inv_w0;
    float u1_over_w = cmd->u1 * inv_w1;
    float v1_over_w = cmd->v1 * inv_w1;
    float u2_over_w = cmd->u2 * inv_w2;
    float v2_over_w = cmd->v2 * inv_w2;

#ifdef USE_SIMD
    __m128 v_area = _mm_set1_ps(area);

    __m128 v_z0 = _mm_set1_ps(cmd->z0);
    __m128 v_z1 = _mm_set1_ps(cmd->z1);
    __m128 v_z2 = _mm_set1_ps(cmd->z2);

    __m128 v_u0w = _mm_set1_ps(u0_over_w);
    __m128 v_u1w = _mm_set1_ps(u1_over_w);
    __m128 v_u2w = _mm_set1_ps(u2_over_w);

    __m128 v_v0w = _mm_set1_ps(v0_over_w);
    __m128 v_v1w = _mm_set1_ps(v1_over_w);
    __m128 v_v2w = _mm_set1_ps(v2_over_w);

    __m128 v_inv_w0 = _mm_set1_ps(inv_w0);
    __m128 v_inv_w1 = _mm_set1_ps(inv_w1);
    __m128 v_inv_w2 = _mm_set1_ps(inv_w2);

    __m128 v_zeros = _mm_setzero_ps();
#endif

    for (int y = min_y; y <= max_y; y++)
    {
        int x = min_x;
#ifdef USE_SIMD
        if (g_simd_enabled && !cmd->shading)
        {
            // Full vectors stay inside the clipped span. The scalar loop handles its tail.
            for (; x <= max_x - 3; x += 4)
            {
                __m128 v_bary0 = edge_lanes(cmd->x1, cmd->y1, cmd->x2, cmd->y2, x, y);
                __m128 v_bary1 = edge_lanes(cmd->x2, cmd->y2, cmd->x0, cmd->y0, x, y);
                __m128 v_bary2 = edge_lanes(cmd->x0, cmd->y0, cmd->x1, cmd->y1, x, y);

                __m128 mask0 = _mm_cmpge_ps(v_bary0, v_zeros);
                __m128 mask1 = _mm_cmpge_ps(v_bary1, v_zeros);
                __m128 mask2 = _mm_cmpge_ps(v_bary2, v_zeros);

                __m128 mask_pos = _mm_and_ps(_mm_and_ps(mask0, mask1), mask2);

                __m128 mask0_neg = _mm_cmple_ps(v_bary0, v_zeros);
                __m128 mask1_neg = _mm_cmple_ps(v_bary1, v_zeros);
                __m128 mask2_neg = _mm_cmple_ps(v_bary2, v_zeros);
                __m128 mask_neg = _mm_and_ps(_mm_and_ps(mask0_neg, mask1_neg), mask2_neg);

                __m128 mask = _mm_or_ps(mask_pos, mask_neg);

                int mask_bits = _mm_movemask_ps(mask);
                if (mask_bits == 0)
                    continue;

                v_bary0 = _mm_div_ps(v_bary0, v_area);
                v_bary1 = _mm_div_ps(v_bary1, v_area);
                v_bary2 = _mm_div_ps(v_bary2, v_area);

                // Z = b0*z0 + b1*z1 + b2*z2
                __m128 v_z = _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(v_bary0, v_z0), _mm_mul_ps(v_bary1, v_z1)),
                    _mm_mul_ps(v_bary2, v_z2));

                int idx = y * RENDER_WIDTH + x;
                __m128 v_zbuf = _mm_loadu_ps(&g_zbuffer[idx]);
                __m128 z_mask = _mm_cmplt_ps(v_z, v_zbuf);

                mask = _mm_and_ps(mask, z_mask);
                mask_bits = _mm_movemask_ps(mask);
                if (mask_bits == 0)
                    continue;

                __m128 v_interp_inv_w = _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(v_bary0, v_inv_w0), _mm_mul_ps(v_bary1, v_inv_w1)),
                    _mm_mul_ps(v_bary2, v_inv_w2));

                __m128 v_interp_u = _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(v_bary0, v_u0w), _mm_mul_ps(v_bary1, v_u1w)),
                    _mm_mul_ps(v_bary2, v_u2w));

                __m128 v_interp_v = _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(v_bary0, v_v0w), _mm_mul_ps(v_bary1, v_v1w)),
                    _mm_mul_ps(v_bary2, v_v2w));

                __m128 v_u = _mm_div_ps(v_interp_u, v_interp_inv_w);
                __m128 v_v = _mm_div_ps(v_interp_v, v_interp_inv_w);
                __m128 v_w = _mm_div_ps(_mm_set1_ps(1.0f), v_interp_inv_w);

                float zs[4], us[4], vs[4], ws[4];
                _mm_storeu_ps(zs, v_z);
                _mm_storeu_ps(us, v_u);
                _mm_storeu_ps(vs, v_v);
                _mm_storeu_ps(ws, v_w);

                for (int i = 0; i < 4; i++)
                {
                    if ((mask_bits >> i) & 1)
                    {
                        g_zbuffer[idx + i] = zs[i];
                        g_framebuffer[idx + i] = shade_texel(cmd, us[i], vs[i], ws[i]);
                    }
                }
            }
        }
#endif
        for (; x <= max_x; x++)
        {
            float bary0 = edge_func(cmd->x1, cmd->y1, cmd->x2, cmd->y2, x, y);
            float bary1 = edge_func(cmd->x2, cmd->y2, cmd->x0, cmd->y0, x, y);
            float bary2 = edge_func(cmd->x0, cmd->y0, cmd->x1, cmd->y1, x, y);

            if ((bary0 >= 0 && bary1 >= 0 && bary2 >= 0) ||
                (bary0 <= 0 && bary1 <= 0 && bary2 <= 0))
            {
                bary0 /= area;
                bary1 /= area;
                bary2 /= area;

                float z = bary0 * cmd->z0 + bary1 * cmd->z1 + bary2 * cmd->z2;
                int idx = y * RENDER_WIDTH + x;
                if (z >= g_zbuffer[idx])
                    continue;

                float interp_inv_w = bary0 * inv_w0 + bary1 * inv_w1 + bary2 * inv_w2;
                float interp_u_over_w = bary0 * u0_over_w + bary1 * u1_over_w + bary2 * u2_over_w;
                float interp_v_over_w = bary0 * v0_over_w + bary1 * v1_over_w + bary2 * v2_over_w;
                float u = interp_u_over_w / interp_inv_w;
                float v = interp_v_over_w / interp_inv_w;

                float w = 1.0f / interp_inv_w;
                g_zbuffer[idx] = z;
                g_framebuffer[idx] = shade_fragment(cmd, u, v, w, (Vec3){bary0, bary1, bary2});
            }
        }
    }
}

void render_fill_triangle_textured(
    int x0, int y0, float z0, float u0, float v0, float w0_clip,
    int x1, int y1, float z1, float u1, float v1, float w1_clip,
    int x2, int y2, float z2, float u2, float v2, float w2_clip,
    const Texture *tex, float light_intensity)
{
    RenderCmd cmd = {
        .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2,
        .z0 = z0, .z1 = z1, .z2 = z2, .w0 = w0_clip, .w1 = w1_clip, .w2 = w2_clip,
        .u0 = u0, .v0 = v0, .u1 = u1, .v1 = v1, .u2 = u2, .v2 = v2,
        .tex = tex, .light = light_intensity, .textured = true};
    if (g_threaded && threadpool_is_active())
        submit_command(&cmd);
    else
        draw_textured(&cmd, 0, 0, RENDER_WIDTH, RENDER_HEIGHT);
}

int render_submit_polygon(ClipPolygon *poly, uint32_t color, const Texture *texture,
                          Vec3 face_normal, Vec3 light_direction, float legacy_ambient,
                          RenderMaterial material, int *clip_trivial)
{
    ClipResult result = clip_classify(poly);
    if (result == CLIP_REJECT)
        return 0;

    bool vertex_normals = render_uses_vertex_normals();
    bool lit_flat = g_shading == RENDER_SHADING_FLAT &&
                    (!g_lighting.legacy || material_is_glossy(material));
    float intensity = 1.0f;
    Vec3 diffuse = {0}, specular = {0};

    if (g_shading == RENDER_SHADING_GOURAUD)
    {
        poly->interpolate_lighting = true;
        for (int i = 0; i < 3; i++)
        {
            ClipVertex *v = &poly->vertices[i];
            evaluate_lighting(v->world, v->normal, material, &v->diffuse, &v->specular);
        }
    }
    else if (g_shading == RENDER_SHADING_PHONG)
    {
        poly->interpolate_normals = true;
    }
    else
    {
        if (g_shading == RENDER_SHADING_FLAT && g_lighting.legacy)
        {
            float lambert = fmaxf(0.0f, vec3_dot(face_normal, light_direction));
            intensity = legacy_ambient + lambert * (1.0f - legacy_ambient);
        }

        if (lit_flat)
        {
            Vec3 center = vec3_add(vec3_add(vec3_mul(poly->vertices[0].world, 1.0f / 3.0f),
                                            vec3_mul(poly->vertices[1].world, 1.0f / 3.0f)),
                                   vec3_mul(poly->vertices[2].world, 1.0f / 3.0f));
            evaluate_lighting(center, face_normal, material, &diffuse, &specular);
            if (g_lighting.legacy)
            {
                float legacy_diffuse = fminf(1.0f, intensity);
                diffuse = (Vec3){legacy_diffuse, legacy_diffuse, legacy_diffuse};
            }
        }

        if (!texture)
        {
            color = lit_flat ? apply_lighting(color, diffuse, specular) :
                               render_shade_color(color, intensity);
            for (int i = 0; i < 3; i++)
                poly->vertices[i].color = color;
        }
    }

    if (result == CLIP_NEEDED && clip_polygon_against_frustum(poly) < 3)
        return 0;
    if (result == CLIP_ACCEPT && clip_trivial)
        (*clip_trivial)++;

    const ClipVertex *a = &poly->vertices[0];
    ProjectedVertex pa = render_project_vertex(a->position);
    for (int i = 1; i < poly->count - 1; i++)
    {
        const ClipVertex *b = &poly->vertices[i];
        const ClipVertex *c = &poly->vertices[i + 1];
        ProjectedVertex pb = render_project_vertex(b->position);
        ProjectedVertex pc = render_project_vertex(c->position);
        if (vertex_normals || (lit_flat && texture))
        {
            RenderCmd cmd = {
                .x0 = (int)pa.screen.x, .y0 = (int)pa.screen.y,
                .x1 = (int)pb.screen.x, .y1 = (int)pb.screen.y,
                .x2 = (int)pc.screen.x, .y2 = (int)pc.screen.y,
                .z0 = pa.z, .z1 = pb.z, .z2 = pc.z,
                .w0 = a->position.w, .w1 = b->position.w, .w2 = c->position.w,
                .u0 = a->u, .v0 = a->v, .u1 = b->u, .v1 = b->v, .u2 = c->u, .v2 = c->v,
                .tex = texture, .color = color, .shading = g_shading, .material = material,
            };
            const ClipVertex *vertices[3] = {a, b, c};
            for (int k = 0; vertex_normals && k < 3; k++)
            {
                const ClipVertex *v = vertices[k];
                float inv_w = 1.0f / v->position.w;
                if (g_shading == RENDER_SHADING_GOURAUD)
                {
                    cmd.primary[k] = vec3_mul(v->diffuse, inv_w);
                    cmd.secondary[k] = vec3_mul(v->specular, inv_w);
                }
                else
                {
                    cmd.primary[k] = vec3_mul(v->world, inv_w);
                    cmd.secondary[k] = vec3_mul(v->normal, inv_w);
                }
            }
            if (lit_flat)
            {
                cmd.primary[0] = diffuse;
                cmd.secondary[0] = specular;
            }
            if (g_threaded && threadpool_is_active())
                submit_command(&cmd);
            else
                draw_textured(&cmd, 0, 0, RENDER_WIDTH, RENDER_HEIGHT);
        }
        else if (texture)
        {
            render_fill_triangle_textured(
                (int)pa.screen.x, (int)pa.screen.y, pa.z, a->u, a->v, a->position.w,
                (int)pb.screen.x, (int)pb.screen.y, pb.z, b->u, b->v, b->position.w,
                (int)pc.screen.x, (int)pc.screen.y, pc.z, c->u, c->v, c->position.w,
                texture, intensity);
        }
        else
        {
            render_fill_triangle_z(
                (int)pa.screen.x, (int)pa.screen.y, pa.z, a->position.w,
                (int)pb.screen.x, (int)pb.screen.y, pb.z, b->position.w,
                (int)pc.screen.x, (int)pc.screen.y, pc.z, c->position.w,
                a->color);
        }
    }
    return poly->count - 2;
}

ProjectedVertex render_project_vertex(Vec4 v)
{
    ProjectedVertex pv;
    float x = v.x / v.w;
    float y = v.y / v.w;
    float z = v.z / v.w;

    pv.screen.x = (x + 1.0f) * 0.5f * RENDER_WIDTH;
    pv.screen.y = (1.0f - y) * 0.5f * RENDER_HEIGHT;
    pv.z = z;
    return pv;
}

uint32_t render_shade_color(uint32_t base_color, float intensity)
{
    if (intensity < 0.1f)
        intensity = 0.1f;
    if (intensity > 1.0f)
        intensity = 1.0f;

    uint8_t r = (uint8_t)(((base_color >> 16) & 0xFF) * intensity);
    uint8_t g = (uint8_t)(((base_color >> 8) & 0xFF) * intensity);
    uint8_t b = (uint8_t)((base_color & 0xFF) * intensity);

    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static bool clip_line_near(Vec4 *a, Vec4 *b)
{
#define NEAR_W 0.1f
    bool a_in = (a->w >= NEAR_W);
    bool b_in = (b->w >= NEAR_W);

    if (a_in && b_in)
        return true;
    if (!a_in && !b_in)
        return false;

    // Interpolate: find t where w = NEAR_W along the edge
    float t = (NEAR_W - a->w) / (b->w - a->w);
    Vec4 clipped = {
        a->x + t * (b->x - a->x),
        a->y + t * (b->y - a->y),
        a->z + t * (b->z - a->z),
        a->w + t * (b->w - a->w),
    };

    if (!a_in)
        *a = clipped;
    else
        *b = clipped;
    return true;
#undef NEAR_W
}

static int screen_coordinate(float value)
{
    if (value >= (float)INT_MAX)
        return INT_MAX;
    if (value <= (float)INT_MIN)
        return INT_MIN;
    return (int)value;
}

static void draw_projected_line(Vec4 a, Vec4 b, uint32_t color)
{
    if (!clip_line_near(&a, &b))
        return;

    float inv_wa = 1.0f / a.w;
    float inv_wb = 1.0f / b.w;
    float x0 = (a.x * inv_wa + 1.0f) * 0.5f * RENDER_WIDTH;
    float y0 = (1.0f - a.y * inv_wa) * 0.5f * RENDER_HEIGHT;
    float x1 = (b.x * inv_wb + 1.0f) * 0.5f * RENDER_WIDTH;
    float y1 = (1.0f - b.y * inv_wb) * 0.5f * RENDER_HEIGHT;
    if (isfinite(x0) && isfinite(y0) && isfinite(x1) && isfinite(y1))
        render_draw_line(screen_coordinate(x0), screen_coordinate(y0),
                         screen_coordinate(x1), screen_coordinate(y1), color);
}

void render_draw_aabb(AABB box, Mat4 vp, uint32_t color)
{
    Vec3 corners[8] = {
        {box.min.x, box.min.y, box.min.z},
        {box.max.x, box.min.y, box.min.z},
        {box.max.x, box.max.y, box.min.z},
        {box.min.x, box.max.y, box.min.z},
        {box.min.x, box.min.y, box.max.z},
        {box.max.x, box.min.y, box.max.z},
        {box.max.x, box.max.y, box.max.z},
        {box.min.x, box.max.y, box.max.z},
    };

    Vec4 clip_verts[8];
    for (int i = 0; i < 8; i++)
        clip_verts[i] = mat4_mul_vec4(vp, vec4_from_vec3(corners[i], 1.0f));

    int edges[12][2] = {
        {0, 1},
        {1, 2},
        {2, 3},
        {3, 0},
        {4, 5},
        {5, 6},
        {6, 7},
        {7, 4},
        {0, 4},
        {1, 5},
        {2, 6},
        {3, 7},
    };

    for (int i = 0; i < 12; i++)
    {
        draw_projected_line(clip_verts[edges[i][0]], clip_verts[edges[i][1]], color);
    }
}

void render_draw_3d_line(Vec3 start, Vec3 end, Mat4 vp, uint32_t color)
{
    Vec4 a = mat4_mul_vec4(vp, vec4_from_vec3(start, 1.0f));
    Vec4 b = mat4_mul_vec4(vp, vec4_from_vec3(end, 1.0f));

    draw_projected_line(a, b, color);
}

static void tile_fill_z(const RenderCmd *cmd,
                        int tx, int ty, int tw, int th)
{
    int min_x = min3(cmd->x0, cmd->x1, cmd->x2);
    int max_x = max3(cmd->x0, cmd->x1, cmd->x2);
    int min_y = min3(cmd->y0, cmd->y1, cmd->y2);
    int max_y = max3(cmd->y0, cmd->y1, cmd->y2);

    if (min_x < tx)
        min_x = tx;
    if (min_y < ty)
        min_y = ty;
    if (max_x > tx + tw - 1)
        max_x = tx + tw - 1;
    if (max_y > ty + th - 1)
        max_y = ty + th - 1;

    if (min_x > max_x || min_y > max_y)
        return;

    float area = edge_func(cmd->x0, cmd->y0, cmd->x1, cmd->y1, cmd->x2, cmd->y2);
    if (area == 0)
        return;

    float inv_w0 = 1.0f / cmd->w0;
    float inv_w1 = 1.0f / cmd->w1;
    float inv_w2 = 1.0f / cmd->w2;

    for (int y = min_y; y <= max_y; y++)
    {
        for (int x = min_x; x <= max_x; x++)
        {
            float bary0 = edge_func(cmd->x1, cmd->y1, cmd->x2, cmd->y2, x, y);
            float bary1 = edge_func(cmd->x2, cmd->y2, cmd->x0, cmd->y0, x, y);
            float bary2 = edge_func(cmd->x0, cmd->y0, cmd->x1, cmd->y1, x, y);

            if ((bary0 >= 0 && bary1 >= 0 && bary2 >= 0) ||
                (bary0 <= 0 && bary1 <= 0 && bary2 <= 0))
            {
                bary0 /= area;
                bary1 /= area;
                bary2 /= area;

                float z = bary0 * cmd->z0 + bary1 * cmd->z1 + bary2 * cmd->z2;
                int idx = y * RENDER_WIDTH + x;
                if (z >= g_zbuffer[idx])
                    continue;

                float interp_inv_w = bary0 * inv_w0 + bary1 * inv_w1 + bary2 * inv_w2;
                float w = 1.0f / interp_inv_w;
                uint32_t final_color = apply_fog(cmd->color, w);

                g_zbuffer[idx] = z;
                g_framebuffer[idx] = final_color;
            }
        }
    }
}

static void draw_command(const RenderCmd *cmd, int x, int y, int w, int h)
{
    if (cmd->textured || cmd->shading)
        draw_textured(cmd, x, y, w, h);
    else
        tile_fill_z(cmd, x, y, w, h);
}

static void tile_rasterize(int tile_x, int tile_y, int tile_w, int tile_h,
                           void *userdata)
{
    (void)userdata;
    size_t first = 0;
    size_t count = g_cmd_count;
    if (g_tiles_binned) {
        const TileBin *bin = &g_tile_bins[(tile_y / TILE_SIZE) * g_bin_columns + tile_x / TILE_SIZE];
        first = bin->first;
        count = bin->count;
    }
    for (size_t i = 0; i < count; i++)
    {
        size_t index = g_tiles_binned ? g_tile_commands[first + i] : i;
        draw_command(&g_cmd_buffer[index], tile_x, tile_y, tile_w, tile_h);
    }
}

void render_set_threaded(bool enabled)
{
    g_threaded = enabled;
    LOG_INFO("Threaded rasterizer: %s", enabled ? "ON" : "OFF");
}

bool render_get_threaded(void)
{
    return g_threaded;
}

void render_begin_commands(void)
{
    g_cmd_count = 0;
}

void render_shutdown(void)
{
    free(g_cmd_buffer);
    g_cmd_buffer = NULL;
    g_cmd_capacity = 0;
    g_cmd_count = 0;
}

static bool command_tile_bounds(const RenderCmd *cmd, int *x0, int *y0, int *x1, int *y1) {
    int min_x = min3(cmd->x0, cmd->x1, cmd->x2);
    int max_x = max3(cmd->x0, cmd->x1, cmd->x2);
    int min_y = min3(cmd->y0, cmd->y1, cmd->y2);
    int max_y = max3(cmd->y0, cmd->y1, cmd->y2);
    if (max_x < 0 || max_y < 0 || min_x >= RENDER_WIDTH || min_y >= RENDER_HEIGHT) {
        return false;
    }
    *x0 = (min_x < 0 ? 0 : min_x) / TILE_SIZE;
    *y0 = (min_y < 0 ? 0 : min_y) / TILE_SIZE;
    *x1 = (max_x >= RENDER_WIDTH ? RENDER_WIDTH - 1 : max_x) / TILE_SIZE;
    *y1 = (max_y >= RENDER_HEIGHT ? RENDER_HEIGHT - 1 : max_y) / TILE_SIZE;
    return true;
}

static bool bin_commands(int tiles_x, int tiles_y) {
    if (tiles_x > MAX_BINNED_TILES / tiles_y) {
        return false;
    }
    int total_tiles = tiles_x * tiles_y;
    for (int i = 0; i < total_tiles; i++) {
        g_tile_bins[i].count = 0;
    }
    int references = 0;
    for (size_t i = 0; i < g_cmd_count; i++) {
        int x0, y0, x1, y1;
        if (!command_tile_bounds(&g_cmd_buffer[i], &x0, &y0, &x1, &y1)) {
            continue;
        }
        int command_references = (x1 - x0 + 1) * (y1 - y0 + 1);
        // Oversized frames retain the original rasterization path.
        if (command_references > MAX_TILE_REFERENCES - references) {
            return false;
        }
        references += command_references;
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                g_tile_bins[y * tiles_x + x].count++;
            }
        }
    }
    int offset = 0;
    for (int i = 0; i < total_tiles; i++) {
        g_tile_bins[i].first = offset;
        offset += g_tile_bins[i].count;
        g_tile_bins[i].count = 0;
    }
    // Preserve submission order so depth ties and shared edges render identically.
    for (size_t i = 0; i < g_cmd_count; i++) {
        int x0, y0, x1, y1;
        if (!command_tile_bounds(&g_cmd_buffer[i], &x0, &y0, &x1, &y1)) {
            continue;
        }
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                TileBin *bin = &g_tile_bins[y * tiles_x + x];
                g_tile_commands[bin->first + bin->count++] = i;
            }
        }
    }
    g_bin_columns = tiles_x;
    return true;
}

void render_flush_commands(void)
{
    if (g_cmd_count == 0)
        return;

    int tiles_x = (RENDER_WIDTH - 1) / TILE_SIZE + 1;
    int tiles_y = (RENDER_HEIGHT - 1) / TILE_SIZE + 1;

    g_tiles_binned = bin_commands(tiles_x, tiles_y);
    threadpool_dispatch(tiles_x, tiles_y, TILE_SIZE,
                        RENDER_WIDTH, RENDER_HEIGHT,
                        tile_rasterize, NULL);
}

size_t render_get_cmd_count(void)
{
    return g_cmd_count;
}

static const uint32_t s_tile_colors[] = {
    0x40FF0000,
    0x4000FF00,
    0x400000FF,
    0x40FFFF00,
    0x40FF00FF,
    0x4000FFFF,
    0x40FF8000,
    0x4080FF00,
    0x408000FF,
    0x40FF0080,
    0x4000FF80,
    0x400080FF,
    0x40FF4040,
    0x4040FF40,
    0x404040FF,
    0x40FFAA00,
};

static uint32_t blend_tile_color(uint32_t base, uint32_t overlay)
{
    uint8_t oa = (overlay >> 24) & 0xFF;
    float a = oa / 255.0f;
    float ia = 1.0f - a;

    uint8_t br = (base >> 16) & 0xFF;
    uint8_t bg = (base >> 8) & 0xFF;
    uint8_t bb = base & 0xFF;

    uint8_t or_ = (overlay >> 16) & 0xFF;
    uint8_t og = (overlay >> 8) & 0xFF;
    uint8_t ob = overlay & 0xFF;

    uint8_t fr = (uint8_t)(br * ia + or_ * a);
    uint8_t fg = (uint8_t)(bg * ia + og * a);
    uint8_t fb = (uint8_t)(bb * ia + ob * a);

    return 0xFF000000 | (fr << 16) | (fg << 8) | fb;
}

void render_draw_tile_debug(void)
{
    int tiles_x = threadpool_get_tiles_x();
    int tiles_y = threadpool_get_tiles_y();
    const int *owners = threadpool_get_tile_owners();
    int num_colors = (int)(sizeof(s_tile_colors) / sizeof(s_tile_colors[0]));

    if (tiles_x <= 0 || tiles_y <= 0)
        return;

    for (int ty = 0; ty < tiles_y; ty++)
    {
        for (int tx = 0; tx < tiles_x; tx++)
        {
            int tile_idx = ty * tiles_x + tx;
            int owner = (tile_idx < 1024) ? owners[tile_idx] : 0;
            uint32_t tint = s_tile_colors[owner % num_colors];

            int px = tx * TILE_SIZE;
            int py = ty * TILE_SIZE;
            int pw = TILE_SIZE;
            int ph = TILE_SIZE;
            if (px + pw > RENDER_WIDTH)
                pw = RENDER_WIDTH - px;
            if (py + ph > RENDER_HEIGHT)
                ph = RENDER_HEIGHT - py;

            for (int y = py; y < py + ph; y++)
            {
                for (int x = px; x < px + pw; x++)
                {
                    int idx = y * RENDER_WIDTH + x;
                    g_framebuffer[idx] = blend_tile_color(g_framebuffer[idx], tint);
                }
            }

            uint32_t grid_color = 0xFFFFFFFF;
            for (int x = px; x < px + pw; x++)
            {
                if (py >= 0 && py < RENDER_HEIGHT)
                    g_framebuffer[py * RENDER_WIDTH + x] = grid_color;
            }
            for (int y = py; y < py + ph; y++)
            {
                if (px >= 0 && px < RENDER_WIDTH)
                    g_framebuffer[y * RENDER_WIDTH + px] = grid_color;
            }
        }
    }
}
