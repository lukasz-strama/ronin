#ifndef RONIN_H
#define RONIN_H

#include <stdbool.h>
#include <stdint.h>
#include <SDL2/SDL.h>
#include "math/math.h"
#include "core/camera.h"
#include "core/entity.h"

// Use Ronin on the SDL main thread. Only one engine may be active per process.
// Engine operations require a live handle. DestroyEngine and IsWindowOpen also accept NULL.
typedef struct RoninEngine RoninEngine;
typedef struct RoninModel RoninModel;
typedef struct RoninTexture RoninTexture;
typedef struct RoninLevel RoninLevel;

// An ID belongs to its creating engine and remains stable until the entity is destroyed.
// Zero denotes an invalid ID or a ray miss. Destroyed IDs are never reassigned.
typedef uint64_t RoninEntityId;
#define RONIN_INVALID_ENTITY_ID ((RoninEntityId)0)

typedef struct
{
    const char *windowTitle;
    int windowWidth, windowHeight; // Initial window size in SDL window coordinates.
    int renderWidth, renderHeight; // Internal framebuffer size in pixels.
    bool verticalSyncEnabled;
    int workerThreadCount; // Zero selects the available CPU count, capped by the pool.
} RoninEngineConfiguration;

// Create your application
// NULL selects defaults. Creation returns NULL and logs the cause on failure.
RoninEngineConfiguration roninGetDefaultEngineConfiguration(void);
RoninEngine *roninCreateEngine(const RoninEngineConfiguration *configuration);
// Either output may be NULL.
void roninGetWindowSize(const RoninEngine *engine, int *width, int *height);
bool roninIsWindowFocused(const RoninEngine *engine);

// Create your first model
// Models are engine-owned. Creation and loading return NULL on failure.
// The cube is centered at the origin, with the given side length and per-face UVs.
// The plane is centered in the XZ plane, faces +Y, and has local UVs.
// Dimensions must be finite and positive.
RoninModel *roninCreateCubeModel(RoninEngine *engine, float sideLength);
RoninModel *roninCreatePlaneModel(RoninEngine *engine, float width, float depth);
// Loads Wavefront OBJ models.
RoninModel *roninLoadModelFromFile(RoninEngine *engine, const char *path);

// Populate your scene
// World space is left-handed, with +X right, +Y up, and +Z forward at camera yaw zero.
// Entity operations report invalid arguments or IDs with false and leave outputs unchanged.
// Creation returns RONIN_INVALID_ENTITY_ID on failure. Scale must be finite and positive.
RoninEntityId roninCreateEntityFromModel(RoninEngine *engine, const RoninModel *model,
                                         Vec3 position, float scale);
// Positions and displacements use world units. Rotations are Euler angles in radians.
bool roninSetEntityPosition(RoninEngine *engine, RoninEntityId entity, Vec3 position);
bool roninGetEntityPosition(const RoninEngine *engine, RoninEntityId entity, Vec3 *position);
bool roninMoveEntity(RoninEngine *engine, RoninEntityId entity, Vec3 displacement);
bool roninSetEntityRotation(RoninEngine *engine, RoninEntityId entity, Vec3 radians);
bool roninGetEntityRotation(const RoninEngine *engine, RoninEntityId entity, Vec3 *radians);
bool roninRotateEntity(RoninEngine *engine, RoninEntityId entity, Vec3 radians);
bool roninSetEntityRotationSpeed(RoninEngine *engine, RoninEntityId entity, Vec3 radiansPerSecond);
bool roninGetEntityRotationSpeed(const RoninEngine *engine, RoninEntityId entity, Vec3 *radiansPerSecond);
bool roninSetEntityScale(RoninEngine *engine, RoninEntityId entity, float scale);
bool roninGetEntityScale(const RoninEngine *engine, RoninEntityId entity, float *scale);

bool roninIsEntityValid(const RoninEngine *engine, RoninEntityId entity);
// Enumeration uses dense, zero-based indices over active entities. Indices may change
// after creation or destruction. An out-of-range index returns RONIN_INVALID_ENTITY_ID.
int roninGetEntityCount(const RoninEngine *engine);
RoninEntityId roninGetEntityIdAtIndex(const RoninEngine *engine, int index);

// Set up your camera
// A target is a world position and must differ from the camera position.
bool roninSetCameraPosition(RoninEngine *engine, Vec3 position);
Vec3 roninGetCameraPosition(const RoninEngine *engine);
bool roninSetCameraTarget(RoninEngine *engine, Vec3 target);
// Yaw, pitch and the vertical field of view are in radians. Pitch is clamped away from the poles.
bool roninSetCameraOrientation(RoninEngine *engine, float yaw, float pitch);
void roninGetCameraOrientation(const RoninEngine *engine, float *yaw, float *pitch);
bool roninRotateCamera(RoninEngine *engine, float deltaYaw, float deltaPitch);
bool roninSetCameraFieldOfView(RoninEngine *engine, float verticalRadians);
float roninGetCameraFieldOfView(const RoninEngine *engine);

Vec3 roninGetCameraForwardDirection(const RoninEngine *engine);
Vec3 roninGetCameraRightDirection(const RoninEngine *engine);
Vec3 roninGetCameraUpDirection(const RoninEngine *engine);
// Movement uses world units. With collision enabled, movement slides on XZ and
// ignores displacement.y. A blocked move can partially succeed and returns false.
// MoveCameraUp uses world +Y and returns false in collision mode.
bool roninMoveCamera(RoninEngine *engine, Vec3 displacement);
bool roninMoveCameraForward(RoninEngine *engine, float distance);
bool roninMoveCameraRight(RoninEngine *engine, float distance);
bool roninMoveCameraUp(RoninEngine *engine, float distance);
// Fly speed is an application-controlled setting in world units per second.
bool roninSetCameraFlySpeed(RoninEngine *engine, float speed);
float roninGetCameraFlySpeed(const RoninEngine *engine);

// Run your application
bool roninIsWindowOpen(const RoninEngine *engine);
// Call once per loop before polling.
void roninBeginFrame(RoninEngine *engine);
// Drain SDL events and update input. Check IsWindowOpen again after polling since
// a quit or window-close event can end the loop.
void roninPollInputEvents(RoninEngine *engine);
// Wall-clock seconds since the previous BeginFrame, including presentation and time
// spent paused. The first call to BeginFrame reports zero delta time.
float roninGetFrameDeltaTime(const RoninEngine *engine);
// Advance entity animation by the supplied nonnegative time in seconds.
void roninUpdateScene(RoninEngine *engine, float deltaTime);
// RenderFrame combines RenderScene and PresentFrame. To draw overlays, call RenderScene,
// draw, then call PresentFrame. RenderScene clears the framebuffer and waits for workers.
// Presentation returns false on failure or before the first render at a new resolution.
bool roninRenderFrame(RoninEngine *engine);
void roninRenderScene(RoninEngine *engine);
bool roninPresentFrame(RoninEngine *engine);
// Ends the application loop. DestroyEngine releases the actual window.
void roninRequestWindowClose(RoninEngine *engine);

// Handle user input
// Held state reflects events polled for this window. Pressed and Released flag
// transitions since BeginFrame. Both may be true for a tap within one frame.
// Key repeat adds no press. Focus loss releases held inputs. Invalid controls return false.
bool roninIsKeyDown(const RoninEngine *engine, SDL_Scancode key);
bool roninIsKeyUp(const RoninEngine *engine, SDL_Scancode key);
bool roninIsKeyPressed(const RoninEngine *engine, SDL_Scancode key);
bool roninIsKeyReleased(const RoninEngine *engine, SDL_Scancode key);
bool roninIsMouseButtonDown(const RoninEngine *engine, uint8_t button);
bool roninIsMouseButtonUp(const RoninEngine *engine, uint8_t button);
bool roninIsMouseButtonPressed(const RoninEngine *engine, uint8_t button);
bool roninIsMouseButtonReleased(const RoninEngine *engine, uint8_t button);

// Positions use a top-left origin. GetMousePosition uses window pixels and
// GetMouseRenderPosition uses framebuffer pixels. Positions may be outside the window.
// Motion and wheel deltas accumulate until BeginFrame. Output pointers may be NULL.
void roninGetMousePosition(const RoninEngine *engine, int *x, int *y);
void roninGetMouseRenderPosition(const RoninEngine *engine, int *x, int *y);
void roninGetMouseDelta(const RoninEngine *engine, int *x, int *y);
void roninGetMouseWheelDelta(const RoninEngine *engine, float *x, float *y);
bool roninSetRelativeMouseModeEnabled(RoninEngine *engine, bool enabled);

// Draw your interface
// Draw after RenderScene and before PresentFrame. Drawing uses top-left framebuffer
// pixels and 0xAARRGGBB colors. Lines include both endpoints. Rectangle extents are
// widths and heights. Drawing is clipped to the framebuffer and leaves depth intact.
void roninDrawPixel(RoninEngine *engine, int x, int y, uint32_t color);
void roninDrawLine(RoninEngine *engine, int x1, int y1, int x2, int y2, uint32_t color);
void roninDrawRectangle(RoninEngine *engine, int x, int y, int width, int height, uint32_t color);
void roninDrawFilledRectangle(RoninEngine *engine, int x, int y, int width, int height, uint32_t color);
// Text uses the built-in 8x8 printable ASCII font. Unsupported bytes advance one cell.
void roninDrawText(RoninEngine *engine, const char *text, int x, int y, uint32_t color);
void roninMeasureText(const RoninEngine *engine, const char *text, int *width, int *height);
void roninDrawTextClipped(RoninEngine *engine, const char *text, int x, int y,
                          int clipX, int clipY, int clipWidth, int clipHeight, uint32_t color);
// Copy a texture into the destination rectangle with nearest sampling. Fully
// transparent pixels are skipped. Returns false for invalid textures or dimensions
// and before the first render at a new resolution.
bool roninDrawTexture(RoninEngine *engine, const RoninTexture *texture, int x, int y, int width, int height);
void roninDrawCrosshair(RoninEngine *engine, uint32_t color);
void roninGetRenderCenter(const RoninEngine *engine, int *x, int *y);

// Build your world
// Textures are engine-owned. Creation and loading return NULL on failure.
// LoadTextureFromFile reads images supported by stb_image.
RoninTexture *roninLoadTextureFromFile(RoninEngine *engine, const char *path);
RoninTexture *roninCreateCheckerboardTexture(RoninEngine *engine, int size, int tileSize,
                                              uint32_t firstColor, uint32_t secondColor);
// A NULL texture clears the override and restores the model materials or untextured mesh.
bool roninSetEntityTexture(RoninEngine *engine, RoninEntityId entity,
                           const RoninTexture *texture, float textureCoordinateScale);
// For procedural meshes, choose world XZ projection or the model's own UVs.
bool roninIsEntityWorldSpaceTextureEnabled(const RoninEngine *engine, RoninEntityId entity);
bool roninSetEntityWorldSpaceTextureEnabled(RoninEngine *engine, RoninEntityId entity, bool enabled);

// Replace the static OBJ world and its collision data. Failure retains the current world.
// Loading or unloading world geometry leaves entities and the camera pose intact.
bool roninLoadWorldGeometryFromFile(RoninEngine *engine, const char *path);

typedef struct
{
    int vertices, triangles, materials, textures, chunks;
    int chunkColumns, chunkRows, chunkLayers;
    int collisionColumns, collisionRows, collisionLayers;
    float chunkSize, collisionCellSize;
    AABB bounds;
} RoninWorldGeometryStatistics;

// Returns false when no world geometry is loaded, leaving the output unchanged.
bool roninGetWorldGeometryStatistics(const RoninEngine *engine, RoninWorldGeometryStatistics *statistics);

typedef struct
{
    const char *type;
    Vec3 position;
    float yaw; // Radians.
    bool hasProperties; // Extended transform, material and entity flags are present.
    Vec3 rotation; // Radians.
    Vec3 rotationSpeed; // Radians per second.
    float scale;
    float specularStrength, shininess; // -1 preserves the model's material defaults.
    bool pickable, worldSpaceTexture;
} RoninLevelEntityDefinition;

// Parse .lvl metadata without changing the world, scene or camera. NULL reports failure.
// The engine owns the level and the strings returned from it until unload or destruction.
// Relative mesh paths are tried beside the .lvl file, then from the working directory.
// A missing mesh still has a path. A level with no mesh entry returns NULL for that path.
// Load geometry separately with roninLoadWorldGeometryFromFile.
RoninLevel *roninLoadLevelFromFile(RoninEngine *engine, const char *path);
const char *roninGetLevelWorldGeometryPath(const RoninEngine *engine, const RoninLevel *level);
// Entity definitions are indexed from zero in file order. The player start is separate.
int roninGetLevelEntityCount(const RoninEngine *engine, const RoninLevel *level);
bool roninGetLevelEntityDefinition(const RoninEngine *engine, const RoninLevel *level,
                                   int index, RoninLevelEntityDefinition *definition);
// The last player start wins. Both outputs are optional and yaw is in radians.
bool roninGetLevelPlayerStart(const RoninEngine *engine, const RoninLevel *level, Vec3 *position, float *yaw);

// Add physics and interactions
// Manual AABBs affect horizontal movement. Clearing them leaves the world grid intact.
bool roninAddCameraCollider(RoninEngine *engine, AABB bounds);
// Adds a static snapshot of the entity's current bounds. Later movement or destruction
// does not change the collider. Returns false for an invalid entity or a failed addition.
bool roninAddCameraColliderFromEntity(RoninEngine *engine, RoninEntityId entity);
void roninClearCameraColliders(RoninEngine *engine);
int roninGetCameraColliderCount(const RoninEngine *engine);
bool roninGetCameraColliderBounds(const RoninEngine *engine, int index, AABB *bounds);
void roninSetCameraCollisionEnabled(RoninEngine *engine, bool enabled);
bool roninIsCameraCollisionEnabled(const RoninEngine *engine);
// Call explicitly with a finite nonnegative time in seconds. Fly mode skips gravity.
// Jump succeeds only when grounded with collision enabled.
bool roninApplyGravityToCamera(RoninEngine *engine, float deltaTime);
bool roninMakeCameraJump(RoninEngine *engine);
bool roninIsCameraGrounded(const RoninEngine *engine);

bool roninGetEntityBounds(const RoninEngine *engine, RoninEntityId entity, AABB *bounds);
bool roninSetEntityPickable(RoninEngine *engine, RoninEntityId entity, bool pickable);
bool roninIsEntityPickable(const RoninEngine *engine, RoninEntityId entity);
// Uses the same framebuffer pixel as GetRenderCenter and DrawCrosshair.
Ray roninGetCameraCenterRay(RoninEngine *engine);
// Screen coordinates are framebuffer pixels from the top-left. Ray casts test pickable
// entity bounds. Distance, if supplied, is in world units and written only on a hit.
Ray roninGetScreenRay(RoninEngine *engine, int x, int y);
RoninEntityId roninCastRay(const RoninEngine *engine, Ray ray, float *distance);

// Light your scene

typedef enum
{
    RONIN_SHADING_UNLIT,
    RONIN_SHADING_FLAT,
    RONIN_SHADING_GOURAUD,
    RONIN_SHADING_PHONG
} RoninShadingMode;

// Flat (the default) evaluates lighting once per original triangle, Gouraud once
// per vertex, and Phong per visible fragment. Unlit keeps the base color. All modes
// work with or without textures and fog. Invalid modes leave the setting unchanged.
bool roninSetShadingMode(RoninEngine *engine, RoninShadingMode mode);
RoninShadingMode roninGetShadingMode(const RoninEngine *engine);

// Light colors are 0xAARRGGBB with alpha ignored. RGB and material/texture channels
// are used directly as approximate linear values, with no gamma conversion.
// Scene shading retains the opaque ARGB framebuffer convention.
// Intensities are finite multipliers in [0, 1000]. Zero contributes no illumination.
// Ambient light defaults to white at 0.15 and affects every lit surface uniformly.
void roninSetAmbientLightColor(RoninEngine *engine, uint32_t color);
uint32_t roninGetAmbientLightColor(const RoninEngine *engine);
bool roninSetAmbientLightIntensity(RoninEngine *engine, float intensity);
float roninGetAmbientLightIntensity(const RoninEngine *engine);

typedef uint64_t RoninLightId;
#define RONIN_INVALID_LIGHT_ID ((RoninLightId)0)

typedef enum
{
    RONIN_LIGHT_DIRECTIONAL,
    RONIN_LIGHT_POINT,
    RONIN_LIGHT_SPOT
} RoninLightType;

// Up to 16 engine-owned lights including the default directional source. Creation
// returns the invalid ID on invalid arguments or exhaustion. IDs are never reused.
// The default light stays valid until engine destruction. It starts enabled, white
// at 0.85, with rays traveling along (-0.5, -1, 0.5). Default Flat preserves the
// historical diffuse appearance, including mesh-specific ambient coefficients.
// New lights start enabled and white at 1. Local lights start with a range of 10
// world units. Spot lights start with inner/outer half-angles of pi/6 and pi/4.
RoninLightId roninGetDefaultDirectionalLight(const RoninEngine *engine);
RoninLightId roninCreateDirectionalLight(RoninEngine *engine, Vec3 direction);
RoninLightId roninCreatePointLight(RoninEngine *engine, Vec3 position);
RoninLightId roninCreateSpotLight(RoninEngine *engine, Vec3 position, Vec3 direction);

// Operations return false for invalid IDs, unsupported properties, NULL outputs
// or invalid arguments and leave state and outputs unchanged.
// Positions and relative displacements are in world units and apply to local lights.
bool roninSetLightPosition(RoninEngine *engine, RoninLightId light, Vec3 position);
bool roninGetLightPosition(const RoninEngine *engine, RoninLightId light, Vec3 *position);
bool roninMoveLight(RoninEngine *engine, RoninLightId light, Vec3 displacement);

// Directional and spot directions describe where rays travel. Inputs must be
// finite and nonzero and are normalized. The legacy setter instead takes a
// vector toward the default directional light, with its original sign convention.
bool roninSetLightSourceDirection(RoninEngine *engine, RoninLightId light, Vec3 direction);
bool roninGetLightSourceDirection(const RoninEngine *engine, RoninLightId light, Vec3 *direction);
bool roninSetLightDirection(RoninEngine *engine, Vec3 direction);

bool roninSetLightColor(RoninEngine *engine, RoninLightId light, uint32_t color);
bool roninGetLightColor(const RoninEngine *engine, RoninLightId light, uint32_t *color);
bool roninSetLightIntensity(RoninEngine *engine, RoninLightId light, float intensity);
bool roninGetLightIntensity(const RoninEngine *engine, RoninLightId light, float *intensity);

// A local light's range is finite and positive, in world units. Distance attenuation
// is max(0, 1 - (distance/range)^2)^2. The coincident point has no defined light direction.
bool roninSetLightRange(RoninEngine *engine, RoninLightId light, float range);
bool roninGetLightRange(const RoninEngine *engine, RoninLightId light, float *range);
// Spot half-angles are in radians, with 0 <= inner < outer <= pi/2 and distinct
// floating-point cosines. Angular attenuation is smoothstep from outer to inner cosine.
bool roninSetSpotLightConeAngles(RoninEngine *engine, RoninLightId light, float inner, float outer);
bool roninGetSpotLightConeAngles(const RoninEngine *engine, RoninLightId light, float *inner, float *outer);

bool roninSetLightEnabled(RoninEngine *engine, RoninLightId light, bool enabled);
bool roninIsLightEnabled(const RoninEngine *engine, RoninLightId light);
bool roninIsLightValid(const RoninEngine *engine, RoninLightId light);
bool roninGetLightType(const RoninEngine *engine, RoninLightId light, RoninLightType *type);
// Dense, zero-based enumeration includes the default and disabled lights. Indices can
// change on creation/destruction. Out-of-range indices return the invalid ID.
int roninGetLightCount(const RoninEngine *engine);
RoninLightId roninGetLightIdAtIndex(const RoninEngine *engine, int index);

// OBJ materials use Kd when no diffuse texture is assigned, and Ks/Ns for gloss.
// Procedural geometry and missing properties default to zero specular and shininess 32.
// Entity setters override every face independently of the other property. Strength
// is neutral RGB in [0, 1]. Shininess is a Blinn-Phong exponent in [0, 1000].
// Getters return false when there is no entity override or the entity/output is invalid.
bool roninSetEntitySpecularStrength(RoninEngine *engine, RoninEntityId entity, float strength);
bool roninGetEntitySpecularStrength(const RoninEngine *engine, RoninEntityId entity, float *strength);
bool roninSetEntityShininess(RoninEngine *engine, RoninEntityId entity, float shininess);
bool roninGetEntityShininess(const RoninEngine *engine, RoninEntityId entity, float *shininess);

// Configure your renderer
// The framebuffer is scaled to the window. The render resolution must be at least
// 80 by 60 pixels and within the SDL renderer's limits. Change it between rendered frames.
// Failed changes retain the previous buffers and projection. Width and height outputs are optional.
bool roninSetRenderResolution(RoninEngine *engine, int width, int height);
void roninGetRenderResolution(const RoninEngine *engine, int *width, int *height);
bool roninSetVerticalSyncEnabled(RoninEngine *engine, bool enabled);
bool roninIsVerticalSyncEnabled(const RoninEngine *engine);

typedef struct
{
    bool enabled;
    float startDistance;
    float endDistance;
    uint32_t color; // 0xAARRGGBB
} RoninFogConfiguration;

bool roninSetFogConfiguration(RoninEngine *engine, RoninFogConfiguration configuration);
RoninFogConfiguration roninGetFogConfiguration(const RoninEngine *engine);
void roninSetSkyboxColors(RoninEngine *engine, uint32_t topColor, uint32_t bottomColor);
void roninSetFrustumCullingEnabled(RoninEngine *engine, bool enabled);
bool roninIsFrustumCullingEnabled(const RoninEngine *engine);
void roninSetBackfaceCullingEnabled(RoninEngine *engine, bool enabled);
bool roninIsBackfaceCullingEnabled(const RoninEngine *engine);
void roninSetWireframeEnabled(RoninEngine *engine, bool enabled);
bool roninIsWireframeEnabled(const RoninEngine *engine);
// SIMD and multithreading are independent. Enabling an unavailable mode returns false.
// A partially created worker pool remains usable. Query the resulting count after a failure.
bool roninSetSIMDEnabled(RoninEngine *engine, bool enabled);
bool roninIsSIMDEnabled(const RoninEngine *engine);
bool roninSetMultithreadingEnabled(RoninEngine *engine, bool enabled);
bool roninIsMultithreadingEnabled(const RoninEngine *engine);
bool roninSetWorkerThreadCount(RoninEngine *engine, int count);
int roninGetWorkerThreadCount(const RoninEngine *engine);

// Inspect and debug
// Statistics describe the most recent RenderScene.
RenderStats roninGetRenderingStatistics(const RoninEngine *engine);
// Draw these overlays after RenderScene and before PresentFrame.
// The smoothed frame rate appears in the upper-left corner.
void roninDrawFramesPerSecond(RoninEngine *engine);
// Draw statistics in the upper-right corner. Supply a nonnegative entity total,
// typically roninGetEntityCount(engine).
void roninDrawRenderingStatistics(RoninEngine *engine, int totalEntities);
// Projects to top-left framebuffer pixels, which may fall outside the viewport.
// Returns false for NULL output, a point at or before the near plane, or a nonfinite
// result. On failure the output is unchanged.
bool roninProjectWorldPositionToScreen(RoninEngine *engine, Vec3 position, Vec2 *screenPosition);
// Debug overlays use world coordinates and the current camera projection.
void roninDraw3DLine(RoninEngine *engine, Vec3 start, Vec3 end, uint32_t color);
void roninDrawBoundingBox(RoninEngine *engine, AABB bounds, uint32_t color);
// Ignores invalid entity IDs.
void roninDrawEntityBoundingBox(RoninEngine *engine, RoninEntityId entity, uint32_t color);
// Overlays the last available worker tile assignments when multithreading is enabled.
void roninDrawWorkerTiles(RoninEngine *engine);
// Overlays light positions, directions, ranges and outer cones. Disabled lights
// are gray. Call after RenderScene. The overlay leaves lighting and depth intact.
void roninDrawLightSources(RoninEngine *engine);

// Release your resources
// Destroying an entity leaves its model and texture available for reuse.
bool roninDestroyEntity(RoninEngine *engine, RoninEntityId entity);
// Successful unload and engine destruction invalidate resource handles.
// Model and texture unload return false for NULL, foreign handles, or resources used by active entities.
bool roninUnloadModel(RoninEngine *engine, RoninModel *model);
bool roninUnloadTexture(RoninEngine *engine, RoninTexture *texture);
bool roninUnloadLevel(RoninEngine *engine, RoninLevel *level);
void roninUnloadWorldGeometry(RoninEngine *engine);
// Returns false for invalid IDs and for the permanent default directional light.
bool roninDestroyLight(RoninEngine *engine, RoninLightId light);
// Releases the window, world, entities, and all remaining models, textures, levels, and lights.
void roninDestroyEngine(RoninEngine *engine);

// Advanced access
// Native handles are borrowed until engine destruction. Keep ownership with Ronin.
SDL_Window *roninGetSDLWindow(RoninEngine *engine);
SDL_Renderer *roninGetSDLRenderer(RoninEngine *engine);
// Poll one SDL event and apply input and close state. Returns false when the SDL queue
// is empty or the output is NULL. The caller releases any payload as required by SDL.
bool roninPollInputEvent(RoninEngine *engine, SDL_Event *event);
// Borrowed lower-level scene and camera access for specialized drawing and collision.
// Preserve engine-managed resource references and entity IDs when using these structures.
Camera *roninGetCamera(RoninEngine *engine);
Scene *roninGetScene(RoninEngine *engine);
Mat4 roninGetViewProjectionMatrix(RoninEngine *engine);
// Compatibility entry point with the same semantics as roninMoveCamera.
bool roninMoveCameraWithCollision(RoninEngine *engine, Vec3 displacement);

#endif
