#ifndef RENDER_H
#define RENDER_H

#include <stddef.h>
#include <stdint.h>
#include "graphics/texture.h"
#include "graphics/clip.h"
#include "math/math.h"

#define DEFAULT_RENDER_WIDTH 640
#define DEFAULT_RENDER_HEIGHT 480

extern int g_render_width;
extern int g_render_height;

#define RENDER_WIDTH g_render_width
#define RENDER_HEIGHT g_render_height

void render_set_framebuffer(uint32_t *buffer);
void render_set_zbuffer(float *buffer);
void render_clear_zbuffer(void);
void render_set_pixel(int x, int y, uint32_t color);

void render_set_fog(bool enabled, float start, float end, uint32_t color);
void render_get_fog(bool *enabled, float *start, float *end, uint32_t *color);
void render_set_skybox(uint32_t top_color, uint32_t bottom_color);
void render_get_skybox(uint32_t *top_color, uint32_t *bottom_color);
void render_clear_gradient(void);

void render_draw_line(int x0, int y0, int x1, int y1, uint32_t color);
void render_draw_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color);
void render_fill_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color);

void render_fill_triangle_z(
    int x0, int y0, float z0, float w0,
    int x1, int y1, float z1, float w1,
    int x2, int y2, float z2, float w2,
    uint32_t color);

void render_fill_triangle_textured(
    int x0, int y0, float z0, float u0, float v0, float w0,
    int x1, int y1, float z1, float u1, float v1, float w1,
    int x2, int y2, float z2, float u2, float v2, float w2,
    const Texture *tex, float light_intensity);

typedef enum
{
    RENDER_SHADING_UNLIT,
    RENDER_SHADING_FLAT,
    RENDER_SHADING_GOURAUD,
    RENDER_SHADING_PHONG
} RenderShadingMode;

void render_set_shading(RenderShadingMode mode, Vec3 light_direction);
bool render_uses_vertex_normals(void);

// Clips and submits the triangles for a polygon initialized with three vertices.
int render_submit_polygon(ClipPolygon *poly, uint32_t color, const Texture *texture,
                          float intensity, int *clip_trivial);

void render_draw_aabb(AABB box, Mat4 vp, uint32_t color);
void render_draw_3d_line(Vec3 start, Vec3 end, Mat4 vp, uint32_t color);

typedef struct
{
    Vec2 screen;
    float z;
} ProjectedVertex;

ProjectedVertex render_project_vertex(Vec4 v);
uint32_t render_shade_color(uint32_t base_color, float intensity);

void render_set_simd(bool enabled);
bool render_get_simd(void);

void render_set_threaded(bool enabled);
bool render_get_threaded(void);
void render_begin_commands(void);
void render_flush_commands(void);
size_t render_get_cmd_count(void);
void render_shutdown(void);
void render_draw_tile_debug(void);

size_t render_resolution_pixels(int width, int height);
void render_set_resolution(int width, int height);

#endif
