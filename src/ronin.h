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
    int windowWidth, windowHeight;
    int renderWidth, renderHeight;
    bool verticalSyncEnabled;
    int workerThreadCount; // Zero selects the available CPU count, capped by the pool.
} RoninEngineConfiguration;

typedef struct
{
    bool enabled;
    float startDistance;
    float endDistance;
    uint32_t color; // 0xAARRGGBB
} RoninFogConfiguration;

// NULL selects defaults. Creation returns NULL and logs the cause on failure.
// Destruction releases resources including the world, entities, models, textures, and levels.
RoninEngineConfiguration roninGetDefaultEngineConfiguration(void);
RoninEngine *roninCreateEngine(const RoninEngineConfiguration *configuration);
void roninDestroyEngine(RoninEngine *engine);

// Native handles are borrowed until engine destruction. Keep ownership with Ronin.
// RequestWindowClose ends the loop. DestroyEngine releases the actual window.
SDL_Window *roninGetSDLWindow(RoninEngine *engine);
SDL_Renderer *roninGetSDLRenderer(RoninEngine *engine);
bool roninIsWindowOpen(const RoninEngine *engine);
void roninRequestWindowClose(RoninEngine *engine);
bool roninIsWindowFocused(const RoninEngine *engine);
void roninGetWindowSize(const RoninEngine *engine, int *width, int *height);

// Call once per loop before polling. Delta time is wall-clock seconds since the previous
// call, including presentation and time spent paused. The first call reports zero.
void roninBeginFrame(RoninEngine *engine);
float roninGetFrameDeltaTime(const RoninEngine *engine);

// Both polling functions apply input and close events. PollInputEvent returns false
// when the SDL queue is empty or the output is NULL. It transfers any SDL-owned
// payload to the caller, who releases it as required by SDL. PollInputEvents drains the queue.
bool roninPollInputEvent(RoninEngine *engine, SDL_Event *event);
void roninPollInputEvents(RoninEngine *engine);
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
void roninGetMouseDelta(const RoninEngine *engine, int *x, int *y);
void roninGetMouseWheelDelta(const RoninEngine *engine, float *x, float *y);
void roninGetMouseRenderPosition(const RoninEngine *engine, int *x, int *y);
bool roninSetRelativeMouseModeEnabled(RoninEngine *engine, bool enabled);

// Loads Wavefront OBJ models and images supported by stb_image. NULL reports failure.
// Handles are engine-owned. Successful unload and engine destruction invalidate them.
// Unload returns false for NULL, foreign handles, or resources used by active entities.
RoninModel *roninLoadModelFromFile(RoninEngine *engine, const char *path);
// The cube is centered at the origin, with the given side length and per-face UVs.
// The plane is centered in the XZ plane, faces +Y, and has local UVs.
// Dimensions must be finite and positive. Both models use the same ownership as OBJ models.
RoninModel *roninCreateCubeModel(RoninEngine *engine, float sideLength);
RoninModel *roninCreatePlaneModel(RoninEngine *engine, float width, float depth);
bool roninUnloadModel(RoninEngine *engine, RoninModel *model);
RoninTexture *roninLoadTextureFromFile(RoninEngine *engine, const char *path);
RoninTexture *roninCreateCheckerboardTexture(RoninEngine *engine, int size, int tileSize,
                                              uint32_t firstColor, uint32_t secondColor);
bool roninUnloadTexture(RoninEngine *engine, RoninTexture *texture);

// World space is left-handed, with +X right, +Y up, and +Z forward at camera yaw zero.
// Entity operations report invalid arguments or IDs with false and leave outputs unchanged.
// Creation returns RONIN_INVALID_ENTITY_ID on failure. Scale must be finite and positive.
// Positions and displacements use world units. Rotations are Euler angles in radians.
RoninEntityId roninCreateEntityFromModel(RoninEngine *engine, const RoninModel *model,
                                         Vec3 position, float scale);
bool roninDestroyEntity(RoninEngine *engine, RoninEntityId entity);
bool roninIsEntityValid(const RoninEngine *engine, RoninEntityId entity);
// Enumeration uses dense, zero-based indices over active entities. Indices may change
// after creation or destruction. An out-of-range index returns RONIN_INVALID_ENTITY_ID.
int roninGetEntityCount(const RoninEngine *engine);
RoninEntityId roninGetEntityIdAtIndex(const RoninEngine *engine, int index);
bool roninGetEntityPosition(const RoninEngine *engine, RoninEntityId entity, Vec3 *position);
bool roninSetEntityPosition(RoninEngine *engine, RoninEntityId entity, Vec3 position);
bool roninMoveEntity(RoninEngine *engine, RoninEntityId entity, Vec3 displacement);
bool roninGetEntityRotation(const RoninEngine *engine, RoninEntityId entity, Vec3 *radians);
bool roninSetEntityRotation(RoninEngine *engine, RoninEntityId entity, Vec3 radians);
bool roninRotateEntity(RoninEngine *engine, RoninEntityId entity, Vec3 radians);
bool roninGetEntityRotationSpeed(const RoninEngine *engine, RoninEntityId entity, Vec3 *radiansPerSecond);
bool roninSetEntityRotationSpeed(RoninEngine *engine, RoninEntityId entity, Vec3 radiansPerSecond);
bool roninGetEntityScale(const RoninEngine *engine, RoninEntityId entity, float *scale);
bool roninSetEntityScale(RoninEngine *engine, RoninEntityId entity, float scale);
bool roninGetEntityBounds(const RoninEngine *engine, RoninEntityId entity, AABB *bounds);
bool roninIsEntityPickable(const RoninEngine *engine, RoninEntityId entity);
bool roninSetEntityPickable(RoninEngine *engine, RoninEntityId entity, bool pickable);
// A NULL texture clears the override and restores the model materials or untextured mesh.
bool roninSetEntityTexture(RoninEngine *engine, RoninEntityId entity,
                           const RoninTexture *texture, float textureCoordinateScale);
// For procedural meshes, choose world XZ projection or the model's own UVs.
bool roninSetEntityWorldSpaceTextureEnabled(RoninEngine *engine, RoninEntityId entity, bool enabled);

// Yaw, pitch and the vertical field of view are in radians. Pitch is clamped away from
// the poles. A target is a world position and must differ from the camera position.
Vec3 roninGetCameraPosition(const RoninEngine *engine);
Vec3 roninGetCameraForwardDirection(const RoninEngine *engine);
Vec3 roninGetCameraRightDirection(const RoninEngine *engine);
Vec3 roninGetCameraUpDirection(const RoninEngine *engine);
void roninGetCameraOrientation(const RoninEngine *engine, float *yaw, float *pitch);
float roninGetCameraFieldOfView(const RoninEngine *engine);
bool roninSetCameraPosition(RoninEngine *engine, Vec3 position);
bool roninSetCameraOrientation(RoninEngine *engine, float yaw, float pitch);
bool roninSetCameraTarget(RoninEngine *engine, Vec3 target);
bool roninRotateCamera(RoninEngine *engine, float deltaYaw, float deltaPitch);
bool roninSetCameraFieldOfView(RoninEngine *engine, float verticalRadians);

// Movement uses world units. With collision enabled, movement slides on XZ and
// ignores displacement.y. A blocked move can partially succeed and returns false.
// MoveCameraUp uses world +Y and returns false in collision mode.
bool roninMoveCamera(RoninEngine *engine, Vec3 displacement);
bool roninMoveCameraForward(RoninEngine *engine, float distance);
bool roninMoveCameraRight(RoninEngine *engine, float distance);
bool roninMoveCameraUp(RoninEngine *engine, float distance);
// Compatibility entry point with the same semantics as roninMoveCamera.
bool roninMoveCameraWithCollision(RoninEngine *engine, Vec3 displacement);
bool roninIsCameraCollisionEnabled(const RoninEngine *engine);
void roninSetCameraCollisionEnabled(RoninEngine *engine, bool enabled);
// Fly speed is an application-controlled setting in world units per second.
float roninGetCameraFlySpeed(const RoninEngine *engine);
bool roninSetCameraFlySpeed(RoninEngine *engine, float speed);
// Manual AABBs affect horizontal movement. Clearing them leaves the world grid intact.
bool roninAddCameraCollider(RoninEngine *engine, AABB bounds);
void roninClearCameraColliders(RoninEngine *engine);
int roninGetCameraColliderCount(const RoninEngine *engine);
bool roninGetCameraColliderBounds(const RoninEngine *engine, int index, AABB *bounds);
// Call explicitly with a finite nonnegative time in seconds. Fly mode skips gravity.
// Jump succeeds only when grounded with collision enabled.
bool roninApplyGravityToCamera(RoninEngine *engine, float deltaTime);
bool roninMakeCameraJump(RoninEngine *engine);
bool roninIsCameraGrounded(const RoninEngine *engine);

// Borrowed lower-level scene and camera access for specialized drawing and collision.
// Preserve engine-managed resource references and entity IDs when using these structures.
Camera *roninGetCamera(RoninEngine *engine);
Scene *roninGetScene(RoninEngine *engine);
Mat4 roninGetViewProjectionMatrix(RoninEngine *engine);

// Screen coordinates are framebuffer pixels from the top-left. Ray casts test pickable
// entity bounds; distance (if supplied) is in world units and written only on a hit.
Ray roninGetScreenRay(RoninEngine *engine, int x, int y);
RoninEntityId roninCastRay(const RoninEngine *engine, Ray ray, float *distance);

typedef struct
{
    const char *type;
    Vec3 position;
    float yaw; // Radians.
} RoninLevelEntityDefinition;

// Parse .lvl metadata without changing the world, scene or camera. NULL reports failure.
// The engine owns the level and the strings returned from it until unload or destruction.
// Relative mesh paths are tried beside the .lvl file, then from the working directory.
// A missing mesh still has a path. A level with no mesh entry returns NULL for that path.
// Load geometry separately with roninLoadWorldGeometryFromFile.
RoninLevel *roninLoadLevelFromFile(RoninEngine *engine, const char *path);
bool roninUnloadLevel(RoninEngine *engine, RoninLevel *level);
const char *roninGetLevelWorldGeometryPath(const RoninEngine *engine, const RoninLevel *level);
// Entity definitions are indexed from zero in file order. The player start is separate.
int roninGetLevelEntityCount(const RoninEngine *engine, const RoninLevel *level);
bool roninGetLevelEntityDefinition(const RoninEngine *engine, const RoninLevel *level,
                                   int index, RoninLevelEntityDefinition *definition);
// The last player start wins. Both outputs are optional and yaw is in radians.
bool roninGetLevelPlayerStart(const RoninEngine *engine, const RoninLevel *level, Vec3 *position, float *yaw);

// Replace the static OBJ world and its collision data. Failure retains the current world.
// Loading or unloading world geometry leaves entities and the camera pose intact.
bool roninLoadWorldGeometryFromFile(RoninEngine *engine, const char *path);
void roninUnloadWorldGeometry(RoninEngine *engine);
// Advance entity animation by the supplied nonnegative time in seconds.
void roninUpdateScene(RoninEngine *engine, float deltaTime);

// Render resolution is independent of window size. Only change it between rendered frames.
// Failed changes retain the previous buffers and projection. Width and height outputs are optional.
bool roninSetRenderResolution(RoninEngine *engine, int width, int height);
void roninGetRenderResolution(const RoninEngine *engine, int *width, int *height);
bool roninSetVerticalSyncEnabled(RoninEngine *engine, bool enabled);
bool roninIsVerticalSyncEnabled(const RoninEngine *engine);
void roninSetFrustumCullingEnabled(RoninEngine *engine, bool enabled);
void roninSetBackfaceCullingEnabled(RoninEngine *engine, bool enabled);
void roninSetWireframeEnabled(RoninEngine *engine, bool enabled);
bool roninSetLightDirection(RoninEngine *engine, Vec3 direction);

// SIMD and multithreading are independent. Enabling an unavailable mode returns false.
// A partially created worker pool remains usable; query the resulting count after a failure.
bool roninSetSIMDEnabled(RoninEngine *engine, bool enabled);
bool roninSetMultithreadingEnabled(RoninEngine *engine, bool enabled);
bool roninIsMultithreadingEnabled(const RoninEngine *engine);
bool roninSetWorkerThreadCount(RoninEngine *engine, int count);
int roninGetWorkerThreadCount(const RoninEngine *engine);
bool roninSetFogConfiguration(RoninEngine *engine, RoninFogConfiguration configuration);
RoninFogConfiguration roninGetFogConfiguration(const RoninEngine *engine);
void roninSetSkyboxColors(RoninEngine *engine, uint32_t topColor, uint32_t bottomColor);

// Typical frame order is BeginFrame, poll, update, RenderScene, draw, PresentFrame.
// RenderScene clears the framebuffer and waits for all workers. RenderFrame combines
// RenderScene and PresentFrame. Presentation returns false on failure or before the
// first render at a new resolution. Statistics describe the most recent RenderScene.
void roninRenderScene(RoninEngine *engine);
bool roninPresentFrame(RoninEngine *engine);
bool roninRenderFrame(RoninEngine *engine);
RenderStats roninGetRenderingStatistics(const RoninEngine *engine);

// Draw after RenderScene and before PresentFrame. Drawing uses top-left framebuffer
// pixels and 0xAARRGGBB colors. Lines include both endpoints. Rectangle extents are
// widths and heights. Drawing is clipped to the framebuffer and leaves depth intact.
void roninDrawPixel(RoninEngine *engine, int x, int y, uint32_t color);
void roninDrawLine(RoninEngine *engine, int x1, int y1, int x2, int y2, uint32_t color);
void roninDrawRectangle(RoninEngine *engine, int x, int y, int width, int height, uint32_t color);
void roninDrawFilledRectangle(RoninEngine *engine, int x, int y, int width, int height, uint32_t color);
// Text uses the built-in 8x8 printable ASCII font. Unsupported bytes advance one cell.
void roninDrawText(RoninEngine *engine, const char *text, int x, int y, uint32_t color);
void roninDrawTextClipped(RoninEngine *engine, const char *text, int x, int y,
                          int clipX, int clipY, int clipWidth, int clipHeight, uint32_t color);
void roninMeasureText(const RoninEngine *engine, const char *text, int *width, int *height);
// Copy a texture into the destination rectangle with nearest sampling. Fully
// transparent pixels are skipped. Returns false for invalid textures or dimensions
// and before the first render at a new resolution.
bool roninDrawTexture(RoninEngine *engine, const RoninTexture *texture, int x, int y, int width, int height);
void roninDrawCrosshair(RoninEngine *engine, uint32_t color);
void roninGetRenderCenter(const RoninEngine *engine, int *x, int *y);
// Debug overlays use world coordinates and the current camera projection.
void roninDraw3DLine(RoninEngine *engine, Vec3 start, Vec3 end, uint32_t color);
void roninDrawBoundingBox(RoninEngine *engine, AABB bounds, uint32_t color);

#endif
