#ifndef RONIN_H
#define RONIN_H

#include <SDL2/SDL.h>
#include "core/camera.h"
#include "core/entity.h"

typedef struct RoninEngine RoninEngine;

typedef struct
{
    const char *windowTitle;
    int windowWidth, windowHeight;
    int renderWidth, renderHeight;
    bool verticalSyncEnabled;
} RoninEngineConfiguration;

RoninEngineConfiguration roninGetDefaultEngineConfiguration(void);
RoninEngine *roninCreateEngine(const RoninEngineConfiguration *configuration);
void roninDestroyEngine(RoninEngine *engine);

SDL_Window *roninGetSDLWindow(RoninEngine *engine);
SDL_Renderer *roninGetSDLRenderer(RoninEngine *engine);
bool roninIsWindowOpen(const RoninEngine *engine);
void roninBeginFrame(RoninEngine *engine);
float roninGetFrameDeltaTime(const RoninEngine *engine);
bool roninPollInputEvent(RoninEngine *engine, SDL_Event *event);

Camera *roninGetCamera(RoninEngine *engine);
Scene *roninGetScene(RoninEngine *engine);
Mat4 roninGetViewProjectionMatrix(RoninEngine *engine);
Ray roninGetScreenRay(RoninEngine *engine, int x, int y);

bool roninLoadWorldGeometryFromFile(RoninEngine *engine, const char *path);
void roninUpdateScene(RoninEngine *engine, float deltaTime);
bool roninSetRenderResolution(RoninEngine *engine, int width, int height);
void roninSetFrustumCullingEnabled(RoninEngine *engine, bool enabled);
void roninSetBackfaceCullingEnabled(RoninEngine *engine, bool enabled);
void roninSetWireframeEnabled(RoninEngine *engine, bool enabled);
void roninRenderScene(RoninEngine *engine);
bool roninPresentFrame(RoninEngine *engine);
RenderStats roninGetRenderingStatistics(const RoninEngine *engine);

#endif
